// rmdir КАТАЛОГ... — удалить пустой каталог
#include "libbp.h"

int main(int argc, char** argv) {
    int rc = 0;
    if (argc < 2) {
        fdprintf(STDERR, "usage: rmdir DIR...\n");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        int r = rmdir(argv[i]);
        if (r < 0) {
            fdprintf(STDERR, "rmdir: %s: %s\n", argv[i], strerror(r));
            rc = 1;
        }
    }
    return rc;
}
