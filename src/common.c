#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

int send_all(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len > 0) {
        ssize_t n = send(fd, p, len, 0);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int recv_all(int fd, void *buf, size_t len)
{
    char *p = (char *)buf;
    while (len > 0) {
        ssize_t n = recv(fd, p, len, 0);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int send_line(int fd, const char *line)
{
    if (send_all(fd, line, strlen(line)) < 0) {
        return -1;
    }
    return send_all(fd, "\n", 1);
}

int recv_line(int fd, char *buf, size_t size)
{
    size_t used = 0;
    char ch;

    if (size == 0) {
        return -1;
    }

    while (used + 1 < size) {
        ssize_t n = recv(fd, &ch, 1, 0);
        if (n <= 0) {
            return -1;
        }
        if (ch == '\n') {
            buf[used] = '\0';
            return 0;
        }
        buf[used++] = ch;
    }

    buf[used] = '\0';
    return 0;
}

static uint64_t host_to_net64(uint64_t value)
{
    uint64_t high = htonl((uint32_t)(value >> 32));
    uint64_t low = htonl((uint32_t)(value & 0xffffffffu));
    return (low << 32) | high;
}

static uint64_t net_to_host64(uint64_t value)
{
    uint64_t high = ntohl((uint32_t)(value >> 32));
    uint64_t low = ntohl((uint32_t)(value & 0xffffffffu));
    return (low << 32) | high;
}

int send_u64(int fd, uint64_t value)
{
    uint64_t net = host_to_net64(value);
    return send_all(fd, &net, sizeof(net));
}

int recv_u64(int fd, uint64_t *value)
{
    uint64_t net;
    if (recv_all(fd, &net, sizeof(net)) < 0) {
        return -1;
    }
    *value = net_to_host64(net);
    return 0;
}

int ensure_dir(const char *path)
{
    if (mkdir(path, 0755) == 0 || errno == EEXIST) {
        return 0;
    }
    return -1;
}

int copy_file_to_socket(int fd, const char *path, uint64_t size)
{
    int in = open(path, O_RDONLY);
    char buf[4096];
    uint64_t left = size;

    if (in < 0) {
        return -1;
    }

    while (left > 0) {
        size_t need = left < sizeof(buf) ? (size_t)left : sizeof(buf);
        ssize_t n = read(in, buf, need);
        if (n <= 0 || send_all(fd, buf, (size_t)n) < 0) {
            close(in);
            return -1;
        }
        left -= (uint64_t)n;
    }

    close(in);
    return 0;
}

int copy_socket_to_file(int fd, const char *path, uint64_t size)
{
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char buf[4096];
    uint64_t left = size;

    if (out < 0) {
        return -1;
    }

    while (left > 0) {
        size_t need = left < sizeof(buf) ? (size_t)left : sizeof(buf);
        ssize_t n = recv(fd, buf, need, 0);
        if (n <= 0 || write(out, buf, (size_t)n) != n) {
            close(out);
            return -1;
        }
        left -= (uint64_t)n;
    }

    close(out);
    return 0;
}

int file_size(const char *path, uint64_t *size)
{
    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode)) {
        return -1;
    }
    *size = (uint64_t)st.st_size;
    return 0;
}

const char *base_name(const char *path)
{
    const char *p = strrchr(path, '/');
    return p ? p + 1 : path;
}

int safe_join(char *out, size_t out_size, const char *dir, const char *name)
{
    if (strstr(name, "..") || strchr(name, '/')) {
        return -1;
    }
    if (snprintf(out, out_size, "%s/%s", dir, name) >= (int)out_size) {
        return -1;
    }
    return 0;
}

void append_history(const char *path, const char *text)
{
    FILE *f = fopen(path, "a");
    if (!f) {
        return;
    }
    fprintf(f, "%s\n", text);
    fclose(f);
}

void print_file(const char *path)
{
    FILE *f = fopen(path, "r");
    char line[LINE_SIZE];

    if (!f) {
        puts("История пуста.");
        return;
    }

    while (fgets(line, sizeof(line), f)) {
        fputs(line, stdout);
    }
    fclose(f);
}

void trim_newline(char *s)
{
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) {
        s[--n] = '\0';
    }
}
