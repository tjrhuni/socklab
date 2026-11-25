/* socklab 명령 분기 (담당: C) */
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#include "diag.h"
#include "protocol.h"
#include "proxy.h"
#include "record.h"
#include "remote/table.h"
#include "ui.h"
#include "util.h"

/* 종료 코드: 성공 0, 실행 실패 1, 사용법 오류 2 */
enum { EXIT_OK = 0, EXIT_FAIL = 1, EXIT_USAGE = 2 };

#define ENDPOINT_LEN (SL_ADDR_LEN + 8)
#define NUM_LEN 24

typedef struct {
    const char *name;
    int (*fn)(int, char **);
    const char *usage;
    const char *example;
} command;

static const command *find_command(const char *name);
static const command *all_commands(size_t *count);

static void print_command(FILE *out, const command *c)
{
    fprintf(out, "  socklab %s\n      예: %s\n", c->usage, c->example);
}

static void usage_all(FILE *out)
{
    size_t n;
    const command *cmds = all_commands(&n);

    fprintf(out, "사용법:\n");
    for (size_t i = 0; i < n; i++) {
        print_command(out, &cmds[i]);
    }
    fprintf(out, "  socklab help\n");
}

/* 무엇이 틀렸는지 한 줄 알리고 그 명령의 사용법을 보여 준다 */
static int bad_usage(const char *cmd, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);

    const command *c = find_command(cmd);
    if (c != NULL) {
        fprintf(stderr, "사용법:\n");
        print_command(stderr, c);
    }
    return EXIT_USAGE;
}

/* 0 이상 정수만 받는다. atoi 와 달리 "abc"·"12abc"·음수를 거른다 */
static int parse_nonneg(const char *s, int *out)
{
    char *end;

    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 0 || v > INT_MAX) {
        return -1;
    }
    *out = (int)v;
    return 0;
}

/* "host:port" 또는 "[v6주소]:port" 를 나눈다. 성공 시 0 */
static int split_host_port(const char *s, char *host, size_t hostlen, int *port)
{
    const char *start = s;
    const char *end;
    const char *port_str;

    if (*s == '[') {
        start = s + 1;
        end = strstr(start, "]:");
        if (end == NULL) {
            return -1;
        }
        port_str = end + 2;
    } else {
        end = strrchr(s, ':');
        if (end == NULL) {
            return -1;
        }
        port_str = end + 1;
    }
    size_t len = (size_t)(end - start);
    /* 대괄호 없는 IPv6 는 어디까지가 주소인지 알 수 없어 거부한다 */
    if (len == 0 || len >= hostlen || (*s != '[' && memchr(start, ':', len) != NULL)) {
        return -1;
    }
    memcpy(host, start, len);
    host[len] = '\0';
    *port = sl_parse_port(port_str);
    return *port < 0 ? -1 : 0;
}

/* 옵션 뒤의 값을 꺼낸다. 값이 없거나 다음 자리가 옵션(--로 시작)이면 NULL.
 * "--record --delay 100" 이 "--delay" 라는 파일에 기록하는 일을 막는다 */
static const char *take_value(int *i, int argc, char **argv)
{
    if (*i + 1 >= argc || strncmp(argv[*i + 1], "--", 2) == 0) {
        return NULL;
    }
    *i += 1;
    return argv[*i];
}

static void format_endpoint(char *buf, size_t len, int family, const char *addr, uint16_t port)
{
    if (family == AF_INET6) {
        snprintf(buf, len, "[%s]:%u", addr, port);
    } else {
        snprintf(buf, len, "%s:%u", addr, port);
    }
}

static void print_sock(const sl_sock_info *s)
{
    char port[NUM_LEN];
    char pid[NUM_LEN];
    char local[ENDPOINT_LEN];
    char remote[ENDPOINT_LEN];
    char sendq[NUM_LEN];
    char recvq[NUM_LEN];

    snprintf(port, sizeof(port), "%u", s->local_port);
    if (s->pid > 0) {
        snprintf(pid, sizeof(pid), "%d", (int)s->pid);
    } else {
        snprintf(pid, sizeof(pid), "-");
    }
    format_endpoint(local, sizeof(local), s->family, s->local_addr, s->local_port);
    format_endpoint(remote, sizeof(remote), s->family, s->remote_addr, s->remote_port);
    snprintf(sendq, sizeof(sendq), "%u", s->tx_queue);
    snprintf(recvq, sizeof(recvq), "%u", s->rx_queue);

    /* remote 가 받는 diag_to_text 한 줄과 같은 9칸으로 맞춰 같은 함수로 그린다 */
    const char *row[TABLE_FIELDS] = {
        port,   diag_state_name(s->state), pid,   s->comm[0] ? s->comm : "-",
        local,  remote,                    sendq, recvq,
        diag_cause_text(diag_explain(s)),
    };
    remote_table_row(stdout, row);
}

static int cmd_ports(int argc, char **argv)
{
    sl_sock_info *list = NULL;
    size_t n = 0;
    int rc;

    if (argc > 3) {
        return bad_usage("ports", "인자가 너무 많습니다: %s", argv[3]);
    }
    if (argc == 3) {
        int port = sl_parse_port(argv[2]);
        if (port < 0) {
            return bad_usage("ports", "잘못된 포트: %s (1~65535)", argv[2]);
        }
        rc = diag_find_port((uint16_t)port, &list, &n);
    } else {
        rc = diag_list_sockets(&list, &n);
    }
    if (rc < 0) {
        return EXIT_FAIL;
    }

    remote_table_header(stdout);
    for (size_t i = 0; i < n; i++) {
        print_sock(&list[i]);
    }
    free(list);
    return EXIT_OK;
}

static int cmd_kill(int argc, char **argv)
{
    if (argc < 3) {
        return bad_usage("kill", "포트를 적어 주세요");
    }
    int port = sl_parse_port(argv[2]);
    if (port < 0) {
        return bad_usage("kill", "잘못된 포트: %s (1~65535)", argv[2]);
    }
    if (argc >= 4 && strcmp(argv[3], "-9") != 0) {
        return bad_usage("kill", "알 수 없는 인자: %s", argv[3]);
    }
    if (argc > 4) {
        return bad_usage("kill", "인자가 너무 많습니다: %s", argv[4]);
    }
    int force = argc == 4;
    return diag_kill_port((uint16_t)port, force) < 0 ? EXIT_FAIL : EXIT_OK;
}

static int cmd_watch(int argc, char **argv)
{
    int pid;

    if (argc < 3) {
        return bad_usage("watch", "pid 를 적어 주세요");
    }
    if (argc > 3) {
        return bad_usage("watch", "인자가 너무 많습니다: %s", argv[3]);
    }
    if (parse_nonneg(argv[2], &pid) < 0 || pid == 0) {
        return bad_usage("watch", "잘못된 pid: %s (1 이상의 정수)", argv[2]);
    }
    return ui_watch((pid_t)pid) < 0 ? EXIT_FAIL : EXIT_OK;
}

static int cmd_proxy(int argc, char **argv)
{
    proxy_opts o;
    int use_ui = 0;
    memset(&o, 0, sizeof(o));

    if (argc < 4) {
        return bad_usage("proxy", "듣는 포트와 대상 주소를 적어 주세요");
    }
    o.listen_port = sl_parse_port(argv[2]);
    if (o.listen_port < 0) {
        return bad_usage("proxy", "잘못된 듣는 포트: %s (1~65535)", argv[2]);
    }
    if (split_host_port(argv[3], o.target_host, sizeof(o.target_host), &o.target_port) < 0) {
        return bad_usage("proxy", "잘못된 대상 주소: %s (예: 127.0.0.1:8080, [::1]:8080)",
                         argv[3]);
    }
    for (int i = 4; i < argc; i++) {
        const char *opt = argv[i];
        int *num = NULL;
        if (strcmp(opt, "--show") == 0) {
            o.show_data = 1;
            continue;
        }
        if (strcmp(opt, "--ui") == 0) {
            use_ui = 1;
            continue;
        }
        if (strcmp(opt, "--delay") == 0) {
            num = &o.delay_ms;
        } else if (strcmp(opt, "--rate") == 0) {
            num = &o.rate_bps;
        } else if (strcmp(opt, "--drop") == 0) {
            num = &o.drop_after_ms;
        } else if (strcmp(opt, "--record") != 0) {
            return bad_usage("proxy", "알 수 없는 옵션: %s", opt);
        }
        const char *val = take_value(&i, argc, argv);
        if (val == NULL) {
            return bad_usage("proxy", "%s 뒤에 값이 필요합니다", opt);
        }
        if (num == NULL) {
            o.record_path = val;
        } else if (parse_nonneg(val, num) < 0) {
            return bad_usage("proxy", "%s 값이 잘못되었습니다: %s (0 이상의 정수)", opt, val);
        }
    }
    if (use_ui) {
        /* --show 는 터미널에 줄을 찍어 ncurses 화면을 깨므로 화면 모드에서는 끈다 */
        o.show_data = 0;
        return ui_proxy(&o) < 0 ? EXIT_FAIL : EXIT_OK;
    }
    return proxy_run(&o, NULL, NULL) < 0 ? EXIT_FAIL : EXIT_OK;
}

static int cmd_replay(int argc, char **argv)
{
    char host[SL_HOST_LEN];
    int port;

    if (argc < 4) {
        return bad_usage("replay", "기록 파일과 대상 주소를 적어 주세요");
    }
    if (split_host_port(argv[3], host, sizeof(host), &port) < 0) {
        return bad_usage("replay", "잘못된 대상 주소: %s (예: 127.0.0.1:8080)", argv[3]);
    }
    if (argc >= 5 && strcmp(argv[4], "--fast") != 0) {
        return bad_usage("replay", "알 수 없는 인자: %s", argv[4]);
    }
    if (argc > 5) {
        return bad_usage("replay", "인자가 너무 많습니다: %s", argv[5]);
    }
    int keep_timing = argc != 5;
    return replay_run(argv[2], host, port, keep_timing) < 0 ? EXIT_FAIL : EXIT_OK;
}

/* agent·remote 가 함께 쓰는 --port·--token 해석. 처리했으면 1, 모르는 옵션이면 0, 오류면 -1 */
static int parse_conn_opt(const char *cmd, int *i, int argc, char **argv, int *port,
                          const char **token, int *usage_rc)
{
    const char *opt = argv[*i];
    if (strcmp(opt, "--port") != 0 && strcmp(opt, "--token") != 0) {
        return 0;
    }
    const char *val = take_value(i, argc, argv);
    if (val == NULL) {
        *usage_rc = bad_usage(cmd, "%s 뒤에 값이 필요합니다", opt);
        return -1;
    }
    if (strcmp(opt, "--port") == 0) {
        *port = sl_parse_port(val);
        if (*port < 0) {
            *usage_rc = bad_usage(cmd, "잘못된 포트: %s (1~65535)", val);
            return -1;
        }
    } else {
        if (*val == '\0') {
            *usage_rc = bad_usage(cmd, "토큰이 비어 있습니다");
            return -1;
        }
        *token = val;
    }
    return 1;
}

static int cmd_agent(int argc, char **argv)
{
    int port = SL_AGENT_PORT;
    int bind_any = 0;
    const char *token = NULL;
    int rc = EXIT_USAGE;

    for (int i = 2; i < argc; i++) {
        int r = parse_conn_opt("agent", &i, argc, argv, &port, &token, &rc);
        if (r < 0) {
            return rc;
        }
        if (r == 1) {
            continue;
        }
        if (strcmp(argv[i], "--any") == 0) {
            bind_any = 1;
        } else {
            return bad_usage("agent", "알 수 없는 옵션: %s", argv[i]);
        }
    }
    if (bind_any && token == NULL) {
        return bad_usage("agent", "--any 로 열 때는 --token 이 필요합니다");
    }
    return agent_run(port, bind_any, token) < 0 ? EXIT_FAIL : EXIT_OK;
}

static int cmd_remote(int argc, char **argv)
{
    int port = SL_AGENT_PORT;
    const char *token = NULL;
    int rc = EXIT_USAGE;

    if (argc < 3 || argv[2][0] == '\0' || argv[2][0] == '-') {
        return bad_usage("remote", "호스트를 적어 주세요");
    }
    for (int i = 3; i < argc; i++) {
        int r = parse_conn_opt("remote", &i, argc, argv, &port, &token, &rc);
        if (r < 0) {
            return rc;
        }
        if (r == 0) {
            return bad_usage("remote", "알 수 없는 옵션: %s", argv[i]);
        }
    }
    return remote_query(argv[2], port, token) < 0 ? EXIT_FAIL : EXIT_OK;
}

static const command COMMANDS[] = {
    {"ports", cmd_ports, "ports [포트]                 포트 점유 현황과 원인",
     "socklab ports 8080"},
    {"kill", cmd_kill, "kill <포트> [-9]             포트를 잡은 프로세스 그룹 정리",
     "socklab kill 8080"},
    {"watch", cmd_watch, "watch <pid>                  프로그램의 연결 상태 실시간 보기",
     "socklab watch 4321"},
    {"proxy", cmd_proxy,
     "proxy <듣는포트> <호스트:포트> [--delay ms] [--rate 바이트/초]\n"
     "                [--drop ms] [--show] [--record 파일] [--ui]\n"
     "                                             중계하며 엿보기·나쁜 네트워크 재현",
     "socklab proxy 9000 127.0.0.1:8080 --delay 2000 --ui"},
    {"replay", cmd_replay, "replay <파일> <호스트:포트> [--fast]   기록한 요청을 다시 보내기",
     "socklab replay chat.slrc 127.0.0.1:8080"},
    {"agent", cmd_agent, "agent [--port N] [--any] [--token 문자열]   원격 조회용 에이전트",
     "socklab agent --any --token abc"},
    {"remote", cmd_remote, "remote <호스트> [--port N] [--token 문자열]   원격 포트 조회",
     "socklab remote 192.168.0.10 --token abc"},
};

static const command *all_commands(size_t *count)
{
    *count = sizeof(COMMANDS) / sizeof(COMMANDS[0]);
    return COMMANDS;
}

static const command *find_command(const char *name)
{
    size_t n;
    const command *cmds = all_commands(&n);

    for (size_t i = 0; i < n; i++) {
        if (strcmp(name, cmds[i].name) == 0) {
            return &cmds[i];
        }
    }
    return NULL;
}

int main(int argc, char **argv)
{
    /* 상대가 갑자기 끊겨도 send 가 EPIPE 로 돌아오게 해서 프로그램이 죽지 않게 한다 */
    if (signal(SIGPIPE, SIG_IGN) == SIG_ERR) {
        perror("signal");
        return EXIT_FAIL;
    }
    if (argc < 2) {
        usage_all(stderr);
        return EXIT_USAGE;
    }
    if (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "-h") == 0 ||
        strcmp(argv[1], "--help") == 0) {
        usage_all(stdout);
        return EXIT_OK;
    }
    const command *c = find_command(argv[1]);
    if (c == NULL) {
        fprintf(stderr, "알 수 없는 명령: %s\n\n", argv[1]);
        usage_all(stderr);
        return EXIT_USAGE;
    }
    return c->fn(argc, argv);
}
