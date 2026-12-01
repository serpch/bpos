// mem — физическая память: RAM по карте BIOS (E820), сколько управляет ядро, занято, свободно
#include "libbp.h"

int main(void) {
    u32 m[5] = { 0, 0, 0, 0, 0 };
    if (sysinfo(SI_MEM, 0, m, sizeof(m)) != 0) {
        fdprintf(STDERR, "mem: sysinfo failed\n");
        return 1;
    }
    u32 total = m[0], free = m[1], used = total - free;
    printf("RAM %u MB (E820: %u usable regions), managed %u MB in %u KB pages\n", m[3], m[4],
           total / 256, m[2] / 1024);
    printf("pages total: %u, used: %u (%u.%u MB), free: %u (%u MB)\n", total, used, used / 256,
           used % 256 * 10 / 256, free, free / 256);
    return 0;
}
