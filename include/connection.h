#ifndef _CONNECTION_H
#define _CONNECTION_H

#include <dirent.h>
#include <netinet/in.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "threadpool.h"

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
    Job job; // 每条连接复用一个任务，禁止重复提交
    int job_result; // 工作线程写入，Reactor 从完成队列取回后再读取。
    int fd; // 客户端 socket，非阻塞、CLOEXEC
    struct sockaddr_in peer;  // 保存接入时的对端地址，断开时仍可识别同一客户端。
    bool peer_eof; // 对端已关闭写端，仍可能有未发送完的输出缓冲。
    ConnectionState state; // 当前连接的协议状态机状态，决定下一步操作。
    unsigned char input[INPUT_CAPACITY]; // 接收缓冲区，可能包含半包或多条帧。
    size_t input_length; // 接收缓冲区中已接收的字节数，可能为 0。
    unsigned char output[OUTPUT_CAPACITY]; // 发送缓冲区，可能包含半包或多条帧。
    size_t output_start; // 发送缓冲区中已发送的字节数，可能为 0。
    size_t output_length; // 发送缓冲区中待发送的字节数，可能为 0。
    FILE *file; // 当前正在上传或下载的文件流，上传时为临时文件，下载时为存储目录下的文件。
    DIR *directory; // 当前正在遍历的目录流，LIST 命令时使用。
    uint64_t remaining; // 当前上传或下载的剩余字节数，可能为 0。
    char name[MAX_FILE_NAME + 1]; // 当前上传或下载的文件名，可能为空字符串。
    char temporary[64]; // 临时文件名，上传时使用，下载时为空字符串。
    struct Connection *previous; // 双向链表指针，Reactor 用于管理所有连接。
    struct Connection *next; // 双向链表指针，Reactor 用于管理所有连接。
} Connection;

// 根据缓冲区容量和传输进度判断是否需要继续监听读、写事件。
bool connection_wants_read(const Connection *c);
bool connection_wants_write(const Connection *c);

// 接收并解析可用数据，或推进业务并发送回复。返回 -1 时由 Reactor 断开连接。
int read_input(Connection *c);
int flush_output(Connection *c);

// Reactor 判断是否有完整帧或可推进的文件操作，再交由工作线程执行。
bool connection_needs_work(const Connection *c);
void connection_work(void *arg);

// 清理文件和目录资源，不关闭 socket，也不释放连接结构体。
void connection_cleanup(Connection *c);

#endif /* _CONNECTION_H */