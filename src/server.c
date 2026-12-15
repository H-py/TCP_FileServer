#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "message.h"

static void server_client(int client_fd)
{
    char text[MAX_MESSAGE + 1];
    size_t length;

    // 内层循环只负责当前客户端，一次收一条，再原样发回。
    while (1) {
        int result = recv_message(client_fd, text, &length);
        if (result == 0) break;
        if (result == -1) {
            perror("recv_message");
            break;
        }

        printf("收到 %zu 字节,内容为 %s\n", length, text);
        if (send_message(client_fd, text, length) == -1) {
            perror("send_message");
            break;
        }
    }
}

int main(int argc, char const *argv[])
{
    (void)argc;
    (void)argv;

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
