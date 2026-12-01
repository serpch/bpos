// telnetd [-p ПОРТ] — удалённый шелл по протоколу telnet (по умолчанию порт 23).
// С хоста: `telnet localhost 2323` (QEMU hostfwd). До 4 сессий одновременно.
// На каждую сессию — псевдотерминал (openpty) и /BIN/SH.ELF на нём: шелл
// тот же, что на консоли, со своим редактором строки, историей, Tab,
// конвейерами; полноэкранные программы (edit, snake) рисуют ANSI прямо в
// терминал клиента. telnetd только переводит:
//   клиент -> мастер pty: команды IAC вырезаются, ESC [ A..D/H/F, ESC [ 3 ~
//     -> коды клавиш BpOS, CR -> Enter, DEL (127) -> Backspace, IAC IP -> Ctrl+C;
//   мастер -> клиент: "\n" -> "\r\n", байт 255 удваивается (IAC IAC).
// Все сокеты и мастеры ждутся одним вызовом poll. Клиент ушёл — telnetd
// шлёт Ctrl+C (прервать задание) и закрывает мастер: шелл читает EOF и
// выходит. Шелл вышел (exit) — соединение закрывается.
#include "libbp.h"

#define IAC  255
#define DONT 254
#define DO   253
#define WONT 252
#define WILL 251
#define SB   250
#define SE   240
#define IP   244                        // Interrupt Process — Ctrl+C у telnet
#define OPT_ECHO 1
#define OPT_SGA  3

#define MAX_SESS 4

struct sess {
    int  used;
    int  sock, master, pid;
    int  closing;                       // сокет закрыт, ждём выхода шелла (wait)
    char addr[16];
    int  tstate, last_cr;               // разбор telnet
    int  esc;                           // разбор ESC-последовательностей: 0, 1 (ESC), 2 (ESC [ / ESC O)
    int  num;                           // число в ESC [ N ~
};
static struct sess ss[MAX_SESS];

// --- клиент -> мастер ---

static void key(struct sess* s, u8* out, int* n, int k) {
    out[(*n)++] = (u8)k;
}

// разобрать байты клавиатуры клиента (после вырезания IAC)
static void client_byte(struct sess* s, int b, int last, u8* out, int* n) {
    if (s->esc == 1) {
        if (b == '[' || b == 'O') {
            s->esc = 2;
            s->num = 0;
            return;
        }
        s->esc = 0;
        key(s, out, n, 27);             // одиночный Esc, за ним обычный байт
    } else if (s->esc == 2) {
        if (b >= '0' && b <= '9') {
            s->num = s->num * 10 + (b - '0');
            return;
        }
        s->esc = 0;
        switch (b) {
        case 'A': key(s, out, n, KEY_UP); return;
        case 'B': key(s, out, n, KEY_DOWN); return;
        case 'C': key(s, out, n, KEY_RIGHT); return;
        case 'D': key(s, out, n, KEY_LEFT); return;
        case 'H': key(s, out, n, KEY_HOME); return;
        case 'F': key(s, out, n, KEY_END); return;
        case '~':
            if (s->num == 1 || s->num == 7) key(s, out, n, KEY_HOME);
            else if (s->num == 4 || s->num == 8) key(s, out, n, KEY_END);
            else if (s->num == 3) key(s, out, n, KEY_DEL);
            return;
        }
        return;                         // неизвестная последовательность — пропустить
    }
    if (b == 27) {
        if (last)
            key(s, out, n, 27);         // Esc пришёл один — это клавиша Esc
        else
            s->esc = 1;
        return;
    }
    if (s->last_cr && (b == '\n' || b == 0)) {     // CR LF / CR NUL — один Enter
        s->last_cr = 0;
        return;
    }
    s->last_cr = b == '\r';
    if (b == '\r' || b == '\n')
        key(s, out, n, KEY_ENTER);
    else if (b == 127)
        key(s, out, n, KEY_BACKSPACE);
    else
        key(s, out, n, b);
}

// поток telnet: команды IAC вырезаются; out — клавиши для мастера
static int from_client(struct sess* s, const u8* in, int len, u8* out) {
    int n = 0;
    for (int i = 0; i < len; i++) {
        int b = in[i];
        switch (s->tstate) {
        case 0:
            if (b == IAC) { s->tstate = 1; break; }
            client_byte(s, b, i == len - 1, out, &n);
            break;
        case 1:
            s->tstate = 0;
            if (b == IAC) client_byte(s, IAC, i == len - 1, out, &n);
            else if (b == IP) key(s, out, &n, KEY_CTRL('C'));
            else if (b >= WILL && b <= DONT) s->tstate = 2;
            else if (b == SB) s->tstate = 3;
            break;
        case 2:
            s->tstate = 0;              // опция согласования — ответ не нужен
            break;
        case 3:
            if (b == IAC) s->tstate = 4;
            break;
        default:
            s->tstate = b == SE ? 0 : 3;
        }
    }
    return n;
}

// --- мастер -> клиент ---

static int to_client(struct sess* s, const u8* in, int len) {
    u8 buf[1200];
    int k = 0;
    for (int i = 0; i < len; i++) {
        if (in[i] == '\n')
            buf[k++] = '\r';
        else if (in[i] == IAC)
            buf[k++] = IAC;
        buf[k++] = in[i];
    }
    long off = 0;
    while (off < k) {
        long w = write(s->sock, buf + off, (u64)(k - off));
        if (w <= 0)
            return -1;
        off += w;
    }
    return 0;
}

static void say(int sock, const char* text) {
    char buf[256];
    int k = 0;
    for (; *text && k < (int)sizeof(buf) - 2; text++) {
        if (*text == '\n')
            buf[k++] = '\r';
        buf[k++] = *text;
    }
    write(sock, buf, (u64)k);
}

// --- сессии ---

static void open_session(int sock, u32 ip) {
    struct sess* s = 0;
    for (int i = 0; i < MAX_SESS; i++)
        if (!ss[i].used) {
            s = &ss[i];
            break;
        }
    if (!s) {
        say(sock, "telnetd: too many sessions (max 4), try later\n");
        close(sock);
        return;
    }
    int pt[2];
    if (openpty(pt) != 0) {
        say(sock, "telnetd: no free terminal\n");
        close(sock);
        return;
    }
    char* argv[2] = { "sh", 0 };
    int fds[3] = { pt[1], pt[1], pt[1] };
    int pid = spawn("/BIN/SH.ELF", argv, fds);
    close(pt[1]);                       // подчинённый — только у шелла
    if (pid < 0) {
        say(sock, "telnetd: cannot start /BIN/SH.ELF\n");
        close(pt[0]);
        close(sock);
        return;
    }
    setfg(pt[0], &pid, 1);              // шелл — передний план своего терминала
    memset(s, 0, sizeof(*s));
    s->used = 1;
    s->sock = sock;
    s->master = pt[0];
    s->pid = pid;
    ip_format(ip, s->addr);
    static const u8 nego[] = { IAC, WILL, OPT_ECHO, IAC, WILL, OPT_SGA, IAC, DO, OPT_SGA };
    write(sock, nego, sizeof(nego));
    char v[64], hello[160];
    sysinfo(SI_VERSION, 0, v, sizeof(v));
    snprintf(hello, sizeof(hello), "\nWelcome to %s remote shell. Type 'help', 'exit' to leave.\n", v);
    say(sock, hello);
    fdprintf(STDERR, "telnetd: session from %s, sh pid %d\n", s->addr, pid);
}

// клиент ушёл: прервать задание, закрыть мастер — шелл прочитает EOF
static void hangup(struct sess* s) {
    u8 c = KEY_CTRL('C');
    write(s->master, &c, 1);
    close(s->master);
    close(s->sock);
    s->master = s->sock = -1;
    s->closing = 1;
}

// шелл вышел: закрыть всё
static void finish(struct sess* s, int code) {
    if (s->sock >= 0) {
        say(s->sock, "bye\n");
        close(s->sock);
    }
    if (s->master >= 0)
        close(s->master);
    fdprintf(STDERR, "telnetd: session from %s closed (sh code %d)\n", s->addr, code);
    s->used = 0;
}

int main(int argc, char** argv) {
    u32 port = 23;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            port = (u32)atoi(argv[++i]);
        } else {
            print("usage: telnetd [-p port]\n");
            return 2;
        }
    }
    int ls = socket(SOCK_TCP);
    int rc = ls < 0 ? ls : listen(ls, port);
    if (rc < 0) {
        printf("telnetd: port %u: %s\n", port, strerror(rc));
        return 1;
    }
    fdprintf(STDERR, "telnetd: listening on port %u (pid %d)\n", port, getpid());
    chdir("/");

    pollfd pf[1 + 2 * MAX_SESS];
    struct sess* who[1 + 2 * MAX_SESS];
    for (;;) {
        int n = 0, closing = 0;
        pf[n].fd = ls;
        pf[n].events = POLLIN;
        who[n++] = 0;
        for (int i = 0; i < MAX_SESS; i++) {
            struct sess* s = &ss[i];
            if (!s->used)
                continue;
            if (s->closing) {
                closing = 1;
                continue;
            }
            pf[n].fd = s->sock;
            pf[n].events = POLLIN;
            who[n++] = s;
            pf[n].fd = s->master;
            pf[n].events = POLLIN;
            who[n++] = s;
        }
        // срок — чтобы заметить выход шелла, у которого вывод держит фоновое задание
        poll(pf, n, n > 1 || closing ? 300 : -1);

        for (int i = 0; i < n; i++) {
            if (!pf[i].revents)
                continue;
            struct sess* s = who[i];
            if (!s) {                   // новое соединение
                u32 ip, rport;
                int c = accept(ls | READ_NONBLOCK, &ip, &rport);
                if (c >= 0)
                    open_session(c, ip);
                continue;
            }
            if (!s->used || s->closing)
                continue;
            u8 buf[512], keys[512];
            if (pf[i].fd == s->sock) {
                long r = read(s->sock | READ_NONBLOCK, buf, sizeof(buf));
                if (r == EAGAIN_)
                    continue;
                if (r <= 0) {
                    fdprintf(STDERR, "telnetd: client %s gone\n", s->addr);
                    hangup(s);
                    continue;
                }
                int k = from_client(s, buf, (int)r, keys);
                long off = 0;
                while (off < k) {       // кольцо ввода терминала полно — подождать шелл
                    long w = write(s->master, keys + off, (u64)(k - off));
                    if (w <= 0)
                        break;
                    off += w;
                }
            } else {
                long r = read(s->master | READ_NONBLOCK, buf, sizeof(buf));
                if (r == EAGAIN_)
                    continue;
                if (r <= 0 || to_client(s, buf, (int)r) != 0) {
                    if (r > 0) {        // клиент не принимает — оборвать
                        hangup(s);
                        continue;
                    }
                    // все подчинённые закрыты: шелл и его дети вышли — подождать код
                }
            }
        }
        // шеллы, которые вышли
        for (int i = 0; i < MAX_SESS; i++) {
            struct sess* s = &ss[i];
            if (!s->used)
                continue;
            int code = 0;
            if (wait(s->pid, &code, WNOHANG) != EAGAIN_)
                finish(s, code);
        }
    }
}
