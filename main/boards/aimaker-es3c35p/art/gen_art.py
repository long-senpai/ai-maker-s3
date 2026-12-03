#!/usr/bin/env python3
"""Sinh anh cho giao dien mu robot (chay tay khi doi anh, ket qua .bin duoc commit).

  python3 gen_art.py            -> bg.bin (320x480 RGB565 LE), deco_*.bin (ARGB8888 LE)

bg.bin: robot-base.png thu ve 320x480, day len BG_SHIFT px de chua cho chu ben duoi.
"""
import os
import struct

from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 320, 480
BG_SHIFT = 24          # phai khop kBgShift trong robot_ui.h
CYAN = (70, 225, 255)
PINK = (255, 120, 190)


def rgb565_le(img):
    out = bytearray()
    for r, g, b in img.getdata():
        v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
        out += struct.pack('<H', v)
    return bytes(out)


def argb8888_le(img):
    out = bytearray()
    for r, g, b, a in img.getdata():
        out += bytes((b, g, r, a))
    return bytes(out)


def glow(mask, color, radius=4, strength=1.6):
    """mask: L image of the shape -> RGBA with soft outer glow."""
    blur = mask.filter(ImageFilter.GaussianBlur(radius))
    alpha = Image.eval(blur, lambda v: min(255, int(v * strength)))
    alpha = Image.composite(mask, alpha, mask)       # core fully opaque
    core = Image.new('RGB', mask.size, color)
    white = Image.new('RGB', mask.size, (235, 255, 255))
    inner = mask.filter(ImageFilter.MinFilter(3))
    rgb = Image.composite(Image.blend(core, white, 0.35), core, inner)
    img = rgb.convert('RGBA')
    img.putalpha(alpha)
    return img


def save(name, data):
    with open(os.path.join(HERE, name), 'wb') as f:
        f.write(data)
    print(name, len(data))


def background(src, name):
    im = Image.open(os.path.join(HERE, src)).convert('RGB')
    im = im.resize((W, H), Image.LANCZOS)
    bg = Image.new('RGB', (W, H), (0, 0, 0))
    bg.paste(im, (0, -BG_SHIFT))
    save(name + '.bin', rgb565_le(bg))
    bg.save(os.path.join(HERE, name + '_preview.png'))


def deco_heart(s=34):
    import math
    k = 4
    m = Image.new('L', (s * k, s * k), 0)
    pts = []
    for i in range(200):
        t = 2 * math.pi * i / 200
        x = 16 * math.sin(t) ** 3
        y = 13 * math.cos(t) - 5 * math.cos(2 * t) - 2 * math.cos(3 * t) - math.cos(4 * t)
        pts.append(((x / 34 + 0.5) * s * k, (-y / 34 + 0.47) * s * k))
    ImageDraw.Draw(m).polygon(pts, fill=255)
    m = m.resize((s, s), Image.LANCZOS)
    pad = 8
    big = Image.new('L', (s + 2 * pad, s + 2 * pad), 0)
    big.paste(m, (pad, pad))
    return glow(big, PINK, 3, 1.2)


def deco_strokes(lines, size, width):
    """lines: list of ((x0,y0),(x1,y1)) in a size x size box."""
    k = 4
    m = Image.new('L', (size[0] * k, size[1] * k), 0)
    d = ImageDraw.Draw(m)
    for (x0, y0), (x1, y1) in lines:
        d.line((x0 * k, y0 * k, x1 * k, y1 * k), fill=255, width=width * k)
        for x, y in ((x0, y0), (x1, y1)):
            rr = width * k // 2
            d.ellipse((x * k - rr, y * k - rr, x * k + rr, y * k + rr), fill=255)
    return m.resize(size, Image.LANCZOS)


def deco_sparkle():
    m = deco_strokes([((12, 26), (19, 8)), ((24, 36), (41, 26))], (48, 48), 5)
    return glow(m, CYAN, 3)


def deco_exclaim():
    m = deco_strokes([((16, 6), (13, 34))], (32, 56), 7)
    d = ImageDraw.Draw(m)
    d.ellipse((7, 41, 18, 52), fill=255)
    return glow(m, CYAN, 3)


def deco_zzz():
    def z(x, y, s):
        return [((x, y), (x + s, y)), ((x + s, y), (x, y + s)), ((x, y + s), (x + s, y + s))]
    m = deco_strokes(z(6, 44, 12) + z(24, 26, 16) + z(46, 6, 20), (76, 66), 4)
    return glow(m, CYAN, 3)


def main():
    background('robot-base.png', 'bg')
    background('robot-sleep.png', 'bg_sleep')
    for name, img in (('heart', deco_heart()), ('sparkle', deco_sparkle()),
                      ('exclaim', deco_exclaim()), ('zzz', deco_zzz())):
        save(f'deco_{name}.bin', struct.pack('<HH', *img.size) + argb8888_le(img))
        img.save(os.path.join(HERE, f'deco_{name}_preview.png'))


if __name__ == '__main__':
    main()
