# SPDX-License-Identifier: GPL-3.0-or-later
"""Writes the placeholder tile images: a green play triangle on a dark square. Standard library only."""
import struct, sys, zlib
from pathlib import Path
BACK, FRONT = (14, 15, 19), (118, 230, 76)
def png(w, h):
    r = min(w, h) * 0.28; cx, cy = w / 2, h / 2; rows = bytearray()
    for y in range(h):
        rows.append(0)
        for x in range(w):
            hits = 0
            for sx in (0.25, 0.75):
                for sy in (0.25, 0.75):
                    u, v = (x + sx - cx) / r, (y + sy - cy) / r
                    hits += -0.7 <= u <= 1 and abs(v) <= (1 - u) / 1.7
            rows += bytes(b + (f - b) * hits // 4 for b, f in zip(BACK, FRONT))
    def chunk(tag, data): return struct.pack(">I", len(data)) + tag + data + struct.pack(">I", zlib.crc32(tag + data))
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) + chunk(b"IDAT", zlib.compress(bytes(rows), 9)) + chunk(b"IEND", b"")
out = Path(sys.argv[1] if len(sys.argv) > 1 else "xbox/Assets")
for name, w, h in (("StoreLogo", 50, 50), ("Square44x44Logo", 44, 44), ("Square150x150Logo", 150, 150), ("Wide310x150Logo", 310, 150), ("SplashScreen", 620, 300)):
    (out / f"{name}.png").write_bytes(png(w, h))
