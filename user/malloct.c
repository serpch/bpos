// MALLOCT.ELF — самопроверка кучи: тысячи malloc/free/realloc разного
// размера с проверкой содержимого. Печатает OK или первую ошибку.
#include "libbp.h"

#define SLOTS 64

static u64 seed = 12345;
static u64 rnd(void) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    return seed >> 33;
}

int main(void) {
    u8* p[SLOTS];
    u64 sz[SLOTS];
    u8 tag[SLOTS];
    for (int i = 0; i < SLOTS; i++)
        p[i] = 0;
    void* start = sbrk(0);

    for (int round = 0; round < 3000; round++) {
        int i = (int)(rnd() % SLOTS);
        if (p[i]) {                     // проверить содержимое и освободить / расширить
            for (u64 k = 0; k < sz[i]; k++)
                if (p[i][k] != (u8)(tag[i] + k)) {
                    printf("MALLOC TEST FAILED: slot %d byte %u\n", i, (unsigned)k);
                    return 1;
                }
            if (rnd() % 3 == 0) {
                u64 nsz = sz[i] + rnd() % 3000;
                u8* q = (u8*)realloc(p[i], nsz);
                if (!q) {
                    print("MALLOC TEST FAILED: realloc returned 0\n");
                    return 1;
                }
                for (u64 k = sz[i]; k < nsz; k++)
                    q[k] = (u8)(tag[i] + k);
                p[i] = q;
                sz[i] = nsz;
            } else {
                free(p[i]);
                p[i] = 0;
            }
        } else {
            sz[i] = 1 + rnd() % 5000;
            tag[i] = (u8)rnd();
            p[i] = (u8*)malloc(sz[i]);
            if (!p[i]) {
                print("MALLOC TEST FAILED: malloc returned 0\n");
                return 1;
            }
            for (u64 k = 0; k < sz[i]; k++)
                p[i][k] = (u8)(tag[i] + k);
        }
    }
    for (int i = 0; i < SLOTS; i++)
        free(p[i]);
    u64 used = (u64)sbrk(0) - (u64)start;
    printf("malloc test OK: 3000 rounds, heap grew by %u KB\n", (unsigned)(used / 1024));
    return 0;
}
