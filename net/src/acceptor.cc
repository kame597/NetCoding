#include "acceptor.h"
#include "event_loop.h"
#include "channel.h"
#include "utils.h"

#include "sys/fcntl.h"
#include "sys/socket.h"
#include "logger.h"

#include "arpa/inet.h"

#include <unistd.h>
#include <assert.h>
#include <iostream>

/*
*   Acceptor的构造函数
*   创建服务器的sock，绑定地址，开启监听
*   创建对应的channel，绑定创建连接的回调函数，将其添加到epoll中
*/
Acceptor::Acceptor(EventLoop* loop, const char* ip, const int port)
    : loop_(loop), listenfd_(-1){
    Create();
    Bind(ip, port);
    Listen();
    listen_channel_ = std::make_unique<Channel>(listenfd_, loop_);
    std::function<void()> cb = std::bind(&Acceptor::AcceptConnection, this);
    listen_channel_->set_read_callback(cb);
    listen_channel_->EnableRead();
}

Acceptor::~Acceptor(){
}

void Acceptor::Create(){
    assert(listenfd_ == -1);
    //此处的SOCK_CLOEXEC是什么？---用于进程exec()替换为新程序时自动关闭fd，防止fd泄露给新程序
    listenfd_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    errif(listenfd_ == -1, "监听socket创建失败");
}

void Acceptor::Bind(const char* ip, const int port){
    struct sockaddr_in addr{};
    addr.sin_family = AF_INET;
    inet_pton(AF_INET, ip, &addr.sin_addr);
    addr.sin_port = htons(port);
    errif((::bind(listenfd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == -1),
             "监听socket地址绑定失败");
}

void Acceptor::Listen(){
    assert(listenfd_ != -1);
    errif(::listen(listenfd_, SOMAXCONN) == -1, 
            "监听socket监听失败");
}

/*
*   AcceptConnection函数
*/
void Acceptor::AcceptConnection(){
    
    assert(listenfd_ != -1);

    // feat: accept用循环接收连接，能减少epoll的唤醒次数，防止高并发下积压雪崩
    while(true){
        struct sockaddr_in client{};
        socklen_t client_addrLength = sizeof(client);
        int clnt_fd = ::accept4(listenfd_, reinterpret_cast<sockaddr*>(&client), &client_addrLength, SOCK_CLOEXEC | SOCK_NONBLOCK);
    /* 
     *  accept4返回-1的情形：
     *  errno = EMFILE、ENFILE，表示进程fd/系统fd耗尽，可恢复
     *  errno = ECONNABORTED，客户端三次握手后立即RST，正常
     *  errno = EPERM，防火墙拦截，可恢复
     *  errno = EINTR，信号中断，必须重试
     *  errno == EAGAIN / EWOULDBLOCK,
     */
        if(clnt_fd >= 0){   // 一次性处理所有链接
            if(new_connection_callback_)    new_connection_callback_(clnt_fd);
            continue;
        }
        
        if(errno == EAGAIN || errno == EWOULDBLOCK) break;  // 当前数据取完了，退出
        if(errno == EINTR)  continue;
        if(errno == EMFILE || errno == ENFILE){ // fd耗尽，退出
            LOG_ERROR << "[Accept]fd耗尽: " << strerror(errno);
            break;
        }
        if(errno == ECONNABORTED) continue; // 客户端三次握手后立即RST，再次尝试
        LOG_ERROR << "[Accept]失败: " << strerror(errno);
        break;
    }
}

/**
 * @brief   从Epoll上摘除listen_channel_，停止接收新链接
 */
void Acceptor::Stop()
{
    if(listen_channel_){
        listen_channel_->DisableRead();
        loop_->DeleteChannel(listen_channel_.get());
    }
}   

/*
*   set_newconnection_callback函数
*   将一个可调用对象赋给new_connection_
*   new_connection_callback_将在AcceptConnection中调用
*/
void Acceptor::set_newconnection_callback(std::function<void(int)>const& cb){
    new_connection_callback_ = std::move(cb);
}