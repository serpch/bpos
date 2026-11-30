# BpOS

Минимальная учебная операционная система для x86_64 (long mode) с графической
оболочкой (окна, мышь, терминал).

![Графическая оболочка BpOS](docs/screen-gui.png)

## Структура

```
os/
├── boot/
│   └── boot.asm           # загрузочный сектор (stage 1): грузит ядро с диска
│                          # (int 13h AH=42h, LBA), копирует шрифт 8x16 из VGA BIOS в 0x1000,
│                          # открывает A20, настраивает GDT и включает
│                          # защищённый режим (32 бита)
├── kernel/
│   ├── kernel_entry.asm   # трамплин 32->64: обнуляет .bss, проверяет CPUID, строит таблицы
│   │                      # страниц (identity 4 ГБ, 2 МБ), PAE+LME+PG, GDT64 -> kmain()
│   ├── interrupts.asm     # 64-битные стабы прерываний (iretq): исключения CPU 0..31,
│   │                      # IRQ0, IRQ1, IRQ12
│   ├── kernel.c           # kmain(): инициализация, главный цикл событий
│   ├── event.c / event.h  # очередь событий (клавиатура, мышь) из IRQ в главный цикл
│   ├── idt.c              # IDT (256 векторов), ремаппинг PIC, обработчик исключений
│   ├── pit.c / pit.h      # таймер PIT (IRQ0, 100 Гц): счётчик тиков, pit_sleep_ms
│   ├── keyboard.c         # IRQ1: скан-коды set 1 -> ASCII, Shift, событие EV_KEY
│   ├── mouse.c            # IRQ12: мышь PS/2 (AUX 8042), пакеты 3 байта -> EV_MOUSE
│   ├── pci.c / pci.h      # чтение конфигурации PCI (0xCF8/0xCFC), поиск BAR0
│   ├── gfx.c / gfx.h      # Bochs/QEMU BGA 800x600x32, back buffer, прямоугольники,
│   │                      # текст шрифтом BIOS, курсор мыши
│   ├── gui.c / gui.h      # графическая оболочка: рабочий стол, панель, иконки,
│   │                      # окна «Терминал» и «Файлы», перетаскивание, z-порядок
│   ├── shell.c / shell.h  # шелл: help/clear/echo/version/mem/memtest/ls/df/cat/touch/write/rm/
│   │                      # uptime/sleep/gui/exit/reboot/halt
│   ├── mem.c / mem.h      # менеджер памяти: bitmap-аллокатор страниц (1..16 МБ), kmalloc/kfree
│   ├── ata.c / ata.h      # драйвер ATA (PIO-режим, LBA28, чтение и запись секторов + flush cache)
│   ├── fs.c / fs.h        # файловая система BFS (read-write): суперблок + директория на LBA 128,
│   │                      # место для данных — first-fit в свободных промежутках, df
│   ├── vga.c / vga.h      # консоль 80x25: теневой буфер, цвета, скроллинг; в GUI её рисует
│   │                      # окно «Терминал»; возврат в режим 03h после графики
│   ├── io.h               # inb/outb/inw/outw/inl/outl/io_wait (порты ввода-вывода)
│   ├── util.h             # str_eq / str_starts (libc нет)
│   ├── types.h            # u8/u16/u32/u64, uptr
│   └── link.ld            # скрипт линковки (elf64): плоский образ по адресу 0x7E00
├── fsroot/                # файлы, попадающие в FS (README.TXT, HELLO.TXT)
├── tools/                 # mkfs.py, elfinfo.py, ppm2png.py; nasm/ и zig/ — локально, в .gitignore
├── docs/                  # скриншоты
└── build/                 # результат сборки (в .gitignore)
```

## Сборка (Windows, tools/nasm + tools/zig)

```bash
bash build.sh        # из корня os/ -> build/bpos.img
```

Вручную:

```bash
tools/nasm/nasm.exe -f bin boot/boot.asm -o build/boot.bin
tools/nasm/nasm.exe -f elf64 kernel/kernel_entry.asm -o build/kernel_entry.o
tools/nasm/nasm.exe -f elf64 kernel/interrupts.asm -o build/interrupts.o
tools/zig/zig.exe cc -target x86_64-freestanding-none -mno-red-zone -mcmodel=small \
    -fno-pic -mno-sse -mno-sse2 -mno-mmx \
    -ffreestanding -O2 -c kernel/{vga,idt,pit,event,pci,gfx,mouse,gui,keyboard,mem,ata,fs,shell,kernel}.c ...
tools/zig/zig.exe cc ... -nostdlib -T kernel/link.ld \
    -Wl,--no-gc-sections -Wl,-e,kstart build/*.o -o build/kernel.elf
tools/zig/zig.exe objcopy -O binary build/kernel.elf build/kernel.bin
truncate -s 65024 build/kernel.bin    # 127 секторов (LBA 1..127), больше загрузчик не читает
wsl -e python3 tools/mkfs.py fsroot build/fs.bin
cat build/boot.bin build/kernel.bin > build/bpos.img
truncate -s 65536 build/bpos.img      # pad до LBA 128
cat build/fs.bin >> build/bpos.img
```

Раскладка диска: LBA 0 — бутсектор, LBA 1..127 — ядро (до 63.5 КБ, загрузчик читает
его одним вызовом INT 13h AH=42h), LBA 128 — суперблок BFS, 129..134 — директория,
135+ — данные; вся FS — 2048 секторов (1 МБ), образ ~1.06 МБ.
`build.sh` печатает размер ядра и падает с ошибкой, если оно перерастёт 127 секторов.
`tools/mkfs.py fsroot out.bin [total_sectors]` — размер FS можно задать (для тестов).

## Запуск

QEMU:

```bash
"/c/Program Files/qemu/qemu-system-x86_64.exe" -drive format=raw,file=build/bpos.img
```

Видеокарта по умолчанию в QEMU — `-vga std`, в ней есть Bochs BGA, нужный для `gui`.

## Графическая оболочка

В шелле наберите `gui`:

- рабочий стол 800x600 с панелью (версия, часы uptime) и иконками «Terminal» и «Files»;
- окно **Terminal** — тот же шелл, клавиатура идёт в него, когда окно активно;
- окно **Files** — список файлов BFS, обновляется после `write`/`touch`/`rm`;
- клик по окну поднимает его, за заголовок окно можно перетащить, [x] закрывает;
  иконка на рабочем столе открывает закрытое окно снова;
- закрыть терминал или набрать `exit` — возврат в текстовый режим со всей историей.

Как устроено: драйверы клавиатуры (IRQ1) и мыши (IRQ12) кладут события в очередь,
главный цикл `kmain()` отдаёт их шеллу или `gui.c`. Графика — Bochs/QEMU BGA
(порты 0x1CE/0x1CF), framebuffer берётся из BAR0 PCI-устройства 1234:1111.
Кадр рисуется в back buffer в куче и копируется на экран только при изменениях.
Консоль хранится в теневом буфере `vga.c`, поэтому шелл и ФС не знают, в каком
режиме экран. Работает в QEMU, Bochs и VirtualBox; на реальном железе нет.

## Дорожная карта

- [x] Boot sector: вывод строки через BIOS
- [x] Загрузка ядра с диска (int 13h, с v1.2 — по LBA, AH=42h)
- [x] Переход в защищённый режим (GDT, A20, 32 бита)
- [x] Вывод текста напрямую в видеопамять VGA
- [x] Ядро на C (zig cc, freestanding)
- [x] IDT + исключения CPU (0..31) + ремаппинг PIC
- [x] Драйвер клавиатуры (IRQ1, эхо ввода, Shift)
- [x] Простейший шелл (help/clear/echo/version/reboot/halt)
- [x] Менеджер памяти (bitmap-страницы, kmalloc/kfree, mem/memtest)
- [x] Драйвер диска (ATA PIO) + файловая система BFS (ls/cat)
- [x] Запись на диск (touch/write/rm, переживает reboot)
- [x] BFS: размер в суперблоке, first-fit вместо дописывания в конец, `df`, `disk full`
- [x] Таймер PIT (IRQ0, 100 Гц), команды uptime и sleep
- [x] Длинный режим (x86_64): трамплин в ядре, paging, 64-битные IDT/стабы
- [x] Графическая оболочка: BGA 800x600, мышь PS/2, окна, терминал, файлы

## Режимы CPU при загрузке

1. BIOS → `boot.asm` (16 бит): читает ядро через int 13h AH=42h, включает A20, GDT, PE.
2. `kernel_entry.asm` (32 бита): `.bss`, CPUID, таблицы страниц, PAE + EFER.LME + PG,
   GDT64, `jmp 0x08:long_entry`.
3. `long_entry` (64 бита): сегменты, `rsp = 0x90000`, `kmain()`.

Отладка перехода: добавить к команде QEMU `-no-reboot -d int,cpu_reset`
(лог прерываний и сбросов CPU).
