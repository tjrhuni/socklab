/* 모든 모듈이 쓰는 도움 함수 */
#include "util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>

int sl_not_implemented(const char *what)
{
    fprintf(stderr, "%s: 아직 구현되지 않았습니다\n", what);
    errno = ENOSYS;
    return -1;
}

int sl_parse_port(const char *s)
{
    char *end;
    long v;

    if (s == NULL || *s == '\0') {
        return -1;
    }
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || *end != '\0' || v < 1 || v > 65535) {
        return -1;
    }
    return (int)v;
}
