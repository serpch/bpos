// COUNTER.ELF — пять тиков раз в секунду (sleep отдаёт CPU другим)
#include "libbp.h"

int main(void) {
    int pid = getpid();
    for (int i = 1; i <= 5; i++) {
        print("[counter pid ");
        print_num((u64)pid);
        print("] tick ");
        print_num((u64)i);
        print(" at ");
        print_num(uptime_ticks() / 100);
        print("s\n");
        sleep_ms(1000);
    }
    return 5;
}
