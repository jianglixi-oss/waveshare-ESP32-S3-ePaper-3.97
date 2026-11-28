#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""生成 GBK -> Unicode 映射表，供固件在设备端把 GBK 文本转成 UTF-8。

格式：
  magic  'GBKT' (4B)
  count  uint32 (4B)
  codes  uint16[count]   按 GBK 双字节码升序排列 (0x8140..0xFEFE)
  unis   uint16[count]   对应 Unicode 码点
"""
import os
import struct

OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..',
                   'main', 'assets', 'gbk_table.bin')

pairs = []
for hi in range(0x81, 0xFF):
    for lo in range(0x40, 0xFF):
        code = (hi << 8) | lo
        try:
            ch = bytes([hi, lo]).decode('gbk')
        except UnicodeDecodeError:
            continue
        if len(ch) != 1:
            continue
        cp = ord(ch)
        if cp > 0xFFFF:
            continue
        pairs.append((code, cp))

pairs.sort(key=lambda x: x[0])
# 去重（保持首个）
seen = set()
uniq = []
for code, cp in pairs:
    if code in seen:
        continue
    seen.add(code)
    uniq.append((code, cp))

count = len(uniq)
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with open(OUT, 'wb') as f:
    f.write(b'GBKT')
    f.write(struct.pack('<I', count))
    f.write(b''.join(struct.pack('<H', c) for c, _ in uniq))
    f.write(b''.join(struct.pack('<H', u) for _, u in uniq))

print(f'生成 {OUT}: {os.path.getsize(OUT)} 字节，{count} 个映射')
print(f'  抽样: 一={hex(0xD2BB)}->{hex(0x4E00)}, 中={hex(0xD6D0)}->{hex(0x4E2D)}')
