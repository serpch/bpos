// mem — физическая память ядра: страниц всего и свободно
#include "libbp.h"

int main(void) {
    u32 m[3];
    if (sysinfo(SI_MEM, 0, m, sizeof(m)) != 0) {
        fdprintf(STDERR, "mem: sysinfo failed\n");
        return 1;
    }
    printf("heap: 1MB..16MB, page %u bytes\n", m[2]);
    printf("pages total: %u, used: %u, free: %u (%u KB)\n", m[0], m[0] - m[1], m[1],
           m[1] * (m[2] / 1024));
    return 0;
}
