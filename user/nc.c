// nc ХОСТ ПОРТ — простой TCP-клиент: строки с клавиатуры (или stdin из
// канала) уходят в сокет с "\r\n", ответ сервера печатается сразу, как
// пришёл (poll ждёт и сокет, и ввод). Ctrl+D — больше нечего отправлять:
// дочитать ответ до закрытия соединения.
// nc -l ПОРТ — то же, но ждать одно входящее соединение (сервер).
#include "libbp.h"

static int fd;
static char line[256];
static int ll = 0;

static int send_line(void) {
    line[ll++] = '\r';
    line[ll++] = '\n';
    long w = write(fd, line, (u64)ll);
    ll = 0;
    return w < 0 ? -1 : 0;
}

// байт ввода: строка уходит в сокет по Enter; tty — с эхом и Backspace
static int input_byte(int c, int tty) {
    if (c == '\n') {
        if (tty)
            write(STDERR, "\n", 1);
        return send_line();
    }
    if (tty && c == KEY_BACKSPACE) {
        if (ll > 0) {
            ll--;
            write(STDERR, "\b \b", 3);
        }
        return 0;
    }
    if (c == '\r' || (tty && (c < 32 || c >= 127)))
        return 0;
    if (ll < (int)sizeof(line) - 3) {
        line[ll++] = (char)c;
        if (tty)
            write(STDERR, &line[ll - 1], 1);
    }
    return 0;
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
    // один poll ждёт и сокет, и ввод: ответ печатается сразу, а не после строки
    int tty = isatty(STDIN), in_open = 1;
    pollfd p[2] = { { fd, POLLIN, 0 }, { STDIN, POLLIN, 0 } };
    for (;;) {
        // ввод кончился — дочитать ответ до закрытия (не дольше 10 с тишины)
        if (poll(p, in_open ? 2 : 1, in_open ? -1 : 10000) == 0)
            break;
        if (p[0].revents) {
            char buf[1024];
            long n = read(fd | READ_NONBLOCK, buf, sizeof(buf));
            if (n > 0)
                write(STDOUT, buf, (u64)n);
            else if (n != EAGAIN_) {
                if (n < 0)
                    printf("nc: %s\n", strerror((int)n));
                break;                  // сервер закрыл соединение
            }
        }
        if (in_open && p[1].revents) {
            char buf[256];
            long n = read(STDIN | READ_NONBLOCK, buf, tty ? 1 : sizeof(buf));
            if (n == EAGAIN_)
                continue;
            if (n <= 0) {               // Ctrl+D или конец файла/канала
                if (ll)
                    send_line();
                in_open = 0;
                continue;
            }
            for (long i = 0; i < n; i++)
                if (input_byte((u8)buf[i], tty) != 0)
                    in_open = 0;
        }
    }
    close(fd);
    return 0;
}
