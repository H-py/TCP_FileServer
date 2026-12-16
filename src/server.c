#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <inttypes.h>
#include <dirent.h>
#include <sys/stat.h>
#include <string.h>
#include "message.h"
#include "transfer.h"

/*
 * 处理 fd 客户端的上传请求，将可修改的 args 按「字节数 文件名」解析。
 * 校验参数后接收文件到 storage。此函数会把参数中的第一个空格改为零字节。
 * 返回 0 表示处理或错误回复成功，1 表示文件操作失败但连接可用，-1 表示需断开。
 */
// PUT 的参数是「字节数 文件名」。只切开第一个空格，保留文件名中的空格。
static int handle_put(int fd, char *args) {
    char *name = strchr(args, ' ');
    if (!name){
        return send_text(fd, "ERR 缺少文件名");
    }
    *name++ = '\0';
    uint64_t size;
    if (parse_size(args, &size) < 0 || !valid_name(name)){
        return send_text(fd, "ERR 文件名无效或大小超出限制");
    }
    return receive_file(fd, name, size);
}

/*
 * 处理下载请求，打开 name 文件，先向 fd 发送 SIZE，再分块发送内容。
 * 返回 0 表示处理或错误回复成功，1 表示对端拒绝接收或保存失败，-1 表示需断开。
 * 文件流由本函数关闭，套接字由调用者管理。
 */
static int handle_get(int fd, const char *name) {
    if (!valid_name(name)){
        return send_text(fd, "ERR 文件名无效");
    } 

    uint64_t size;
    FILE *source = open_source(name, &size);
    if (!source){
        return send_text(fd, "ERR 文件不存在、不可读或过大");
    } 

    char reply[64];
    snprintf(reply, sizeof reply, "SIZE %" PRIu64, size);
    int rc = send_text(fd, reply);
    if (rc == 0){
        rc = send_file(fd, source, size);
    }
    fclose(source);
    return rc;
}

/*
 * 遍历当前存储目录，向 fd 逐条发送普通文件的名称、字节数和 FILE 类型标记。
 * 隐藏文件、子目录及符号链接会被略过，最后发送 OK 或 ERR 表示列表结束。
 * 回复成功返回 0，网络发送失败返回 -1。
 */
static int handle_list(int fd) {
    DIR *dir = opendir(".");
    if (!dir){
        return send_text(fd, "ERR 无法打开目录");
    }
    int rc;
    while (1) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            rc = send_text(fd, errno ? "ERR 读取目录失败" : "OK");
            break;
        }
        const char *name = entry->d_name;
        struct stat info;
        // 略过隐藏的临时文件、子目录和符号链接。
        if (!valid_name(name) || lstat(name, &info) < 0 || !S_ISREG(info.st_mode)){
            continue;
        } 
        char row[MAX_MESSAGE + 1];
        snprintf(row, sizeof row, "FILE %jd %s", (intmax_t)info.st_size, name);
        rc = send_text(fd, row);
        if (rc < 0) break;
    }
    closedir(dir);
    return rc;
}

/*
 * 校验 name 并删除当前目录中的同名普通文件，向 fd 回复 OK 或 ERR。
 * 返回值表示回复是否发送成功，成功为 0，失败为 -1，删除结果由回复内容说明。
 */
static int handle_delete(int fd, const char *name) {
    struct stat info;
    if (!valid_name(name) || lstat(name, &info) < 0 || !S_ISREG(info.st_mode)){
        return send_text(fd, "ERR 文件不存在或名称无效");
    }
    if (unlink(name) < 0){
        return send_text(fd, "ERR 删除失败");
    }
    return send_text(fd, "OK");
}

/*
 * 循环读取 fd 客户端的命令，分发给上传、下载、列表和删除处理函数。
 * 普通业务错误后继续接收命令，连接断开或传输异常时返回。
 * 不关闭 fd，由 main 在函数返回后统一关闭。
 */
static void server_client(int client_fd)
{
    char command[MAX_MESSAGE + 1];

    // 内层循环只负责当前客户端，一次收一条，再原样发回。
    while (1) {
        int rc = recv_text(client_fd, command);
        if(rc < 0){
            break;
        }
        if(rc == 0){
            return;
        }
        if(strncmp(command, "PUT ", 4) == 0){
            rc = handle_put(client_fd, command + 4);
        }else if(strncmp(command, "GET ", 4) == 0){
            rc = handle_get(client_fd, command + 4);
        }else if(strcmp(command, "LIST") == 0){
            rc = handle_list(client_fd);
        }else if(strncmp(command, "DELETE ", 7) == 0){
            rc = handle_delete(client_fd, command + 7);
        }else{
            rc = send_text(client_fd, "ERR 未知命令");
        }
        if(rc < 0){
            break;
        }
    }
    fprintf(stderr, "连接异常或文件传输中断\n");
}

int main(int argc, char const *argv[])
{
    (void)argc;
    (void)argv;

    int dir = open_directory("storage");
    if(dir < 0 || fchdir(dir) < 0){
        perror("storage");
        if(dir > 0){
            close(dir);
        }
        return 1;
    }

    int listen_fd, temp_result;
    struct sockaddr_in socket_addr, client_addr;
    socket_addr.sin_family = AF_INET;
    socket_addr.sin_port = htons(PORT);
    inet_pton(AF_INET, "0.0.0.0", &socket_addr.sin_addr.s_addr);

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if(listen_fd == -1){
        perror("server socket");
        exit(EXIT_FAILURE);
    }

    socklen_t sockadrr_len = sizeof(socket_addr);
    temp_result = bind(listen_fd, (struct sockaddr*)&socket_addr, sockadrr_len);
    if(temp_result == -1){
        perror("server bind");
        close(listen_fd);
        exit(EXIT_FAILURE);
    }

    temp_result = listen(listen_fd, 10);
    if(temp_result == -1){
        perror("server listen");
        close(listen_fd);
        exit(EXIT_FAILURE);
    }

    socklen_t clientaddr_len = sizeof(client_addr);
    while(1){
        int client_fd = accept(listen_fd, (struct sockaddr*)&client_addr, &clientaddr_len);
        if(client_fd == -1){
            if(errno == EINTR || errno == ECONNABORTED) continue;
            perror("accept");
            close(listen_fd);
            exit(EXIT_FAILURE);
        }
        printf("connect client addr: %s, port: %d\n", inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
        server_client(client_fd);
        close(client_fd);
        printf("disconnect client addr: %s, port: %d\n", inet_ntoa(client_addr.sin_addr), ntohs(client_addr.sin_port));
    }

    return 0;
}
