import os, struct, zlib

def logo(size):
    k = 512.0 / size
    sc = 368.0 / 507.0
    corner = 104.0
    half = max(7.5, 0.75 * k / sc)
    bx, by0, by1 = 3.0 + half, 3.0 + half, 510.0 - half
    def edge(ax, ay, bx_, by_, px, py):
        return (bx_ - ax) * (py - ay) - (by_ - ay) * (px - ax)
    out = bytearray()
    for y in range(size):
        for x in range(size):
            a = r = g = b = 0.0
            for sy in range(4):
                for sx in range(4):
                    iu = (x + (sx + 0.5) / 4) * k
                    iv = (y + (sy + 0.5) / 4) * k
                    dx = max(0.0, max(corner - iu, iu - (512 - corner)))
                    dy = max(0.0, max(corner - iv, iv - (512 - corner)))
                    if dx * dx + dy * dy > corner * corner:
                        continue
                    u = (iu - 256) / sc + 199.5
                    v = (iv - 256) / sc + 256.5
                    cy = min(max(v, by0), by1)
                    if (u - bx) ** 2 + (v - cy) ** 2 <= half * half:
                        a += 1; r += 165; g += 91; b += 72
                        continue
                    if (edge(116, 93, 396, 256.5, u, v) >= 0 and edge(396, 256.5, 116, 420, u, v) >= 0
                            and edge(116, 420, 116, 93, u, v) >= 0):
                        a += 1; r += 255; g += 255; b += 255
                    else:
                        a += 1; r += 0x16; g += 0x16; b += 0x16
            if a == 0:
                out += b"\0\0\0\0"
            else:
                out += bytes((int(b / a), int(g / a), int(r / a), int(a / 16 * 255)))
    return bytes(out)

def bmp_entry(size, bgra):
    hdr = struct.pack("<IiiHHIIiiII", 40, size, size * 2, 1, 32, 0, 0, 0, 0, 0, 0)
    rows = [bgra[y * size * 4:(y + 1) * size * 4] for y in range(size)]
    xor = b"".join(reversed(rows))
    mask_row = ((size + 31) // 32) * 4
    return hdr + xor + b"\0" * (mask_row * size)

def png_entry(size, bgra):
    raw = b""
    for y in range(size):
        row = bgra[y * size * 4:(y + 1) * size * 4]
        rgba = bytearray(row)
        rgba[0::4], rgba[2::4] = row[2::4], row[0::4]
        raw += b"\0" + bytes(rgba)
    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d) & 0xffffffff)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", size, size, 8, 6, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(raw, 9)) + chunk(b"IEND", b""))

sizes = [16, 20, 24, 32, 40, 48, 64, 256]
images = [(s, png_entry(s, logo(s)) if s == 256 else bmp_entry(s, logo(s))) for s in sizes]
data = struct.pack("<HHH", 0, 1, len(images))
offset = 6 + 16 * len(images)
for s, img in images:
    data += struct.pack("<BBBBHHII", s % 256, s % 256, 0, 0, 1, 32, len(img), offset)
    offset += len(img)
data += b"".join(img for _, img in images)
os.makedirs("res", exist_ok=True)
with open("res/strwclip.ico", "wb") as f:
    f.write(data)
print("res/strwclip.ico", len(data), "bytes")
