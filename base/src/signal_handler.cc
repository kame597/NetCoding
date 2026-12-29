#include "signal_handler.h"
#include "event_loop.h"
#include "channel.h"
#include "logger.h"

#include <sys/signalfd.h>       // signalfd, signalfd_siginfo, SFD_CLOEXEC, SFD_NONBLOCK
#include <unistd.h>
#include <cstring>
#include <cerrno>

SignalHandler::SignalHandler(){

    // 屏蔽SIGTERM和SIGINT
    sigemptyset(&mask_);            // 清空信号合集
    sigaddset(&mask_, SIGTERM);     // 将SIGTERM加入该集合，表terminal，对应kill
    sigaddset(&mask_, SIGINT);      // 将SIGINT加入该集合，表Interrupt，对应Ctrl+C

    /**
     * pthread_sigmask(int how, const sigset_t *set, sigset_t *oldset) 线程信号屏蔽函数
     * how: 操作方式，SIG_BLOCK表示屏蔽
     * set: 要操作的信号集合
     * oldset: 保存操作前的屏蔽字，nullptr表不关心
     * 
     * 效果：当前线程屏蔽SIGTERM和SIGINT，不触发默认动作，而是变为pending状态，等signalfd去读
     */
    int ret = pthread_sigmask(SIG_BLOCK, &mask_, nullptr);
    
    if(ret != 0){
        LOG_ERROR << "[SignalHandler] pthread_sigmask 失败: " << strerror(ret);
    }

    /**
     * signal(int signum, sighandler_t handler); 设置信号的处理方式
     * signum: 信号编号
     * handler: 处理方式，可以为函数指针，SIG_INT(忽略)，SIG_DFL(默认)
     */
    ::signal(SIGPIPE, SIG_IGN); // 忽略SIGPIPE信号，当内核向一个已经关闭的socket写数据时发出，SIGPIPE默认行为是终止进程
}

SignalHandler::~SignalHandler(){}


void SignalHandler::Start(EventLoop* loop, std::function<void()> on_quit){
    on_quit_ = std::move(on_quit);  

    /**
     * signalfd(int fd, const sigset_t *mask, int flags): 将一个信号集合变成一个可读的fd
     * fd: 传-1表示新建一个fd，否则修改已有的fd
     * mask：要监听的信号集合
     * flags: SFD_CLOEXEC: exec时自动关闭，防止泄露给子进程， SFD_NONBLOCK: 非阻塞读
     * SFD: 信号文件描述符
     */
    
    signalfd_ = ::signalfd(-1, &mask_, SFD_CLOEXEC | SFD_NONBLOCK);
    if(signalfd_ == -1){
        LOG_ERROR << "[SignalHandler] signalfd 创建失败: " << strerror(errno);
        return;
    }

    // 包装成Channel，并挂到主线程的loop上
    signal_channel_ = std::make_unique<Channel>(signalfd_, loop);
    signal_channel_->set_read_callback(std::bind(&SignalHandler::HandleRead, this));
    signal_channel_->EnableRead();
}


void SignalHandler::HandleRead(){
    /**
     * struct signalfd_siginfo {
     *   uint32_t ssi_signo;    // 信号编号，比如 2 = SIGINT
     *   int32_t  ssi_errno;    // 错误码
     *   int32_t  ssi_code;     // 信号来源
     *   uint32_t ssi_pid;      // 发送信号的进程 pid
     *   uint32_t ssi_uid;      // 发送信号的用户 uid
     *   ...
     *   };
     */
    struct signalfd_siginfo info;

    while(true){
        // 读取该fd上的数据到info中
        ssize_t n = ::read(signalfd_, &info, sizeof(info));
        if(n == sizeof(info)){
            LOG_INFO << "[SignalHandler] 收到退出信号: " << info.ssi_signo;
            if(on_quit_) 
                on_quit_();
            continue;       // signalfd是水平触发，要读到EAGAIN才退出
        }

        if(n == -1){
            if(errno == EAGAIN || errno == EWOULDBLOCK) break;
            if(errno == EINTR) continue;
            LOG_ERROR << "[SignalHandler] read signalfd 失败: " << strerror(errno);
            break;
        }
        break;
    }
}