"""Draws app_resizer.ico (a 3x3 grid of rounded tiles) with the standard library only."""
import struct, zlib

def png(size):
    pad = max(1, size // 16); gap = max(1, size // 16)
    cell = (size - 2 * pad - 2 * gap) / 3
    rows = []
    for y in range(size):
        row = bytearray([0])
        for x in range(size):
            px = (0, 0, 0, 0)
            cx, cy = (x - pad) / (cell + gap), (y - pad) / (cell + gap)
            ix, iy = int(cx), int(cy)
            if 0 <= ix < 3 and 0 <= iy < 3 and x >= pad and y >= pad:
                fx = (x - pad) - ix * (cell + gap); fy = (y - pad) - iy * (cell + gap)
                if fx < cell and fy < cell:
                    accent = (ix, iy) == (0, 0)
                    px = (255, 176, 32, 255) if accent else (40, 120, 220, 255)
            row += bytes(px)
        rows.append(bytes(row))
    raw = b"".join(rows)
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

sizes = [16, 24, 32, 48, 64, 256]
imgs = [png(s) for s in sizes]
out = struct.pack("<HHH", 0, 1, len(sizes))
off = 6 + 16 * len(sizes)
for s, d in zip(sizes, imgs):
    out += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(d), off)
    off += len(d)
open("app_resizer.ico", "wb").write(out + b"".join(imgs))
