; ============================================
; BpOS — точка входа программы пользователя (ring 3)
; Ядро прыгает на _start со стеком USER_STACK_TOP (выровнен на 16).
; После main() процесс завершается системным вызовом exit(код).
; ============================================

[BITS 64]

global _start
extern main

section .text._start
_start:
    xor rbp, rbp            ; конец цепочки кадров
    call main
    mov rdi, rax            ; код возврата main -> exit
    xor eax, eax            ; SYS_EXIT = 0
    int 0x80
.hang:
    jmp .hang               ; сюда не попадаем
