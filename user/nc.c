// nc ХОСТ ПОРТ — простой TCP-клиент: строки с клавиатуры (или stdin из
// канала) уходят в сокет с "\r\n", ответ сервера печатается. Ctrl+D —
// больше нечего отправлять: дочитать ответ до закрытия соединения.
#include "libbp.h"

static int fd;

// вывести всё, что уже пришло; 1 — сервер закрыл соединение
static int drain(int wait_ticks) {
    char buf[1024];
    u64 until = uptime_ticks() + (u64)wait_ticks;
    for (;;) {
        long n = read(fd | READ_NONBLOCK, buf, sizeof(buf));
        if (n > 0) {
            write(STDOUT, buf, (u64)n);
            continue;
        }
        if (n == 0)
            return 1;                   // конец потока
        if (n != EAGAIN_) {
            printf("nc: %s\n", strerror((int)n));
            return 1;
        }
        if (uptime_ticks() >= until)
            return 0;
        sleep_ms(20);
    }
}

int main(int argc, char** argv) {
    if (argc != 3) {
        print("usage: nc <host> <port>\n");
        return 2;
    }
    u32 ip;
    int rc = resolve(argv[1], &ip);
    if (rc < 0) {
        printf("nc: %s: %s\n", argv[1], strerror(rc));
        return 1;
    }
    fd = socket(SOCK_TCP);
    rc = connect(fd, ip, (u32)atoi(argv[2]));
    if (rc < 0) {
        printf("nc: connect: %s\n", strerror(rc));
        return 1;
    }
    char addr[16];
    ip_format(ip, addr);
    write(STDERR, "connected (Ctrl+D - stop sending)\n", 34);
    char line[256];
    long n;
    reader r;
    reader_init(&r, STDIN);
    while ((n = reader_line(&r, line, sizeof(line) - 2)) >= 0) {
        line[n++] = '\r';
        line[n++] = '\n';
        if (write(fd, line, (u64)n) < 0)
            break;
        if (drain(30))
            break;
    }
    // дочитать ответ до закрытия (не дольше 10 с тишины)
    while (!drain(1000)) {}
    close(fd);
    return 0;
}
