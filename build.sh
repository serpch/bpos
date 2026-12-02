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
KERNEL_SRC="net/e1000 net/net net/arp net/ip net/icmp net/udp net/dhcp net/dns net/tcp vga klog rtc speaker idt gdt task vmm syscall file appwin elf pit event pci gfx mouse gui keyboard mem ata bcache fs tty signal mmap cpu linux shell kernel"
KERNEL_OBJ=""
for name in $KERNEL_SRC; do
    mkdir -p "build/$(dirname "$name")"
    "$ZIG" cc $ZIGFLAGS -Ikernel -c "kernel/$name.c" -o "build/$name.o"
    KERNEL_OBJ="$KERNEL_OBJ build/$name.o"
done
# общий код рисования (common/draw.c) — и в ядро, и в libgui
"$ZIG" cc $ZIGFLAGS -DDRAW_KERNEL -Ikernel -c common/draw.c -o build/draw.o
KERNEL_OBJ="$KERNEL_OBJ build/draw.o"
"$ZIG" cc $ZIGFLAGS -nostdlib -T kernel/link.ld \
    -Wl,--no-gc-sections -Wl,-e,kstart \
    build/kernel_entry.o build/interrupts.o $KERNEL_OBJ \
    -o build/kernel.elf
"$ZIG" objcopy -O binary build/kernel.elf build/kernel.bin

# ядро: LBA 1..1023 (до 511 КБ на диске); в памяти образ + .bss должны кончиться до 0x80000
# (стек ядра — 0x90000), это проверяет ASSERT в kernel/link.ld
KERNEL_MAX=$((1023 * 512))
KSIZE=$(stat -c%s build/kernel.bin)
KSECT=$(( (KSIZE + 511) / 512 ))
echo "kernel: $KSIZE bytes ($KSECT sectors, disk area $KERNEL_MAX bytes)"
if [ "$KSIZE" -gt "$KERNEL_MAX" ]; then
    echo "kernel too big: $KSIZE > $KERNEL_MAX bytes (1023 sectors)" >&2
    exit 1
fi
truncate -s $((KSECT * 512)) build/kernel.bin
# число секторов ядра -> слово по смещению 508 бутсектора (его читает загрузчик)
printf "$(printf '\\%03o\\%03o' $((KSECT & 255)) $((KSECT >> 8)))" | \
    dd of=build/boot.bin bs=1 seek=508 conv=notrunc status=none

# --- программы пользователя: user/*.c (кроме библиотек libbp.c, gui.c) -> build/user/NAME.ELF ---
USERFLAGS="-Iuser -target x86_64-freestanding-none -ffreestanding -fno-stack-protector -fno-builtin -fno-pic -mno-sse -mno-sse2 -mno-mmx -O2"
mkdir -p build/user
"$NASM" -f elf64 user/crt0.asm -o build/user/crt0.o
"$ZIG" cc $USERFLAGS -c user/libbp.c -o build/user/libbp.o
"$ZIG" cc $USERFLAGS -c user/gui.c -o build/user/libgui.o
"$ZIG" cc $USERFLAGS -Iuser -c common/draw.c -o build/user/libdraw.o
for src in user/*.c; do
    name=$(basename "$src" .c)
    [ "$name" = "libbp" ] && continue
    [ "$name" = "gui" ] && continue
    upper=$(echo "$name" | tr 'a-z' 'A-Z')
    "$ZIG" cc $USERFLAGS -c "$src" -o "build/user/$name.o"
    "$ZIG" cc $USERFLAGS -nostdlib -static -T user/link.ld -Wl,-e,_start -s \
        build/user/crt0.o build/user/libbp.o build/user/libgui.o build/user/libdraw.o "build/user/$name.o" -o "build/user/$upper.ELF"
    usize=$(stat -c%s "build/user/$upper.ELF")
    if [ "$usize" -gt $((255 * 512)) ]; then
        echo "program too big for BFS: $upper.ELF ($usize bytes)" >&2
        exit 1
    fi
    echo "program: $upper.ELF ($usize bytes)"
done

# --- файловая система BFS: fsroot/ + программы (нужен python3 из WSL) ---
rm -rf build/fsroot
mkdir -p build/fsroot
cp -rp fsroot/. build/fsroot/                  # -p: время изменения файлов -> mtime в BFS3
mkdir -p build/fsroot/BIN
cp build/user/*.ELF build/fsroot/BIN/           # программы — в /BIN
if ls build/linux/*.ELF >/dev/null 2>&1; then  # программы Linux (tools/linux/build.sh), если собраны
    cp build/linux/*.ELF build/fsroot/BIN/
fi
export MSYS2_ARG_CONV_EXCL='*'
wsl -e python3 tools/mkfs.py build/fsroot build/fs.bin "${FS_MB:-32}"

# --- образ: boot (LBA0) + kernel (LBA1..) + FS с LBA1024 ---
cat build/boot.bin build/kernel.bin > build/bpos.img
truncate -s $((1024 * 512)) build/bpos.img      # 1024 сектора
cat build/fs.bin >> build/bpos.img

echo "OK: build/bpos.img ($(stat -c%s build/bpos.img 2>/dev/null || stat -f%z build/bpos.img) bytes)"
