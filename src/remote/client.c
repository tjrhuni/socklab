/* 원격 조회 클라이언트 (담당: C) */
#include "protocol.h"

#include "util.h"

int remote_query(const char *host, int port, const char *token)
{
    (void)host;
    (void)port;
    (void)token;
    return sl_not_implemented("remote_query");
}
