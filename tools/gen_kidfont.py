#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 1bpp 字库（SimHei 黑体，统一字体）。

参考商用设备：1bpp 下黑体 + 较高阈值 → 笔画扎实、不糊不散。
阈值经 tools/compare_fonts2.py 对比选定。
"""
import os, struct
from PIL import Image, ImageDraw, ImageFont

HEI = r'C:\Windows\Fonts\simhei.ttf'            # 黑体（全字号统一）
assert os.path.exists(HEI), '缺少 simhei.ttf'

SYM_FONT_PATH = HEI

EXTRA_CHARS = (
    "āáǎàēéěèīíǐìōóǒòūúǔùǖǘǚǜ"
    "ĀÁǍÀĒÉĚÈĪÍǏÌŌÓǑÒŪÚǓÙ"
    "，。！？、；：“”‘’《》（）【】—…·～"
    "＋－×÷＝≠＜＞％℃°"
    "★☆♥♪♫●○◆◇▲▼◀▶■□✓✗↑↓←→☾♛⚡↺✦⚙"
)

TITLE32_CHARS = sorted(set(
    "录音待办阅读设置中"
    "电子墨水桌面名片"
    "开始停止播放返回确认选择进入退出上下左右前后"
    "音量配网待机同步成功失败连接保存刷新翻页"
    "文件列表完成进行待启动已"
    "一二三四五六七八九十百千万年月日时分秒"
))

def render_bitmap_1bpp(ch, w, h, font, thresh=160):
    img = Image.new('L', (w, h), 255)
    drw = ImageDraw.Draw(img)
    bbox = drw.textbbox((0, 0), ch, font=font)
    gw = bbox[2] - bbox[0]
    gh = bbox[3] - bbox[1]
    x = (w - gw) // 2 - bbox[0]
    y = (h - gh) // 2 - bbox[1]
    drw.text((x, y), ch, font=font, fill=0)
    row_bytes = (w + 7) // 8
    out = bytearray(row_bytes * h)
    px = img.load()
    for ry in range(h):
        for rx in range(w):
            if px[rx, ry] < thresh:
                out[ry * row_bytes + (rx >> 3)] |= (0x80 >> (rx & 7))
    return bytes(out)

def build_pack(out_path):
    # 黑体统一，字号略小于格子，阈值偏高让笔画扎实（对比测试选定）
    f16_en = ImageFont.truetype(HEI, 14, index=0)
    f24_en = ImageFont.truetype(HEI, 21, index=0)
    f32_en = ImageFont.truetype(HEI, 28, index=0)
    f16_zh = ImageFont.truetype(HEI, 15, index=0)
    f24_zh = ImageFont.truetype(HEI, 22, index=0)
    f28_zh = ImageFont.truetype(HEI, 26, index=0)
    f32_zh = ImageFont.truetype(HEI, 30, index=0)
    f16_sym = ImageFont.truetype(HEI, 16, index=0)
    f24_sym = ImageFont.truetype(HEI, 24, index=0)

    ascii16 = bytearray()
    ascii24 = bytearray()
    ascii32 = bytearray()
    for code in range(0x20, 0x7F):
        ch = chr(code)
        ascii16.extend(render_bitmap_1bpp(ch, 8, 16, f16_en, thresh=180))
        ascii24.extend(render_bitmap_1bpp(ch, 12, 24, f24_en, thresh=185))
        ascii32.extend(render_bitmap_1bpp(ch, 16, 32, f32_en, thresh=180))

    sym_cps = sorted(set(ord(c) for c in EXTRA_CHARS if not (0x20 <= ord(c) <= 0x7E) and not (0x4E00 <= ord(c) <= 0x9FA5)))
    sym_idx = struct.pack(f'<{len(sym_cps)}H', *sym_cps)
    sym16 = bytearray()
    sym24 = bytearray()
    for cp in sym_cps:
        ch = chr(cp)
        is_icon = (0x2190 <= cp <= 0x27BF)
        sym16.extend(render_bitmap_1bpp(ch, 16, 16, f16_sym if is_icon else f16_zh, thresh=195))
        sym24.extend(render_bitmap_1bpp(ch, 24, 24, f24_sym if is_icon else f24_zh, thresh=190))

    t32_cps = sorted(set(ord(c) for c in TITLE32_CHARS if 0x4E00 <= ord(c) <= 0x9FA5 or ord(c) in sym_cps))
    t32_idx = struct.pack(f'<{len(t32_cps)}H', *t32_cps)
    t32_bmp = bytearray()
    for cp in t32_cps:
        t32_bmp.extend(render_bitmap_1bpp(chr(cp), 32, 32, f32_zh, thresh=180))

    cjk16 = bytearray()
    cjk24 = bytearray()
    cjk28 = bytearray()
    for cp in range(0x4E00, 0x9FA6):
        ch = chr(cp)
        cjk16.extend(render_bitmap_1bpp(ch, 16, 16, f16_zh, thresh=182))
        cjk24.extend(render_bitmap_1bpp(ch, 24, 24, f24_zh, thresh=190))
        cjk28.extend(render_bitmap_1bpp(ch, 28, 28, f28_zh, thresh=190))

    sections = [ascii16, ascii24, ascii32, sym_idx, sym16, sym24,
                t32_idx, t32_bmp, cjk16, cjk24, cjk28]
    off = 64
    offsets = []
    for s in sections:
        offsets.append(off)
        off += (len(s) + 3) & ~3

    # magic(4) + sym_count(2) + t32_count(2) + 11 个 offset(44) + 12 字节填充 = 64
    hdr = struct.pack('<4sHH11I12x', b'KIDF', len(sym_cps), len(t32_cps), *offsets)
    assert len(hdr) == 64, f'header 应为 64 字节，实际 {len(hdr)}'

    with open(out_path, 'wb') as f:
        f.write(hdr)
        for s in sections:
            f.write(s)
            pad = ((len(s) + 3) & ~3) - len(s)
            if pad:
                f.write(b'\x00' * pad)
    print(f'Generated {out_path}: {os.path.getsize(out_path)} bytes, syms={len(sym_cps)}, t32={len(t32_cps)}')

if __name__ == '__main__':
    out = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', 'components', 'bsp_board', 'assets', 'kidfont_pack.bin')
    build_pack(os.path.abspath(out))
