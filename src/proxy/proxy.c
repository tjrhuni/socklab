/* 중계 모듈 (담당: B) */
#include "proxy.h"

#include "util.h"

int proxy_run(const proxy_opts *opts, proxy_stats_cb cb, void *user)
{
    (void)opts;
    (void)cb;
    (void)user;
    return sl_not_implemented("proxy_run");
}

void proxy_stop(void)
{
}
