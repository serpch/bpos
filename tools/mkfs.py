#!/usr/bin/env python3
# BpOS — сборка файловой системы BFS4 из каталога (с подкаталогами).
# Использование: python3 mkfs.py <root_dir> <output.bin> [размер_МБ]   (по умолчанию 32)
#
# Раскладка BFS4 (блок = 4 КБ = 8 секторов, номера блоков — от начала ФС;
# в образе bpos.img ФС начинается с LBA 1024):
#   блок 0     суперблок: magic "BFS4", block_size, total_blocks, bitmap_start,
#              bitmap_blocks, table_start, table_blocks, data_start, max_entries, mounts
#   блоки 1..  bitmap: бит на блок, 1 — занят (служебные блоки тоже отмечены)
#   затем      таблица: 4096 записей по 64 байта:
#              name[28], mtime, size, parent (индекс каталога или 0xFFFFFFFF — корень),
#              flags (бит 0 — каталог), direct[3], ind, dind
#   затем      данные: блоки файлов и косвенные блоки (1024 номера в блоке)
# Ядро (kernel/fs.c) выделяет новые блоки по bitmap.

import os
import struct
import sys

MAGIC = 0x34534642                 # "BFS4"
BLOCK = 4096
MAX_ENTRIES = 4096
ENTRY_FMT = "<28sIIIIIIIII"        # name, mtime, size, parent, flags, d0, d1, d2, ind, dind = 64 байта
NAME_LEN = 27
ROOT = 0xFFFFFFFF
NDIRECT = 3
PPB = BLOCK // 4


def main():
    root, out_path = sys.argv[1], sys.argv[2]
    mb = int(sys.argv[3]) if len(sys.argv) > 3 else 32
    total = mb * 1024 * 1024 // BLOCK
    bitmap_blocks = (total + BLOCK * 8 - 1) // (BLOCK * 8)
    table_blocks = MAX_ENTRIES * 64 // BLOCK
    bitmap_start = 1
    table_start = bitmap_start + bitmap_blocks
    data_start = table_start + table_blocks

    entries = []                   # [name, mtime, size, parent, flags, d0, d1, d2, ind, dind]
    blocks = {}                    # номер блока -> содержимое (bytes, BLOCK)
    next_block = [data_start]

    def alloc(content):
        b = next_block[0]
        if b >= total:
            raise SystemExit(f"fsroot too big for {mb} MB")
        next_block[0] += 1
        blocks[b] = content.ljust(BLOCK, b"\x00")
        return b

    def store_file(content):
        """блоки данных и указатели: (d0, d1, d2, ind, dind)"""
        nums = [alloc(content[i:i + BLOCK]) for i in range(0, len(content), BLOCK)]
        direct = nums[:NDIRECT] + [0] * (NDIRECT - len(nums[:NDIRECT]))
        rest = nums[NDIRECT:]
        ind = dind = 0
        if rest:
            ind = alloc(struct.pack(f"<{len(rest[:PPB])}I", *rest[:PPB]))
            rest = rest[PPB:]
        if rest:
            tables = []
            for i in range(0, len(rest), PPB):
                chunk = rest[i:i + PPB]
                tables.append(alloc(struct.pack(f"<{len(chunk)}I", *chunk)))
            dind = alloc(struct.pack(f"<{len(tables)}I", *tables))
        return direct + [ind, dind]

    def add_dir(path, parent):
        for name in sorted(os.listdir(path)):
            full = os.path.join(path, name)
            bname = name.encode("ascii")
            if len(bname) > NAME_LEN:
                raise SystemExit(f"name too long (max {NAME_LEN}): {full}")
            if len(entries) >= MAX_ENTRIES:
                raise SystemExit(f"too many entries (> {MAX_ENTRIES})")
            mtime = int(os.path.getmtime(full))
            idx = len(entries)
            if os.path.isdir(full):
                entries.append([bname, mtime, 0, parent, 1, 0, 0, 0, 0, 0])
                add_dir(full, idx)
            else:
                content = open(full, "rb").read()
                entries.append([bname, mtime, len(content), parent, 0] + store_file(content))

    add_dir(root, ROOT)

    used = next_block[0]
    bitmap = bytearray(bitmap_blocks * BLOCK)
    for b in range(used):          # служебные и все занятые — подряд с начала
        bitmap[b // 8] |= 1 << (b % 8)

    sb = struct.pack("<10I", MAGIC, BLOCK, total, bitmap_start, bitmap_blocks,
                     table_start, table_blocks, data_start, MAX_ENTRIES, 0)
    table = b"".join(struct.pack(ENTRY_FMT, *e) for e in entries)
    table = table.ljust(table_blocks * BLOCK, b"\x00")

    with open(out_path, "wb") as f:
        f.write(sb.ljust(BLOCK, b"\x00"))
        f.write(bytes(bitmap))
        f.write(table)
        for b in range(data_start, used):
            f.write(blocks[b])
        f.truncate(total * BLOCK)  # свободное место — нули (разреженный файл)

    dirs = sum(1 for e in entries if e[4])
    print(f"mkfs: BFS4 {mb} MB, {len(entries) - dirs} files, {dirs} dirs, "
          f"{used - data_start} data blocks used, {total - used} free, out={out_path}")


if __name__ == "__main__":
    main()
