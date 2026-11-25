/* 지연·속도 제한용 보낼 데이터 큐 (담당: B) */
#include "shaper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* 몫을 1/10 바이트 단위로 세어, rate 가 10B/s 보다 작아도 100ms 마다 채우는 몫이 0 이 되지 않게 한다 */
#define TOKEN_SCALE 10

struct shaper_chunk {
    struct shaper_chunk *next;
    long long ready_ms; /* 이 시각(shaper_now_ms 기준)이 지나야 보낸다 */
    size_t len;
    size_t off;         /* 이미 꺼낸 바이트 수 */
    unsigned char data[];
};

long long shaper_now_ms(void)
{
    struct timespec ts;

    /* 벽시계(CLOCK_REALTIME)는 시간 맞춤으로 뒤로 갈 수 있어 단조 시계를 쓴다 */
    if (clock_gettime(CLOCK_MONOTONIC, &ts) < 0) {
        perror("clock_gettime");
        return 0;
    }
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void shaper_init(shaper_queue *q)
{
    memset(q, 0, sizeof(*q));
}

int shaper_push(shaper_queue *q, const void *data, size_t len, long long ready_ms)
{
    shaper_chunk *ch = malloc(sizeof(*ch) + len);
    if (ch == NULL) {
        return -1;
    }
    ch->next = NULL;
    ch->ready_ms = ready_ms;
    ch->len = len;
    ch->off = 0;
    memcpy(ch->data, data, len);

    if (q->tail != NULL) {
        q->tail->next = ch;
    } else {
        q->head = ch;
    }
    q->tail = ch;
    q->queued += len;
    return 0;
}

void shaper_refill(shaper_queue *q, int rate_bps)
{
    long long cap = rate_bps > TOKEN_SCALE ? rate_bps : TOKEN_SCALE;

    if (rate_bps <= 0) {
        return;
    }
    q->tokens += rate_bps;
    /* 보낼 것이 없는 동안 몫이 쌓였다가 한꺼번에 몰려 나가지 않게 한 번 채우는 양까지만 모은다 */
    if (q->tokens > cap) {
        q->tokens = cap;
    }
}

size_t shaper_pop(shaper_queue *q, long long now_ms, int rate_bps, unsigned char *out, size_t cap)
{
    size_t total = 0;

    while (q->head != NULL && total < cap && q->head->ready_ms <= now_ms) {
        shaper_chunk *ch = q->head;
        size_t take = ch->len - ch->off;
        if (take > cap - total) {
            take = cap - total;
        }
        if (rate_bps > 0) {
            size_t allowed = (size_t)(q->tokens / TOKEN_SCALE);
            if (allowed == 0) {
                break;
            }
            if (take > allowed) {
                take = allowed;
            }
            q->tokens -= (long long)take * TOKEN_SCALE;
        }

        memcpy(out + total, ch->data + ch->off, take);
        total += take;
        ch->off += take;
        q->queued -= take;
        if (ch->off == ch->len) {
            q->head = ch->next;
            if (q->head == NULL) {
                q->tail = NULL;
            }
            free(ch);
        }
    }
    return total;
}

void shaper_clear(shaper_queue *q)
{
    shaper_chunk *ch = q->head;

    while (ch != NULL) {
        shaper_chunk *next = ch->next;
        free(ch);
        ch = next;
    }
    shaper_init(q);
}
