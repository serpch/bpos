// fsck [-f] — проверка целостности BFS4 (ядро сверяет указатели, bitmap и дерево);
// -f — исправить: bitmap пересобирается по ссылкам, потерянные записи — в /LOST
#include "libbp.h"

int main(int argc, char** argv) {
    int fix = argc > 1 && !strcmp(argv[1], "-f");
    if (argc > 1 && !fix) {
        fdprintf(STDERR, "usage: fsck [-f]\n");
        return 2;
    }
    static char report[4096];
    long n = sysinfo(SI_FSCK, (u64)fix, report, sizeof(report));
    print(report);
    return n > 0 && !fix ? 1 : 0;
}
