/* epoll 로 클라이언트와 서버 사이 TCP 데이터를 중계 (담당: B) */
#include "proxy.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/timerfd.h>
#include <unistd.h>

#include "peek.h"
#include "record.h"
#include "shaper.h"

#define MAX_CONNS 64
#define RELAY_BUF_SIZE 16384
#define MAX_EVENTS 64
#define LISTEN_BACKLOG 16
#define ADDR_STR_LEN 64
#define PORT_STR_LEN 16
#define OPTS_STR_LEN 512
#define LISTEN_TAG 0
#define TIMER_TAG 1
#define TICK_MS 100
#define STATS_INTERVAL_MS 100
/* 지연 큐에 이만큼 쌓이면 보내는 쪽 읽기를 멈춰 메모리가 끝없이 늘지 않게 한다 */
#define QUEUE_LIMIT (256 * 1024)
/* 시그널이 epoll_wait 직전에 오거나 다른 스레드가 proxy_stop() 을 불러도 이 시간 안에 멈춘다 */
#define POLL_TIMEOUT_MS 200

enum { SIDE_CLIENT = 0, SIDE_SERVER = 1 };
enum { STOP_NONE = 0, STOP_BY_CALL = 1, STOP_BY_SIGNAL = 2 };

typedef struct {
    char data[RELAY_BUF_SIZE];
    size_t off; /* 이미 쓴 바이트 수 */
    size_t len; /* 버퍼에 든 바이트 수, 0 이면 비어 있음 */
} pending_buf;

typedef struct {
    int used;
    unsigned id;
    int eof;                     /* 한쪽이 끊김. 남은 데이터를 다 보내면 닫는다 */
    long long opened_ms;         /* 연결된 시각, shaper_now_ms 기준 */
    int fd[2];                   /* [SIDE_CLIENT], [SIDE_SERVER] */
    pending_buf out[2];          /* out[s]: fd[s] 로 아직 쓰지 못한 데이터 */
    shaper_queue q[2];           /* q[s]: fd[s] 로 보낼 때를 기다리는 데이터 (지연·속도 제한) */
    unsigned long long bytes[2]; /* bytes[SIDE_CLIENT]: C→S, bytes[SIDE_SERVER]: S→C */
} relay_conn;

typedef struct {
    const proxy_opts *opts;
    proxy_stats_cb cb;
    void *user;
    int shaping;
    int listen_fd;
    int epoll_fd;
    int timer_fd;
    rec_writer *rec;             /* NULL 이면 기록하지 않음 */
    unsigned next_id;
    unsigned total_conns;
    unsigned long long total[2];
    proxy_stats st;
    int stats_dirty;
    long long last_report_ms;
    unsigned char rbuf[RELAY_BUF_SIZE];
    relay_conn conns[MAX_CONNS];
} relay_ctx;

static volatile sig_atomic_t stop_requested;
/* 화면 모드(cb 가 있음)에서는 ncurses 화면이 깨지지 않게 stdout·stderr 에 아무것도 쓰지 않는다 */
static int quiet;

static void on_sigint(int signo)
{
    (void)signo;
    stop_requested = STOP_BY_SIGNAL;
}

void proxy_stop(void)
{
    stop_requested = STOP_BY_CALL;
}

__attribute__((format(printf, 1, 2))) static void out_msg(const char *fmt, ...)
{
    va_list ap;

    if (quiet) {
        return;
    }
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    fflush(stdout);
}

__attribute__((format(printf, 1, 2))) static void err_msg(const char *fmt, ...)
{
    va_list ap;

    if (quiet) {
        return;
    }
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
}

static void err_sys(const char *what)
{
    if (!quiet) {
        perror(what);
    }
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
        err_sys("fcntl");
        return -1;
    }
    return 0;
}

static int open_listener(int port)
{
    struct sockaddr_in addr;
    int one = 1;
    int saved_errno;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        err_sys("socket");
        return -1;
    }
    /* 중계를 껐다 바로 다시 켤 때 TIME_WAIT 때문에 bind 가 실패하지 않게 한다 */
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0) {
        err_sys("setsockopt");
        goto fail;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        err_sys("bind");
        goto fail;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        err_sys("listen");
        goto fail;
    }
    if (set_nonblock(fd) < 0) {
        goto fail;
    }
    return fd;

fail:
    /* 화면 모드는 errno 로 실패 이유를 보여 주므로 close 가 덮어쓰지 않게 지킨다 */
    saved_errno = errno;
    close(fd);
    errno = saved_errno;
    return -1;
}

static int open_timer(void)
{
    struct itimerspec its;
    int fd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK);
    if (fd < 0) {
        err_sys("timerfd_create");
        return -1;
    }
    memset(&its, 0, sizeof(its));
    its.it_value.tv_nsec = TICK_MS * 1000000L;
    its.it_interval = its.it_value;
    if (timerfd_settime(fd, 0, &its, NULL) < 0) {
        err_sys("timerfd_settime");
        close(fd);
        return -1;
    }
    return fd;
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
        err_msg("[#%u] 서버 연결 실패: %s\n", id, gai_strerror(rc));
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
        err_msg("[#%u] 서버 연결 실패: %s\n", id, strerror(err));
    }
    return fd;
}

static void report_stats(relay_ctx *ctx, int force)
{
    long long now;

    if (ctx->cb == NULL || !ctx->stats_dirty) {
        return;
    }
    now = shaper_now_ms();
    /* 화면 쪽이 너무 자주 불리지 않게 간격을 둔다. 미룬 변화는 다음 타이머 때 보낸다 */
    if (!force && now - ctx->last_report_ms < STATS_INTERVAL_MS) {
        return;
    }
    ctx->st.bytes_c2s = ctx->total[SIDE_CLIENT];
    ctx->st.bytes_s2c = ctx->total[SIDE_SERVER];
    ctx->cb(&ctx->st, ctx->user);
    ctx->last_report_ms = now;
    ctx->stats_dirty = 0;
}

static void record_event(relay_ctx *ctx, const relay_conn *c, int dir, const void *data,
                         size_t len)
{
    if (ctx->rec == NULL) {
        return;
    }
    if (rec_write(ctx->rec, c->id, dir, data, len) < 0) {
        /* 디스크가 차는 등으로 기록이 실패해도 중계 자체는 계속한다 */
        err_msg("기록 실패: %s (기록을 멈춥니다)\n", strerror(errno));
        rec_close(ctx->rec);
        ctx->rec = NULL;
    }
}

static void note_data(relay_ctx *ctx, relay_conn *c, int side, size_t len)
{
    proxy_stats *st = &ctx->st;
    int dir = side == SIDE_CLIENT ? REC_DIR_C2S : REC_DIR_S2C;

    /* 지연을 걸어도 원래 시각이 남도록 보낼 때가 아니라 읽은 순간에 기록한다 */
    record_event(ctx, c, dir, ctx->rbuf, len);

    c->bytes[side] += len;
    ctx->total[side] += len;
    st->last_dir = side == SIDE_CLIENT ? 0 : 1;
    st->last_len = len < SL_PEEK_LEN ? len : SL_PEEK_LEN;
    memcpy(st->last_data, ctx->rbuf, st->last_len);
    ctx->stats_dirty = 1;
    if (ctx->opts->show_data && !quiet) {
        peek_print(c->id, dir, ctx->rbuf, len);
    }
}

static int can_read(const relay_ctx *ctx, const relay_conn *c, int side)
{
    int dst = 1 - side;

    if (c->eof) {
        return 0;
    }
    if (ctx->shaping) {
        return c->q[dst].queued < QUEUE_LIMIT;
    }
    /* 반대쪽으로 못 보낸 데이터가 남아 있으면 더 읽지 않는다. 받는 쪽 속도에 맞춰 버퍼가 넘치지 않게 한다 */
    return c->out[dst].len == 0;
}

static int conn_drained(const relay_conn *c)
{
    for (int s = 0; s < 2; s++) {
        if (c->out[s].len > 0 || c->q[s].queued > 0) {
            return 0;
        }
    }
    return 1;
}

static int update_events(relay_ctx *ctx, int slot)
{
    relay_conn *c = &ctx->conns[slot];

    for (int s = 0; s < 2; s++) {
        struct epoll_event ev;
        memset(&ev, 0, sizeof(ev));
        if (can_read(ctx, c, s)) {
            ev.events |= EPOLLIN;
        }
        if (c->out[s].len > 0) {
            ev.events |= EPOLLOUT;
        }
        ev.data.u64 = make_tag(c, slot, s);
        if (epoll_ctl(ctx->epoll_fd, EPOLL_CTL_MOD, c->fd[s], &ev) < 0) {
            err_sys("epoll_ctl");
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
            err_sys("epoll_ctl");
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
            err_sys("close");
        }
        shaper_clear(&c->q[s]);
    }
    record_event(ctx, c, REC_CLOSE, NULL, 0);
    out_msg("[#%u] 종료 (C→S %lluB, S→C %lluB)\n", c->id, c->bytes[SIDE_CLIENT],
            c->bytes[SIDE_SERVER]);
    c->used = 0;
    ctx->st.active_conns--;
    ctx->stats_dirty = 1;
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

/* 큐에서 보낼 때가 된 데이터를 꺼내 fd[side] 로 쓴다 */
static int pump(relay_ctx *ctx, relay_conn *c, int side, long long now_ms)
{
    pending_buf *p = &c->out[side];

    while (p->len == 0) {
        size_t n = shaper_pop(&c->q[side], now_ms, ctx->opts->rate_bps,
                              (unsigned char *)p->data, sizeof(p->data));
        if (n == 0) {
            return 0;
        }
        p->off = 0;
        p->len = n;
        if (flush_pending(c, side) < 0) {
            return -1;
        }
    }
    return 0;
}

static int relay_read(relay_ctx *ctx, relay_conn *c, int side)
{
    int dst = 1 - side;
    ssize_t n;

    if (!can_read(ctx, c, side)) {
        return 0;
    }
    do {
        n = read(c->fd[side], ctx->rbuf, sizeof(ctx->rbuf));
    } while (n < 0 && errno == EINTR);
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
        return 0;
    }
    if (n < 0) {
        return -1;
    }
    if (n == 0) {
        c->eof = 1;
        return 0;
    }
    note_data(ctx, c, side, (size_t)n);

    if (ctx->shaping) {
        long long now = shaper_now_ms();
        /* sleep 으로 늦추면 다른 연결까지 멈춘다. 보낼 시각을 붙여 큐에 넣고 타이머가 울릴 때 꺼낸다 */
        if (shaper_push(&c->q[dst], ctx->rbuf, (size_t)n, now + ctx->opts->delay_ms) < 0) {
            err_sys("malloc");
            return -1;
        }
        return pump(ctx, c, dst, now);
    }
    memcpy(c->out[dst].data, ctx->rbuf, (size_t)n);
    c->out[dst].off = 0;
    c->out[dst].len = (size_t)n;
    return flush_pending(c, dst);
}

/* 한 단계를 처리한 뒤 연결을 닫을지, 감시할 이벤트를 어떻게 바꿀지 정한다 */
static void finish_step(relay_ctx *ctx, int slot, int rc)
{
    relay_conn *c = &ctx->conns[slot];

    /* 반쯤 닫기는 하지 않는다. 한쪽이 끊기면 이미 받은 데이터만 다 보내고 양쪽을 닫는다 */
    if (rc == 0 && c->eof && conn_drained(c)) {
        rc = -1;
    }
    if (rc == 0) {
        rc = update_events(ctx, slot);
    }
    if (rc < 0) {
        close_conn(ctx, slot);
    }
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
    if (events & EPOLLERR) {
        rc = -1;
    }
    if (rc == 0 && (events & EPOLLOUT)) {
        rc = flush_pending(c, side);
        if (rc == 0 && ctx->shaping) {
            rc = pump(ctx, c, side, shaper_now_ms());
        }
    }
    /* 읽기를 멈춘 쪽에서 끊김이 오면 더 받을 수 없으므로 남은 데이터를 버리고 닫는다 */
    if (rc == 0 && (events & EPOLLHUP) && !can_read(ctx, c, side)) {
        rc = -1;
    }
    if (rc == 0 && (events & (EPOLLIN | EPOLLHUP))) {
        rc = relay_read(ctx, c, side);
    }
    finish_step(ctx, slot, rc);
}

static void on_tick(relay_ctx *ctx)
{
    uint64_t expirations;
    long long now;

    if (read(ctx->timer_fd, &expirations, sizeof(expirations)) < 0 && errno != EAGAIN) {
        err_sys("read");
    }
    now = shaper_now_ms();
    for (int i = 0; i < MAX_CONNS; i++) {
        relay_conn *c = &ctx->conns[i];
        int drop_ms = ctx->opts->drop_after_ms;
        int rc = 0;
        if (!c->used) {
            continue;
        }
        if (drop_ms > 0 && now - c->opened_ms >= drop_ms) {
            out_msg("[#%u] 강제 끊김 (%dms)\n", c->id, drop_ms);
            close_conn(ctx, i);
            continue;
        }
        if (!ctx->shaping) {
            continue;
        }
        for (int s = 0; s < 2 && rc == 0; s++) {
            shaper_refill(&c->q[s], ctx->opts->rate_bps);
            rc = pump(ctx, c, s, now);
        }
        finish_step(ctx, i, rc);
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
    shaper_init(&c->q[SIDE_CLIENT]);
    shaper_init(&c->q[SIDE_SERVER]);
    if (set_nonblock(cfd) < 0 || set_nonblock(sfd) < 0 || add_to_epoll(ctx, slot) < 0) {
        close(cfd);
        close(sfd);
        return;
    }
    c->used = 1;
    c->opened_ms = shaper_now_ms();
    record_event(ctx, c, REC_OPEN, NULL, 0);
    ctx->total_conns++;
    ctx->st.active_conns++;
    ctx->stats_dirty = 1;
    out_msg("[#%u] 연결 %s → %s\n", id, caddr, saddr);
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
                err_sys("accept");
            }
            return;
        }
        format_addr((struct sockaddr *)&ss, sslen, caddr, sizeof(caddr));
        int slot = find_free_slot(ctx);
        if (slot < 0) {
            err_msg("연결 거부 %s: 최대 %d개까지만 중계합니다\n", caddr, MAX_CONNS);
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
            err_sys("epoll_wait");
            return -1;
        }
        for (int i = 0; i < n; i++) {
            if (events[i].data.u64 == LISTEN_TAG) {
                accept_clients(ctx);
            } else if (events[i].data.u64 == TIMER_TAG) {
                on_tick(ctx);
            } else {
                handle_conn_event(ctx, events[i].data.u64, events[i].events);
            }
        }
        report_stats(ctx, 0);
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
        err_sys("sigaction");
        return -1;
    }
    return 0;
}

static int watch_fd(relay_ctx *ctx, int fd, uint64_t tag)
{
    struct epoll_event ev;

    memset(&ev, 0, sizeof(ev));
    ev.events = EPOLLIN;
    ev.data.u64 = tag;
    if (epoll_ctl(ctx->epoll_fd, EPOLL_CTL_ADD, fd, &ev) < 0) {
        err_sys("epoll_ctl");
        return -1;
    }
    return 0;
}

__attribute__((format(printf, 3, 4))) static void append_opt(char *buf, size_t size,
                                                           const char *fmt, ...)
{
    size_t used = strlen(buf);
    va_list ap;

    if (used > 0) {
        snprintf(buf + used, size - used, ", ");
        used = strlen(buf);
    }
    va_start(ap, fmt);
    vsnprintf(buf + used, size - used, fmt, ap);
    va_end(ap);
}

static void print_start(const proxy_opts *o)
{
    char extra[OPTS_STR_LEN] = "";

    if (o->delay_ms > 0) {
        append_opt(extra, sizeof(extra), "지연 %dms", o->delay_ms);
    }
    if (o->rate_bps > 0) {
        append_opt(extra, sizeof(extra), "속도 %dB/s", o->rate_bps);
    }
    if (o->drop_after_ms > 0) {
        append_opt(extra, sizeof(extra), "끊김 %dms", o->drop_after_ms);
    }
    if (o->record_path != NULL) {
        append_opt(extra, sizeof(extra), "기록 %s", o->record_path);
    }
    out_msg("중계 시작: 0.0.0.0:%d → %s:%d%s%s%s\n", o->listen_port, o->target_host,
            o->target_port, extra[0] ? " (" : "", extra, extra[0] ? ")" : "");
}

static void finish_run(relay_ctx *ctx)
{
    /* 터미널이 찍은 ^C 뒤에 바로 이어 쓰지 않게 줄을 바꾼다 */
    if (stop_requested == STOP_BY_SIGNAL) {
        out_msg("\n");
    }
    for (int i = 0; i < MAX_CONNS; i++) {
        if (ctx->conns[i].used) {
            close_conn(ctx, i);
        }
    }
    out_msg("중계 종료: 연결 %u개, C→S %lluB, S→C %lluB\n", ctx->total_conns,
            ctx->total[SIDE_CLIENT], ctx->total[SIDE_SERVER]);
    report_stats(ctx, 1);
}

int proxy_run(const proxy_opts *opts, proxy_stats_cb cb, void *user)
{
    struct sigaction old_sa;
    int saved_errno;
    int rc = -1;

    quiet = cb != NULL;
    relay_ctx *ctx = calloc(1, sizeof(*ctx));
    if (ctx == NULL) {
        err_sys("calloc");
        return -1;
    }
    ctx->opts = opts;
    ctx->cb = cb;
    ctx->user = user;
    ctx->shaping = opts->delay_ms > 0 || opts->rate_bps > 0;
    ctx->listen_fd = -1;
    ctx->epoll_fd = -1;
    ctx->timer_fd = -1;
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
        err_sys("epoll_create1");
        goto out;
    }
    if (watch_fd(ctx, ctx->listen_fd, LISTEN_TAG) < 0) {
        goto out;
    }
    /* 큐 비우기, 강제 끊김 검사, 미뤄 둔 통계 알림은 100ms 마다 울리는 타이머가 맡는다 */
    if (ctx->shaping || opts->drop_after_ms > 0 || cb != NULL) {
        ctx->timer_fd = open_timer();
        if (ctx->timer_fd < 0 || watch_fd(ctx, ctx->timer_fd, TIMER_TAG) < 0) {
            goto out;
        }
    }
    /* 포트를 열 수 없을 때 기존 기록 파일을 지우지 않게 가장 마지막에 연다 */
    if (opts->record_path != NULL) {
        ctx->rec = rec_open(opts->record_path);
        if (ctx->rec == NULL) {
            err_msg("기록 파일을 열 수 없습니다: %s: %s\n", opts->record_path, strerror(errno));
            goto out;
        }
    }

    print_start(opts);
    rc = event_loop(ctx);
    finish_run(ctx);

out:
    saved_errno = errno;
    rec_close(ctx->rec);
    if (ctx->timer_fd >= 0) {
        close(ctx->timer_fd);
    }
    if (ctx->epoll_fd >= 0) {
        close(ctx->epoll_fd);
    }
    if (ctx->listen_fd >= 0) {
        close(ctx->listen_fd);
    }
    if (sigaction(SIGINT, &old_sa, NULL) < 0) {
        err_sys("sigaction");
    }
    /* 시작할 때 지우면 실행 직전에 온 proxy_stop() 을 놓치므로 끝날 때 지운다 */
    stop_requested = 0;
    free(ctx);
    errno = saved_errno;
    return rc;
}
