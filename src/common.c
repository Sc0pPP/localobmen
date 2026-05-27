#include "common.h"

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <winsock2.h>
#define open _open
#define read _read
#define write _write
#define close _close
#define O_RDONLY _O_RDONLY
#define O_WRONLY _O_WRONLY
#define O_CREAT _O_CREAT
#define O_TRUNC _O_TRUNC
#define S_ISREG(m) (((m) & _S_IFREG) == _S_IFREG)
typedef int ssize_t;
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

int net_start(void)
{
#ifdef _WIN32
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data);
#else
    return 0;
#endif
}

void net_stop(void)
{
#ifdef _WIN32
    WSACleanup();
#endif
}

void socket_close(socket_t fd)
{
#ifdef _WIN32
    closesocket(fd);
#else
    close(fd);
#endif
}

int socket_is_bad(socket_t fd)
{
#ifdef _WIN32
    return fd == INVALID_SOCKET;
#else
    return fd < 0;
#endif
}

int send_all(socket_t fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len > 0) {
        int part = len > 4096 ? 4096 : (int)len;
        ssize_t n = send(fd, p, part, 0);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int recv_all(socket_t fd, void *buf, size_t len)
{
    char *p = (char *)buf;
    while (len > 0) {
        int part = len > 4096 ? 4096 : (int)len;
        ssize_t n = recv(fd, p, part, 0);
        if (n <= 0) {
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

int send_line(socket_t fd, const char *line)
{
    if (send_all(fd, line, strlen(line)) < 0) {
        return -1;
    }
    return send_all(fd, "\n", 1);
}

int recv_line(socket_t fd, char *buf, size_t size)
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

int send_u64(socket_t fd, uint64_t value)
{
    uint64_t net = host_to_net64(value);
    return send_all(fd, &net, sizeof(net));
}

int recv_u64(socket_t fd, uint64_t *value)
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
#ifdef _WIN32
    if (_mkdir(path) == 0 || errno == EEXIST) {
#else
    if (mkdir(path, 0755) == 0 || errno == EEXIST) {
#endif
        return 0;
    }
    return -1;
}

int copy_file_to_socket(socket_t fd, const char *path, uint64_t size)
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

int copy_socket_to_file(socket_t fd, const char *path, uint64_t size)
{
    int out = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char buf[4096];
    uint64_t left = size;

    if (out < 0) {
        return -1;
    }

    while (left > 0) {
        size_t need = left < sizeof(buf) ? (size_t)left : sizeof(buf);
        int part = need > 4096 ? 4096 : (int)need;
        ssize_t n = recv(fd, buf, part, 0);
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
