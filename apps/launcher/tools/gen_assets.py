#!/usr/bin/env python3
"""Generate the launcher assets (apps/launcher/assets.c).

* 32x32 app icons as 8-bit alpha masks.  The launcher blends them (white by
  default) onto the app's tile colour at run time, so one mask works for any
  tile colour and theme.
* Anti-aliased digits for the big home-screen clock, rendered from DejaVu
  Sans Condensed (Bitstream Vera licence, apps/launcher/LICENSE-dejavu.txt;
  downloaded into build/fontsrc on first use), also 8-bit alpha masks.

Everything is drawn with PIL at 8x supersampling and box-filtered down.

    python3 apps/launcher/tools/gen_assets.py            # writes assets.c
    python3 apps/launcher/tools/gen_assets.py --preview build/apps/assets.png
"""
import argparse
import os
import sys

from PIL import Image, ImageDraw

SS = 8                     # supersampling factor
ICON = 32
HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(os.path.dirname(HERE), "assets.c")


def canvas(w, h):
    img = Image.new("L", (w * SS, h * SS), 0)
    return img, ImageDraw.Draw(img)


def S(v):
    return int(round(v * SS))


def down(img, w, h):
    return img.resize((w, h), Image.BOX)


def line(d, pts, width, fill=255):
    """Poly-line with round caps/joins (coordinates in output pixels)."""
    p = [(S(x), S(y)) for x, y in pts]
    d.line(p, fill=fill, width=S(width), joint="curve")
    r = S(width) / 2
    for x, y in p:
        d.ellipse((x - r, y - r, x + r, y + r), fill=fill)


def arc(d, cx, cy, rx, ry, a0, a1, width, fill=255, caps=True):
    import math
    box = (S(cx - rx), S(cy - ry), S(cx + rx), S(cy + ry))
    d.arc(box, a0, a1, fill=fill, width=S(width))
    # PIL draws the stroke inside the bbox: centre line is at r - width/2.
    if caps:
        r = S(width) / 2
        for a in (a0, a1):
            t = math.radians(a)
            x = S(cx) + (S(rx) - r) * math.cos(t)
            y = S(cy) + (S(ry) - r) * math.sin(t)
            d.ellipse((x - r, y - r, x + r, y + r), fill=fill)


def rrect(d, x0, y0, x1, y1, r, fill=255, outline=None, width=0):
    d.rounded_rectangle((S(x0), S(y0), S(x1), S(y1)), radius=S(r), fill=fill if outline is None else None,
                        outline=outline, width=S(width) if width else 0)


# ----------------------------------------------------------------- icons ----
def icon_settings():
    import math
    img, d = canvas(ICON, ICON)
    cx = cy = 16
    teeth, r_out, r_in = 8, 14.5, 11.0
    pts = []
    for i in range(teeth * 4):
        a = 2 * math.pi * i / (teeth * 4) + math.pi / (teeth * 4)
        r = r_out if (i % 4) in (0, 1) else r_in
        pts.append((S(cx + r * math.cos(a)), S(cy + r * math.sin(a))))
    d.polygon(pts, fill=255)
    d.ellipse((S(cx - 11.5), S(cy - 11.5), S(cx + 11.5), S(cy + 11.5)), fill=255)
    d.ellipse((S(cx - 5), S(cy - 5), S(cx + 5), S(cy + 5)), fill=0)
    return down(img, ICON, ICON)


def icon_files():
    img, d = canvas(ICON, ICON)
    rrect(d, 2, 6, 14, 12, 2)                         # tab
    rrect(d, 2, 9, 30, 27, 3)                         # body
    d.rectangle((S(4), S(13), S(28), S(14)), fill=0)  # fold line
    return down(img, ICON, ICON)


def icon_about():
    img, d = canvas(ICON, ICON)
    d.ellipse((S(2), S(2), S(30), S(30)), fill=255)
    d.ellipse((S(14), S(7), S(18), S(11)), fill=0)
    rrect(d, 14, 13.5, 18, 25, 1.5, fill=0)
    rrect(d, 11.5, 13.5, 18, 15.5, 1, fill=0)
    rrect(d, 11.5, 23, 20.5, 25, 1, fill=0)
    return down(img, ICON, ICON)


def icon_system():
    img, d = canvas(ICON, ICON)
    rrect(d, 7, 7, 25, 25, 3)
    d.rectangle((S(11), S(11), S(21), S(21)), fill=0)
    rrect(d, 13, 13, 19, 19, 1)
    for i in range(4):
        p = 9.5 + i * 4.3
        for (x0, y0, x1, y1) in ((p - 1, 2, p + 1, 7), (p - 1, 25, p + 1, 30), (2, p - 1, 7, p + 1),
                                 (25, p - 1, 30, p + 1)):
            d.rectangle((S(x0), S(y0), S(x1), S(y1)), fill=255)
    return down(img, ICON, ICON)


def icon_music():
    img, d = canvas(ICON, ICON)
    d.ellipse((S(3), S(21), S(13), S(29)), fill=255)
    d.ellipse((S(18), S(18), S(28), S(26)), fill=255)
    d.rectangle((S(10.5), S(6), S(13), S(25)), fill=255)
    d.rectangle((S(25.5), S(3), S(28), S(22)), fill=255)
    d.polygon([(S(10.5), S(6)), (S(28), S(2)), (S(28), S(7.5)), (S(10.5), S(11.5))], fill=255)
    return down(img, ICON, ICON)


def icon_terminal():
    img, d = canvas(ICON, ICON)
    rrect(d, 2, 4, 30, 28, 4)
    rrect(d, 4.5, 8.5, 27.5, 25.5, 2, fill=0)
    line(d, [(8, 12.5), (13, 16.5), (8, 20.5)], 2.6)
    line(d, [(16, 21), (23, 21)], 2.6)
    return down(img, ICON, ICON)


def icon_ssh():
    img, d = canvas(ICON, ICON)
    # key: ring + shaft + teeth
    d.ellipse((S(2), S(8), S(18), S(24)), fill=255)
    d.ellipse((S(6.5), S(12.5), S(13.5), S(19.5)), fill=0)
    d.rectangle((S(15), S(14), S(30), S(18)), fill=255)
    d.rectangle((S(21), S(18), S(24), S(23)), fill=255)
    d.rectangle((S(26.5), S(18), S(29.5), S(25)), fill=255)
    return down(img, ICON, ICON)


def icon_wifi():
    img, d = canvas(ICON, ICON)
    for r in (13, 8.5):
        arc(d, 16, 26, r + 1.5, r + 1.5, 225, 315, 3.2)
    d.ellipse((S(13), S(23), S(19), S(29)), fill=255)
    return down(img, ICON, ICON)


def icon_bluetooth():
    img, d = canvas(ICON, ICON)
    line(d, [(9, 10), (22, 21), (16, 27), (16, 5), (22, 11), (9, 22)], 2.8)
    return down(img, ICON, ICON)


def icon_clock():
    img, d = canvas(ICON, ICON)
    d.ellipse((S(2), S(2), S(30), S(30)), fill=255)
    d.ellipse((S(5), S(5), S(27), S(27)), fill=0)
    line(d, [(16, 8.5), (16, 16), (21.5, 19)], 2.6)
    return down(img, ICON, ICON)


def icon_game():
    img, d = canvas(ICON, ICON)
    rrect(d, 1, 9, 31, 25, 7)
    d.rectangle((S(7), S(15.5), S(14), S(18.5)), fill=0)
    d.rectangle((S(9), S(13.5), S(12), S(20.5)), fill=0)
    d.ellipse((S(20), S(12.5), S(24), S(16.5)), fill=0)
    d.ellipse((S(23.5), S(17), S(27.5), S(21)), fill=0)
    return down(img, ICON, ICON)


def icon_globe():
    img, d = canvas(ICON, ICON)
    d.ellipse((S(2), S(2), S(30), S(30)), fill=255)
    d.ellipse((S(4.5), S(4.5), S(27.5), S(27.5)), fill=0)
    d.ellipse((S(10), S(3), S(22), S(29)), fill=255)
    d.ellipse((S(12.5), S(5.5), S(19.5), S(26.5)), fill=0)
    d.rectangle((S(3), S(15), S(29), S(17)), fill=255)
    d.rectangle((S(15), S(3), S(17), S(29)), fill=255)
    return down(img, ICON, ICON)


def icon_python():
    """The Python REPL prompt ">>>" with a cursor (not the Python logo)."""
    img, d = canvas(ICON, ICON)
    for x in (2.5, 10, 17.5):
        line(d, [(x, 11), (x + 4.5, 16), (x, 21)], 2.6)
    line(d, [(24.5, 21), (29.5, 21)], 2.6)
    return down(img, ICON, ICON)


def icon_camera():
    """Camera body with a viewfinder bump and a lens ring."""
    img, d = canvas(ICON, ICON)
    rrect(d, 2, 9, 30, 27, 4)
    d.polygon([(S(10), S(10)), (S(12.5), S(5.5)), (S(19.5), S(5.5)), (S(22), S(10))], fill=255)
    d.ellipse((S(9), S(11), S(23), S(25)), fill=0)
    d.ellipse((S(11.5), S(13.5), S(20.5), S(22.5)), fill=255)
    d.ellipse((S(13.5), S(15.5), S(18.5), S(20.5)), fill=0)
    d.ellipse((S(24.5), S(11.5), S(27.5), S(14.5)), fill=0)
    return down(img, ICON, ICON)


def icon_level():
    """Bubble level seen from above: ring, centre mark, the bubble off centre."""
    img, d = canvas(ICON, ICON)
    d.ellipse((S(2), S(2), S(30), S(30)), fill=255)
    d.ellipse((S(4.8), S(4.8), S(27.2), S(27.2)), fill=0)
    d.ellipse((S(10.5), S(10.5), S(21.5), S(21.5)), fill=255)
    d.ellipse((S(12.3), S(12.3), S(19.7), S(19.7)), fill=0)
    line(d, [(16, 6), (16, 9)], 1.6)
    line(d, [(16, 23), (16, 26)], 1.6)
    line(d, [(6, 16), (9, 16)], 1.6)
    line(d, [(23, 16), (26, 16)], 1.6)
    d.ellipse((S(16.5), S(8), S(23.5), S(15)), fill=255)
    return down(img, ICON, ICON)


def icon_recorder():
    """Studio microphone: capsule in its cradle on a stand."""
    img, d = canvas(ICON, ICON)
    d.arc((S(6.5), S(6), S(25.5), S(25)), 0, 180, fill=255, width=int(S(2.6)))
    d.rectangle((S(10), S(2), S(22), S(15.5)), fill=0)
    rrect(d, 11, 2, 21, 20.5, 5)
    line(d, [(16, 24), (16, 29)], 2.6)
    line(d, [(10.5, 29), (21.5, 29)], 2.6)
    return down(img, ICON, ICON)


def icon_remote():
    """Remote control, upright, with the waves above it."""
    img, d = canvas(ICON, ICON)
    rrect(d, 10, 11, 22, 30.5, 3.5)
    d.ellipse((S(14), S(13.5), S(18), S(17.5)), fill=0)
    for y in (20, 24):
        for x in (12.8, 17):
            d.rectangle((S(x), S(y), S(x + 2.2), S(y + 1.8)), fill=0)
    arc(d, 16, 11.5, 6.5, 6.5, 218, 322, 1.9)
    arc(d, 16, 11.5, 10.5, 10.5, 218, 322, 1.9)
    return down(img, ICON, ICON)


ICONS = [
    ("settings", icon_settings), ("files", icon_files), ("about", icon_about), ("system", icon_system),
    ("music", icon_music), ("terminal", icon_terminal), ("ssh", icon_ssh), ("wifi", icon_wifi),
    ("bluetooth", icon_bluetooth), ("clock", icon_clock), ("game", icon_game), ("globe", icon_globe),
    ("python", icon_python), ("camera", icon_camera), ("level", icon_level),
    ("recorder", icon_recorder), ("remote", icon_remote),
]

# ---------------------------------------------------------------- digits ----
# The big home-screen clock uses DejaVu Sans Condensed (Bitstream Vera
# licence + public domain DejaVu changes: apps/launcher/LICENSE-dejavu.txt).
# The release archive is downloaded once into build/fontsrc/ and verified by
# SHA-256.  Glyphs are rendered at SS x, slightly emboldened (the book weight
# is a little thin at this size) and box-filtered down.  Every glyph gets the
# same side bearing, so the digits are proportional ("1" is narrow) and the
# launcher just places the cells next to each other.  The colon is centred
# on the digits instead of sitting on the baseline.
DEJAVU_URL = ("https://github.com/dejavu-fonts/dejavu-fonts/releases/download/version_2_37/"
              "dejavu-fonts-ttf-2.37.tar.bz2")
DEJAVU_SHA = "fa9ca4d13871dd122f61258a80d01751d603b4d3ee14095d65453b4e846e17d7"
DEJAVU_TTF = "dejavu-fonts-ttf-2.37/ttf/DejaVuSansCondensed.ttf"
FONTSRC = os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(HERE))), "build", "fontsrc")

DH = 44                    # cell height (LX_DIGIT_H)
DIGIT_BASE = 42            # baseline row in the cell (LX_DIGIT_BASE)
DIGIT_PX = 40              # height of the digits, overshoot included
EMBOLDEN = 0.375           # outline grown by this many pixels
BEARING = 1.25             # space left and right of every glyph (pixels)
COLON_BEARING = 2.0        # the colon gets a little more air


def dejavu_path():
    import hashlib
    import tarfile
    import urllib.request
    ttf = os.path.join(FONTSRC, "DejaVuSansCondensed.ttf")
    if os.path.exists(ttf):
        return ttf
    arc = os.path.join(FONTSRC, os.path.basename(DEJAVU_URL))
    if not os.path.exists(arc):
        os.makedirs(FONTSRC, exist_ok=True)
        print("downloading", DEJAVU_URL)
        with urllib.request.urlopen(DEJAVU_URL) as r:
            data = r.read()
        with open(arc, "wb") as f:
            f.write(data)
    with open(arc, "rb") as f:
        got = hashlib.sha256(f.read()).hexdigest()
    if got != DEJAVU_SHA:
        sys.exit(f"{arc}: sha256 mismatch ({got})")
    with tarfile.open(arc, "r:bz2") as t:
        data = t.extractfile(t.getmember(DEJAVU_TTF)).read()
    with open(ttf, "wb") as f:
        f.write(data)
    return ttf


def clock_font():
    """DejaVu Sans Condensed at the size where 0-9 are DIGIT_PX tall (at SS x)."""
    from PIL import ImageFont
    path = dejavu_path()
    size = 50.0 * SS
    for _ in range(12):
        f = ImageFont.truetype(path, int(round(size)))
        b = f.getbbox("0123456789", anchor="ls")
        size *= DIGIT_PX * SS / (b[3] - b[1])
    return ImageFont.truetype(path, int(round(size)))


def digit(ch, font):
    from PIL import Image
    # '-' (clock not set: "--:--") is drawn with the en dash: about as wide as
    # the ink of a digit (the minus sign is wider than a digit cell)
    glyph = "\u2013" if ch == "-" else ch
    big_w = int(font.getlength(glyph)) + 8 * SS
    img, d = canvas(big_w // SS + 1, DH)
    stroke = int(round(EMBOLDEN * SS))
    d.text((4 * SS, DIGIT_BASE * SS), glyph, font=font, fill=255, anchor="ls",
           stroke_width=stroke, stroke_fill=255)
    x0, y0, x1, y1 = img.getbbox()
    if ch in ":-":
        # centre the dots / the dash on the digits (the font puts them lower)
        top, bot = font.getbbox("0", anchor="ls")[1], 0
        mid = DIGIT_BASE * SS + (top + bot) // 2
        shift = mid - (y0 + y1) // 2
        moved = Image.new("L", img.size, 0)
        moved.paste(img.crop((0, y0, img.size[0], y1)), (0, y0 + shift))
        img = moved
    # cell = ink + BEARING on both sides, widened to whole pixels around the centre
    ink = x1 - x0
    bearing = COLON_BEARING if ch == ":" else BEARING
    cell = -(-(ink + int(2 * bearing * SS)) // SS)          # ceil, in pixels
    left = x0 - (cell * SS - ink) // 2
    img = img.crop((left, 0, left + cell * SS, DH * SS))
    return down(img, cell, DH)


# ----------------------------------------------------------- small icons ----
# 12x12 symbols for list rows (apps/about/ak_icons.c, order = AK_IC_* enum).
SM = 12
AK_OUT = os.path.join(os.path.dirname(os.path.dirname(HERE)), "about", "ak_icons.c")


def sm_folder():
    img, d = canvas(SM, SM)
    rrect(d, 0.5, 1.5, 5.5, 4.5, 1)
    rrect(d, 0.5, 3, 11.5, 10.5, 1.2)
    return down(img, SM, SM)


def _page(d):
    d.polygon([(S(1.5), S(0.5)), (S(7.5), S(0.5)), (S(10.5), S(3.5)), (S(10.5), S(11.5)), (S(1.5), S(11.5))],
              fill=255)


def sm_file():
    img, d = canvas(SM, SM)
    _page(d)
    d.polygon([(S(7), S(0.5)), (S(7), S(4)), (S(10.5), S(4))], fill=0)
    return down(img, SM, SM)


def sm_text():
    img, d = canvas(SM, SM)
    _page(d)
    for y in (4, 6.5, 9):
        d.rectangle((S(3.2), S(y), S(8.8), S(y + 1.1)), fill=0)
    return down(img, SM, SM)


def sm_audio():
    img, d = canvas(SM, SM)
    d.ellipse((S(1), S(7.5), S(5.5), S(11.5)), fill=255)
    d.ellipse((S(6.5), S(6), S(11), S(10)), fill=255)
    d.rectangle((S(4.2), S(2), S(5.5), S(9.5)), fill=255)
    d.rectangle((S(9.7), S(0.8), S(11), S(8)), fill=255)
    d.polygon([(S(4.2), S(2)), (S(11), S(0.5)), (S(11), S(3)), (S(4.2), S(4.5))], fill=255)
    return down(img, SM, SM)


def sm_image():
    img, d = canvas(SM, SM)
    rrect(d, 0.5, 1.5, 11.5, 10.5, 1.5)
    d.rectangle((S(1.8), S(2.8), S(10.2), S(9.2)), fill=0)
    d.polygon([(S(2), S(9.2)), (S(5), S(5)), (S(7), S(7.5)), (S(8.5), S(6)), (S(10.2), S(9.2))], fill=255)
    d.ellipse((S(7.6), S(3.4), S(9.4), S(5.2)), fill=255)
    return down(img, SM, SM)


def sm_archive():
    img, d = canvas(SM, SM)
    rrect(d, 1, 0.5, 11, 11.5, 1.5)
    for y in (1.5, 3.5, 5.5):
        d.rectangle((S(5), S(y), S(7), S(y + 1)), fill=0)
    d.rectangle((S(4.5), S(7), S(7.5), S(10)), fill=0)
    return down(img, SM, SM)


def sm_bin():
    img, d = canvas(SM, SM)
    _page(d)
    d.rectangle((S(3.2), S(5), S(8.8), S(9.5)), fill=0)
    return down(img, SM, SM)


def sm_up():
    img, d = canvas(SM, SM)
    line(d, [(6, 10.5), (6, 2)], 1.8)
    line(d, [(2.2, 5.6), (6, 1.8), (9.8, 5.6)], 1.8)
    return down(img, SM, SM)


def sm_display():
    import math
    img, d = canvas(SM, SM)
    d.ellipse((S(3.5), S(3.5), S(8.5), S(8.5)), fill=255)
    for i in range(8):
        a = i * math.pi / 4
        line(d, [(6 + 4.3 * math.cos(a), 6 + 4.3 * math.sin(a)), (6 + 5.3 * math.cos(a), 6 + 5.3 * math.sin(a))], 1.2)
    return down(img, SM, SM)


def sm_wifi():
    img, d = canvas(SM, SM)
    arc(d, 6, 10.5, 6.2, 6.2, 225, 315, 1.6)
    arc(d, 6, 10.5, 3.8, 3.8, 225, 315, 1.6)
    d.ellipse((S(4.9), S(9.2), S(7.1), S(11.4)), fill=255)
    return down(img, SM, SM)


def sm_bt():
    img, d = canvas(SM, SM)
    line(d, [(3, 3.8), (8.7, 8.4), (6, 11), (6, 1), (8.7, 3.6), (3, 8.2)], 1.3)
    return down(img, SM, SM)


def sm_sound():
    img, d = canvas(SM, SM)
    d.polygon([(S(0.5), S(4)), (S(3), S(4)), (S(6), S(1)), (S(6), S(11)), (S(3), S(8)), (S(0.5), S(8))], fill=255)
    arc(d, 6.5, 6, 2.7, 2.7, 300, 60, 1.3)
    arc(d, 6.5, 6, 5.0, 5.0, 300, 60, 1.3)
    return down(img, SM, SM)


def sm_ssh():
    img, d = canvas(SM, SM)
    rrect(d, 0.5, 1, 11.5, 11, 1.5)
    d.rectangle((S(1.6), S(2.6), S(10.4), S(9.9)), fill=0)
    line(d, [(3, 4.2), (5, 6), (3, 7.8)], 1.1)
    line(d, [(6.2, 8.2), (9, 8.2)], 1.1)
    return down(img, SM, SM)


def sm_power():
    img, d = canvas(SM, SM)
    rrect(d, 0.5, 3, 10.5, 10, 1.3)
    d.rectangle((S(1.7), S(4.2), S(9.3), S(8.8)), fill=0)
    d.rectangle((S(2.6), S(5.1), S(6.5), S(7.9)), fill=255)
    d.rectangle((S(10.5), S(5), S(11.7), S(8)), fill=255)
    return down(img, SM, SM)


def sm_clock():
    img, d = canvas(SM, SM)
    d.ellipse((S(0.5), S(0.5), S(11.5), S(11.5)), fill=255)
    d.ellipse((S(1.8), S(1.8), S(10.2), S(10.2)), fill=0)
    line(d, [(6, 3), (6, 6.2), (8.4, 7.6)], 1.2)
    return down(img, SM, SM)


def sm_storage():
    img, d = canvas(SM, SM)
    d.polygon([(S(2), S(0.5)), (S(8), S(0.5)), (S(10.5), S(3)), (S(10.5), S(11.5)), (S(2), S(11.5))], fill=255)
    for x in (3.6, 5.6, 7.6):
        d.rectangle((S(x), S(1.6), S(x + 1), S(4)), fill=0)
    return down(img, SM, SM)


def sm_info():
    img, d = canvas(SM, SM)
    d.ellipse((S(0.5), S(0.5), S(11.5), S(11.5)), fill=255)
    d.ellipse((S(5.1), S(2.4), S(6.9), S(4.2)), fill=0)
    d.rectangle((S(5.2), S(5.2), S(6.8), S(9.6)), fill=0)
    return down(img, SM, SM)


def sm_plus():
    img, d = canvas(SM, SM)
    line(d, [(6, 1.5), (6, 10.5)], 1.8)
    line(d, [(1.5, 6), (10.5, 6)], 1.8)
    return down(img, SM, SM)


def sm_device():
    img, d = canvas(SM, SM)
    arc(d, 6, 6.5, 5.2, 5.2, 180, 360, 1.4, caps=False)
    rrect(d, 0.8, 6.5, 3.6, 11.5, 1)
    rrect(d, 8.4, 6.5, 11.2, 11.5, 1)
    return down(img, SM, SM)


def sm_keyboard():
    img, d = canvas(SM, SM)
    rrect(d, 0.3, 2, 11.7, 10.5, 1.5)
    for row, y in enumerate((3.4, 5.6)):
        for i in range(5):
            x = 1.6 + i * 1.85 + row * 0.6
            d.rectangle((S(x), S(y), S(x + 1.1), S(y + 1.2)), fill=0)
    d.rectangle((S(3), S(7.9), S(9), S(9.1)), fill=0)
    return down(img, SM, SM)


def sm_phone():
    img, d = canvas(SM, SM)
    rrect(d, 2.6, 0.3, 9.4, 11.7, 1.6)
    d.rectangle((S(3.8), S(1.8), S(8.2), S(9.0)), fill=0)
    d.ellipse((S(5.3), S(9.7), S(6.7), S(11.0)), fill=0)
    return down(img, SM, SM)


def sm_key():
    img, d = canvas(SM, SM)
    d.ellipse((S(0.4), S(3.0), S(6.4), S(9.0)), fill=255)
    d.ellipse((S(2.2), S(4.8), S(4.6), S(7.2)), fill=0)
    d.rectangle((S(5.6), S(5.2), S(11.6), S(6.8)), fill=255)
    d.rectangle((S(8.2), S(6.5), S(9.6), S(8.8)), fill=255)
    d.rectangle((S(10.2), S(6.5), S(11.6), S(8.0)), fill=255)
    return down(img, SM, SM)


def sm_remote():
    """Remote control with the waves above it."""
    img, d = canvas(SM, SM)
    d.rounded_rectangle((S(3.2), S(4.0), S(8.8), S(11.8)), S(1.2), fill=255)
    d.ellipse((S(5.1), S(5.2), S(6.9), S(7.0)), fill=0)
    for y in (8.0, 9.8):
        for x in (4.4, 6.4):
            d.rectangle((S(x), S(y), S(x + 1.1), S(y + 0.9)), fill=0)
    arc(d, 6, 5.6, 5.2, 5.2, 225, 315, 1.2)
    return down(img, SM, SM)


SMALL = [("folder", sm_folder), ("file", sm_file), ("text", sm_text), ("audio", sm_audio),
         ("image", sm_image), ("archive", sm_archive), ("bin", sm_bin), ("up", sm_up),
         ("display", sm_display), ("wifi", sm_wifi), ("bt", sm_bt), ("sound", sm_sound), ("ssh", sm_ssh),
         ("power", sm_power), ("clock", sm_clock), ("storage", sm_storage), ("info", sm_info),
         ("plus", sm_plus), ("device", sm_device), ("keyboard", sm_keyboard),
         ("phone", sm_phone), ("key", sm_key), ("remote", sm_remote)]


def write_small(path):
    imgs = [(n, f()) for n, f in SMALL]
    src = ["/* Generated by apps/launcher/tools/gen_assets.py -- do not edit. */",
           "/* 12x12 alpha masks for list rows, indexed by AK_IC_* (1-based). */",
           '#include "appkit.h"', ""]
    for n, img in imgs:
        src.append(c_array(f"ak_ic_{n}", img).replace("const u8", "static const u8"))
    src.append("const u8 *const ak_icon_masks[] = {")
    src.append("    0,")
    for n, _ in imgs:
        src.append(f"    ak_ic_{n},")
    src.append("};")
    src.append(f"const int ak_icon_mask_count = {len(imgs) + 1};")
    with open(path, "w") as f:
        f.write("\n".join(src) + "\n")
    print("wrote", path)
    return imgs


DIGITS = "0123456789:-"
GLYPH_NAMES = {":": "colon", "-": "minus"}


# ---------------------------------------------------------------- output ----
def c_array(name, img):
    data = list(img.tobytes())
    out = [f"const u8 {name}[{len(data)}] = {{"]
    w = img.size[0]
    for i in range(0, len(data), w):
        out.append("    " + ",".join(str(v) for v in data[i:i + w]) + ",")
    out.append("};")
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview", help="write a PNG preview of every asset")
    ap.add_argument("-o", "--output", default=OUT)
    a = ap.parse_args()

    with open(os.path.join(os.path.dirname(HERE), "assets.h")) as f:
        hdr = f.read()
    for name, val in (("LX_DIGIT_H", DH), ("LX_DIGIT_BASE", DIGIT_BASE)):
        if f"#define {name}" not in hdr or int(hdr.split(f"#define {name}")[1].split()[0]) != val:
            sys.exit(f"assets.h: {name} must be {val}")
    icons = [(n, f()) for n, f in ICONS]
    font = clock_font()
    digits = [(c, digit(c, font)) for c in DIGITS]

    src = ["/* Generated by apps/launcher/tools/gen_assets.py -- do not edit. */",
           "/* Clock digits: DejaVu Sans Condensed glyphs. Copyright (c) 2003 by Bitstream, Inc.;",
           " * DejaVu changes are in the public domain. Bitstream Vera licence:",
           " * apps/launcher/LICENSE-dejavu.txt */",
           '#include "assets.h"', ""]
    for n, img in icons:
        src.append(c_array(f"lx_icon_{n}", img))
    src.append("const lx_icon_t lx_icons[] = {")
    for n, _ in icons:
        src.append(f'    {{ "{n}", lx_icon_{n} }},')
    src.append("};")
    src.append(f"const int lx_icon_count = {len(icons)};")
    src.append("")
    for c, img in digits:
        nm = GLYPH_NAMES.get(c, c)
        src.append(c_array(f"lx_digit_{nm}", img))
    src.append("const lx_glyph_t lx_digits[] = {")
    for c, img in digits:
        nm = GLYPH_NAMES.get(c, c)
        src.append(f"    {{ '{c}', {img.size[0]}, lx_digit_{nm} }},")
    src.append("};")
    src.append(f"const int lx_digit_count = {len(digits)};")
    with open(a.output, "w") as f:
        f.write("\n".join(src) + "\n")
    print("wrote", a.output)
    smalls = write_small(AK_OUT)

    if a.preview:
        scale = 4
        W = max(len(icons) * 36, sum(img.size[0] + 4 for _, img in digits)) + 4
        prev = Image.new("RGB", (W, 100), (20, 24, 32))
        x = 4
        for _, img in icons:
            tile = Image.new("RGB", (32, 32), (40, 110, 200))
            tile.paste((255, 255, 255), (0, 0), img)
            prev.paste(tile, (x, 4))
            x += 36
        x = 4
        for _, img in digits:
            prev.paste((240, 240, 240), (x, 46), img)
            x += img.size[0] + 4
        sm = Image.new("RGB", (len(smalls) * 16 + 4, 16), (20, 24, 32))
        for i, (_, img) in enumerate(smalls):
            sm.paste((230, 230, 230), (4 + i * 16, 2), img)
        prev2 = Image.new("RGB", (max(W, sm.size[0]), 118), (20, 24, 32))
        prev2.paste(prev, (0, 0))
        prev2.paste(sm, (0, 100))
        prev, W = prev2, prev2.size[0]
        prev = prev.resize((W * scale, 118 * scale), Image.NEAREST)
        prev.save(a.preview)
        print("preview", a.preview)


if __name__ == "__main__":
    sys.exit(main())
