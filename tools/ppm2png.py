import sys, zlib, struct

src, dst = sys.argv[1], sys.argv[2]
with open(src, 'rb') as f:
    data = f.read()

assert data[:2] == b'P6'
idx = 2
vals = []
while len(vals) < 3:
    while data[idx:idx+1].isspace():
        idx += 1
    if data[idx:idx+1] == b'#':
        while data[idx:idx+1] != b'\n':
            idx += 1
        continue
    start = idx
    while not data[idx:idx+1].isspace():
        idx += 1
    vals.append(int(data[start:idx]))
w, h, maxv = vals
idx += 1
pix = data[idx:idx + w * h * 3]

raw = b''.join(b'\x00' + pix[y * w * 3:(y + 1) * w * 3] for y in range(h))

def chunk(t, d):
    c = t + d
    return struct.pack('>I', len(d)) + c + struct.pack('>I', zlib.crc32(c))

png = (b'\x89PNG\r\n\x1a\n'
       + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0))
       + chunk(b'IDAT', zlib.compress(raw))
       + chunk(b'IEND', b''))
open(dst, 'wb').write(png)
print('ok', dst)
