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
#include <sys/signalfd.h>
#include <string.h>
#include <signal.h>
#include <stdbool.h>
#include <fcntl.h>
#include "message.h"
#include "transfer.h"
#include "reactor.h"


/*
 * 使用两次 fork 创建守护进程，成功时只有孙进程返回 0。
 * 原父进程和中间子进程直接退出，发生错误时当前进程返回 -1。
 * 保留 storage 工作目录和业务描述符，仅将标准输入、输出、错误转到 /dev/null。
 * 必须在线程池创建之前调用，调用后仍使用原有的信号退出和资源回收流程。
 */
static int become_daemon(void)
{
    if(fflush(NULL) == EOF){
        return -1;
    }

    pid_t pid = fork();
    if(pid < 0){
        return -1;
    }
    if(pid > 0){
        _exit(0);
    }

    if(setsid() < 0){
        return -1;
    }

    pid = fork();
    if(pid < 0){
        return -1;
    }
    if(pid > 0)
    {
        _exit(0);
    }

    umask(0077);

    int null_fd = open("/dev/null", O_RDWR);
    if(null_fd < 0){
        return -1;
    }

    if(null_fd <=STDERR_FILENO){
        int saved_fd = fcntl(null_fd, F_DUPFD_CLOEXEC, STDERR_FILENO + 1);
        int saved_errno = errno;
        close(null_fd);
        if(saved_errno < 0){
            errno = saved_errno;
            return -1;
        }
        null_fd = saved_fd;
    }
    for(int fd = STDIN_FILENO; fd <= STDERR_FILENO; fd++){
        if(dup2(null_fd, fd) < 0){
            int saved_errno = errno;
            close(null_fd);
            errno = saved_errno;
            return -1;
        }
    }
    return 0;
}

// 创建线程前屏蔽退出信号，工作线程会继承屏蔽集。
// 由 Reactor 监听 signalfd，避免信号落在工作线程时主循环仍睡在 epoll_wait 中。
static int create_signal_fd(void) {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    if (sigprocmask(SIG_BLOCK, &mask, NULL) < 0) {
        return -1;
    }
    return signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
}

/*
 * 创建 storage 工作目录、监听 TCP 9002 并启动 epoll Reactor。
 * Ctrl+C 或 SIGTERM 后清理所有连接。正常退出返回 0，启动或运行失败返回 1。
 */
int main(int argc, char **argv) {
    int background = (argc == 2) && (strcmp(argv[1], "-d") == 0);
    // printf("%d %d %d\n",background, argc, strcmp(argv[1], "-d"));
    if(argc != 1 && !background){
        fprintf(stderr, "用法:./bin/server [-d]\n");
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
    if (listener < 0) { 
        perror("socket"); 
        return 1; 
    }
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

    int signal_fd = create_signal_fd();
    if (signal_fd < 0) {
        perror("create_signal_fd");
        close(listener);
        return 1;
    }

    if (background && become_daemon() < 0) {
        perror("become_daemon");
        close(signal_fd);
        close(listener);
        return 1;
    }

    printf("Reactor 文件服务监听 127.0.0.1:%d,连接上限 %d\n", PORT, CONNECTION_LIMIT);
    int result = reactor_run(listener, signal_fd);
    close(signal_fd);
    close(listener);
    return result < 0 ? 1 : 0;
}