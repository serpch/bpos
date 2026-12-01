// tail [-n N] [ФАЙЛ] — последние N строк (по умолчанию 10, до 200); без файла — stdin
#include "libbp.h"

#define MAXN 200
#define LINE 256

int main(int argc, char** argv) {
    int n = 10, i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-n") == 0) {
        n = atoi(argv[i + 1]);
        i += 2;
    }
    if (n < 0) n = 0;
    if (n > MAXN) n = MAXN;
    int fd = open_input(argc, argv, i);
    if (fd < 0) {
        printf("tail: %s: %s\n", argv[i], strerror(fd));
        return 1;
    }
    char* ring = (char*)malloc((u64)MAXN * LINE);
    reader r;
    reader_init(&r, fd);
    int total = 0;
    char line[LINE];
    while (reader_line(&r, line, sizeof(line)) >= 0) {
        if (n)
            strcpy(ring + (total % n) * LINE, line);
        total++;
    }
    int start = total > n ? total - n : 0;
    for (int k = start; k < total; k++)
        printf("%s\n", ring + (k % n) * LINE);
    if (fd != STDIN)
        close(fd);
    return 0;
}
