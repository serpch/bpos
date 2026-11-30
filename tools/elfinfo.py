"""Секции ELF-файла (ELF32 и ELF64, little-endian): python tools/elfinfo.py build/kernel.elf"""
import sys, struct

path = sys.argv[1]
data = open(path, 'rb').read()

(ei_class, ei_data) = data[4], data[5]
assert ei_class in (1, 2) and ei_data == 1, 'need ELF32/ELF64 LE'
is64 = ei_class == 2

if is64:
    e_shoff, = struct.unpack_from('<Q', data, 0x28)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', data, 0x3A)
    # name, type, flags, addr, offset, size, link, info, align, entsize
    SH_FMT, VMA_I, OFF_I, SIZE_I = '<IIQQQQIIQQ', 3, 4, 5
else:
    e_shoff, = struct.unpack_from('<I', data, 0x20)
    e_shentsize, e_shnum, e_shstrndx = struct.unpack_from('<HHH', data, 0x2E)
    SH_FMT, VMA_I, OFF_I, SIZE_I = '<IIIIIIIIII', 3, 4, 5

def section(i):
    f = struct.unpack_from(SH_FMT, data, e_shoff + i * e_shentsize)
    return f[0], f[1], f[VMA_I], f[OFF_I], f[SIZE_I]

str_base = section(e_shstrndx)[3]

def name_at(n):
    end = data.index(b'\x00', str_base + n)
    return data[str_base + n:end].decode()

print(f'ELF{64 if is64 else 32}')
print(f'{"section":15} {"type":>4} {"VMA":>10} {"fileoff":>8} {"size":>8}')
for i in range(e_shnum):
    name, sh_type, vma, fileoff, size = section(i)
    if name == 0 and sh_type == 0:
        continue
    print(f'{name_at(name):15} {sh_type:>4} 0x{vma:08x} 0x{fileoff:06x} {size:>8}')
