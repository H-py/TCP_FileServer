#include "message.h"
#include <errno.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <stdint.h>
#include <sys/types.h>
#include <stddef.h>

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