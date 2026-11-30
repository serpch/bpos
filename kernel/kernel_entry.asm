; ============================================
; BpOS — точка входа ядра: трамплин 32 -> 64 бита
; Собирается: nasm -f elf64 kernel_entry.asm
; Загрузчик оставляет нас в 32-битном защищённом режиме
; (плоская GDT, стек 0x90000) и прыгает на 0x7E00.
; Здесь: обнуляем .bss, проверяем поддержку long mode,
; строим таблицы страниц (identity-map 4 ГБ страницами по 2 МБ —
; нужно для framebuffer BGA на 0xFD000000),
; включаем PAE + LME + paging, грузим 64-битную GDT
; и дальним прыжком входим в long mode -> kmain().
; ============================================

global kstart
extern kmain
extern __bss_start
extern __bss_end

; --- таблицы страниц: в .bss, выровнены по 4 КБ ---
section .bss
align 4096
pml4:   resb 4096
pdpt:   resb 4096
pd:     resb 4096 * 4               ; 4 PD -> 4 ГБ

section .text.start
[BITS 32]
kstart:
    ; --- обнуление .bss (там же лежат таблицы страниц) ---
    mov edi, __bss_start
    mov ecx, __bss_end
    sub ecx, edi
    xor eax, eax
    rep stosb

    ; --- есть ли long mode? CPUID 0x80000001, EDX бит 29 ---
    mov eax, 0x80000000
    cpuid
    cmp eax, 0x80000001
    jb .no_long_mode
    mov eax, 0x80000001
    cpuid
    test edx, 1 << 29
    jz .no_long_mode

    ; --- PML4[0] -> PDPT, PDPT[0..3] -> 4 PD ---
    mov eax, pdpt
    or eax, 0x03                    ; P | RW
    mov [pml4], eax
    mov edi, pdpt
    mov eax, pd
    or eax, 0x03
    mov ecx, 4
.fill_pdpt:
    mov [edi], eax
    add eax, 4096
    add edi, 8
    loop .fill_pdpt

    ; --- 4 PD: 2048 записей по 2 МБ = identity-map 0..4 ГБ ---
    mov edi, pd
    mov eax, 0x83                   ; P | RW | PS (большая страница)
    mov ecx, 512 * 4
.fill_pd:
    mov [edi], eax
    mov dword [edi + 4], 0
    add eax, 0x200000
    add edi, 8
    loop .fill_pd

    ; --- CR4.PAE ---
    mov eax, cr4
    or eax, 1 << 5
    mov cr4, eax

    ; --- CR3 = PML4 ---
    mov eax, pml4
    mov cr3, eax

    ; --- EFER.LME (MSR 0xC0000080, бит 8) ---
    mov ecx, 0xC0000080
    rdmsr
    or eax, 1 << 8
    wrmsr

    ; --- CR0.PG: включаем страничную адресацию -> режим совместимости ---
    mov eax, cr0
    or eax, 1 << 31
    mov cr0, eax

    ; --- 64-битная GDT и дальний прыжок в long mode ---
    lgdt [gdt64_descriptor]
    jmp 0x08:long_entry

.no_long_mode:
    mov esi, msg_no_lm
    mov edi, 0xB8000
    mov ah, 0x4F                    ; белый на красном
.print:
    lodsb
    or al, al
    jz .hang32
    stosw
    jmp .print
.hang32:
    cli
    hlt
    jmp .hang32

msg_no_lm db "BpOS: CPU does not support long mode (x86_64)", 0

; ============================================
; GDT для long mode. Селекторы те же, что и в 32 битах:
; 0x08 — код (L=1), 0x10 — данные.
; ============================================
align 8
gdt64:
    dq 0                            ; нулевой дескриптор
    dq 0x00AF9A000000FFFF           ; 0x08: код, P=1 DPL=0, L=1, D=0, G=1
    dq 0x00CF92000000FFFF           ; 0x10: данные, P=1 DPL=0, RW
gdt64_end:

gdt64_descriptor:
    dw gdt64_end - gdt64 - 1
    dq gdt64                        ; в 32 битах lgdt читает 4 байта базы

; ============================================
; 64-битный код
; ============================================
[BITS 64]
long_entry:
    mov ax, 0x10
    mov ds, ax
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov rsp, 0x90000                ; стек выровнен на 16 байт

    call kmain

.hang:
    hlt
    jmp .hang
