#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <arpa/inet.h>
#include "message.h"

int main(int argc, char const *argv[])
{
    (void)argc;
    (void)argv;

    int fd;
    struct sockaddr_in server_addr;

    server_addr.sin_family = AF_INET;
    server_addr.sin_port = htons(PORT);
    inet_pton(AF_INET, "0.0.0.0", &server_addr.sin_addr.s_addr);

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

    puts("已连接.输入消息后按回车,输入 /quit 退出.");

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

        if (n > 0 && line[n - 1] == '\n') line[--n] = '\0';

        if (strcmp(line, "/quit") == 0) break;

        if (n > MAX_MESSAGE) {
            printf("每条消息最多 %d 字节,请重新输入.\n", MAX_MESSAGE);
            continue;
        }

        // 4. 先发出这一行，再等待服务端回传完整的一条消息。
        if (send_message(fd, line, (size_t)n) == -1) {
            perror("send_message");
            status = 1;
            break;
        }
        char reply[MAX_MESSAGE + 1];
        size_t length;
        int result = recv_message(fd, reply, &length);
        if (result != 1) {
            if (result == 0) puts("服务端已断开");
            else perror("recv_message");
            status = 1;
            break;
        }
        printf("回显 %zu 字节,内容为 %s\n", length, reply);
    }

    free(line);
    close(fd);
    
    return status;
}
