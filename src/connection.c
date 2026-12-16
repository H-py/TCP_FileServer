#define _GNU_SOURCE
#include "connection.h"
#include "message.h"
#include "transfer.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_FRAME_SIZE (sizeof(uint32_t) + MAX_MESSAGE)
#define MAX_FILE_SIZE (10ULL * 1024 * 1024 * 1024)
#define IO_BUDGET (64 * 1024)


// 输出缓冲区可压缩，因此只需检查剩余总容量，预留一整帧的回复空间。
bool connection_wants_read(const Connection *c) {
    return !c->peer_eof && c->input_length < INPUT_CAPACITY &&
           OUTPUT_CAPACITY - c->output_length >= MAX_FRAME_SIZE;
}

// 下载和目录遍历可能还要生成数据，即使当前没有待发字节也需监听可写事件。
bool connection_wants_write(const Connection *c) {
    return c->output_length || c->state == CONN_GET_SEND || c->state == CONN_LIST;
}

/*
 * 计算连接输出缓冲区当前可用的连续容量，必要时把剩余数据移到缓冲区起点。
 * c 是目标连接；返回值是压缩后可追加数据的字节数。
 */
static size_t output_space(Connection *c) {
    if (c->output_start) {
        if (c->output_length)
            memmove(c->output, c->output + c->output_start, c->output_length);
        c->output_start = 0;
    }
    return OUTPUT_CAPACITY - c->output_start - c->output_length;
}

/*
 * 把一条带 4 字节网络序长度头的消息追加到连接 c 的发送缓冲区。
 * data 可以包含任意二进制字节；length 不得超过 MAX_MESSAGE。
 * 成功返回 0，长度非法或缓冲区空间不足时返回 -1。
 */
static int queue_frame(Connection *c, const void *data, size_t length) {
    if (length > MAX_MESSAGE || output_space(c) < sizeof(uint32_t) + length) {
        return -1;
    }
    uint32_t header = htonl((uint32_t)length);
    size_t at = c->output_start + c->output_length;
    memcpy(c->output + at, &header, sizeof header);
    if (length) {
        memcpy(c->output + at + sizeof header, data, length);
    }
    c->output_length += sizeof header + length;
    return 0;
}

/*
 * 把以零结尾的状态或目录文本排入连接 c 的发送缓冲区，不发送结尾零字节。
 * text 是有效字符串；成功返回 0，缓冲区空间不足时返回 -1。
 */
static int queue_text(Connection *c, const char *text) {
    return queue_frame(c, text, strlen(text));
}

/*
 * 持续调用非阻塞 send 发送连接 c 的待发数据，记录部分发送后的剩余位置。
 * 成功发送完或暂时遇到 EAGAIN 时返回 0，连接或发送发生不可恢复错误时返回 -1。
 */
static int flush_output(Connection *c) {
    while (c->output_length) {
        ssize_t n = send(c->fd, c->output + c->output_start, c->output_length, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
            return -1;
        }
        if (n == 0) return -1;
        c->output_start += (size_t)n;
        c->output_length -= (size_t)n;
    }
    c->output_start = 0;
    return 0;
}

/*
 * 关闭连接当前的文件、目录和未完成上传临时文件，并重置业务状态。
 * c 是目标连接；remove_upload 为真时删除尚未提交的上传临时文件。
 */
static void clear_operation(Connection *c, bool remove_upload) {
    if (c->file) {
        fclose(c->file);
        c->file = NULL;
    }
    if (c->directory) {
        closedir(c->directory);
        c->directory = NULL;
    }
    if (remove_upload && c->temporary[0]) {
        unlink(c->temporary);
    }
    c->temporary[0] = '\0';
    c->remaining = 0;
    c->state = CONN_IDLE;
}

// 连接结束时撤销未完成的上传，避免留下临时文件。
void connection_cleanup(Connection *c) {
    clear_operation(c, true);
}



/*
 * 结束一次上传：刷新并关闭临时文件，成功后原子改名并排队 OK。
 * c 必须处于上传状态且文件已完整接收；I/O 或改名失败时排队 ERR。
 * 返回 0 表示回复已排队，缓冲区异常时返回 -1。
 */
static int finish_upload(Connection *c) {
    int failed = fclose(c->file) != 0;
    c->file = NULL;
    if (!failed && rename(c->temporary, c->name) == 0) {
        c->temporary[0] = '\0';
        c->state = CONN_IDLE;
        c->remaining = 0;
        return queue_text(c, "OK");
    }
    unlink(c->temporary);
    c->temporary[0] = '\0';
    c->state = CONN_IDLE;
    c->remaining = 0;
    return queue_text(c, "ERR 保存文件失败");
}

/*
 * 开始上传：解析「PUT 大小 文件名」、创建同目录临时文件并通知客户端 READY。
 * c 是客户端连接，payload/length 是已完整接收的命令正文。
 * 命令错误会排队 ERR 并返回 0；帧无法排入输出缓冲区时返回 -1。
 */
static int start_upload(Connection *c, unsigned char *payload, size_t length) {
    if (length <= 4 || memchr(payload, '\0', length)) {
        return queue_text(c, "ERR 上传命令无效");
    }
    char command[MAX_MESSAGE + 1];
    memcpy(command, payload + 4, length - 4);
    command[length - 4] = '\0';
    char *name = strchr(command, ' ');
    if (!name) {
        return queue_text(c, "ERR 缺少文件名");
    }
    *name++ = '\0';

    uint64_t size;
    if (parse_size(command, &size) < 0 || !valid_name(name)) {
        return queue_text(c, "ERR 文件名无效或大小超出限制");
    }
        
    int n = snprintf(c->temporary, sizeof c->temporary, ".upload-XXXXXX");
    if (n < 0 || (size_t)n >= sizeof c->temporary) {
        return -1;
    }
    int file = mkstemp(c->temporary);
    if (file < 0) {
        c->temporary[0] = '\0';
        return queue_text(c, "ERR 无法创建临时文件");
    }
    c->file = fdopen(file, "wb");
    if (!c->file) {
        close(file);
        unlink(c->temporary);
        c->temporary[0] = '\0';
        return queue_text(c, "ERR 无法打开临时文件");
    }

    strcpy(c->name, name);
    c->remaining = size;
    c->state = CONN_UPLOAD;
    if (queue_text(c, "READY") < 0) return -1;
    // 零字节文件不需要数据帧，但仍然执行正常的保存与确认流程。
    if (size == 0) {
        return finish_upload(c);
    }
    return 0;
}

/*
 * 开始下载：安全打开普通文件，排队 SIZE 消息并等待客户端 READY。
 * payload/length 是 GET 命令正文；错误通过 ERR 回复，成功返回 0。
 */
static int start_download(Connection *c, const unsigned char *payload, size_t length) {
    if (length <= 4 || memchr(payload, '\0', length)) return queue_text(c, "ERR 下载命令无效");
    char name[MAX_FILE_NAME + 1];
    size_t name_length = length - 4;
    if (name_length > MAX_FILE_NAME) return queue_text(c, "ERR 文件名无效");
    memcpy(name, payload + 4, name_length);
    name[name_length] = '\0';
    if (!valid_name(name)) return queue_text(c, "ERR 文件名无效");

    int fd = open(name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return queue_text(c, "ERR 文件不存在或不可读");
    struct stat info;
    if (fstat(fd, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size < 0 ||
        (uint64_t)info.st_size > MAX_FILE_SIZE) {
        close(fd);
        return queue_text(c, "ERR 文件类型无效或文件过大");
    }
    c->file = fdopen(fd, "rb");
    if (!c->file) {
        close(fd);
        return queue_text(c, "ERR 无法打开文件流");
    }
    strcpy(c->name, name);
    c->remaining = (uint64_t)info.st_size;
    c->state = CONN_GET_READY;
    char reply[64];
    snprintf(reply, sizeof reply, "SIZE %" PRIu64, c->remaining);
    return queue_text(c, reply);
}

/*
 * 处理一条已完整接收的上传数据帧，写入当前连接的临时文件。
 * 写入错误后继续丢弃剩余文件块，保证帧边界对齐，再向客户端报告错误。
 * 帧长度非法时返回 -1；成功接收或排队业务错误时返回 0。
 */
static int accept_upload_block(Connection *c, const unsigned char *data, size_t length) {
    if (!length || length > c->remaining) return -1;
    c->remaining -= length;
    if (c->state == CONN_UPLOAD_DISCARD) {
        if (c->remaining == 0) {
            c->state = CONN_IDLE;
            return queue_text(c, "ERR 写入文件失败");
        }
        return 0;
    }

    if (fwrite(data, 1, length, c->file) != length) {
        fclose(c->file);
        c->file = NULL;
        unlink(c->temporary);
        c->temporary[0] = '\0';
        c->state = CONN_UPLOAD_DISCARD;
        if (c->remaining == 0) {
            c->state = CONN_IDLE;
            return queue_text(c, "ERR 写入文件失败");
        }
        return 0;
    }
    if (c->remaining == 0) return finish_upload(c);
    return 0;
}

/*
 * 在输出缓冲区有空间时，推进一个 GET 数据块或一个 LIST 目录项。
 * 返回 1 表示状态已推进，0 表示当前无事可做，-1 表示 I/O 或缓冲区错误。
 */
static int pump_output(Connection *c) {
    if (c->state == CONN_GET_SEND) {
        if (c->remaining == 0) {
            if (fclose(c->file) != 0) {
                c->file = NULL;
                return -1;
            }
            c->file = NULL;
            c->state = CONN_GET_ACK;
            return 1;
        }
        if (output_space(c) < MAX_FRAME_SIZE) return 0;
        size_t amount = c->remaining > MAX_MESSAGE ? MAX_MESSAGE : (size_t)c->remaining;
        unsigned char block[MAX_MESSAGE];
        if (fread(block, 1, amount, c->file) != amount || queue_frame(c, block, amount) < 0)
            return -1;
        c->remaining -= amount;
        return 1;
    }

    if (c->state == CONN_LIST) {
        if (output_space(c) < MAX_FRAME_SIZE) return 0;
        // 每轮最多检查 64 个目录项，限制单个客户端占用事件循环的时间。
        for (int scanned = 0; scanned < 64; scanned++) {
            errno = 0;
            struct dirent *entry = readdir(c->directory);
            if (!entry) {
                int failed = errno != 0;
                closedir(c->directory);
                c->directory = NULL;
                c->state = CONN_IDLE;
                return queue_text(c, failed ? "ERR 读取目录失败" : "OK") < 0 ? -1 : 1;
            }
            if (!valid_name(entry->d_name)) continue;
            struct stat info;
            if (fstatat(dirfd(c->directory), entry->d_name, &info, AT_SYMLINK_NOFOLLOW) < 0 ||
                !S_ISREG(info.st_mode)) continue;

            char row[MAX_MESSAGE + 1];
            int n = snprintf(row, sizeof row, "FILE %jd %s", (intmax_t)info.st_size, entry->d_name);
            if (n < 0 || n > MAX_MESSAGE || queue_frame(c, row, (size_t)n) < 0) return -1;
            return 1;
        }
        return 1;
    }
    return 0;
}

/*
 * 处理连接 c 收到的一帧，根据连接状态解释正文并执行对应操作。
 * data 可为二进制文件块；length 是精确正文长度。协议错位或非法帧返回 -1。
 */
static int handle_frame(Connection *c, unsigned char *data, size_t length) {
    if (c->state == CONN_UPLOAD || c->state == CONN_UPLOAD_DISCARD)
        return accept_upload_block(c, data, length);

    if (c->state == CONN_GET_READY) {
        if (length >= 4 && memcmp(data, "ERR ", 4) == 0) {
            clear_operation(c, false);
            return 0;
        }
        if (length != 5 || memcmp(data, "READY", 5) != 0) return -1;
        c->state = CONN_GET_SEND;
        return 0;
    }

    if (c->state == CONN_GET_SEND && c->remaining == 0 &&
        length == 2 && memcmp(data, "OK", 2) == 0) {
        // 空文件的 READY 和 OK 可能在同一次 recv 中到达，允许连续解析。
        clear_operation(c, false);
        return 0;
    }
    if (c->state == CONN_GET_ACK) {
        if (length != 2 || memcmp(data, "OK", 2) != 0) return -1;
        clear_operation(c, false);
        return 0;
    }
    if (c->state != CONN_IDLE || memchr(data, '\0', length)) return -1;

    char command[MAX_MESSAGE + 1];
    memcpy(command, data, length);
    command[length] = '\0';
    if (strncmp(command, "PUT ", 4) == 0) {
        return start_upload(c, data, length);
    } 
    if (strncmp(command, "GET ", 4) == 0) {
        return start_download(c, data, length);
    }
    if (strcmp(command, "LIST") == 0) {
        c->directory = opendir(".");
        if (!c->directory) return queue_text(c, "ERR 无法打开目录");
        c->state = CONN_LIST;
        return 0;
    }
    if (strncmp(command, "DELETE ", 7) == 0) {
        const char *name = command + 7;
        struct stat info;
        if (!valid_name(name) || fstatat(AT_FDCWD, name, &info, AT_SYMLINK_NOFOLLOW) < 0 || !S_ISREG(info.st_mode)) {
                return queue_text(c, "ERR 文件不存在或名称无效");
            } 
        if (unlinkat(AT_FDCWD, name, 0) < 0) {
            return queue_text(c, "ERR 删除失败");
        }
        return queue_text(c, "OK");
    }
    return queue_text(c, "ERR 未知命令");
}

/*
 * 从连接输入缓冲区取出完整的长度头和正文，处理后移除已消费字节。
 * 不完整帧会留在缓冲区等待下一次 recv；非法长度或业务协议错位返回 -1。
 */
static int process_input(Connection *c) {
    while (c->input_length >= sizeof(uint32_t)) {
        uint32_t network_length;
        memcpy(&network_length, c->input, sizeof network_length);
        size_t length = ntohl(network_length);
        if (length > MAX_MESSAGE) return -1;
        size_t frame_length = sizeof(uint32_t) + length;
        if (c->input_length < frame_length) return 0;
        if (output_space(c) < MAX_FRAME_SIZE) return 0;

        if (handle_frame(c, c->input + sizeof(uint32_t), length) < 0) return -1;
        c->input_length -= frame_length;
        if (c->input_length)
            memmove(c->input, c->input + frame_length, c->input_length);
    }
    return 0;
}

/*
 * 非阻塞读取连接 c 的可用数据，处理半包并在预算范围内避免独占事件循环。
 * 正常读取、暂时无数据或检测到对端关闭返回 0（关闭状态写入 c）；错误返回 -1。
 */
int read_input(Connection *c) {
    size_t budget = IO_BUDGET;
    while (budget && c->input_length < INPUT_CAPACITY &&
           output_space(c) >= MAX_FRAME_SIZE) {
        size_t available = INPUT_CAPACITY - c->input_length;
        if (available > budget) available = budget;
        ssize_t n = recv(c->fd, c->input + c->input_length, available, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            return -1;
        }
        if (n == 0) {
            c->peer_eof = true;
            break;
        }
        c->input_length += (size_t)n;
        budget -= (size_t)n;
        if (process_input(c) < 0) return -1;
    }
    return process_input(c);
}

/*
 * 在有限预算内生成下载块或目录项，再尽可能发送输出并处理缓冲中的请求。
 * c 是目标连接；成功或遇到暂时背压返回 0，文件、协议或 socket 错误返回 -1。
 */
int service_connection(Connection *c) {
    for (int i = 0; i < 16; i++) {
        int progress = pump_output(c);
        if (progress < 0) return -1;
        if (progress == 0) break;
    }
    if (flush_output(c) < 0) return -1;
    if (process_input(c) < 0) return -1;

    // 输出空间刚释放时，继续推进少量工作；余下部分由下一次 EPOLLOUT 事件处理。
    for (int i = 0; i < 4; i++) {
        int progress = pump_output(c);
        if (progress < 0) return -1;
        if (progress == 0) break;
    }
    if (flush_output(c) < 0) return -1;

    if (c->peer_eof && c->state != CONN_IDLE && c->state != CONN_LIST) return -1;
    if (c->peer_eof && c->state == CONN_IDLE && c->output_length == 0) return -1;
    return 0;
}
