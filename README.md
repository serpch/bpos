# BpOS

Минимальная учебная операционная система для x86_64 (long mode): вытесняющая
многозадачность, процессы в ring 3 со своими адресными пространствами, программы
на C, загружаемые с диска, и графическая оболочка, где программы открывают свои окна.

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
│   ├── interrupts.asm     # стабы прерываний -> общий int_common (кадр 15 регистров)
│   │                      # -> int_dispatch; исключения 0..31, IRQ0/1/12, int 0x80
│   ├── kernel.c           # kmain(): инициализация, главный цикл задачи 0 (шелл + GUI)
│   ├── event.c / event.h  # очередь событий (клавиатура, мышь) из IRQ в главный цикл
│   ├── idt.c              # IDT, ремаппинг PIC, int_dispatch, исключения (ring 3 -> kill)
│   ├── frame.h            # struct frame — кадр прерывания (он же сохранённая задача)
│   ├── gdt.c / gdt.h      # GDT с сегментами ring 3 и TSS (rsp0 — стек ядра задачи)
│   ├── task.c / task.h    # задачи, round-robin планировщик по IRQ0, sleep/exit/kill/ps
│   ├── vmm.c / vmm.h      # адресные пространства: свой PML4/PDPT, 1..2 ГБ — ring 3
│   ├── syscall.c          # системные вызовы int 0x80 (12 штук, таблица ниже)
│   ├── file.c / file.h    # дескрипторы файлов процессов: буфер ядра, запись на диск при close
│   ├── keys.h             # коды клавиш: Ctrl+буква = 1..26, стрелки/Home/End/Del = 0x80+
│   ├── elf.c              # загрузчик ELF64 из BFS -> новый процесс, argv на стеке, начало кучи
│   ├── pit.c / pit.h      # таймер PIT (IRQ0, 100 Гц): счётчик тиков, pit_sleep_ms
│   ├── keyboard.c         # IRQ1: скан-коды set 1 -> ASCII, Shift, событие EV_KEY
│   ├── mouse.c            # IRQ12: мышь PS/2 (AUX 8042), пакеты 3 байта -> EV_MOUSE
│   ├── pci.c / pci.h      # чтение конфигурации PCI (0xCF8/0xCFC), поиск BAR0
│   ├── gfx.c / gfx.h      # Bochs/QEMU BGA 800x600x32, back buffer, прямоугольники,
│   │                      # текст шрифтом BIOS, курсор мыши
│   ├── gui.c / gui.h      # графическая оболочка: рабочий стол, панель, иконки, окна
│   │                      # «Терминал», «Файлы» и окна программ; z-порядок, фокус, мышь
│   ├── appwin.c / appwin.h # окна программ: общий буфер пикселей, очереди событий
│   ├── shell.c / shell.h  # шелл: help/clear/echo/version/mem/memtest/ls/df/cat/touch/write/rm/
│   │                      # uptime/sleep/run/ps/kill/gui/exit/reboot/halt;
│   │                      # процесс переднего плана, буфер ввода, Ctrl+C
│   ├── mem.c / mem.h      # менеджер памяти: bitmap-аллокатор страниц (1..16 МБ), kmalloc/kfree
│   ├── ata.c / ata.h      # драйвер ATA (PIO-режим, LBA28, чтение и запись секторов + flush cache)
│   ├── fs.c / fs.h        # файловая система BFS (read-write): суперблок + директория на LBA 128,
│   │                      # место для данных — first-fit в свободных промежутках, df
│   ├── vga.c / vga.h      # консоль 80x25: теневой буфер, цвета, скроллинг, ANSI-escape,
│   │                      # аппаратный курсор; в GUI её рисует
│   │                      # окно «Терминал»; возврат в режим 03h после графики
│   ├── io.h               # inb/outb/inw/outw/inl/outl/io_wait (порты ввода-вывода)
│   ├── util.h             # str_eq / str_starts (libc нет)
│   ├── types.h            # u8/u16/u32/u64, uptr
│   └── link.ld            # скрипт линковки (elf64): плоский образ по адресу 0x7E00
├── user/                  # программы ring 3: crt0.asm, libbp (вызовы, строки, malloc, printf,
│                          # клавиши, ANSI), link.ld; hello, counter, spin, crash, cat, wc,
│                          # edit (редактор), snake (игра), malloct (тест кучи);
│                          # gui.c/gui.h — libgui (окна, рисование, текст), оконные
│                          # clock, paint, life, calc -> *.ELF
├── fsroot/                # файлы, попадающие в FS (README.TXT, HELLO.TXT) + собранные *.ELF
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
    -ffreestanding -O2 -c kernel/*.c ...
tools/zig/zig.exe cc ... -nostdlib -T kernel/link.ld \
    -Wl,--no-gc-sections -Wl,-e,kstart build/*.o -o build/kernel.elf
tools/zig/zig.exe objcopy -O binary build/kernel.elf build/kernel.bin
truncate -s 65024 build/kernel.bin    # 127 секторов (LBA 1..127), больше загрузчик не читает
# программы: user/*.c + crt0 + libbp -> build/user/NAME.ELF (линковка user/link.ld)
# build/fsroot = fsroot/ + build/user/*.ELF
wsl -e python3 tools/mkfs.py build/fsroot build/fs.bin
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

## Окна для программ

```
> gui
> run CLOCK.ELF          # стрелочные часы
> run LIFE.ELF           # «Жизнь» Конвея: пробел пауза, клик клетка, r/g/c
> run CALC.ELF           # калькулятор: мышью или с клавиатуры
> run PAINT.ELF          # рисовалка: палитра, кисть 1-3, c очистить, s сохранить
```

- **Общий буфер пикселей.** `win_create` выделяет непрерывные физические страницы
  под картинку окна и отображает их и в ядро, и в процесс (с `0x60000000`). Программа
  рисует прямо в свою память, `win_present` лишь помечает окно — композитор (задача 0)
  копирует буфер в кадр. Такие страницы помечены битом PTE 9: `vmm_destroy` их не
  освобождает, буфер отдаёт оконный модуль.
- **Шрифт** BIOS 8x16 отображён каждому процессу только для чтения (`0x5FFFF000`),
  поэтому `libgui` рисует текст сама.
- **События.** Мышь (нажатие, отпускание, движение — с захватом после нажатия), клавиши
  верхнего окна и [x] (`WE_CLOSE`) идут в очередь процесса; `win_event` ждёт так же,
  как `read` с клавиатуры.
- **Фокус** — у верхнего окна: клавиши получает оно (терминал или программа).
- Оконная программа, запущенная без `&`, сама отпускает терминал после `win_create`.
  Окна умершего процесса исчезают; выход из GUI завершает оконные программы.

Минимальное оконное приложение:

```c
#include "gui.h"
int main(void) {
    window* w = win_open(200, 100, "Hello");
    fill_rect(w, 0, 0, 200, 100, RGB(30, 60, 120));
    draw_text(w, 20, 40, "Hello, window!", RGB(255, 255, 255), NO_BG);
    win_present(w);
    win_event ev;
    while (wait_event(&ev) && ev.type != WE_CLOSE) {}
    return 0;
}
```

## Процессы и программы

```
> run WC.ELF README.TXT  # программа с аргументами, шелл ждёт её завершения
      6      28     164 README.TXT
> run EDIT.ELF NOTE.TXT  # полноэкранный редактор: ^S сохранить, ^Q выйти
> run SNAKE.ELF          # игра: стрелки, q — выход
> run COUNTER.ELF &      # '&' — в фоне, приглашение сразу
started pid 1 (COUNTER.ELF) in background
[counter pid 1] tick 1 at 5s
> run SPIN.ELF &         # бесконечный цикл: таймер его вытесняет
> ps
PID  STATE   CPU(s)  NAME
0    run     0.0     kernel
1    sleep   0.0     COUNTER.ELF
2    ready   2.0     SPIN.ELF
> kill 2
[pid 2 SPIN.ELF exited, code -9]
> run CRASH.ELF          # пишет в память ядра -> #PF, убит только он
[pid 3 CRASH.ELF killed: #PF page fault at rip 0x...40000193, addr 0x...100000]
```

Как устроено:

- **pid 0 — само ядро**: цикл `kmain()` с шеллом и GUI. Остальные задачи — процессы
  в ring 3, у каждого свой стек ядра (TSS.rsp0) и свои таблицы страниц.
- **Переключение** — это возврат из `int_dispatch` кадра прерывания другой задачи;
  `int_common` делает `iretq` уже в неё. Новая задача стартует из заранее построенного кадра.
- **Вытеснение** по IRQ0 (100 Гц), round-robin. Ядро не вытесняется: переключение только
  из ring 3 или когда задача 0 стоит в `hlt`; поэтому шелл, VGA, ФС и GUI без блокировок.
- **Память процесса**: свой PML4/PDPT; 0..1 и 3..4 ГБ — ядро (без бита U, из ring 3
  недоступно), 1..2 ГБ — программа (с 0x40000000) и стек 16 КБ под 0x7FFFF000.
- **Исключение в ring 3** убивает процесс, в ring 0 — красный экран, как раньше.
- После выхода процесса задача 0 освобождает его страницы и стек (`mem` это показывает).
- **Передний план**: `run` без `&` отдаёт программе клавиатуру (буфер 256 байт);
  Ctrl+C её убивает, Ctrl+D — конец ввода. Ждущий `read` усыпляет процесс, а кадр
  перематывается на `int 0x80` (`rip -= 2`): проснувшись, процесс повторяет вызов.
- **Файлы**: `open` читает файл целиком в буфер ядра, `close` записывает изменённый
  буфер на диск. Убитый процесс теряет несохранённое. Предел файла — 127 КБ.
- **Куча**: `sbrk` отображает страницы за образом программы (до 4 МБ), `malloc`/`free`
  в libbp — список свободных блоков со склейкой.
- **Экран**: консоль понимает ANSI-escape (`ESC[2J`, `ESC[r;cH`, `ESC[K`, цвета `ESC[3Xm`/`4Xm`,
  `ESC[?25l/h`), поэтому редактор и игра работают и в текстовом режиме, и в окне GUI.

Системные вызовы (`int 0x80`, номер в `rax`, аргументы `rdi`/`rsi`/`rdx`, результат в `rax`):

| № | вызов | |
|---|---|---|
| 0 | `exit(code)` | завершить процесс |
| 1 | `write(fd, buf, len)` | fd 1/2 — консоль, 3+ — файл (буфер проверяется) |
| 2 | `yield()` | уступить CPU |
| 3 | `sleep(ms)` | спать, не занимая CPU |
| 4 | `getpid()` | номер процесса |
| 5 | `uptime()` | тики PIT (100 в секунду) |
| 6 | `read(fd, buf, len)` | fd 0 — клавиатура (ждёт; `0x100` — без ожидания), 3+ — файл |
| 7 | `open(name, flags)` | `O_RDONLY/O_WRONLY/O_RDWR`, `O_CREAT`, `O_TRUNC`, `O_APPEND` → fd |
| 8 | `close(fd)` | сохранить изменения на диск |
| 9 | `unlink(name)` | удалить файл |
| 10 | `readdir(i, name, size*)` | i-й слот директории: 1 файл, 0 пусто, -1 конец |
| 11 | `sbrk(incr)` | расширить кучу, вернуть старую границу |
| 12 | `win_create(w, h, title)` | окно до 640x400 (нужен `gui`) → id, пиксели по `0x60000000 + id·16 МБ` |
| 13 | `win_present(id)` | показать нарисованное |
| 14 | `win_event(ev*, flags)` | событие окна; ждёт, с `0x100` — нет → 0 |
| 15 | `win_destroy(id)` | закрыть окно |

Своя программа: положите `user/имя.c` с `int main(int argc, char** argv)` и используйте
`user/libbp.h` — `printf`, `readline`, `getkey`/`poll_key`, `open`/`read`/`write`/`close`,
`malloc`/`free`/`realloc`, `clear_screen`/`goto_xy`/`set_color`, `sleep_ms`, `uptime_ticks`.
Запустите `bash build.sh` — в BFS появится `ИМЯ.ELF`, в BpOS: `run ИМЯ.ELF аргументы`.
Конвейеров (`|`) и перенаправлений (`>`) в шелле пока нет.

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
- [x] Многозадачность: вытесняющий планировщик, ring 3, свои таблицы страниц,
      int 0x80, ELF с диска, run/ps/kill
- [x] Программы v2.1: ввод с клавиатуры (Ctrl/стрелки, Ctrl+C), аргументы, файлы,
      куча (sbrk + malloc), ANSI-экран; CAT, WC, EDIT, SNAKE
- [x] Окна для программ v2.2: общий буфер пикселей, события мыши/клавиатуры,
      libgui; CLOCK, PAINT, LIFE, CALC

## Режимы CPU при загрузке

1. BIOS → `boot.asm` (16 бит): читает ядро через int 13h AH=42h, включает A20, GDT, PE.
2. `kernel_entry.asm` (32 бита): `.bss`, CPUID, таблицы страниц, PAE + EFER.LME + PG,
   GDT64, `jmp 0x08:long_entry`.
3. `long_entry` (64 бита): сегменты, `rsp = 0x90000`, `kmain()`.

Отладка перехода: добавить к команде QEMU `-no-reboot -d int,cpu_reset`
(лог прерываний и сбросов CPU).
