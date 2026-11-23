/* 포트가 묶여 있는 원인을 판정한다 (담당: A) */
#include "diag_internal.h"

#include <errno.h>
#include <signal.h>
#include <unistd.h>

/* kill(pid, 0) 은 신호를 보내지 않고 존재만 확인한다. 다른 사용자 프로세스는 EPERM 이지만 살아 있다. */
static int process_alive(pid_t pid)
{
    return kill(pid, 0) == 0 || errno == EPERM;
}

sl_cause diag_explain(const sl_sock_info *s)
{
    /* TIME_WAIT 소켓은 커널이 맡고 있어 inode 가 0 이다. 주인 프로세스를 찾을 필요가 없다. */
    if (s->inode == 0) {
        return s->state == SL_TCP_TIME_WAIT ? SL_CAUSE_TIME_WAIT : SL_CAUSE_NONE;
    }
    if (s->pid < 0) {
        return s->uid != getuid() ? SL_CAUSE_OTHER_USER : SL_CAUSE_NONE;
    }
    /* 그룹을 만든 프로세스(pgid 와 같은 pid)가 이미 없는데 같은 그룹의 다른 프로세스가 듣기
     * 소켓을 쥐고 있으면, 부모가 끝난 뒤 fork 로 물려받은 자식이 남은 것이다. 연결 소켓은 보지
     * 않는다. 리더가 먼저 끝난 파이프라인(sh -c "a | 클라이언트")의 평범한 클라이언트도 같은
     * 모양이라 오판하기 때문이다. */
    if (s->state == SL_TCP_LISTEN && s->pgid > 0 && s->pgid != s->pid && !process_alive(s->pgid)) {
        return SL_CAUSE_ORPHAN_CHILD;
    }
    return SL_CAUSE_LISTENING;
}
