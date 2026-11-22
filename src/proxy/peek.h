/* --show 데이터 출력 (proxy 폴더 안에서만 사용, 담당: B) */
#ifndef SOCKLAB_PEEK_H
#define SOCKLAB_PEEK_H

#include <stddef.h>

/* 읽은 덩어리 하나를 stdout 에 출력한다. dir 은 REC_DIR_C2S 또는 REC_DIR_S2C */
void peek_print(unsigned conn_id, int dir, const unsigned char *data, size_t len);

#endif
