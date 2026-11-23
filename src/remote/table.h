/* ports 와 remote 가 함께 쓰는 소켓 표 출력 (src 안에서만 사용, 담당: C) */
#ifndef SOCKLAB_TABLE_H
#define SOCKLAB_TABLE_H

#include <stdio.h>

/* diag_to_text 한 줄의 칸 수: 포트·상태·pid·프로그램·로컬·상대·보내기대기·받기대기·원인 */
#define TABLE_FIELDS 9

void remote_table_header(FILE *out);
void remote_table_row(FILE *out, const char *const fields[TABLE_FIELDS]);

/* 탭으로 나뉜 한 줄을 제자리에서 9칸으로 자른다. 칸 수가 다르면 -1 */
int remote_table_split(char *line, char *fields[TABLE_FIELDS]);

#endif
