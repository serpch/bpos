#!/usr/bin/env bash
# Сборка BpOS: boot sector + ядро на C (x86_64) + FS -> образ build/bpos.img
set -e
cd "$(dirname "$0")"

if [ -x tools/nasm/nasm.exe ]; then
    NASM=tools/nasm/nasm.exe
elif command -v nasm >/dev/null; then
    NASM=nasm
else
    echo "nasm not found" >&2
    exit 1
fi

if [ -x tools/zig/zig.exe ]; then
    ZIG=tools/zig/zig.exe
elif command -v zig >/dev/null; then
    ZIG=zig
else
    echo "zig not found" >&2
    exit 1
fi

ZIGFLAGS="-target x86_64-freestanding-none -mno-red-zone -mcmodel=small -ffreestanding -fno-stack-protector -fno-builtin -fno-pic -mno-sse -mno-sse2 -mno-mmx -O2"

mkdir -p build

# --- бутсектор ---
"$NASM" -f bin boot/boot.asm -o build/boot.bin

# --- ядро: точка входа (asm) + стабы прерываний (asm) + C-код ---
"$NASM" -f elf64 kernel/kernel_entry.asm -o build/kernel_entry.o
"$NASM" -f elf64 kernel/interrupts.asm -o build/interrupts.o
for src in kernel/vga.c kernel/idt.c kernel/pit.c kernel/event.c kernel/pci.c kernel/gfx.c kernel/mouse.c kernel/gui.c kernel/keyboard.c kernel/mem.c kernel/ata.c kernel/fs.c kernel/shell.c kernel/kernel.c; do
    obj="build/$(basename "$src" .c).o"
    "$ZIG" cc $ZIGFLAGS -c "$src" -o "$obj"
done
"$ZIG" cc $ZIGFLAGS -nostdlib -T kernel/link.ld \
    -Wl,--no-gc-sections -Wl,-e,kstart \
    build/kernel_entry.o build/interrupts.o \
    build/vga.o build/idt.o build/pit.o build/event.o build/pci.o build/gfx.o build/mouse.o build/gui.o build/keyboard.o build/mem.o build/ata.o build/fs.o build/shell.o build/kernel.o \
    -o build/kernel.elf
"$ZIG" objcopy -O binary build/kernel.elf build/kernel.bin

# ядро — ровно 127 секторов (загрузчик читает LBA 1..127 через INT 13h AH=42h)
KERNEL_MAX=65024
KSIZE=$(stat -c%s build/kernel.bin)
echo "kernel: $KSIZE / $KERNEL_MAX bytes"
if [ "$KSIZE" -gt "$KERNEL_MAX" ]; then
    echo "kernel too big: $KSIZE > $KERNEL_MAX bytes (127 sectors)" >&2
    exit 1
fi
truncate -s $KERNEL_MAX build/kernel.bin

# --- файловая система BFS (нужен python3 из WSL) ---
export MSYS2_ARG_CONV_EXCL='*'
wsl -e python3 tools/mkfs.py fsroot build/fs.bin

# --- образ: boot (LBA0) + kernel (LBA1..127) + FS с LBA128 ---
cat build/boot.bin build/kernel.bin > build/bpos.img
truncate -s 65536 build/bpos.img        # 128 секторов * 512
cat build/fs.bin >> build/bpos.img

echo "OK: build/bpos.img ($(stat -c%s build/bpos.img 2>/dev/null || stat -f%z build/bpos.img) bytes)"
