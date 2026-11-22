/* 원격 조회 클라이언트: 에이전트에 PORTS 를 물어 ports 와 같은 표로 보여 준다 (담당: C) */
#include "protocol.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "table.h"

#define CONNECT_TIMEOUT_MS 5000
#define REPLY_TIMEOUT_SEC 10
#define PORT_STR_LEN 8

typedef struct {
    int fd;
    char buf[SL_LINE_MAX];
    size_t len;
} line_reader;

static void cannot_connect(const char *host, int port, const char *why)
{
    fprintf(stderr, "연결할 수 없습니다: %s:%d (%s)\n", host, port, why);
}

/* 5초 안에 붙지 않으면 포기하려고 논블로킹으로 connect 한 뒤 poll 로 기다린다 */
static int connect_timeout(const struct addrinfo *ai, const char **why)
{
    int fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (fd < 0) {
        *why = strerror(errno);
        return -1;
    }
    int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) {
        *why = strerror(errno);
        goto fail;
    }
    if (connect(fd, ai->ai_addr, ai->ai_addrlen) < 0) {
        if (errno != EINPROGRESS) {
            *why = strerror(errno);
            goto fail;
        }
        struct pollfd p = {.fd = fd, .events = POLLOUT};
        int r = poll(&p, 1, CONNECT_TIMEOUT_MS);
        if (r <= 0) {
            *why = r == 0 ? "5초 안에 응답이 없습니다" : strerror(errno);
            goto fail;
        }
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) < 0 || err != 0) {
            *why = strerror(err != 0 ? err : errno);
            goto fail;
        }
    }
    struct timeval reply = {.tv_sec = REPLY_TIMEOUT_SEC};
    if (fcntl(fd, F_SETFL, flags) < 0 ||
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &reply, sizeof(reply)) < 0) {
        *why = strerror(errno);
        goto fail;
    }
    return fd;

fail:
    close(fd);
    return -1;
}

static int open_conn(const char *host, int port)
{
    struct addrinfo hints;
    struct addrinfo *res;
    char port_str[PORT_STR_LEN];
    const char *why = "주소를 찾을 수 없습니다";

    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(port_str, sizeof(port_str), "%d", port);
    int gai = getaddrinfo(host, port_str, &hints, &res);
    if (gai != 0) {
        cannot_connect(host, port, gai_strerror(gai));
        return -1;
    }
    /* 이름 하나에 주소가 여러 개(IPv4·IPv6)일 수 있어 붙을 때까지 차례로 시도한다 */
    int fd = -1;
    for (struct addrinfo *ai = res; ai != NULL && fd < 0; ai = ai->ai_next) {
        fd = connect_timeout(ai, &why);
    }
    freeaddrinfo(res);
    if (fd < 0) {
        cannot_connect(host, port, why);
    }
    return fd;
}

static int send_line(int fd, const char *line)
{
    char out[SL_LINE_MAX + 1];
    int n = snprintf(out, sizeof(out), "%s\n", line);
    if (n < 0 || (size_t)n >= sizeof(out)) {
        return -1;
    }
    for (int off = 0; off < n;) {
        ssize_t w = send(fd, out + off, (size_t)(n - off), MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) {
            continue;
        }
        if (w < 0) {
            return -1;
        }
        off += (int)w;
    }
    return 0;
}

/* 개행 전까지를 line 에 담는다. 1: 한 줄, 0: 에이전트가 닫음, -1: 시간 초과·오류 */
static int read_line(line_reader *r, char *line, size_t cap)
{
    for (;;) {
        char *nl = memchr(r->buf, '\n', r->len);
        if (nl != NULL) {
            size_t n = (size_t)(nl - r->buf);
            if (n >= cap) {
                return -1;
            }
            memcpy(line, r->buf, n);
            line[n] = '\0';
            r->len -= n + 1;
            memmove(r->buf, nl + 1, r->len);
            return 1;
        }
        if (r->len >= sizeof(r->buf)) {
            return -1;
        }
        ssize_t got = read(r->fd, r->buf + r->len, sizeof(r->buf) - r->len);
        if (got < 0 && errno == EINTR) {
            continue;
        }
        if (got <= 0) {
            return got == 0 ? 0 : -1;
        }
        r->len += (size_t)got;
    }
}

static int authenticate(line_reader *r, const char *token)
{
    char cmd[SL_LINE_MAX];
    char reply[SL_LINE_MAX];

    snprintf(cmd, sizeof(cmd), "AUTH %s", token);
    if (send_line(r->fd, cmd) < 0 || read_line(r, reply, sizeof(reply)) != 1 ||
        strcmp(reply, "OK") != 0) {
        fprintf(stderr, "인증 실패: 토큰을 확인하세요\n");
        return -1;
    }
    return 0;
}

/* END 가 올 때까지 받은 줄을 표로 그린다. ERR 줄은 에이전트 쪽 오류라 그대로 알린다 */
static int print_ports(line_reader *r)
{
    char line[SL_LINE_MAX];
    int failed = 0;
    int rc;

    if (send_line(r->fd, "PORTS") < 0) {
        perror("send");
        return -1;
    }
    table_header(stdout);
    /* 표 머리가 stderr 의 오류 문구보다 먼저 보이게 바로 내보낸다 */
    fflush(stdout);
    while ((rc = read_line(r, line, sizeof(line))) == 1) {
        char *fields[TABLE_FIELDS];
        if (strcmp(line, "END") == 0) {
            return failed ? -1 : 0;
        }
        if (strncmp(line, "ERR ", 4) == 0) {
            fprintf(stderr, "에이전트 오류: %s\n", line + 4);
            failed = 1;
        } else if (table_split(line, fields) == 0) {
            table_row(stdout, fields);
        } else {
            fprintf(stderr, "알 수 없는 응답: %s\n", line);
            failed = 1;
        }
    }
    fprintf(stderr, rc == 0 ? "에이전트가 연결을 끊었습니다\n" : "에이전트 응답이 없습니다\n");
    return -1;
}

int remote_query(const char *host, int port, const char *token)
{
    line_reader reader = {.fd = -1};
    int rc = -1;

    reader.fd = open_conn(host, port);
    if (reader.fd < 0) {
        return -1;
    }
    if (token != NULL && authenticate(&reader, token) < 0) {
        goto out;
    }
    rc = print_ports(&reader);
    send_line(reader.fd, "QUIT");

out:
    close(reader.fd);
    return rc;
}
