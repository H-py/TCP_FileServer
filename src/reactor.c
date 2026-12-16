#define _GNU_SOURCE
#include "reactor.h"
#include "connection.h"
#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#define EVENT_BATCH 64

/* Reactor 持有监听 socket、epoll 实例和连接链表。 */
typedef struct {
    int epoll_fd;
    int listen_fd;
    unsigned connection_count;
    Connection *connections;
} Reactor;


/*
 * 为连接 c 计算 epoll 关注事件：有容量时读，有待发数据或传输任务时写。
 * r 是 Reactor；成功修改注册返回 0，epoll_ctl 失败返回 -1。
 */
static int update_interest(Reactor *r, Connection *c) {
    uint32_t events = EPOLLRDHUP;
    if (connection_wants_read(c)) {
        events |= EPOLLIN;
    }
    if (connection_wants_write(c)) {
        events |= EPOLLOUT;
    }
    struct epoll_event event = {.events = events, .data.ptr = c};
    return epoll_ctl(r->epoll_fd, EPOLL_CTL_MOD, c->fd, &event);
}

/* 在连接数更新后打印对端地址和 fd，便于区分同一 IP 的多个客户端。 */
static void log_connection(const Reactor *r, const Connection *c, const char *event) {
    char ip[INET_ADDRSTRLEN];
    const char *address = inet_ntop(AF_INET, &c->peer.sin_addr, ip, sizeof ip);
    printf("[客户端%s] %s:%u fd=%d 当前连接数=%u\n", event, address ? address : "未知地址",
           (unsigned)ntohs(c->peer.sin_port), c->fd, r->connection_count);
    fflush(stdout);
}

/*
 * 从 Reactor 双向链表删除连接，注销 epoll、清理未完成操作并关闭 socket。
 * r 和 c 分别是 Reactor 与待销毁连接；调用后 c 指针失效。
 */
static void remove_connection(Reactor *r, Connection *c) {
    epoll_ctl(r->epoll_fd, EPOLL_CTL_DEL, c->fd, NULL);
    if (c->previous) c->previous->next = c->next;
    else r->connections = c->next;
    if (c->next) c->next->previous = c->previous;
    if (r->connection_count) r->connection_count--;
    connection_cleanup(c);
    close(c->fd);
    log_connection(r, c, "断开");
    free(c);
}

/*
 * 接收当前就绪的客户端连接，设为非阻塞并注册到 epoll，最多接入 32 个。
 * r 是运行中的 Reactor；临时连接或注册失败时立即关闭，函数本身不返回错误。
 */
static void accept_connections(Reactor *r) {
    for (int i = 0; i < 32; i++) {
        struct sockaddr_in peer = {0};
        socklen_t peer_length = sizeof peer;
        int fd = accept4(r->listen_fd, (struct sockaddr *)&peer, &peer_length,
                         SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            if (errno != EAGAIN && errno != EWOULDBLOCK) perror("accept4");
            return;
        }
        if (r->connection_count >= CONNECTION_LIMIT) {
            close(fd);
            continue;
        }
        Connection *c = calloc(1, sizeof *c);
        if (!c) {
            close(fd);
            continue;
        }
        c->fd = fd;
        c->peer = peer;
        c->state = CONN_IDLE;
        // 注册成功才计入在线连接，避免注册失败时误报一次断开。
        struct epoll_event event = {.events = EPOLLIN | EPOLLRDHUP, .data.ptr = c};
        if (epoll_ctl(r->epoll_fd, EPOLL_CTL_ADD, fd, &event) < 0) {
            perror("epoll_ctl add client");
            close(fd);
            free(c);
            continue;
        }
        c->next = r->connections;
        if (c->next) c->next->previous = c;
        r->connections = c;
        r->connection_count++;

        log_connection(r, c, "连接");
    }
}

/*
 * 运行 Reactor 主循环，分发监听 socket 和客户端 socket 的可读、可写事件。
 * r 包含 epoll 和连接表；收到停止信号后返回 0，系统调用失败返回 -1。
 */
static int reactor_loop(Reactor *r, const volatile sig_atomic_t *running) {
    struct epoll_event events[EVENT_BATCH];
    while (*running) {
        int count = epoll_wait(r->epoll_fd, events, EVENT_BATCH, -1);
        if (count < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        for (int i = 0; i < count; i++) {
            if (events[i].data.ptr == r) {
                accept_connections(r);
                continue;
            }
            Connection *c = events[i].data.ptr;
            uint32_t flags = events[i].events;
            int failed = (flags & EPOLLERR) != 0;
            if (!failed && (flags & (EPOLLIN | EPOLLRDHUP | EPOLLHUP))) {
                failed = read_input(c) < 0;
            }
            // 读事件也可能生成 READY 等回复，同一轮只推进一次发送。
            if (!failed && (flags & (EPOLLIN | EPOLLOUT | EPOLLRDHUP | EPOLLHUP))) {
                failed = service_connection(c) < 0;
            }
            if (!failed && update_interest(r, c) < 0) {
                failed = 1;
            }
            if (failed) {
                remove_connection(r, c);
            } 
        }
    }
    return 0;
}

// 创建 epoll、注册监听套接字并运行事件循环。退出时统一回收客户端和 epoll。
int reactor_run(int listener, const volatile sig_atomic_t *running) {
    Reactor reactor = {.epoll_fd = epoll_create1(EPOLL_CLOEXEC), .listen_fd = listener};
    if (reactor.epoll_fd < 0) {
        perror("epoll_create1");
        return -1;
    }
    struct epoll_event event = {.events = EPOLLIN, .data.ptr = &reactor};
    if (epoll_ctl(reactor.epoll_fd, EPOLL_CTL_ADD, listener, &event) < 0) {
        perror("epoll_ctl add listener");
        close(reactor.epoll_fd);
        return -1;
    }

    int result = reactor_loop(&reactor, running);
    if (result < 0) perror("epoll_wait");
    while (reactor.connections) {
        remove_connection(&reactor, reactor.connections);
    }
    close(reactor.epoll_fd);
    return result;
}
