#include "tcp_connection.h"
#include "event_loop.h"
#include "channel.h"
#include "utils.h"
#include "logger.h"

#include <sys/socket.h>

#include <unistd.h>
#include <cstring>
#include <cerrno>


TcpConnection::TcpConnection(EventLoop* loop, int connfd, uint64_t connid):
    connfd_(connfd), connid_(connid), conn_state_(ConnectionState::Connected), loop_(loop){

    if(loop != nullptr){
        conn_channel_ = std::make_unique<Channel>(connfd_, loop);
        conn_channel_->set_read_callback(std::bind(&TcpConnection::HandleMessage, this));
        conn_channel_->set_write_callback(std::bind(&TcpConnection::HandleWrite, this));
    }
}

TcpConnection::~TcpConnection(){
}

/*
*   @brief  
*   建立TcpConnection时，首先将其绑定在Channel的tie_上;
*   这部分专门分离出来，因为shared_from_this是无法在构造函数中调用的
*/
void TcpConnection::ConnectionEstablish(){
    conn_channel_->Tie(shared_from_this());     //conn_channel绑定了TcpConnection的指针，保存了一个引用计数，用于延迟删除
    conn_channel_->EnableRead();
    if(on_connection_)
        on_connection_(shared_from_this());
}

/*
*   @brief  
*   又一层封装，将对应fd从epoll表中移除
*   保证TcpConnection是在HandleEvent之后才析构
*/
void TcpConnection::ConnectionDestruct(){
    loop_->DeleteChannel(conn_channel_.get());
}

void TcpConnection::HandleMessage(){
    Read();
    if(conn_state_ != ConnectionState::Connected) return;

    ResetIdleTimer(); // 如果该链接有读取，且读取成功，连接还在，则重置定时器
    if(on_message_)
        on_message_(shared_from_this(), &input_buffer_);
}

void TcpConnection::HandleWrite()
{
    Write();
}

void TcpConnection::HandleClose(){
    if(conn_state_ != ConnectionState::DisConnected){
        conn_state_ = ConnectionState::DisConnected;
        /*
        *   先关闭读写监听：
        *   避免关闭后到DeleteChannel摘除fd的窗口期内，epoll仍触发读事件导致空转
        */
        conn_channel_->DisableRead();   
        if(writing_){
            conn_channel_->DisableWrite();
            writing_ = false;
        }
        
        CancelIdleTimer();  //取消定时器，删掉RunAfter存的TcpConnection引用
        if(on_close_)
            on_close_(shared_from_this());
    }
}

void TcpConnection::ForceClose(){
    if(conn_state_ != ConnectionState::DisConnected){   //幂等保护，防止多次调用
        HandleClose();
        if(shutdown(connfd_, SHUT_WR) == -1) // shutdown可以明确给对端发FIN，并置为半关闭状态
            LOG_ERROR << "[ForceClose]shutdown失败, fd: " << connfd_;
    }
}

/**
 * @brief 优雅关闭接口，负责置连接标志位和关闭定时器，尝试处理缓冲区剩余数据
 * @note 缓冲区无论数据有无都统一交给Write处理，Write能负责HandleClose关闭连接
 */
void TcpConnection::GracefulClose()
{
    LOG_DEBUG << "[TcpConnection] 优雅关闭触发, fd = " << connfd_;
    if(conn_state_ != ConnectionState::Connected) return;   // 幂等保护

    conn_state_ = ConnectionState::Closing;
    conn_channel_->DisableRead();
    CancelIdleTimer();

    Write();    // 统一交给Write里处理剩余数据，并关闭连接
}

/*
*   @brief
*   启用空闲定时器，开启定时关闭任务
*/
void TcpConnection::EnableIdleTimeout(int seconds){
    if(seconds <= 0) return;    // 保护，防止传入seconds = 0，导致所有立刻触发ForceClose强制断开链接
    if(idle_timer_id_ != -1) return;
    conn_timeout_ = seconds;
    idle_timer_id_ = loop_->RunAfter(conn_timeout_, std::bind(&TcpConnection::ForceClose, shared_from_this()));
}

/*
 *   @brief
 *   重置空闲定时器
 */
void TcpConnection::ResetIdleTimer(){
    // 先删除原有的定时器，重新发布定时任务
    if(conn_state_ != ConnectionState::Connected) return;
    if(conn_timeout_ <= 0) return;
    loop_->CancelTimer(idle_timer_id_);
    idle_timer_id_ = loop_->RunAfter(conn_timeout_, std::bind(&TcpConnection::ForceClose, shared_from_this()));
    
}

void TcpConnection::CancelIdleTimer(){
    if(idle_timer_id_ != -1){
        loop_->CancelTimer(idle_timer_id_);
        idle_timer_id_ = -1;
    }
}

void TcpConnection::Send(const std::string& msg){
    assert(loop_ -> IsInLoopThread());
    if(conn_state_ != ConnectionState::Connected) return;
    output_buffer_.Append(msg.c_str(), msg.length());
    Write();
}


void TcpConnection::Send(const char* msg, int len){
    if(conn_state_ != ConnectionState::Connected || len < 0 || msg == nullptr) return;
    output_buffer_.Append(msg, len);
    Write();
}

void TcpConnection::Read(){
    if(conn_state_ != ConnectionState::Connected) return;
    ReadNonBlocking();
}

/**
 * @brief 执行写操作，调用WriteNonBlocking写内容，确保输出缓冲区清空
 * @note 允许写操作的状态为Conneted状态和Closing状态，若写完后发现状态为Closing，则关闭连接
 */
void TcpConnection::Write(){
    // 在Connected状态和Closing状态下都允许写
    if(conn_state_ != ConnectionState::Connected && conn_state_ != ConnectionState::Closing) return;
    WriteNonBlocking();
    if(conn_state_ != ConnectionState::Connected && conn_state_ != ConnectionState::Closing) return;

    if(output_buffer_.ReadableBytes() > 0){     //如果输出缓冲区有内容，则启用写
        if(!writing_){
            writing_ = true;
            conn_channel_->EnableWrite();
        }
    }
    else{   // 缓冲区没内容，禁用写
        if(writing_){
            writing_ = false;
            conn_channel_->DisableWrite();
        }
        if(conn_state_ == ConnectionState::Closing)
            HandleClose();
    }
}


void TcpConnection::ReadNonBlocking(){
    int savedErrno = 0;
    while(true){
        ssize_t read_bytes = input_buffer_.ReadFd(connfd_, &savedErrno);
        if(read_bytes > 0)  continue;
        if(read_bytes == 0) {
            LOG_DEBUG << "客户端:" << connfd_ << "断开链接";
            HandleClose(); 
            break;
        }
        if(savedErrno == EINTR) continue; //正常程序中断
        if(savedErrno == EAGAIN || savedErrno == EWOULDBLOCK) break; //程序读取完成，或者没有数据可读了
        if(savedErrno == ENOBUFS){
            LOG_WARN << "[ReadNonBlocking]读缓冲超限, fd: " << connfd_;
            ForceClose();
            return;
        }
        LOG_DEBUG << "客户端:" << connfd_ << "读取出错: " << strerror(savedErrno);
        HandleClose();
        break;
    }
}

/*
*   @brief
*   非阻塞写入，只负责写入，不进行业务设计   
*
*/
void TcpConnection::WriteNonBlocking(){
    while(output_buffer_.ReadableBytes() > 0){
        int savedErrno = 0;
        ssize_t write_bytes = output_buffer_.WriteFd(connfd_, &savedErrno);

        if(write_bytes > 0) continue;    
        if(savedErrno == EINTR) continue;
        if(savedErrno == EAGAIN || savedErrno == EWOULDBLOCK) break;
        
        LOG_DEBUG << "客户端:" << connfd_ << "写取出错: " << strerror(savedErrno);
        HandleClose();
        return;
    }
}