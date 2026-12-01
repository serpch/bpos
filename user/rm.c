// rm ФАЙЛ... — удалить файлы (каталоги — rmdir)
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: rm <file>...\n");
        return 1;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int r = unlink(argv[i]);
        if (r < 0) {
            printf("rm: %s: %s\n", argv[i], strerror(r));
            rc = 1;
        }
    }
    return rc;
}
