// more ФАЙЛ — постраничный просмотр: пробел — страница, Enter — строка, q — выход
#include "libbp.h"

#define PAGE 23

int main(int argc, char** argv) {
    if (argc < 2) {
        print("usage: more <file>\n");
        return 1;
    }
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) {
        printf("more: %s: %s\n", argv[1], strerror(fd));
        return 1;
    }
    reader r;
    reader_init(&r, fd);
    char line[512];
    int shown = 0, budget = PAGE;
    while (reader_line(&r, line, sizeof(line)) >= 0) {
        if (budget == 0) {
            set_color(BLACK, WHITE, 0);
            print("--More-- (space: page, enter: line, q: quit)");
            reset_color();
            int k = getkey();
            print("\r\x1b[K");
            if (k == 'q' || k < 0)
                break;
            budget = (k == KEY_ENTER) ? 1 : PAGE;
        }
        printf("%s\n", line);
        shown++;
        budget--;
    }
    close(fd);
    return 0;
}
