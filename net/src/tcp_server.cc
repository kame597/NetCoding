#include "tcp_server.h"
#include "event_loop.h"
#include "event_loop_thread_pool.h"
#include "channel.h"
#include "acceptor.h"
#include "tcp_connection.h"
#include "utils.h"
#include "current_thread.h"
#include "logger.h"

#include <memory>
#include <utility>
#include <functional>
#include <unistd.h>
#include <cerrno>



TcpServer::TcpServer(EventLoop* loop, const char* ip, const int port):main_reactor_(loop),next_conn_id_(1){

    acceptor_ = std::make_unique<Acceptor>(main_reactor_, ip, port);
    std::function<void(int)> cb = std::bind(&TcpServer::HandleNewConnection, this, std::placeholders::_1);
    acceptor_->set_newconnection_callback(cb);

    thread_pool_ = std::make_unique<EventLoopThreadPool>(loop);
    set_thread_nums(std::thread::hardware_concurrency());
}

TcpServer::~TcpServer(){}

/*
*   @brief
*   开启tcp服务器，即开启主rector事件循环和线程池
*/
void TcpServer::Start(){
    thread_pool_->Start();
    main_reactor_->Loop();
}


void TcpServer::Stop()
{
    LOG_DEBUG << "[TcpServer] Stop触发";
    acceptor_->Stop();
    stopping_ = true;

    // 拷贝连接快照表：
    // 1. 压缩临界区
    // 2. 避免原表边执行边删除，导致迭代器失效
    std::vector<std::shared_ptr<TcpConnection>> conns;
    {
        std::lock_guard<std::mutex> lock(conns_map_mutex_);
        conns.reserve(connections_map_.size());
        for(auto& kv : connections_map_)
            conns.push_back(kv.second);
    }

    // 如果关闭时，本身不存在任何连接，则可以直接关闭
    if(conns.empty()){
        StopAllThreads();
        main_reactor_->Quit();
        return;
    }

    // 将每个channel的优雅关闭投递到对应的loop里执行，去找对应loop的epoll
    for(auto& conn : conns){
        conn->loop()->RunInLoop([conn]{
            conn->GracefulClose();
        });
    }

    // 超时兜底，若超时了，则强制关闭所有的残余连接和线程，并关闭主reactor
    main_reactor_->RunAfter(kShutdownTimeoutSec,[this]{
        ForceCloseAll();
        StopAllThreads();
        main_reactor_->Quit();
    });
}

void TcpServer::ForceCloseAll()
{
    std::vector<std::shared_ptr<TcpConnection>> conns;
    {
        std::lock_guard<std::mutex> lock(conns_map_mutex_);
        for(auto& kv : connections_map_)
            conns.push_back(kv.second);
    }

    // 因为优雅关闭时所以连接都要关闭，因此对于的强制关闭也是针对所有连接
    for(auto& conn : conns){
        conn->loop()->RunInLoop([conn]{
            conn->ForceClose();
        });
    }
}


void TcpServer::StopAllThreads(){
    thread_pool_->StopAll();
}

void TcpServer::HandleNewConnection(int fd){
    errif(fd == -1, "[新建客户端]该socketfd无效, 无法创建连接");
    // int random = fd % sub_reactors_.size();

    EventLoop* sub_reactor_ = thread_pool_->next_loop();

    // 创建TcpConnection对象，交付给指定的sub_reactor_
    std::shared_ptr<TcpConnection> conn = std::make_shared<TcpConnection>(sub_reactor_, fd, next_conn_id_);

    LOG_INFO << "[HandleNewConnection]新链接创建, fd: " << fd;

    // std::function<void(const std::shared_ptr<TcpConnection> &)> cb = std::bind(&TcpServer::HandleClose, this, std::placeholders::_1);
    conn->set_close_callback(std::bind(&TcpServer::HandleClose, this, std::placeholders::_1));

    conn->set_connection_callback(on_connection_);
    conn->set_message_callback(on_message_);

    conn->loop()->RunInLoop([conn, timeout = conn_timeout_]{
        conn->EnableIdleTimeout(timeout);
    });

    connections_map_[fd] = conn;    // 此处因为用了共享指针，可以直接赋值

    // 更新连接的id
    ++ next_conn_id_;
    
    // 开始监听读事件
    conn->ConnectionEstablish();
}

/*
*   HandleClose
*   @brief 
*   先调用上层Http的删表操作，再调用自身层的延迟析构功能
*/
void TcpServer::HandleClose(const std::shared_ptr<TcpConnection> & conn){
    if(on_close_) on_close_(conn);
    main_reactor_->RunInLoop(std::bind(&TcpServer::HandleCloseInLoop, this, conn));
}


void TcpServer::HandleCloseInLoop(const std::shared_ptr<TcpConnection> & conn){
    LOG_DEBUG << "TcpServer::HandleCloseInLoop - Remove connection id: "
              << conn->id() << " and fd: " << conn->fd();

    // 根据传入的TcpConnection，找到连接表内的TcpConnection
    auto it = connections_map_.find(conn->fd());
    if (it == connections_map_.end()){
         LOG_WARN << "[删除客户端]连接不存在, fd: " << conn->fd()
                 << ", id: " << conn->id();
        return;
    }
    
    // 从链接表内移除该连接，并投递到该连接对应的事件循环里
    connections_map_.erase(conn->fd());

    /**
     * 将析构投递到对应的事件循环的线程处理的原因：
     * 1. 让conn的loop所在的线程来负责conn的链接析构，在语义上更合适
     * 2. 如果在主线程执行链接析构，链接关闭的时机不可控，conn所在的线程，可能正在执行HandleEvent，而此时主线程可能就关闭了连接
     *    即：可能存在close(fd)和子线程的HandleEvent并发，时机不可控。
     * 
     * 投递到子线程执行，会进入子线程的就绪队列(PendingFunctors)，子线程一定会处理完HandleEvent后才执行就绪队列的任务
     */
    conn->loop()->QueueInLoop(std::bind(&TcpConnection::ConnectionDestruct, conn));

    // 若删掉该链接后，链接表为空，且已经是stopping状态，则直接关闭主Reactor
    if(stopping_ && connections_map_.empty()){
        LOG_INFO << "[HandleCloseInLoop] 链接表已空，触发主Reactor退出";
        StopAllThreads();
        main_reactor_->Quit();
    }
    else{
        LOG_INFO << "[HandleCloseInLoop] stopping_ = " << stopping_ << " map_size = " << connections_map_.size();
    }
}

void TcpServer::set_thread_nums(int thread_nums){
    thread_pool_->set_thread_nums(thread_nums);
}

void TcpServer::set_conn_timeout_(int timeout){
    conn_timeout_ = timeout;
}
