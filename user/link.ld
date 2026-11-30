/* BpOS — скрипт линковки программ пользователя (ELF64, ring 3)
   Пространство пользователя начинается с 0x40000000 (PDPT[1], 1..2 ГБ). */
OUTPUT_FORMAT(elf64-x86-64)
ENTRY(_start)

SECTIONS
{
    . = 0x40000000;
    .text : {
        *(.text._start)     /* точка входа — первой */
        *(.text*)
    }
    .rodata : { *(.rodata*) }
    . = ALIGN(4096);
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }

    /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
