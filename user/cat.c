// CAT.ELF — вывести файлы: run CAT.ELF A.TXT B.TXT
// Без аргументов копирует ввод с клавиатуры в вывод до Ctrl+D
// (строки набираются с эхом и Backspace).
#include "libbp.h"

static int cat_file(const char* name) {
    int fd = open(name, O_RDONLY);
    if (fd < 0) {
        printf("cat: %s: no such file\n", name);
        return 1;
    }
    char buf[512];
    long n;
    int last = '\n';
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        write(STDOUT, buf, (u64)n);
        last = buf[n - 1];
    }
    if (last != '\n')
        print("\n");
    close(fd);
    return 0;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        char line[128];
        while (readline(line, sizeof(line)) >= 0)
            printf("%s\n", line);
        return 0;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++)
        rc |= cat_file(argv[i]);
    return rc;
}
