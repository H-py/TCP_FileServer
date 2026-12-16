#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/epoll.h>
#include <netinet/in.h>
#include <inttypes.h>
#include <dirent.h>
#include <sys/stat.h>
#include <string.h>
#include <signal.h>
#include <stdbool.h>
#include <fcntl.h>
#include "message.h"
#include "transfer.h"
#include "reactor.h"

static volatile sig_atomic_t running = 1;

/*
 * 记录进程收到的终止信号，让 epoll 主循环自行退出并回收连接。
 * 参数是信号编号；返回值无，函数只修改异步信号安全的标志位。
 */
static void stop_server(int signal_number) {
    (void)signal_number;
    running = 0;
}

/*
 * 创建 storage 工作目录、监听 TCP 9002 并启动 epoll Reactor。
 * Ctrl+C 或 SIGTERM 后清理所有连接。正常退出返回 0，启动或运行失败返回 1。
 */
int main(void) {
    struct sigaction action = {0};
    action.sa_handler = stop_server;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGINT, &action, NULL) < 0 || sigaction(SIGTERM, &action, NULL) < 0) {
        perror("sigaction");
        return 1;
    }

    if (mkdir("storage", 0700) < 0 && errno != EEXIST) {
        perror("mkdir storage");
        return 1;
    }
    int storage = open("storage", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (storage < 0 || fchdir(storage) < 0) {
        perror("open storage");
        if (storage >= 0) close(storage);
        return 1;
    }
    close(storage);

    int listener = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener < 0) { perror("socket"); return 1; }
    int reuse = 1;
    struct sockaddr_in address = {0};
    address.sin_family = AF_INET;
    address.sin_port = htons(PORT);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse) < 0 ||
        bind(listener, (struct sockaddr *)&address, sizeof address) < 0 ||
        listen(listener, SOMAXCONN) < 0) {
        perror("listen setup");
        close(listener);
        return 1;
    }

    printf("Reactor 文件服务监听 127.0.0.1:%d,连接上限 %d\n", PORT, CONNECTION_LIMIT);
    int result = reactor_run(listener, &running);
    close(listener);
    return result < 0 ? 1 : 0;
}