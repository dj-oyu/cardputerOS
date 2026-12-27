#!/usr/bin/env python3
"""Make the pictures of tests/host/image and PIL's scaled references (box filter)."""
import os
import sys
from PIL import Image, ImageDraw

out = sys.argv[1]
os.makedirs(out, exist_ok=True)


def scene(w, h, mode="RGB"):
    im = Image.new("RGB", (w, h))
    d = ImageDraw.Draw(im)
    for y in range(0, h, max(1, h // 64)):
        d.rectangle([0, y, w, y + h // 64], fill=(y * 255 // h, 128, 255 - y * 255 // h))
    d.ellipse([w // 5, h // 5, w * 3 // 5, h * 4 // 5], fill=(240, 200, 40))
    d.rectangle([w * 3 // 5, h // 3, w * 9 // 10, h * 2 // 3], fill=(30, 220, 120))
    return im.convert(mode) if mode != "RGB" else im


def ref(name, im, size):
    im = im.convert("RGBA")
    bg = Image.new("RGBA", im.size, (0, 0, 0, 255))
    flat = Image.alpha_composite(bg, im).convert("RGB")
    if size[0] > flat.size[0]:
        r = flat.resize(size, Image.NEAREST)
    else:
        r = flat.resize(size, Image.BOX)
    open(os.path.join(out, f"{name}.{size[0]}x{size[1]}.rgb"), "wb").write(r.tobytes())


s = scene(800, 600)
s.save(os.path.join(out, "photo.jpg"), quality=92)
ref("photo.jpg", Image.open(os.path.join(out, "photo.jpg")), (56, 42))
s.save(os.path.join(out, "prog.jpg"), quality=92, progressive=True)
ref("prog.jpg", Image.open(os.path.join(out, "prog.jpg")), (56, 42))
g = scene(256, 256, "L")
g.save(os.path.join(out, "gray.jpg"), quality=95)
ref("gray.jpg", Image.open(os.path.join(out, "gray.jpg")), (64, 64))
s2 = scene(300, 224)
s2.save(os.path.join(out, "rgb.png"))
ref("rgb.png", s2, (67, 50))
a = scene(120, 120).convert("RGBA")
px = a.load()
for y in range(120):
    for x in range(120):
        r_, g_, b_, _ = px[x, y]
        px[x, y] = (r_, g_, b_, (x * 2) % 256)
a.save(os.path.join(out, "rgba.png"))
ref("rgba.png", a, (40, 40))
p = scene(90, 90).convert("P", palette=Image.ADAPTIVE, colors=16)
p.save(os.path.join(out, "pal.png"))
ref("pal.png", p, (30, 30))
g8 = scene(200, 100, "L")
g16 = Image.frombytes("I;16", g8.size, b"".join(int(v * 257).to_bytes(2, "little") for v in g8.tobytes()))
g16.save(os.path.join(out, "gray16.png"))
assert Image.open(os.path.join(out, "gray16.png")).getpixel((0, 0)) == g8.getpixel((0, 0)) * 257
ref("gray16.png", scene(200, 100, "L"), (50, 25))
i = scene(128, 128)
i.save(os.path.join(out, "inter.png"), interlace=1)
try:
    Image.open(os.path.join(out, "inter.png")).load()
except Exception:
    pass
ref("inter.png", i, (64, 64))
b = scene(64, 48)
b.save(os.path.join(out, "pic.bmp"))
ref("pic.bmp", b, (32, 24))
f1 = scene(40, 40).convert("P", palette=Image.ADAPTIVE)
f2 = Image.new("P", (40, 40))
f1.save(os.path.join(out, "anim.gif"), save_all=True, append_images=[f2], duration=100)
ref("anim.gif", Image.open(os.path.join(out, "anim.gif")).convert("RGB"), (20, 20))
t = scene(8, 4)
t.save(os.path.join(out, "tiny.png"))
ref("tiny.png", t, (56, 28))
ref("tiny.png", t, (8, 4))
big = scene(4000, 3000)
big.save(os.path.join(out, "big.jpg"), quality=85)
ref("big.jpg", Image.open(os.path.join(out, "big.jpg")), (112, 84))
Image.new("L", (6000, 5000), 7).save(os.path.join(out, "huge.png"), optimize=False)
print(f"pictures in {out}")
