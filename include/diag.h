/* 진단 모듈 인터페이스 (담당: A) */
#ifndef SOCKLAB_DIAG_H
#define SOCKLAB_DIAG_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define SL_ADDR_LEN 64
#define SL_COMM_LEN 64

/* /proc/net/tcp 의 st 열과 같은 번호 */
typedef enum {
    SL_TCP_ESTABLISHED = 1,
    SL_TCP_SYN_SENT,
    SL_TCP_SYN_RECV,
    SL_TCP_FIN_WAIT1,
    SL_TCP_FIN_WAIT2,
    SL_TCP_TIME_WAIT,
    SL_TCP_CLOSE,
    SL_TCP_CLOSE_WAIT,
    SL_TCP_LAST_ACK,
    SL_TCP_LISTEN,
    SL_TCP_CLOSING
} sl_tcp_state;

typedef struct {
    int family;                  /* AF_INET 또는 AF_INET6 */
    char local_addr[SL_ADDR_LEN];
    uint16_t local_port;
    char remote_addr[SL_ADDR_LEN];
    uint16_t remote_port;
    sl_tcp_state state;
    unsigned long inode;         /* 0 이면 주인 프로세스 없음 (TIME_WAIT 등) */
    unsigned int tx_queue;       /* 보내기 대기 바이트 */
    unsigned int rx_queue;       /* 받기 대기 바이트. LISTEN 이면 accept 를 기다리는 연결 수 */
    uid_t uid;
    pid_t pid;                   /* 찾지 못하면 -1 */
    pid_t pgid;                  /* 찾지 못하면 -1 */
    char comm[SL_COMM_LEN];      /* 프로세스 이름, 모르면 빈 문자열 */
} sl_sock_info;

typedef enum {
    SL_CAUSE_NONE,
    SL_CAUSE_LISTENING,          /* 프로세스가 정상적으로 열고 있음 */
    SL_CAUSE_TIME_WAIT,          /* 프로그램은 끝났지만 종료 대기 중 */
    SL_CAUSE_ORPHAN_CHILD,       /* 부모는 끝났고 자식이 포트를 물려받음 */
    SL_CAUSE_OTHER_USER          /* 다른 사용자 소유라 pid 를 볼 수 없음 */
} sl_cause;

/* 아래 세 함수는 공통으로 성공하면 0 을 돌려주고, *out 은 *count 가 0 이어도 호출한 쪽이
 * free 한다 (NULL 일 수 있음). 실패하면 -1 이고 *out·*count 는 건드리지 않는다.
 * 한 소켓을 여러 프로세스가 가지면(fork 뒤 setsid 등) pid 는 그중 가장 작은 것이다. */

/* 모든 TCP 소켓(IPv4·IPv6)을 모은다 */
int diag_list_sockets(sl_sock_info **out, size_t *count);

/* 로컬 포트 하나에 걸린 소켓만 모은다. port 가 0 이면 전체 */
int diag_find_port(uint16_t port, sl_sock_info **out, size_t *count);

/* 프로세스 하나가 가진 소켓만 모은다 (watch 용). 없는 프로세스면 errno ENOENT,
 * 다른 사용자 프로세스면 EACCES */
int diag_watch_pid(pid_t pid, sl_sock_info **out, size_t *count);

/* 포트가 묶여 있는 원인을 판정한다 */
sl_cause diag_explain(const sl_sock_info *s);
const char *diag_cause_text(sl_cause c);

/* 포트를 쥔 모든 프로세스의 그룹을 정리한다. force 가 0 이면 SIGTERM, 아니면 SIGKILL.
 * 진행 상황을 표준 출력에 쓰고, 2초 안에 포트를 쥔 프로세스가 없어지면 0, 아니면 -1 */
int diag_kill_port(uint16_t port, int force);

/* 원격 전송용 한 줄 텍스트 (탭으로 나눈 9칸, 개행 없음). 쓴 길이를 돌려준다.
 * buf 가 모자라면 -1 (errno ERANGE) */
int diag_to_text(const sl_sock_info *s, char *buf, size_t len);

const char *diag_state_name(sl_tcp_state st);

#endif
