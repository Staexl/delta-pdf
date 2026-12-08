"""Draws the Delta PDF icon from vector geometry (no raster upscaling) and writes assets/delta-pdf.ico.

  python assets/make_icon.py          # writes delta-pdf.ico and preview/ (PNG, not embedded)

The mark follows the existing Delta PDF extension icon (ui/icons): a dark navy rounded square, a hollow white
delta circled by a tilted orbit ring with a gold bead, and a coral badge with a white page at the bottom right.
Each size is drawn directly at 8x-16x supersampling and reduced with LANCZOS. Small sizes get their own
simplified geometry (heavier strokes, no bead, bigger badge) so they stay legible instead of turning to mush.
Sizes: 16, 20, 24, 32, 40, 48, 64, 128, 256. Needs Pillow and numpy.
"""
import math
import os
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]


def tier(size):
    return 0 if size <= 20 else 1 if size <= 32 else 2


def vgrad(ss, c0, c1, y0, y1, scale):
    ys = (np.arange(ss, dtype=np.float32) + 0.5) / scale
    t = np.clip((ys - y0) / (y1 - y0), 0, 1)[:, None, None]
    c0, c1 = np.array(c0, np.float32), np.array(c1, np.float32)
    arr = np.broadcast_to(c0 + (c1 - c0) * t, (ss, ss, 3))
    return Image.fromarray(arr.astype(np.uint8)).convert('RGBA')


def ellipse_points(cx, cy, a, b, angle, t0, t1, n=480):
    pts = []
    ca, sa = math.cos(angle), math.sin(angle)
    for i in range(n + 1):
        t = t0 + (t1 - t0) * i / n
        x, y = a * math.cos(t), b * math.sin(t)
        pts.append((cx + x * ca - y * sa, cy + x * sa + y * ca))
    return pts


def stroke(mask, pts, width, scale):
    """Filled outline of a polyline stroke (offset along normals) plus round caps: smooth at any width."""
    d = ImageDraw.Draw(mask)
    h = width / 2.0
    left, right = [], []
    for i, (x, y) in enumerate(pts):
        a, b = pts[max(i - 1, 0)], pts[min(i + 1, len(pts) - 1)]
        dx, dy = b[0] - a[0], b[1] - a[1]
        n = math.hypot(dx, dy) or 1
        nx, ny = -dy / n, dx / n
        left.append(((x + nx * h) * scale, (y + ny * h) * scale))
        right.append(((x - nx * h) * scale, (y - ny * h) * scale))
    d.polygon(left + right[::-1], fill=255)
    r = h * scale
    for x, y in (pts[0], pts[-1]):
        d.ellipse([x * scale - r, y * scale - r, x * scale + r, y * scale + r], fill=255)


def render(size):
    tr = tier(size)
    ss = size * (16 if size <= 48 else 8 if size <= 128 else 4)
    s = ss / 128.0  # design box is 128 units

    # --- dark rounded square with a soft top-left glow
    ys, xs = np.mgrid[0:ss, 0:ss].astype(np.float32)
    x, y = (xs + .5) / s, (ys + .5) / s
    glow = np.clip(1 - np.hypot(x - 40, y - 24) / 95.0, 0, 1)[..., None] ** 1.3
    base = np.clip((y - 6) / 116.0, 0, 1)[..., None]
    top, bot, hi = np.array([30, 52, 84], np.float32), np.array([13, 26, 45], np.float32), np.array([66, 98, 140], np.float32)
    rgb = top + (bot - top) * base
    rgb = rgb + (hi - rgb) * glow * 0.75
    img = Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8)).convert('RGBA')
    sq = Image.new('L', (ss, ss), 0)
    ImageDraw.Draw(sq).rounded_rectangle([6 * s, 6 * s, 122 * s, 122 * s], radius=24 * s, fill=255)
    rim = Image.new('L', (ss, ss), 0)
    ImageDraw.Draw(rim).rounded_rectangle([6 * s, 6 * s, 122 * s, 122 * s], radius=24 * s, outline=255, width=max(1, int(1.4 * s)))
    img.putalpha(sq)
    rim_layer = Image.new('RGBA', (ss, ss), (120, 160, 210, 70 if tr == 2 else 0))
    rim_layer.putalpha(rim.point(lambda v: v * (70 if tr == 2 else 0) // 255))
    img = Image.alpha_composite(img, rim_layer)

    # --- orbit ring geometry (tilted ellipse)
    if tr == 0:
        ring = dict(cx=58, cy=72, a=48, b=17, ang=-math.radians(10), w=7.5)
        apex, bl, br, hole = (56, 16), (12, 90), (100, 90), ((56, 56), (37, 82), (75, 82))
    elif tr == 1:
        ring = dict(cx=64, cy=74, a=51, b=18, ang=-math.radians(10), w=5.5)
        apex, bl, br, hole = (64, 30), (30, 94), (98, 94), ((64, 62), (46, 85), (82, 85))
    else:
        ring = dict(cx=64, cy=74, a=51, b=18, ang=-math.radians(10), w=4.2)
        apex, bl, br, hole = (64, 38), (34, 91), (94, 91), ((64, 62), (50, 83), (78, 83))

    def ring_layer(t0, t1, col_a, col_b):
        m = Image.new('L', (ss, ss), 0)
        stroke(m, ellipse_points(ring['cx'], ring['cy'], ring['a'], ring['b'], ring['ang'], t0, t1), ring['w'], s)
        lay = vgrad(ss, col_a, col_b, 50, 100, s)
        lay.putalpha(m)
        return lay

    # back half of the ring (upper arc), behind the delta
    img = Image.alpha_composite(img, ring_layer(math.pi, 2 * math.pi, (150, 176, 212), (120, 150, 192)))

    # --- delta (outer triangle minus inner triangle), vertical white -> pale blue gradient
    dm = Image.new('L', (ss, ss), 0)
    dd = ImageDraw.Draw(dm)
    dd.polygon([(apex[0] * s, apex[1] * s), (br[0] * s, br[1] * s), (bl[0] * s, bl[1] * s)], fill=255)
    dd.polygon([(hole[0][0] * s, hole[0][1] * s), (hole[2][0] * s, hole[2][1] * s), (hole[1][0] * s, hole[1][1] * s)], fill=0)
    dl = vgrad(ss, (250, 253, 255), (150, 186, 244), apex[1], bl[1], s)
    dl.putalpha(dm)
    img = Image.alpha_composite(img, dl)

    # front half of the ring (lower arc), in front of the delta
    img = Image.alpha_composite(img, ring_layer(0, math.pi, (176, 198, 228), (112, 142, 186)))

    # --- gold bead where the ring ends (medium and large only)
    if tr >= 1:
        bx, by, br_ = (101, 76, 4.6) if tr == 2 else (101, 75, 5.5)
        bm = Image.new('L', (ss, ss), 0)
        ImageDraw.Draw(bm).ellipse([(bx - br_) * s, (by - br_) * s, (bx + br_) * s, (by + br_) * s], fill=255)
        bl_ = vgrad(ss, (236, 204, 130), (176, 134, 66), by - br_, by + br_, s)
        bl_.putalpha(bm)
        img = Image.alpha_composite(img, bl_)

    # --- coral badge with a white page
    if tr == 0:
        cx, cy, ro, ri = 95, 95, 29, 24
    elif tr == 1:
        cx, cy, ro, ri = 97, 97, 28, 23
    else:
        cx, cy, ro, ri = 101, 101, 25.5, 21
    badge = Image.new('RGBA', (ss, ss), (0, 0, 0, 0))
    bd = ImageDraw.Draw(badge)
    bd.ellipse([(cx - ro) * s, (cy - ro) * s, (cx + ro) * s, (cy + ro) * s], fill=(10, 20, 36, 255))
    inner = vgrad(ss, (240, 126, 120), (222, 92, 92), cy - ri, cy + ri, s)
    im_ = Image.new('L', (ss, ss), 0)
    ImageDraw.Draw(im_).ellipse([(cx - ri) * s, (cy - ri) * s, (cx + ri) * s, (cy + ri) * s], fill=255)
    inner.putalpha(im_)
    badge = Image.alpha_composite(badge, inner)
    k = ri / 21.0
    pw, ph, cut = 14 * k, 18 * k, 5.2 * k
    px0, py0 = cx - pw / 2, cy - ph / 2 + 0.3 * k
    page = [(px0, py0), (px0 + pw - cut, py0), (px0 + pw, py0 + cut), (px0 + pw, py0 + ph), (px0, py0 + ph)]
    ImageDraw.Draw(badge).polygon([(p[0] * s, p[1] * s) for p in page], fill=(255, 255, 255, 255))
    if tr >= 1:
        fold = [(px0 + pw - cut, py0), (px0 + pw - cut, py0 + cut), (px0 + pw, py0 + cut)]
        ImageDraw.Draw(badge).polygon([(p[0] * s, p[1] * s) for p in fold], fill=(246, 178, 172, 255))
    img = Image.alpha_composite(img, badge)
    return img.resize((size, size), Image.LANCZOS)


def main():
    out = os.path.join(HERE, 'preview')
    os.makedirs(out, exist_ok=True)
    images = [render(n) for n in SIZES]
    for n, im in zip(SIZES, images):
        im.save(os.path.join(out, f'icon-{n}.png'))
    # contact sheet: each size shown at its real size and magnified 4x (nearest) on a light and a dark ground
    sheet = Image.new('RGBA', (1100, 340), (40, 40, 44, 255))
    x = 10
    for n, im in zip(SIZES, images):
        if n <= 64:
            sheet.paste(im, (x, 10), im)
            big = im.resize((n * 4, n * 4), Image.NEAREST)
            sheet.paste(big, (x, 90), big)
            x += n * 4 + 12 if n * 4 > 80 else 92
    sheet.save(os.path.join(out, 'sheet.png'))
    images[-1].save(os.path.join(HERE, 'delta-pdf.ico'), format='ICO', sizes=[(n, n) for n in SIZES], append_images=images[:-1])
    print('wrote', os.path.join(HERE, 'delta-pdf.ico'))


if __name__ == '__main__':
    main()
