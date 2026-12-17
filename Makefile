CC := gcc
CFLAGS := -Wall -Wextra -g -I./include
LDFLAGS := -pthread

BIN := bin

COMMON_SRCS := src/message.c src/transfer.c src/reactor.c src/connection.c src/threadpool.c
SRV_SRCS := src/server.c $(COMMON_SRCS)
CLI_SRCS := client/client.c $(COMMON_SRCS)

SRV_OBJS := $(SRV_SRCS:.c=.o)
CLI_OBJS := $(CLI_SRCS:.c=.o)
OBJS := $(SRV_OBJS) $(CLI_OBJS)

all: $(BIN)/server $(BIN)/client

$(BIN)/server: $(SRV_OBJS) | $(BIN)
	$(CC) -o $@ $^ $(LDFLAGS)

$(BIN)/client: $(CLI_OBJS) | $(BIN)
	$(CC) -o $@ $^ $(LDFLAGS)

$(BIN):
	mkdir -p $@

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJS): include/message.h

clean:
	rm -rf $(BIN) $(OBJS)

.PHONY: all clean