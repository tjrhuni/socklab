/* 기록·재생 인터페이스와 파일 형식 (담당: B)
 *
 * 파일 = rec_header 한 개 + (rec_event + 데이터 len 바이트) 반복
 * 모든 정수는 리틀 엔디언으로 저장한다.
 */
#ifndef SOCKLAB_RECORD_H
#define SOCKLAB_RECORD_H

#include <stdint.h>
#include <stddef.h>

#define REC_MAGIC "SLRC"
#define REC_VERSION 1

enum { REC_DIR_C2S = 0, REC_DIR_S2C = 1, REC_OPEN = 2, REC_CLOSE = 3 };

typedef struct {
    char magic[4];       /* "SLRC" */
    uint16_t version;
    uint16_t reserved;
} rec_header;

typedef struct {
    uint64_t t_us;       /* 기록 시작부터 지난 마이크로초 */
    uint32_t conn_id;    /* 한 기록 안의 연결 번호 */
    uint8_t dir;         /* REC_* 값 */
    uint8_t pad[3];
    uint32_t len;        /* 뒤따르는 데이터 길이 */
    uint32_t reserved;   /* 0. 컴파일러가 넣을 끝 패딩을 칸으로 드러낸다 */
} rec_event;

_Static_assert(sizeof(rec_header) == 8, "rec_header 는 8바이트");
_Static_assert(sizeof(rec_event) == 24, "rec_event 는 24바이트");

typedef struct rec_writer rec_writer;

rec_writer *rec_open(const char *path);
int rec_write(rec_writer *w, uint32_t conn_id, int dir, const void *data, size_t len);
void rec_close(rec_writer *w);

/* 기록 파일의 c2s 데이터를 서버에 다시 보낸다. keep_timing 이 1 이면 원래 간격을 지킨다 */
int replay_run(const char *path, const char *host, int port, int keep_timing);

#endif
