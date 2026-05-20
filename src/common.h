#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <stdint.h>

#define LINE_SIZE 1024
#define PATH_SIZE 512
#define NAME_SIZE 256
#define REPO_SERVER "server_files"
#define REPO_CLIENT "client_files"

int send_all(int fd, const void *buf, size_t len);
int recv_all(int fd, void *buf, size_t len);
int send_line(int fd, const char *line);
int recv_line(int fd, char *buf, size_t size);
int send_u64(int fd, uint64_t value);
int recv_u64(int fd, uint64_t *value);
int ensure_dir(const char *path);
int copy_file_to_socket(int fd, const char *path, uint64_t size);
int copy_socket_to_file(int fd, const char *path, uint64_t size);
int file_size(const char *path, uint64_t *size);
const char *base_name(const char *path);
int safe_join(char *out, size_t out_size, const char *dir, const char *name);
void append_history(const char *path, const char *text);
void print_file(const char *path);
void trim_newline(char *s);

#endif
