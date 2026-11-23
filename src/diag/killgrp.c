/* 포트를 잡은 프로세스 그룹을 정리한다 (담당: A) */
#include "diag_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_HOLDERS 64
#define MAX_GROUPS 32
#define WAIT_STEP_MS 200
#define WAIT_TOTAL_MS 2000

typedef struct {
    pid_t pgid[MAX_GROUPS];
    size_t count;
    pid_t holder[MAX_HOLDERS];
    pid_t holder_pgid[MAX_HOLDERS];
    size_t holders;
} group_set;

static void add_holder(group_set *g, pid_t pid, pid_t pgid)
{
    size_t i;
    for (i = 0; i < g->count && g->pgid[i] != pgid; i++) {
    }
    if (i == g->count && g->count < MAX_GROUPS) {
        g->pgid[g->count++] = pgid;
    }
    for (i = 0; i < g->holders && g->holder[i] != pid; i++) {
    }
    if (i == g->holders && g->holders < MAX_HOLDERS) {
        g->holder[g->holders] = pid;
        g->holder_pgid[g->holders] = pgid;
        g->holders++;
    }
}

/* kill(-1) 은 보낼 수 있는 모든 프로세스에, kill(-0) 은 내 그룹에 간다. 이런 그룹과
 * socklab 자신이 속한 그룹은 절대 건드리지 않는다. */
static int safe_group(pid_t pgid)
{
    return pgid > 1 && pgid != getpgrp();
}

/* 그룹에 속한 프로세스 수. /proc/<pid>/stat 의 다섯째 칸이 pgrp 다. */
static int count_members(pid_t pgid)
{
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        return -1;
    }
    int n = 0;
    struct dirent *ent;
    while ((ent = readdir(proc)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) {
            continue;
        }
        char path[NAME_MAX + 16];
        char line[512];
        snprintf(path, sizeof(path), "/proc/%s/stat", ent->d_name);
        FILE *fp = fopen(path, "r");
        if (fp == NULL) {
            continue;
        }
        char *ok = fgets(line, sizeof(line), fp);
        fclose(fp);
        /* 프로그램 이름에 공백·괄호가 있을 수 있어 마지막 ')' 뒤부터 읽는다 */
        char *rparen = ok ? strrchr(line, ')') : NULL;
        int ppid;
        int pgrp;
        if (rparen != NULL && sscanf(rparen + 1, " %*c %d %d", &ppid, &pgrp) == 2 && pgrp == pgid) {
            n++;
        }
    }
    closedir(proc);
    return n;
}

static int signal_holders(const group_set *g, pid_t pgid, int sig)
{
    int sent = 0;
    for (size_t i = 0; i < g->holders; i++) {
        pid_t pid = g->holder[i];
        if (g->holder_pgid[i] != pgid || pid <= 1 || pid == getpid()) {
            continue;
        }
        if (kill(pid, sig) < 0) {
            printf("프로세스 %d 에 신호를 보내지 못했습니다: %s\n", (int)pid, strerror(errno));
            continue;
        }
        printf("프로세스 %d 에 %s 보냄 (socklab 과 같은 그룹이라 그룹 대신 프로세스에만)\n", (int)pid,
               sig == SIGKILL ? "SIGKILL" : "SIGTERM");
        sent++;
    }
    return sent;
}

/* 이 포트의 소켓 중 아직 프로세스가 쥐고 있는 것(inode 가 0 이 아닌 것)의 수 */
static int held_sockets(uint16_t port, int *time_wait)
{
    sl_sock_info *list = NULL;
    size_t n = 0;
    if (diag_find_port(port, &list, &n) < 0) {
        return -1;
    }
    int held = 0;
    *time_wait = 0;
    for (size_t i = 0; i < n; i++) {
        if (list[i].inode != 0) {
            held++;
        } else if (list[i].state == SL_TCP_TIME_WAIT) {
            (*time_wait)++;
        }
    }
    free(list);
    return held;
}

static void sleep_ms(long ms)
{
    struct timespec ts = {.tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR) {
    }
}

/* 포트의 소켓마다 그것을 연 모든 프로세스의 그룹을 모은다. 대표 주인 하나만 보면
 * fork 뒤 다른 그룹으로 옮겨 간 자식(setsid 등)이 남아 포트가 안 풀리기 때문이다. */
static int collect_groups(const sl_sock_info *list, size_t n, group_set *groups)
{
    for (size_t i = 0; i < n; i++) {
        if (list[i].inode == 0) {
            continue;
        }
        pid_t pids[MAX_HOLDERS];
        int found = diag_holders(list[i].inode, pids, MAX_HOLDERS);
        if (found < 0) {
            return -1;
        }
        for (int k = 0; k < found; k++) {
            pid_t pgid = getpgid(pids[k]);
            if (pgid > 0) {
                add_holder(groups, pids[k], pgid);
            }
        }
    }
    return 0;
}

/* 정리할 프로세스를 찾지 못했을 때 왜 그런지 알려 준다. */
static void explain_nothing(uint16_t port, const sl_sock_info *list, size_t n)
{
    if (n == 0) {
        printf("포트 %u 을 쓰는 소켓이 없습니다\n", (unsigned)port);
        return;
    }
    for (size_t i = 0; i < n; i++) {
        sl_cause c = diag_explain(&list[i]);
        if (c == SL_CAUSE_TIME_WAIT) {
            printf("포트 %u: 종료 대기 중이라 정리할 프로세스가 없습니다. 약 60초 뒤 풀립니다 "
                   "(바로 다시 쓰려면 서버에 SO_REUSEADDR)\n",
                   (unsigned)port);
            return;
        }
        if (c == SL_CAUSE_OTHER_USER) {
            printf("포트 %u: 다른 사용자의 프로세스라 정리할 수 없습니다 (그 사용자나 root 로 실행)\n",
                   (unsigned)port);
            return;
        }
    }
    printf("포트 %u: 소켓을 쥔 프로세스를 찾지 못했습니다\n", (unsigned)port);
}

int diag_kill_port(uint16_t port, int force)
{
    sl_sock_info *list = NULL;
    size_t n = 0;
    group_set groups = {.count = 0};
    int rc = -1;

    if (diag_find_port(port, &list, &n) < 0) {
        return -1;
    }
    if (collect_groups(list, n, &groups) < 0) {
        goto out;
    }
    if (groups.count == 0) {
        explain_nothing(port, list, n);
        goto out;
    }

    int sig = force ? SIGKILL : SIGTERM;
    int sent = 0;
    for (size_t i = 0; i < groups.count; i++) {
        pid_t pgid = groups.pgid[i];
        if (!safe_group(pgid)) {
            /* 같은 터미널에서 띄운 서버는 socklab 과 같은 그룹일 수 있다. 그룹 전체 대신
             * 소켓을 쥔 프로세스에만 보낸다 (socklab 자신과 init 은 제외). */
            sent += signal_holders(&groups, pgid, sig);
            continue;
        }
        int members = count_members(pgid);
        if (kill(-pgid, sig) < 0) {
            printf("그룹 %d 에 %s 를 보내지 못했습니다: %s\n", (int)pgid, force ? "SIGKILL" : "SIGTERM",
                   strerror(errno));
            continue;
        }
        printf("그룹 %d (프로세스 %d개) 에 %s 보냄\n", (int)pgid, members, force ? "SIGKILL" : "SIGTERM");
        sent++;
    }
    if (sent == 0) {
        goto out;
    }

    int time_wait = 0;
    for (int waited = 0; waited <= WAIT_TOTAL_MS; waited += WAIT_STEP_MS) {
        int held = held_sockets(port, &time_wait);
        if (held == 0) {
            printf("정리 완료: 포트 %u 을 쥔 프로세스가 없습니다\n", (unsigned)port);
            if (time_wait > 0) {
                printf("종료 대기 소켓 %d개가 약 60초 남습니다 (SO_REUSEADDR 없이 바로 bind 하면 실패)\n",
                       time_wait);
            }
            rc = 0;
            goto out;
        }
        sleep_ms(WAIT_STEP_MS);
    }
    printf("아직 남음: %s\n", force ? "프로세스가 신호를 받고도 포트를 놓지 않습니다" : "-9 로 다시 시도하세요");
out:
    free(list);
    return rc;
}
