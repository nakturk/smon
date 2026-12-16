"""Generate multi-size PNG-encoded assets/smon.ico matching the sMon badge."""

import math
import os
import struct
import zlib


def _sd_rounded_box(px: float, py: float, cx: float, cy: float, hx: float, hy: float, r: float) -> float:
    dx = abs(px - cx) - (hx - r)
    dy = abs(py - cy) - (hy - r)
    ox = max(dx, 0.0)
    oy = max(dy, 0.0)
    return math.hypot(ox, oy) + min(max(dx, dy), 0.0) - r


def _dist_seg(px: float, py: float, x1: float, y1: float, x2: float, y2: float) -> float:
    vx = x2 - x1
    vy = y2 - y1
    wx = px - x1
    wy = py - y1
    c1 = vx * wx + vy * wy
    if c1 <= 0.0:
        return math.hypot(px - x1, py - y1)
    c2 = vx * vx + vy * vy
    if c2 <= c1:
        return math.hypot(px - x2, py - y2)
    b = c1 / c2
    return math.hypot(px - (x1 + b * vx), py - (y1 + b * vy))


def _blend(dst: list, sr: float, sg: float, sb: float, sa: float) -> None:
    if sa <= 0.0:
        return
    if sa > 1.0:
        sa = 1.0
    da = dst[3]
    out_a = sa + da * (1.0 - sa)
    if out_a <= 1e-6:
        return
    dst[0] = (sr * sa + dst[0] * da * (1.0 - sa)) / out_a
    dst[1] = (sg * sa + dst[1] * da * (1.0 - sa)) / out_a
    dst[2] = (sb * sa + dst[2] * da * (1.0 - sa)) / out_a
    dst[3] = out_a


def render_png(size: int) -> bytes:
    """Render an RGBA PNG icon at the requested pixel size."""
    s = size / 32.0
    pts = [
        (6.0 * s, 17.5 * s),
        (10.5 * s, 17.5 * s),
        (13.5 * s, 9.5 * s),
        (17.5 * s, 22.5 * s),
        (21.0 * s, 13.5 * s),
        (26.0 * s, 17.5 * s),
    ]
    aa = max(0.75, 0.85 * s if s < 1.0 else 1.0)
    border_w = max(0.8, 1.4 * s)
    stroke_r = max(0.75, 1.1 * s)

    rows = bytearray()
    for y in range(size):
        rows.append(0)  # PNG filter type 0
        py = y + 0.5
        for x in range(size):
            px = x + 0.5
            col = [0.0, 0.0, 0.0, 0.0]

            # Rounded dark slate background badge
            sd = _sd_rounded_box(px, py, 16.0 * s, 16.0 * s, 14.0 * s, 14.0 * s, 7.0 * s)
            if sd < aa:
                fill_cov = max(0.0, min(1.0, (aa - sd) / (2.0 * aa)))
                _blend(col, 14.0 / 255.0, 18.0 / 255.0, 27.0 / 255.0, 0.96 * fill_cov)

            # Subtle cyan border
            bd = abs(sd) - border_w * 0.5
            if bd < aa:
                bd_cov = max(0.0, min(1.0, (aa - bd) / (2.0 * aa)))
                _blend(col, 56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, 0.55 * bd_cov)

            # Cyan pulse waveform
            min_d = 1e9
            for i in range(len(pts) - 1):
                d = _dist_seg(px, py, pts[i][0], pts[i][1], pts[i + 1][0], pts[i + 1][1])
                if d < min_d:
                    min_d = d
            wd = min_d - stroke_r
            if wd < aa:
                w_cov = max(0.0, min(1.0, (aa - wd) / (2.0 * aa)))
                _blend(col, 56.0 / 255.0, 189.0 / 255.0, 248.0 / 255.0, w_cov)

            rows.append(int(round(max(0.0, min(1.0, col[0])) * 255.0)))
            rows.append(int(round(max(0.0, min(1.0, col[1])) * 255.0)))
            rows.append(int(round(max(0.0, min(1.0, col[2])) * 255.0)))
            rows.append(int(round(max(0.0, min(1.0, col[3])) * 255.0)))

    def chunk(tag: bytes, data: bytes) -> bytes:
        crc = zlib.crc32(tag + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", crc)

    ihdr = struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(rows), 9)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", ihdr) + chunk(b"IDAT", idat) + chunk(b"IEND", b"")


def write_ico(out_path: str) -> None:
    sizes = [16, 24, 32, 48, 64, 256]
    images = [(sz, render_png(sz)) for sz in sizes]

    header = struct.pack("<HHH", 0, 1, len(images))
    offset = 6 + 16 * len(images)
    entries = bytearray()
    payload = bytearray()

    for sz, png in images:
        dim = 0 if sz >= 256 else sz
        entries += struct.pack("<BBBBHHII", dim, dim, 0, 0, 1, 32, len(png), offset)
        payload += png
        offset += len(png)

    os.makedirs(os.path.dirname(out_path), exist_ok=True)
    with open(out_path, "wb") as f:
        f.write(header + bytes(entries) + bytes(payload))


if __name__ == "__main__":
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ico_path = os.path.join(root, "assets", "smon.ico")
    write_ico(ico_path)
    print(f"Generated {ico_path}")
