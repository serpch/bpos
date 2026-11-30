// WC.ELF — строки, слова и байты: run WC.ELF A.TXT B.TXT
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: run WC.ELF <file>...\n");
        return 1;
    }
    u64 tl = 0, tw = 0, tb = 0;
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_RDONLY);
        if (fd < 0) {
            printf("wc: %s: no such file\n", argv[i]);
            rc = 1;
            continue;
        }
        u64 lines = 0, words = 0, bytes = 0;
        int in_word = 0;
        char buf[512];
        long n;
        while ((n = read(fd, buf, sizeof(buf))) > 0) {
            for (long k = 0; k < n; k++) {
                char c = buf[k];
                bytes++;
                if (c == '\n')
                    lines++;
                int space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
                if (!space && !in_word)
                    words++;
                in_word = !space;
            }
        }
        close(fd);
        printf("%7u %7u %7u %s\n", (unsigned)lines, (unsigned)words, (unsigned)bytes, argv[i]);
        tl += lines; tw += words; tb += bytes;
    }
    if (argc > 2)
        printf("%7u %7u %7u total\n", (unsigned)tl, (unsigned)tw, (unsigned)tb);
    return rc;
}
