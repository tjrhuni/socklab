/* 데모용 채팅 클라이언트: 입력한 줄을 보내고 받은 줄을 출력한다 (담당: A) */
#include <errno.h>
#include <netdb.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define BUF_LEN 1024

static int connect_to(const char *host, const char *port)
{
    struct addrinfo hints = {.ai_family = AF_UNSPEC, .ai_socktype = SOCK_STREAM};
    struct addrinfo *res;
    int rc = getaddrinfo(host, port, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "주소를 찾을 수 없습니다: %s:%s (%s)\n", host, port, gai_strerror(rc));
        return -1;
    }
    int fd = -1;
    for (struct addrinfo *p = res; p != NULL; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) {
            continue;
        }
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0) {
            break;
        }
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    if (fd < 0) {
        fprintf(stderr, "연결할 수 없습니다: %s:%s (%s)\n", host, port, strerror(errno));
    }
    return fd;
}

static int send_all(int fd, const char *data, size_t len)
{
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("write");
            return -1;
        }
        data += n;
        len -= (size_t)n;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "사용법: chat_client <호스트> <포트>\n");
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);

    int fd = connect_to(argv[1], argv[2]);
    if (fd < 0) {
        return 1;
    }
    fprintf(stderr, "* %s:%s 에 연결됨. 줄을 입력하면 보냅니다 (끝내려면 Ctrl+D)\n", argv[1], argv[2]);

    /* 입력이 끝나도(Ctrl+D, 파이프 끝) 서버가 보내는 나머지는 받은 뒤 끝낸다. */
    int stdin_open = 1;
    for (;;) {
        struct pollfd fds[2] = {
            {.fd = fd, .events = POLLIN},
            {.fd = STDIN_FILENO, .events = stdin_open ? POLLIN : 0},
        };
        if (poll(fds, 2, -1) < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("poll");
            break;
        }

        char buf[BUF_LEN];
        if (fds[0].revents != 0) {
            ssize_t n = read(fd, buf, sizeof(buf));
            if (n <= 0) {
                fprintf(stderr, "* 서버 연결이 끊겼습니다\n");
                break;
            }
            fwrite(buf, 1, (size_t)n, stdout);
            fflush(stdout);
        }
        if (stdin_open && fds[1].revents != 0) {
            ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
            if (n <= 0) {
                stdin_open = 0;
                shutdown(fd, SHUT_WR);
                continue;
            }
            if (send_all(fd, buf, (size_t)n) < 0) {
                break;
            }
        }
    }
    close(fd);
    return 0;
}
