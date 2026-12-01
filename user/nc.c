// nc ХОСТ ПОРТ — простой TCP-клиент: строки с клавиатуры (или stdin из
// канала) уходят в сокет с "\r\n", ответ сервера печатается. Ctrl+D —
// больше нечего отправлять: дочитать ответ до закрытия соединения.
// nc -l ПОРТ — то же, но ждать одно входящее соединение (сервер).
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
    u32 ip;
    char addr[16];
    int rc;
    if (argc == 3 && strcmp(argv[1], "-l") == 0) {
        // nc -l ПОРТ: дождаться одного входящего соединения
        int ls = socket(SOCK_TCP);
        rc = ls < 0 ? ls : listen(ls, (u32)atoi(argv[2]));
        if (rc < 0) {
            printf("nc: listen: %s\n", strerror(rc));
            return 1;
        }
        fdprintf(STDERR, "listening on port %s...\n", argv[2]);
        u32 rport;
        fd = accept(ls, &ip, &rport);
        close(ls);
        if (fd < 0) {
            printf("nc: accept: %s\n", strerror(fd));
            return 1;
        }
        ip_format(ip, addr);
        fdprintf(STDERR, "connection from %s:%u (Ctrl+D - stop sending)\n", addr, rport);
    } else if (argc == 3) {
        rc = resolve(argv[1], &ip);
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
        write(STDERR, "connected (Ctrl+D - stop sending)\n", 34);
    } else {
        print("usage: nc <host> <port>  |  nc -l <port>\n");
        return 2;
    }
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
