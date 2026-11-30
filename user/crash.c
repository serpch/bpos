// CRASH.ELF — пытается записать в память ядра (куча на 1 МБ).
// Страница не помечена как пользовательская -> #PF, ядро убивает
// только этот процесс, система продолжает работать.
#include "libbp.h"

int main(void) {
    print("[crash] writing to kernel memory at 0x100000...\n");
    volatile u64* kernel = (volatile u64*)0x100000;
    *kernel = 0xDEADBEEF;
    print("[crash] this line must never be printed\n");
    return 1;
}
