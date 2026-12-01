// wget [-q] http://ХОСТ[:ПОРТ]/ПУТЬ — HTTP/1.0 GET, тело — в stdout
// Заголовки и прогресс — в stderr (с -q — только ошибки), поэтому
// `wget URL > FILE` и `wget -q URL | wc` получают чистое тело.
// Без HTTPS и редиректов; ответ не 200 — сообщение и код 1.
#include "libbp.h"

static void err(const char* s) {
    write(STDERR, s, strlen(s));
}

int main(int argc, char** argv) {
    int quiet = 0, i = 1;
    if (i < argc && strcmp(argv[i], "-q") == 0) {
        quiet = 1;
        i++;
    }
    if (i >= argc) {
        print("usage: wget [-q] http://host[:port]/path\n");
        return 2;
    }
    const char* url = argv[i];
    if (strlen(url) > 7 && url[0] == 'h' && url[4] == ':' && url[5] == '/' && url[6] == '/')
        url += 7;                       // "http://"
    else if (strlen(url) > 8 && url[4] == 's' && url[5] == ':') {
        err("wget: https is not supported\n");
        return 2;
    }
    char host[64];
    int h = 0;
    while (*url && *url != ':' && *url != '/' && h < 63)
        host[h++] = *url++;
    host[h] = 0;
    u32 port = 80;
    if (*url == ':') {
        url++;
        port = (u32)atoi(url);
        while (*url >= '0' && *url <= '9')
            url++;
    }
    const char* path = *url ? url : "/";

    u32 ip;
    int rc = resolve(host, &ip);
    if (rc < 0) {
        printf("wget: %s: %s\n", host, strerror(rc));
        return 1;
    }
    char addr[16];
    ip_format(ip, addr);
    if (!quiet)
        printf("connecting to %s (%s):%u...\n", host, addr, port);
    int fd = socket(SOCK_TCP);
    if (fd < 0) {
        printf("wget: socket: %s\n", strerror(fd));
        return 1;
    }
    rc = connect(fd, ip, port);
    if (rc < 0) {
        printf("wget: connect %s:%u: %s\n", addr, port, strerror(rc));
        close(fd);
        return 1;
    }
    char req[512];
    int n = 0;
    const char* parts[] = { "GET ", path, " HTTP/1.0\r\nHost: ", host,
                            "\r\nUser-Agent: BpOS-wget/3.0\r\nConnection: close\r\n\r\n" };
    for (int k = 0; k < 5; k++)
        for (const char* s = parts[k]; *s && n < (int)sizeof(req) - 1; s++)
            req[n++] = *s;
    write(fd, req, (u64)n);

    // заголовки — до пустой строки
    char hdr[2048];
    int hl = 0, body_at = -1;
    long got;
    while (body_at < 0 && hl < (int)sizeof(hdr) - 1 && (got = read(fd, hdr + hl, sizeof(hdr) - 1 - (u64)hl)) > 0) {
        hl += (int)got;
        for (int k = 0; k + 3 < hl; k++)
            if (hdr[k] == '\r' && hdr[k + 1] == '\n' && hdr[k + 2] == '\r' && hdr[k + 3] == '\n') {
                body_at = k + 4;
                break;
            }
    }
    if (body_at < 0) {
        err("wget: bad or empty HTTP response\n");
        close(fd);
        return 1;
    }
    int status = 0;
    for (int k = 0; k < hl && hdr[k] != ' '; k++)
        ;
    for (int k = 0; k + 12 < hl; k++)
        if (hdr[k] == ' ') {
            status = atoi(hdr + k + 1);
            break;
        }
    long length = -1;
    for (int k = 0; k + 16 < body_at; k++)
        if ((hdr[k] == 'C' || hdr[k] == 'c') && (hdr[k + 8] == 'L' || hdr[k + 8] == 'l') &&
            hdr[k + 7] == '-' && hdr[k + 14] == ':') {
            length = atoi(hdr + k + 15 + (hdr[k + 15] == ' '));
            break;
        }
    if (!quiet)
        write(STDERR, hdr, (u64)body_at);
    if (status != 200) {
        printf("wget: server answered %d\n", status);
        close(fd);
        return 1;
    }

    u64 total = 0;
    if (hl > body_at) {
        write(STDOUT, hdr + body_at, (u64)(hl - body_at));
        total += (u64)(hl - body_at);
    }
    char buf[4096];
    u64 last_report = 0;
    while ((got = read(fd, buf, sizeof(buf))) > 0) {
        write(STDOUT, buf, (u64)got);
        total += (u64)got;
        if (!quiet && !isatty(STDOUT) && total - last_report >= 32768) {
            last_report = total;
            char line[64];
            int m = 0;
            const char* p = "\rreceived ";
            while (*p) line[m++] = *p++;
            char d[24];
            int k = 0;
            u64 v = total;
            do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
            while (k) line[m++] = d[--k];
            p = " bytes";
            while (*p) line[m++] = *p++;
            write(STDERR, line, (u64)m);
        }
    }
    close(fd);
    if (got < 0) {
        printf("\nwget: %s after %u bytes\n", strerror((int)got), (unsigned)total);
        return 1;
    }
    if (!quiet) {
        char done[96];
        int m = 0;
        const char* p = "\ndone: ";
        while (*p) done[m++] = *p++;
        char d[24];
        int k = 0;
        u64 v = total;
        do { d[k++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (k) done[m++] = d[--k];
        p = length >= 0 && (u64)length != total ? " bytes (SHORT: expected more)\n" : " bytes\n";
        while (*p) done[m++] = *p++;
        write(STDERR, done, (u64)m);
    }
    return length >= 0 && (u64)length != total ? 1 : 0;
}
