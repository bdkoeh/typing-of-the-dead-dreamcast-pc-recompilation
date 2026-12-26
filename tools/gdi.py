"""List / extract files from a Dreamcast GDI dump. Usage: gdi.py <disc_dir> [out_dir] [name ...]"""
import os, struct, sys, glob

disc = sys.argv[1]
out = sys.argv[2] if len(sys.argv) > 2 else None
want = [w.upper() for w in sys.argv[3:]]

gdi = glob.glob(os.path.join(glob.escape(disc), "*.gdi"))[0]
tracks = []
with open(gdi) as f:
    lines = f.read().split("\n")
print("GDI:")
for ln in lines[1:]:
    p = ln.split()
    if len(p) < 6:
        continue
    print("  ", ln.strip())
    num, lba, typ, ssz = int(p[0]), int(p[1]), int(p[2]), int(p[3])
    name = " ".join(p[4:-1]).strip('"')
    path = os.path.join(disc, name)
    tracks.append(dict(num=num, lba=lba, typ=typ, ssz=ssz, path=path,
                       n=os.path.getsize(path) // ssz))
data = [t for t in tracks if t["typ"] == 4 and t["lba"] >= 45000]
handles = {t["num"]: open(t["path"], "rb") for t in data}


def sector(lba):
    for t in data:
        if t["lba"] <= lba < t["lba"] + t["n"]:
            h = handles[t["num"]]
            h.seek((lba - t["lba"]) * t["ssz"] + (16 if t["ssz"] == 2352 else 0))
            return h.read(2048)
    raise ValueError("lba %d not in any data track" % lba)


def read(lba, size):
    b = bytearray()
    while len(b) < size:
        b += sector(lba)
        lba += 1
    return bytes(b[:size])


ip = read(45000, 0x8000)
print("\nIP.BIN header:")
for label, a, b in [("hardware", 0, 16), ("maker", 16, 32), ("device", 32, 48),
                    ("area", 48, 56), ("peripherals", 56, 64), ("product", 64, 74),
                    ("version", 74, 80), ("date", 80, 96), ("boot file", 96, 112),
                    ("company", 112, 128), ("title", 128, 256)]:
    print("   %-12s %s" % (label, ip[a:b].decode("ascii", "replace").strip()))

pvd = sector(45000 + 16)
assert pvd[1:6] == b"CD001", pvd[:8]
root_lba, root_size = struct.unpack_from("<I", pvd, 156 + 2)[0], struct.unpack_from("<I", pvd, 156 + 10)[0]
files = []


def walk(lba, size, prefix):
    d = read(lba + 45000 if lba < 45000 and False else lba, size)
    i = 0
    while i < size:
        n = d[i]
        if n == 0:
            i = (i // 2048 + 1) * 2048
            continue
        elba, esz = struct.unpack_from("<I", d, i + 2)[0], struct.unpack_from("<I", d, i + 10)[0]
        flags, nl = d[i + 25], d[i + 32]
        name = d[i + 33:i + 33 + nl]
        i += n
        if name in (b"\x00", b"\x01"):
            continue
        name = name.decode("ascii", "replace").split(";")[0]
        if flags & 2:
            walk(elba, esz, prefix + name + "/")
        else:
            files.append((prefix + name, elba, esz))


walk(root_lba, root_size, "")
files.sort()
print("\n%d files, %.1f MB" % (len(files), sum(f[2] for f in files) / 1e6))
for name, lba, sz in files:
    print("  %10d  lba %6d  %s" % (sz, lba, name))
    if out and (not want or os.path.basename(name).upper() in want or name.upper() in want):
        p = os.path.join(out, name)
        os.makedirs(os.path.dirname(p) or out, exist_ok=True)
        with open(p, "wb") as f:
            f.write(read(lba, sz))
