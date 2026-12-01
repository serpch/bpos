// httpd [-q] [-p ПОРТ] [КАТАЛОГ] — веб-сервер: отдаёт файлы из КАТАЛОГА
// (по умолчанию /WWW) по HTTP/1.0. GET и HEAD; "/" — INDEX.HTM или список
// файлов; /status — страница о системе. Несколько клиентов обслуживаются
// по очереди: accept и чтение запросов неблокирующие, поэтому молчащее
// соединение (браузеры открывают их заранее) не держит остальных.
// Журнал запросов — в stderr (-q — без него).
#include "libbp.h"

#define MAX_CLIENTS 8
#define REQ_MAX     2048
#define REQ_TIMEOUT 1000                // тиков (10 с) на то, чтобы прислать запрос

struct client {
    int  fd;                            // -1 — свободно
    u32  ip;
    u64  deadline;
    int  len;
    char req[REQ_MAX];
};

static struct client cl[MAX_CLIENTS];
static char root[64] = "/WWW";
static int quiet = 0;
static u32 served = 0;
static u64 started;

// --- мелочи для строк ---

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static int ends_with(const char* s, const char* suf) {
    u64 n = strlen(s), m = strlen(suf);
    if (m > n)
        return 0;
    for (u64 i = 0; i < m; i++)
        if (lower(s[n - m + i]) != lower(suf[i]))
            return 0;
    return 1;
}

static int starts_with(const char* s, const char* pre) {
    while (*pre)
        if (*s++ != *pre++)
            return 0;
    return 1;
}

static const char* content_type(const char* path) {
    static const char* const map[][2] = {
        { ".htm", "text/html; charset=utf-8" }, { ".html", "text/html; charset=utf-8" },
        { ".txt", "text/plain; charset=utf-8" }, { ".css", "text/css" },
        { ".js", "text/javascript" }, { ".json", "application/json" },
        { ".png", "image/png" }, { ".bmp", "image/bmp" }, { ".gif", "image/gif" },
        { ".jpg", "image/jpeg" }, { ".svg", "image/svg+xml" }, { ".ico", "image/x-icon" },
    };
    for (u64 i = 0; i < sizeof(map) / sizeof(map[0]); i++)
        if (ends_with(path, map[i][0]))
            return map[i][1];
    return "application/octet-stream";
}

// "%41%42" -> "AB", отрезать ?query; 0 — плохой путь
static int decode_path(const char* in, char* out, int max) {
    int n = 0;
    for (; *in && *in != '?' && *in != '#'; in++) {
        int c = *in;
        if (c == '%' && in[1] && in[2]) {
            int v = 0;
            for (int k = 1; k <= 2; k++) {
                int d = in[k];
                v = v * 16 + (d >= '0' && d <= '9' ? d - '0' : (lower(d) - 'a' + 10) & 15);
            }
            c = v;
            in += 2;
        }
        if (c == 0 || n >= max - 1)
            return 0;
        out[n++] = (char)c;
    }
    out[n] = 0;
    if (out[0] != '/')
        return 0;
    for (int i = 0; out[i]; i++)        // ".." наружу из каталога сайта не пускаем
        if (out[i] == '.' && out[i + 1] == '.' && (i == 0 || out[i - 1] == '/'))
            return 0;
    return 1;
}

// --- ответы ---

static void log_req(u32 ip, const char* method, const char* path, int code, u32 len) {
    if (quiet)
        return;
    char a[16];
    ip_format(ip, a);
    fdprintf(STDERR, "httpd: %s %s %s %d %u\n", a, method, path, code, len);
}

static void send_head(int fd, int code, const char* type, u32 len) {
    const char* text = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 404 ? "Not Found"
                     : code == 405 ? "Method Not Allowed" : "Internal Server Error";
    char h[256];
    int n = snprintf(h, sizeof(h),
                     "HTTP/1.0 %d %s\r\nServer: BpOS-httpd/3.1\r\nContent-Type: %s\r\n"
                     "Content-Length: %u\r\nConnection: close\r\n\r\n",
                     code, text, type, len);
    write(fd, h, (u64)n);
}

static void send_page(int fd, int head_only, int code, const char* body) {
    u32 len = (u32)strlen(body);
    send_head(fd, code, "text/html; charset=utf-8", len);
    if (!head_only)
        write(fd, body, len);
}

static void send_error(int fd, int head_only, int code, const char* what) {
    char b[384];
    snprintf(b, sizeof(b),
             "<!doctype html><html><head><title>%d</title></head><body>"
             "<h1>%d %s</h1><hr><small>BpOS httpd</small></body></html>\n",
             code, code, what);
    send_page(fd, head_only, code, b);
}

// буфер для страниц, которые собираем сами (список каталога, /status)
static char page[8192];
static int page_len;

static void page_add(const char* s) {
    while (*s && page_len < (int)sizeof(page) - 1)
        page[page_len++] = *s++;
    page[page_len] = 0;
}

static void page_head(const char* title) {
    page_len = 0;
    page[0] = 0;
    page_add("<!doctype html><html><head><meta charset=\"utf-8\"><title>");
    page_add(title);
    page_add("</title><link rel=\"stylesheet\" href=\"/STYLE.CSS\"></head><body><main>");
}

static void send_listing(int fd, int head_only, const char* dir, const char* url) {
    char t[160];
    snprintf(t, sizeof(t), "Index of %s", url);
    page_head(t);
    page_add("<h1>");
    page_add(t);
    page_add("</h1><table class=\"files\">");
    if (strcmp(url, "/") != 0)
        page_add("<tr><td><a href=\"..\">..</a></td><td></td></tr>");
    dirent de;
    int it = 0;
    while ((it = readdir(dir, it, &de)) > 0) {
        char row[256];
        snprintf(row, sizeof(row), "<tr><td><a href=\"%s%s\">%s%s</a></td><td>%u</td></tr>",
                 de.name, de.is_dir ? "/" : "", de.name, de.is_dir ? "/" : "", de.size);
        page_add(row);
    }
    page_add("</table></main></body></html>\n");
    send_page(fd, head_only, 200, page);
}

static void send_status(int fd, int head_only) {
    net_info ni;
    netinfo(&ni);
    char ip[16], now[20], b[1024];
    ip_format(ni.ip, ip);
    format_date(time(), now);
    u64 up = uptime_ticks() / 100, mine = (uptime_ticks() - started) / 100;
    page_head("BpOS status");
    snprintf(b, sizeof(b),
             "<h1>BpOS status</h1>\n<table class=\"files\">\n"
             "<tr><td>time (UTC)</td><td>%s</td></tr>\n"
             "<tr><td>uptime</td><td>%u h %u min %u s</td></tr>\n"
             "<tr><td>address</td><td>%s</td></tr>\n"
             "<tr><td>MAC</td><td>%02x:%02x:%02x:%02x:%02x:%02x</td></tr>\n"
             "<tr><td>packets rx / tx</td><td>%u / %u</td></tr>\n"
             "<tr><td>bytes rx / tx</td><td>%u / %u</td></tr>\n"
             "<tr><td>httpd</td><td>pid %d, up %u s, %u requests served</td></tr>\n"
             "</table><p><a href=\"/\">home</a></p></main></body></html>\n",
             now, (unsigned)(up / 3600), (unsigned)(up / 60 % 60), (unsigned)(up % 60), ip,
             ni.mac[0], ni.mac[1], ni.mac[2], ni.mac[3], ni.mac[4], ni.mac[5],
             ni.rx_packets, ni.tx_packets, ni.rx_bytes, ni.tx_bytes,
             getpid(), (unsigned)mine, served);
    page_add(b);
    send_page(fd, head_only, 200, page);
}

static int send_file(int fd, int head_only, const char* path, u32 size) {
    int f = open(path, O_RDONLY);
    if (f < 0)
        return -1;
    send_head(fd, 200, content_type(path), size);
    if (!head_only) {
        static char buf[4096];
        long n;
        while ((n = read(f, buf, sizeof(buf))) > 0)
            if (write(fd, buf, (u64)n) < 0)
                break;                  // клиент ушёл
    }
    close(f);
    return 0;
}

// разобрать запрос и ответить
static void serve(struct client* c) {
    char* r = c->req;
    char* sp1 = r;
    while (*sp1 && *sp1 != ' ') sp1++;
    char* sp2 = *sp1 ? sp1 + 1 : sp1;
    while (*sp2 && *sp2 != ' ' && *sp2 != '\r' && *sp2 != '\n') sp2++;
    if (!*sp1 || sp2 == sp1 + 1) {
        send_error(c->fd, 0, 400, "Bad Request");
        log_req(c->ip, "?", "?", 400, 0);
        return;
    }
    *sp1 = 0;
    *sp2 = 0;
    const char* method = r;
    const char* raw = sp1 + 1;
    int head = strcmp(method, "HEAD") == 0;
    char url[128];
    if (!head && strcmp(method, "GET") != 0) {
        send_error(c->fd, 0, 405, "Method Not Allowed");
        log_req(c->ip, method, raw, 405, 0);
        return;
    }
    if (!decode_path(raw, url, sizeof(url))) {
        send_error(c->fd, head, 400, "Bad Request");
        log_req(c->ip, method, raw, 400, 0);
        return;
    }
    served++;
    if (strcmp(url, "/status") == 0) {
        send_status(c->fd, head);
        log_req(c->ip, method, url, 200, (u32)page_len);
        return;
    }
    char path[200];
    snprintf(path, sizeof(path), "%s%s", root, url);
    u64 pl = strlen(path);
    if (pl > 1 && path[pl - 1] == '/')
        path[--pl] = 0;
    stat_t st;
    if (stat(path, &st) != 0) {
        send_error(c->fd, head, 404, "Not Found");
        log_req(c->ip, method, url, 404, 0);
        return;
    }
    if (st.is_dir) {
        if (url[strlen(url) - 1] != '/') {      // /DOCS -> /DOCS/, чтобы ссылки были от каталога
            char loc[160], h[256];
            snprintf(loc, sizeof(loc), "%s/", url);
            int n = snprintf(h, sizeof(h), "HTTP/1.0 301 Moved Permanently\r\nLocation: %s\r\n"
                             "Content-Length: 0\r\nConnection: close\r\n\r\n", loc);
            write(c->fd, h, (u64)n);
            log_req(c->ip, method, url, 301, 0);
            return;
        }
        char idx[220];
        stat_t ist;
        snprintf(idx, sizeof(idx), "%s/INDEX.HTM", path);
        if (stat(idx, &ist) == 0 && !ist.is_dir) {
            send_file(c->fd, head, idx, ist.size);
            log_req(c->ip, method, url, 200, ist.size);
        } else {
            send_listing(c->fd, head, path, url);
            log_req(c->ip, method, url, 200, (u32)page_len);
        }
        return;
    }
    if (send_file(c->fd, head, path, st.size) != 0) {
        send_error(c->fd, head, 500, "Internal Server Error");
        log_req(c->ip, method, url, 500, 0);
        return;
    }
    log_req(c->ip, method, url, 200, st.size);
}

static int request_complete(struct client* c) {
    for (int i = 3; i < c->len; i++)
        if (c->req[i] == '\n' && (c->req[i - 1] == '\n' || (c->req[i - 1] == '\r' && c->req[i - 2] == '\n')))
            return 1;
    return 0;
}

int main(int argc, char** argv) {
    u32 port = 80;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-p") == 0 && i + 1 < argc)
            port = (u32)atoi(argv[++i]);
        else if (strcmp(argv[i], "-q") == 0)
            quiet = 1;
        else if (argv[i][0] != '-' && strlen(argv[i]) < sizeof(root))
            strcpy(root, argv[i]);
        else {
            print("usage: httpd [-q] [-p port] [dir]\n");
            return 2;
        }
    }
    u64 rl = strlen(root);
    if (rl > 1 && root[rl - 1] == '/')
        root[rl - 1] = 0;
    stat_t st;
    if (stat(root, &st) != 0 || !st.is_dir) {
        printf("httpd: %s: not a directory\n", root);
        return 1;
    }
    int ls = socket(SOCK_TCP);
    int rc = ls < 0 ? ls : listen(ls, port);
    if (rc < 0) {
        printf("httpd: port %u: %s\n", port, strerror(rc));
        return 1;
    }
    for (int i = 0; i < MAX_CLIENTS; i++)
        cl[i].fd = -1;
    started = uptime_ticks();
    net_info ni;
    netinfo(&ni);
    char a[16];
    ip_format(ni.ip, a);
    fdprintf(STDERR, "httpd: serving %s on http://%s:%u/ (pid %d)\n", root, a, port, getpid());

    for (;;) {
        int busy = 0;
        // новые соединения
        for (;;) {
            int slot = -1;
            for (int i = 0; i < MAX_CLIENTS; i++)
                if (cl[i].fd < 0) { slot = i; break; }
            if (slot < 0)
                break;
            u32 ip, rport;
            int fd = accept(ls | READ_NONBLOCK, &ip, &rport);
            if (fd < 0)
                break;
            cl[slot].fd = fd;
            cl[slot].ip = ip;
            cl[slot].len = 0;
            cl[slot].deadline = uptime_ticks() + REQ_TIMEOUT;
            busy = 1;
        }
        // запросы
        for (int i = 0; i < MAX_CLIENTS; i++) {
            struct client* c = &cl[i];
            if (c->fd < 0)
                continue;
            long n = read(c->fd | READ_NONBLOCK, c->req + c->len, (u64)(REQ_MAX - 1 - c->len));
            if (n > 0) {
                c->len += (int)n;
                c->req[c->len] = 0;
                busy = 1;
                if (request_complete(c) || c->len >= REQ_MAX - 1) {
                    serve(c);
                    close(c->fd);
                    c->fd = -1;
                }
            } else if (n != EAGAIN_ || uptime_ticks() > c->deadline) {
                close(c->fd);           // клиент закрыл соединение, ошибка или молчит
                c->fd = -1;
            }
        }
        if (!busy)
            sleep_ms(10);
    }
}
