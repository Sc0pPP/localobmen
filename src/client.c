#include "common.h"

#ifdef _WIN32
#include <windows.h>
#define THREAD_RET DWORD WINAPI
#define THREAD_ID HANDLE
#define THREAD_CREATE(id, fn, arg) ((*(id) = CreateThread(NULL, 0, fn, arg, 0, NULL)) != NULL)
#define THREAD_JOIN(id) WaitForSingleObject(id, INFINITE)
#define MUTEX_TYPE CRITICAL_SECTION
#define MUTEX_INIT(m) InitializeCriticalSection(&(m))
#define MUTEX_LOCK(m) EnterCriticalSection(&(m))
#define MUTEX_UNLOCK(m) LeaveCriticalSection(&(m))
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#define THREAD_RET void *
#define THREAD_ID pthread_t
#define THREAD_CREATE(id, fn, arg) (pthread_create(id, NULL, fn, arg) == 0)
#define THREAD_JOIN(id) pthread_join(id, NULL)
#define MUTEX_TYPE pthread_mutex_t
#define MUTEX_INIT(m) ((void)0)
#define MUTEX_LOCK(m) pthread_mutex_lock(&(m))
#define MUTEX_UNLOCK(m) pthread_mutex_unlock(&(m))
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static volatile int running = 1;
static socket_t server_fd;
static MUTEX_TYPE download_mu;
static char next_download_name[NAME_SIZE];

static socket_t connect_to(const char *host, int port)
{
    socket_t fd;
    struct sockaddr_in addr;
    struct hostent *he = gethostbyname(host);

    if (!he) {
        return (socket_t)-1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_is_bad(fd)) {
        return (socket_t)-1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        socket_close(fd);
        return (socket_t)-1;
    }
    return fd;
}

static void receive_file(socket_t fd, const char *header)
{
    char name[NAME_SIZE];
    char save_name[NAME_SIZE];
    char path[PATH_SIZE];
    uint64_t size;

    if (sscanf(header, "FILE %255s", name) != 1 || recv_u64(fd, &size) < 0) {
        puts("Ошибка получения файла.");
        return;
    }

    MUTEX_LOCK(download_mu);
    if (next_download_name[0] != '\0') {
        snprintf(save_name, sizeof(save_name), "%s", next_download_name);
        next_download_name[0] = '\0';
    } else {
        snprintf(save_name, sizeof(save_name), "%s", name);
    }
    MUTEX_UNLOCK(download_mu);

    if (safe_join(path, sizeof(path), REPO_CLIENT, save_name) < 0 ||
        copy_socket_to_file(fd, path, size) < 0) {
        puts("Ошибка сохранения файла.");
        return;
    }

    printf("\nПолучен файл: %s\n> ", path);
    fflush(stdout);
}

static THREAD_RET receiver_thread(void *arg)
{
    socket_t fd = *(socket_t *)arg;
    char line[LINE_SIZE];

    while (running && recv_line(fd, line, sizeof(line)) == 0) {
        if (strncmp(line, "FILE ", 5) == 0) {
            receive_file(fd, line);
        } else if (strncmp(line, "MSG ", 4) == 0) {
            printf("\n%s\n> ", line + 4);
            fflush(stdout);
        } else {
            printf("\n%s\n> ", line);
            fflush(stdout);
        }
    }

    running = 0;
    return 0;
}

static void print_help(void)
{
    puts("Команды клиента:");
    puts("  msg <текст>                       отправить сообщение");
    puts("  users                             список пользователей");
    puts("  to <id> <текст>                   отправить сообщение пользователю");
    puts("  put <локальный_файл> [имя]         отправить файл серверу");
    puts("  putto <id> <файл> [имя]            отправить файл пользователю");
    puts("  get <файл_на_сервере> [имя]        скачать файл с сервера");
    puts("  help                               помощь");
    puts("  exit                               выход");
}

static void command_put(char *args)
{
    char local[PATH_SIZE];
    char remote[NAME_SIZE];
    char header[LINE_SIZE];
    uint64_t size;

    remote[0] = '\0';
    if (sscanf(args, "%511s %255s", local, remote) < 1) {
        puts("Использование: put <локальный_файл> [имя]");
        return;
    }
    if (remote[0] == '\0') {
        snprintf(remote, sizeof(remote), "%s", base_name(local));
    }
    if (file_size(local, &size) < 0) {
        puts("Не удалось открыть файл.");
        return;
    }

    snprintf(header, sizeof(header), "PUT %s", remote);
    if (send_line(server_fd, header) < 0 ||
        send_u64(server_fd, size) < 0 ||
        copy_file_to_socket(server_fd, local, size) < 0) {
        puts("Ошибка отправки файла.");
    }
}

static void command_putto(char *args)
{
    int id;
    char local[PATH_SIZE];
    char remote[NAME_SIZE];
    char header[LINE_SIZE];
    uint64_t size;

    remote[0] = '\0';
    if (sscanf(args, "%d %511s %255s", &id, local, remote) < 2) {
        puts("Использование: putto <id> <файл> [имя]");
        return;
    }
    if (remote[0] == '\0') {
        snprintf(remote, sizeof(remote), "%s", base_name(local));
    }
    if (file_size(local, &size) < 0) {
        puts("Не удалось открыть файл.");
        return;
    }

    snprintf(header, sizeof(header), "PUTTO %d %s", id, remote);
    if (send_line(server_fd, header) < 0 ||
        send_u64(server_fd, size) < 0 ||
        copy_file_to_socket(server_fd, local, size) < 0) {
        puts("Ошибка отправки файла.");
    }
}

static void command_get(char *args)
{
    char remote[NAME_SIZE];
    char local[NAME_SIZE];
    char header[LINE_SIZE];

    local[0] = '\0';
    if (sscanf(args, "%255s %255s", remote, local) < 1) {
        puts("Использование: get <файл_на_сервере> [имя]");
        return;
    }

    MUTEX_LOCK(download_mu);
    snprintf(next_download_name, sizeof(next_download_name), "%s", local[0] ? local : remote);
    MUTEX_UNLOCK(download_mu);

    snprintf(header, sizeof(header), "GET %s", remote);
    send_line(server_fd, header);
}

int main(int argc, char **argv)
{
    char line[LINE_SIZE];
    THREAD_ID receiver;
    int port;

    server_fd = (socket_t)-1;
    MUTEX_INIT(download_mu);

    if (argc != 3) {
        fprintf(stderr, "Использование: %s <host> <port>\n", argv[0]);
        return 1;
    }

#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    if (net_start() != 0) {
        fprintf(stderr, "Ошибка инициализации сети\n");
        return 1;
    }

    ensure_dir(REPO_CLIENT);
    port = atoi(argv[2]);
    server_fd = connect_to(argv[1], port);
    if (socket_is_bad(server_fd)) {
        perror("connect");
        net_stop();
        return 1;
    }

    if (!THREAD_CREATE(&receiver, receiver_thread, &server_fd)) {
        fprintf(stderr, "Не удалось создать поток приема\n");
        socket_close(server_fd);
        net_stop();
        return 1;
    }
    print_help();

    while (running) {
        printf("> ");
        fflush(stdout);
        if (!fgets(line, sizeof(line), stdin)) {
            break;
        }
        trim_newline(line);

        if (strncmp(line, "msg ", 4) == 0) {
            char out[LINE_SIZE];
            snprintf(out, sizeof(out), "MSG %s", line + 4);
            send_line(server_fd, out);
        } else if (strcmp(line, "users") == 0) {
            send_line(server_fd, "USERS");
        } else if (strncmp(line, "to ", 3) == 0) {
            int id;
            char text[LINE_SIZE];
            char out[LINE_SIZE + 32];
            if (sscanf(line + 3, "%d %1023[^\n]", &id, text) != 2) {
                puts("Использование: to <id> <текст>");
            } else {
                snprintf(out, sizeof(out), "TO %d %s", id, text);
                send_line(server_fd, out);
            }
        } else if (strncmp(line, "put ", 4) == 0) {
            command_put(line + 4);
        } else if (strncmp(line, "putto ", 6) == 0) {
            command_putto(line + 6);
        } else if (strncmp(line, "get ", 4) == 0) {
            command_get(line + 4);
        } else if (strcmp(line, "help") == 0) {
            print_help();
        } else if (strcmp(line, "exit") == 0) {
            send_line(server_fd, "EXIT");
            running = 0;
            break;
        } else if (line[0] != '\0') {
            puts("Неизвестная команда. help - список команд.");
        }
    }

    socket_close(server_fd);
    THREAD_JOIN(receiver);
    net_stop();
    return 0;
}
