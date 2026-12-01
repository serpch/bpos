// ps — список процессов: PID, родитель, состояние, процессорное время, куча, имя
#include "libbp.h"

int main(void) {
    static const char* const states[] = { "free", "ready", "run", "sleep", "zombie", "input", "stop" };
    proc_info p;
    printf("  PID  PPID STATE    CPU(s)  HEAP(KB) NAME\n");
    for (int i = 0;; i++) {
        long r = sysinfo(SI_PROC, (u64)i, &p, sizeof(p));
        if (r == -2)
            break;
        if (r != 0)
            continue;
        u32 t10 = p.ticks / 10;
        const char* st = p.state >= 0 && p.state <= 6 ? states[p.state] : "?";
        if (p.pid == 0)
            printf("%5d     - %-8s %4u.%u         - %s\n", p.pid, st, t10 / 10, t10 % 10, p.name);
        else
            printf("%5d %5d %-8s %4u.%u %9u %s\n", p.pid, p.parent, st, t10 / 10, t10 % 10,
                   p.mem / 1024, p.name);
    }
    return 0;
}
