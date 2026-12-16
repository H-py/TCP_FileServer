#ifndef _CONNECTION_H
#define _CONNECTION_H

#include <dirent.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define INPUT_CAPACITY 16384
#define OUTPUT_CAPACITY (64 * 1024)
#define MAX_FILE_NAME 240

/* 连接状态机：服务端需要记住每条连接当前走到哪一步，才能在不同连接间交替处理。 */
typedef enum {
    CONN_IDLE,
    CONN_UPLOAD,
    CONN_UPLOAD_DISCARD,
    CONN_GET_READY,
    CONN_GET_SEND,
    CONN_GET_ACK,
    CONN_LIST
} ConnectionState;

/* 每个客户端各自持有收发缓冲、文件传输进度和协议状态，
 * 因此一个客户端的半包或文件数据不会与另一个客户端混在一起。 */
typedef struct Connection {
    int fd;
    struct sockaddr_in peer;  // 保存接入时的对端地址，断开时仍可识别同一客户端。
    bool peer_eof;
    ConnectionState state;
    unsigned char input[INPUT_CAPACITY];
    size_t input_length;
    unsigned char output[OUTPUT_CAPACITY];
    size_t output_start;
    size_t output_length;
    FILE *file;
    DIR *directory;
    uint64_t remaining;
    char name[MAX_FILE_NAME + 1];
    char temporary[64];
    struct Connection *previous;
    struct Connection *next;
} Connection;

// 根据缓冲区容量和传输进度判断是否需要继续监听读、写事件。
bool connection_wants_read(const Connection *c);
bool connection_wants_write(const Connection *c);

// 接收并解析可用数据，或推进业务并发送回复。返回 -1 时由 Reactor 断开连接。
int read_input(Connection *c);
int service_connection(Connection *c);

// 清理文件和目录资源，不关闭 socket，也不释放连接结构体。
void connection_cleanup(Connection *c);

#endif /* _CONNECTION_H */