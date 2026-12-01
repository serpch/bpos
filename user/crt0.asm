; ============================================
; BpOS — точка входа программы пользователя (ring 3)
; Ядро прыгает на _start со стеком USER_STACK_TOP (выровнен на 16).
; После main() процесс завершается системным вызовом exit(код).
; ============================================

[BITS 64]

global _start
global __sigreturn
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

; сюда возвращается обработчик сигнала (адрес кладёт ядро): rsp указывает на
; сохранённый кадр прерванного кода, sigreturn (46) восстанавливает его
__sigreturn:
    mov eax, 46
    int 0x80
    jmp _start.hang
