#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把 kidfont_pack.bin 里的字形渲染成 PNG，用于本地验证字体是否正确。

用法: python preview_font.py [pack路径] [输出png]
"""
import struct
import sys
import os
from PIL import Image

PACK = sys.argv[1] if len(sys.argv) > 1 else \
    os.path.join(os.path.dirname(os.path.abspath(__file__)), '..',
                 'components', 'bsp_board', 'assets', 'kidfont_pack.bin')
OUT = sys.argv[2] if len(sys.argv) > 2 else '_font_preview.png'

data = open(PACK, 'rb').read()
assert data[0:4] == b'KIDF', f'magic 错误: {data[0:4]}'
sym_count, t32_count = struct.unpack('<HH', data[4:8])
off = struct.unpack('<11I', data[8:52])
(off_a16, off_a24, off_a32, off_symidx, off_s16, off_s24,
 off_t32idx, off_t32bmp, off_cjk16, off_cjk24, off_cjk28) = off

print(f'pack={PACK} size={len(data)} sym={sym_count} t32={t32_count}')
print(f'offsets={off}')


def glyph_1bpp(off_, w, h, idx, stride_bytes):
    """取一个 1bpp 字形。每个字形占 stride_bytes*h 字节。"""
    base = off_ + idx * stride_bytes * h
    return data[base:base + stride_bytes * h]


def glyph_to_img(bmp, w, h, stride_bytes):
    img = Image.new('L', (w, h), 255)
    px = img.load()
    for y in range(h):
        for x in range(w):
            byte = bmp[y * stride_bytes + (x >> 3)]
            if byte & (0x80 >> (x & 7)):
                px[x, y] = 0
    return img


def cjk16_img(cp):
    idx = cp - 0x4E00
    return glyph_to_img(glyph_1bpp(off_cjk16, 16, 16, idx, 2), 16, 16, 2)


def cjk24_img(cp):
    idx = cp - 0x4E00
    return glyph_to_img(glyph_1bpp(off_cjk24, 24, 24, idx, 3), 24, 24, 3)


def cjk28_img(cp):
    idx = cp - 0x4E00
    return glyph_to_img(glyph_1bpp(off_cjk28, 28, 28, idx, 4), 28, 28, 4)


def t32_img(cp):
    # 在 t32_idx 里二分查找
    idxs = struct.unpack(f'<{t32_count}H', data[off_t32idx:off_t32idx + t32_count * 2])
    try:
        pos = idxs.index(cp)
    except ValueError:
        return None
    return glyph_to_img(glyph_1bpp(off_t32bmp, 32, 32, pos, 4), 32, 32, 4)


def ascii_img(ch, size):
    idx = ord(ch) - 0x20
    if size == 16:
        return glyph_to_img(glyph_1bpp(off_a16, 8, 16, idx, 1), 8, 16, 1)
    if size == 24:
        return glyph_to_img(glyph_1bpp(off_a24, 12, 24, idx, 2), 12, 24, 2)
    return glyph_to_img(glyph_1bpp(off_a32, 16, 32, idx, 2), 16, 32, 2)


# ---- 拼一张预览图 ----
SCALE = 3
rows = []

# 行1：t32 大字（主菜单标题用字）
test32 = '录音待办阅读设置'
imgs32 = [t32_img(ord(c)) for c in test32]
rows.append(('FONT_32', imgs32, 32, 32))

# 行2：28px 宋体（阅读正文）
test28 = '今天天气很好我们去公'
rows.append(('FONT_28宋', [cjk28_img(ord(c)) for c in test28], 28, 28))

# 行3：24px 汉字
test24 = '记录播放返回确认'
rows.append(('FONT_24', [cjk24_img(ord(c)) for c in test24], 24, 24))

# 行3：16px 汉字
test16 = '音量配网待机同步'
rows.append(('FONT_16', [cjk16_img(ord(c)) for c in test16], 16, 16))

# 行4：ASCII 24
rows.append(('ASCII24', [ascii_img(c, 24) for c in 'ABC123'], 12, 24))
# 行5：ASCII 16
rows.append(('ASCII16', [ascii_img(c, 16) for c in 'ABC123'], 8, 16))

# 计算画布
pad = 8
W = 1100
H = sum(32 * SCALE + 40 for _ in rows) + 20
canvas = Image.new('L', (W, H), 220)
from PIL import ImageDraw
drw = ImageDraw.Draw(canvas)
y = 10
for label, imgs, w, h in rows:
    drw.text((6, y), label, fill=0)
    x = 120
    for im in imgs:
        if im is None:
            drw.text((x, y), '?', fill=0)
            x += w * SCALE + pad
            continue
        big = im.resize((w * SCALE, h * SCALE), Image.NEAREST)
        canvas.paste(big, (x, y))
        x += w * SCALE + pad
    y += 32 * SCALE + 40

canvas.save(OUT)
print(f'已生成预览: {OUT} ({canvas.width}x{canvas.height})')
