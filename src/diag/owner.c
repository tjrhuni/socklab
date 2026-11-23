/* /proc/<pid>/fd 를 훑어 소켓 inode 의 주인 프로세스를 찾는다 (담당: A) */
#include "diag_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATH_LEN 64
#define LINK_LEN 64
#define LINK_PATH_LEN (PATH_LEN + NAME_MAX + 2)
#define INODES_INIT_CAP 16

typedef void (*socket_fn)(pid_t pid, unsigned long inode, void *ctx);

typedef struct {
    sl_sock_info **sorted;
    size_t n;
} owner_ctx;

typedef struct {
    unsigned long inode;
    pid_t *pids;
    size_t max;
    size_t count;
} holders_ctx;

typedef struct {
    unsigned long *inodes;
    size_t count;
    size_t cap;
    int failed;
} inode_set;

static int by_inode(const void *a, const void *b)
{
    unsigned long x = (*(sl_sock_info *const *)a)->inode;
    unsigned long y = (*(sl_sock_info *const *)b)->inode;
    return (x > y) - (x < y);
}

static int is_pid_name(const char *name)
{
    if (*name == '\0') {
        return 0;
    }
    for (; *name != '\0'; name++) {
        if (!isdigit((unsigned char)*name)) {
            return 0;
        }
    }
    return 1;
}

void diag_read_comm(pid_t pid, char *out, size_t outlen)
{
    char path[PATH_LEN];
    snprintf(path, sizeof(path), "/proc/%d/comm", (int)pid);

    out[0] = '\0';
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
        return;
    }
    ssize_t n = read(fd, out, outlen - 1);
    close(fd);
    if (n <= 0) {
        out[0] = '\0';
        return;
    }
    out[n] = '\0';
    out[strcspn(out, "\n")] = '\0';
}

/* 프로세스가 연 소켓마다 fn 을 부른다. fd 폴더를 열 수 없으면(다른 사용자, 이미 끝남) -1 */
static int for_each_socket(pid_t pid, socket_fn fn, void *ctx)
{
    char dir_path[PATH_LEN];
    snprintf(dir_path, sizeof(dir_path), "/proc/%d/fd", (int)pid);

    DIR *dir = opendir(dir_path);
    if (dir == NULL) {
        return -1;
    }
    struct dirent *ent;
    while ((ent = readdir(dir)) != NULL) {
        char link_path[LINK_PATH_LEN];
        char target[LINK_LEN];
        unsigned long inode;

        if (ent->d_name[0] == '.') {
            continue;
        }
        snprintf(link_path, sizeof(link_path), "%s/%s", dir_path, ent->d_name);
        ssize_t len = readlink(link_path, target, sizeof(target) - 1);
        if (len < 0) {
            continue;
        }
        target[len] = '\0';
        if (sscanf(target, "socket:[%lu]", &inode) == 1) {
            fn(pid, inode, ctx);
        }
    }
    closedir(dir);
    return 0;
}

static int for_each_process_socket(socket_fn fn, void *ctx)
{
    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        perror("/proc");
        return -1;
    }
    struct dirent *ent;
    while ((ent = readdir(proc)) != NULL) {
        if (is_pid_name(ent->d_name)) {
            /* fd 폴더를 못 여는 프로세스(다른 사용자, 막 끝남)는 건너뛴다 */
            (void)for_each_socket((pid_t)atoi(ent->d_name), fn, ctx);
        }
    }
    closedir(proc);
    return 0;
}

/* 같은 소켓을 여러 프로세스가 가지면(fork 로 물려받음) pid 가 가장 작은 쪽을 대표 주인으로 본다. */
static void claim(pid_t pid, unsigned long inode, void *arg)
{
    owner_ctx *ctx = arg;
    sl_sock_info key = {.inode = inode};
    sl_sock_info *keyp = &key;
    sl_sock_info **hit = bsearch(&keyp, ctx->sorted, ctx->n, sizeof(*ctx->sorted), by_inode);
    if (hit == NULL) {
        return;
    }
    sl_sock_info *s = *hit;
    if (s->pid != -1 && s->pid <= pid) {
        return;
    }
    /* 훑는 사이 프로세스가 끝나면 getpgid 가 실패한다. pgid 없이 주인으로 남기면
     * 나중에 kill(-pgid) 가 엉뚱한 곳으로 갈 수 있으니 기록하지 않는다. */
    pid_t pgid = getpgid(pid);
    if (pgid < 0) {
        return;
    }
    s->pid = pid;
    s->pgid = pgid;
    diag_read_comm(pid, s->comm, sizeof(s->comm));
}

int diag_fill_owners(sl_sock_info *list, size_t count)
{
    int rc = -1;
    size_t n = 0;

    if (count == 0) {
        return 0;
    }
    sl_sock_info **sorted = malloc(count * sizeof(*sorted));
    if (sorted == NULL) {
        perror("malloc");
        return -1;
    }
    for (size_t i = 0; i < count; i++) {
        if (list[i].inode != 0) {
            sorted[n++] = &list[i];
        }
    }
    if (n == 0) {
        rc = 0;
        goto out;
    }
    qsort(sorted, n, sizeof(*sorted), by_inode);

    owner_ctx ctx = {.sorted = sorted, .n = n};
    rc = for_each_process_socket(claim, &ctx);
out:
    free(sorted);
    return rc;
}

static void collect_holder(pid_t pid, unsigned long inode, void *arg)
{
    holders_ctx *ctx = arg;
    if (inode != ctx->inode) {
        return;
    }
    for (size_t i = 0; i < ctx->count; i++) {
        if (ctx->pids[i] == pid) {
            return;
        }
    }
    if (ctx->count < ctx->max) {
        ctx->pids[ctx->count++] = pid;
    }
}

int diag_holders(unsigned long inode, pid_t *pids, size_t max)
{
    holders_ctx ctx = {.inode = inode, .pids = pids, .max = max, .count = 0};
    if (for_each_process_socket(collect_holder, &ctx) < 0) {
        return -1;
    }
    return (int)ctx.count;
}

static void add_inode(pid_t pid, unsigned long inode, void *arg)
{
    (void)pid;
    inode_set *set = arg;
    if (set->failed) {
        return;
    }
    if (set->count == set->cap) {
        size_t cap = set->cap ? set->cap * 2 : INODES_INIT_CAP;
        unsigned long *grown = realloc(set->inodes, cap * sizeof(*grown));
        if (grown == NULL) {
            set->failed = 1;
            return;
        }
        set->inodes = grown;
        set->cap = cap;
    }
    set->inodes[set->count++] = inode;
}

static int has_inode(const inode_set *set, unsigned long inode)
{
    for (size_t i = 0; i < set->count; i++) {
        if (set->inodes[i] == inode) {
            return 1;
        }
    }
    return 0;
}

/* 대표 주인 규칙(가장 작은 pid)과 상관없이 이 프로세스가 연 소켓은 모두 돌려준다.
 * fork 로 물려받은 자식을 watch 해도 물려받은 소켓이 보여야 하기 때문이다. */
int diag_watch_pid(pid_t pid, sl_sock_info **out, size_t *count)
{
    inode_set set = {0};
    sl_sock_info *all = NULL;
    size_t n_all = 0;
    int rc = -1;

    if (for_each_socket(pid, add_inode, &set) < 0) {
        /* errno 는 opendir 이 남긴 값 (ENOENT: 없는 프로세스, EACCES: 다른 사용자) */
        return -1;
    }
    if (set.failed) {
        errno = ENOMEM;
        goto out;
    }
    if (diag_list_sockets(&all, &n_all) < 0) {
        goto out;
    }

    char comm[SL_COMM_LEN];
    diag_read_comm(pid, comm, sizeof(comm));
    pid_t pgid = getpgid(pid);
    size_t kept = 0;
    for (size_t i = 0; i < n_all; i++) {
        if (all[i].inode != 0 && has_inode(&set, all[i].inode)) {
            all[kept] = all[i];
            all[kept].pid = pid;
            all[kept].pgid = pgid;
            memcpy(all[kept].comm, comm, sizeof(comm));
            kept++;
        }
    }
    *out = all;
    *count = kept;
    all = NULL;
    rc = 0;
out:
    free(all);
    free(set.inodes);
    return rc;
}
