#!/usr/bin/env python3
# BpOS — сборка файловой системы BFS из каталога fsroot.
# Использование: python3 mkfs.py <fsroot_dir> <output.bin>
#
# Раскладка FS:
#   LBA 64 (в образе): суперблок [magic u32, num_files u32]
#   LBA 65..70: директория, 64 записи по 48 байт
#   LBA 71+: данные файлов, выровнены по секторам

import os
import struct
import sys

MAGIC = 0x42465331
SECTOR = 512
MAX_FILES = 64
DIR_SECTORS = 6
DATA_LBA_START = 71            # 64 superblock + 65..70 dir -> данные с LBA 71
ENTRY_FMT = "<32sIIII"         # name[32], lba, size, res1, res2 = 48 байт
FREE_SECTORS = 64              # свободные сектора в хвосте FS под новые файлы

def main():
    root, out_path = sys.argv[1], sys.argv[2]
    names = sorted(n for n in os.listdir(root)
                   if os.path.isfile(os.path.join(root, n)))
    if len(names) > MAX_FILES:
        raise SystemExit(f"too many files: {len(names)} > {MAX_FILES}")

    entries = []
    data = bytearray()
    lba = DATA_LBA_START
    for name in names:
        content = open(os.path.join(root, name), "rb").read()
        if len(content) == 0:
            continue
        sectors = (len(content) + SECTOR - 1) // SECTOR
        fname = name.encode("ascii")[:31]
        entries.append(struct.pack(ENTRY_FMT, fname, lba, len(content), 0, 0))
        data += content
        data += b"\x00" * (sectors * SECTOR - len(content))
        lba += sectors

    superblock = struct.pack("<II", MAGIC, len(entries))
    superblock += b"\x00" * (SECTOR - len(superblock))

    directory = b"".join(entries)
    directory += b"\x00" * (DIR_SECTORS * SECTOR - len(directory))

    with open(out_path, "wb") as f:
        f.write(superblock)
        f.write(directory)
        f.write(bytes(data))
        f.write(b"\x00" * (FREE_SECTORS * SECTOR))   # запас свободного места

    print(f"mkfs: {len(entries)} files, last data LBA {lba - 1}, "
          f"free sectors {FREE_SECTORS}, out={out_path}")

if __name__ == "__main__":
    main()
