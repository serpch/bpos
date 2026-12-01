// wc [ФАЙЛ...] — строки, слова и байты; без файлов — stdin (например, в конвейере)
#include "libbp.h"

static void count(int fd, u64* lines, u64* words, u64* bytes) {
    int in_word = 0;
    char buf[512];
    long n;
    *lines = *words = *bytes = 0;
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        for (long k = 0; k < n; k++) {
            char c = buf[k];
            (*bytes)++;
            if (c == '\n')
                (*lines)++;
            int space = c == ' ' || (c >= 9 && c <= 13);    // как isspace: \t \n \v \f \r
            if (!space && !in_word)
                (*words)++;
            in_word = !space;
        }
    }
}

int main(int argc, char** argv) {
    u64 l, w, b;
    if (argc < 2) {
        count(STDIN, &l, &w, &b);
        printf("%7u %7u %7u\n", (unsigned)l, (unsigned)w, (unsigned)b);
        return 0;
    }
    u64 tl = 0, tw = 0, tb = 0;
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            printf("wc: %s: %s\n", argv[i], strerror(fd));
            rc = 1;
            continue;
        }
        count(fd, &l, &w, &b);
        close(fd);
        printf("%7u %7u %7u %s\n", (unsigned)l, (unsigned)w, (unsigned)b, argv[i]);
        tl += l; tw += w; tb += b;
    }
    if (argc > 2)
        printf("%7u %7u %7u total\n", (unsigned)tl, (unsigned)tw, (unsigned)tb);
    return rc;
}
