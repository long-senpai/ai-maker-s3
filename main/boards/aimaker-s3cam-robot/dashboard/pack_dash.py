#!/usr/bin/env python3
"""Dong goi tai nguyen man "Bang tin" (man 1.54" 240x240) -> dash.bin.

Noi dung: nen (RLE RGB565), bieu tuong mau (RGB565 + alpha, toa do tuyet doi tren man),
chu so dong ho to (co vien + phat sang), font chu tieng Viet (alpha 4 bit).
Font: Ubuntu Bold (Ubuntu Font Licence), Liberation Sans (SIL OFL) - dung thuong mai duoc.
Bieu tuong tu ve bang PIL. Chay: python3 pack_dash.py  (tao dash.bin + preview_bg.png)
"""
import math, struct
from PIL import Image, ImageDraw, ImageFont, ImageFilter

S = 4                      # ve nen/bieu tuong o 4x roi thu nho cho min
W = H = 240
UB = "/usr/share/fonts/truetype/ubuntu/Ubuntu-B.ttf"
LR = "/usr/share/fonts/truetype/liberation2/LiberationSans-Regular.ttf"
LB = "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf"

CARDS = [(10, 112), (124, 112), (10, 174), (124, 174)]
CW, CH = 106, 54
LABEL = (150, 165, 205)


def rgb565(c):
    r, g, b = c[:3]
    return ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)


def r(x):
    return int(round(x * S))


# ---------------- nen ----------------
def make_bg(w=W, h=H, cards=CARDS, cw=CW, ch=CH, rad=9, labels=True):
    img = Image.new("RGB", (w * S, h * S))
    d = ImageDraw.Draw(img)
    for y in range(h * S):
        t = y / (h * S)
        d.line([(0, y), (w * S, y)], fill=(int(10 + 8 * t), int(14 + 10 * t), int(32 + 26 * t)))
    for x, y in cards:
        d.rounded_rectangle([r(x), r(y), r(x + cw), r(y + ch)], r(rad), fill=(26, 34, 66), outline=(48, 60, 104), width=r(1))
    img = img.resize((w, h), Image.LANCZOS)
    if not labels:
        return img
    d = ImageDraw.Draw(img)
    lab = ImageFont.truetype(LR, 11)
    d.text((164, 124), "Khu vực", font=lab, fill=LABEL, anchor="lt")
    d.text((56, 180), "Âm lịch", font=lab, fill=LABEL, anchor="lt")
    d.text((159, 180), "Tâm trạng", font=lab, fill=LABEL, anchor="lt")
    return img


def rle(img):
    px = [rgb565(p) for p in img.getdata()]
    out = bytearray()
    i = 0
    while i < len(px):
        j = i
        while j < len(px) and px[j] == px[i] and j - i < 65535:
            j += 1
        out += struct.pack("<HH", j - i, px[i])
        i = j
    return bytes(out)


# ---------------- bieu tuong (ve tren lop RGBA ca man, cat theo khung) ----------------
def layer():
    im = Image.new("RGBA", (W * S, H * S), (0, 0, 0, 0))
    return im, ImageDraw.Draw(im)


def finish(im):
    # tra ve anh 4x da cat sat + khung (toa do 4x) de dat theo tung bo cuc
    box = im.getchannel("A").getbbox()
    return im.crop(box), box


def place(icon, scale=1.0, center=None):
    """Icon 4x -> sprite 1x. center=None: giu vi tri goc (bo cuc 240); co center: thu nho 'scale', dat giua tai do."""
    crop, box = icon
    w4, h4 = crop.size
    if center is None:
        x0, y0 = box[0] / S, box[1] / S
    else:
        x0, y0 = center[0] - w4 * scale / S / 2, center[1] - h4 * scale / S / 2
    # ve len khung 1x co le le phan so cho dung vi tri
    ix, iy = int(x0), int(y0)
    fx, fy = x0 - ix, y0 - iy
    tw, th = int(math.ceil(fx + w4 * scale / S)) + 1, int(math.ceil(fy + h4 * scale / S)) + 1
    big = Image.new("RGBA", (tw * S, th * S), (0, 0, 0, 0))
    sc = crop.resize((max(1, round(w4 * scale)), max(1, round(h4 * scale))), Image.LANCZOS)
    big.alpha_composite(sc, (round(fx * S), round(fy * S)))
    im = big.resize((tw, th), Image.LANCZOS)
    b = im.getchannel("A").getbbox()
    return im, (ix, iy, b)


def sun(d, x, y, s=1.0):
    for k in range(8):
        a = k * math.pi / 4
        d.line([(r(x + 7 * s * math.cos(a)), r(y + 7 * s * math.sin(a))),
                (r(x + 10 * s * math.cos(a)), r(y + 10 * s * math.sin(a)))], fill=(255, 190, 30, 255), width=r(2))
    d.ellipse([r(x - 5 * s), r(y - 5 * s), r(x + 5 * s), r(y + 5 * s)], fill=(255, 200, 40, 255))


def moon(d, x, y):
    d.ellipse([r(x - 8), r(y - 8), r(x + 8), r(y + 8)], fill=(255, 225, 120, 255))
    d.ellipse([r(x - 3), r(y - 11), r(x + 11), r(y + 3)], fill=(0, 0, 0, 0))


def cloud(d, x, y, c=(235, 240, 250)):
    c = c + (255,)
    d.ellipse([r(x - 9), r(y - 4), r(x + 1), r(y + 6)], fill=c)
    d.ellipse([r(x - 3), r(y - 9), r(x + 9), r(y + 3)], fill=c)
    d.ellipse([r(x + 3), r(y - 3), r(x + 13), r(y + 6)], fill=c)
    d.rectangle([r(x - 4), r(y), r(x + 8), r(y + 6)], fill=c)


def weather_icon(kind):
    im, d = layer()
    x, y = 31, 134          # tam o thoi tiet (theo ban mau)
    if kind == "clear":
        sun(d, x + 2, y + 4, 1.25)
    elif kind == "night":
        moon(d, x + 2, y + 4)
    elif kind == "partly":
        sun(d, x, y); cloud(d, x + 6, y + 8)
    elif kind == "pnight":
        moon(d, x - 1, y - 1); cloud(d, x + 6, y + 8)
    elif kind == "cloud":
        cloud(d, x + 2, y + 1, (150, 160, 185)); cloud(d, x + 5, y + 8)
    elif kind == "rain":
        cloud(d, x + 1, y + 1, (170, 190, 225))
        for dx in (-5, 1, 7):
            d.line([(r(x + dx + 2), r(y + 10)), (r(x + dx), r(y + 15))], fill=(80, 170, 255, 255), width=r(2))
    elif kind == "storm":
        cloud(d, x + 1, y + 1, (140, 150, 180))
        d.polygon([(r(x + 3), r(y + 6)), (r(x - 3), r(y + 14)), (r(x + 1), r(y + 14)), (r(x - 2), r(y + 20)),
                   (r(x + 7), r(y + 11)), (r(x + 3), r(y + 11)), (r(x + 6), r(y + 6))], fill=(255, 215, 40, 255))
    elif kind == "fog":
        cloud(d, x + 2, y, (200, 205, 220))
        for i, dy in enumerate((10, 14, 18)):
            d.line([(r(x - 8 + 2 * i), r(y + dy)), (r(x + 14 - 2 * i), r(y + dy))], fill=(170, 180, 200, 255), width=r(1.8))
    return finish(im)


def pin_icon():
    im, d = layer()
    x, y = 145, 142
    d.ellipse([r(x - 8), r(y - 12), r(x + 8), r(y + 4)], fill=(255, 80, 90, 255))
    d.polygon([(r(x - 7), r(y - 1)), (r(x + 7), r(y - 1)), (r(x), r(y + 11))], fill=(255, 80, 90, 255))
    d.ellipse([r(x - 3.5), r(y - 7.5), r(x + 3.5), r(y - 0.5)], fill=(255, 235, 235, 255))
    return finish(im)


def cal_icon():
    im, d = layer()
    x, y = 31, 200
    d.rounded_rectangle([r(x - 11), r(y - 11), r(x + 11), r(y + 12)], r(3), fill=(250, 250, 250, 255))
    d.rounded_rectangle([r(x - 11), r(y - 11), r(x + 11), r(y - 3)], r(3), fill=(230, 50, 60, 255))
    d.rectangle([r(x - 11), r(y - 6), r(x + 11), r(y - 3)], fill=(230, 50, 60, 255))
    for dx in (-5, 5):
        d.rounded_rectangle([r(x + dx - 1.2), r(y - 14), r(x + dx + 1.2), r(y - 8)], r(1), fill=(90, 90, 100, 255))
    return finish(im)


def face_icon(mood):
    im, d = layer()
    x, y = 142, 200
    body = {"happy": (255, 205, 60), "ok": (120, 220, 160), "sad": (150, 180, 230), "sleepy": (255, 205, 60)}[mood]
    d.ellipse([r(x - 12), r(y - 12), r(x + 12), r(y + 12)], fill=body + (255,))
    ec = (60, 40, 20, 255)
    if mood == "sleepy":
        for ex in (-5, 5):
            d.arc([r(x + ex - 3.5), r(y - 5), r(x + ex + 3.5), r(y + 1)], 20, 160, fill=ec, width=r(1.6))
        d.ellipse([r(x - 2.2), r(y + 4), r(x + 2.2), r(y + 9)], fill=ec)
        f = ImageFont.truetype(LB, 7 * S)
        d.text((r(x + 8), r(y - 15)), "z", font=f, fill=(200, 210, 255, 255))
        return finish(im)
    for ex in (-5, 5):
        d.ellipse([r(x + ex - 2), r(y - 5), r(x + ex + 2), r(y)], fill=ec)
    if mood == "happy":
        d.arc([r(x - 6), r(y - 3), r(x + 6), r(y + 7)], 20, 160, fill=ec, width=r(1.8))
        for ex in (-8, 8):
            d.ellipse([r(x + ex - 2.5), r(y + 1), r(x + ex + 2.5), r(y + 4)], fill=(255, 140, 120, 255))
    elif mood == "ok":
        d.arc([r(x - 5), r(y + 1), r(x + 5), r(y + 6)], 20, 160, fill=ec, width=r(1.6))
    else:
        d.arc([r(x - 5), r(y + 4), r(x + 5), r(y + 11)], 200, 340, fill=ec, width=r(1.8))
        d.ellipse([r(x + 6), r(y - 1), r(x + 9), r(y + 4)], fill=(90, 170, 255, 255))
    return finish(im)


def wifi_icon(bars):
    im, d = layer()
    cx, cy = 16, 19
    on, off = (70, 220, 120, 255), (70, 80, 110, 255)
    for i, rad in enumerate([12, 8, 4]):
        lit = (3 - i) <= bars
        d.arc([r(cx - rad), r(cy - rad), r(cx + rad), r(cy + rad)], 225, 315, fill=on if lit else off, width=r(2.2))
    d.ellipse([r(cx - 1.6), r(cy - 1.6), r(cx + 1.6), r(cy + 1.6)], fill=on if bars > 0 else (230, 80, 80, 255))
    return finish(im)


def umbrella_icon():
    im, d = layer()
    x, y = 204, 14
    c = (110, 180, 255, 255)
    d.pieslice([r(x - 7), r(y - 7), r(x + 7), r(y + 7)], 180, 360, fill=c)
    d.line([(r(x), r(y - 1)), (r(x), r(y + 6))], fill=c, width=r(1.4))
    d.arc([r(x - 3), r(y + 4), r(x), r(y + 8)], 0, 180, fill=c, width=r(1.4))
    return finish(im)


def heart_icon():
    im, d = layer()
    x, y = 212, 217.5
    c = (255, 110, 150, 255)
    d.ellipse([r(x - 4.5), r(y - 4), r(x + 0.3), r(y + 0.8)], fill=c)
    d.ellipse([r(x - 0.3), r(y - 4), r(x + 4.5), r(y + 0.8)], fill=c)
    d.polygon([(r(x - 4.3), r(y - 0.8)), (r(x + 4.3), r(y - 0.8)), (r(x), r(y + 4.2))], fill=c)
    return finish(im)


def placed_bytes(p):
    im, (ix, iy, b) = p
    return sprite_bytes(im, b, ix + b[0], iy + b[1])


def sprite_bytes(im, box, ox=None, oy=None, adv=0):
    # u16 w,h; i16 ox,oy; u16 adv, pad; w*h u16 mau; w*h u8 alpha
    crop = im.crop(box)
    w, h = crop.size
    ox = box[0] if ox is None else ox
    oy = box[1] if oy is None else oy
    out = bytearray(struct.pack("<HHhhHH", w, h, ox, oy, adv, 0))
    px = list(crop.getdata())
    for p in px:
        out += struct.pack("<H", rgb565(p) if p[3] else 0)
    out += bytes(p[3] for p in px)
    return bytes(out)


# ---------------- chu so dong ho to: than trang, vien xanh, phat sang ----------------
def big_digits(size=66, blur=4, pad=10):
    f = ImageFont.truetype(UB, size)
    asc, desc = f.getmetrics()
    items = {}
    for ch in "0123456789:":
        x0, y0, x1, y1 = f.getbbox(ch, anchor="ls", stroke_width=1)
        w, h = x1 - x0 + 2 * pad, y1 - y0 + 2 * pad
        ox, oy = x0 - pad, y0 - pad          # so voi diem goc (dau dong, duong chan chu)
        glow = Image.new("L", (w, h))
        ImageDraw.Draw(glow).text((-ox, -oy), ch, font=f, fill=255, anchor="ls")
        glow = glow.filter(ImageFilter.GaussianBlur(blur)).point(lambda v: int(v * 0.55))
        body = Image.new("RGBA", (w, h), (0, 0, 0, 0))
        ImageDraw.Draw(body).text((-ox, -oy), ch, font=f, fill=(255, 255, 255, 255), anchor="ls",
                                  stroke_width=1, stroke_fill=(40, 90, 200, 255))
        g = Image.new("RGBA", (w, h), (60, 140, 255, 0))
        g.putalpha(glow)
        comp = Image.alpha_composite(g, body)
        items["big" + ("c" if ch == ":" else ch)] = sprite_bytes(comp, (0, 0, w, h), ox, oy, round(f.getlength(ch)))
    meta = struct.pack("<hh", asc, desc)
    return items, meta


# ---------------- font chu (alpha 4 bit) ----------------
VN = ("aàáảãạăằắẳẵặâầấẩẫậeèéẻẽẹêềếểễệiìíỉĩịoòóỏõọôồốổỗộơờớởỡợuùúủũụưừứửữựyỳýỷỹỵđ")
FULL = "".join(chr(c) for c in range(32, 127)) + VN + VN.upper() + "°…·"


def font_bytes(path, size, chars):
    # hdr: i16 asc, desc; u16 n; roi n x {u32 cp; i8 x0; i8 y0; u8 w; u8 h; u8 adv; u8 pad; u16 pad; u32 off}; roi bitmap
    f = ImageFont.truetype(path, size)
    asc, desc = f.getmetrics()
    chars = sorted(set(chars), key=ord)
    entries, bits = [], bytearray()
    for ch in chars:
        bb = f.getbbox(ch, anchor="ls")
        adv = round(f.getlength(ch))
        if bb[2] <= bb[0] or bb[3] <= bb[1]:
            entries.append((ord(ch), 0, 0, 0, 0, adv, len(bits)))
            continue
        w, h = bb[2] - bb[0], bb[3] - bb[1]
        m = Image.new("L", (w, h))
        ImageDraw.Draw(m).text((-bb[0], -bb[1]), ch, font=f, fill=255, anchor="ls")
        nib = [(v + 8) // 17 for v in m.getdata()]
        if len(nib) % 2:
            nib.append(0)
        off = len(bits)
        for i in range(0, len(nib), 2):
            bits.append(nib[i] | (nib[i + 1] << 4))
        entries.append((ord(ch), bb[0], bb[1], w, h, adv, off))
    out = bytearray(struct.pack("<hhH", asc, desc, len(entries)))
    for cp, x0, y0, w, h, adv, off in entries:
        out += struct.pack("<IbbBBBBHI", cp, x0, y0, w, h, adv, 0, 0, off)
    return bytes(out + bits)


def write_pack(items, path):
    names = list(items)
    hdr = bytearray(b"DSH1" + struct.pack("<I", len(names)))
    off = 8 + 24 * len(names)
    body = bytearray()
    for n in names:
        data = items[n]
        while (off + len(body)) % 4:
            body.append(0)
        hdr += struct.pack("<16sII", n.encode(), off + len(body), len(data))
        body += data
    open(path, "wb").write(hdr + body)
    print(path, len(hdr + body), "bytes,", len(names), "items")


WEATHER = ["clear", "night", "partly", "pnight", "cloud", "rain", "storm", "fog"]
MOODS = ["happy", "ok", "sad", "sleepy"]


def pack240():
    items = {}
    bg = make_bg()
    items["bg"] = rle(bg)
    for k in WEATHER:
        items["w_" + k] = placed_bytes(place(weather_icon(k)))
    for name, fn in [("pin", pin_icon), ("cal", cal_icon), ("umb", umbrella_icon), ("heart", heart_icon)]:
        items[name] = placed_bytes(place(fn()))
    for m in MOODS:
        items["f_" + m] = placed_bytes(place(face_icon(m)))
    for b in range(4):
        items["wifi%d" % b] = placed_bytes(place(wifi_icon(b)))
    big, meta = big_digits(66, 4, 10)
    items.update(big)
    items["bigm"] = meta
    items["R11"] = font_bytes(LR, 11, FULL)
    items["R10"] = font_bytes(LR, 10, FULL)
    items["B14"] = font_bytes(LB, 14, FULL)
    items["B16"] = font_bytes(LB, 16, FULL)
    items["B18"] = font_bytes(LB, 18, FULL)
    items["B11"] = font_bytes(LB, 11, "0123456789%-")
    items["SEC"] = font_bytes(UB, 24, "0123456789-")
    write_pack(items, "dash.bin")
    bg.save("preview_bg.png")


# Man 1.8" 160x128: 4 o nho 2x2, moi o: bieu tuong + 2 dong chu
C160 = [(3, 62), (81, 62), (3, 95), (81, 95)]


def pack160():
    items = {}
    items["bg"] = rle(make_bg(160, 128, C160, 76, 31, 6, labels=False))
    ic = lambda i: (C160[i][0] + 11, C160[i][1] + 15.5)
    for k in WEATHER:
        items["w_" + k] = placed_bytes(place(weather_icon(k), 0.62, ic(0)))
    items["pin"] = placed_bytes(place(pin_icon(), 0.62, ic(1)))
    items["cal"] = placed_bytes(place(cal_icon(), 0.62, ic(2)))
    for m in MOODS:
        items["f_" + m] = placed_bytes(place(face_icon(m), 0.68, ic(3)))
    items["umb"] = placed_bytes(place(umbrella_icon(), 0.75, (129, 7)))
    items["heart"] = placed_bytes(place(heart_icon(), 0.85, (C160[3][0] + 63, C160[3][1] + 23)))
    for b in range(4):
        items["wifi%d" % b] = placed_bytes(place(wifi_icon(b), 0.62, (10, 8)))
    big, meta = big_digits(40, 3, 7)
    items.update(big)
    items["bigm"] = meta
    items["R10"] = font_bytes(LR, 10, FULL)
    items["R9"] = font_bytes(LR, 9, FULL)
    items["B11"] = font_bytes(LB, 11, FULL)
    items["B12"] = font_bytes(LB, 12, FULL)
    items["B13"] = font_bytes(LB, 13, FULL)
    items["SEC"] = font_bytes(UB, 16, "0123456789-")
    write_pack(items, "dash160.bin")


def main():
    pack240()
    pack160()


if __name__ == "__main__":
    main()
