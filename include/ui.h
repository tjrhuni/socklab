/* 화면 모듈 인터페이스 (담당: C) */
#ifndef SOCKLAB_UI_H
#define SOCKLAB_UI_H

#include <sys/types.h>

#include "proxy.h"

/* 프로세스 하나의 연결 상태를 실시간 표로 보여 준다. q 로 끝낸다 */
int ui_watch(pid_t pid);

/* 중계를 띄우고 연결 수·주고받은 바이트·마지막 데이터를 실시간 표로 보여 준다.
 * 화면은 메인 스레드에서만 그린다. q 로 끝낸다. 성공 0, 실패 -1 */
int ui_proxy(const proxy_opts *opts);

#endif
