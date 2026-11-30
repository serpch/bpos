#!/usr/bin/env python3
# BpOS — сборка файловой системы BFS из каталога fsroot.
# Использование: python3 mkfs.py <fsroot_dir> <output.bin> [total_sectors]
#
# Раскладка FS (номера LBA — в образе bpos.img):
#   LBA 128: суперблок [magic u32, num_slots u32, total_sectors u32]
#            total_sectors — размер всей FS в секторах, начиная с суперблока
#   LBA 129..134: директория, 64 записи по 48 байт
#   LBA 135+: данные файлов, выровнены по секторам
# Ядро (kernel/fs.c) размещает новые данные в первый подходящий
# свободный промежуток, поэтому место после rm/перезаписи переиспользуется.

import os
import struct
import sys

MAGIC = 0x42465331
SECTOR = 512
MAX_FILES = 64
SUPER_LBA = 128
DIR_SECTORS = 6
DATA_LBA_START = SUPER_LBA + 1 + DIR_SECTORS   # 135
ENTRY_FMT = "<32sIIII"         # name[32], lba, size, res1, res2 = 48 байт
TOTAL_SECTORS = 2048           # вся FS: 1 МБ (суперблок + директория + данные)

def main():
    root, out_path = sys.argv[1], sys.argv[2]
    total = int(sys.argv[3]) if len(sys.argv) > 3 else TOTAL_SECTORS   # для тестов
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

    used = 1 + DIR_SECTORS + len(data) // SECTOR
    if used > total:
        raise SystemExit(f"fsroot too big: {used} > {total} sectors")

    superblock = struct.pack("<III", MAGIC, len(entries), total)
    superblock += b"\x00" * (SECTOR - len(superblock))

    directory = b"".join(entries)
    directory += b"\x00" * (DIR_SECTORS * SECTOR - len(directory))

    with open(out_path, "wb") as f:
        f.write(superblock)
        f.write(directory)
        f.write(bytes(data))
        f.write(b"\x00" * ((total - used) * SECTOR))   # свободное место

    print(f"mkfs: {len(entries)} files, last data LBA {lba - 1}, "
          f"free sectors {total - used} of {total}, out={out_path}")

if __name__ == "__main__":
    main()
