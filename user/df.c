// df — заполненность файловой системы BFS4
#include "libbp.h"

int main(void) {
    u32 d[7];
    if (sysinfo(SI_DISK, 0, d, sizeof(d)) != 0) {
        fdprintf(STDERR, "df: fs not mounted\n");
        return 1;
    }
    u32 used = d[3], total = d[4], free = total - used;
    printf("BFS4: %u MB, block %u KB: used %u KB, free %u KB (%u%% used)\n", total / 1024, d[5] / 1024,
           used, free, total ? used * 100 / total : 0);
    printf("entries: %u files, %u dirs of %u; max file %u MB\n", d[0], d[1], d[2], d[6] / 1024);
    return 0;
}
