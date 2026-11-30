// SPIN.ELF — бесконечный счёт без системных вызовов.
// Сама CPU не отдаёт: показывает, что таймер вытесняет процесс,
// а шелл и другие программы продолжают работать. Остановить: kill <pid>.
#include "libbp.h"

static volatile u64 counter;

int main(void) {
    print("[spin] busy loop started, use 'ps' and 'kill'\n");
    for (;;)
        counter++;
}
