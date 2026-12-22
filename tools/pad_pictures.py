#!/usr/bin/env python3
"""RACiT 12/20: the HUD's controller pictures for the other pads (stdlib only).

The game's hud.tp has five pictures of a DualShock 3: the four SIXAXIS tilt pictures (records 99..102 in Tools of
Destruction, 97..100 in Quest for Booty; 128x128: roll forward, tilt left, tilt right, roll back) and a plain pad
silhouette (record 175 / 172, 64x64). src/patches/prompts.cpp swaps them for these, drawn here at 4x in the game's
style (white body, black outline, black arrows) for each prompt set:

    src/res/prompts/pads_<set>.png   2304x512 RGBA: four 512x512 tilt cells, then the 256x256 silhouette at x 2048

Usage: python -I tools/pad_pictures.py [OUTDIR]   (default src/res/prompts). Writes only the four PNGs.
Coordinates below are in the game's 128-texel units; every picture is drawn with 3x3 samples a pixel.
"""
import math
import os
import struct
import sys
import zlib

S = 4                 # 128 units -> 512 pixels
SS = 3                # samples per pixel per axis
WHITE, BLACK = (250, 250, 250), (0, 0, 0)
OUTLINE = 1.15        # outline width (units), drawn inside each shape


# ---- shapes: signed distance (negative inside) and a bounding box --------------------------------------------------
def circle(cx, cy, r):
    return (lambda x, y: math.hypot(x - cx, y - cy) - r), (cx - r, cy - r, cx + r, cy + r)


def ellipse(cx, cy, rx, ry):
    def d(x, y):
        k = math.hypot((x - cx) / rx, (y - cy) / ry)
        return (k - 1.0) * min(rx, ry)
    return d, (cx - rx, cy - ry, cx + rx, cy + ry)


def capsule(ax, ay, bx, by, r):
    vx, vy = bx - ax, by - ay
    ll = vx * vx + vy * vy

    def d(x, y):
        t = max(0.0, min(1.0, ((x - ax) * vx + (y - ay) * vy) / ll)) if ll else 0.0
        return math.hypot(x - ax - t * vx, y - ay - t * vy) - r
    return d, (min(ax, bx) - r, min(ay, by) - r, max(ax, bx) + r, max(ay, by) + r)


def rrect(x0, y0, x1, y1, r):
    cx, cy, hx, hy = (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2 - r, (y1 - y0) / 2 - r

    def d(x, y):
        qx, qy = abs(x - cx) - hx, abs(y - cy) - hy
        return math.hypot(max(qx, 0), max(qy, 0)) + min(max(qx, qy), 0) - r
    return d, (x0, y0, x1, y1)


def union(*shapes):
    fs = [s[0] for s in shapes]
    box = (min(s[1][0] for s in shapes), min(s[1][1] for s in shapes), max(s[1][2] for s in shapes), max(s[1][3] for s in shapes))
    return (lambda x, y: min(f(x, y) for f in fs)), box


def plus(cx, cy, arm, half):
    return union(rrect(cx - arm, cy - half, cx + arm, cy + half, 0.8), rrect(cx - half, cy - arm, cx + half, cy + arm, 0.8))


# ---- the pads: body (union) + details (shape, fill) ----------------------------------------------------------------
def pad(kind):
    det = []
    G1, G2, DARK = (222, 222, 222), (196, 196, 196), (70, 70, 74)
    if kind == "xbox":
        body = union(ellipse(64, 52, 40, 14), circle(36, 58, 16), circle(92, 58, 16), capsule(36, 60, 25, 84, 12.5),
                     capsule(92, 60, 103, 84, 12.5), capsule(42, 62, 86, 62, 11))
        det += [(circle(40, 55, 8.5), G2), (circle(40, 55, 5.5), G1)]                      # left stick (high)
        det += [(plus(52, 69, 6.5, 2.4), G1)]                                               # d-pad
        det += [(circle(77, 69, 7.5), G2), (circle(77, 69, 4.8), G1)]                       # right stick (low)
        for (x, y) in ((88, 49.5), (82.5, 55), (93.5, 55), (88, 60.5)):                     # Y X B A
            det += [(circle(x, y, 3.2), G1)]
        det += [(circle(64, 47, 4.2), G1), (circle(58.5, 56, 1.6), G2), (circle(69.5, 56, 1.6), G2)]   # guide, view, menu
    elif kind == "switch":
        body = union(ellipse(64, 52, 41, 12.5), circle(35, 57, 15), circle(93, 57, 15), capsule(35, 59, 28, 88, 11.5),
                     capsule(93, 59, 100, 88, 11.5), capsule(42, 61, 86, 61, 10.5))
        det += [(circle(40, 54, 8), G2), (circle(40, 54, 5.2), G1)]
        det += [(plus(52, 68, 6.2, 2.3), G1)]
        det += [(circle(77, 68, 7.2), G2), (circle(77, 68, 4.6), G1)]
        for (x, y) in ((88, 48.5), (82.5, 54), (93.5, 54), (88, 59.5)):                     # X Y A B
            det += [(circle(x, y, 3.1), G1)]
        det += [(rrect(51, 46.5, 55, 48, 0.4), G2), (plus(75, 47.2, 2.1, 0.75), G2)]       # - and +
        det += [(circle(69.5, 55, 2.0), G2), (rrect(57, 53.2, 60.6, 56.8, 0.4), G2)]       # home, capture
    else:   # ps4 / ps5
        wide = kind == "ps5"
        body = union(capsule(36, 53, 92, 53, 15.5 if wide else 14.5), capsule(36, 58, 27 if wide else 29, 86, 13 if wide else 12.5),
                     capsule(92, 58, 101 if wide else 99, 86, 13 if wide else 12.5), capsule(44, 64, 84, 64, 10))
        if wide:   # the DualSense's black middle
            det += [(rrect(42, 60, 86, 74, 6), DARK)]
        det += [(rrect(51 if wide else 53, 41, 77 if wide else 75, 56 if wide else 55, 2.5), G1)]   # touchpad
        det += [(plus(36, 54, 6.5, 2.4), G1)]
        for (x, y) in ((92, 47.5), (86.5, 53.5), (97.5, 53.5), (92, 59.5)):
            det += [(circle(x, y, 3.1), G1)]
        det += [(circle(51, 68, 7.5), G2), (circle(51, 68, 4.8), G1), (circle(77, 68, 7.5), G2), (circle(77, 68, 4.8), G1)]
        det += [(circle(64, 66, 2.6), G2)]                                                  # PS button
    return body, det


# ---- the arrows (black, as the game's): an elliptic arc with a head -------------------------------------------------
def arc(cx, cy, rx, ry, t0, t1, w):
    """Distance to the arc t0..t1 (degrees, y down) of an ellipse, as a stroke of width w; returns shape and ends."""
    n = 64
    pts = [(cx + rx * math.cos(math.radians(t0 + (t1 - t0) * i / n)), cy + ry * math.sin(math.radians(t0 + (t1 - t0) * i / n)))
           for i in range(n + 1)]
    segs = [capsule(pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1], w / 2) for i in range(n)]
    return union(*segs), pts


def head(tip, back, size):
    """A filled triangle pointing from `back` to `tip`."""
    dx, dy = tip[0] - back[0], tip[1] - back[1]
    L = math.hypot(dx, dy) or 1.0
    ux, uy = dx / L, dy / L
    bx, by = tip[0] - ux * size, tip[1] - uy * size
    p = [tip, (bx - uy * size * 0.62, by + ux * size * 0.62), (bx + uy * size * 0.62, by - ux * size * 0.62)]

    def d(x, y):
        inside, best = True, 1e9
        for i in range(3):
            (ax, ay), (cx2, cy2) = p[i], p[(i + 1) % 3]
            ex, ey = cx2 - ax, cy2 - ay
            t = max(0.0, min(1.0, ((x - ax) * ex + (y - ay) * ey) / (ex * ex + ey * ey)))
            best = min(best, math.hypot(x - ax - t * ex, y - ay - t * ey))
            if (ex * (y - ay) - ey * (x - ax)) * (1 if (p[1][0] - p[0][0]) * (p[2][1] - p[0][1]) - (p[1][1] - p[0][1]) * (p[2][0] - p[0][0]) > 0 else -1) < 0:
                inside = False
        return -best if inside else best
    xs, ys = [q[0] for q in p], [q[1] for q in p]
    return d, (min(xs), min(ys), max(xs), max(ys))


def arrows(which):
    """(behind the pad, in front of it) for tilt picture 0..3."""
    W, H = 3.6, 9.0

    def tip_head(pts):   # the head just past the arc's end, along its last direction
        (ex, ey), (px, py) = pts[-1], pts[-5]
        L = math.hypot(ex - px, ey - py) or 1.0
        return head((ex + (ex - px) / L * 6.5, ey + (ey - py) / L * 6.5), (px, py), H)
    if which in (0, 3):   # roll: a tall loop around the pad's middle; 0 head low left pointing up, 3 head high left pointing down
        cx, cy, rx, ry = 72, 56, 9, 35
        if which == 0:
            back, _ = arc(cx, cy, rx, ry, 180, 290, W)             # upper left, behind the pad
            front, pts = arc(cx, cy, rx, ry, -70, 140, W)          # right side and bottom, in front; ends low left
        else:
            back, _ = arc(cx, cy, rx, ry, 70, 180, W)              # lower left, behind
            front, pts = arc(cx, cy, rx, ry, 70, -140, W)          # right side and top, in front; ends high left
        return [back], [front, tip_head(pts)]
    # tilt: an arc over the pad from inside its far side, ending in a head at the left (1) or the right (2)
    if which == 1:
        a, pts = arc(70, 44, 40, 27, 18, -160, W)
    else:
        a, pts = arc(58, 44, 40, 27, 162, 340, W)
    return [], [a, tip_head(pts)]


# ---- raster ----------------------------------------------------------------------------------------------------
def render(size, layers):
    """layers: list of (shape, fill, outline?) painted in order; returns RGBA bytes size x size."""
    k = 128.0 / size
    acc = [[0.0, 0.0, 0.0, 0.0] for _ in range(size * size)]
    offs = [((i + 0.5) / SS, (j + 0.5) / SS) for j in range(SS) for i in range(SS)]
    for (f, box), fill, outline in layers:
        x0, y0 = max(0, int(box[0] / k) - 2), max(0, int(box[1] / k) - 2)
        x1, y1 = min(size, int(box[2] / k) + 3), min(size, int(box[3] / k) + 3)
        for py in range(y0, y1):
            row = py * size
            for px in range(x0, x1):
                cr = cg = cb = ca = 0.0
                for ox, oy in offs:
                    dd = f((px + ox) * k, (py + oy) * k)
                    if dd >= 0:
                        continue
                    c = BLACK if (outline and dd > -OUTLINE) else fill
                    cr += c[0]; cg += c[1]; cb += c[2]; ca += 1
                if not ca:
                    continue
                a = ca / (SS * SS)
                p = acc[row + px]
                col = (cr / ca, cg / ca, cb / ca)
                for i in range(3):
                    p[i] = col[i] * a + p[i] * (1 - a)
                p[3] = a + p[3] * (1 - a)
    out = bytearray(size * size * 4)
    for i, p in enumerate(acc):
        out[i * 4:i * 4 + 4] = bytes((int(p[0] + 0.5), int(p[1] + 0.5), int(p[2] + 0.5), int(p[3] * 255 + 0.5)))
    return out


def write_png(path, w, h, rgba):
    raw = b"".join(b"\0" + bytes(rgba[y * w * 4:(y + 1) * w * 4]) for y in range(h))
    ch = lambda t, d: struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + ch(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) + ch(b"IDAT", zlib.compress(raw, 9)) + ch(b"IEND", b""))


def main():
    outdir = sys.argv[1] if len(sys.argv) > 1 else os.path.join("src", "res", "prompts")
    for kind in ("ps4", "ps5", "xbox", "switch"):
        body, det = pad(kind)
        pad_layers = [(body, WHITE, True)] + [(s, c, True) for s, c in det]
        W, H = 2048 + 256, 512
        sheet = bytearray(W * H * 4)
        for t in range(4):
            back, front = arrows(t)
            cell = render(512, [(s, BLACK, False) for s in back] + pad_layers + [(s, BLACK, False) for s in front])
            for y in range(512):
                sheet[(y * W + t * 512) * 4:(y * W + t * 512 + 512) * 4] = cell[y * 2048:(y + 1) * 2048]
        # the silhouette: the body alone, white, no outline, fitted into 64x64 like the game's (~54 of 64 wide)
        bf = body[0]
        small = (lambda x, y: bf((x - 64) * 1.12 + 64, (y - 66) * 1.12 + 66) / 1.12, (0, 0, 128, 128))
        sil = render(256, [(small, WHITE, False)])
        for y in range(256):
            sheet[(y * W + 2048) * 4:(y * W + 2048 + 256) * 4] = sil[y * 1024:(y + 1) * 1024]
        p = os.path.join(outdir, "pads_%s.png" % kind)
        write_png(p, W, H, sheet)
        print(p)


if __name__ == "__main__":
    main()
