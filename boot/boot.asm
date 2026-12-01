; ============================================
; BpOS — загрузочный сектор (stage 1)
; Собирается: nasm -f bin boot.asm -o boot.bin
; BIOS грузит нас по адресу 0x7C00 в реальном режиме.
; Грузим ядро с диска, открываем A20, включаем
; защищённый режим (32 бита) и прыгаем в ядро
; (в long mode ядро переходит само, см. kernel_entry.asm).
; ============================================

[BITS 16]
[ORG 0x7C00]

CHUNK           equ 64              ; секторов за один вызов INT 13h (32 КБ)
KERNEL_ADDR     equ 0x7E00          ; куда грузить ядро (сразу после бутсектора)
FONT_ADDR       equ 0x1000          ; копия шрифта 8x16 из VGA BIOS (4 КБ)
E820_COUNT      equ 0x500           ; число записей карты памяти (u16)
E820_BUF        equ 0x504           ; записи E820 по 24 байта, не больше 32

start:
    cli
    xor ax, ax
    mov ds, ax
    mov es, ax
    mov ss, ax
    mov sp, 0x7C00                  ; стек растёт вниз от загрузчика
    sti

    mov [boot_drive], dl            ; BIOS кладёт номер диска в DL

    mov si, msg_boot
    call print

    ; --- есть ли расширения INT 13h (чтение по LBA)? ---
    mov ah, 0x41
    mov bx, 0x55AA
    mov dl, [boot_drive]
    int 0x13
    jc disk_error
    cmp bx, 0xAA55
    jne disk_error

    ; --- загрузка ядра: INT 13h AH=42h порциями по 64 сектора (32 КБ) ---
    ; сколько секторов читать, вписывает build.sh в kernel_sectors (смещение 508);
    ; порция i -> сегмент 0x07E0 + i*0x800, LBA 1 + i*64
    mov cx, [kernel_sectors]
.next_chunk:
    jcxz .loaded
    mov ax, CHUNK
    cmp cx, ax
    jae .full
    mov ax, cx                      ; последняя порция — остаток
.full:
    mov [dap_count], ax
    push cx
    push ax
    mov si, dap
    mov ah, 0x42
    mov dl, [boot_drive]
    int 0x13
    pop ax
    pop cx
    jc disk_error
    sub cx, ax
    add word [dap_seg], CHUNK * 512 / 16
    add dword [dap_lba], CHUNK
    jmp .next_chunk
.loaded:

    mov si, msg_ok
    call print

    ; --- шрифт 8x16 из VGA BIOS -> 0000:1000 (для графической оболочки) ---
    ; int 10h AX=1130h BH=06h: ES:BP = таблица 256 символов по 16 байт
    push ds
    mov ax, 0x1130
    mov bh, 0x06
    int 0x10
    push es
    pop ds
    mov si, bp
    xor ax, ax
    mov es, ax
    mov di, FONT_ADDR
    mov cx, 256 * 16
    cld
    rep movsb
    pop ds

    ; --- карта памяти BIOS: INT 15h EAX=E820h, записи по 24 байта ---
    ; [base u64][length u64][type u32][attr u32] -> 0000:0504, число записей (u16) -> 0000:0500
    xor ax, ax
    mov es, ax
    mov di, E820_BUF
    xor ebx, ebx                    ; продолжение = 0: первая запись
    mov [E820_COUNT], bx
.e820:
    mov eax, 0xE820
    mov edx, 0x534D4150             ; 'SMAP'
    mov ecx, 24
    mov dword [es:di + 20], 1       ; attr по умолчанию — «запись действительна»
    int 0x15
    jc .e820_done                   ; не поддерживается или конец
    cmp eax, 0x534D4150
    jne .e820_done
    add di, 24
    inc word [E820_COUNT]
    cmp word [E820_COUNT], 32
    jae .e820_done
    test ebx, ebx                   ; 0 — это была последняя
    jnz .e820
.e820_done:

    ; --- открываем линию A20 (быстрый метод, порт 0x92) ---
    in al, 0x92
    or al, 00000010b                ; бит 1 = A20 enable
    and al, 11111110b               ; бит 0 = reset, его трогать нельзя
    out 0x92, al

    ; --- переход в защищённый режим ---
    cli                             ; прерывания нам больше не нужны
    lgdt [gdt_descriptor]           ; загружаем GDT
    mov eax, cr0
    or eax, 1                       ; бит PE (Protection Enable)
    mov cr0, eax
    jmp CODE_SEG:init_pm            ; дальний прыжок сбрасывает конвейер
                                    ; и загружает CS селектором кода

disk_error:
    mov si, msg_disk_err
    call print

.hang16:
    hlt
    jmp .hang16

; --- print: вывод ASCIIZ-строки через BIOS teletype (int 10h) ---
; ввод: SI = указатель на строку
print:
    lodsb
    or al, al
    jz .done
    mov ah, 0x0E
    int 0x10
    jmp print
.done:
    ret

boot_drive  db 0

; Disk Address Packet для INT 13h AH=42h
align 4
dap:
    db 0x10                         ; размер пакета
    db 0
dap_count:
    dw CHUNK                        ; сколько секторов
    dw 0x0000                       ; смещение буфера
dap_seg:
    dw KERNEL_ADDR >> 4             ; сегмент буфера (0x07E0 -> 0x7E00)
dap_lba:
    dq 1                            ; стартовый LBA (0 — это мы)

msg_boot     db "BpOS v3.6: bootloader started", 13, 10, 0
msg_ok       db "Kernel loaded, entering protected mode...", 13, 10, 0
msg_disk_err db "DISK READ ERROR!", 13, 10, 0

; ============================================
; GDT — таблица дескрипторов сегментов.
; Плоская модель: код и данные покрывают все 4 ГБ с базой 0.
; ============================================
gdt_start:
    dq 0                            ; обязательный нулевой дескриптор
gdt_code:                           ; сегмент кода: base=0, limit=4GB, exec/read
    dw 0xFFFF                       ; limit[15:0]
    dw 0x0000                       ; base[15:0]
    db 0x00                         ; base[23:16]
    db 10011010b                    ; P=1, DPL=0, S=1, type=1010 (code, readable)
    db 11001111b                    ; G=1, D/B=1, limit[19:16]=1111
    db 0x00                         ; base[31:24]
gdt_data:                           ; сегмент данных: base=0, limit=4GB, read/write
    dw 0xFFFF
    dw 0x0000
    db 0x00
    db 10010010b                    ; P=1, DPL=0, S=1, type=0010 (data, writable)
    db 11001111b
    db 0x00
gdt_end:

gdt_descriptor:
    dw gdt_end - gdt_start - 1      ; размер таблицы минус 1
    dd gdt_start                    ; линейный адрес таблицы

CODE_SEG equ gdt_code - gdt_start   ; 0x08
DATA_SEG equ gdt_data - gdt_start   ; 0x10

; ============================================
; Точка входа в 32-битном режиме (ещё внутри бутсектора)
; ============================================
[BITS 32]
init_pm:
    mov ax, DATA_SEG                ; перезагружаем сегментные регистры
    mov ds, ax                      ; селектором данных
    mov es, ax
    mov fs, ax
    mov gs, ax
    mov ss, ax
    mov esp, 0x90000                ; новый стек подальше от кода
    jmp KERNEL_ADDR                 ; передаём управление 32-битному ядру

times 508 - ($ - $$) db 0           ; добить нулями до 508 байт
kernel_sectors dw 0                 ; размер ядра в секторах (вписывает build.sh)
dw 0xAA55                           ; сигнатура загрузочного сектора
