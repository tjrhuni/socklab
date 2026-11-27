/* 원격 조회 에이전트: 손님마다 스레드 하나로 한 줄 요청에 답한다 (담당: C) */
#include "protocol.h"

#include <arpa/inet.h>
#include <errno.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "diag.h"

#define LISTEN_BACKLOG 16
#define IDLE_TIMEOUT_SEC 30
#define FD_RETRY_NS (100 * 1000 * 1000)
#define LINE_TOO_LONG (-2)
#define DRAIN_TIMEOUT_SEC 1
#define DRAIN_MAX_BYTES (64 * 1024)
#define CMD_AUTH "AUTH "
#define CMD_PORTS "PORTS"
#define CMD_WATCH "WATCH "
#define CMD_QUIT "QUIT"

typedef struct {
    int fd;
    const char *token; /* NULL 이면 인증 없이 받는다 */
} client_arg;

/* 손님 한 명의 읽기 버퍼. 한 번의 read 에 여러 줄이 올 수 있어 남은 바이트를 보관한다 */
typedef struct {
    int fd;
    char buf[SL_LINE_MAX];
    size_t len;
} line_reader;

static volatile sig_atomic_t stop_requested;

static void on_sigint(int sig)
{
    (void)sig;
    stop_requested = 1;
}

/* MSG_NOSIGNAL 이 있어 손님이 끊겨도 SIGPIPE 대신 EPIPE 로 돌아온다 */
static int send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = send(fd, data, len, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

static int send_line(int fd, const char *line)
{
    char out[SL_LINE_MAX + 1];
    int n = snprintf(out, sizeof(out), "%s\n", line);
    if (n < 0 || (size_t)n >= sizeof(out)) {
        return -1;
    }
    return send_all(fd, out, (size_t)n);
}

/* 안 읽은 데이터를 남긴 채 close 하면 커널이 RST 를 보내 방금 보낸 ERR 줄이 손님에게 닿지 않는다.
 * 쓰기 쪽을 먼저 닫고 남은 입력을 잠깐 비운 뒤 닫는다 */
static void drain_before_close(int fd)
{
    char junk[SL_LINE_MAX];
    struct timeval tv = {DRAIN_TIMEOUT_SEC, 0};
    size_t total = 0;
    ssize_t n;

    if (shutdown(fd, SHUT_WR) < 0) {
        return;
    }
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    while (total < DRAIN_MAX_BYTES && (n = read(fd, junk, sizeof(junk))) > 0) {
        total += (size_t)n;
    }
}

/* 개행 전까지를 line 에 담는다. 1: 한 줄, 0: 손님이 닫음·시간 초과,
 * LINE_TOO_LONG: 줄이 너무 김, -1: 읽기 오류 */
static int read_line(line_reader *r, char *line, size_t cap)
{
    for (;;) {
        char *nl = memchr(r->buf, '\n', r->len);
        if (nl != NULL) {
            size_t n = (size_t)(nl - r->buf);
            /* nc 나 텔넷은 줄 끝에 \r\n 을 보내기도 한다 */
            size_t keep = (n > 0 && r->buf[n - 1] == '\r') ? n - 1 : n;
            if (keep >= cap) {
                return LINE_TOO_LONG;
            }
            memcpy(line, r->buf, keep);
            line[keep] = '\0';
            r->len -= n + 1;
            memmove(r->buf, nl + 1, r->len);
            return 1;
        }
        if (r->len >= sizeof(r->buf)) {
            return LINE_TOO_LONG;
        }
        ssize_t got = read(r->fd, r->buf + r->len, sizeof(r->buf) - r->len);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            return 0;
        }
        if (got < 0) {
            return -1;
        }
        if (got == 0) {
            return 0;
        }
        r->len += (size_t)got;
    }
}

/* diag_* 결과를 한 줄씩 보내고 END 로 끝낸다. 실패하면 ERR 한 줄 뒤에 END */
static int send_sockets(int fd, int rc, sl_sock_info *list, size_t n)
{
    char line[SL_LINE_MAX];
    int ret = 0;

    if (rc < 0) {
        snprintf(line, sizeof(line), "ERR %s", strerror(errno));
        ret = send_line(fd, line);
        goto out;
    }
    for (size_t i = 0; i < n && ret == 0; i++) {
        if (diag_to_text(&list[i], line, sizeof(line)) < 0) {
            snprintf(line, sizeof(line), "ERR %s", strerror(errno));
            ret = send_line(fd, line);
            break;
        }
        ret = send_line(fd, line);
    }
out:
    free(list);
    if (ret == 0) {
        ret = send_line(fd, "END");
    }
    return ret;
}

static int handle_watch(int fd, const char *arg)
{
    char *end;
    sl_sock_info *list = NULL;
    size_t n = 0;

    errno = 0;
    long pid = strtol(arg, &end, 10);
    if (errno != 0 || end == arg || *end != '\0' || pid <= 0 || pid > INT_MAX) {
        return send_line(fd, "ERR pid 가 올바르지 않습니다");
    }
    int rc = diag_watch_pid((pid_t)pid, &list, &n);
    return send_sockets(fd, rc, list, n);
}

static void *serve_client(void *p)
{
    client_arg *arg = p;
    line_reader reader = {.fd = arg->fd};
    char line[SL_LINE_MAX];
    int authed = arg->token == NULL;
    int rc;

    while ((rc = read_line(&reader, line, sizeof(line))) == 1) {
        int sent;
        if (strncmp(line, CMD_AUTH, strlen(CMD_AUTH)) == 0) {
            const char *given = line + strlen(CMD_AUTH);
            if (arg->token != NULL && strcmp(given, arg->token) != 0) {
                /* 어차피 끊을 손님이라 보내기 실패는 따로 처리하지 않는다 */
                (void)send_line(arg->fd, "ERR 토큰이 틀렸습니다");
                break;
            }
            authed = 1;
            sent = send_line(arg->fd, "OK");
        } else if (strcmp(line, CMD_QUIT) == 0) {
            break;
        } else if (!authed) {
            sent = send_line(arg->fd, "ERR 먼저 AUTH 하세요");
        } else if (strcmp(line, CMD_PORTS) == 0) {
            sl_sock_info *list = NULL;
            size_t n = 0;
            int drc = diag_list_sockets(&list, &n);
            sent = send_sockets(arg->fd, drc, list, n);
        } else if (strncmp(line, CMD_WATCH, strlen(CMD_WATCH)) == 0) {
            sent = handle_watch(arg->fd, line + strlen(CMD_WATCH));
        } else {
            sent = send_line(arg->fd, "ERR 알 수 없는 요청");
        }
        if (sent < 0) {
            break;
        }
    }
    if (rc == LINE_TOO_LONG) {
        /* 어차피 끊을 손님이라 보내기 실패는 따로 처리하지 않는다 */
        (void)send_line(arg->fd, "ERR 줄이 너무 깁니다");
        drain_before_close(arg->fd);
    }
    close(arg->fd);
    free(arg);
    return NULL;
}

static int open_listener(int port, int bind_any)
{
    struct sockaddr_in addr;
    int one = 1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        perror("socket");
        return -1;
    }
    /* 에이전트를 껐다 바로 켤 때 TIME_WAIT 때문에 bind 가 실패하지 않게 한다 */
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) < 0) {
        perror("setsockopt");
        goto fail;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    /* 기본은 같은 PC 에서만 접속. 다른 PC 를 허용하면 main 이 토큰을 요구한다 */
    addr.sin_addr.s_addr = htonl(bind_any ? INADDR_ANY : INADDR_LOOPBACK);
    addr.sin_port = htons((uint16_t)port);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        goto fail;
    }
    if (listen(fd, LISTEN_BACKLOG) < 0) {
        perror("listen");
        goto fail;
    }
    return fd;

fail:
    close(fd);
    return -1;
}

static int start_client(int cfd, const char *token)
{
    struct timeval idle = {.tv_sec = IDLE_TIMEOUT_SEC};
    pthread_t tid;

    if (setsockopt(cfd, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof(idle)) < 0) {
        perror("setsockopt");
        return -1;
    }
    client_arg *arg = malloc(sizeof(*arg));
    if (arg == NULL) {
        perror("malloc");
        return -1;
    }
    arg->fd = cfd;
    arg->token = token;
    /* 새 스레드는 만든 스레드의 시그널 마스크를 물려받는다. SIGINT 를 막은 채 만들어
     * Ctrl+C 가 늘 accept 중인 메인 스레드로 가서 루프를 끝내게 한다 */
    sigset_t block;
    sigset_t old;
    sigemptyset(&block);
    sigaddset(&block, SIGINT);
    pthread_sigmask(SIG_BLOCK, &block, &old);
    int err = pthread_create(&tid, NULL, serve_client, arg);
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (err != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        free(arg);
        return -1;
    }
    /* 손님 스레드는 끝나면 스스로 정리되게 해서 join 할 필요가 없게 한다 */
    /* 방금 만든 스레드라 detach 는 실패하지 않는다 (ESRCH·EINVAL 이 생길 수 없음) */
    (void)pthread_detach(tid);
    return 0;
}

/* 손님 한 명이 연결 도중 끊었거나(ECONNABORTED·EPROTO) 잠깐 자원이 모자란 경우는
 * 에이전트를 끌 이유가 아니다. fd 가 바닥났으면 같은 오류가 바로 반복되므로 잠깐 쉰다 */
static int accept_error_is_temporary(int err)
{
    struct timespec pause = {.tv_nsec = FD_RETRY_NS};

    switch (err) {
    case ECONNABORTED:
    case EPROTO:
        return 1;
    case EMFILE:
    case ENFILE:
    case ENOBUFS:
    case ENOMEM:
        perror("accept");
        /* 쉬는 도중 Ctrl+C 로 깨어나도 루프가 stop_requested 를 다시 보므로 괜찮다 */
        (void)nanosleep(&pause, NULL);
        return 1;
    default:
        return 0;
    }
}

int agent_run(int port, int bind_any, const char *token)
{
    struct sigaction sa;
    struct sigaction old_int;
    struct sigaction old_pipe;
    int rc = 0;

    /* main 도 막지만, 외부에 열면서 토큰이 없으면 아무나 조회할 수 있으므로 여기서 한 번 더 막는다 */
    if (bind_any && (token == NULL || token[0] == '\0')) {
        fprintf(stderr, "--any 로 열 때는 비어 있지 않은 토큰이 필요합니다\n");
        return -1;
    }

    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    /* SA_RESTART 를 빼야 accept 가 Ctrl+C 에 EINTR 로 깨어나 루프를 끝낸다 */
    sa.sa_handler = on_sigint;
    if (sigaction(SIGINT, &sa, &old_int) < 0) {
        perror("sigaction");
        return -1;
    }
    sa.sa_handler = SIG_IGN;
    if (sigaction(SIGPIPE, &sa, &old_pipe) < 0) {
        perror("sigaction");
        /* 직전에 성공한 설정을 되돌리는 것이라 실패하지 않는다 */
        (void)sigaction(SIGINT, &old_int, NULL);
        return -1;
    }
    stop_requested = 0;

    int lfd = open_listener(port, bind_any);
    if (lfd < 0) {
        rc = -1;
        goto out;
    }
    printf("에이전트 시작: %s:%d (%s)\n", bind_any ? "0.0.0.0" : "127.0.0.1", port,
           token != NULL ? "토큰 사용" : "토큰 없음");
    fflush(stdout);

    while (!stop_requested) {
        int cfd = accept(lfd, NULL, NULL);
        if (cfd < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (accept_error_is_temporary(errno)) {
                continue;
            }
            perror("accept");
            rc = -1;
            break;
        }
        if (start_client(cfd, token) < 0) {
            /* 손님에게 아무것도 보내지 않은 소켓이라 닫기 실패는 할 일이 없다 */
            (void)close(cfd);
        }
    }
    close(lfd);
    printf("에이전트 종료\n");

out:
    /* 시작할 때 받아 둔 핸들러로 되돌리는 것이라 실패하지 않는다 */
    (void)sigaction(SIGPIPE, &old_pipe, NULL);
    (void)sigaction(SIGINT, &old_int, NULL);
    return rc;
}
