"""Quick survey of a Dreamcast SH-4 binary. Usage: scan.py <file>"""
import re, struct, sys, collections

b = open(sys.argv[1], "rb").read()
print("size", len(b))
n = len(b) // 2
ops = struct.unpack("<%dH" % n, b[:n * 2])
c = collections.Counter()
for o in ops:
    if o == 0x000B: c["rts"] += 1
    elif o & 0xF0FF == 0x400B: c["jsr @Rn (indirect call)"] += 1
    elif o & 0xF0FF == 0x402B: c["jmp @Rn (indirect jump)"] += 1
    elif o & 0xF000 == 0xB000: c["bsr (direct call)"] += 1
    elif o & 0xF0FF == 0x0003: c["bsrf"] += 1
    elif o & 0xF0FF == 0x0023: c["braf (jump table)"] += 1
    elif o == 0x002B: c["rte"] += 1
    elif o & 0xF0FF == 0x4022: c["sts.l pr,@-Rn (prologue)"] += 1
    elif o & 0xF00F == 0xF00E: c["fmac"] += 1
    elif o & 0xF0FF == 0xF0FD or o in (0xF3FD, 0xFBFD): c["ftrv/fsca/frchg family"] += 1
    elif o & 0xF0FF == 0x00C3: c["movca.l (store queue/cache)"] += 1
    elif o & 0xF0FF == 0x0083: c["pref (store queue)"] += 1
    elif o == 0xC300 or o & 0xFF00 == 0xC300: c["trapa"] += 1
for k, v in sorted(c.items()):
    print("  %-30s %d" % (k, v))

strs = [m.group().decode("ascii") for m in re.finditer(rb"[\x20-\x7e]{6,}", b)]
print("strings:", len(strs))
pat = re.compile(r"(?i)ninja|kamui|shinobi|katana|wince|windows ce|directx|ver\.? ?\d|version|build|copyright|\(c\)|lib|manatee|adx|cri|sofdec|mpeg|maple|keyboard|vmu|backup|modem|\.afs|\.bin|\.mlt|\.drv|gdfs|syChain|sbInit|nj[A-Z]|kmInit|hod|debug")
seen = set()
shown = 0
for s in strs:
    if pat.search(s) and s not in seen:
        seen.add(s)
        if shown < 170:
            print("   ", s[:110])
            shown += 1
print("matched unique:", len(seen))
