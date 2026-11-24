# SockLab

소켓 프로그램에 무슨 일이 벌어지는지 보여 주고, 나쁜 네트워크에서도 버티는지 시험하는 개발 도구.

ELEC462 System Programming 팀 프로젝트 · Team __ · 양석훈, 이상민, 황준혁

## 빌드

Ubuntu 24.04 기준.

```bash
sudo apt-get install -y build-essential libncurses-dev
make          # socklab 실행 파일
make demo     # 데모용 채팅 프로그램
```

## 사용법

| 명령 | 하는 일 |
|---|---|
| `socklab ports [포트]` | 포트 점유 현황과 원인 |
| `socklab kill <포트> [-9]` | 포트를 잡은 프로세스 그룹 정리 |
| `socklab watch <pid>` | 프로그램의 연결 상태 실시간 보기 |
| `socklab proxy <듣는포트> <호스트:포트> [--delay ms] [--rate 바이트/초] [--drop ms] [--show] [--record 파일]` | 중계, 데이터 엿보기, 나쁜 네트워크 재현, 기록 |
| `socklab replay <파일> <호스트:포트> [--fast]` | 기록한 데이터를 서버에 다시 보내기 |
| `socklab agent [--port N] [--any] [--token 문자열]` | 원격 조회용 에이전트 실행 |
| `socklab remote <호스트> [--port N] [--token 문자열]` | 원격 서버의 포트·연결 조회 |

## 기능별 설명

### 1. 포트 점유 진단·정리 (A, 양석훈)

`bind: Address already in use` 가 났을 때 누가 그 포트를 잡고 있는지, 왜 안 풀리는지를 알려 주고 정리한다. root 권한 없이 동작한다.

```
$ ./socklab ports 8080
PORT   STATE        PID     PROGRAM          LOCAL                 REMOTE                SEND-Q RECV-Q  원인
8080   LISTEN       593     chat_server      0.0.0.0:8080          0.0.0.0:0                  0      0  부모는 끝났고 자식 프로세스가 물려받음

$ ./socklab kill 8080
그룹 591 (프로세스 1개) 에 SIGTERM 보냄
정리 완료: 포트 8080 을 쥔 프로세스가 없습니다
```

**동작 방식**

1. `/proc/net/tcp`, `/proc/net/tcp6` 를 읽어 TCP 소켓 목록을 만든다. 주소는 32비트 단위의 메모리 순서로 적혀 있어 바이트 배열로 옮긴 뒤 `inet_ntop` 으로 바꾼다.
2. 포트에서 프로세스로 가는 직접 경로가 없으므로, 모든 `/proc/<pid>/fd/*` 를 `readlink` 해서 `socket:[inode]` 가 소켓의 inode 와 같은 프로세스를 찾는다. `/proc` 은 한 번만 훑고 inode 는 정렬해 이진 탐색한다. 한 소켓을 여러 프로세스가 가지면 가장 작은 pid 를 표에 적는다.
3. 원인을 판정한다.

| 원인 | 판정 |
|---|---|
| 종료 대기 중 | inode 가 0 이고 상태가 TIME_WAIT. 커널이 맡은 소켓이라 주인 프로세스가 없고 약 60초 뒤 풀린다 |
| 다른 사용자 소유 | `/proc/<pid>/fd` 를 읽을 수 없어 pid 를 모르고, 소켓의 uid 가 내 uid 와 다름 |
| 부모는 끝났고 자식이 물려받음 | LISTEN 소켓이고, 그룹 리더(pid = pgid)가 `kill(pgid, 0)` 으로 확인했을 때 없는데 같은 그룹의 다른 프로세스가 쥐고 있음. fork 로 소켓을 물려받은 자식이 남은 경우 |
| 프로세스가 사용 중 | 위에 해당하지 않음 |

**그룹 정리 (`kill`)**

- 대표 pid 하나가 아니라 그 포트의 소켓을 가진 모든 프로세스의 그룹을 모은다. `setsid` 로 다른 그룹에 간 자식도 놓치지 않기 위해서다.
- 그룹마다 `kill(-pgid, SIGTERM)` 을 보내고(`-9` 이면 `SIGKILL`), 0.2초마다 최대 2초 동안 포트를 다시 읽어 풀렸는지 확인한다. 풀리면 종료 코드 0, 아니면 1.
- `kill(-1)` 은 보낼 수 있는 모든 프로세스에, `kill(0)` 은 자기 그룹에 간다. 그래서 pgid 가 1 이하이거나 socklab 자신의 그룹이면 그룹 대신 소켓을 쥔 프로세스에만 보내고, socklab 자신과 pid 1 은 제외한다.
- 정리할 프로세스가 없으면 이유를 알려 준다 (종료 대기, 다른 사용자, 소켓 없음).

```
$ ./socklab kill 8080
포트 8080: 종료 대기 중이라 정리할 프로세스가 없습니다. 약 60초 뒤 풀립니다 (바로 다시 쓰려면 서버에 SO_REUSEADDR)
```

리눅스에서는 남아 있는 TIME_WAIT 소켓 쪽에도 `SO_REUSEADDR` 가 켜져 있어야 같은 포트에 다시 bind 할 수 있다. 끈 직후 다시 띄우려면 처음 띄우는 서버부터 옵션을 켜야 한다 (`chat_server --reuse` 로 확인할 수 있다).

시연 순서는 [demo/시나리오.md](demo/시나리오.md) 2절에 있다.

### 2. 연결 상태 실시간 보기 (A 양석훈 · C 황준혁)

데이터는 진단 모듈의 `diag_watch_pid()` 가 만든다. 그 프로세스의 `/proc/<pid>/fd` 에서 소켓 inode 를 모은 뒤, 전체 소켓 목록에서 그 inode 의 소켓만 남긴다. 없는 프로세스면 `ENOENT`, 다른 사용자의 프로세스면 `EACCES` 로 실패한다.

### 3. 데이터 엿보기 (B, 이상민)

### 4. 나쁜 네트워크 재현 (B, 이상민)

### 5. 기록·재생 (B, 이상민)

### 6. 원격 조회 (C, 황준혁)

## 사용한 시스템 콜

| 시스템 콜 | 쓰는 곳 |
|---|---|
| | |

## 폴더 구조

```
include/        모듈 사이 약속(헤더)
src/main.c      명령 분기
src/common/     공통 도움 함수
src/diag/       진단 (A)
src/proxy/      중계·기록·재생 (B)
src/ui/         ncurses 화면 (C)
src/remote/     원격 조회 (C)
demo/           데모용 프로그램과 시나리오 (A)
docs/           파일 형식, 프로토콜 설명
```

## 역할 분담

| 역할 | 이름 | 담당 |
|---|---|---|
| A 진단 | 양석훈 | 포트 진단·정리, 연결 상태 수집, 데모 |
| B 중계 | 이상민 | 데이터 엿보기, 지연·끊김 주입, 기록·재생 |
| C 화면·원격 | 황준혁 | ncurses 화면, 원격 조회, 명령 분기, README |

## 참고 자료
