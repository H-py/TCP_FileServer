#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#include <inttypes.h>
#include "message.h"
#include "transfer.h"

/*
 * 打开本地 path 文件，提取基本名，通过 fd 向服务端上传并显示结果。
 * 自动关闭本地文件。成功返回 0，本地或服务端业务错误返回 1，需断开时返回 -1。
 */
static int upload(int fd, const char *path) {
    // 本地路径可以是 ../notes/a.txt，只把 a.txt 交给服务端。
    const char *slash = strrchr(path, '/');
    const char *name = slash ? slash + 1 : path;

    if (!valid_name(name)) { 
        puts("文件名无效"); 
        return 1; 
    }

    uint64_t size;
    FILE *source = open_source(path, &size);
    if (!source){ 
        puts("本地文件不存在、不可读或过大"); 
        return 1; 
    }

    char command[MAX_MESSAGE + 1];
    snprintf(command, sizeof command, "PUT %" PRIu64 " %s", size, name);
    int rc = send_text(fd, command);
    if (rc == 0){
        rc = send_file(fd, source, size);
    } 
    fclose(source);
    if (rc == 0){
        printf("上传成功，%s 共 %" PRIu64 " 字节\n", name, size);
    } 
    return rc;
}

/*
 * 通过 fd 下载远端 name 文件，保存到 downloads 目录，结束后恢复原工作目录。
 * 成功时替换已有下载副本。成功返回 0，业务错误返回 1，连接等异常返回 -1。
 */
static int download(int fd, const char *name)
{
    if (!valid_name(name)){
        puts("文件名无效"); 
        return 1; 
    }
    char command[MAX_MESSAGE + 1];
    snprintf(command, sizeof command, "GET %s", name);
    if (send_text(fd, command) < 0){
        return -1;
    }

    char reply[MAX_MESSAGE + 1];
    if (recv_text(fd, reply) != 1){
        return -1;
    } 
    if (strncmp(reply, "ERR ", 4) == 0){ 
        puts(reply + 4); 
        return 1; 
    }
    uint64_t size;
    if (strncmp(reply, "SIZE ", 5) != 0 || parse_size(reply + 5, &size) < 0){
        return -1;
    } 

    // 单线程客户端临时进入下载目录，结束后恢复，后续 put 仍按原路径找文件。
    int cwd = open(".", O_RDONLY | O_DIRECTORY);
    int dir = open_directory("downloads");
    if (cwd < 0 || dir < 0 || fchdir(dir) < 0) {
        if (cwd >= 0){
            close(cwd);
        } 
        if (dir >= 0){
            close(dir);
        } 
        puts("无法进入下载目录");
        return send_text(fd, "ERR 无法进入下载目录") < 0 ? -1 : 1;
    }
    close(dir);

    int rc = receive_file(fd, name, size);
    if (fchdir(cwd) < 0){ 
        perror("恢复工作目录"); 
        rc = -1; 
    }
    close(cwd);
    if (rc == 0){
        printf("下载成功,downloads/%s 共 %" PRIu64 " 字节\n", name, size);
    } 
    return rc;
}

/*
 * 向 fd 发送 LIST，逐条显示文件信息，读到 OK 或 ERR 后结束。
 * 成功返回 0，服务端业务错误返回 1，连接中断或响应异常返回 -1。
 */
static int list_files(int fd)
{
    if (send_text(fd, "LIST") < 0){
        return -1;
    } 
    puts("类型 字节数 文件名");
    char row[MAX_MESSAGE + 1];
    while (recv_text(fd, row) == 1) {
        if (strcmp(row, "OK") == 0){
            return 0;
        }
        if (strncmp(row, "ERR ", 4) == 0){
            puts(row + 4); 
            return 1; 
        }
        if (strncmp(row, "FILE ", 5) != 0){
            return -1;
        } 
        puts(row);
    }
    return -1;
}

/*
 * 请求 fd 服务端删除 name 对应的远端文件，不删除本地文件。
 * 成功返回 0，名称无效或服务端拒绝返回 1，连接或响应异常返回 -1。
 */
static int delete_file(int fd, const char *name) 
{
    if (!valid_name(name)){
        puts("文件名无效"); 
        return 1; 
    }
    char command[MAX_MESSAGE + 1];
    snprintf(command, sizeof command, "DELETE %s", name);
    if (send_text(fd, command) < 0){
        return -1;
    }
    int rc = expect_reply(fd, "OK");
    if (rc == 0){
        puts("远端文件已删除");
    }
    return rc;
}

int main(int argc, char const *argv[])
{
    (void)argc;
    (void)argv;

    int fd;
    struct sockaddr_in server_addr;

    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(PORT);
    inet_pton(AF_INET, "127.0.0.1", &server_addr.sin_addr.s_addr);

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if(fd == -1){
        perror("client socket");
        return 1;
    }

    if(connect(fd, (struct sockaddr*)&server_addr, sizeof server_addr) == -1){
        perror("client connect");
        close(fd);
        return 1;
    }

    puts("支持 put 本地路径、get 文件名、ls、rm 文件名、/quit");

    char *line = NULL;
    size_t capacity = 0;
    int status = 0;

    while(1){
        printf(">");
        fflush(stdout);
        ssize_t n = getline(&line, &capacity, stdin);
        if (n == -1){
            if (ferror(stdin)) {
                perror("getline");
                status = 1;
            }
            break;
        }

        line[strcspn(line, "\r\n")] = '\0';

        if (strcmp(line, "/quit") == 0) break;

        int rc;

        if(strncmp(line, "put ", 4) == 0){
            rc = upload(fd, line + 4);
        }else if(strncmp(line, "get ", 4) == 0){
            rc = download(fd, line + 4);
        }else if(strcmp(line, "ls") == 0){
            rc = list_files(fd);
        }else if(strncmp(line, "rm ", 3) == 0){
            rc = delete_file(fd, line + 3);
        }else{
            puts("命令无效"); 
            status = 1; 
            continue;
        }

        if(rc != 0){
            status = 1;
        }
        if(rc < 0){
            fprintf(stderr, "连接中断或消息异常，请重新连接\n");
            break;
        }

    }

    free(line);
    close(fd);
    
    return status;
}
