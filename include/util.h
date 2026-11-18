/* 공통 도움 함수 */
#ifndef SOCKLAB_UTIL_H
#define SOCKLAB_UTIL_H

/* 아직 만들지 않은 기능이 불렸을 때 알리고 -1 을 돌려준다 */
int sl_not_implemented(const char *what);

/* 문자열을 포트 번호로 바꾼다. 1~65535 가 아니면 -1 */
int sl_parse_port(const char *s);

#endif
