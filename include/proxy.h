/* 중계 모듈 인터페이스 (담당: B) */
#ifndef SOCKLAB_PROXY_H
#define SOCKLAB_PROXY_H

#include <stddef.h>

#define SL_HOST_LEN 256
#define SL_PEEK_LEN 128

typedef struct {
    int listen_port;               /* 클라이언트가 접속할 포트 */
    char target_host[SL_HOST_LEN]; /* 실제 서버 주소 */
    int target_port;
    int delay_ms;                  /* 0 이면 지연 없음 */
    int rate_bps;                  /* 초당 바이트, 0 이면 제한 없음 */
    int drop_after_ms;             /* 연결 후 이 시간 뒤 강제 끊김, 0 이면 끊지 않음 */
    int show_data;                 /* 1 이면 주고받는 데이터를 출력 */
    const char *record_path;       /* NULL 이 아니면 이 파일에 기록 */
} proxy_opts;

typedef struct {
    int active_conns;
    unsigned long long bytes_c2s;  /* 클라이언트 → 서버 */
    unsigned long long bytes_s2c;  /* 서버 → 클라이언트 */
    int last_dir;                  /* 0: c2s, 1: s2c */
    char last_data[SL_PEEK_LEN];
    size_t last_len;
} proxy_stats;

/* 통계가 바뀔 때마다 중계 스레드에서 불린다. 화면 쪽은 여기서 복사만 하고 바로 돌아간다 */
typedef void (*proxy_stats_cb)(const proxy_stats *st, void *user);

/* 중계를 시작한다. proxy_stop() 이 불릴 때까지 돌아오지 않는다 */
int proxy_run(const proxy_opts *opts, proxy_stats_cb cb, void *user);
void proxy_stop(void);

#endif
