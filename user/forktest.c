// forktest — проверка fork, копирования при записи и exec.
//   1. fork + wait: код ребёнка доходит до родителя
//   2. COW: 64 МБ кучи, fork — свободных страниц меньше на единицы, а не на 64 МБ;
//      ребёнок меняет одну страницу — копируется одна, данные родителя прежние
//   3. read в общую после fork страницу: ядро делает копию до записи
//   4. exec в ребёнке (/BIN/ECHO.ELF)
//   5. 50 fork подряд — память возвращается
#include "libbp.h"

static u32 free_pages(void) {
    u32 m[5];
    sysinfo(SI_MEM, 0, m, sizeof(m));
    return m[1];
}

static int bad = 0;

static void check(const char* what, int ok) {
    printf("%-44s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok)
        bad++;
}

int main(void) {
    // 1
    int pid = fork();
    if (pid == 0)
        exit(42);
    int st = 0;
    wait(pid, &st, 0);
    check("fork + wait, child exit code 42", pid > 0 && st == 42);

    // 2
    u32 mb = 64;
    u8* heap = (u8*)malloc(mb * 1024 * 1024);
    for (u32 k = 0; k < mb * 1024 * 1024; k += 4096)
        heap[k] = (u8)(k >> 12);
    u32 before = free_pages();
    int p[2];
    pipe(p);
    pid = fork();
    if (pid == 0) {
        close(p[0]);
        u32 after_fork = free_pages();
        heap[4096 * 10] = 0xEE;         // одна запись — одна копия
        u32 after_write = free_pages();
        u32 r[2] = { after_fork, after_write };
        write(p[1], r, sizeof(r));
        exit(heap[4096 * 10] == 0xEE ? 0 : 1);
    }
    close(p[1]);
    u32 r[2] = { 0, 0 };
    read(p[0], r, sizeof(r));
    close(p[0]);
    wait(pid, &st, 0);
    printf("  free pages: before fork %u, after fork %u (-%u), after child wrote 1 page %u (-%u)\n",
           before, r[0], before - r[0], r[1], r[0] - r[1]);
    check("fork of 64 MB copies only page tables", before - r[0] < 200);
    check("child's write copied one page", r[0] - r[1] >= 1 && r[0] - r[1] <= 2);
    check("parent's data unchanged after child wrote", heap[4096 * 10] == 10 && st == 0);

    // 3: ядро пишет (read) в страницу, общую после fork
    char* buf = (char*)malloc(8192);
    strcpy(buf, "parent data");
    pipe(p);
    pid = fork();
    if (pid == 0) {
        close(p[1]);
        long n = read(p[0], buf, 100);  // ядро копирует страницу до записи
        exit(n > 0 && !strcmp(buf, "from pipe") ? 0 : 1);
    }
    close(p[0]);
    write(p[1], "from pipe", 10);
    close(p[1]);
    wait(pid, &st, 0);
    check("read into COW page: child sees new data", st == 0);
    check("read into COW page: parent keeps old data", !strcmp(buf, "parent data"));

    // 4
    pid = fork();
    if (pid == 0) {
        char* av[3] = { "echo", "  exec: hello from /BIN/ECHO.ELF", 0 };
        exec("/BIN/ECHO.ELF", av);
        exit(99);                       // сюда — только если exec не удался
    }
    wait(pid, &st, 0);
    check("exec /BIN/ECHO.ELF in child", st == 0);
    pid = fork();
    if (pid == 0) {
        char* av[2] = { "nope", 0 };
        int rc = exec("/BIN/NOPE.ELF", av);
        exit(rc < 0 ? 7 : 8);
    }
    wait(pid, &st, 0);
    check("exec of missing file returns error", st == 7);

    // 5
    free(heap);
    u32 f0 = free_pages();
    for (int i = 0; i < 50; i++) {
        pid = fork();
        if (pid == 0)
            exit(i);
        wait(pid, &st, 0);
    }
    u32 f1 = free_pages();
    printf("  free pages before 50 forks %u, after %u\n", f0, f1);
    check("50 x fork + wait: no leak", f0 == f1);
    printf("%s\n", bad ? "forktest: FAILED" : "forktest: all PASS");
    return bad;
}
