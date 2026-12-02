; ============================================
; BpOS — стабы прерываний (64 бита, long mode)
; Каждый стаб кладёт [err][vector] и прыгает в int_common, который
; сохраняет 15 регистров и вызывает
;     u64 int_dispatch(struct frame* f)
; Возвращённое значение — rsp кадра, с которого продолжать: тот же
; кадр (обычный возврат) или кадр другой задачи (переключение).
; Вектора: 0..31 исключения, 32 IRQ0 таймер, 33 IRQ1 клавиатура,
; 44 IRQ12 мышь, 0x80 системный вызов (доступен из ring 3).
;
; Раскладка кадра (от младших адресов): r15..r8, rbp, rdi, rsi, rdx,
; rcx, rbx, rax, vector, err, rip, cs, rflags, rsp, ss — 176 байт.
; CPU выравнивает стек на 16 перед прерыванием, 176 кратно 16,
; поэтому перед call стек выровнен.
; ============================================

[BITS 64]

extern int_dispatch

section .text

int_common:
    push rax
    push rbx
    push rcx
    push rdx
    push rsi
    push rdi
    push rbp
    push r8
    push r9
    push r10
    push r11
    push r12
    push r13
    push r14
    push r15
    mov rdi, rsp            ; struct frame*
    cld
    call int_dispatch
    mov rsp, rax            ; кадр, к которому возвращаемся
    pop r15
    pop r14
    pop r13
    pop r12
    pop r11
    pop r10
    pop r9
    pop r8
    pop rbp
    pop rdi
    pop rsi
    pop rdx
    pop rcx
    pop rbx
    pop rax
    add rsp, 16             ; vector + err
    iretq

; --- без кода ошибки: фиктивный 0 ---
%macro STUB_NOERR 2
global %1
%1:
    push 0
    push %2
    jmp int_common
%endmacro

; --- с кодом ошибки: CPU уже положил его ---
%macro STUB_ERR 2
global %1
%1:
    push %2
    jmp int_common
%endmacro

STUB_NOERR irq0_stub, 32        ; таймер PIT
STUB_NOERR irq1_stub, 33        ; клавиатура
STUB_NOERR irq12_stub, 44       ; мышь PS/2
STUB_NOERR irq5_stub, 37        ; IRQ 5, 9, 10, 11 — линии PCI (сетевая карта)
STUB_NOERR irq9_stub, 41
STUB_NOERR irq10_stub, 42
STUB_NOERR irq11_stub, 43
STUB_NOERR syscall_stub, 0x80   ; системный вызов

STUB_NOERR isr0, 0      ; #DE  деление на ноль
STUB_NOERR isr1, 1      ; #DB  отладка
STUB_NOERR isr2, 2      ;      NMI
STUB_NOERR isr3, 3      ; #BP  точка останова
STUB_NOERR isr4, 4      ; #OF  переполнение
STUB_NOERR isr5, 5      ; #BR  выход за границы
STUB_NOERR isr6, 6      ; #UD  неверный opcode
STUB_NOERR isr7, 7      ; #NM  нет FPU
STUB_ERR   isr8, 8      ; #DF  двойная ошибка
STUB_NOERR isr9, 9
STUB_ERR   isr10, 10    ; #TS
STUB_ERR   isr11, 11    ; #NP
STUB_ERR   isr12, 12    ; #SS
STUB_ERR   isr13, 13    ; #GP  общая защита
STUB_ERR   isr14, 14    ; #PF  страничная ошибка
STUB_NOERR isr15, 15
STUB_NOERR isr16, 16    ; #MF  ошибка FPU
STUB_ERR   isr17, 17    ; #AC
STUB_NOERR isr18, 18    ; #MC
STUB_NOERR isr19, 19    ; #XF  SIMD
STUB_NOERR isr20, 20
STUB_ERR   isr21, 21
STUB_NOERR isr22, 22
STUB_NOERR isr23, 23
STUB_NOERR isr24, 24
STUB_NOERR isr25, 25
STUB_NOERR isr26, 26
STUB_NOERR isr27, 27
STUB_NOERR isr28, 28
STUB_ERR   isr29, 29
STUB_ERR   isr30, 30
STUB_NOERR isr31, 31

; --- вход по инструкции syscall (программы Linux, v3.9) ---
; CPU: rcx = rip возврата, r11 = rflags, IF/DF/TF сброшены (FMASK), стек —
; ещё пользовательский. Берём стек ядра задачи (тот же, что tss.rsp0) и
; кладём кадр как у прерывания — дальше общий путь int_common и iretq.
extern syscall_kstack
extern syscall_user_rsp
global linux_syscall_entry
linux_syscall_entry:
    mov [rel syscall_user_rsp], rsp
    mov rsp, [rel syscall_kstack]
    push 0x1B                           ; ss — данные пользователя
    push qword [rel syscall_user_rsp]   ; rsp
    push r11                            ; rflags
    push 0x23                           ; cs — код пользователя
    push rcx                            ; rip
    push 0                              ; err
    push 0x81                           ; вектор «syscall Linux»
    jmp int_common
