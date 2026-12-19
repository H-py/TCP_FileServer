# TCP_FileServer

Linux 下的 TCP 文件服务器，支持多个客户端上传、下载、查看和删除文件。

## 项目结构

```text
TCP_FileServer/
├── Makefile              编译并链接服务端和客户端
├── README.md
├── myfile.txt            本地文件，可用于试传
├── config/               预留目录，当前启动参数由源码常量指定
├── tests/                测试代码，独立于根目录的构建目标
│   ├── Makefile          测试用构建规则
│   ├── test_threadpool.c 线程池测试
│   └── test_reactor.py   TCP 客户端与服务端交互测试
├── client/
│   └── client.c          客户端入口、命令解析和文件操作
├── include/              模块接口、结构体和常量
│   ├── message.h         帧大小、端口和消息收发接口
│   ├── transfer.h        文件限制、传输和应答接口
│   ├── reactor.h         事件循环入口、连接上限和工作线程数
│   ├── connection.h      单个连接的状态、缓冲区及任务
│   └── threadpool.h      Job 任务和 Pool 线程池
├── src/
│   ├── server.c          服务端入口、监听、信号和守护进程
│   ├── reactor.c         epoll 事件分发、连接管理和任务调度
│   ├── connection.c      帧解析、文件操作状态机和非阻塞收发
│   ├── threadpool.c      工作线程、待执行队列、完成队列和通知
│   ├── message.c         阻塞式消息收发，供客户端使用
│   └── transfer.c        文件名校验、大小解析、分块传输和应答
├── bin/                  make 生成的 server 和 client
├── storage/              服务端保存文件的位置
└── downloads/            客户端保存下载副本的位置
```

## 使用方法

在 Ubuntu 上安装 GCC 和 Make 后，打开两个终端，都进入项目根目录。

**终端一：** 编译并启动服务端，默认监听 `127.0.0.1:9001`。

```bash
make
./bin/server
```

**终端二：** 运行 `./bin/client`，连接后可输入以下命令：

| 命令 | 作用 |
| --- | --- |
| `put myfile.txt` | 上传本地文件 |
| `ls` | 查看服务端文件列表 |
| `get myfile.txt` | 下载文件到 `downloads/` |
| `rm myfile.txt` | 删除服务端上的文件 |
| `/quit` | 退出客户端 |

前台服务端按 `Ctrl+C` 停止。如需后台运行，改用 `./bin/server -d` 启动。停止后台服务时，用 `ss -ltnp 'sport = :9001'` 查看服务端 PID，再执行 `kill -TERM PID`，将 `PID` 换成实际进程号。

## 项目核心技术

| 技术 | 在项目中的作用 |
| --- | --- |
| TCP Socket 与消息分帧 | 每条消息用 4 字节长度头标明正文大小，接收端按长度拆分或拼接消息，处理粘包和半包。 |
| Reactor、epoll 与非阻塞 I/O | 主线程监听多个客户端，按事件处理连接和数据收发，无需为每个客户端创建线程。 |
| pthread 线程池 | 4 个工作线程处理请求和文件读写，互斥锁保护任务队列，条件变量唤醒空闲线程。 |
| eventfd | 工作线程把任务放入完成队列后通知主线程，由主线程发送响应。 |
| 文件分块传输 | 每帧最多传输 1024 字节文件数据。上传时先写临时文件，接收完整后再改名。 |
| 守护进程与信号处理 | 后台模式通过两次 `fork()` 和 `setsid()` 脱离终端。主线程通过 `signalfd` 接收退出信号，等待已提交任务完成后释放资源。 |