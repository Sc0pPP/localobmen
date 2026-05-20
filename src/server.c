#include "common.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_CLIENTS 32
#define SERVER_HISTORY "server_history.txt"

typedef struct {
    int fd;
    int id;
    int active;
    char addr[64];
} Client;

static Client clients[MAX_CLIENTS];
static pthread_mutex_t clients_mu = PTHREAD_MUTEX_INITIALIZER;
static volatile sig_atomic_t running = 1;
static int listen_fd = -1;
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
    pthread_mutex_lock(&clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active) {
            send_line(clients[i].fd, text);
        }
    }
    pthread_mutex_unlock(&clients_mu);
}

static void remove_client(int fd)
{
    int i;
    pthread_mutex_lock(&clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].active && clients[i].fd == fd) {
            clients[i].active = 0;
            close(clients[i].fd);
            break;
        }
    }
    pthread_mutex_unlock(&clients_mu);
}

static int add_client(int fd, const char *addr)
{
    int i;
    pthread_mutex_lock(&clients_mu);
    for (i = 0; i < MAX_CLIENTS; i++) {
        if (!clients[i].active) {
            clients[i].fd = fd;
            clients[i].id = next_id++;
            clients[i].active = 1;
            snprintf(clients[i].addr, sizeof(clients[i].addr), "%s", addr);
            pthread_mutex_unlock(&clients_mu);
            return clients[i].id;
        }
    }
    pthread_mutex_unlock(&clients_mu);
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

static void handle_put(int fd, char *line)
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

static void handle_get(int fd, char *line)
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

static void handle_send_file_to_client(int fd, const char *name)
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

static void *client_thread(void *arg)
{
    int fd = *(int *)arg;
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
    return NULL;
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

static void *console_thread(void *arg)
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
            pthread_mutex_lock(&clients_mu);
            client = find_client(id);
            if (client) {
                handle_send_file_to_client(client->fd, name);
            } else {
                puts("Клиент не найден.");
            }
            pthread_mutex_unlock(&clients_mu);
        } else if (strcmp(line, "clients") == 0) {
            int i;
            pthread_mutex_lock(&clients_mu);
            for (i = 0; i < MAX_CLIENTS; i++) {
                if (clients[i].active) {
                    printf("id=%d address=%s\n", clients[i].id, clients[i].addr);
                }
            }
            pthread_mutex_unlock(&clients_mu);
        } else if (strcmp(line, "history") == 0) {
            print_file(SERVER_HISTORY);
        } else if (strcmp(line, "help") == 0) {
            print_help();
        } else if (strcmp(line, "quit") == 0) {
            running = 0;
            if (listen_fd >= 0) {
                close(listen_fd);
            }
            break;
        } else if (line[0] != '\0') {
            puts("Неизвестная команда. help - список команд.");
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    int port;
    struct sockaddr_in addr;
    pthread_t console;

    if (argc != 2) {
        fprintf(stderr, "Использование: %s <port>\n", argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    port = atoi(argv[1]);
    ensure_dir(REPO_SERVER);

    listen_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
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
        close(listen_fd);
        return 1;
    }

    pthread_create(&console, NULL, console_thread, NULL);
    printf("Сервер слушает порт %d\n", port);

    while (running) {
        struct sockaddr_in peer;
        socklen_t len = sizeof(peer);
        int *fd = malloc(sizeof(*fd));
        char ip[64];
        pthread_t tid;

        if (!fd) {
            continue;
        }
        *fd = accept(listen_fd, (struct sockaddr *)&peer, &len);
        if (*fd < 0) {
            free(fd);
            if (running) {
                perror("accept");
            }
            continue;
        }

        snprintf(ip, sizeof(ip), "%s:%d", inet_ntoa(peer.sin_addr), ntohs(peer.sin_port));
        if (add_client(*fd, ip) < 0) {
            send_line(*fd, "ERR server is full");
            close(*fd);
            free(fd);
            continue;
        }

        pthread_create(&tid, NULL, client_thread, fd);
        pthread_detach(tid);
    }

    pthread_join(console, NULL);
    return 0;
}
