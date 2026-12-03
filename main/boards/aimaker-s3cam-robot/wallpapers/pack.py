# Dong goi anh nen man hinh cho -> wallpapers.bin (nhung vao firmware Robot V2).
# Anh goc: Unsplash (picsum.photos/id/<id>), giay phep Unsplash: dung tu do, ke ca thuong mai.
# Chay: python3 pack.py <thu muc anh goc p<id>.jpg>
import io, os, struct, sys
from PIL import Image, ImageEnhance
SRC = sys.argv[1]
HERE = os.path.dirname(os.path.abspath(__file__))
# id firmware, ten hien tren web, id anh Unsplash/picsum
WALLS = [("aurora", "Cực quang", 1022), ("jellyfish", "Đại dương", 1069), ("fjord", "Vịnh núi", 1015),
         ("sunset", "Hoàng hôn", 110), ("waterfall", "Thác nước", 1039), ("city", "Thành phố", 1067),
         ("flowers", "Hoa tím", 152), ("desert", "Sa mạc", 184), ("canyon", "Hẻm núi", 1016),
         ("earth", "Vũ trụ", 1002)]
lut = [round(255 * (i / 255) ** 1.15) for i in range(256)]   # man TFT hien nhat: toi bot vung sang
blobs = []
for wid, name, pid in WALLS:
    im = Image.open(os.path.join(SRC, f"p{pid}.jpg")).convert("RGB")
    s = min(im.size); l, t = (im.width - s) // 2, (im.height - s) // 2
    im = im.crop((l, t, l + s, t + s)).resize((240, 240), Image.LANCZOS)
    im = ImageEnhance.Color(im).enhance(1.15).point(lut * 3)
    im.save(os.path.join(HERE, f"{wid}.jpg"), quality=86)   # ban xem truoc
    b = io.BytesIO(); im.save(b, "JPEG", quality=86, optimize=True, progressive=False)
    blobs.append((wid, name, b.getvalue()))
# "WPK1", so anh, roi moi anh: id[16] ten[32] offset u32 size u32; sau do la du lieu JPEG
hdr = b"WPK1" + struct.pack("<I", len(blobs))
off = len(hdr) + len(blobs) * 56
table, data = b"", b""
for wid, name, jpg in blobs:
    table += wid.encode().ljust(16, b"\0") + name.encode().ljust(32, b"\0") + struct.pack("<II", off + len(data), len(jpg))
    data += jpg
open(os.path.join(HERE, "wallpapers.bin"), "wb").write(hdr + table + data)
print(len(blobs), "anh,", len(hdr + table + data) // 1024, "KB")
