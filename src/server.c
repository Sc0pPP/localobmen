#include "common.h"

#ifdef _WIN32
#include <windows.h>
#define THREAD_RET DWORD WINAPI
#define THREAD_ID HANDLE
#define THREAD_CREATE(id, fn, arg) (*(id) = CreateThread(NULL, 0, fn, arg, 0, NULL), *(id) != NULL)
#define THREAD_DETACH(id) CloseHandle(id)
#define THREAD_JOIN(id) WaitForSingleObject(id, INFINITE)
#define MUTEX_TYPE CRITICAL_SECTION
#define MUTEX_INIT(m) InitializeCriticalSection(&(m))
#define MUTEX_LOCK(m) EnterCriticalSection(&(m))
#define MUTEX_UNLOCK(m) LeaveCriticalSection(&(m))
#else
#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <unistd.h>
#define THREAD_RET void *
#define THREAD_ID pthread_t
#define THREAD_CREATE(id, fn, arg) (pthread_create(id, NULL, fn, arg) == 0)
#define THREAD_DETACH(id) pthread_detach(id)
#define THREAD_JOIN(id) pthread_join(id, NULL)
#define MUTEX_TYPE pthread_mutex_t
#define MUTEX_INIT(m) ((void)0)
#define MUTEX_LOCK(m) pthread_mutex_lock(&(m))
#define MUTEX_UNLOCK(m) pthread_mutex_unlock(&(m))
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_CLIENTS 32
#define SERVER_HISTORY "server_history.txt"

typedef struct {
    socket_t fd;
    int id;
    int active;
    char addr[64];
} Client;

static Client clients[MAX_CLIENTS];
static MUTEX_TYPE clients_mu;
static volatile int running = 1;
static socket_t listen_fd;
static int next_id = 1;

static Client *find_client(int id)
{
    int i;
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active && clients[i].id == id) {
            return &clients[i];
        }
    }
    return NULL;
}

static void broadcast(const char *text)
{
    int i;
    MUTEX_LOCK(clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active) {
            send_line(clients[i].fd, text);
        }
    }
    MUTEX_UNLOCK(clients_mu);
}

static void remove_client(socket_t fd)
{
    int i;
    MUTEX_LOCK(clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active && clients[i].fd == fd) {
            clients[i].active = 0;
            socket_close(clients[i].fd);
            break;
        }
    }
    MUTEX_UNLOCK(clients_mu);
}

static int add_client(socket_t fd, const char *addr)
{
    int i;
    MUTEX_LOCK(clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].active) {
            clients[i].fd = fd;
            clients[i].id = next_id++;
            clients[i].active = 1;
            snprintf(clients[i].addr, sizeof(clients[i].addr), "%s", addr);
            MUTEX_UNLOCK(clients_mu);
            return clients[i].id;
        }
    }
    MUTEX_UNLOCK(clients_mu);
    return -1;
}

static int count_spaces_in_file(const char *path, long *spaces)
{
    FILE *f = fopen(path, "rb");
    int ch;
    long count = 0;

    if (!f) {
        return -1;
    }
    while ((ch = fgetc(f)) != EOF) {
        if (ch == ' ') {
            count++;
        }
    }
    fclose(f);
    *spaces = count;
    return 0;
}

static int process_text_file(const char *name, long limit, long *spaces, long *replaced, char *out_name, size_t out_size)
{
    char in_path[PATH_SIZE];
    char out_path[PATH_SIZE];
    FILE *in;
    FILE *out;
    int first;
    int ch;

    if (safe_join(in_path, sizeof(in_path), REPO_SERVER, name) < 0) {
        return -1;
    }
    if (snprintf(out_name, out_size, "processed_%s", name) >= (int)out_size) {
        return -1;
    }
    if (safe_join(out_path, sizeof(out_path), REPO_SERVER, out_name) < 0) {
        return -1;
    }

    in = fopen(in_path, "rb");
    if (!in) {
        return -1;
    }

    first = fgetc(in);
    if (first == EOF) {
        fclose(in);
        return -1;
    }

    out = fopen(out_path, "wb");
    if (!out) {
        fclose(in);
        return -1;
    }

    fputc(first, out);
    *spaces = 0;
    *replaced = 0;

    while ((ch = fgetc(in)) != EOF) {
        if (ch == ' ') {
            (*spaces)++;
            if (*replaced < limit) {
                fputc(first, out);
                (*replaced)++;
                continue;
            }
        }
        fputc(ch, out);
    }

    fclose(in);
    fclose(out);
    return 0;
}

static void handle_put(socket_t fd, char *line)
{
    char name[NAME_SIZE];
    char path[PATH_SIZE];
    uint64_t size;

    if (sscanf(line, "PUT %255s", name) != 1 || recv_u64(fd, &size) < 0) {
        return;
    }
    if (safe_join(path, sizeof(path), REPO_SERVER, name) < 0) {
        send_line(fd, "ERR bad file name");
        return;
    }
    if (copy_socket_to_file(fd, path, size) < 0) {
        send_line(fd, "ERR cannot save file");
        return;
    }
    send_line(fd, "OK file saved");
}

static void handle_get(socket_t fd, char *line)
{
    char name[NAME_SIZE];
    char path[PATH_SIZE];
    uint64_t size;
    char answer[LINE_SIZE];

    if (sscanf(line, "GET %255s", name) != 1 ||
        safe_join(path, sizeof(path), REPO_SERVER, name) < 0 ||
        file_size(path, &size) < 0) {
        send_line(fd, "ERR cannot open file");
        return;
    }

    snprintf(answer, sizeof(answer), "FILE %s", name);
    send_line(fd, answer);
    send_u64(fd, size);
    copy_file_to_socket(fd, path, size);
}

static void handle_send_file_to_client(socket_t fd, const char *name)
{
    char path[PATH_SIZE];
    uint64_t size;
    char header[LINE_SIZE];

    if (safe_join(path, sizeof(path), REPO_SERVER, name) < 0 || file_size(path, &size) < 0) {
        puts("Файл не найден на сервере.");
        return;
    }
    snprintf(header, sizeof(header), "FILE %s", name);
    send_line(fd, header);
    send_u64(fd, size);
    copy_file_to_socket(fd, path, size);
}

static THREAD_RET client_thread(void *arg)
{
    socket_t fd = *(socket_t *)arg;
    free(arg);

    char line[LINE_SIZE];
    char log_line[LINE_SIZE + 64];

    while (running && recv_line(fd, line, sizeof(line)) == 0) {
        if (strncmp(line, "MSG ", 4) == 0) {
            snprintf(log_line, sizeof(log_line), "client: %s", line + 4);
            puts(log_line);
            append_history(SERVER_HISTORY, log_line);
            send_line(fd, "OK message delivered");
        } else if (strncmp(line, "MAIL ", 5) == 0) {
            snprintf(log_line, sizeof(log_line), "mailbox: %s", line + 5);
            puts(log_line);
            append_history(SERVER_HISTORY, log_line);
            send_line(fd, "OK mailbox message saved");
        } else if (strncmp(line, "PUT ", 4) == 0) {
            handle_put(fd, line);
        } else if (strncmp(line, "GET ", 4) == 0) {
            handle_get(fd, line);
        } else if (strncmp(line, "SPACES ", 7) == 0) {
            char name[NAME_SIZE];
            char path[PATH_SIZE];
            long spaces;
            char answer[LINE_SIZE];

            if (sscanf(line, "SPACES %255s", name) != 1 ||
                safe_join(path, sizeof(path), REPO_SERVER, name) < 0 ||
                count_spaces_in_file(path, &spaces) < 0) {
                send_line(fd, "ERR cannot open file");
            } else {
                snprintf(answer, sizeof(answer), "OK spaces=%ld", spaces);
                send_line(fd, answer);
            }
        } else if (strncmp(line, "PROCESS ", 8) == 0) {
            char name[NAME_SIZE];
            char out_name[NAME_SIZE];
            long limit;
            long spaces;
            long replaced;
            char answer[LINE_SIZE];

            if (sscanf(line, "PROCESS %255s %ld", name, &limit) != 2 || limit < 0 ||
                process_text_file(name, limit, &spaces, &replaced, out_name, sizeof(out_name)) < 0) {
                send_line(fd, "ERR cannot process file");
            } else {
                snprintf(answer, sizeof(answer), "OK spaces=%ld replaced=%ld output=%s", spaces, replaced, out_name);
                send_line(fd, answer);
            }
        } else if (strcmp(line, "EXIT") == 0) {
            send_line(fd, "OK bye");
            break;
        } else {
            send_line(fd, "ERR unknown command");
        }
    }

    remove_client(fd);
    return 0;
}

static void print_help(void)
{
    puts("Команды сервера:");
    puts("  say <текст>       отправить сообщение всем клиентам");
    puts("  send <id> <файл>  отправить файл клиенту");
    puts("  clients           список клиентов");
    puts("  history           показать историю");
    puts("  help              помощь");
    puts("  quit              выход");
}

static THREAD_RET console_thread(void *arg)
{
    (void)arg;
    char line[LINE_SIZE];

    print_help();
    while (running && fgets(line, sizeof(line), stdin)) {
        trim_newline(line);
        if (strncmp(line, "say ", 4) == 0) {
            char msg[LINE_SIZE];
            snprintf(msg, sizeof(msg), "MSG server: %s", line + 4);
            append_history(SERVER_HISTORY, msg);
            broadcast(msg);
        } else if (strncmp(line, "send ", 5) == 0) {
            int id;
            char name[NAME_SIZE];
            Client *client;
            if (sscanf(line, "send %d %255s", &id, name) != 2) {
                puts("Использование: send <id> <файл>");
                continue;
            }
            MUTEX_LOCK(clients_mu);
            client = find_client(id);
            if (client) {
                handle_send_file_to_client(client->fd, name);
            } else {
                puts("Клиент не найден.");
            }
            MUTEX_UNLOCK(clients_mu);
        } else if (strcmp(line, "clients") == 0) {
            int i;
            MUTEX_LOCK(clients_mu);
            for (i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].active) {
                    printf("id=%d address=%s\n", clients[i].id, clients[i].addr);
                }
            }
            MUTEX_UNLOCK(clients_mu);
        } else if (strcmp(line, "history") == 0) {
            print_file(SERVER_HISTORY);
        } else if (strcmp(line, "help") == 0) {
            print_help();
        } else if (strcmp(line, "quit") == 0) {
            running = 0;
            if (!socket_is_bad(listen_fd)) {
                socket_close(listen_fd);
            }
            break;
        } else if (line[0] != '\0') {
            puts("Неизвестная команда. help - список команд.");
        }
    }
    return 0;
}

int main(int argc, char **argv)
{
    int port;
    struct sockaddr_in addr;
    THREAD_ID console;

    listen_fd = (socket_t)-1;
    MUTEX_INIT(clients_mu);

    if (argc != 2) {
        fprintf(stderr, "Использование: %s <port>\n", argv[0]);
        return 1;
    }

#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    if (net_start() != 0) {
        fprintf(stderr, "Ошибка инициализации сети\n");
        return 1;
    }
    port = atoi(argv[1]);
    ensure_dir(REPO_SERVER);

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (socket_is_bad(listen_fd)) {
        perror("socket");
        net_stop();
        return 1;
    }

    int yes = 1;
    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 ||
        listen(listen_fd, 16) < 0) {
        perror("bind/listen");
        socket_close(listen_fd);
        net_stop();
        return 1;
    }

    THREAD_CREATE(&console, console_thread, NULL);
    printf("Сервер слушает порт %d\n", port);

    while (running) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        socket_t *fd = malloc(sizeof(*fd));
        char ip[64];
        THREAD_ID tid;

        if (!fd) {
            continue;
        }
        *fd = accept(listen_fd, (struct sockaddr *)&peer, &len);
        if (socket_is_bad(*fd)) {
            free(fd);
            if (running) {
                perror("accept");
            }
            continue;
        }

        snprintf(ip, sizeof(ip), "%s:%d", inet_ntoa(peer.sin_addr), ntohs(peer.sin_port));
        if (add_client(*fd, ip) < 0) {
            send_line(*fd, "ERR server is full");
            socket_close(*fd);
            free(fd);
            continue;
        }

        if (THREAD_CREATE(&tid, client_thread, fd)) {
            THREAD_DETACH(tid);
        } else {
            remove_client(*fd);
            free(fd);
        }
    }

    THREAD_JOIN(console);
    net_stop();
    return 0;
}
