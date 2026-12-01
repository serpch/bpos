// shmdemo — общая память через mmap.
//   shmdemo          — MAP_SHARED|MAP_ANON + fork: родитель и ребёнок по 1000 раз
//                      прибавляют каждый свой счётчик в общей странице; родитель
//                      видит оба, итог 2000. Для сравнения — MAP_PRIVATE: ребёнок
//                      пишет в свою копию, родитель изменений не видит.
//   shmdemo -f ФАЙЛ  — MAP_SHARED файла: строка пишется прямо в память
//                      отображения и попадает в файл (cat покажет)
//   shmdemo -w       — запись в отображение PROT_READ: процесс убит (#PF), ОС жива
#include "libbp.h"

static int file_mode(const char* name) {
    int fd = open(name, O_RDWR | O_CREAT);
    if (fd < 0) {
        fdprintf(STDERR, "shmdemo: %s: %s\n", name, strerror(fd));
        return 1;
    }
    stat_t st;
    stat(name, &st);
    if (st.size < 64) {                 // файлу нужен размер: mmap не растит файл
        char pad[64];
        memset(pad, '.', sizeof(pad));
        pad[63] = '\n';
        write(fd, pad, sizeof(pad) - st.size);
    }
    char* p = (char*)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        fdprintf(STDERR, "shmdemo: mmap failed\n");
        return 1;
    }
    const char* msg = "written through mmap";
    memcpy(p, msg, strlen(msg));
    munmap(p, 4096);                    // изменённая страница уходит в файл
    printf("shmdemo: wrote \"%s\" into %s via memory\n", msg, name);
    return 0;
}

int main(int argc, char** argv) {
    if (argc > 2 && !strcmp(argv[1], "-f"))
        return file_mode(argv[2]);
    if (argc > 1 && !strcmp(argv[1], "-w")) {   // запись в PROT_READ: процесс убит
        volatile u8* ro = (volatile u8*)mmap(0, 4096, PROT_READ, MAP_PRIVATE | MAP_ANON, -1, 0);
        printf("read-only page reads %u; now writing...\n", ro[0]);
        ro[0] = 1;
        printf("still alive?!\n");
        return 1;
    }

    volatile u32* shared = (volatile u32*)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    volatile u32* priv = (volatile u32*)mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (shared == MAP_FAILED || priv == MAP_FAILED) {
        fdprintf(STDERR, "shmdemo: mmap failed\n");
        return 1;
    }
    shared[0] = shared[1] = 0;
    priv[0] = 0;
    int pid = fork();
    if (pid == 0) {
        for (int i = 0; i < 1000; i++) {
            shared[1]++;
            if (i % 100 == 0)
                yield();
        }
        priv[0] = 777;                  // своя копия — родитель не увидит
        exit(0);
    }
    for (int i = 0; i < 1000; i++) {
        shared[0]++;
        if (i % 100 == 0)
            yield();
    }
    int st;
    wait(pid, &st, 0);
    u32 total = shared[0] + shared[1];
    printf("shared page: parent %u + child %u = %u %s\n", shared[0], shared[1], total,
           total == 2000 ? "PASS" : "FAIL");
    printf("private page after child wrote 777: parent sees %u %s\n", priv[0],
           priv[0] == 0 ? "PASS" : "FAIL");
    return total == 2000 && priv[0] == 0 ? 0 : 1;
}
