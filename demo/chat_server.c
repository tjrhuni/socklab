/* 데모용 채팅 서버: 받은 줄을 모든 손님에게 "[번호] 내용" 으로 전달한다 (담당: A) */
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_CLIENTS 16
#define LINE_MAX_LEN 512
#define OUT_MAX_LEN (LINE_MAX_LEN + 32)
#define BACKLOG 8

typedef struct {
    int fd;
    int id;
    char buf[LINE_MAX_LEN];
    size_t len;
} client;

static volatile sig_atomic_t stop;

static void on_signal(int sig)
{
    (void)sig;
    stop = 1;
}

static void usage(void)
{
    fprintf(stderr,
            "사용법: chat_server <포트> [--reuse] [--child]\n"
            "  --reuse  SO_REUSEADDR 를 켠다. 켜고 띄운 서버는 끈 직후에도 바로 다시 띄울 수 있다\n"
            "           (끄고 띄우면 종료 대기 중인 포트에 다시 못 붙는 것을 볼 수 있다)\n"
            "  --child  듣기 소켓을 물려받은 자식 프로세스를 하나 남긴다 (부모를 죽여도 포트가 안 풀리는 상황)\n");
}

static int parse_port(const char *s)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (*s == '\0' || *end != '\0' || v < 1 || v > 65535) {
        return -1;
    }
    return (int)v;
}

static int open_listener(int port, int reuse)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    int on = 1;
    if (reuse && setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) < 0) {
        perror("setsockopt");
        goto fail;
    }
    struct sockaddr_in addr = {
        .sin_family = AF_INET,
        .sin_port = htons((uint16_t)port),
        .sin_addr.s_addr = htonl(INADDR_ANY),
    };
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto fail;
    }
    if (listen(fd, BACKLOG) < 0) {
        perror("listen");
        goto fail;
    }
    return fd;
fail:
    close(fd);
    return -1;
}

/* 손님이 느려 write 가 일부만 나가도 남은 만큼 끝까지 보낸다. */
static void send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return;
        }
        data += n;
        len -= (size_t)n;
    }
}

static void broadcast(client *clients, const char *msg)
{
    fputs(msg, stdout);
    fflush(stdout);
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd >= 0) {
            send_all(clients[i].fd, msg, strlen(msg));
        }
    }
}

static void drop(client *clients, int i)
{
    char msg[OUT_MAX_LEN];
    int id = clients[i].id;

    close(clients[i].fd);
    clients[i].fd = -1;
    snprintf(msg, sizeof(msg), "* [%d] 나감\n", id);
    broadcast(clients, msg);
}

static void accept_client(int listen_fd, client *clients, int *next_id)
{
    int fd = accept(listen_fd, NULL, NULL);
    if (fd < 0) {
        if (errno != EINTR) {
            perror("accept");
        }
        return;
    }
    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd < 0) {
            char msg[OUT_MAX_LEN];
            clients[i] = (client){.fd = fd, .id = (*next_id)++, .len = 0};
            snprintf(msg, sizeof(msg), "* [%d] 들어옴\n", clients[i].id);
            broadcast(clients, msg);
            return;
        }
    }
    const char *full = "* 자리가 없습니다\n";
    send_all(fd, full, strlen(full));
    close(fd);
}

/* 받은 바이트를 줄 단위로 모아, 줄이 끝날 때마다 모두에게 보낸다. */
static void read_client(client *clients, int i)
{
    client *c = &clients[i];
    char chunk[LINE_MAX_LEN];
    ssize_t n = read(c->fd, chunk, sizeof(chunk));
    if (n <= 0) {
        if (n < 0 && errno == EINTR) {
            return;
        }
        drop(clients, i);
        return;
    }
    for (ssize_t k = 0; k < n; k++) {
        char ch = chunk[k];
        if (ch == '\r') {
            continue;
        }
        if (ch != '\n' && c->len < sizeof(c->buf) - 1) {
            c->buf[c->len++] = ch;
            continue;
        }
        if (ch != '\n') {
            continue;
        }
        char msg[OUT_MAX_LEN];
        c->buf[c->len] = '\0';
        snprintf(msg, sizeof(msg), "[%d] %s\n", c->id, c->buf);
        c->len = 0;
        broadcast(clients, msg);
    }
}

/* 자식은 듣기 소켓만 물려받아 쥐고 있는다. 부모를 죽여도 이 자식 때문에 포트가 안 풀린다. */
static int spawn_holder(void)
{
    pid_t pid = fork();
    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        while (!stop) {
            pause();
        }
        _exit(0);
    }
    printf("* 듣기 소켓을 물려받은 자식 pid %d (그룹 %d)\n", (int)pid, (int)getpgrp());
    return 0;
}

int main(int argc, char **argv)
{
    int reuse = 0;
    int child = 0;
    int port = -1;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--reuse") == 0) {
            reuse = 1;
        } else if (strcmp(argv[i], "--child") == 0) {
            child = 1;
        } else if (port < 0) {
            port = parse_port(argv[i]);
        } else {
            port = -1;
            break;
        }
    }
    if (port < 0) {
        usage();
        return 2;
    }

    struct sigaction sa = {.sa_handler = on_signal};
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, NULL) < 0 || sigaction(SIGTERM, &sa, NULL) < 0) {
        perror("sigaction");
        return 1;
    }
    signal(SIGPIPE, SIG_IGN);

    int listen_fd = open_listener(port, reuse);
    if (listen_fd < 0) {
        return 1;
    }
    printf("* 채팅 서버 pid %d, 포트 %d%s\n", (int)getpid(), port, reuse ? " (SO_REUSEADDR)" : "");
    fflush(stdout);
    if (child && spawn_holder() < 0) {
        close(listen_fd);
        return 1;
    }

    client clients[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) {
        clients[i].fd = -1;
    }
    int next_id = 1;

    while (!stop) {
        struct pollfd fds[MAX_CLIENTS + 1];
        int slot[MAX_CLIENTS + 1];
        nfds_t n = 0;
        fds[n] = (struct pollfd){.fd = listen_fd, .events = POLLIN};
        slot[n++] = -1;
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (clients[i].fd >= 0) {
                fds[n] = (struct pollfd){.fd = clients[i].fd, .events = POLLIN};
                slot[n++] = i;
            }
        }
        if (poll(fds, n, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            break;
        }
        for (nfds_t k = 0; k < n; k++) {
            if (fds[k].revents == 0) {
                continue;
            }
            if (slot[k] < 0) {
                accept_client(listen_fd, clients, &next_id);
            } else if (clients[slot[k]].fd == fds[k].fd) {
                read_client(clients, slot[k]);
            }
        }
    }

    for (int i = 0; i < MAX_CLIENTS; i++) {
        if (clients[i].fd >= 0) {
            close(clients[i].fd);
        }
    }
    close(listen_fd);
    printf("* 채팅 서버 종료\n");
    return 0;
}
