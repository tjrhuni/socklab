/* 기록 파일을 읽어 클라이언트가 보냈던 데이터를 서버에 다시 보내기 (담당: B) */
#include "record.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define MAX_REPLAY_CONNS 64
#define MAX_EVENT_LEN (16 * 1024 * 1024)
#define DRAIN_BUF_SIZE 16384
#define PORT_STR_LEN 16
#define WAIT_SLICE_MS 10
/* 마지막으로 보낸 데이터에 대한 서버 응답까지 세려고 끝에서 잠깐 더 받는다 */
#define LINGER_MS 300

typedef struct {
    uint32_t id;
    int fd; /* -1 이면 빈 칸 */
} replay_conn;

typedef struct {
    const char *host;
    int port;
    int file_fd;
    off_t file_size;
    unsigned opened;
    unsigned failed;
    unsigned long long sent;
    unsigned long long received;
    char *data;
    size_t data_cap;
    replay_conn conns[MAX_REPLAY_CONNS];
} replay_ctx;

static long long now_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(long ms)
{
    struct timespec req = {ms / 1000, (ms % 1000) * 1000000L};
    struct timespec rem;

    while (nanosleep(&req, &rem) < 0 && errno == EINTR) {
        req = rem;
    }
}

static void close_conn(replay_conn *rc)
{
    close(rc->fd);
    rc->fd = -1;
}

/* 서버 응답은 쓰지 않지만 읽어 두지 않으면 서버의 보내기 버퍼가 차서 서버가 멈출 수 있다 */
static void drain(replay_ctx *ctx)
{
    char buf[DRAIN_BUF_SIZE];

    for (int i = 0; i < MAX_REPLAY_CONNS; i++) {
        replay_conn *rc = &ctx->conns[i];
        while (rc->fd >= 0) {
            ssize_t n = read(rc->fd, buf, sizeof(buf));
            if (n > 0) {
                ctx->received += (unsigned long long)n;
            } else if (n < 0 && errno == EINTR) {
                continue;
            } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                break;
            } else {
                close_conn(rc);
            }
        }
    }
}

/* 기다리는 동안에도 응답을 계속 받아 내려고 짧게 나눠 잔다 */
static void wait_until(replay_ctx *ctx, long long target_ms)
{
    for (;;) {
        drain(ctx);
        long long left = target_ms - now_ms();
        if (left <= 0) {
            return;
        }
        sleep_ms(left < WAIT_SLICE_MS ? (long)left : WAIT_SLICE_MS);
    }
}

static int connect_server(const char *host, int port, const char **why)
{
    struct addrinfo hints;
    struct addrinfo *res = NULL;
    char port_str[PORT_STR_LEN];
    int fd = -1;

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_str, sizeof(port_str), "%d", port);
    int rc = getaddrinfo(host, port_str, &hints, &res);
    if (rc != 0) {
        *why = gai_strerror(rc);
        return -1;
    }
    for (struct addrinfo *ai = res; ai != NULL && fd < 0; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd >= 0 && connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
            *why = strerror(errno);
            close(fd);
            fd = -1;
        } else if (fd < 0) {
            *why = strerror(errno);
        }
    }
    freeaddrinfo(res);
    if (fd < 0) {
        return -1;
    }
    /* 응답을 읽어 버릴 때 받을 것이 없으면 기다리지 않고 바로 다음 일을 하려고 논블로킹으로 둔다 */
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        *why = strerror(errno);
        close(fd);
        return -1;
    }
    return fd;
}

static replay_conn *find_conn(replay_ctx *ctx, uint32_t id)
{
    for (int i = 0; i < MAX_REPLAY_CONNS; i++) {
        if (ctx->conns[i].fd >= 0 && ctx->conns[i].id == id) {
            return &ctx->conns[i];
        }
    }
    return NULL;
}

static void open_conn(replay_ctx *ctx, uint32_t id)
{
    replay_conn *slot = find_conn(ctx, id);
    const char *why = "연결이 너무 많습니다";

    if (slot != NULL) {
        close_conn(slot);
    }
    for (int i = 0; i < MAX_REPLAY_CONNS && slot == NULL; i++) {
        if (ctx->conns[i].fd < 0) {
            slot = &ctx->conns[i];
        }
    }
    int fd = slot != NULL ? connect_server(ctx->host, ctx->port, &why) : -1;
    if (fd < 0) {
        fprintf(stderr, "[#%u] 서버 연결 실패: %s\n", id, why);
        ctx->failed++;
        return;
    }
    slot->id = id;
    slot->fd = fd;
    ctx->opened++;
}

static void send_data(replay_ctx *ctx, replay_conn *rc, const char *data, size_t len)
{
    while (len > 0 && rc->fd >= 0) {
        ssize_t n = write(rc->fd, data, len);
        if (n > 0) {
            data += n;
            len -= (size_t)n;
            ctx->sent += (unsigned long long)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            /* 서버가 받는 속도가 느리면 응답을 비워 주며 잠깐 기다렸다 이어 쓴다 */
            drain(ctx);
            sleep_ms(1);
        } else {
            fprintf(stderr, "[#%u] 보내기 실패: %s\n", rc->id, strerror(errno));
            close_conn(rc);
        }
    }
}

/* 1: 다 읽음, 0: 읽기 전에 파일 끝, -1: 중간에 끝나거나 읽기 오류 */
static int read_full(int fd, void *buf, size_t len)
{
    char *p = buf;
    size_t got = 0;

    while (got < len) {
        ssize_t n = read(fd, p + got, len - got);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            return (n == 0 && got == 0) ? 0 : -1;
        }
        got += (size_t)n;
    }
    return 1;
}

static int handle_event(replay_ctx *ctx, const rec_event *ev)
{
    if (ev->dir != REC_DIR_C2S) {
        /* 서버가 보냈던 데이터는 다시 보내지 않으므로 읽지 않고 건너뛴다.
         * lseek 는 파일 끝을 넘어도 실패하지 않으므로 잘린 파일은 크기와 비교해 알아낸다 */
        if (ev->len > 0) {
            off_t pos = lseek(ctx->file_fd, ev->len, SEEK_CUR);
            if (pos < 0 || pos > ctx->file_size) {
                return -1;
            }
        }
        if (ev->dir == REC_OPEN) {
            open_conn(ctx, ev->conn_id);
        } else if (ev->dir == REC_CLOSE) {
            replay_conn *rc = find_conn(ctx, ev->conn_id);
            if (rc != NULL) {
                /* 바로 닫으면 아직 오지 않은 서버 응답을 놓친다. 보내기만 끝내고,
                 * 서버가 닫으면 drain 이 닫는다 (남은 것은 끝에서 LINGER_MS 뒤 닫는다) */
                drain(ctx);
                if (rc->fd >= 0 && shutdown(rc->fd, SHUT_WR) < 0) {
                    close_conn(rc);
                }
            }
        }
        return 0;
    }
    if (ev->len > ctx->data_cap) {
        char *p = realloc(ctx->data, ev->len);
        if (p == NULL) {
            return -1;
        }
        ctx->data = p;
        ctx->data_cap = ev->len;
    }
    if (read_full(ctx->file_fd, ctx->data, ev->len) != 1) {
        return -1;
    }
    replay_conn *rc = find_conn(ctx, ev->conn_id);
    if (rc != NULL) {
        send_data(ctx, rc, ctx->data, ev->len);
    }
    return 0;
}

static int replay_events(replay_ctx *ctx, int keep_timing)
{
    long long start_ms = now_ms();
    long long base_us = -1;
    rec_event ev;

    for (;;) {
        int r = read_full(ctx->file_fd, &ev, sizeof(ev));
        if (r == 0) {
            return 0;
        }
        if (r < 0 || ev.len > MAX_EVENT_LEN) {
            goto corrupt;
        }
        /* 첫 이벤트를 0 으로 맞춰, 기록을 켜고 한참 뒤에 연결했어도 바로 재생을 시작한다 */
        if (base_us < 0) {
            base_us = (long long)ev.t_us;
        }
        if (keep_timing) {
            wait_until(ctx, start_ms + ((long long)ev.t_us - base_us) / 1000);
        } else {
            drain(ctx);
        }
        if (handle_event(ctx, &ev) < 0) {
            goto corrupt;
        }
    }

corrupt:
    fprintf(stderr, "기록 파일이 손상되었거나 중간에 끝났습니다\n");
    return -1;
}

static int check_header(replay_ctx *ctx)
{
    rec_header h;
    int fd = ctx->file_fd;

    ctx->file_size = lseek(fd, 0, SEEK_END);
    if (ctx->file_size < 0 || lseek(fd, 0, SEEK_SET) < 0) {
        return -1;
    }
    if (read_full(fd, &h, sizeof(h)) != 1) {
        return -1;
    }
    if (memcmp(h.magic, REC_MAGIC, sizeof(h.magic)) != 0 || h.version != REC_VERSION) {
        return -1;
    }
    return 0;
}

int replay_run(const char *path, const char *host, int port, int keep_timing)
{
    replay_ctx ctx;
    long long start_ms;
    int rc;

    memset(&ctx, 0, sizeof(ctx));
    for (int i = 0; i < MAX_REPLAY_CONNS; i++) {
        ctx.conns[i].fd = -1;
    }
    ctx.host = host;
    ctx.port = port;
    ctx.file_fd = open(path, O_RDONLY);
    if (ctx.file_fd < 0) {
        fprintf(stderr, "기록 파일을 열 수 없습니다: %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (check_header(&ctx) < 0) {
        fprintf(stderr, "기록 파일이 아닙니다: %s\n", path);
        close(ctx.file_fd);
        return -1;
    }

    printf("재생 시작: %s → %s:%d%s\n", path, host, port, keep_timing ? "" : " (기다리지 않음)");
    fflush(stdout);
    start_ms = now_ms();
    rc = replay_events(&ctx, keep_timing);
    wait_until(&ctx, now_ms() + LINGER_MS);
    for (int i = 0; i < MAX_REPLAY_CONNS; i++) {
        if (ctx.conns[i].fd >= 0) {
            close_conn(&ctx.conns[i]);
        }
    }
    printf("재생 완료: 연결 %u개, 보낸 %lluB, 받은 %lluB, 걸린 시간 %.1f초\n", ctx.opened, ctx.sent,
           ctx.received, (double)(now_ms() - start_ms) / 1000.0);

    free(ctx.data);
    close(ctx.file_fd);
    if (rc == 0 && ctx.failed > 0) {
        fprintf(stderr, "서버에 연결하지 못한 연결이 %u개 있습니다\n", ctx.failed);
        return -1;
    }
    return rc;
}
