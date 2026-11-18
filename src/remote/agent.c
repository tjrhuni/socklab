/* 원격 조회 에이전트 (담당: C) */
#include "protocol.h"

#include "util.h"

int agent_run(int port, int bind_any, const char *token)
{
    (void)port;
    (void)bind_any;
    (void)token;
    return sl_not_implemented("agent_run");
}
