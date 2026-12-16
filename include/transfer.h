#ifndef _TRANSFER_H
#define _TRANSFER_H

#include "message.h"
#include <stdint.h>
#include <stdio.h>

#define FILE_PORT 9001
#define MAX_NAME 240
#define MAX_FILE (10ULL * 1024 * 1024 * 1024)

// 远端文件名只允许单个名称，本地上传路径可以含目录。
int open_directory(const char *path);
int valid_name(const char *name);
FILE *open_source(const char *path, uint64_t *size);

int send_text(int fd, const char *text);
int recv_text(int fd, char *text);
int parse_size(const char *text, uint64_t *size);

// 返回 0 表示成功，1 表示操作失败但仍能继续，-1 表示需要断开连接。
int expect_reply(int fd, const char *expected);
int send_file(int fd, FILE *source, uint64_t size);
int receive_file(int fd, const char *name, uint64_t size);


#endif