#ifndef _REACTOR_H
#define _REACTOR_H

#include <signal.h>

#define CONNECTION_LIMIT 256

// 管理所有客户端，直到 *running 变为 0。正常退出返回 0，失败返回 -1。
// listener 必须是非阻塞监听套接字，调用结束后仍由调用方关闭。
int reactor_run(int listener, const volatile sig_atomic_t *running);

#endif /* _REACTOR_H */