#!/usr/bin/env python3
# BpOS — сборка файловой системы BFS3 из каталога (с подкаталогами).
# Использование: python3 mkfs.py <root_dir> <output.bin> [total_sectors]
#
# Раскладка FS (номера LBA — в образе bpos.img):
#   LBA 1024: суперблок [magic "BFS3", num_slots u32, total_sectors u32]
#   LBA 1025..1048: таблица записей, 256 записей по 48 байт:
#            name[28], mtime (Unix), lba, size, parent (индекс записи каталога или
#            0xFFFFFFFF — корень), flags (бит 0 — каталог)
#   LBA 1049+: данные файлов, выровнены по секторам
# Ядро (kernel/fs.c) размещает новые данные first-fit в свободных промежутках.

import os
import struct
import sys

MAGIC = 0x33534642                 # "BFS3"
SECTOR = 512
MAX_ENTRIES = 256
SUPER_LBA = 1024
DIR_SECTORS = 24
DATA_LBA_START = SUPER_LBA + 1 + DIR_SECTORS   # 1049
ENTRY_FMT = "<28sIIIII"            # name[28], mtime, lba, size, parent, flags = 48 байт
NAME_LEN = 27
ROOT = 0xFFFFFFFF
TOTAL_SECTORS = 8192               # вся FS: 4 МБ (суперблок + таблица + данные)

def main():
    root, out_path = sys.argv[1], sys.argv[2]
    total = int(sys.argv[3]) if len(sys.argv) > 3 else TOTAL_SECTORS

    entries = []                   # (name, lba, size, parent, flags)
    data = bytearray()
    lba = DATA_LBA_START

    def add_dir(path, parent):
        nonlocal lba, data
        for name in sorted(os.listdir(path)):
            full = os.path.join(path, name)
            bname = name.encode("ascii")
            if len(bname) > NAME_LEN:
                raise SystemExit(f"name too long (max {NAME_LEN}): {full}")
            mtime = int(os.path.getmtime(full))
            if len(entries) >= MAX_ENTRIES:
                raise SystemExit(f"too many entries (> {MAX_ENTRIES})")
            idx = len(entries)
            if os.path.isdir(full):
                entries.append([bname, mtime, 0, 0, parent, 1])
                add_dir(full, idx)
            else:
                content = open(full, "rb").read()
                sectors = (len(content) + SECTOR - 1) // SECTOR
                entries.append([bname, mtime, lba if content else 0, len(content), parent, 0])
                data += content
                data += b"\x00" * (sectors * SECTOR - len(content))
                lba += sectors

    add_dir(root, ROOT)

    used = 1 + DIR_SECTORS + len(data) // SECTOR
    if used > total:
        raise SystemExit(f"fsroot too big: {used} > {total} sectors")

    superblock = struct.pack("<III", MAGIC, len(entries), total)
    superblock += b"\x00" * (SECTOR - len(superblock))

    table = b"".join(struct.pack(ENTRY_FMT, *e) for e in entries)
    table += b"\x00" * (DIR_SECTORS * SECTOR - len(table))

    with open(out_path, "wb") as f:
        f.write(superblock)
        f.write(table)
        f.write(bytes(data))
        f.write(b"\x00" * ((total - used) * SECTOR))   # свободное место

    dirs = sum(1 for e in entries if e[5])
    print(f"mkfs: {len(entries) - dirs} files, {dirs} dirs, last data LBA {lba - 1}, "
          f"free sectors {total - used} of {total}, out={out_path}")

if __name__ == "__main__":
    main()
