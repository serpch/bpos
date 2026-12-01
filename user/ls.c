// ls [-l] [ПУТЬ...] — содержимое каталогов (каталоги — с '/'), -l — размер и время изменения
#include "libbp.h"

static int list(const char* path, int longf, int many) {
    stat_t st;
    int rc = stat(path, &st);
    if (rc < 0) {
        printf("ls: %s: %s\n", path, strerror(rc));
        return 1;
    }
    if (!st.is_dir) {
        char when[20];
        format_date(st.mtime, when);
        when[16] = 0;                   // без секунд
        if (longf)
            printf("%8u  %s  %s\n", st.size, when, path);
        else
            printf("%s\n", path);
        return 0;
    }
    if (many)
        printf("%s:\n", path);
    dirent de;
    int it = 0, col = 0, n = 0;
    while ((it = readdir(path, it, &de)) > 0) {
        n++;
        if (longf) {
            char when[20];
            format_date(de.mtime, when);
            when[16] = 0;
            if (de.is_dir)
                printf("   <dir>  %s  %s/\n", when, de.name);
            else
                printf("%8u  %s  %s\n", de.size, when, de.name);
        } else {
            char name[40];
            strcpy(name, de.name);
            if (de.is_dir) {
                u64 l = strlen(name);
                name[l] = '/';
                name[l + 1] = 0;
            }
            printf("%-16s", name);
            if (++col == 5) {
                print("\n");
                col = 0;
            }
        }
    }
    if (!longf && col)
        print("\n");
    if (n == 0)
        print("(empty)\n");
    return 0;
}

int main(int argc, char** argv) {
    int longf = 0, first = 1;
    if (argc > 1 && strcmp(argv[1], "-l") == 0) {
        longf = 1;
        first = 2;
    }
    if (first >= argc)
        return list(".", longf, 0);
    int rc = 0;
    for (int i = first; i < argc; i++)
        rc |= list(argv[i], longf, argc - first > 1);
    return rc;
}
