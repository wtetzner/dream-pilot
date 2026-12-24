#!/usr/bin/env python3
"""Render DreamPilot's loading spiral as the desktop application icon."""

from pathlib import Path
import math
import re
import struct
import zlib

ROOT = Path(__file__).resolve().parents[1]
ASSETS = ROOT / "client" / "assets"
SIZE = 128


def spinner_points():
    source = (ROOT / "dreamcast" / "src" / "receiver_ui_render.c").read_text()
    table = re.search(
        r"static const int offsets\[RECEIVER_UI_SPINNER_STEPS\]\[2\] = \{(.*?)\};",
        source,
        re.S,
    ).group(1)
    return [tuple(map(int, pair)) for pair in re.findall(r"\{(-?\d+),\s*(-?\d+)\}", table)]


def render(size, points):
    pixels = bytearray(size * size * 4)
    scale = size / 72
    radius = 3.2 * scale
    # The middle of the entire spiral's bounding box, rather than its curl.
    cx = (min(x for x, _ in points) + max(x for x, _ in points)) / 2
    cy = (min(y for _, y in points) + max(y for _, y in points)) / 2
    inner, outer = (44, 112, 178), (92, 169, 231)
    for index, (x, y) in enumerate(points):
        t = index / (len(points) - 1)
        rgb = tuple(round(a + (b - a) * t) for a, b in zip(inner, outer))
        x = size / 2 + (x - cx) * scale
        y = size / 2 + (y - cy) * scale
        for py in range(max(0, math.floor(y - radius - 1)), min(size, math.ceil(y + radius + 1))):
            for px in range(max(0, math.floor(x - radius - 1)), min(size, math.ceil(x + radius + 1))):
                # Analytic coverage at the edge of each circle keeps the dots
                # sharp even in the smallest taskbar and titlebar icons.
                coverage = max(0, min(1, radius + 0.5 - math.hypot(px + 0.5 - x, py + 0.5 - y)))
                alpha = round(255 * coverage)
                offset = (py * size + px) * 4
                if alpha > pixels[offset + 3]:
                    pixels[offset:offset + 4] = bytes((*rgb, alpha))
    return bytes(pixels)


def png(size, pixels):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

    rows = b"".join(b"\0" + pixels[i:i + size * 4] for i in range(0, len(pixels), size * 4))
    return (
        b"\x89PNG\r\n\x1a\n"
        + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
        + chunk(b"IDAT", zlib.compress(rows, 9))
        + chunk(b"IEND", b"")
    )


def ico(images):
    sizes = (16, 24, 32, 48, 64, 128, 256)
    offset = 6 + 16 * len(sizes)
    entries = bytearray(struct.pack("<HHH", 0, 1, len(sizes)))
    for size in sizes:
        data = images[size]
        entries += struct.pack("<BBBBHHII", size % 256, size % 256, 0, 0, 1, 32, len(data), offset)
        offset += len(data)
    return bytes(entries) + b"".join(images[size] for size in sizes)


def icns(images):
    types = {16: b"icp4", 32: b"icp5", 64: b"icp6", 128: b"ic07", 256: b"ic08", 512: b"ic09", 1024: b"ic10"}
    data = b"".join(kind + struct.pack(">I", len(images[size]) + 8) + images[size] for size, kind in types.items())
    return b"icns" + struct.pack(">I", len(data) + 8) + data


def main():
    ASSETS.mkdir(parents=True, exist_ok=True)
    points = spinner_points()
    sizes = (16, 24, 32, 48, 64, 128, 256, 512, 1024)
    pixels = {size: render(size, points) for size in sizes}
    images = {size: png(size, rgba) for size, rgba in pixels.items()}
    (ASSETS / "dream-pilot.rgba").write_bytes(pixels[SIZE])
    (ASSETS / "dream-pilot.png").write_bytes(images[512])
    (ASSETS / "dream-pilot.ico").write_bytes(ico(images))
    (ASSETS / "dream-pilot.icns").write_bytes(icns(images))


if __name__ == "__main__":
    main()
