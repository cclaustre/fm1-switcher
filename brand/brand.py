"""Switcher's identity: logo, banner, boot splash, brand board.

Run:  python brand.py      (Pillow; Windows' Bahnschrift font)
Writes, next to this file:
  logo.png        the mark and the name, on transparent
  logo-mark.svg   the mark alone (five slots, one picked)
  banner.png      1280 x 640, GitHub's social preview size
  splash.png      240 x 240, the FM-1's boot screen as drawn on the device
  board.png       the identity on one page
and ../launcher/launcher_app/splash_img.inc: splash.png for the device (palette + run lengths),
and ../tests/usbkey-s3/splash/splash_art.inc: the mark and two fonts for the copy screen (the chip's).

The idea: in the library every firmware has its own colour, taken from its fingerprint.
The mark is five of those colour slots, one pulled out: the one you play.
"""

import os
from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
FONT = "C:/Windows/Fonts/bahnschrift.ttf"

INK = (10, 10, 14)        # the library's background (app.c C_BG)
CARD = (22, 22, 30)       # its cards (C_CARD)
ROW = (32, 32, 42)        # the selected row (C_ROW)
WHITE = (255, 255, 255)
GRAY = (150, 150, 162)
OK = (90, 220, 140)       # app.c C_OK
WARN = (250, 200, 70)     # C_WARN
ERR = (250, 90, 70)       # C_ERR
HUES = (200, 265, 330, 35, 145)   # the mark's five slots, top to bottom
PICK = 2                           # the one pulled out


def accent(h):
    """A firmware's colour as app.c accent() makes it, from a hue."""
    v, m = 245, 80
    c, sector, f = v - m, h // 60, h % 60
    x = c * ((60 - f) if sector & 1 else f) // 60
    r, g, b = [(c, x, 0), (x, c, 0), (0, c, x), (0, x, c), (x, 0, c), (c, 0, x)][sector]
    return (r + m, g + m, b + m)


def font(size, style="Bold SemiCondensed"):
    f = ImageFont.truetype(FONT, size)
    f.set_variation_by_name(style)
    return f


def mark(d, x, y, s):
    """The mark at x, y (top left), s = pixels per unit. 70 x 54 units."""
    bw, bh, gap, out = 56, 8, 3.5, 12
    for i, h in enumerate(HUES):
        yy = y + i * (bh + gap) * s
        xx = x + (out * s if i == PICK else 0)
        d.rounded_rectangle((xx, yy, xx + bw * s, yy + bh * s), radius=bh * s / 2, fill=accent(h))
    i = PICK                                           # the picked slot: a white ring
    yy, xx, o = y + i * (bh + gap) * s, x + out * s, 1.6 * s
    d.rounded_rectangle((xx - o, yy - o, xx + bw * s + o, yy + bh * s + o), radius=bh * s / 2 + o,
                        outline=WHITE, width=max(1, round(1.2 * s)))
    return 70 * s, 54 * s


def spaced(d, xy, text, f, fill, track, anchor_center=False):
    """Text with letter spacing (track px); xy = left top, or centre top."""
    w = sum(d.textlength(ch, font=f) for ch in text) + track * (len(text) - 1)
    x, y = xy
    if anchor_center:
        x -= w / 2
    for ch in text:
        d.text((x, y), ch, font=f, fill=fill)
        x += d.textlength(ch, font=f) + track
    return w


def splash():
    """The boot screen, drawn 4x then scaled down (smooth edges)."""
    k = 4
    im = Image.new("RGB", (240 * k, 240 * k), INK)
    d = ImageDraw.Draw(im)
    s = 1.45 * k
    mw, mh = 70 * s, 54 * s
    mark(d, (240 * k - mw) / 2 - 6 * s, 34 * k, s)
    spaced(d, (120 * k, 132 * k), "SWITCHER", font(40 * k), WHITE, 3 * k, True)
    spaced(d, (120 * k, 182 * k), "Many firmwares. One FM-1.", font(14 * k, "Regular"), GRAY, 0, True)
    return im.resize((240, 240), Image.LANCZOS)


def logo():
    k = 2
    im = Image.new("RGBA", (900 * k, 220 * k), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    s = 3.2 * k
    mark(d, 20 * k, 24 * k, s)
    spaced(d, (280 * k, 48 * k), "SWITCHER", font(120 * k), WHITE, 8 * k)
    return im.resize((900, 220), Image.LANCZOS)


def banner():
    k = 2
    im = Image.new("RGB", (1280 * k, 640 * k), INK)
    d = ImageDraw.Draw(im)
    s = 4.6 * k
    mark(d, 130 * k, 196 * k, s)
    spaced(d, (530 * k, 210 * k), "SWITCHER", font(130 * k), WHITE, 9 * k)
    spaced(d, (536 * k, 372 * k), "Many firmwares. One FM-1.", font(44 * k, "Regular"), GRAY, 0)
    spaced(d, (536 * k, 440 * k), "An internal mod: pick a firmware from the keys, no computer.",
           font(26 * k, "Light"), (110, 110, 122), 0)
    for i in range(16):                                 # a row of slots along the foot
        h = (i * 67 + 200) % 360
        d.rounded_rectangle(((64 + i * 72) * k, 580 * k, (64 + i * 72 + 60) * k, 588 * k), radius=4 * k,
                            fill=accent(h))
    return im.resize((1280, 640), Image.LANCZOS)


def mark_svg():
    bw, bh, gap, out = 56, 8, 3.5, 12
    parts = ['<svg xmlns="http://www.w3.org/2000/svg" viewBox="-2 -2 74 58" width="296" height="232">']
    for i, h in enumerate(HUES):
        r, g, b = accent(h)
        x = out if i == PICK else 0
        parts.append(f'<rect x="{x}" y="{i * (bh + gap)}" width="{bw}" height="{bh}" rx="{bh / 2}" '
                     f'fill="#{r:02X}{g:02X}{b:02X}"/>')
    y = PICK * (bh + gap)
    parts.append(f'<rect x="{out - 1.6}" y="{y - 1.6}" width="{bw + 3.2}" height="{bh + 3.2}" rx="{bh / 2 + 1.6}" '
                 'fill="none" stroke="#FFFFFF" stroke-width="1.2"/>')
    parts.append("</svg>")
    return "\n".join(parts) + "\n"


def board(sp, lg, bn):
    im = Image.new("RGB", (1600, 1180), (244, 242, 238))
    d = ImageDraw.Draw(im)
    t, b, r = font(40), font(24, "SemiBold"), font(20, "Regular")
    d.text((60, 40), "SWITCHER  identity", font=t, fill=INK)
    d.text((60, 92), "Every firmware has its colour. The mark: five slots, one pulled out, the one you play.",
           font=r, fill=(70, 70, 80))
    panel = Image.new("RGB", (900, 260), INK)
    panel.paste(lg, (0, 20), lg)
    im.paste(panel, (60, 140))
    d.text((1010, 140), "Boot screen (on the FM-1, 2x)", font=b, fill=INK)
    im.paste(sp.resize((480, 480), Image.NEAREST), (1010, 180))
    d.text((60, 430), "Colours", font=b, fill=INK)
    sw = [("Ink", INK), ("Card", CARD), ("Row", ROW), ("White", WHITE), ("Gray", GRAY),
          ("OK", OK), ("Wait", WARN), ("Error", ERR)] + [(f"Slot {h}°", accent(h)) for h in HUES]
    for i, (n, c) in enumerate(sw):
        x, y = 60 + (i % 7) * 128, 470 + (i // 7) * 120
        d.rounded_rectangle((x, y, x + 112, y + 64), radius=8, fill=c, outline=(200, 198, 192))
        d.text((x, y + 70), n, font=font(17, "SemiBold"), fill=INK)
        d.text((x, y + 90), "#%02X%02X%02X" % c, font=font(15, "Regular"), fill=(90, 90, 100))
    d.text((60, 830), "Type: Bahnschrift (Windows), DIN-like", font=b, fill=INK)
    d.text((60, 866), "SWITCHER", font=font(56), fill=INK)
    d.text((360, 878), "Bold SemiCondensed, tracked: the name", font=r, fill=(70, 70, 80))
    d.text((60, 940), "Many firmwares. One FM-1.", font=font(30, "Regular"), fill=INK)
    d.text((470, 946), "Regular: tagline and text", font=r, fill=(70, 70, 80))
    d.text((1010, 690), "Banner (GitHub preview)", font=b, fill=INK)
    im.paste(bn.resize((540, 270), Image.LANCZOS), (1010, 730))
    d.text((60, 1040), "On the device the library keeps its colours: ink background, each firmware's own hue,",
           font=r, fill=(70, 70, 80))
    d.text((60, 1068), "green / amber / red for done / wait / error.", font=r, fill=(70, 70, 80))
    return im


def splash_inc(sp, path):
    """splash.png as a palette (RGB565 by the RGB macro) and runs: count-1 (0..255), then the colour's index."""
    q = sp.quantize(colors=32, method=Image.Quantize.MEDIANCUT, dither=Image.Dither.NONE)
    pal = q.getpalette()[:32 * 3]
    px = list(q.get_flattened_data() if hasattr(q, "get_flattened_data") else q.getdata())
    runs = []
    i = 0
    while i < len(px):
        j = i
        while j + 1 < len(px) and px[j + 1] == px[i] and j - i < 255:
            j += 1
        runs += [j - i, px[i]]
        i = j + 1
    with open(path, "w", newline="\n") as f:
        f.write("/* SPDX-License-Identifier: MPL-2.0 */\n")
        f.write("/* The boot screen (brand/splash.png), made by brand/brand.py: do not edit. 240 x 240 pixels,\n"
                " * row by row, as runs: count - 1, then the colour's index in splash_pal. */\n")
        f.write("static const uint16_t splash_pal[32] = {\n")
        for k in range(32):
            f.write(f"    RGB({pal[k * 3]}, {pal[k * 3 + 1]}, {pal[k * 3 + 2]}),\n")
        f.write("};\n")
        f.write(f"static const uint8_t splash_rle[{len(runs)}] = {{\n")
        for k in range(0, len(runs), 24):
            f.write("    " + ", ".join(str(v) for v in runs[k:k + 24]) + ",\n")
        f.write("};\n")
    return len(runs)


# The copy screen: the chip draws it on the FM-1 while it writes the flash (tests/usbkey-s3/splash/splash.c).
# The mark in whole pixels (bars 7:1 as in mark(), 1.125 px a unit), the picked bar in the firmware's colour.
BAR_W, BAR_H, BAR_GAP, BAR_OUT = 63, 9, 4, 14
RING_O, RING_T, RING_M = 1.8, 1.35, 2        # the white ring: offset from the bar, width; its mask's margin
TITLE_CHARS = " !%-./0123456789:ABCDEFGHIJKLMNOPQRSTUVWXYZ_"
# The device's glyphs come from Barlow Semi Condensed (SIL OFL 1.1, as the launcher's fonts), not Bahnschrift: a
# Windows font, not ours to ship as a glyph set. Barlow is DIN-like too.
BARLOW = os.path.join(HERE, "..", "launcher", "fm1-base", "assets", "fonts", "BarlowSemiCondensed-%s.ttf")


def barlow(weight, size):
    return ImageFont.truetype(BARLOW % weight, size)


def mask4(w, h, paint, k=8):
    """A 4-bit alpha mask, w x h, painted at k times the size then scaled down."""
    im = Image.new("L", (w * k, h * k), 0)
    paint(ImageDraw.Draw(im), k)
    return [round(v * 15 / 255) for v in im.resize((w, h), Image.BOX).getdata()]


def glyphs(f, chars):
    """Each character's ink, cropped: (advance, x, y from the pen at the ascender, w, h, 4-bit pixels)."""
    asc, desc = f.getmetrics()
    out = []
    for ch in chars:
        pad = 4
        im = Image.new("L", (int(f.getlength(ch)) + 3 * pad, asc + desc + 2 * pad), 0)
        ImageDraw.Draw(im).text((pad, pad), ch, font=f, fill=255)      # anchor "la": left, ascender
        bb = im.getbbox()
        adv = round(f.getlength(ch))
        if bb is None:
            out.append((adv, 0, 0, 0, 0, []))
            continue
        px = [round(v * 15 / 255) for v in im.crop(bb).getdata()]
        out.append((adv, bb[0] - pad, bb[1] - pad, bb[2] - bb[0], bb[3] - bb[1], px))
    return out, asc


def c_bytes(f, name, nib):
    """4-bit values, two a byte, high nibble first."""
    nib = list(nib) + [0] * (len(nib) & 1)
    b = [(nib[i] << 4) | nib[i + 1] for i in range(0, len(nib), 2)]
    f.write(f"static const uint8_t {name}[{len(b)}] = {{\n")
    for k in range(0, len(b), 20):
        f.write("    " + ", ".join(f"0x{v:02X}" for v in b[k:k + 20]) + ",\n")
    f.write("};\n")
    return len(b)


def c_font(f, name, ttf, chars):
    g, asc = glyphs(ttf, chars)
    px, table = [], []
    for adv, x, y, w, h, p in g:
        table.append(f"{{{adv}, {w}, {h}, {x}, {y}, {len(px)}}}")
        px += p
    f.write(f"#define {name.upper()}_ASCENT {asc}\n")
    f.write(f"static const glyph_t {name}_g[{len(g)}] = {{\n")
    for k in range(0, len(table), 6):
        f.write("    " + ", ".join(table[k:k + 6]) + ",\n")
    f.write("};\n")
    return len(g) * 8 + c_bytes(f, f"{name}_px", px)


def rgb565(c):
    r, g, b = c
    return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3


def copy_screen_inc(path):
    bar = mask4(BAR_W, BAR_H, lambda d, k: d.rounded_rectangle((0, 0, BAR_W * k - 1, BAR_H * k - 1),
                                                                 radius=BAR_H * k / 2, fill=255))
    rw, rh = BAR_W + 2 * RING_M, BAR_H + 2 * RING_M
    o = RING_M - RING_O
    ring = mask4(rw, rh, lambda d, k: d.rounded_rectangle((o * k, o * k, (rw - o) * k - 1, (rh - o) * k - 1),
                                                           radius=(BAR_H / 2 + RING_O) * k, outline=255,
                                                           width=round(RING_T * k)))
    with open(path, "w", newline="\n") as f:
        f.write("/* SPDX-License-Identifier: MPL-2.0 */\n")
        f.write("/* The copy screen's art (splash.c), made by brand/brand.py: do not edit. Alpha masks of 4 bits, two\n"
                " * pixels a byte, high nibble first, row by row. The fonts: Barlow Semi Condensed Bold 30 and SemiBold\n"
                " * 18 (SIL OFL 1.1, launcher/fm1-base/assets/fonts), each character's ink cropped:\n"
                " * {advance, w, h, x, y from the pen at the line's ascender, first pixel}. */\n")
        f.write(f"#define MARK_BAR_W {BAR_W}\n#define MARK_BAR_H {BAR_H}\n#define MARK_BAR_GAP {BAR_GAP}\n"
                f"#define MARK_BAR_OUT {BAR_OUT}\n#define MARK_PICK {PICK}\n#define MARK_RING_M {RING_M}\n")
        f.write("static const uint16_t mark_rgb[5] = {" +
                ", ".join(f"0x{rgb565(accent(h)):04X}" for h in HUES) + "};   /* the picked one: the firmware's */\n")
        n = c_bytes(f, "mark_bar", bar) + c_bytes(f, "mark_ring", ring) + 10
        f.write(f'static const char title_chars[] = "{TITLE_CHARS}";\n')
        n += len(TITLE_CHARS) + 1 + c_font(f, "title", barlow("Bold", 30), TITLE_CHARS)
        n += c_font(f, "text", barlow("SemiBold", 18), "".join(chr(c) for c in range(32, 127)))
    return n


if __name__ == "__main__":
    sp, lg, bn = splash(), logo(), banner()
    sp.save(os.path.join(HERE, "splash.png"))
    lg.save(os.path.join(HERE, "logo.png"))
    bn.save(os.path.join(HERE, "banner.png"))
    with open(os.path.join(HERE, "logo-mark.svg"), "w", newline="\n") as f:
        f.write(mark_svg())
    board(sp, lg, bn).save(os.path.join(HERE, "board.png"))
    n = splash_inc(sp, os.path.join(HERE, "..", "launcher", "launcher_app", "splash_img.inc"))
    print(f"splash_img.inc: {n} bytes of runs")
    n = copy_screen_inc(os.path.join(HERE, "..", "tests", "usbkey-s3", "splash", "splash_art.inc"))
    print(f"splash_art.inc: {n} bytes")
