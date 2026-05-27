#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#include <winsock2.h>
typedef SOCKET socket_t;
typedef int socklen_t;
#else
typedef int socket_t;
#endif

#define LINE_SIZE 1024
#define PATH_SIZE 512
#define NAME_SIZE 256
#define REPO_SERVER "server_files"
#define REPO_CLIENT "client_files"

int net_start(void);
void net_stop(void);
void socket_close(socket_t fd);
int socket_is_bad(socket_t fd);
int send_all(socket_t fd, const void *buf, size_t len);
int recv_all(socket_t fd, void *buf, size_t len);
int send_line(socket_t fd, const char *line);
int recv_line(socket_t fd, char *buf, size_t size);
int send_u64(socket_t fd, uint64_t value);
int recv_u64(socket_t fd, uint64_t *value);
int ensure_dir(const char *path);
int copy_file_to_socket(socket_t fd, const char *path, uint64_t size);
int copy_socket_to_file(socket_t fd, const char *path, uint64_t size);
int file_size(const char *path, uint64_t *size);
const char *base_name(const char *path);
int safe_join(char *out, size_t out_size, const char *dir, const char *name);
void append_history(const char *path, const char *text);
void print_file(const char *path);
void trim_newline(char *s);

#endif
