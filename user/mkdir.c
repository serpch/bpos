// mkdir КАТАЛОГ... — создать каталоги
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: mkdir <dir>...\n");
        return 1;
    }
    int rc = 0;
    for (int i = 1; i < argc; i++) {
        int r = mkdir(argv[i]);
        if (r < 0) {
            printf("mkdir: %s: %s\n", argv[i], strerror(r));
            rc = 1;
        }
    }
    return rc;
}
