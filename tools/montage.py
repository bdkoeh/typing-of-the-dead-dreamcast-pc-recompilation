"""Contact sheet of build/shots/*.ppm: montage.py out.png [first_ms last_ms]"""
import glob, sys, zlib, struct, re
out = sys.argv[1]; lo = int(sys.argv[2]) if len(sys.argv) > 2 else 0; hi = int(sys.argv[3]) if len(sys.argv) > 3 else 10**9
fs = [f for f in sorted(glob.glob('build/shots/s*.ppm')) if lo <= int(re.search(r's(\d+)', f).group(1)) <= hi]
tiles = []
for f in fs:
    d = open(f, 'rb').read(); parts = d.split(b'\n', 3); w, h = map(int, parts[1].split()); px = parts[3]
    k = max(1, w // 320); tw, th = w // k, h // k
    rows = [bytes(b''.join(px[(y * k * w + x * k) * 3:(y * k * w + x * k) * 3 + 3] for x in range(tw))) for y in range(th)]
    tiles.append((tw, th, rows))
if not tiles: raise SystemExit('no shots')
tw, th = tiles[0][0], tiles[0][1]; cols = 4; nr = (len(tiles) + cols - 1) // cols
raw = bytearray()
for r in range(nr):
    for y in range(th):
        raw.append(0)
        for c in range(cols):
            i = r * cols + c
            raw += tiles[i][2][y] if i < len(tiles) and tiles[i][0] == tw else bytes(tw * 3)
def ch(t, d): return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d) & 0xFFFFFFFF)
open(out, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', tw * cols, th * nr, 8, 2, 0, 0, 0)) + ch(b'IDAT', zlib.compress(bytes(raw), 6)) + ch(b'IEND', b''))
print(out, len(tiles), 'tiles')
