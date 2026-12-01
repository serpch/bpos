#!/usr/bin/env python3
# BpOS — ресурсы рабочего стола: шрифты и иконки -> fsroot/SYS/FONTS.BIN, ICONS.BIN
# Нужны Pillow и шрифты DejaVu (свободная лицензия, см. fsroot/SYS/LICENSE.TXT):
#   python tools/mkassets.py <каталог с DejaVuSans*.ttf> fsroot/SYS
# Иконки — своя графика: рисуются здесь же фигурами Pillow в 4-кратном размере
# и уменьшаются со сглаживанием.
#
# FONTS.BIN:  "BFNT", u32 n; n x {u16 line_h, u16 ascent, u16 first, u16 count, u32 glyphs_off}
#             глиф: {u8 w, u8 h, u8 advance, s8 left, s8 top, u8 pad[3], u32 data_off}
#             data — альфа 8 бит, w*h байт (строки сверху вниз)
# ICONS.BIN:  "BICO", u32 n; n x {char name[8], u16 w, u16 h, u16 hot_x, u16 hot_y, u32 off}
#             пиксели — u32 0xAARRGGBB (прямая, не умноженная альфа)

import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

FIRST, COUNT = 32, 95


def render_font(path, size, mono_cell=None, baseline=None):
    font = ImageFont.truetype(path, size)
    asc, desc = font.getmetrics()
    line_h = mono_cell[1] if mono_cell else asc + desc
    ascent = baseline if baseline is not None else asc
    glyphs = []
    for code in range(FIRST, FIRST + COUNT):
        ch = chr(code)
        l, t, r, b = font.getbbox(ch, anchor="ls")       # от точки на базовой линии
        w, h = max(0, r - l), max(0, b - t)
        img = Image.new("L", (max(w, 1), max(h, 1)), 0)
        if w and h:
            ImageDraw.Draw(img).text((-l, -t), ch, font=font, fill=255, anchor="ls")
        adv = mono_cell[0] if mono_cell else int(round(font.getlength(ch)))
        left = l
        if mono_cell:                                   # по центру клетки
            left = (mono_cell[0] - w) // 2 if w <= mono_cell[0] else 0
        glyphs.append((w, h, adv, left, ascent + t, bytes(img.tobytes()) if w and h else b""))
    return line_h, ascent, glyphs


def write_fonts(fonts, out):
    head = b"BFNT" + struct.pack("<I", len(fonts))
    table_off = len(head) + 12 * len(fonts)
    glyph_tables = []
    data = bytearray()
    off = table_off
    for line_h, ascent, glyphs in fonts:
        glyph_tables.append(off)
        off += 12 * len(glyphs)
    data_base = off
    body = bytearray()
    for (line_h, ascent, glyphs), goff in zip(fonts, glyph_tables):
        head += struct.pack("<HHHHI", line_h, ascent, FIRST, COUNT, goff)
    for line_h, ascent, glyphs in fonts:
        for w, h, adv, left, top, bits in glyphs:
            body += struct.pack("<BBBbb3xI", w, h, adv, left, top, data_base + len(data))
            data += bits
    open(out, "wb").write(bytes(head) + bytes(body) + bytes(data))


# --- иконки ---------------------------------------------------------------

S = 4                                   # рисуем в S раз крупнее


def squircle(size, top, bottom, radius_k=0.23, shadow=True):
    """фон иконки: скруглённый квадрат с вертикальным градиентом и тенью"""
    n = size * S
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    pad = int(n * 0.07)
    box = (pad, pad, n - pad, n - pad - int(n * 0.02))
    r = int((box[2] - box[0]) * radius_k)
    if shadow:
        sh = Image.new("RGBA", (n, n), (0, 0, 0, 0))
        ImageDraw.Draw(sh).rounded_rectangle((box[0], box[1] + int(n * 0.03), box[2], box[3] + int(n * 0.03)),
                                             r, fill=(0, 0, 0, 90))
        img = Image.alpha_composite(img, sh.filter(ImageFilter.GaussianBlur(n * 0.025)))
    grad = Image.new("RGBA", (n, n))
    gd = ImageDraw.Draw(grad)
    for y in range(n):
        k = y / (n - 1)
        gd.line([(0, y), (n, y)], fill=tuple(int(top[i] + (bottom[i] - top[i]) * k) for i in range(3)) + (255,))
    mask = Image.new("L", (n, n), 0)
    ImageDraw.Draw(mask).rounded_rectangle(box, r, fill=255)
    img.paste(grad, (0, 0), mask)
    return img, box


def finish(img, size):
    return img.resize((size, size), Image.LANCZOS)


def icon_terminal(size, mono_bold):
    img, (x0, y0, x1, y1) = squircle(size, (70, 76, 90), (24, 27, 34))
    d = ImageDraw.Draw(img)
    n = size * S
    d.rounded_rectangle((x0 + n * 0.06, y0 + n * 0.06, x1 - n * 0.06, y1 - n * 0.06), n * 0.06,
                        outline=(120, 128, 145, 255), width=int(n * 0.012))
    f = ImageFont.truetype(mono_bold, int(n * 0.30))
    d.text((x0 + n * 0.14, y0 + n * 0.16), ">_", font=f, fill=(126, 231, 135, 255))
    return finish(img, size)


def folder(d, x0, y0, x1, y1, body, tab, n):
    w, h = x1 - x0, y1 - y0
    d.rounded_rectangle((x0, y0, x0 + w * 0.42, y0 + h * 0.3), n * 0.025, fill=tab)
    d.rounded_rectangle((x0, y0 + h * 0.14, x1, y1), n * 0.04, fill=tab)
    d.rounded_rectangle((x0, y0 + h * 0.26, x1, y1), n * 0.04, fill=body)


def icon_files(size):
    img, (x0, y0, x1, y1) = squircle(size, (235, 242, 250), (200, 214, 232))
    d = ImageDraw.Draw(img)
    n = size * S
    folder(d, x0 + n * 0.12, y0 + n * 0.18, x1 - n * 0.12, y1 - n * 0.16, (84, 166, 246, 255), (52, 128, 222, 255), n)
    d.line((x0 + n * 0.2, y1 - n * 0.27, x1 - n * 0.2, y1 - n * 0.27), fill=(40, 110, 205, 255), width=int(n * 0.02))
    return finish(img, size)


def icon_clock(size):
    img, (x0, y0, x1, y1) = squircle(size, (60, 64, 72), (28, 30, 36))
    d = ImageDraw.Draw(img)
    n = size * S
    cx, cy, r = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) * 0.36
    d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=(250, 250, 250, 255))
    import math
    for k in range(12):
        a = k * math.pi / 6
        r1, r2 = r * (0.78 if k % 3 else 0.68), r * 0.9
        d.line((cx + r1 * math.sin(a), cy - r1 * math.cos(a), cx + r2 * math.sin(a), cy - r2 * math.cos(a)),
               fill=(40, 40, 44, 255), width=int(n * (0.022 if k % 3 == 0 else 0.012)))
    for ang, ln, wd, col in ((-0.9, 0.5, 0.035, (30, 30, 34)), (1.05, 0.72, 0.025, (30, 30, 34)),
                             (2.4, 0.8, 0.012, (235, 80, 60))):
        d.line((cx, cy, cx + r * ln * math.sin(ang), cy - r * ln * math.cos(ang)), fill=col + (255,), width=int(n * wd))
    d.ellipse((cx - n * 0.025, cy - n * 0.025, cx + n * 0.025, cy + n * 0.025), fill=(235, 80, 60, 255))
    return finish(img, size)


def icon_calc(size):
    img, (x0, y0, x1, y1) = squircle(size, (78, 78, 84), (40, 40, 44))
    d = ImageDraw.Draw(img)
    n = size * S
    d.rounded_rectangle((x0 + n * 0.1, y0 + n * 0.1, x1 - n * 0.1, y0 + n * 0.28), n * 0.03, fill=(196, 222, 190, 255))
    gx0, gy0 = x0 + n * 0.1, y0 + n * 0.33
    cw, chh = (x1 - x0 - n * 0.2) / 4, (y1 - n * 0.1 - gy0) / 3
    for row in range(3):
        for col in range(4):
            c = (255, 159, 10, 255) if col == 3 else (150, 150, 156, 255)
            d.rounded_rectangle((gx0 + col * cw + n * 0.012, gy0 + row * chh + n * 0.012,
                                 gx0 + (col + 1) * cw - n * 0.012, gy0 + (row + 1) * chh - n * 0.012), n * 0.025, fill=c)
    return finish(img, size)


def icon_paint(size):
    img, (x0, y0, x1, y1) = squircle(size, (255, 214, 120), (250, 128, 84))
    d = ImageDraw.Draw(img)
    n = size * S
    d.ellipse((x0 + n * 0.12, y0 + n * 0.18, x1 - n * 0.12, y1 - n * 0.14), fill=(255, 246, 228, 255))
    d.ellipse((x0 + n * 0.5, y0 + n * 0.52, x0 + n * 0.64, y0 + n * 0.66), fill=(250, 150, 100, 255))
    cols = [(230, 60, 60), (60, 150, 230), (70, 190, 90), (250, 200, 40), (150, 80, 200)]
    pts = [(0.28, 0.34), (0.44, 0.27), (0.6, 0.32), (0.27, 0.52), (0.36, 0.67)]
    for (px, py), c in zip(pts, cols):
        d.ellipse((x0 + n * (px - 0.06), y0 + n * (py - 0.06), x0 + n * (px + 0.06), y0 + n * (py + 0.06)), fill=c + (255,))
    return finish(img, size)


def icon_life(size):
    img, (x0, y0, x1, y1) = squircle(size, (34, 74, 52), (14, 36, 24))
    d = ImageDraw.Draw(img)
    n = size * S
    cells = {(1, 0), (2, 1), (0, 2), (1, 2), (2, 2), (4, 3), (5, 3), (4, 4), (5, 4)}
    g = 6
    cs = (x1 - x0 - n * 0.2) / g
    for gy in range(g):
        for gx in range(g):
            c = (110, 230, 140, 255) if (gx, gy) in cells else (40, 90, 60, 255)
            d.rounded_rectangle((x0 + n * 0.1 + gx * cs + n * 0.008, y0 + n * 0.1 + gy * cs + n * 0.008,
                                 x0 + n * 0.1 + (gx + 1) * cs - n * 0.008, y0 + n * 0.1 + (gy + 1) * cs - n * 0.008),
                                n * 0.012, fill=c)
    return finish(img, size)


def icon_about(size, bold):
    img, (x0, y0, x1, y1) = squircle(size, (120, 170, 255), (52, 96, 220))
    d = ImageDraw.Draw(img)
    n = size * S
    cx, cy = (x0 + x1) / 2, (y0 + y1) / 2
    r = (x1 - x0) * 0.3
    d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=(255, 255, 255, 255), width=int(n * 0.035))
    f = ImageFont.truetype(bold, int(n * 0.36))
    d.text((cx, cy + n * 0.01), "i", font=f, fill=(255, 255, 255, 255), anchor="mm")
    return finish(img, size)


def icon_text(size, mono):
    img, (x0, y0, x1, y1) = squircle(size, (250, 250, 252), (222, 224, 230))
    d = ImageDraw.Draw(img)
    n = size * S
    d.rounded_rectangle((x0 + n * 0.16, y0 + n * 0.1, x1 - n * 0.16, y1 - n * 0.08), n * 0.03,
                        fill=(255, 255, 255, 255), outline=(200, 202, 210, 255), width=int(n * 0.01))
    for k in range(6):
        y = y0 + n * (0.22 + k * 0.1)
        x_end = x1 - n * (0.24 if k % 3 != 2 else 0.4)
        d.line((x0 + n * 0.24, y, x_end, y), fill=(150, 154, 166, 255), width=int(n * 0.022))
    d.line((x1 - n * 0.3, y0 + n * 0.58, x1 - n * 0.12, y0 + n * 0.3), fill=(255, 159, 10, 255), width=int(n * 0.06))
    d.line((x1 - n * 0.32, y0 + n * 0.61, x1 - n * 0.29, y0 + n * 0.57), fill=(60, 60, 66, 255), width=int(n * 0.05))
    return finish(img, size)


def icon_monitor(size):
    img, (x0, y0, x1, y1) = squircle(size, (58, 60, 68), (22, 24, 28))
    d = ImageDraw.Draw(img)
    n = size * S
    gx0, gy0, gx1, gy1 = x0 + n * 0.12, y0 + n * 0.14, x1 - n * 0.12, y1 - n * 0.14
    d.rounded_rectangle((gx0, gy0, gx1, gy1), n * 0.03, fill=(14, 16, 20, 255))
    for k in range(1, 4):
        y = gy0 + (gy1 - gy0) * k / 4
        d.line((gx0, y, gx1, y), fill=(40, 46, 52, 255), width=int(n * 0.008))
    pts = [0.7, 0.55, 0.62, 0.3, 0.45, 0.2, 0.38, 0.5, 0.35]
    xy = [(gx0 + (gx1 - gx0) * i / (len(pts) - 1), gy0 + (gy1 - gy0) * v) for i, v in enumerate(pts)]
    d.line(xy, fill=(80, 220, 110, 255), width=int(n * 0.03), joint="curve")
    return finish(img, size)


def icon_preview(size):
    img, (x0, y0, x1, y1) = squircle(size, (240, 244, 250), (206, 214, 228))
    d = ImageDraw.Draw(img)
    n = size * S
    px0, py0, px1, py1 = x0 + n * 0.12, y0 + n * 0.18, x1 - n * 0.12, y1 - n * 0.18
    d.rounded_rectangle((px0, py0, px1, py1), n * 0.03, fill=(120, 190, 250, 255))
    d.ellipse((px1 - n * 0.24, py0 + n * 0.07, px1 - n * 0.12, py0 + n * 0.19), fill=(255, 220, 90, 255))
    d.polygon([(px0, py1), (px0 + n * 0.24, py0 + n * 0.28), (px0 + n * 0.42, py1)], fill=(60, 150, 90, 255))
    d.polygon([(px0 + n * 0.22, py1), (px0 + n * 0.48, py0 + n * 0.2), (px1, py1)], fill=(40, 120, 76, 255))
    d.rounded_rectangle((px0, py0, px1, py1), n * 0.03, outline=(255, 255, 255, 255), width=int(n * 0.025))
    return finish(img, size)


def sunset_bmp(path, w=360, h=240):
    """пример картинки для Просмотра: закат над горами (24-битный BMP)"""
    import math
    img = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(img)
    for y in range(h):
        k = y / h
        top, mid, bot = (40, 48, 110), (240, 120, 90), (255, 200, 120)
        a, b, t = (top, mid, k / 0.6) if k < 0.6 else (mid, bot, (k - 0.6) / 0.4)
        d.line([(0, y), (w, y)], fill=tuple(int(a[i] + (b[i] - a[i]) * min(t, 1)) for i in range(3)))
    d.ellipse((w * 0.56, h * 0.42, w * 0.56 + 70, h * 0.42 + 70), fill=(255, 226, 150))
    for depth, col in ((0.62, (110, 60, 90)), (0.72, (70, 40, 70)), (0.84, (36, 24, 44))):
        pts = [(0, h)]
        for x in range(0, w + 8, 8):
            y = h * depth - 26 * math.sin(x / (35 + depth * 30) + depth * 9) - 14 * math.sin(x / 13 + depth * 3)
            pts.append((x, y))
        pts.append((w, h))
        d.polygon(pts, fill=col)
    img.save(path, "BMP")


def icon_logo(size, bold):
    """логотип BpOS для строки меню: тёмный скруглённый квадрат с «b»"""
    n = size * S
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((n * 0.06, n * 0.06, n * 0.94, n * 0.94), n * 0.26, fill=(30, 30, 34, 255))
    f = ImageFont.truetype(bold, int(n * 0.72))
    d.text((n * 0.5, n * 0.52), "b", font=f, fill=(255, 255, 255, 255), anchor="mm")
    return finish(img, size)


def small_folder(size):
    n = size * S
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    folder(ImageDraw.Draw(img), n * 0.06, n * 0.16, n * 0.94, n * 0.86, (96, 174, 248, 255), (60, 136, 226, 255), n)
    return finish(img, size)


def small_file(size):
    n = size * S
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    x0, y0, x1, y1, k = n * 0.2, n * 0.06, n * 0.8, n * 0.94, n * 0.2
    d.polygon([(x0, y0), (x1 - k, y0), (x1, y0 + k), (x1, y1), (x0, y1)], fill=(255, 255, 255, 255),
              outline=(150, 156, 168, 255))
    d.polygon([(x1 - k, y0), (x1 - k, y0 + k), (x1, y0 + k)], fill=(210, 214, 222, 255))
    for i in range(3):
        y = y0 + n * (0.42 + i * 0.14)
        d.line((x0 + n * 0.1, y, x1 - n * 0.1, y), fill=(170, 176, 188, 255), width=int(n * 0.04))
    return finish(img, size)


def small_app(size):
    n = size * S
    img = Image.new("RGBA", (n, n), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    d.rounded_rectangle((n * 0.08, n * 0.08, n * 0.92, n * 0.92), n * 0.22, fill=(88, 120, 235, 255))
    d.rounded_rectangle((n * 0.24, n * 0.28, n * 0.76, n * 0.72), n * 0.06, fill=(255, 255, 255, 255))
    d.rectangle((n * 0.24, n * 0.28, n * 0.76, n * 0.38), fill=(200, 210, 240, 255))
    return finish(img, size)


def cursor():
    w, h = 22, 28
    n = S
    img = Image.new("RGBA", (w * n, h * n), (0, 0, 0, 0))
    pts = [(2, 2), (2, 21), (7, 16.5), (10.5, 24.5), (13.5, 23.2), (10.2, 15.5), (16.5, 15.5)]
    poly = [(x * n, y * n) for x, y in pts]
    shadow = Image.new("RGBA", img.size, (0, 0, 0, 0))
    ImageDraw.Draw(shadow).polygon([(x + n * 1.2, y + n * 1.6) for x, y in poly], fill=(0, 0, 0, 110))
    img = Image.alpha_composite(img, shadow.filter(ImageFilter.GaussianBlur(n * 1.1)))
    d = ImageDraw.Draw(img)
    d.polygon(poly, fill=(255, 255, 255, 255))
    inner = [(2 + 1.3, 2 + 3.2), (3.3, 18.2), (7.4, 14.2), (11, 22.4), (12.2, 21.9), (8.8, 14), (13.6, 14)]
    d.polygon([(x * n, y * n) for x, y in inner], fill=(0, 0, 0, 255))
    return img.resize((w, h), Image.LANCZOS), (2, 2)


def pack_icon(img):
    px = img.convert("RGBA").tobytes()
    out = bytearray()
    for i in range(0, len(px), 4):
        r, g, b, a = px[i:i + 4]
        out += struct.pack("<I", (a << 24) | (r << 16) | (g << 8) | b)
    return bytes(out)


def main():
    fdir, out = sys.argv[1], sys.argv[2]
    sans = os.path.join(fdir, "DejaVuSans.ttf")
    bold = os.path.join(fdir, "DejaVuSans-Bold.ttf")
    mono = os.path.join(fdir, "DejaVuSansMono.ttf")
    mono_bold = os.path.join(fdir, "DejaVuSansMono-Bold.ttf")
    os.makedirs(out, exist_ok=True)

    fonts = [
        render_font(sans, 13),                          # 0 — обычный (меню, подписи)
        render_font(bold, 13),                          # 1 — жирный (заголовки, имя программы)
        render_font(mono, 13, mono_cell=(8, 16), baseline=12),   # 2 — терминал 8x16
        render_font(bold, 22),                          # 3 — крупный (О системе)
    ]
    write_fonts(fonts, os.path.join(out, "FONTS.BIN"))

    icons = [
        ("TERM", icon_terminal(64, mono_bold), (0, 0)),
        ("FILES", icon_files(64), (0, 0)),
        ("CLOCK", icon_clock(64), (0, 0)),
        ("CALC", icon_calc(64), (0, 0)),
        ("PAINT", icon_paint(64), (0, 0)),
        ("LIFE", icon_life(64), (0, 0)),
        ("ABOUT", icon_about(64, bold), (0, 0)),
        ("TEXT", icon_text(64, mono), (0, 0)),
        ("MONITOR", icon_monitor(64), (0, 0)),
        ("PREVIEW", icon_preview(64), (0, 0)),
        ("LOGO", icon_logo(16, bold), (0, 0)),
        ("SFOLDER", small_folder(16), (0, 0)),
        ("SFILE", small_file(16), (0, 0)),
        ("SAPP", small_app(16), (0, 0)),
    ]
    cur, hot = cursor()
    icons.append(("CURSOR", cur, hot))
    head = b"BICO" + struct.pack("<I", len(icons))
    off = len(head) + 20 * len(icons)
    table, data = b"", b""
    for name, img, (hx, hy) in icons:
        w, h = img.size
        table += struct.pack("<8sHHHHI", name.encode(), w, h, hx, hy, off + len(data))
        data += pack_icon(img)
    open(os.path.join(out, "ICONS.BIN"), "wb").write(head + table + data)

    # предпросмотр (для README и глаз): все иконки в ряд
    prev = Image.new("RGBA", (64 * 10 + 20 + 16 * 5 + 120, 72), (236, 238, 242, 255))
    x = 4
    for name, img, _ in icons:
        prev.alpha_composite(img.convert("RGBA"), (x, 4))
        x += img.size[0] + 6
    prev.save(os.path.join(fdir, "icons-preview.png"))
    docs = os.path.join(out, "..", "DOCS")
    os.makedirs(docs, exist_ok=True)
    sunset_bmp(os.path.join(docs, "SUNSET.BMP"))
    print("assets:", os.path.getsize(os.path.join(out, "FONTS.BIN")), "bytes of fonts,",
          os.path.getsize(os.path.join(out, "ICONS.BIN")), "bytes of icons")


if __name__ == "__main__":
    main()
