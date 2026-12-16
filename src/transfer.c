#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "transfer.h"

/*
 * 确保 path 目录存在，再打开目录，拒绝最终路径为符号链接的情况。
 * 成功返回目录描述符，由调用者 close。失败返回 -1，不改变当前目录。
 */
int open_directory(const char *path) {
    if (mkdir(path, 0700) < 0 && errno != EEXIST){
        return -1;
    }
    return open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
}

/*
 * 检查远端文件名 name，拒绝空名称、点开头、过长、控制字符和路径分隔符。
 * 合法返回 1，否则返回 0。name 必须是以零结尾的字符串。
 */
int valid_name(const char *name)
{
    // 
    if (!*name || *name == '.' || strlen(name) > MAX_NAME){
        return 0;
    }
    for (const unsigned char *p = (const unsigned char *)name; *p; p++){
        if (*p < 32 || *p == 127 || *p == '/' || *p == '\\'){
            return 0;
        }
    }
    return 1;
}

/*
 * 打开路径 path 对应的普通文件供上传或下载，并通过 size 输出文件字节数。
 * 拒绝符号链接及超出 MAX_FILE 的文件。成功返回文件流，由调用者 fclose。
 * 打开、检查或转换文件流失败时返回 NULL。
 */
FILE *open_source(const char *path, uint64_t *size)
{
    if(path == NULL || size == NULL){
        return NULL;
    }

    int file = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
    if (file < 0){
        return NULL;
    }

    struct stat info;
    if (fstat(file, &info) < 0 || !S_ISREG(info.st_mode) || info.st_size < 0 || (uint64_t)info.st_size > MAX_FILE){
        close(file);
        return NULL;
    }

    *size = (uint64_t)info.st_size;
    FILE *source = fdopen(file, "rb");
    if (!source){
        close(file);
    }
    return source;
}

/*
 * 把以零结尾的 text 作为一条命令或状态消息发送给套接字 fd。
 * 正文不包括结尾零字节，不能用来发送含零字节的文件块。
 * 成功返回 0，失败返回 -1。
 */
// 只有命令和状态消息才用 strlen。文件块必须按实际字节数处理。
int send_text(int fd, const char *text) {
    return send_message(fd, text, strlen(text));
}

/*
 * 从 fd 接收一条文本消息到 text，拒绝正文中夹带零字节。
 * text 至少有 MAX_MESSAGE + 1 字节。成功返回 1，正常断开返回 0，
 * 网络、协议或文本格式错误返回 -1。
 */
int recv_text(int fd, char *text)
{
    size_t length;
    int rc = recv_message(fd, text, &length);
    if (rc == 1 && strlen(text) != length){
        return -1;
    }
    return rc;
}

/*
 * 将十进制字符串 text 转为文件字节数，并通过 size 输出。
 * 接受 0，拒绝负数、溢出、额外字符及大于 MAX_FILE 的数值。
 * 转换成功返回 0，格式或范围无效返回 -1。
 */
int parse_size(const char *text, uint64_t *size) 
{
    if (*text < '0' || *text > '9'){
        return -1;
    }
    char *end;
    errno = 0;
    unsigned long long value = strtoull(text, &end, 10);
    // 溢出 / 残留字符 / 超上限
    if (errno || *end || value > MAX_FILE){
        return -1;
    }
    *size = value;
    return 0;
}

/*
 * 等待 fd 对端的状态消息，并与 expected（例如 READY 或 OK）比较。
 * 匹配返回 0，收到 ERR 时显示原因并返回 1，可继续使用连接。
 * 连接中断或收到其他内容返回 -1，调用者应关闭连接。
 */
int expect_reply(int fd, const char *expected) 
{
    char reply[MAX_MESSAGE + 1];
    if (recv_text(fd, reply) != 1){
        return -1;
    } 
    if (strcmp(reply, expected) == 0){
        return 0;
    } 
    if (strncmp(reply, "ERR ", 4) == 0) {
        fprintf(stderr, "%s\n", reply + 4);
        return 1;
    }
    return -1;
}

/*
 * 等待 fd 对端 READY 后，从 source 的当前位置分块发送 size 字节。
 * 上传时由客户端调用，下载时由服务端调用，不关闭 source 或 fd。
 * 收到保存成功的 OK 返回 0，对端报告 ERR 返回 1，传输异常返回 -1。
 */
// 上传时由客户端调用，下载时由服务端调用。
int send_file(int fd, FILE *source, uint64_t size) 
{
    int rc = expect_reply(fd, "READY");
    if (rc != 0){
        return rc;
    }

    char block[MAX_MESSAGE];
    uint64_t remaining = size;
    while (remaining > 0) {
        size_t want = remaining > MAX_MESSAGE ? MAX_MESSAGE : (size_t)remaining;
        size_t n = fread(block, 1, want, source);
        if (n != want){
            fprintf(stderr, "源文件读取失败或长度已改变\n");
            return -1;
        }
        if (send_message(fd, block, n) < 0){
            return -1;
        }
        remaining -= n;
    }
    // 即使所有数据都发完，也要等对方确认文件已保存。
    return expect_reply(fd, "OK");
}


/*
 * 通知 fd 对端 READY，接收 size 字节到当前目录的临时文件，完整后改名为 name。
 * name 须由调用者预先验证，size 须预先检查。成功时替换同名目标并返回 0。
 * 可回复的文件操作错误返回 1，中断或块格式异常返回 -1，普通失败会删除临时文件。
 * 不关闭 fd。上传时由服务端调用，下载时由客户端调用。
 */
// 下载时由客户端调用，上传时由服务端调用。
int receive_file(int fd, const char *name, uint64_t size) {
    char temp[] = ".transfer-XXXXXX";
    int file = mkstemp(temp);
    FILE *out = file < 0 ? NULL : fdopen(file, "wb");
    if (!out){
        if (file >= 0){
            close(file);
            unlink(temp);
        }
        perror("打开临时文件失败");
        return send_text(fd, "ERR 无法创建临时文件") < 0 ? -1 : 1;
    }
    if (send_text(fd, "READY") < 0){
        goto interrupted;
    }

    char block[MAX_MESSAGE + 1];
    uint64_t remaining = size;
    while (remaining > 0) {
        size_t n;
        if (recv_message(fd, block, &n) != 1 || n == 0 || n > remaining)
            goto interrupted;
        if (fwrite(block, 1, n, out) != n) {
            perror("写入失败");
            goto interrupted;
        }
        remaining -= n;
    }

    // fclose 也可能报告缓冲区写入错误。成功后才替换原有文件。
    if (fclose(out) != 0 || rename(temp, name) != 0) {
        perror("保存失败");
        unlink(temp);
        return send_text(fd, "ERR 保存文件失败") < 0 ? -1 : 1;
    }
    return send_text(fd, "OK");

interrupted:
    // 未读完的文件块不能当作下一条命令，调用者必须关闭本次连接。
    fclose(out);
    unlink(temp);
    return -1;
}
