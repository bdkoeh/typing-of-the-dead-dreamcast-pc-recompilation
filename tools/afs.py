"""List AFS archive entries with a code-likeness hint. Usage: afs.py <file> [max]"""
import struct, sys

b = open(sys.argv[1], "rb").read()
mx = int(sys.argv[2]) if len(sys.argv) > 2 else 40
assert b[:3] == b"AFS", b[:4]
n = struct.unpack_from("<I", b, 4)[0]
ent = [struct.unpack_from("<II", b, 8 + i * 8) for i in range(n)]
toff, tsz = struct.unpack_from("<II", b, 8 + n * 8)
if toff == 0:
    toff, tsz = struct.unpack_from("<II", b, ent[0][0] - 8)
print("entries", n, "name table at", hex(toff), tsz)
for i, (off, sz) in enumerate(ent[:mx]):
    name = ""
    if toff and toff + (i + 1) * 48 <= len(b):
        name = b[toff + i * 48: toff + i * 48 + 32].split(b"\0")[0].decode("ascii", "replace")
    d = b[off:off + sz]
    k = len(d) // 2
    ops = struct.unpack("<%dH" % k, d[:k * 2])
    rts = sum(1 for o in ops if o == 0x000B)
    pro = sum(1 for o in ops if o & 0xF0FF == 0x4022)
    print("  %3d %-24s %9d  magic=%-10r rts=%d prologues=%d" % (i, name, sz, d[:8], rts, pro))
