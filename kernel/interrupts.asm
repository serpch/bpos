; ============================================
; BpOS — стабы прерываний (64 бита, long mode)
; Исключения CPU (0..31) -> isr_handler(vector, error)
; IRQ0 (таймер, вектор 32)  -> irq0_handler()
; IRQ1 (клавиатура, вектор 33) -> irq1_handler()
; IRQ12 (мышь PS/2, вектор 44) -> irq12_handler()
; Аргументы по SysV ABI: rdi, rsi. Перед call стек выравнивается на 16.
; ============================================

[BITS 64]

extern isr_handler
extern irq0_handler
extern irq1_handler
extern irq12_handler

section .text

; caller-saved регистры SysV (callee-saved сохранит сам C-код)
%macro PUSH_ALL 0
    push rax
    push rcx
    push rdx
    push rsi
    push rdi
    push r8
    push r9
    push r10
    push r11
%endmacro

%macro POP_ALL 0
    pop r11
    pop r10
    pop r9
    pop r8
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rax
%endmacro

; вызов C-функции с выравниванием стека на 16 байт
%macro CALL_ALIGNED 1
    push rbp
    mov rbp, rsp
    and rsp, -16
    call %1
    mov rsp, rbp
    pop rbp
%endmacro

; --- исключения без кода ошибки: кладём фиктивный 0 и номер вектора ---
%macro ISR_NOERR 1
global isr%1
isr%1:
    push 0                  ; фиктивный код ошибки
    push %1                 ; номер вектора
    jmp isr_common
%endmacro

; --- исключения с кодом ошибки: CPU уже положил его на стек ---
%macro ISR_ERR 1
global isr%1
isr%1:
    push %1                 ; номер вектора (код ошибки уже на стеке)
    jmp isr_common
%endmacro

; общий вход: на стеке [vector][error][rip][cs][rflags][rsp][ss]
isr_common:
    PUSH_ALL                ; 9 регистров = 72 байта
    mov rdi, [rsp + 72]     ; vector
    mov rsi, [rsp + 80]     ; error code
    CALL_ALIGNED isr_handler    ; void isr_handler(u64 vector, u64 error)
    POP_ALL
    add rsp, 16             ; убрать vector + error со стека
    iretq

; --- IRQ0: таймер PIT ---
global irq0_stub
irq0_stub:
    PUSH_ALL
    CALL_ALIGNED irq0_handler
    POP_ALL
    iretq

; --- IRQ1: клавиатура ---
global irq1_stub
irq1_stub:
    PUSH_ALL
    CALL_ALIGNED irq1_handler
    POP_ALL
    iretq

; --- IRQ12: мышь PS/2 ---
global irq12_stub
irq12_stub:
    PUSH_ALL
    CALL_ALIGNED irq12_handler
    POP_ALL
    iretq

ISR_NOERR 0     ; #DE  деление на ноль
ISR_NOERR 1     ; #DB  отладка
ISR_NOERR 2     ;      NMI
ISR_NOERR 3     ; #BP  точка останова
ISR_NOERR 4     ; #OF  переполнение
ISR_NOERR 5     ; #BR  выход за границы
ISR_NOERR 6     ; #UD  неверный opcode
ISR_NOERR 7     ; #NM  нет FPU
ISR_ERR   8     ; #DF  двойная ошибка (есть код ошибки)
ISR_NOERR 9
ISR_ERR   10    ; #TS
ISR_ERR   11    ; #NP
ISR_ERR   12    ; #SS
ISR_ERR   13    ; #GP  общая защита
ISR_ERR   14    ; #PF  страничная ошибка
ISR_NOERR 15
ISR_NOERR 16    ; #MF  ошибка FPU
ISR_ERR   17    ; #AC
ISR_NOERR 18    ; #MC
ISR_NOERR 19    ; #XF  SIMD
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31
