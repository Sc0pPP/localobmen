#include "common.h"

#ifdef _WIN32
#include <windows.h>
#define THREAD_RET DWORD WINAPI
#define THREAD_ID HANDLE
#define THREAD_CREATE(id, fn, arg) ((*(id) = CreateThread(NULL, 0, fn, arg, 0, NULL)) != NULL)
#define THREAD_DETACH(id) CloseHandle(id)
#define THREAD_JOIN(id) WaitForSingleObject(id, INFINITE)
#define MUTEX_TYPE CRITICAL_SECTION
#define MUTEX_INIT(m) InitializeCriticalSection(&(m))
#define MUTEX_LOCK(m) EnterCriticalSection(&(m))
#define MUTEX_UNLOCK(m) LeaveCriticalSection(&(m))
#else
#include <arpa/inet.h>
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

typedef struct {
    socket_t fd;
    int id;
    int active;
    char addr[64];
} Client;

typedef struct {
    socket_t fd;
    int id;
} ClientArg;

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

static void handle_put(socket_t fd, const char *line)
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

static int save_in_server_repo(socket_t fd, const char *name, uint64_t size)
{
    char path[PATH_SIZE];

    if (safe_join(path, sizeof(path), REPO_SERVER, name) < 0) {
        return -1;
    }
    return copy_socket_to_file(fd, path, size);
}

static void send_file(socket_t fd, const char *name)
{
    char path[PATH_SIZE];
    char header[LINE_SIZE];
    uint64_t size;

    if (safe_join(path, sizeof(path), REPO_SERVER, name) < 0 || file_size(path, &size) < 0) {
        send_line(fd, "ERR cannot open file");
        return;
    }

    snprintf(header, sizeof(header), "FILE %s", name);
    send_line(fd, header);
    send_u64(fd, size);
    copy_file_to_socket(fd, path, size);
}

static void send_users(socket_t fd)
{
    char text[LINE_SIZE];
    char item[128];
    int i;

    snprintf(text, sizeof(text), "MSG users:");
    MUTEX_LOCK(clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active) {
            snprintf(item, sizeof(item), " id=%d", clients[i].id);
            if (strlen(text) + strlen(item) + 1 < sizeof(text)) {
                strcat(text, item);
            }
        }
    }
    MUTEX_UNLOCK(clients_mu);
    send_line(fd, text);
}

static void send_private_message(socket_t from_fd, int from_id, const char *line)
{
    int to_id;
    char text[LINE_SIZE];
    char msg[LINE_SIZE + 64];
    Client *target;

    if (sscanf(line, "TO %d %1023[^\n]", &to_id, text) != 2) {
        send_line(from_fd, "ERR usage: to <id> <text>");
        return;
    }

    snprintf(msg, sizeof(msg), "MSG private from %d: %s", from_id, text);

    MUTEX_LOCK(clients_mu);
    target = find_client(to_id);
    if (target) {
        send_line(target->fd, msg);
        send_line(from_fd, "OK private message sent");
    } else {
        send_line(from_fd, "ERR user not found");
    }
    MUTEX_UNLOCK(clients_mu);
}

static void send_private_file(socket_t from_fd, int from_id, const char *line)
{
    int to_id;
    char name[NAME_SIZE];
    uint64_t size;
    Client *target;
    char note[LINE_SIZE];

    if (sscanf(line, "PUTTO %d %255s", &to_id, name) != 2 || recv_u64(from_fd, &size) < 0) {
        return;
    }
    if (save_in_server_repo(from_fd, name, size) < 0) {
        send_line(from_fd, "ERR cannot save file");
        return;
    }

    MUTEX_LOCK(clients_mu);
    target = find_client(to_id);
    if (target) {
        snprintf(note, sizeof(note), "MSG private file from %d: %s", from_id, name);
        send_line(target->fd, note);
        send_file(target->fd, name);
        send_line(from_fd, "OK private file sent");
    } else {
        send_line(from_fd, "ERR user not found");
    }
    MUTEX_UNLOCK(clients_mu);
}

static THREAD_RET client_thread(void *arg)
{
    ClientArg client = *(ClientArg *)arg;
    socket_t fd = client.fd;
    int id = client.id;
    char line[LINE_SIZE];
    char msg[LINE_SIZE + 32];

    free(arg);

    while (running && recv_line(fd, line, sizeof(line)) == 0) {
        if (strncmp(line, "MSG ", 4) == 0) {
            snprintf(msg, sizeof(msg), "MSG client %d: %s", id, line + 4);
            puts(msg + 4);
            broadcast(msg);
        } else if (strcmp(line, "USERS") == 0) {
            send_users(fd);
        } else if (strncmp(line, "TO ", 3) == 0) {
            send_private_message(fd, id, line);
        } else if (strncmp(line, "PUT ", 4) == 0) {
            handle_put(fd, line);
        } else if (strncmp(line, "PUTTO ", 6) == 0) {
            send_private_file(fd, id, line);
        } else if (strncmp(line, "GET ", 4) == 0) {
            char name[NAME_SIZE];
            if (sscanf(line, "GET %255s", name) == 1) {
                send_file(fd, name);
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
    puts("  help              помощь");
    puts("  quit              выход");
}

static THREAD_RET console_thread(void *arg)
{
    char line[LINE_SIZE];
    (void)arg;

    print_help();
    while (running && fgets(line, sizeof(line), stdin)) {
        trim_newline(line);

        if (strncmp(line, "say ", 4) == 0) {
            char msg[LINE_SIZE + 32];
            snprintf(msg, sizeof(msg), "MSG server: %s", line + 4);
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
                send_file(client->fd, name);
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
        } else if (strcmp(line, "help") == 0) {
            print_help();
        } else if (strcmp(line, "quit") == 0) {
            running = 0;
            socket_close(listen_fd);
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
    int yes = 1;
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

    setsockopt(listen_fd, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)port);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0 || listen(listen_fd, 16) < 0) {
        perror("bind/listen");
        socket_close(listen_fd);
        net_stop();
        return 1;
    }

    if (!THREAD_CREATE(&console, console_thread, NULL)) {
        fprintf(stderr, "Не удалось создать поток консоли\n");
        socket_close(listen_fd);
        net_stop();
        return 1;
    }
    printf("Сервер слушает порт %d\n", port);

    while (running) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        ClientArg *client = malloc(sizeof(*client));
        char ip[64];
        THREAD_ID tid;

        if (!client) {
            continue;
        }

        client->fd = accept(listen_fd, (struct sockaddr *)&peer, &len);
        if (socket_is_bad(client->fd)) {
            free(client);
            continue;
        }

        snprintf(ip, sizeof(ip), "%s:%d", inet_ntoa(peer.sin_addr), ntohs(peer.sin_port));
        client->id = add_client(client->fd, ip);
        if (client->id < 0) {
            send_line(client->fd, "ERR server is full");
            socket_close(client->fd);
            free(client);
            continue;
        }

        printf("Клиент подключен: id=%d address=%s\n", client->id, ip);
        if (THREAD_CREATE(&tid, client_thread, client)) {
            THREAD_DETACH(tid);
        } else {
            remove_client(client->fd);
            free(client);
        }
    }

    THREAD_JOIN(console);
    net_stop();
    return 0;
}
