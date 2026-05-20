#include "common.h"

#include <arpa/inet.h>
#include <netdb.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CLIENT_HISTORY "client_history.txt"

static volatile int running = 1;
static int server_fd = -1;
static pthread_mutex_t download_mu = PTHREAD_MUTEX_INITIALIZER;
static char next_download_name[NAME_SIZE];

static int connect_to(const char *host, int port)
{
    int fd;
    struct sockaddr_in addr;
    struct hostent *he;

    he = gethostbyname(host);
    if (!he) {
        return -1;
    }

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], (size_t)he->h_length);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void handle_incoming_file(int fd, const char *header)
{
    char name[NAME_SIZE];
    char save_name[NAME_SIZE];
    char path[PATH_SIZE];
    uint64_t size;

    if (sscanf(header, "FILE %255s", name) != 1 || recv_u64(fd, &size) < 0) {
        puts("Ошибка получения файла.");
        return;
    }

    pthread_mutex_lock(&download_mu);
    if (next_download_name[0] != '\0') {
        snprintf(save_name, sizeof(save_name), "%s", next_download_name);
        next_download_name[0] = '\0';
    } else {
        snprintf(save_name, sizeof(save_name), "%s", name);
    }
    pthread_mutex_unlock(&download_mu);

    if (safe_join(path, sizeof(path), REPO_CLIENT, save_name) < 0 ||
        copy_socket_to_file(fd, path, size) < 0) {
        puts("Ошибка получения файла.");
        return;
    }

    printf("Получен файл: %s (%llu байт)\n", path, (unsigned long long)size);
}

static void *receiver_thread(void *arg)
{
    int fd = *(int *)arg;
    char line[LINE_SIZE];

    while (running && recv_line(fd, line, sizeof(line)) == 0) {
        if (strncmp(line, "FILE ", 5) == 0) {
            handle_incoming_file(fd, line);
        } else if (strncmp(line, "MSG ", 4) == 0) {
            printf("\n%s\n> ", line + 4);
            fflush(stdout);
            append_history(CLIENT_HISTORY, line);
        } else {
            printf("\n%s\n> ", line);
            fflush(stdout);
        }
    }

    running = 0;
    return NULL;
}

static void print_help(void)
{
    puts("Команды клиента:");
    puts("  msg <текст>                         сообщение серверу");
    puts("  put <локальный_файл> [имя]           отправить файл серверу");
    puts("  get <имя_на_сервере> [имя]           получить файл");
    puts("  process <файл> <макс_замен>          обработать текстовый файл");
    puts("  spaces <файл>                        посчитать пробелы");
    puts("  history                              показать историю");
    puts("  multsend <host:port,...> <текст>     сообщение нескольким серверам");
    puts("  help                                 помощь");
    puts("  exit                                 выход");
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
        puts("Не удалось открыть локальный файл.");
        return;
    }

    snprintf(header, sizeof(header), "PUT %s", remote);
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
        puts("Использование: get <имя_на_сервере> [имя]");
        return;
    }
    pthread_mutex_lock(&download_mu);
    snprintf(next_download_name, sizeof(next_download_name), "%s", local[0] ? local : remote);
    pthread_mutex_unlock(&download_mu);

    snprintf(header, sizeof(header), "GET %s", remote);
    send_line(server_fd, header);
}

static void command_multsend(char *args)
{
    char hosts[LINE_SIZE];
    char text[LINE_SIZE];
    char *token;
    char *saveptr = NULL;

    if (sscanf(args, "%1023s %1023[^\n]", hosts, text) != 2) {
        puts("Использование: multsend <host:port,...> <текст>");
        return;
    }

    token = strtok_r(hosts, ",", &saveptr);
    while (token) {
        char host[256];
        char *colon = strchr(token, ':');
        int port;
        int fd;

        if (!colon) {
            printf("%s: пропущено, нужен host:port\n", token);
            token = strtok_r(NULL, ",", &saveptr);
            continue;
        }
        *colon = '\0';
        snprintf(host, sizeof(host), "%s", token);
        port = atoi(colon + 1);
        fd = connect_to(host, port);
        if (fd < 0) {
            printf("%s:%d: нет соединения\n", host, port);
        } else {
            char line[LINE_SIZE];
            char answer[LINE_SIZE];
            snprintf(line, sizeof(line), "MAIL %s", text);
            send_line(fd, line);
            if (recv_line(fd, answer, sizeof(answer)) == 0) {
                printf("%s:%d: %s\n", host, port, answer);
            }
            close(fd);
        }
        token = strtok_r(NULL, ",", &saveptr);
    }
}

int main(int argc, char **argv)
{
    char line[LINE_SIZE];
    pthread_t receiver;
    int port;

    if (argc != 3) {
        fprintf(stderr, "Использование: %s <host> <port>\n", argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    ensure_dir(REPO_CLIENT);

    port = atoi(argv[2]);
    server_fd = connect_to(argv[1], port);
    if (server_fd < 0) {
        perror("connect");
        return 1;
    }

    pthread_create(&receiver, NULL, receiver_thread, &server_fd);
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
            append_history(CLIENT_HISTORY, out);
        } else if (strncmp(line, "put ", 4) == 0) {
            command_put(line + 4);
        } else if (strncmp(line, "get ", 4) == 0) {
            command_get(line + 4);
        } else if (strncmp(line, "process ", 8) == 0) {
            char name[NAME_SIZE];
            long limit;
            char out[LINE_SIZE];
            if (sscanf(line + 8, "%255s %ld", name, &limit) != 2) {
                puts("Использование: process <файл> <макс_замен>");
            } else {
                snprintf(out, sizeof(out), "PROCESS %s %ld", name, limit);
                send_line(server_fd, out);
            }
        } else if (strncmp(line, "spaces ", 7) == 0) {
            char out[LINE_SIZE];
            snprintf(out, sizeof(out), "SPACES %s", line + 7);
            send_line(server_fd, out);
        } else if (strcmp(line, "history") == 0) {
            print_file(CLIENT_HISTORY);
        } else if (strncmp(line, "multsend ", 9) == 0) {
            command_multsend(line + 9);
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

    close(server_fd);
    pthread_join(receiver, NULL);
    return 0;
}
