#!/bin/sh
# BpOS v3.9 — сборка программ Linux для BpOS (запускать в WSL / Linux):
#   sh tools/linux/build.sh
# Нужно: build-essential, bzip2, musl-tools (sudo apt install build-essential bzip2 musl-tools).
# Скачивает исходники в build/ext/ (один раз) и собирает статически с musl,
# с адресом загрузки 0x40000000 (начало пространства пользователя BpOS):
#   build/linux/BUSYBOX.ELF — BusyBox 1.36.1 (список апплетов — tools/linux/busybox.applets)
#   build/linux/LUA.ELF     — Lua 5.4.7
#   build/linux/LTEST.ELF   — тест libc (tools/linux/ltest.c)
# build.sh кладёт их в /BIN образа, если они есть.
set -e
cd "$(dirname "$0")/../.."
ROOT=$(pwd)
EXT=$ROOT/build/ext
OUT=$ROOT/build/linux
BB=busybox-1.36.1
LUA=lua-5.4.7
CC=${CC:-musl-gcc}
LDFLAGS="-static -Wl,-Ttext-segment=0x40000000 -s"
JOBS=$(nproc 2>/dev/null || echo 4)
mkdir -p "$EXT/src" "$OUT"

fetch() {                               # fetch URL FILE SHA256
    if [ ! -f "$EXT/$2" ]; then
        echo "download $1"
        wget -q -O "$EXT/$2.part" "$1"
        mv "$EXT/$2.part" "$EXT/$2"
    fi
    echo "$3  $EXT/$2" | sha256sum -c - >/dev/null || { echo "bad checksum: $2" >&2; exit 1; }
}

fetch https://www.lua.org/ftp/$LUA.tar.gz $LUA.tar.gz \
    9fbf5e28ef86c69858f6d3d34eccc32e911c1a28b4120ff3e84aaa70cfbf1e30
fetch https://busybox.net/downloads/$BB.tar.bz2 $BB.tar.bz2 \
    b8cc24c9574d809e7279c3be349795c5d5ceb6fdf19ca709f80cde50e47de314

# --- тест libc ---
$CC -O2 tools/linux/ltest.c -o "$OUT/LTEST.ELF" -lm $LDFLAGS
echo "built LTEST.ELF"

# --- Lua ---
rm -rf "$EXT/src/$LUA"
tar -xzf "$EXT/$LUA.tar.gz" -C "$EXT/src"
LUASRC=$(ls "$EXT/src/$LUA/src/"*.c | grep -v luac.c)
$CC -O2 -DLUA_USE_POSIX -w $LUASRC -o "$OUT/LUA.ELF" -lm $LDFLAGS
echo "built LUA.ELF"

# --- BusyBox ---
if [ ! -d "$EXT/src/$BB" ]; then
    tar -xjf "$EXT/$BB.tar.bz2" -C "$EXT/src"
fi
cd "$EXT/src/$BB"
make -s allnoconfig >/dev/null
grep -v '^#' "$ROOT/tools/linux/busybox.applets" | while read -r opt; do
    [ -n "$opt" ] || continue
    sed -i "s/^# CONFIG_$opt is not set\$/CONFIG_$opt=y/" .config
done
sed -i 's|^CONFIG_BUSYBOX_EXEC_PATH=.*|CONFIG_BUSYBOX_EXEC_PATH="/BIN/BUSYBOX.ELF"|' .config
sed -i 's|^CONFIG_EXTRA_LDFLAGS=.*|CONFIG_EXTRA_LDFLAGS="-Wl,-Ttext-segment=0x40000000"|' .config
yes "" | make -s oldconfig >/dev/null 2>&1 || true
make -s -j"$JOBS" CC="$CC" HOSTCC=gcc busybox
strip -o "$OUT/BUSYBOX.ELF" busybox
echo "built BUSYBOX.ELF ($(./busybox --list | wc -l) applets)"
ls -la "$OUT"
