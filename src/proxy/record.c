/* 기록·재생 (담당: B) */
#include "record.h"

#include <stddef.h>

#include "util.h"

struct rec_writer {
    int fd;
};

rec_writer *rec_open(const char *path)
{
    (void)path;
    sl_not_implemented("rec_open");
    return NULL;
}

int rec_write(rec_writer *w, uint32_t conn_id, int dir, const void *data, size_t len)
{
    (void)w;
    (void)conn_id;
    (void)dir;
    (void)data;
    (void)len;
    return sl_not_implemented("rec_write");
}

void rec_close(rec_writer *w)
{
    (void)w;
}

int replay_run(const char *path, const char *host, int port, int keep_timing)
{
    (void)path;
    (void)host;
    (void)port;
    (void)keep_timing;
    return sl_not_implemented("replay_run");
}
