/* BpOS — скрипт линковки ядра (x86_64): плоский образ по адресу 0x7E00 */
OUTPUT_FORMAT(elf64-x86-64)
ENTRY(kstart)

SECTIONS
{
    . = 0x7E00;

    .text : {
        *(.text.start)      /* точка входа — строго первой */
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    .data : { *(.data*) }

    . = ALIGN(4096);           /* таблицы страниц в .bss — по границе 4 КБ */
    __bss_start = .;
    .bss : { *(.bss*) *(COMMON) }
    __bss_end = .;
    ASSERT(__bss_end <= 0x80000, "kernel + bss overlaps the kernel stack (must end below 0x80000)")

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
