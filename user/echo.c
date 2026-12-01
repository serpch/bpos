// echo ТЕКСТ... — аргументы через пробел и перевод строки (удобно с > и |)
#include "libbp.h"

int main(int argc, char** argv) {
    for (int i = 1; i < argc; i++) {
        print(argv[i]);
        if (i + 1 < argc)
            print(" ");
    }
    print("\n");
    return 0;
}
