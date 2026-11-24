/* 지연·속도 제한용 보낼 데이터 큐 (proxy 폴더 안에서만 사용, 담당: B) */
#ifndef SOCKLAB_SHAPER_H
#define SOCKLAB_SHAPER_H

#include <stddef.h>

typedef struct shaper_chunk shaper_chunk;

typedef struct {
    shaper_chunk *head;
    shaper_chunk *tail;
    size_t queued;    /* 큐에 든 바이트 수 */
    long long tokens; /* 지금 보낼 수 있는 몫, 1/10 바이트 단위 */
} shaper_queue;

/* 단조 시계의 현재 시각 (밀리초) */
long long shaper_now_ms(void);

void shaper_init(shaper_queue *q);

/* 데이터를 복사해 큐 끝에 넣는다. ready_ms 가 지나야 꺼낼 수 있다. 메모리가 없으면 -1 */
int shaper_push(shaper_queue *q, const void *data, size_t len, long long ready_ms);

/* 100ms 마다 한 번 불러 rate_bps/10 바이트만큼 몫을 채운다. rate_bps 가 0 이면 아무것도 안 함 */
void shaper_refill(shaper_queue *q, int rate_bps);

/* 보낼 때가 된 데이터를 out 에 최대 cap 바이트 꺼낸다. rate_bps 가 0 보다 크면 몫만큼만.
 * 꺼낸 바이트 수를 돌려준다 */
size_t shaper_pop(shaper_queue *q, long long now_ms, int rate_bps, unsigned char *out, size_t cap);

/* 남은 데이터를 모두 버린다 */
void shaper_clear(shaper_queue *q);

#endif
