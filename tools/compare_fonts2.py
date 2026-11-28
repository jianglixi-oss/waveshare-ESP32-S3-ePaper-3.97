#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""候选字体 × 阈值 对比（24px，1bpp），挑最接近参考设备的观感。"""
import os
from PIL import Image, ImageDraw, ImageFont

TEXT = "看单词选释义听发音"

CANDS = [
    ("雅黑Bold", r'C:\Windows\Fonts\msyhbd.ttc', 0),
    ("雅黑Reg",  r'C:\Windows\Fonts\msyh.ttc',   0),
    ("黑体SimHei", r'C:\Windows\Fonts\simhei.ttf', 0),
    ("等线Reg",  r'C:\Windows\Fonts\Deng.ttf',   0),
    ("等线Bold", r'C:\Windows\Fonts\Dengb.ttf',  0),
    ("思源黑体", r'C:\Windows\Fonts\SourceHanSansSC-Regular.otf', 0),
]
THRS = [150, 175, 200]
SIZE = 24
SCALE = 3

rows = []
for name, path, idx in CANDS:
    if not os.path.exists(path):
        print(f'跳过 {name}: {path} 不存在')
        continue
    for thr in THRS:
        try:
            f = ImageFont.truetype(path, SIZE, index=idx)
        except Exception as e:
            print(f'  {name} 加载失败: {e}')
            break
        img = Image.new('L', (560, SIZE + 6), 255)
        ImageDraw.Draw(img).text((2, 2), TEXT, font=f, fill=0)
        bw = img.point(lambda v: 0 if v < thr else 255)
        rows.append((f'{name} thr{thr}', bw))

W = 580
row_h = (SIZE + 6) * SCALE + 26
H = row_h * len(rows) + 16
canvas = Image.new('L', (W, H), 205)
drw = ImageDraw.Draw(canvas)
y = 6
for label, im in rows:
    drw.text((6, y), label, fill=0)
    y += 14
    canvas.paste(im.resize((im.width * SCALE, im.height * SCALE), Image.NEAREST), (6, y))
    y += (SIZE + 6) * SCALE + 10

out = r'C:\idfbuild\font_cands.png'
canvas.save(out)
print(f'生成: {out} ({canvas.width}x{canvas.height}), {len(rows)} 行')
