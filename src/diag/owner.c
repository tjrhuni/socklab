/* /proc/<pid>/fd 를 훑어 소켓 inode 의 주인 프로세스를 찾는다 (담당: A) */
#include "diag_internal.h"

#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATH_LEN 64
#define LINK_LEN 64
#define LINK_PATH_LEN (PATH_LEN + NAME_MAX + 2)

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

static void read_comm(pid_t pid, char *out, size_t outlen)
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

/* 같은 소켓을 여러 프로세스가 가지면(fork 로 물려받음) pid 가 가장 작은 쪽을 주인으로 본다. */
static void claim(sl_sock_info **sorted, size_t n, unsigned long inode, pid_t pid)
{
    sl_sock_info key = {.inode = inode};
    sl_sock_info *keyp = &key;
    sl_sock_info **hit = bsearch(&keyp, sorted, n, sizeof(*sorted), by_inode);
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
    read_comm(pid, s->comm, sizeof(s->comm));
}

/* 다른 사용자의 프로세스는 fd 폴더를 열 수 없어 건너뛴다. */
static void scan_process(pid_t pid, sl_sock_info **sorted, size_t n)
{
    char dir_path[PATH_LEN];
    snprintf(dir_path, sizeof(dir_path), "/proc/%d/fd", (int)pid);

    DIR *dir = opendir(dir_path);
    if (dir == NULL) {
        return;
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
            claim(sorted, n, inode, pid);
        }
    }
    closedir(dir);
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

    DIR *proc = opendir("/proc");
    if (proc == NULL) {
        perror("/proc");
        goto out;
    }
    struct dirent *ent;
    while ((ent = readdir(proc)) != NULL) {
        if (is_pid_name(ent->d_name)) {
            scan_process((pid_t)atoi(ent->d_name), sorted, n);
        }
    }
    closedir(proc);
    rc = 0;
out:
    free(sorted);
    return rc;
}
