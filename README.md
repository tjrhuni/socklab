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

### 2. 연결 상태 실시간 보기 (A 양석훈 · C 황준혁)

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
