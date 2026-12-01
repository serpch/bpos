// sort [-r] [ФАЙЛ] — строки по алфавиту (-r — в обратном порядке); без файла — stdin.
// Все строки держит в куче: массив указателей растёт удвоением (realloc),
// поэтому предел — память процесса (куча до 256 МБ, страницы по требованию).
#include "libbp.h"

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
    int cap = 4096, n = 0;
    char** lines = (char**)malloc(sizeof(char*) * (u64)cap);
    reader r;
    reader_init(&r, fd);
    char buf[512];
    long len;
    while ((len = reader_line(&r, buf, sizeof(buf))) >= 0) {
        if (n == cap) {
            cap *= 2;
            lines = (char**)realloc(lines, sizeof(char*) * (u64)cap);
        }
        if (lines)
            lines[n] = (char*)malloc((u64)len + 1);
        if (!lines || !lines[n]) {
            fdprintf(STDERR, "sort: out of memory after %d lines\n", n);
            return 1;
        }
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
