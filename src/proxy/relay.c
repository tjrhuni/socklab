/* epoll 로 클라이언트와 서버 사이 TCP 데이터를 중계 (담당: B) */
#include "proxy.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <unistd.h>

#include "peek.h"
#include "record.h"

#define MAX_CONNS 64
#define RELAY_BUF_SIZE 16384
#define MAX_EVENTS 64
#define LISTEN_BACKLOG 16
#define ADDR_STR_LEN 64
#define PORT_STR_LEN 16
#define LISTEN_TAG 0
/* 시그널이 epoll_wait 직전에 오거나 다른 스레드가 proxy_stop() 을 불러도 이 시간 안에 멈춘다 */
#define POLL_TIMEOUT_MS 200

enum { SIDE_CLIENT = 0, SIDE_SERVER = 1 };

typedef struct {
    char data[RELAY_BUF_SIZE];
    size_t off; /* 이미 쓴 바이트 수 */
    size_t len; /* 버퍼에 든 바이트 수, 0 이면 비어 있음 */
} pending_buf;

typedef struct {
    int used;
    unsigned id;
    int fd[2];                   /* [SIDE_CLIENT], [SIDE_SERVER] */
    pending_buf out[2];          /* out[s]: fd[s] 로 아직 쓰지 못한 데이터 */
    unsigned long long bytes[2]; /* bytes[SIDE_CLIENT]: C→S, bytes[SIDE_SERVER]: S→C */
} relay_conn;

typedef struct {
    const proxy_opts *opts;
    int listen_fd;
    int epoll_fd;
    unsigned next_id;
    unsigned total_conns;
    unsigned long long total[2];
    relay_conn conns[MAX_CONNS];
} relay_ctx;

static volatile sig_atomic_t stop_requested;

static void on_sigint(int signo)
{
    (void)signo;
    stop_requested = 1;
}

void proxy_stop(void)
{
    stop_requested = 1;
}

/* 닫힌 연결의 남은 이벤트가 같은 칸을 새로 쓰는 연결에 잘못 적용되지 않게 id 도 함께 넣는다 */
static uint64_t make_tag(const relay_conn *c, int slot, int side)
{
    return ((uint64_t)c->id << 8) | ((uint64_t)slot << 1) | (uint64_t)side;
}

static void format_addr(const struct sockaddr *sa, socklen_t salen, char *buf, size_t buflen)
{
    char host[INET6_ADDRSTRLEN];
    char serv[PORT_STR_LEN];

    if (getnameinfo(sa, salen, host, sizeof(host), serv, sizeof(serv),
                    NI_NUMERICHOST | NI_NUMERICSERV) != 0) {
        snprintf(buf, buflen, "?");
        return;
    }
    snprintf(buf, buflen, "%s:%s", host, serv);
}

static int set_nonblock(int fd)
{
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        perror("fcntl");
        return -1;
    }
    return 0;
}

static int open_listener(int port)
{
    struct sockaddr_in addr;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    /* 중계를 껐다 바로 다시 켤 때 TIME_WAIT 때문에 bind 가 실패하지 않게 한다 */
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0) {
        perror("setsockopt");
        goto fail;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto fail;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        perror("listen");
        goto fail;
    }
    if (set_nonblock(fd) < 0) {
        goto fail;
    }
    return fd;

fail:
    close(fd);
    return -1;
}

static int connect_target(const char *host, int port, unsigned id, char *addr, size_t addrlen)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char port_str[PORT_STR_LEN];
    int fd = -1;
    int err = 0;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_str, sizeof(port_str), "%d", port);
    int rc = getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "[#%u] 서버 연결 실패: %s\n", id, gai_strerror(rc));
        return -1;
    }
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) {
            err = errno;
            continue;
        }
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) {
            format_addr(ai->ai_addr, ai->ai_addrlen, addr, addrlen);
            break;
        }
        err = errno;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        fprintf(stderr, "[#%u] 서버 연결 실패: %s\n", id, strerror(err));
    }
    return fd;
}

static int update_events(relay_ctx *ctx, int slot)
{
    relay_conn *c = &ctx->conns[slot];

    for (int s = 0; s < 2; s++) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        /* 반대쪽으로 못 보낸 데이터가 남아 있으면 더 읽지 않는다. 받는 쪽 속도에 맞춰 버퍼가 넘치지 않게 한다 */
        if (c->out[1 - s].len == 0) {
            ev.events |= EPOLLIN;
        }
        if (c->out[s].len > 0) {
            ev.events |= EPOLLOUT;
        }
        ev.data.u64 = make_tag(c, slot, s);
        if (epoll_ctl(ctx->epoll_fd, EPOLL_CTL_MOD, c->fd[s], &ev) < 0) {
            perror("epoll_ctl");
            return -1;
        }
    }
    return 0;
}

static int add_to_epoll(relay_ctx *ctx, int slot)
{
    relay_conn *c = &ctx->conns[slot];

    for (int s = 0; s < 2; s++) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        ev.events = EPOLLIN;
        ev.data.u64 = make_tag(c, slot, s);
        if (epoll_ctl(ctx->epoll_fd, EPOLL_CTL_ADD, c->fd[s], &ev) < 0) {
            perror("epoll_ctl");
            return -1;
        }
    }
    return 0;
}

static void close_conn(relay_ctx *ctx, int slot)
{
    relay_conn *c = &ctx->conns[slot];

    /* fd 를 복제한 적이 없으므로 close 하면 epoll 감시 목록에서도 자동으로 빠진다 */
    for (int s = 0; s < 2; s++) {
        if (close(c->fd[s]) < 0) {
            perror("close");
        }
    }
    printf("[#%u] 종료 (C→S %lluB, S→C %lluB)\n", c->id, c->bytes[SIDE_CLIENT],
           c->bytes[SIDE_SERVER]);
    fflush(stdout);
    c->used = 0;
}

/* 논블로킹 소켓은 일부만 쓰일 수 있다. 남은 것은 버퍼에 두고 EPOLLOUT 이 오면 이어 쓴다 */
static int flush_pending(relay_conn *c, int side)
{
    pending_buf *p = &c->out[side];

    while (p->off < p->len) {
        ssize_t n = write(c->fd[side], p->data + p->off, p->len - p->off);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return 0;
            }
            return -1;
        }
        p->off += (size_t)n;
    }
    p->off = 0;
    p->len = 0;
    return 0;
}

static int relay_read(relay_ctx *ctx, relay_conn *c, int side)
{
    int dst = 1 - side;
    pending_buf *p = &c->out[dst];
    ssize_t n;

    if (p->len > 0) {
        return 0;
    }
    do {
        n = read(c->fd[side], p->data, sizeof(p->data));
    } while (n < 0 && errno == EINTR);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    if (n <= 0) {
        return -1;
    }
    p->off = 0;
    p->len = (size_t)n;
    c->bytes[side] += (unsigned long long)n;
    ctx->total[side] += (unsigned long long)n;
    if (ctx->opts->show_data) {
        peek_print(c->id, side == SIDE_CLIENT ? REC_DIR_C2S : REC_DIR_S2C,
                   (const unsigned char *)p->data, p->len);
    }
    return flush_pending(c, dst);
}

static void handle_conn_event(relay_ctx *ctx, uint64_t tag, uint32_t events)
{
    int side = (int)(tag & 1);
    int slot = (int)((tag >> 1) & 0x7f);
    unsigned id = (unsigned)(tag >> 8);
    relay_conn *c = &ctx->conns[slot];
    int rc = 0;

    if (!c->used || c->id != id) {
        return;
    }
    if (events & EPOLLOUT) {
        rc = flush_pending(c, side);
    }
    /* 읽기를 멈춘 쪽에서 끊김이 오면 반쯤 닫기를 하지 않으므로 남은 데이터를 버리고 닫는다 */
    if (rc == 0 && (events & (EPOLLHUP | EPOLLERR)) && c->out[1 - side].len > 0) {
        rc = -1;
    }
    if (rc == 0 && (events & (EPOLLIN | EPOLLHUP | EPOLLERR))) {
        rc = relay_read(ctx, c, side);
    }
    if (rc == 0) {
        rc = update_events(ctx, slot);
    }
    if (rc < 0) {
        close_conn(ctx, slot);
    }
}

static int find_free_slot(const relay_ctx *ctx)
{
    for (int i = 0; i < MAX_CONNS; i++) {
        if (!ctx->conns[i].used) {
            return i;
        }
    }
    return -1;
}

static void open_conn(relay_ctx *ctx, int slot, int cfd, const char *caddr)
{
    relay_conn *c = &ctx->conns[slot];
    unsigned id = ++ctx->next_id;
    char saddr[ADDR_STR_LEN];

    int sfd = connect_target(ctx->opts->target_host, ctx->opts->target_port, id, saddr,
                             sizeof(saddr));
    if (sfd < 0) {
        close(cfd);
        return;
    }
    memset(c, 0, sizeof(*c));
    c->id = id;
    c->fd[SIDE_CLIENT] = cfd;
    c->fd[SIDE_SERVER] = sfd;
    if (set_nonblock(cfd) < 0 || set_nonblock(sfd) < 0 || add_to_epoll(ctx, slot) < 0) {
        close(cfd);
        close(sfd);
        return;
    }
    c->used = 1;
    ctx->total_conns++;
    printf("[#%u] 연결 %s → %s\n", id, caddr, saddr);
    fflush(stdout);
}

static void accept_clients(relay_ctx *ctx)
{
    for (;;) {
        struct sockaddr_storage ss;
        socklen_t sslen = sizeof(ss);
        char caddr[ADDR_STR_LEN];

        int cfd = accept(ctx->listen_fd, (struct sockaddr *)&ss, &sslen);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno != EAGAIN && errno != EWOULDBLOCK) {
                perror("accept");
            }
            return;
        }
        format_addr((struct sockaddr *)&ss, sslen, caddr, sizeof(caddr));
        int slot = find_free_slot(ctx);
        if (slot < 0) {
            fprintf(stderr, "연결 거부 %s: 최대 %d개까지만 중계합니다\n", caddr, MAX_CONNS);
            close(cfd);
            continue;
        }
        open_conn(ctx, slot, cfd, caddr);
    }
}

static int event_loop(relay_ctx *ctx)
{
    struct epoll_event events[MAX_EVENTS];

    while (!stop_requested) {
        int n = epoll_wait(ctx->epoll_fd, events, MAX_EVENTS, POLL_TIMEOUT_MS);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("epoll_wait");
            return -1;
        }
        for (int i = 0; i < n; i++) {
            if (events[i].data.u64 == LISTEN_TAG) {
                accept_clients(ctx);
            } else {
                handle_conn_event(ctx, events[i].data.u64, events[i].events);
            }
        }
    }
    return 0;
}

static int install_sigint(struct sigaction *old)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    /* SA_RESTART 를 주지 않아야 epoll_wait 가 EINTR 로 바로 깨어나 루프를 끝낸다 */
    sa.sa_flags = 0;
    if (sigaction(SIGINT, &sa, old) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}

int proxy_run(const proxy_opts *opts, proxy_stats_cb cb, void *user)
{
    struct sigaction old_sa;
    struct epoll_event ev;
    int rc = -1;

    /* TODO(B, H5): 통계 콜백은 지연·속도 제한과 함께 넣는다 */
    (void)cb;
    (void)user;

    relay_ctx *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        perror("calloc");
        return -1;
    }
    ctx->opts = opts;
    ctx->listen_fd = -1;
    ctx->epoll_fd = -1;
    if (install_sigint(&old_sa) < 0) {
        free(ctx);
        return -1;
    }

    ctx->listen_fd = open_listener(opts->listen_port);
    if (ctx->listen_fd < 0) {
        goto out;
    }
    ctx->epoll_fd = epoll_create1(0);
    if (ctx->epoll_fd < 0) {
        perror("epoll_create1");
        goto out;
    }
    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.u64 = LISTEN_TAG;
    if (epoll_ctl(ctx->epoll_fd, EPOLL_CTL_ADD, ctx->listen_fd, &ev) < 0) {
        perror("epoll_ctl");
        goto out;
    }

    printf("중계 시작: 0.0.0.0:%d → %s:%d\n", opts->listen_port, opts->target_host,
           opts->target_port);
    fflush(stdout);
    rc = event_loop(ctx);

    for (int i = 0; i < MAX_CONNS; i++) {
        if (ctx->conns[i].used) {
            close_conn(ctx, i);
        }
    }
    printf("중계 종료: 연결 %u개, C→S %lluB, S→C %lluB\n", ctx->total_conns,
           ctx->total[SIDE_CLIENT], ctx->total[SIDE_SERVER]);
    fflush(stdout);

out:
    if (ctx->epoll_fd >= 0) {
        close(ctx->epoll_fd);
    }
    if (ctx->listen_fd >= 0) {
        close(ctx->listen_fd);
    }
    if (sigaction(SIGINT, &old_sa, NULL) < 0) {
        perror("sigaction");
    }
    free(ctx);
    return rc;
}
