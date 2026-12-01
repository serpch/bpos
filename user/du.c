// du [-s] [ПУТЬ] — место, занятое каталогами (рекурсивно), в КБ по блокам 4 КБ;
// -s — только итог
#include "libbp.h"

static int summary = 0;

static u32 blocks_kb(u32 size) {
    return (size + 4095) / 4096 * 4;
}

// размер дерева path в КБ; печатает каждый каталог (без -s)
static u32 walk(const char* path, int depth) {
    dirent de;
    int it = 0;
    u32 total = 0;
    while ((it = readdir(path, it, &de)) > 0) {
        char sub[160];
        snprintf(sub, sizeof(sub), "%s%s%s", path, path[strlen(path) - 1] == '/' ? "" : "/", de.name);
        if (de.is_dir) {
            if (depth < 16)
                total += walk(sub, depth + 1);
        } else {
            total += blocks_kb(de.size);
        }
    }
    if (!summary || depth == 0)
        printf("%8u  %s\n", total, path);
    return total;
}

int main(int argc, char** argv) {
    const char* path = ".";
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-s"))
            summary = 1;
        else
            path = argv[i];
    }
    stat_t st;
    if (stat(path, &st) != 0) {
        fdprintf(STDERR, "du: %s: no such file or directory\n", path);
        return 1;
    }
    if (!st.is_dir) {
        printf("%8u  %s\n", blocks_kb(st.size), path);
        return 0;
    }
    walk(path, 0);
    return 0;
}
