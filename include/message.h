#ifndef _MESSAGE_H
#define _MESSAGE_H

#include <stddef.h>

#define PORT 9001
#define MAX_MESSAGE 1024

int send_message(int, const char*, size_t);
int recv_message(int, char*, size_t*);

#endif