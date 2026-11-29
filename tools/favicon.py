#!/usr/bin/env python3
# Draws main/favicon.ico: a TV with a play mark, in the menus' colours, at 16 and 32 px.
# Usage: tools/favicon.py main/favicon.ico
import struct
import sys

ACCENT = (0x4F, 0xC3, 0xF7)
SCREEN = (0x0F, 0x12, 0x16)
SS = 8  # samples per pixel each way, for smooth edges


def in_round_rect(x, y, x0, y0, x1, y1, r):
    if not (x0 <= x <= x1 and y0 <= y <= y1):
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def in_triangle(x, y, a, b, c):
    def side(p, q):
        return (q[0] - p[0]) * (y - p[1]) - (q[1] - p[1]) * (x - p[0])
    s = (side(a, b), side(b, c), side(c, a))
    return all(v >= 0 for v in s) or all(v <= 0 for v in s)


# in units of the icon's size (0..1)
def colour_at(u, v):
    if in_round_rect(u, v, 0.03, 0.12, 0.97, 0.76, 0.12):
        if in_round_rect(u, v, 0.12, 0.21, 0.88, 0.67, 0.05):
            if in_triangle(u, v, (0.40, 0.30), (0.40, 0.58), (0.65, 0.44)):
                return ACCENT
            return SCREEN
        return ACCENT
    if 0.44 <= u <= 0.56 and 0.76 <= v <= 0.86:
        return ACCENT  # the neck
    if in_round_rect(u, v, 0.25, 0.84, 0.75, 0.94, 0.05):
        return ACCENT  # the foot
    return None


def image(n):
    rows = []
    for y in range(n):
        row = []
        for x in range(n):
            r = g = b = a = 0
            for sy in range(SS):
                for sx in range(SS):
                    c = colour_at((x + (sx + 0.5) / SS) / n, (y + (sy + 0.5) / SS) / n)
                    if c:
                        r, g, b, a = r + c[0], g + c[1], b + c[2], a + 1
            row.append((r // a, g // a, b // a, 255 * a // (SS * SS)) if a else (0, 0, 0, 0))
        rows.append(row)
    return rows


def bmp_entry(n):
    px = image(n)
    head = struct.pack("<IiiHHIIiiII", 40, n, 2 * n, 1, 32, 0, 0, 0, 0, 0, 0)
    body = b"".join(bytes((b, g, r, a)) for row in reversed(px) for (r, g, b, a) in row)
    mask = bytes(((n + 31) // 32) * 4 * n)  # all zero: the alpha channel decides
    return head + body + mask


sizes = (16, 32)
blobs = [bmp_entry(n) for n in sizes]
out = struct.pack("<HHH", 0, 1, len(sizes))
offset = 6 + 16 * len(sizes)
for n, blob in zip(sizes, blobs):
    out += struct.pack("<BBBBHHII", n, n, 0, 0, 1, 32, len(blob), offset)
    offset += len(blob)
out += b"".join(blobs)
with open(sys.argv[1], "wb") as f:
    f.write(out)
