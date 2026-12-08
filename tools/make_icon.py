#!/usr/bin/env python3
"""Generate the original TermX icon as a multi-size ICO.

Artwork is drawn procedurally from geometric primitives only: a rounded
terminal window in deep blue-violet with a glowing cyan "X" (the TermX
initial) and a terminal cursor. No third-party artwork, trademark, or logo
is used, so the result is safe to ship without attribution.

Requires only the Python standard library.
"""

import os
import struct
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.normpath(os.path.join(HERE, ".."))
ICO_PATH = os.path.join(ROOT, "resources", "TermX.ico")
PREVIEW_PATH = os.path.join(ROOT, "resources", "TermX-preview.png")
SIZES = (16, 24, 32, 48, 64, 128, 256)
SS = 4  # supersampling factor for smooth edges

BG_TOP = (0x0F, 0x1A, 0x30)
BG_BOTTOM = (0x1E, 0x1B, 0x4B)
BORDER = (0x0A, 0x9E, 0xB8)
GLOW = (0x22, 0xD3, 0xEE)
TITLE_BAR = (0x1B, 0x2B, 0x4A)
SEPARATOR = (0x16, 0xA3, 0x4A)
X_START = (0x67, 0xE8, 0xF9)
X_END = (0xDB, 0xF2, 0xFF)
CURSOR = (0x22, 0xD3, 0xEE)
DOTS = [(0x22, 0xD3, 0xEE), (0x38, 0xBD, 0xF8), (0x81, 0x8C, 0xF8)]


def inside_round(x, y, x0, y0, x1, y1, r):
    if x < x0 or x > x1 or y < y0 or y > y1:
        return False
    cx = min(max(x, x0 + r), x1 - r)
    cy = min(max(y, y0 + r), y1 - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def put(buf, width, x, y, color, alpha=255):
    if x < 0 or y < 0 or x >= width or y >= width:
        return
    i = (y * width + x) * 4
    if alpha >= 255:
        buf[i:i + 4] = bytes((color[0], color[1], color[2], 255))
        return
    b = buf[i:i + 4]
    ba = b[3] / 255.0
    aa = alpha / 255.0
    oa = aa + ba * (1 - aa)
    if oa <= 0:
        return
    out = [0, 0, 0, 0]
    for c in range(3):
        out[c] = int((color[c] * aa + b[c] * ba * (1 - aa)) / oa)
    out[3] = int(oa * 255)
    buf[i:i + 4] = bytes(out)


def draw_line(buf, width, ax, ay, bx, by, half_w, color, alpha=255,
              color_end=None):
    ax, ay, bx, by = ax * SS, ay * SS, bx * SS, by * SS
    half_w *= SS
    min_x = max(0, int(min(ax, bx) - half_w - 1))
    max_x = min(width - 1, int(max(ax, bx) + half_w + 1))
    min_y = max(0, int(min(ay, by) - half_w - 1))
    max_y = min(width - 1, int(max(ay, by) + half_w + 1))
    dx, dy = bx - ax, by - ay
    length2 = dx * dx + dy * dy
    if color_end is None:
        color_end = color
    for y in range(min_y, max_y + 1):
        for x in range(min_x, max_x + 1):
            if length2 == 0:
                t = 0
            else:
                t = ((x - ax) * dx + (y - ay) * dy) / length2
                t = 0 if t < 0 else (1 if t > 1 else t)
            px, py = ax + t * dx, ay + t * dy
            if (x - px) ** 2 + (y - py) ** 2 <= half_w * half_w:
                c = tuple(int(color[i] + (color_end[i] - color[i]) * t)
                          for i in range(3))
                put(buf, width, x, y, c, alpha)


def fill_rect(buf, width, x0, y0, x1, y1, color, alpha=255):
    for y in range(max(0, int(y0 * SS)), min(width, int(y1 * SS) + 1)):
        for x in range(max(0, int(x0 * SS)), min(width, int(x1 * SS) + 1)):
            put(buf, width, x, y, color, alpha)


def render(size):
    w = size * SS
    buf = bytearray(w * w * 4)
    margin = size * 0.025
    radius = size * 0.19
    inner = size * 0.009
    large = size >= 48

    # Outer cyan glow.
    if large:
        for y in range(w):
            fy = y / SS
            for x in range(w):
                fx = x / SS
                if inside_round(fx, fy, margin - size * 0.01,
                                margin - size * 0.01,
                                size - margin + size * 0.01,
                                size - margin + size * 0.01,
                                radius + size * 0.01):
                    put(buf, w, x, y, GLOW, 55)

    # Solid border, then the gradient window body.
    for y in range(w):
        fy = y / SS
        for x in range(w):
            fx = x / SS
            if inside_round(fx, fy, margin, margin, size - margin,
                            size - margin, radius):
                put(buf, w, x, y, BORDER)
            if inside_round(fx, fy, margin + inner, margin + inner,
                            size - margin - inner, size - margin - inner,
                            radius - inner):
                t = (fx * 0.6 + fy * 0.4) / size
                color = tuple(int(BG_TOP[c] + (BG_BOTTOM[c] - BG_TOP[c]) * t)
                              for c in range(3))
                put(buf, w, x, y, color)

    body_x0, body_x1 = margin + inner, size - margin - inner

    # Title bar with accent separator and three small dots.
    if large:
        title_bottom = size * 0.26
        for y in range(w):
            fy = y / SS
            if fy < body_x0 or fy > title_bottom:
                continue
            for x in range(w):
                fx = x / SS
                if inside_round(fx, fy, body_x0, body_x0, body_x1,
                                size - body_x0, radius - inner):
                    put(buf, w, x, y, TITLE_BAR)
        for y in range(w):
            fy = y / SS
            if not (title_bottom <= fy <= title_bottom + size * 0.012):
                continue
            for x in range(w):
                fx = x / SS
                if body_x0 <= fx <= body_x1:
                    put(buf, w, x, y, SEPARATOR)
        dot_y = size * 0.13
        dot_r = size * 0.018
        for i, color in enumerate(DOTS):
            cx = size * (0.10 + i * 0.052)
            for y in range(w):
                fy = y / SS
                if abs(fy - dot_y) > dot_r:
                    continue
                for x in range(w):
                    fx = x / SS
                    if (fx - cx) ** 2 + (fy - dot_y) ** 2 <= dot_r ** 2:
                        put(buf, w, x, y, color)

    # Glowing gradient X, the TermX initial.
    x1, x2 = size * 0.30, size * 0.70
    y1, y2 = size * 0.36, size * 0.72
    if large:
        draw_line(buf, w, x1, y1, x2, y2, size * 0.082, GLOW, 70)
        draw_line(buf, w, x2, y1, x1, y2, size * 0.082, GLOW, 70)
    draw_line(buf, w, x1, y1, x2, y2, size * 0.052, X_START,
              color_end=X_END)
    draw_line(buf, w, x2, y1, x1, y2, size * 0.052, X_END,
              color_end=X_START)

    # Terminal cursor block, bottom-right of the X.
    if large:
        fill_rect(buf, w, size * 0.74, size * 0.72,
                  size * 0.82, size * 0.77, CURSOR)

    # Downsample with a box filter.
    out = bytearray(size * size * 4)
    for y in range(size):
        for x in range(size):
            acc = [0, 0, 0, 0]
            for dy in range(SS):
                row = (y * SS + dy) * w * 4
                for dx in range(SS):
                    i = row + (x * SS + dx) * 4
                    for c in range(4):
                        acc[c] += buf[i + c]
            n = SS * SS
            o = (y * size + x) * 4
            out[o:o + 4] = bytes(v // n for v in acc)
    return bytes(out)


def png_chunk(tag, data):
    return (struct.pack(">I", len(data)) + tag + data +
            struct.pack(">I", zlib.crc32(tag + data) & 0xFFFFFFFF))


def encode_png(size, rgba):
    raw = bytearray()
    stride = size * 4
    for y in range(size):
        raw.append(0)
        raw += rgba[y * stride:(y + 1) * stride]
    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    return (b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", ihdr) +
            png_chunk(b"IDAT", zlib.compress(bytes(raw), 9)) +
            png_chunk(b"IEND", b""))


def main():
    images = []
    preview = None
    for size in SIZES:
        rgba = render(size)
        png = encode_png(size, rgba)
        images.append((size, png))
        if size == 256:
            preview = png
        print("rendered %dx%d (%d bytes)" % (size, size, len(png)))

    with open(ICO_PATH, "wb") as f:
        f.write(struct.pack("<HHH", 0, 1, len(images)))
        offset = 6 + 16 * len(images)
        for size, png in images:
            field = 0 if size == 256 else size
            f.write(struct.pack("<BBBBHHII", field, field, 0, 0, 1, 32,
                                len(png), offset))
            offset += len(png)
        for _, png in images:
            f.write(png)

    with open(PREVIEW_PATH, "wb") as f:
        f.write(preview)
    print("wrote", ICO_PATH)
    print("wrote", PREVIEW_PATH)


if __name__ == "__main__":
    main()
