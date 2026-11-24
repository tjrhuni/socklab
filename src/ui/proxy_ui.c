/* 중계를 다른 스레드에서 돌리며 연결 수·바이트·마지막 데이터를 실시간으로 그린다 (담당: C) */
#include "ui.h"

#include <errno.h>
#include <locale.h>
#include <ncurses.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define REFRESH_MS 200
#define QUIT_HINT "q: 종료"
#define QUIT_HINT_WIDTH 8
#define LINE_LEN 512
#define NUM_LEN 32
#define TITLE_ROW 0
#define COUNT_ROW 1
#define DATA_ROW 2
#define DATA_LABEL_COL 1
#define NO_DATA " 마지막 데이터: 아직 없음"

/* 중계 스레드와 화면(메인) 스레드가 함께 보는 값. lock 을 잡고서만 읽고 쓴다 */
typedef struct {
    pthread_mutex_t lock;
    const proxy_opts *opts;
    proxy_stats st;
    int done; /* 중계 스레드가 proxy_run 에서 돌아왔음 */
    int rc;
    int err; /* 실패했을 때의 errno. errno 는 스레드마다 따로라 여기에 옮겨 둔다 */
} proxy_view;

/* 기본 속성 mutex 는 같은 스레드가 두 번 잠그지만 않으면 lock·unlock 이 실패하지 않는다 */
static void view_lock(proxy_view *v)
{
    (void)pthread_mutex_lock(&v->lock);
}

static void view_unlock(proxy_view *v)
{
    (void)pthread_mutex_unlock(&v->lock);
}

/* 중계 스레드에서 불린다. 화면을 그리지 않고 복사만 해서 중계가 늦어지지 않게 한다 */
static void on_stats(const proxy_stats *st, void *user)
{
    proxy_view *v = user;

    view_lock(v);
    v->st = *st;
    view_unlock(v);
}

static void *run_proxy(void *p)
{
    proxy_view *v = p;
    int rc = proxy_run(v->opts, on_stats, v);
    int err = errno;

    view_lock(v);
    v->done = 1;
    v->rc = rc;
    v->err = err;
    view_unlock(v);
    return NULL;
}

/* 1234567 → "1,234,567" */
static void with_commas(char *buf, size_t len, unsigned long long v)
{
    char raw[NUM_LEN];
    int n = snprintf(raw, sizeof(raw), "%llu", v);
    size_t out = 0;

    for (int i = 0; i < n && out + 2 < len; i++) {
        if (i > 0 && (n - i) % 3 == 0) {
            buf[out++] = ',';
        }
        buf[out++] = raw[i];
    }
    buf[out] = '\0';
}

/* limit 칸을 넘지 않게 글자 폭(한글 2칸)을 세며 찍는다. 제어 문자와 깨진 UTF-8 은 '.' 로,
 * 128바이트에서 잘려 끝에 남은 반쪽 글자는 버린다 */
static void draw_clipped(int y, int x, const char *s, size_t len, int limit)
{
    mbstate_t ps;
    int col = x;

    memset(&ps, 0, sizeof(ps));
    move(y, x);
    while (len > 0 && col < limit) {
        wchar_t wc;
        size_t used = mbrtowc(&wc, s, len, &ps);
        if (used == (size_t)-2) {
            break;
        }
        if (used == (size_t)-1 || used == 0 || wc < L' ' || wc == 0x7f) {
            memset(&ps, 0, sizeof(ps));
            wc = L'.';
            used = 1;
        }
        int w = wcwidth(wc);
        if (w < 0) {
            wc = L'.';
            w = 1;
        }
        if (col + w > limit) {
            break;
        }
        addnwstr(&wc, 1);
        col += w;
        s += used;
        len -= used;
    }
}

static void draw_title(const proxy_opts *o)
{
    char line[LINE_LEN];
    int n = snprintf(line, sizeof(line), " socklab proxy · 0.0.0.0:%d → %s:%d", o->listen_port,
                     o->target_host, o->target_port);

    if (o->delay_ms > 0 && n > 0 && (size_t)n < sizeof(line)) {
        n += snprintf(line + n, sizeof(line) - (size_t)n, " · 지연 %dms", o->delay_ms);
    }
    if (o->rate_bps > 0 && n > 0 && (size_t)n < sizeof(line)) {
        n += snprintf(line + n, sizeof(line) - (size_t)n, " · 초당 %dB", o->rate_bps);
    }
    if (o->drop_after_ms > 0 && n > 0 && (size_t)n < sizeof(line)) {
        n += snprintf(line + n, sizeof(line) - (size_t)n, " · %dms 뒤 끊김", o->drop_after_ms);
    }
    if (o->record_path != NULL && n > 0 && (size_t)n < sizeof(line)) {
        snprintf(line + n, sizeof(line) - (size_t)n, " · 기록 %s", o->record_path);
    }
    int has_hint = COLS > QUIT_HINT_WIDTH * 2;
    attron(A_BOLD);
    /* 제목이 길면 오른쪽 끝의 종료 안내와 겹치지 않게 그 앞에서 자른다 */
    draw_clipped(TITLE_ROW, 0, line, strlen(line), has_hint ? COLS - QUIT_HINT_WIDTH - 1 : COLS);
    if (has_hint) {
        mvaddstr(TITLE_ROW, COLS - QUIT_HINT_WIDTH, QUIT_HINT);
    }
    attroff(A_BOLD);
}

static void draw_screen(const proxy_opts *o, const proxy_stats *st)
{
    char c2s[NUM_LEN];
    char s2c[NUM_LEN];
    char line[LINE_LEN];

    erase();
    draw_title(o);

    with_commas(c2s, sizeof(c2s), st->bytes_c2s);
    with_commas(s2c, sizeof(s2c), st->bytes_s2c);
    snprintf(line, sizeof(line), " 연결 %d개    C→S %sB    S→C %sB", st->active_conns, c2s, s2c);
    draw_clipped(COUNT_ROW, 0, line, strlen(line), COLS);

    if (st->last_len == 0) {
        draw_clipped(DATA_ROW, 0, NO_DATA, strlen(NO_DATA), COLS);
    } else {
        const char *label = st->last_dir == 0 ? " 마지막 데이터 (C→S): " : " 마지막 데이터 (S→C): ";
        draw_clipped(DATA_ROW, 0, label, strlen(label), COLS);
        int x = getcurx(stdscr);
        size_t len = st->last_len < sizeof(st->last_data) ? st->last_len : sizeof(st->last_data);
        /* 채팅 한 줄 끝의 개행은 '.' 로 찍히지 않게 뺀다 */
        while (len > 0 && (st->last_data[len - 1] == '\n' || st->last_data[len - 1] == '\r')) {
            len--;
        }
        draw_clipped(DATA_ROW, x > DATA_LABEL_COL ? x : DATA_LABEL_COL, st->last_data, len, COLS);
    }
    refresh();
}

int ui_proxy(const proxy_opts *opts)
{
    proxy_view v;
    pthread_t tid;
    int err;

    memset(&v, 0, sizeof(v));
    v.opts = opts;
    err = pthread_mutex_init(&v.lock, NULL);
    if (err != 0) {
        fprintf(stderr, "pthread_mutex_init: %s\n", strerror(err));
        return -1;
    }
    err = pthread_create(&tid, NULL, run_proxy, &v);
    if (err != 0) {
        fprintf(stderr, "pthread_create: %s\n", strerror(err));
        (void)pthread_mutex_destroy(&v.lock);
        return -1;
    }

    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    curs_set(0);
    keypad(stdscr, TRUE);
    timeout(REFRESH_MS);

    /* 화면은 이 스레드에서만 그린다. 중계 스레드와는 v 의 값만 lock 으로 주고받는다.
     * Ctrl+C 는 proxy_run 이 직접 받아 멈추고, 포트가 이미 쓰이는 등 시작부터 실패해도
     * 돌아온다. 어느 쪽이든 done 이 켜지면 화면을 닫는다 */
    for (;;) {
        proxy_stats snap;
        int done;

        view_lock(&v);
        snap = v.st;
        done = v.done;
        view_unlock(&v);

        if (done) {
            break;
        }
        draw_screen(opts, &snap);
        int ch = getch();
        if (ch == 'q' || ch == 'Q') {
            break;
        }
    }

    proxy_stop();
    err = pthread_join(tid, NULL);
    endwin();
    if (err != 0) {
        fprintf(stderr, "pthread_join: %s\n", strerror(err));
    }

    view_lock(&v);
    int rc = v.rc;
    int run_err = v.err;
    view_unlock(&v);
    /* 중계 스레드가 끝나 아무도 잠그지 않는 mutex 라 destroy 는 실패하지 않는다 */
    (void)pthread_mutex_destroy(&v.lock);

    if (rc < 0) {
        fprintf(stderr, "중계를 시작하지 못했습니다: %s (듣는 포트 %d%s%s)\n", strerror(run_err),
                opts->listen_port, opts->record_path != NULL ? ", 기록 파일 " : "",
                opts->record_path != NULL ? opts->record_path : "");
        return -1;
    }
    return err != 0 ? -1 : 0;
}
