#include "message.h"
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>

/*
 * 循环发送 data 中的 size 字节，处理一次 send 只发送部分数据的情况。
 * fd 是已连接的阻塞套接字。成功返回 0，失败返回 -1 并设置 errno。
 */
static int send_all(int fd, const void *data, size_t size)
{
    const unsigned char *bytes = data;
    size_t sent = 0;
    while(sent < size){
        ssize_t n = send(fd, bytes + sent, size - sent, MSG_NOSIGNAL);
        if(n < 0){
            if(errno == EINTR) continue;
            return -1;
        }
        if(n == 0){
            errno = EPIPE;
            return -1;
        }
        sent += (size_t)n;
    }
    return 0;
}

/*
 * 从阻塞套接字 fd 精确读取 size 字节，写入容量足够的 data 缓冲区。
 * 读满返回 1，开始读取前对端已关闭返回 0，错误或中途断开返回 -1。
 * size 为 0 时直接返回 1，用于处理空消息。
 */
static int recv_exact(int fd, void *data, size_t size)
{
    unsigned char *bytes = data;
    size_t received = 0;
    while(received < size){
        ssize_t n = recv(fd, bytes + received, size - received, 0);
        if(n < 0){
            if(errno ==EINTR) continue;
            return -1;
        }
        if(n == 0){
            if(received == 0){
                return 0;
            }
            errno = EPROTO;
            return -1;
        }
        received += (size_t)n;
    }
    return 1;
}

/*
 * 向 fd 发送一条带 4 字节长度头的消息，正文取自 text 的前 length 字节。
 * 可发送二进制和空消息，length 不得超过 MAX_MESSAGE。
 * 成功返回 0，失败返回 -1。
 */
int send_message(int fd, const char *text, size_t length)
{
    if(length > MAX_MESSAGE){
        errno = EMSGSIZE;
        return -1;
    }

    uint32_t header = htonl((uint32_t)length);
    if(send_all(fd, &header, sizeof(header)) == -1){
        return -1;
    }

    return send_all(fd, text, length);
}

/*
 * 从 fd 接收一条完整消息，处理拆开的消息头和正文，避免读入下一条消息。
 * text 至少有 MAX_MESSAGE + 1 字节。成功后通过 length 输出正文长度并补零。
 * 成功返回 1，消息开始前正常断开返回 0，非法长度或不完整消息返回 -1。
 */
int recv_message(int fd, char *text, size_t *length)
{
    uint32_t header;
    int result = recv_exact(fd, &header, sizeof header);
    if(result != 1){
        return  result;
    }

    size_t size = ntohl(header);
    if(size > MAX_MESSAGE){
        errno = EMSGSIZE;
        return -1;
    }

    result = recv_exact(fd, text, size);
    if(result != 1){
        if(result == 0){
            errno = EPROTO;
        }
        return -1;
    }

    text[size] = '\0';
    *length = size;

    return 1;
}