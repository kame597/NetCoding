#pragma once
#include "common.h"

#include <signal.h>     // 提供信号处理相关说明，sigset_t, sigemptyset, sigaddset, SIGTERM...
#include <functional>
#include <memory>

class EventLoop;
class Channel;

/*
 * 优雅退出信号处理（signalfd 方案）
 *
 * 用法：
 *   1. 在 main 最开头构造 SignalHandler, 构造时屏蔽 SIGTERM/SIGINT，并忽略 SIGPIPE
 *   2. 在 EventLoop 就绪后调用 Start(loop, on_quit)
 *      —— 创建 signalfd，包装成 Channel 挂进主线程 epoll
 *   3. 收到信号时，on_quit 会在主线程事件循环的读回调里执行
 */

 class SignalHandler{
public:
    DISALLOW_COPY_AND_MOVE(SignalHandler);

    SignalHandler();
    ~SignalHandler();

/**
 * @brief   创建signalfd，并包装成channel，将其挂在主线程的loop上
 * @param   loop 主线程的事件循环
 * @param   on_quit 收到退出信号时，需要执行的回调函数
 * @note    创建signalfd失败时静默返回，并打印日志
 */
    void Start(EventLoop* loop, std::function<void()> on_quit);

private:

/**
 * @brief  `signalfd`的可读回调：排空所有待处理信号，并对每个信号触发退出回调
 * @note   
 *  函数会循环read直到触发EAGAIN，因此一次事件就会将signalfd缓冲区排空。
 *  因此退出回调里需要有幂等保护
 */
    void HandleRead();

    sigset_t mask_; // sigset_t 信号集合类型
    int signalfd_ = -1;
    std::unique_ptr<Channel> signal_channel_;
    std::function<void()> on_quit_;
 };

