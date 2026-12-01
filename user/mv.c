// mv ИСТОЧНИК ЦЕЛЬ — переименовать или переместить (в каталог — под тем же именем)
#include "libbp.h"

int main(int argc, char** argv) {
    if (argc != 3) {
        print("usage: mv <source> <target>\n");
        return 1;
    }
    int rc = rename(argv[1], argv[2]);
    if (rc < 0) {
        printf("mv: %s -> %s: %s\n", argv[1], argv[2], strerror(rc));
        return 1;
    }
    return 0;
}
