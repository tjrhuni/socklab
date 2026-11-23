/* 진단 모듈 (담당: A) */
#include "diag.h"

#include "util.h"

const char *diag_state_name(sl_tcp_state st)
{
    static const char *names[] = {
        "?",         "ESTABLISHED", "SYN_SENT", "SYN_RECV",   "FIN_WAIT1", "FIN_WAIT2",
        "TIME_WAIT", "CLOSE",       "CLOSE_WAIT", "LAST_ACK", "LISTEN",    "CLOSING",
    };
    if ((int)st < 0 || (size_t)st >= sizeof(names) / sizeof(names[0])) {
        return "?";
    }
    return names[st];
}

const char *diag_cause_text(sl_cause c)
{
    switch (c) {
    case SL_CAUSE_LISTENING:
        return "프로세스가 사용 중";
    case SL_CAUSE_TIME_WAIT:
        return "종료 대기 중 (곧 풀림, 서버에 SO_REUSEADDR 권장)";
    case SL_CAUSE_ORPHAN_CHILD:
        return "부모는 끝났고 자식 프로세스가 물려받음";
    case SL_CAUSE_OTHER_USER:
        return "다른 사용자 소유";
    default:
        return "-";
    }
}

int diag_to_text(const sl_sock_info *s, char *buf, size_t len)
{
    (void)s;
    (void)buf;
    (void)len;
    return sl_not_implemented("diag_to_text");
}
