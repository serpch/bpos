// mcat ФАЙЛ... — как cat, но через mmap: файл отображается в память
// (MAP_PRIVATE), страницы подгружаются ядром при первом обращении,
// и вся область уходит в stdout одним write
#include "libbp.h"

int main(int argc, char** argv) {
    int rc = 0;
    if (argc < 2) {
        fdprintf(STDERR, "usage: mcat FILE...\n");
        return 2;
    }
    for (int i = 1; i < argc; i++) {
        stat_t st;
        if (stat(argv[i], &st) != 0 || st.is_dir) {
            fdprintf(STDERR, "mcat: %s: no such file\n", argv[i]);
            rc = 1;
            continue;
        }
        if (st.size == 0)
            continue;
        int fd = open(argv[i], O_RDONLY);
        char* p = (char*)mmap(0, st.size, PROT_READ, MAP_PRIVATE, fd, 0);
        close(fd);                      // отображение держит файл само
        if (p == MAP_FAILED) {
            fdprintf(STDERR, "mcat: %s: mmap failed\n", argv[i]);
            rc = 1;
            continue;
        }
        u64 off = 0;
        while (off < st.size) {         // write не больше 64 КБ за раз
            u64 n = st.size - off > 65536 ? 65536 : st.size - off;
            if (write(STDOUT, p + off, n) < 0)
                break;
            off += n;
        }
        munmap(p, st.size);
    }
    return rc;
}
