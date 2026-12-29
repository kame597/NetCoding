#pragma once
#include <unordered_map>
#include <memory>
#include <mutex>
#include <vector>
#include <functional>
#include "common.h"
class EventLoop;
class Acceptor;
class TcpConnection;
class EventLoopThreadPool;
class TcpServer{
public:
    static constexpr double kShutdownTimeoutSec = 20.0;  // 优雅关闭时的允许超时时间，超时后执行对应兜底工作

    using ConnectionCallback = std::function<void (const std::shared_ptr<TcpConnection>)>;
    using MessageCallback = std::function<void (const std::shared_ptr<TcpConnection>, Buffer* buf)>;
    using CloseCallback = std::function<void (const std::shared_ptr<TcpConnection>)>;

    DISALLOW_COPY_AND_MOVE(TcpServer);
    TcpServer(EventLoop* loop, const char* ip, const int port);
    ~TcpServer();

    void Start();


    /// @brief 关闭`acceptor_`，置`stopping_`为`true`，并获取所有Tcp连接，调用对应Tcp连接的优雅关闭接口
    /// @note  该函数会触发`HandleCloseInLoop`，进而关闭`main_reactor_`;
    /// @note  若关闭Tcp连接超时，则调用强制关闭连接和线程，随后关闭`main_reactor_`;
    /// @note  若关闭时无连接，则允许直接关闭`main_reactor_`和线程池;
    void Stop();

    /// @brief 对所有连接执行强制关闭，用于优雅关闭时的超时情况
    void ForceCloseAll();

    /// @brief 通过线程池关闭所有线程
    void StopAllThreads();

    void set_connection_callback(ConnectionCallback cb){ on_connection_ = std::move(cb);}
    void set_message_callback(MessageCallback cb){ on_message_ = std::move(cb); }
    void set_close_callback(CloseCallback cb){ on_close_ = std::move(cb);}

    void HandleClose(const std::shared_ptr<TcpConnection> &);


    /// @brief 根据传入的Tcp连接，从连接表移除该连接，并将析构任务投递到对应子loop执行
    /// @param `conn` 需要关闭的Tcp连接
    /// @note 若删除链接后，检测到`stopping_`置位且链接表为空，则清除线程池，并关闭`main_reactor_`
    void HandleCloseInLoop(const std::shared_ptr<TcpConnection> & conn);

    void HandleNewConnection(int fd);

    void set_thread_nums(int thread_nums);
    void set_conn_timeout_(int timeout);
    
private:
    EventLoop* main_reactor_;
    uint64_t next_conn_id_;

    std::unordered_map<int,std::shared_ptr<TcpConnection>> connections_map_;
    std::unique_ptr<Acceptor> acceptor_;

    std::unique_ptr<EventLoopThreadPool> thread_pool_;

    ConnectionCallback on_connection_;
    MessageCallback on_message_;
    CloseCallback on_close_;
    std::mutex conns_map_mutex_;  //我们需要锁来保护connections表，防止对多个线程对表同时读写

    int conn_timeout_ = 60; //默认连接超时为60s

    bool stopping_ = false;
};