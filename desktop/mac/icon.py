#!/usr/bin/env python3
"""The desktop app's icon, from the Android app's own drawing: res/drawable/ic_launcher_foreground.xml on the colour of
res/values/ic_launcher_background.xml, in the form each system asks for. Python's own library alone, so that it runs on
any machine and in CI.

  python3 desktop/mac/icon.py fpvDROID.icns                       the Mac's: bundle.sh makes it anew each time
  python3 desktop/mac/icon.py desktop/windows/fpvdroid.ico        Windows': kept in the repository, for building there
  python3 desktop/mac/icon.py --png 256 desktop/linux/fpvdroid.png     needs no Python. Linux' the same way.
  python3 desktop/mac/icon.py --plate 0.8 --png 512 look.png      one size, with the Mac's margin, to look at

After a change to the drawing, run the second and the third.
"""
import argparse
import math
import re
import struct
import xml.etree.ElementTree as ET
import zlib
from pathlib import Path

RES = Path(__file__).resolve().parents[2] / "android/app/src/main/res"
ANDROID = "{http://schemas.android.com/apk/res/android}"

# Apple's template for macOS: of 1024, a square of 824 with round corners, and clear around it. On Windows and Linux an
# icon fills its square.
MAC_PLATE = 824 / 1024
CORNER = 185.4 / 824
# Android shows the middle 72 of the drawing's 108
SEEN = 72 / 108
ROWS = 8  # lines a pixel is cut into; across, what a shape covers of a pixel is worked out exactly


def polygons(data):
    """An Android path (M, L, C, Z, all absolute) as polygons, its curves as short lines."""
    out, now = [], []
    words = re.findall(r"[MLCZ]|-?[\d.]+", data)
    at, command = 0, None
    while at < len(words):
        if words[at].isalpha():
            command = words[at]
            at += 1
        if command == "Z":
            out.append(now)
            now = []
            continue
        n = 6 if command == "C" else 2
        p = [float(w) for w in words[at:at + n]]
        at += n
        if command == "M":
            now = [(p[0], p[1])]
            command = "L"
        elif command == "L":
            now.append((p[0], p[1]))
        else:
            (x0, y0), steps = now[-1], 12
            for i in range(1, steps + 1):
                t = i / steps
                a, b, c, d = (1 - t) ** 3, 3 * t * (1 - t) ** 2, 3 * t * t * (1 - t), t ** 3
                now.append((a * x0 + b * p[0] + c * p[2] + d * p[4], a * y0 + b * p[1] + c * p[3] + d * p[5]))
    if now:
        raise ValueError("an open path: " + data)
    return out


def outline(polygon, width):
    """The two edges of a closed line of that width along the polygon (its corners pointed: strokeLineJoin miter)."""
    points = [p for i, p in enumerate(polygon) if math.dist(p, polygon[i - 1]) > 1e-9]
    edges = []
    for side in (width / 2, -width / 2):
        edge = []
        for i, (x, y) in enumerate(points):
            (xa, ya), (xb, yb) = points[i - 1], points[(i + 1) % len(points)]
            la, lb = math.hypot(x - xa, y - ya), math.hypot(xb - x, yb - y)
            nx, ny = (y - ya) / la + (yb - y) / lb, (xa - x) / la + (x - xb) / lb  # both sides' normals, added up
            k = side * 2 / (nx * nx + ny * ny)
            edge.append((x + nx * k, y + ny * k))
        edges.append(edge)
    return edges


def coverage(shape, size):
    """How much of each pixel the polygons cover (even-odd): {row: [0..1] * size}."""
    rows = {}
    for polygon in shape:
        for i, (x1, y1) in enumerate(polygon):
            x0, y0 = polygon[i - 1]
            if y0 == y1:
                continue
            lo, hi = sorted((y0, y1))
            for k in range(max(0, math.ceil(lo * ROWS - 0.5)), min(size * ROWS, math.ceil(hi * ROWS - 0.5))):
                y = (k + 0.5) / ROWS
                rows.setdefault(k, []).append(x0 + (x1 - x0) * (y - y0) / (y1 - y0))
    out = {}
    for k, xs in rows.items():
        line = out.setdefault(k // ROWS, [0.0] * size)
        xs.sort()
        for a, b in zip(xs[::2], xs[1::2]):
            a, b = max(a, 0.0), min(b, float(size))
            if b <= a:
                continue
            first, last = int(a), min(int(b), size - 1)
            if first == last:
                line[first] += (b - a) / ROWS
                continue
            line[first] += (first + 1 - a) / ROWS
            for x in range(first + 1, last):
                line[x] += 1 / ROWS
            line[last] += (b - last) / ROWS
    return out


def colour(text):
    v = text.lstrip("#")
    a = int(v[:2], 16) / 255 if len(v) == 8 else 1.0
    return tuple(int(v[-6 + 2 * i:len(v) - 4 + 2 * i], 16) for i in range(3)), a


def shapes(size, plate_share):
    """What is drawn, bottom first: (polygons in pixels, colour, alpha)."""
    edge = size * (1 - plate_share) / 2
    r, a, b = size * plate_share * CORNER, edge, size - edge
    turn = [(math.cos(math.pi / 2 * i / 32), math.sin(math.pi / 2 * i / 32)) for i in range(33)]
    plate = ([(b - r + r * c, a + r - r * s) for c, s in turn] + [(a + r - r * s, a + r - r * c) for c, s in turn] +
             [(a + r - r * c, b - r + r * s) for c, s in turn] + [(b - r + r * s, b - r + r * c) for c, s in turn])
    background = ET.parse(RES / "values/ic_launcher_background.xml").getroot().find("color").text
    yield [plate], *colour(background)
    root = ET.parse(RES / "drawable/ic_launcher_foreground.xml").getroot()
    whole = float(root.get(ANDROID + "viewportWidth"))
    scale = size * plate_share / (whole * SEEN)

    def place(polygon):
        return [(size / 2 + (x - whole / 2) * scale, size / 2 + (y - whole / 2) * scale) for x, y in polygon]

    for path in root.iter("path"):
        drawn = polygons(path.get(ANDROID + "pathData"))
        if fill := path.get(ANDROID + "fillColor"):
            yield [place(p) for p in drawn], *colour(fill)
        if stroke := path.get(ANDROID + "strokeColor"):
            width = float(path.get(ANDROID + "strokeWidth"))
            for p in drawn:
                yield [place(e) for e in outline(p, width)], *colour(stroke)


def png(size, plate_share=1.0):
    px = [[0.0, 0.0, 0.0, 0.0] for _ in range(size * size)]  # the colour times the alpha, and the alpha
    for shape, rgb, alpha in shapes(size, plate_share):
        for y, line in coverage(shape, size).items():
            for x, covered in enumerate(line):
                if covered <= 0:
                    continue
                a = min(covered, 1.0) * alpha
                p = px[y * size + x]
                for i in range(3):
                    p[i] = p[i] * (1 - a) + rgb[i] * a
                p[3] = p[3] * (1 - a) + a
    raw = bytearray()
    for y in range(size):
        raw.append(0)
        for r, g, b, a in px[y * size:(y + 1) * size]:
            raw += bytes(min(255, round(c / a)) for c in (r, g, b)) if a > 0 else b"\0\0\0"
            raw.append(min(255, round(a * 255)))

    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    head = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", head) + chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
            chunk(b"IEND", b""))


# An .icns' names for its PNGs: 16, 32, 128, 256 and 512 points, each at one and at two pixels a point
KINDS = {b"icp4": 16, b"icp5": 32, b"ic07": 128, b"ic08": 256, b"ic09": 512,
         b"ic11": 32, b"ic12": 64, b"ic13": 256, b"ic14": 512, b"ic10": 1024}


def icns():
    made = {size: png(size, MAC_PLATE) for size in sorted(set(KINDS.values()))}
    body = b"".join(kind + struct.pack(">I", 8 + len(made[size])) + made[size] for kind, size in KINDS.items())
    return b"icns" + struct.pack(">I", 8 + len(body)) + body


def ico(sizes=(16, 20, 24, 32, 40, 48, 64, 128, 256)):
    """What Windows shows at 100 to 200 %: the title bar's and the taskbar's sizes, and Explorer's."""
    made = [png(size) for size in sizes]
    at = 6 + 16 * len(made)
    head = struct.pack("<HHH", 0, 1, len(made))
    for size, data in zip(sizes, made):
        head += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), at)  # (256 is written as 0)
        at += len(data)
    return head + b"".join(made)


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("--png", type=int, metavar="SIZE", help="a PNG of that size")
    p.add_argument("--plate", type=float, default=1.0, metavar="SHARE", help="how much of the PNG the square takes")
    p.add_argument("out", help="....icns, ....ico, or with --png a .png")
    a = p.parse_args()
    out = Path(a.out)
    if a.png:
        data = png(a.png, a.plate)
    elif out.suffix in (".icns", ".ico"):
        data = icns() if out.suffix == ".icns" else ico()
    else:
        p.error("an .icns, an .ico, or --png SIZE")
    out.write_bytes(data)


if __name__ == "__main__":
    main()
