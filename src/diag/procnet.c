/* /proc/net/tcp·tcp6 를 읽어 TCP 소켓 목록을 만든다 (담당: A) */
#include "diag_internal.h"

#include <arpa/inet.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#define PROC_TCP "/proc/net/tcp"
#define PROC_TCP6 "/proc/net/tcp6"
#define PROC_LINE_MAX 512
#define HEX_ADDR_MAX 33
#define LIST_INIT_CAP 64

typedef struct {
    sl_sock_info *items;
    size_t count;
    size_t cap;
} sock_list;

static int push(sock_list *l, const sl_sock_info *s)
{
    if (l->count == l->cap) {
        size_t cap = l->cap ? l->cap * 2 : LIST_INIT_CAP;
        sl_sock_info *grown = realloc(l->items, cap * sizeof(*grown));
        if (grown == NULL) {
            return -1;
        }
        l->items = grown;
        l->cap = cap;
    }
    l->items[l->count++] = *s;
    return 0;
}

/* 커널은 주소를 32비트 단위로 메모리에 놓인 그대로 16진수로 찍는다.
 * 단위마다 숫자로 읽어 같은 자리에 다시 놓으면 원래 바이트 순서가 된다. */
static int parse_addr(int family, const char *hex, char *out, size_t outlen)
{
    unsigned char bytes[16];
    size_t words = family == AF_INET ? 1 : 4;

    if (strlen(hex) != words * 8) {
        return -1;
    }
    for (size_t i = 0; i < words; i++) {
        char part[9];
        memcpy(part, hex + i * 8, 8);
        part[8] = '\0';
        uint32_t word = (uint32_t)strtoul(part, NULL, 16);
        memcpy(bytes + i * 4, &word, sizeof(word));
    }
    return inet_ntop(family, bytes, out, (socklen_t)outlen) != NULL ? 0 : -1;
}

/* 한 줄 예 (앞부분):
 * "0: 0100007F:1F90 00000000:0000 0A 00000000:00000000 00:00000000 00000000 1000 0 12345" */
static int parse_line(int family, const char *line, sl_sock_info *s)
{
    char local[HEX_ADDR_MAX];
    char remote[HEX_ADDR_MAX];
    unsigned int lport;
    unsigned int rport;
    unsigned int state;
    unsigned int tx;
    unsigned int rx;
    unsigned int uid;
    unsigned long inode;

    int n = sscanf(line,
                   " %*d: %32[0-9A-Fa-f]:%x %32[0-9A-Fa-f]:%x %x %x:%x %*x:%*x %*x %u %*d %lu",
                   local, &lport, remote, &rport, &state, &tx, &rx, &uid, &inode);
    if (n != 9) {
        return -1;
    }

    memset(s, 0, sizeof(*s));
    s->family = family;
    if (parse_addr(family, local, s->local_addr, sizeof(s->local_addr)) < 0 ||
        parse_addr(family, remote, s->remote_addr, sizeof(s->remote_addr)) < 0) {
        return -1;
    }
    s->local_port = (uint16_t)lport;
    s->remote_port = (uint16_t)rport;
    s->state = (sl_tcp_state)state;
    s->tx_queue = tx;
    s->rx_queue = rx;
    s->uid = (uid_t)uid;
    s->inode = inode;
    s->pid = -1;
    s->pgid = -1;
    return 0;
}

/* port 가 0 이면 모든 소켓을 모은다 */
static int read_table(const char *path, int family, uint16_t port, sock_list *l)
{
    char line[PROC_LINE_MAX];
    int rc = -1;

    FILE *fp = fopen(path, "r");
    if (fp == NULL) {
        /* IPv6 를 끈 커널에는 tcp6 파일이 없다 */
        if (errno == ENOENT && family == AF_INET6) {
            return 0;
        }
        perror(path);
        return -1;
    }

    if (fgets(line, sizeof(line), fp) == NULL) {
        rc = 0;
        goto out;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        sl_sock_info s;
        if (parse_line(family, line, &s) < 0) {
            continue;
        }
        if (port != 0 && s.local_port != port) {
            continue;
        }
        if (push(l, &s) < 0) {
            perror("realloc");
            goto out;
        }
    }
    if (ferror(fp)) {
        perror(path);
        goto out;
    }
    rc = 0;
out:
    fclose(fp);
    return rc;
}

static int collect(uint16_t port, sl_sock_info **out, size_t *count)
{
    sock_list l = {0};

    if (read_table(PROC_TCP, AF_INET, port, &l) < 0 ||
        read_table(PROC_TCP6, AF_INET6, port, &l) < 0) {
        free(l.items);
        return -1;
    }
    if (diag_fill_owners(l.items, l.count) < 0) {
        free(l.items);
        return -1;
    }
    *out = l.items;
    *count = l.count;
    return 0;
}

int diag_list_sockets(sl_sock_info **out, size_t *count)
{
    return collect(0, out, count);
}

int diag_find_port(uint16_t port, sl_sock_info **out, size_t *count)
{
    return collect(port, out, count);
}
