// memhog МБ [-s] — занять МБ памяти кучи: malloc по 1 МБ и касание каждой страницы.
// Страницы выделяются ядром по требованию (ошибка страницы -> task_demand_page),
// поэтому в ps видно, как растёт RSS. -s — проверочный проход: записанное читается.
// Потом ждёт q (или Ctrl+C) — пока можно посмотреть ps и mem из другой сессии.
// memhog -r КБ — рекурсия, съедающая КБ стека (стек растёт по требованию до 8 МБ).
#include "libbp.h"

static u64 lowest = ~0ull;              // самый глубокий адрес стека

// ~1 КБ стека на уровень; кадр родителя передаётся вниз и читается после
// возврата — компилятор не может превратить рекурсию в цикл
static u64 deep(u32 kb, volatile char* up) {
    volatile char frame[1024];
    frame[0] = (char)kb;
    frame[1023] = up ? up[0] : 1;
    if ((u64)frame < lowest)
        lowest = (u64)frame;
    if (kb == 0)
        return 1;
    return deep(kb - 1, frame) + frame[0] + frame[1023];
}

int main(int argc, char** argv) {
    if (argc > 2 && !strcmp(argv[1], "-r")) {
        u32 kb = (u32)atoi(argv[2]);
        printf("recursion using ~%u KB of stack...\n", kb);
        u64 top = (u64)&kb;
        u64 r = deep(kb, 0);
        printf("ok, depth %u, stack used %u KB (result %u)\n", kb, (u32)((top - lowest) / 1024), (u32)r);
        return 0;
    }
    if (argc < 2) {
        fdprintf(STDERR, "usage: memhog MB [-s] | memhog -r KB\n");
        return 2;
    }
    int mb = atoi(argv[1]);
    int verify = argc > 2 && !strcmp(argv[2], "-s");
    u8** chunks = (u8**)malloc(sizeof(u8*) * (u64)(mb > 0 ? mb : 1));
    u64 t0 = uptime_ticks();
    for (int i = 0; i < mb; i++) {
        u8* p = (u8*)malloc(1024 * 1024);
        if (!p) {
            printf("malloc failed at %d MB (heap limit)\n", i);
            mb = i;
            break;
        }
        for (u32 k = 0; k < 1024 * 1024; k += 4096)
            p[k] = (u8)(i + k / 4096);  // касание: ядро выделяет страницу
        chunks[i] = p;
        if ((i + 1) % 32 == 0 || i + 1 == mb)
            printf("  %d MB touched\n", i + 1);
    }
    printf("memhog pid %d: %d MB in %u ms\n", getpid(), mb, (u32)((uptime_ticks() - t0) * 10));
    if (verify) {
        u32 bad = 0;
        for (int i = 0; i < mb; i++)
            for (u32 k = 0; k < 1024 * 1024; k += 4096)
                if (chunks[i][k] != (u8)(i + k / 4096))
                    bad++;
        printf("verify: %s (%u bad pages)\n", bad ? "FAIL" : "PASS", bad);
    }
    if (!isatty(STDIN))
        return 0;
    printf("press q to free and exit\n");
    for (;;) {
        int k = getkey();
        if (k == 'q' || k < 0)
            break;
    }
    return 0;
}
