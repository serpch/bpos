// head [-n N] [ФАЙЛ] — первые N строк (по умолчанию 10); без файла — stdin
#include "libbp.h"

int main(int argc, char** argv) {
    int n = 10, i = 1;
    if (i + 1 < argc && strcmp(argv[i], "-n") == 0) {
        n = atoi(argv[i + 1]);
        i += 2;
    }
    int fd = open_input(argc, argv, i);
    if (fd < 0) {
        printf("head: %s: %s\n", argv[i], strerror(fd));
        return 1;
    }
    reader r;
    reader_init(&r, fd);
    char line[512];
    for (int k = 0; k < n && reader_line(&r, line, sizeof(line)) >= 0; k++)
        printf("%s\n", line);
    if (fd != STDIN)
        close(fd);
    return 0;
}
