/* ncurses 로 연결 상태를 실시간 표로 그린다 (담당: C) */
#include "ui.h"

#include <errno.h>
#include <locale.h>
#include <ncurses.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>

#include "diag.h"

#define REFRESH_MS 1000
#define ENDPOINT_LEN (SL_ADDR_LEN + 8)
#define COL_STATE 12
#define COL_ENDPOINT 21
#define COL_QUEUE 7
#define ROW_LEN 128
#define TITLE_ROW 0
#define HEAD_ROW 1
#define FIRST_ROW 2
#define QUIT_HINT "q: 종료"
#define QUIT_HINT_WIDTH 8
#define FAKE_COUNT 4

enum { PAIR_LISTEN = 1, PAIR_ESTAB, PAIR_WAIT };

static volatile sig_atomic_t got_sigint;

static void on_sigint(int sig)
{
    (void)sig;
    got_sigint = 1;
}

/* cbreak 모드에서도 Ctrl+C 는 SIGINT 로 온다. 바로 죽으면 endwin() 을 못 불러
 * 터미널이 깨지므로 표시만 해 두고 루프에서 정상 종료한다. SA_RESTART 를 빼야
 * getch() 가 시그널에 깨어나 곧바로 표시를 확인한다. */
static int install_sigint(struct sigaction *old)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGINT, &sa, old) < 0) {
        perror("sigaction");
        return -1;
    }
    return 0;
}

/* TODO(C, H4): diag_watch_pid 로 교체 */
static int fake_watch_pid(pid_t pid, sl_sock_info **out, size_t *count)
{
    static const struct {
        sl_tcp_state state;
        const char *laddr;
        uint16_t lport;
        const char *raddr;
        uint16_t rport;
        unsigned int tx;
        unsigned int rx;
    } rows[FAKE_COUNT] = {
        {SL_TCP_LISTEN, "0.0.0.0", 8080, "0.0.0.0", 0, 0, 0},
        {SL_TCP_ESTABLISHED, "127.0.0.1", 8080, "127.0.0.1", 51234, 0, 12},
        {SL_TCP_CLOSE_WAIT, "127.0.0.1", 8080, "127.0.0.1", 51240, 0, 0},
        {SL_TCP_TIME_WAIT, "127.0.0.1", 8080, "127.0.0.1", 51188, 0, 0},
    };

    sl_sock_info *list = calloc(FAKE_COUNT, sizeof(*list));
    if (list == NULL) {
        return -1;
    }
    for (size_t i = 0; i < FAKE_COUNT; i++) {
        sl_sock_info *s = &list[i];
        s->family = AF_INET;
        snprintf(s->local_addr, sizeof(s->local_addr), "%s", rows[i].laddr);
        s->local_port = rows[i].lport;
        snprintf(s->remote_addr, sizeof(s->remote_addr), "%s", rows[i].raddr);
        s->remote_port = rows[i].rport;
        s->state = rows[i].state;
        s->tx_queue = rows[i].tx;
        s->rx_queue = rows[i].rx;
        s->pid = pid;
        s->pgid = pid;
        snprintf(s->comm, sizeof(s->comm), "chat_server");
    }
    *out = list;
    *count = FAKE_COUNT;
    return 0;
}

/* kill(pid, 0) 은 신호를 보내지 않고 존재만 확인한다. 다른 사용자의 프로세스는
 * EPERM 이 나오지만 살아 있는 것이므로 ESRCH 일 때만 끝난 것으로 본다. */
static int process_alive(pid_t pid)
{
    return kill(pid, 0) == 0 || errno != ESRCH;
}

static void init_colors(void)
{
    if (!has_colors()) {
        return;
    }
    start_color();
    use_default_colors();
    init_pair(PAIR_LISTEN, COLOR_GREEN, -1);
    init_pair(PAIR_ESTAB, COLOR_CYAN, -1);
    init_pair(PAIR_WAIT, COLOR_YELLOW, -1);
}

static int state_pair(sl_tcp_state st)
{
    switch (st) {
    case SL_TCP_LISTEN:
        return PAIR_LISTEN;
    case SL_TCP_ESTABLISHED:
        return PAIR_ESTAB;
    case SL_TCP_TIME_WAIT:
    case SL_TCP_CLOSE_WAIT:
        return PAIR_WAIT;
    default:
        return 0;
    }
}

static void format_endpoint(char *buf, size_t len, int family, const char *addr, uint16_t port)
{
    /* IPv6 주소는 콜론이 들어 있어 포트와 헷갈리지 않게 대괄호로 감싼다 */
    if (family == AF_INET6) {
        snprintf(buf, len, "[%s]:%u", addr, port);
    } else {
        snprintf(buf, len, "%s:%u", addr, port);
    }
}

static void draw_title(pid_t pid, const sl_sock_info *list, size_t n)
{
    char clock[16];
    time_t now = time(NULL);
    struct tm tm;

    localtime_r(&now, &tm);
    strftime(clock, sizeof(clock), "%H:%M:%S", &tm);

    const char *comm = n > 0 && list[0].comm[0] != '\0' ? list[0].comm : "-";
    attron(A_BOLD);
    mvprintw(TITLE_ROW, 0, " socklab watch · pid %d (%s) · 소켓 %zu개 · %s", (int)pid, comm, n,
             clock);
    if (COLS > QUIT_HINT_WIDTH) {
        mvaddstr(TITLE_ROW, COLS - QUIT_HINT_WIDTH, QUIT_HINT);
    }
    attroff(A_BOLD);
}

static void draw_row(int y, const sl_sock_info *s)
{
    char local[ENDPOINT_LEN];
    char remote[ENDPOINT_LEN];
    char line[ROW_LEN];
    int pair = state_pair(s->state);

    format_endpoint(local, sizeof(local), s->family, s->local_addr, s->local_port);
    format_endpoint(remote, sizeof(remote), s->family, s->remote_addr, s->remote_port);

    /* 긴 주소가 다음 칸을 밀지 않게 칸 너비에서 자른다 */
    snprintf(line, sizeof(line), " %-*s %-*.*s %-*.*s %*u %*u", COL_STATE,
             diag_state_name(s->state), COL_ENDPOINT, COL_ENDPOINT, local, COL_ENDPOINT,
             COL_ENDPOINT, remote, COL_QUEUE, s->tx_queue, COL_QUEUE, s->rx_queue);
    /* printw 는 창 끝에서 다음 줄로 넘어가 표가 무너진다. 창 너비만큼만 쓴다 */
    mvaddnstr(y, 0, line, COLS);
    if (pair != 0 && has_colors()) {
        mvchgat(y, 1, COL_STATE, A_NORMAL, (short)pair, NULL);
    }
}

static void draw_table(pid_t pid, const sl_sock_info *list, size_t n, int ended)
{
    erase();
    draw_title(pid, list, n);

    /* 한글은 한 글자가 두 칸이라 열이 어긋나므로 표 머리는 영어로 쓴다 */
    char head[ROW_LEN];
    snprintf(head, sizeof(head), " %-*s %-*s %-*s %*s %*s", COL_STATE, "STATE", COL_ENDPOINT,
             "LOCAL", COL_ENDPOINT, "REMOTE", COL_QUEUE, "SEND-Q", COL_QUEUE, "RECV-Q");
    move(HEAD_ROW, 0);
    clrtoeol();
    attron(A_UNDERLINE);
    mvaddnstr(HEAD_ROW, 0, head, COLS);
    attroff(A_UNDERLINE);

    int last_row = LINES - 1;
    for (size_t i = 0; i < n && FIRST_ROW + (int)i < last_row; i++) {
        draw_row(FIRST_ROW + (int)i, &list[i]);
    }
    if (n == 0 && !ended) {
        mvaddstr(FIRST_ROW, 1, "열린 TCP 소켓이 없습니다");
    }
    if (ended) {
        attron(A_REVERSE);
        mvaddstr(last_row, 0, " 프로세스가 끝났습니다. q 로 나가기 ");
        attroff(A_REVERSE);
    }
    refresh();
}

int ui_watch(pid_t pid)
{
    struct sigaction old_sigint;
    sl_sock_info *list = NULL;
    size_t n = 0;
    int ended = 0;
    int rc = 0;

    if (!process_alive(pid)) {
        fprintf(stderr, "pid %d 프로세스가 없습니다\n", (int)pid);
        return -1;
    }
    if (install_sigint(&old_sigint) < 0) {
        return -1;
    }
    got_sigint = 0;

    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    curs_set(0);
    keypad(stdscr, TRUE);
    timeout(REFRESH_MS);
    init_colors();

    /* getch() 가 1초 동안 키를 기다리다 돌아오므로 루프 한 바퀴가 곧 한 번의 갱신이다.
     * 창 크기가 바뀌면 ncurses 가 SIGWINCH 를 받아 KEY_RESIZE 로 알려 주고,
     * 그때는 기다리지 않고 바로 다시 그린다. */
    while (!got_sigint) {
        if (!ended) {
            free(list);
            list = NULL;
            n = 0;
            if (!process_alive(pid) || fake_watch_pid(pid, &list, &n) < 0) {
                ended = 1;
            }
        }
        draw_table(pid, list, n, ended);

        int ch = getch();
        if (ch == 'q' || ch == 'Q') {
            break;
        }
    }

    endwin();
    free(list);
    if (sigaction(SIGINT, &old_sigint, NULL) < 0) {
        perror("sigaction");
        rc = -1;
    }
    return rc;
}
