#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""字体对比：黑体 vs 宋体，不同字号/阈值，1bpp 渲染成对比图。"""
import os
from PIL import Image, ImageDraw, ImageFont

TEXT = "今天天气很好，我们去公园散步吧。"
TEXT2 = "一二十丁七万丈三上下不与丐丑专且世丘丙业丛东丝"

FONTS = [
    ("微软雅黑", r'C:\Windows\Fonts\msyh.ttc', 0),
    ("微软雅黑Bold", r'C:\Windows\Fonts\msyhbd.ttc', 0),
    ("宋体", r'C:\Windows\Fonts\simsun.ttc', 0),
    ("宋体Bold", r'C:\Windows\Fonts\simsun.ttc', 1),
]
SIZES = [24, 28]
THRESHOLDS = [140, 170]

SCALE = 3
CELL = 34
rows = []

for name, path, idx in FONTS:
    if not os.path.exists(path):
        print(f'跳过（不存在）: {path}')
        continue
    # 检查 face 索引是否存在
    try:
        ImageFont.truetype(path, 20, index=idx)
    except Exception:
        idx = 0
    for size in SIZES:
        for thr in THRESHOLDS:
            try:
                f = ImageFont.truetype(path, size, index=idx)
            except Exception as e:
                print(f'加载失败 {name}/{size}: {e}')
                continue
            # 渲染一整行
            img = Image.new('L', (760, size + 6), 255)
            drw = ImageDraw.Draw(img)
            drw.text((2, 2), TEXT, font=f, fill=0)
            # 二值化
            bw = img.point(lambda v: 0 if v < thr else 255)
            rows.append((f'{name} {size}px thr{thr}', bw))
            if thr == THRESHOLDS[-1]:
                img2 = Image.new('L', (760, size + 6), 255)
                ImageDraw.Draw(img2).text((2, 2), TEXT2, font=f, fill=0)
                bw2 = img2.point(lambda v: 0 if v < thr else 255)
                rows.append((f'{name} {size}px 笔画密集字', bw2))

W = 780
row_h = max(r[1].height for r in rows) * SCALE + 34
H = row_h * len(rows) + 20
canvas = Image.new('L', (W, H), 210)
drw = ImageDraw.Draw(canvas)
y = 8
for label, im in rows:
    drw.text((6, y), label, fill=0)
    y += 14
    big = im.resize((im.width * SCALE, im.height * SCALE), Image.NEAREST)
    canvas.paste(big, (6, y))
    y += im.height * SCALE + 12

out = r'C:\idfbuild\font_compare.png'
canvas.save(out)
print(f'生成对比图: {out} ({canvas.width}x{canvas.height})')
