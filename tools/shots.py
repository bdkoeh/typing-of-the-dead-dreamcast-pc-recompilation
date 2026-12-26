"""Convert build/shots/*.ppm to PNG (halved when large) for viewing."""
import glob, os, struct, sys, zlib
def png(path, w, h, rgb):
    raw = b''.join(b'\x00' + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    def chunk(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                           chunk(b'IDAT', zlib.compress(raw, 6)) + chunk(b'IEND', b''))
for f in sorted(glob.glob('build/shots/*.ppm')):
    out = f[:-4] + '.png'
    if os.path.exists(out) and os.path.getmtime(out) >= os.path.getmtime(f):
        continue
    d = open(f, 'rb').read()
    parts = d.split(b'\n', 3)
    w, h = map(int, parts[1].split())
    rgb = parts[3]
    if w > 700:
        o = bytearray()
        for y in range(0, h - 1, 2):
            row = rgb[y * w * 3:(y + 1) * w * 3]
            o += b''.join(row[x * 3:x * 3 + 3] for x in range(0, w - 1, 2))
        w, h, rgb = w // 2, h // 2, bytes(o)
    png(out, w, h, rgb)
    print(out)
