// dmesg — журнал ядра (то же, что уходит в COM1)
#include "libbp.h"

int main(void) {
    char buf[512];
    u64 pos = 0;
    for (;;) {
        long n = sysinfo(SI_KLOG, pos, buf, sizeof(buf));
        if (n <= 0)
            break;
        write(STDOUT, buf, (u64)n);
        pos += (u64)n;
    }
    return 0;
}
