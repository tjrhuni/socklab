/* 중계한 트래픽을 기록 파일로 쓰기 (담당: B) */
#include "record.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "util.h"

struct rec_writer {
    int fd;
    long long start_us; /* rec_open 시각, 단조 시계 기준 마이크로초 */
};

static long long now_us(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) {
        return 0;
    }
    return (long long)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;

    while (len > 0) {
        ssize_t n = write(fd, p, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        p += n;
        len -= (size_t)n;
    }
    return 0;
}

/* 화면 모드에서도 쓰이므로 여기서는 출력하지 않고 errno 만 남긴다. 실패 시 NULL */
rec_writer *rec_open(const char *path)
{
    rec_header h;
    int saved_errno;
    rec_writer *w = malloc(sizeof(*w));
    if (w == NULL) {
        return NULL;
    }
    w->fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (w->fd < 0) {
        goto fail;
    }
    memset(&h, 0, sizeof(h));
    memcpy(h.magic, REC_MAGIC, sizeof(h.magic));
    h.version = REC_VERSION;
    if (write_all(w->fd, &h, sizeof(h)) < 0) {
        goto fail;
    }
    w->start_us = now_us();
    return w;

fail:
    saved_errno = errno;
    if (w->fd >= 0) {
        close(w->fd);
    }
    free(w);
    errno = saved_errno;
    return NULL;
}

int rec_write(rec_writer *w, uint32_t conn_id, int dir, const void *data, size_t len)
{
    rec_event ev;

    if (len > UINT32_MAX) {
        errno = EINVAL;
        return -1;
    }
    /* pad·reserved 까지 0 으로 채워 쓰레기 값이 파일에 남지 않게 한다 */
    memset(&ev, 0, sizeof(ev));
    ev.t_us = (uint64_t)(now_us() - w->start_us);
    ev.conn_id = conn_id;
    ev.dir = (uint8_t)dir;
    ev.len = (uint32_t)len;
    if (write_all(w->fd, &ev, sizeof(ev)) < 0) {
        return -1;
    }
    if (len > 0 && write_all(w->fd, data, len) < 0) {
        return -1;
    }
    return 0;
}

void rec_close(rec_writer *w)
{
    if (w == NULL) {
        return;
    }
    close(w->fd);
    free(w);
}

int replay_run(const char *path, const char *host, int port, int keep_timing)
{
    (void)path;
    (void)host;
    (void)port;
    (void)keep_timing;
    return sl_not_implemented("replay_run");
}
