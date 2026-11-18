/* 화면 모듈 인터페이스 (담당: C) */
#ifndef SOCKLAB_UI_H
#define SOCKLAB_UI_H

#include <sys/types.h>

/* 프로세스 하나의 연결 상태를 실시간 표로 보여 준다. q 로 끝낸다 */
int ui_watch(pid_t pid);

#endif
