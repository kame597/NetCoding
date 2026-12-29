# NetCoding

基于 **主从 Reactor** 的多线程 C++ 网络库，C++17，无第三方网络库依赖。

`net/` 是通用 TCP 网络库（回调驱动、不感知任何应用层协议），`http/` 是构建在它之上的 HTTP/1.1 服务器，作为应用层验证。

单机平均 **59 万 QPS**（wrk，12 线程 / 500 连接，持续30s，P50 340us）。

---

## 定位

项目分三层，自下而上单向依赖：

| 层 | 内容 |
|---|---|
| `base/` | 日志、时间戳、缓冲区、信号处理、线程封装 |
| `net/` | 主从 Reactor 网络库：`EventLoop` / `Epoller` / `Channel` / `Acceptor` / `TcpConnection` / `TcpServer` / `EventLoopThreadPool` / `TimerQueue` |
| `http/` | HTTP/1.1 服务器：报文解析、路由、连接驱动 |

`net/` 的核心接口为三个回调，由上层注入，与协议无关：

```cpp
using ConnectionCallback = std::function<void (const std::shared_ptr<TcpConnection>)>;
using MessageCallback    = std::function<void (const std::shared_ptr<TcpConnection>, Buffer* buf)>;
using CloseCallback      = std::function<void (const std::shared_ptr<TcpConnection>)>;
```

`http/` 只是注册这些回调、在回调里做报文解析与路由，因此 `net/` 可复用于其他协议（自定义二进制协议、RPC 等）。

---

## 特性

- **主从 Reactor架构**：主线程只 `accept`，子线程各自持有一个 `EventLoop` 处理已建立连接的读写，连接的所有操作都在其所属线程内完成，**读写路径无锁**，子线程数量由`hardware_concurrency` 确定
- **分层架构**：`base` / `net` / `http` 严格自下而上依赖，`net` 层不感知 `http` 的存在，可复用于其他协议。
- **协议无关的 TCP 层**：`TcpServer` / `TcpConnection` 仅通过 `ConnectionCallback` / `MessageCallback` / `CloseCallback` 与上层交互，HTTP 服务器只是其中一种使用方式
- **非阻塞 IO + 缓冲区**：`readv` 两段式读，`vector<char>` 三段式索引布局，扩容采用真扩容 / 伪扩容两种策略，节省扩容开销
- **有限状态机解析**：正确处理粘包与半包问题
- **静态路由分发**：`Router` 以 `(method, path)` 为键的哈希表，`AddRoute` 注册、`Dispatch` 分派，未命中返回 404。
- **定时器**：`timerfd` + `CLOCK_MONOTONIC` 抗时钟跳变，实现`RunAfter` / `RunEvery` / `CancelTimer`等定时接口
- **空闲超时**：采用滑动续期，每次读到数据即「取消 + 重发」定时器，定时器到期则通过 `ForceClose` 主动断开连接
- **优雅关闭**：`SIGINT`/`SIGTERM` 经 `signalfd` 包装成 Channel 挂到主 loop；`Stop()` 先关闭 `acceptor`，再对每个连接投递 `GracefulClose` 排空写缓冲，超时 20s 后通过 `ForceCloseAll` 强制关闭。
- **连接状态机**：`Connected → Closing → DisConnected`，`Closing` 态只允许写、不允许读，写缓冲排空后自动走 `HandleClose`。
- **异步日志**：采用前端格式化，双缓冲交换，最后通过单后端线程写入磁盘

---

## 快速开始

```bash
# 依赖：g++ (C++17)、cmake >= 3.10、Linux（epoll / timerfd / eventfd）
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)

# 启动服务器，监听 127.0.0.1:8888
./build/http_server_test
```

验证：

```bash
curl -i http://127.0.0.1:8888/          # 200，15 字节正文
curl -s http://127.0.0.1:8888/1k | wc -c   # 1024
curl -s http://127.0.0.1:8888/16k | wc -c  # 16384
curl -s http://127.0.0.1:8888/64k | wc -c  # 65536
curl -i http://127.0.0.1:8888/nope      # 404
```

压测：

```bash
wrk -t12 -c500 -d30s --latency http://127.0.0.1:8888/
```

优雅关闭验证：

```bash
# 起服务 → 建立长连接 → Ctrl+C，观察连接是否先排空写缓冲再断开
./build/http_server_test &
curl -s http://127.0.0.1:8888/1k > /dev/null
kill -INT %1
```

---

## 架构

```
                    ┌──────────────────────────────────────┐
                    │            HttpServer                │   ← http/ 应用层
                    │  http_conns_  /  message_callback_   │
                    └───────────────┬──────────────────────┘
                                    │ 回调转发（协议无关）
                    ┌───────────────▼──────────────────────┐
                    │            TcpServer                 │   ← net/ 网络库
                    │  connections_map_  /  thread_pool_   │
                    └───────┬──────────────────────┬───────┘
                            │                      │
              ┌─────────────▼────────┐   ┌─────────▼──────────────┐
              │  main reactor        │   │  sub reactor × N       │
              │  Acceptor + EventLoop│   │  EventLoop + TimerQueue│
              │  只负责 accept       │   │  负责已建连接的读写     │
              └──────────────────────┘   └─────────┬──────────────┘
                                                   │
                                     ┌─────────────▼──────────────┐
                                     │  TcpConnection             │
                                     │  Channel / Buffer / 超时    │
                                     └────────────────────────────┘
```

`HttpServer` 以下全部属于 `net/`，可脱离 HTTP 独立使用；换成其他协议只需替换应用层即可。

**一次 GET 的完整链路：**

```
accept → HandleNewConnection → 轮询选择 sub reactor → 创建 TcpConnection
      → ConnectionEstablish（Tie + EnableRead）
      → epoll 可读 → HandleMessage → ReadNonBlocking → input_buffer_
      → ResetIdleTimer（滑动续期）→ on_message_
      → HttpServer::OnMessage → HttpConnection::OnMessage
      → while ParseRequest（粘包 / 半包）
      → 业务回调填装 HttpResponse → ToString(true) → TcpConnection::Send
      → output_buffer_ → WriteNonBlocking → 残留则 EnableWrite 等 EPOLLOUT
```

**单连接关闭链路（两次延迟销毁）：**

```
HandleClose → DisConnected + DisableRead + CancelIdleTimer
           → TcpServer::HandleClose（转发上层 + 投递到 main reactor）
           → HandleCloseInLoop（main reactor 中删表）
           → QueueInLoop 回子线程 → ConnectionDestruct（DeleteChannel）
           → 引用计数归零，析构
```

延迟的原因：防止在 `HandleEvent` 过程中，析构掉当前的Tcp连接；连接表的增删必须在 main reactor 线程中完成。



**服务器优雅关闭链路：**

```
SIGINT/SIGTERM → signalfd 可读 → SignalHandler::HandleRead → on_quit_
  → HttpServer::Stop（幂等）
  → TcpServer::Stop
      ├─ acceptor_->Stop()（从 epoll 摘除 listen_channel，不再 accept）
      ├─ stopping_ = true
      ├─ 拷贝 connections_map_ 快照（锁内）
      ├─ 对每个连接 loop()->RunInLoop(GracefulClose)
      │     └─ Closing + DisableRead + CancelIdleTimer + Write()
      │           └─ 写缓冲排空 → HandleClose
      └─ RunAfter(20s) 兜底 → ForceCloseAll + StopAllThreads + main_reactor_->Quit()
```

任意连接关闭后，`HandleCloseInLoop` 检测到 `stopping_ && connections_map_.empty()` 会提前 `StopAllThreads + Quit`，不必等满 20s。

---

## 目录结构

```
base/    基础设施层
  timestamp.h        微秒时间戳
  current_thread.h   __thread 缓存 tid
  fixed_buffer.h     栈上定长缓冲（4KB 单条日志 / 4MB 异步缓冲）
  log_stream.h       重载 operator<< 拼接日志
  logger.h           日志前端：前缀格式化 + 等级过滤
  async_logging.h    日志后端：双缓冲交换 + 落盘线程
  latch.h            倒计数锁
  signal_handler.h   signalfd 优雅退出（屏蔽 SIGINT/SIGTERM，忽略 SIGPIPE）
  log_level.h        日志等级枚举
  source_file.h      __FILE__ 截取文件名
  utils.h            errif 等工具
  common.h           DISALLOW_COPY_AND_MOVE

net/     TCP 网络层
  event_loop.h             事件循环：Loop / RunInLoop / QueueInLoop
  epoller.h                epoll 封装
  channel.h                fd 事件封装 + Tie 弱引用保护
  acceptor.h               监听 socket
  buffer.h                 三段式索引缓冲区
  tcp_connection.h         单个连接：读写 / 关闭 / 空闲超时 / 状态机
  tcp_server.h             服务器：连接表 + 线程池调度
  event_loop_thread_pool.h 子 Reactor 线程池（轮询分配）
  timer_queue.h            timerfd + 有序 set + id 索引

http/    HTTP 协议层
  http_request.h     请求 DTO
  http_response.h    响应 DTO + 序列化
  http_context.h     报文解析（有限状态机）
  http_connection.h  协议流程驱动
  http_server.h      服务器组装
  router.h           静态路由表（method + path → Handler）

test/    测试与压测入口
  http_server_test   压测入口：/ /hello /1k /16k /64k 路由
  timer_test         RunAfter / RunEvery / CancelTimer
  timed_close_test   GET 响应 + 空闲超时主动关闭
  asyncLog_test      异步日志落盘
```

---

## 性能

**环境**：WSL2 / AMD Ryzen 7 8845H（16 核）/ g++ 15.2 `-O3 -DNDEBUG` / 日志等级 `kDebug` / 电源策略「性能模式」

**配置**：`wrk -t12 -c500 -d30s --latency`，`/` 路由，15 字节正文，连续 3 次（每次间隔 10s）

| 次序 | QPS | 平均延迟 | P50 | P90 | P99 |
|---|---|---|---|---|---|
| 1 | 596,774 | 1.02 ms | 346 us | 2.80 ms | 6.11 ms |
| 2 | 592,470 | 1.05 ms | 332 us | 2.94 ms | 6.43 ms |
| 3 | 582,066 | 1.05 ms | 340 us | 2.96 ms | 6.39 ms |

**中位数 59.2 万 QPS，P50 340 us，离散度 ±1.3%。**

**连接数扫描**（`-t16`，15s）：

| 连接数 | QPS | 平均延迟 | P50 |
|---|---|---|---|
| 200 | 565,216 | 464 us | 209 us |
| 500 | **605,828** | 1.29 ms | 459 us |
| 800 | 604,054 | 1.76 ms | 844 us |

500 连接为当前配置的拐点：800 连接时 QPS 已不再增长（60.4 万 vs 60.6 万，基本持平），但 P50 从 459us 翻倍到 844us，属于过载信号。

**说明**：数据只反映「固定正文、单路由、无文件 IO」下的框架开销，不能直接与静态文件服务器对比。真实业务中 JSON 序列化、DB 查询等开销会远大于正文拷贝。

**关于日志等级**：上表在 `kDebug` 下测得（`test/http_server_test.cpp` 默认值），与旧数据（`kError`）相比 QPS 反而更高，说明日志前端格式化不是瓶颈——异步日志的前端格式化在各自线程完成，后端落盘由独立线程承担，不阻塞 IO 线程。

**复测注意**：压测前必须确保机器处于清洁环境（无后台高负载进程），否则数据不可比。实测中后台有高负载进程时，同一配置只能得到 16到22 万 QPS，且离散度扩大到 ±45%；系统负载回落到 `load average < 1` 后，数据稳定在 58到60 万、离散度 ±1.3%。

---

## 已知限制

- `net/` 层本身不含 TLS，仅支持明文 TCP；HTTPS 需在 `TcpConnection` 之上另加一层
- 未实现静态资源服务（文件 IO / MIME / 目录索引），路由只做内存中的 `(method, path)` 精确匹配
- 请求体仅按 `Content-Length` 界定，暂不支持 `Transfer-Encoding: chunked`
- 长连接无请求数上限，连接回收完全依赖空闲超时
- 异步日志在后端跟不上时 `buffers_` 会持续增长，暂无丢弃策略

---

## 环境要求

- Linux（依赖 `epoll` / `timerfd` / `eventfd` / `readv`）
- g++ 支持 C++17
- CMake >= 3.10
