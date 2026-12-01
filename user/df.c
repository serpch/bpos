// df — заполненность файловой системы BFS3
#include "libbp.h"

int main(void) {
    u32 d[7];
    if (sysinfo(SI_DISK, 0, d, sizeof(d)) != 0) {
        fdprintf(STDERR, "df: fs not mounted\n");
        return 1;
    }
    printf("BFS3: %u files, %u dirs (max %u entries)\n", d[0], d[1], d[2]);
    printf("used %u KB of %u KB, free %u KB\n", d[3], d[4], d[4] - d[3]);
    printf("largest free extent: %u KB, max file %u KB\n", d[5], d[6]);
    return 0;
}
