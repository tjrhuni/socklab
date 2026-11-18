/* 원격 조회 프로토콜 (담당: C)
 *
 * 한 줄 텍스트 요청/응답. 줄 끝은 '\n'.
 *   클라이언트: AUTH <토큰>      서버: OK | ERR <이유>
 *   클라이언트: PORTS            서버: diag_to_text() 결과를 한 줄씩, 마지막에 END
 *   클라이언트: WATCH <pid>      서버: 같은 형식, 마지막에 END
 *   클라이언트: QUIT
 */
#ifndef SOCKLAB_PROTOCOL_H
#define SOCKLAB_PROTOCOL_H

#define SL_AGENT_PORT 7070
#define SL_LINE_MAX 512

/* 에이전트를 띄운다. bind_any 가 0 이면 127.0.0.1 에만 연다 */
int agent_run(int port, int bind_any, const char *token);

/* 원격 에이전트에 접속해 PORTS 결과를 출력한다 */
int remote_query(const char *host, int port, const char *token);

#endif
