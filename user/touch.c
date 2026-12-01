// touch ФАЙЛ... — создать пустой файл (существующий не меняется)
#include "libbp.h"

int main(int argc, char** argv) {
    int rc = 0;
    if (argc < 2) {
        fdprintf(STDERR, "usage: touch FILE...\n");
        return 1;
    }
    for (int i = 1; i < argc; i++) {
        int fd = open(argv[i], O_WRONLY | O_CREAT | O_APPEND);
        if (fd < 0) {
            fdprintf(STDERR, "touch: %s: %s\n", argv[i], strerror(fd));
            rc = 1;
            continue;
        }
        close(fd);
    }
    return rc;
}
