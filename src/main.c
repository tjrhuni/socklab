/* socklab 명령 분기 (담당: C) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "diag.h"
#include "protocol.h"
#include "proxy.h"
#include "record.h"
#include "ui.h"
#include "util.h"

static void usage(void)
{
    fprintf(stderr,
            "사용법:\n"
            "  socklab ports [포트]                 포트 점유 현황과 원인\n"
            "  socklab kill <포트> [-9]             포트를 잡은 프로세스 그룹 정리\n"
            "  socklab watch <pid>                  프로그램의 연결 상태 보기\n"
            "  socklab proxy <듣는포트> <호스트:포트> [--delay ms] [--rate 바이트/초]\n"
            "                [--drop ms] [--show] [--record 파일]\n"
            "  socklab replay <파일> <호스트:포트> [--fast]\n"
            "  socklab agent [--port N] [--any] [--token 문자열]\n"
            "  socklab remote <호스트> [--port N] [--token 문자열]\n");
}

/* "host:port" 를 나눈다. 성공 시 0 */
static int split_host_port(const char *s, char *host, size_t hostlen, int *port)
{
    const char *colon = strrchr(s, ':');
    if (colon == NULL || (size_t)(colon - s) >= hostlen) {
        return -1;
    }
    memcpy(host, s, (size_t)(colon - s));
    host[colon - s] = '\0';
    *port = sl_parse_port(colon + 1);
    return *port < 0 ? -1 : 0;
}

static int need_value(int i, int argc, const char *opt)
{
    if (i + 1 >= argc) {
        fprintf(stderr, "%s 뒤에 값이 필요합니다\n", opt);
        return 0;
    }
    return 1;
}

static int cmd_ports(int argc, char **argv)
{
    sl_sock_info *list = NULL;
    size_t n = 0;
    int rc;

    if (argc >= 3) {
        int port = sl_parse_port(argv[2]);
        if (port < 0) {
            fprintf(stderr, "잘못된 포트: %s\n", argv[2]);
            return 1;
        }
        rc = diag_find_port((uint16_t)port, &list, &n);
    } else {
        rc = diag_list_sockets(&list, &n);
    }
    if (rc < 0) {
        return 1;
    }

    printf("%-6s %-12s %-8s %-16s %s\n", "PORT", "STATE", "PID", "PROGRAM", "원인");
    for (size_t i = 0; i < n; i++) {
        const sl_sock_info *s = &list[i];
        printf("%-6u %-12s %-8d %-16s %s\n", s->local_port, diag_state_name(s->state),
               (int)s->pid, s->comm[0] ? s->comm : "-", diag_cause_text(diag_explain(s)));
    }
    free(list);
    return 0;
}

static int cmd_kill(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    int port = sl_parse_port(argv[2]);
    if (port < 0) {
        fprintf(stderr, "잘못된 포트: %s\n", argv[2]);
        return 1;
    }
    int force = argc >= 4 && strcmp(argv[3], "-9") == 0;
    return diag_kill_port((uint16_t)port, force) < 0 ? 1 : 0;
}

static int cmd_watch(int argc, char **argv)
{
    if (argc < 3) {
        usage();
        return 1;
    }
    pid_t pid = (pid_t)atoi(argv[2]);
    if (pid <= 0) {
        fprintf(stderr, "잘못된 pid: %s\n", argv[2]);
        return 1;
    }
    return ui_watch(pid) < 0 ? 1 : 0;
}

static int cmd_proxy(int argc, char **argv)
{
    proxy_opts o;
    memset(&o, 0, sizeof(o));

    if (argc < 4) {
        usage();
        return 1;
    }
    o.listen_port = sl_parse_port(argv[2]);
    if (o.listen_port < 0 ||
        split_host_port(argv[3], o.target_host, sizeof(o.target_host), &o.target_port) < 0) {
        fprintf(stderr, "포트나 대상 주소가 잘못되었습니다\n");
        return 1;
    }
    for (int i = 4; i < argc; i++) {
        if (strcmp(argv[i], "--delay") == 0 && need_value(i, argc, argv[i])) {
            o.delay_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--rate") == 0 && need_value(i, argc, argv[i])) {
            o.rate_bps = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--drop") == 0 && need_value(i, argc, argv[i])) {
            o.drop_after_ms = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--record") == 0 && need_value(i, argc, argv[i])) {
            o.record_path = argv[++i];
        } else if (strcmp(argv[i], "--show") == 0) {
            o.show_data = 1;
        } else {
            fprintf(stderr, "알 수 없는 옵션: %s\n", argv[i]);
            return 1;
        }
    }
    return proxy_run(&o, NULL, NULL) < 0 ? 1 : 0;
}

static int cmd_replay(int argc, char **argv)
{
    char host[SL_HOST_LEN];
    int port;

    if (argc < 4 || split_host_port(argv[3], host, sizeof(host), &port) < 0) {
        usage();
        return 1;
    }
    int keep_timing = !(argc >= 5 && strcmp(argv[4], "--fast") == 0);
    return replay_run(argv[2], host, port, keep_timing) < 0 ? 1 : 0;
}

static int cmd_agent(int argc, char **argv)
{
    int port = SL_AGENT_PORT;
    int bind_any = 0;
    const char *token = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && need_value(i, argc, argv[i])) {
            port = sl_parse_port(argv[++i]);
        } else if (strcmp(argv[i], "--token") == 0 && need_value(i, argc, argv[i])) {
            token = argv[++i];
        } else if (strcmp(argv[i], "--any") == 0) {
            bind_any = 1;
        } else {
            fprintf(stderr, "알 수 없는 옵션: %s\n", argv[i]);
            return 1;
        }
    }
    if (port < 0) {
        fprintf(stderr, "잘못된 포트\n");
        return 1;
    }
    if (bind_any && token == NULL) {
        fprintf(stderr, "--any 로 열 때는 --token 이 필요합니다\n");
        return 1;
    }
    return agent_run(port, bind_any, token) < 0 ? 1 : 0;
}

static int cmd_remote(int argc, char **argv)
{
    int port = SL_AGENT_PORT;
    const char *token = NULL;

    if (argc < 3) {
        usage();
        return 1;
    }
    for (int i = 3; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && need_value(i, argc, argv[i])) {
            port = sl_parse_port(argv[++i]);
        } else if (strcmp(argv[i], "--token") == 0 && need_value(i, argc, argv[i])) {
            token = argv[++i];
        } else {
            fprintf(stderr, "알 수 없는 옵션: %s\n", argv[i]);
            return 1;
        }
    }
    if (port < 0) {
        fprintf(stderr, "잘못된 포트\n");
        return 1;
    }
    return remote_query(argv[2], port, token) < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
    static const struct {
        const char *name;
        int (*fn)(int, char **);
    } cmds[] = {
        {"ports", cmd_ports},   {"kill", cmd_kill},     {"watch", cmd_watch},
        {"proxy", cmd_proxy},   {"replay", cmd_replay}, {"agent", cmd_agent},
        {"remote", cmd_remote},
    };

    if (argc < 2) {
        usage();
        return 1;
    }
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        if (strcmp(argv[1], cmds[i].name) == 0) {
            return cmds[i].fn(argc, argv);
        }
    }
    fprintf(stderr, "알 수 없는 명령: %s\n\n", argv[1]);
    usage();
    return 1;
}
