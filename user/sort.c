// sort [-r] [ФАЙЛ] — строки по алфавиту (-r — в обратном порядке); без файла — stdin
#include "libbp.h"

#define MAXLINES 4000

int main(int argc, char** argv) {
    int rev = 0, i = 1;
    if (i < argc && strcmp(argv[i], "-r") == 0) {
        rev = 1;
        i++;
    }
    int fd = open_input(argc, argv, i);
    if (fd < 0) {
        printf("sort: %s: %s\n", argv[i], strerror(fd));
        return 1;
    }
    char** lines = (char**)malloc(sizeof(char*) * MAXLINES);
    int n = 0;
    reader r;
    reader_init(&r, fd);
    char buf[512];
    long len;
    while (n < MAXLINES && (len = reader_line(&r, buf, sizeof(buf))) >= 0) {
        lines[n] = (char*)malloc((u64)len + 1);
        strcpy(lines[n], buf);
        n++;
    }
    if (fd != STDIN)
        close(fd);
    // сортировка Шелла: просто и без рекурсии
    for (int gap = n / 2; gap > 0; gap /= 2)
        for (int a = gap; a < n; a++) {
            char* t = lines[a];
            int b = a;
            while (b >= gap && (rev ? strcmp(lines[b - gap], t) < 0 : strcmp(lines[b - gap], t) > 0)) {
                lines[b] = lines[b - gap];
                b -= gap;
            }
            lines[b] = t;
        }
    for (int k = 0; k < n; k++)
        printf("%s\n", lines[k]);
    return 0;
}
