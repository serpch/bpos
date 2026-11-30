// HELLO.ELF — первая программа BpOS: печатает приветствие и свой pid
#include "libbp.h"

int main(void) {
    print("Hello from user space! I am pid ");
    print_num((u64)getpid());
    print(", running in ring 3.\n");
    return 0;
}
