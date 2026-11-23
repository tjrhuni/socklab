/* 진단 모듈 안에서만 쓰는 함수 (담당: A) */
#ifndef SOCKLAB_DIAG_INTERNAL_H
#define SOCKLAB_DIAG_INTERNAL_H

#include "diag.h"

/* 목록의 각 소켓에 주인 프로세스의 pid·pgid·이름을 채운다.
 * 찾지 못한 소켓은 그대로 둔다 (pid -1). /proc 을 열 수 없으면 -1 */
int diag_fill_owners(sl_sock_info *list, size_t count);

/* 이 소켓(inode)을 연 모든 프로세스의 pid 를 pids 에 최대 max 개 담는다.
 * 담은 개수를 돌려주고, /proc 을 열 수 없으면 -1 */
int diag_holders(unsigned long inode, pid_t *pids, size_t max);

/* /proc/<pid>/comm 의 프로그램 이름. 읽지 못하면 빈 문자열 */
void diag_read_comm(pid_t pid, char *out, size_t outlen);

#endif
