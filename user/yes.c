// yes [СТРОКА] — печатать строку (по умолчанию "y") бесконечно.
// Пример SIGPIPE: в `yes | head -n 3` head читает три строки и выходит,
// следующая запись yes в канал без читателей приносит SIGPIPE — yes умирает.
#include "libbp.h"

int main(int argc, char** argv) {
    char buf[512];
    const char* s = argc > 1 ? argv[1] : "y";
    int n = 0;
    while (n + (int)strlen(s) + 1 < (int)sizeof(buf)) {   // несколько строк за один write
        for (int i = 0; s[i]; i++)
            buf[n++] = s[i];
        buf[n++] = '\n';
    }
    for (;;)
        if (write(STDOUT, buf, (u64)n) < 0)
            return 1;                   // SIGPIPE перехвачен или игнорируется
}
