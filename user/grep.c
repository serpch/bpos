// grep [-n] [-i] [-v] ОБРАЗЕЦ [ФАЙЛ...] — строки, содержащие подстроку
// -n номера строк, -i без учёта регистра, -v строки БЕЗ образца. Без файлов — stdin.
#include "libbp.h"

static int icase = 0;

static char low(char c) {
    return (icase && c >= 'A' && c <= 'Z') ? (char)(c + 32) : c;
}

static int contains(const char* s, const char* pat) {
    if (!*pat)
        return 1;
    for (; *s; s++) {
        int i = 0;
        while (pat[i] && s[i] && low(s[i]) == low(pat[i]))
            i++;
        if (!pat[i])
            return 1;
    }
    return 0;
}

int main(int argc, char** argv) {
    int num = 0, invert = 0, i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        for (const char* f = argv[i] + 1; *f; f++) {
            if (*f == 'n') num = 1;
            else if (*f == 'i') icase = 1;
            else if (*f == 'v') invert = 1;
            else {
                printf("grep: unknown option -%c\n", *f);
                return 2;
            }
        }
    if (i >= argc) {
        print("usage: grep [-n] [-i] [-v] <pattern> [file...]\n");
        return 2;
    }
    const char* pat = argv[i++];
    int files = argc - i, found = 0;
    int first = i;
    do {
        int fd = open_input(argc, argv, i);
        if (fd < 0) {
            printf("grep: %s: %s\n", argv[i], strerror(fd));
            continue;
        }
        reader r;
        reader_init(&r, fd);
        char line[512];
        long len;
        int ln = 0;
        while ((len = reader_line(&r, line, sizeof(line))) >= 0) {
            ln++;
            if (contains(line, pat) != invert) {
                found = 1;
                if (files > 1)
                    printf("%s:", argv[i]);
                if (num)
                    printf("%d:", ln);
                printf("%s\n", line);
            }
        }
        if (fd != STDIN)
            close(fd);
    } while (++i < argc && files > 0);
    (void)first;
    return found ? 0 : 1;
}
