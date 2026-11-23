/* ports 와 remote 가 같은 모양으로 보이도록 소켓 표를 한 곳에서 그린다 (담당: C) */
#include "table.h"

#include <string.h>

#define W_PORT 6
#define W_STATE 12
#define W_PID 7
#define W_PROGRAM 16
#define W_ENDPOINT 21
#define W_QUEUE 6

void remote_table_header(FILE *out)
{
    /* 한글은 한 글자가 두 칸이라 열이 어긋나므로 마지막 칸만 한글로 쓴다 */
    fprintf(out, "%-*s %-*s %-*s %-*s %-*s %-*s %*s %*s  %s\n", W_PORT, "PORT", W_STATE, "STATE",
            W_PID, "PID", W_PROGRAM, "PROGRAM", W_ENDPOINT, "LOCAL", W_ENDPOINT, "REMOTE",
            W_QUEUE, "SEND-Q", W_QUEUE, "RECV-Q", "원인");
}

void remote_table_row(FILE *out, const char *const f[TABLE_FIELDS])
{
    fprintf(out, "%-*s %-*s %-*s %-*.*s %-*s %-*s %*s %*s  %s\n", W_PORT, f[0], W_STATE, f[1],
            W_PID, f[2], W_PROGRAM, W_PROGRAM, f[3], W_ENDPOINT, f[4], W_ENDPOINT, f[5], W_QUEUE,
            f[6], W_QUEUE, f[7], f[8]);
}

int remote_table_split(char *line, char *fields[TABLE_FIELDS])
{
    char *p = line;

    for (int i = 0; i < TABLE_FIELDS; i++) {
        fields[i] = p;
        char *tab = strchr(p, '\t');
        if (i == TABLE_FIELDS - 1) {
            return tab == NULL ? 0 : -1;
        }
        if (tab == NULL) {
            return -1;
        }
        *tab = '\0';
        p = tab + 1;
    }
    return 0;
}
