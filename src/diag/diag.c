/* 진단 모듈 (담당: A) */
#include "diag.h"

#include <errno.h>
#include <stdio.h>
#include <sys/socket.h>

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

static void endpoint(char *out, size_t len, int family, const char *addr, uint16_t port)
{
    /* IPv6 주소에는 콜론이 들어 있어 포트와 헷갈리지 않게 대괄호로 감싼다 (화면 표와 같은 표기) */
    if (family == AF_INET6) {
        snprintf(out, len, "[%s]:%u", addr, (unsigned)port);
    } else {
        snprintf(out, len, "%s:%u", addr, (unsigned)port);
    }
}

/* 원격 조회 한 줄: 포트, 상태, pid, 프로그램, 로컬, 상대, 보내기 대기, 받기 대기, 원인 (탭 9칸) */
int diag_to_text(const sl_sock_info *s, char *buf, size_t len)
{
    char local[SL_ADDR_LEN + 8];
    char remote[SL_ADDR_LEN + 8];
    char pid[16];

    endpoint(local, sizeof(local), s->family, s->local_addr, s->local_port);
    endpoint(remote, sizeof(remote), s->family, s->remote_addr, s->remote_port);
    if (s->pid > 0) {
        snprintf(pid, sizeof(pid), "%d", (int)s->pid);
    } else {
        snprintf(pid, sizeof(pid), "-");
    }
    int n = snprintf(buf, len, "%u	%s	%s	%s	%s	%s	%u	%u	%s", (unsigned)s->local_port,
                     diag_state_name(s->state), pid, s->comm[0] != '\0' ? s->comm : "-", local, remote,
                     s->tx_queue, s->rx_queue, diag_cause_text(diag_explain(s)));
    if (n < 0 || (size_t)n >= len) {
        /* 잘린 줄은 칸이 모자라 받는 쪽이 해석할 수 없으므로 실패로 돌려준다 */
        errno = ERANGE;
        return -1;
    }
    return n;
}
