// cp ИСТОЧНИК ЦЕЛЬ — копировать файл (цель может быть каталогом)
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc != 3) {
        print("usage: cp <source> <target>\n");
        return 1;
    }
    char target[128];
    strcpy(target, argv[2]);
    stat_t st;
    if (stat(argv[2], &st) == 0 && st.is_dir) {     // cp A DIR -> DIR/A
        const char* base = argv[1];
        for (const char* p = argv[1]; *p; p++)
            if (*p == '/')
                base = p + 1;
        u64 n = strlen(target);
        if (n && target[n - 1] != '/')
            target[n++] = '/';
        strcpy(target + n, base);
    }
    int in = open(argv[1], O_RDONLY);
    if (in < 0) {
        printf("cp: %s: %s\n", argv[1], strerror(in));
        return 1;
    }
    int out = open(target, O_WRONLY | O_CREAT | O_TRUNC);
    if (out < 0) {
        printf("cp: %s: %s\n", target, strerror(out));
        close(in);
        return 1;
    }
    char buf[4096];
    long n;
    u64 total = 0;
    while ((n = read(in, buf, sizeof(buf))) > 0) {
        if (write(out, buf, (u64)n) != n) {
            print("cp: write failed (file too large?)\n");
            close(in);
            return 1;
        }
        total += (u64)n;
    }
    close(in);
    int rc = close(out);
    if (rc < 0) {
        printf("cp: %s: %s\n", target, strerror(rc));
        return 1;
    }
    return 0;
}
