#!/usr/bin/env python3
"""One-step setup: from your own disc image to a playable bin/totd.exe.

    python tools/setup.py <folder containing the game's .gdi dump>

Steps (each can be re-run on its own with --only):
  disc       copy the dump's .gdi and data tracks to disc/gdi and extract the
             program files the recompiler needs (1ST_READ.BIN, PRG.AFS, BOSS.AFS)
  recompile  translate the game's SH-4 code to C (src/game, include/game)
  build      compile everything with MSVC into bin/totd.exe (on Linux, with
             build.sh into bin/totd)

Nothing from the disc is part of this repository; all of it is produced here,
on your machine, from your copy.
"""
import argparse, glob, os, shutil, struct, subprocess, sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXPECT_PRODUCT, EXPECT_VERSION = 'MK-51144', 'V1.004'


def run(cmd, **kw):
    print('>', ' '.join(cmd))
    r = subprocess.run(cmd, cwd=ROOT, **kw)
    if r.returncode:
        raise SystemExit('step failed: ' + ' '.join(cmd))


def gdi_tracks(folder):
    gdis = glob.glob(os.path.join(glob.escape(folder), '*.gdi'))
    if len(gdis) != 1:
        raise SystemExit('expected exactly one .gdi file in %s, found %d' % (folder, len(gdis)))
    tracks = []
    for ln in open(gdis[0]).read().split('\n')[1:]:
        p = ln.split()
        if len(p) < 6:
            continue
        name = ' '.join(p[4:-1]).strip('"')
        tracks.append(dict(num=int(p[0]), lba=int(p[1]), typ=int(p[2]), ssz=int(p[3]), name=name))
    return gdis[0], tracks


class Disc:
    """Reads 2048-byte sectors of the high-density area by LBA."""
    def __init__(self, folder, tracks):
        self.t = []
        for t in tracks:
            if t['typ'] == 4 and t['lba'] >= 45000:
                path = os.path.join(folder, t['name'])
                self.t.append((t['lba'], os.path.getsize(path) // t['ssz'], t['ssz'], open(path, 'rb')))

    def sector(self, lba):
        for start, n, ssz, h in self.t:
            if start <= lba < start + n:
                h.seek((lba - start) * ssz + (16 if ssz == 2352 else 0))
                return h.read(2048)
        raise ValueError('lba %d is not in a data track' % lba)

    def read(self, lba, size):
        b = bytearray()
        while len(b) < size:
            b += self.sector(lba)
            lba += 1
        return bytes(b[:size])

    def files(self):
        pvd = self.sector(45016)
        if pvd[1:6] != b'CD001':
            raise SystemExit('no ISO9660 volume at LBA 45016 - is this a GD-ROM dump?')
        out = {}

        def walk(lba, size, prefix):
            d, i = self.read(lba, size), 0
            while i < size:
                n = d[i]
                if n == 0:
                    i = (i // 2048 + 1) * 2048
                    continue
                elba, esz = struct.unpack_from('<I', d, i + 2)[0], struct.unpack_from('<I', d, i + 10)[0]
                flags, nl = d[i + 25], d[i + 32]
                name = d[i + 33:i + 33 + nl]
                i += n
                if name in (b'\x00', b'\x01'):
                    continue
                name = name.decode('ascii', 'replace').split(';')[0]
                if flags & 2:
                    walk(elba, esz, prefix + name + '/')
                else:
                    out[(prefix + name).upper()] = (elba, esz)
        walk(struct.unpack_from('<I', pvd, 158)[0], struct.unpack_from('<I', pvd, 166)[0], '')
        return out


def afs_entries(b):
    assert b[:3] == b'AFS', 'not an AFS archive'
    n = struct.unpack_from('<I', b, 4)[0]
    return [b[off:off + sz] for off, sz in (struct.unpack_from('<II', b, 8 + i * 8) for i in range(n))]


def step_disc(folder):
    gdi, tracks = gdi_tracks(folder)
    disc = Disc(folder, tracks)
    ip = disc.read(45000, 256)
    product, version = ip[64:74].decode('ascii', 'replace').strip(), ip[74:80].decode('ascii', 'replace').strip()
    title = ip[128:256].decode('ascii', 'replace').strip()
    print('disc: %s  product %s  version %s' % (title, product, version))
    if 'TYPING OF THE DEAD' not in title.upper():
        raise SystemExit('this does not look like The Typing of the Dead')
    if version != EXPECT_VERSION or product != EXPECT_PRODUCT:
        print('WARNING: only the US release (%s %s) has been tested. Addresses in entries.txt and\n'
              '         src/main.c are specific to it; another version will very likely not work.' % (EXPECT_PRODUCT, EXPECT_VERSION))
    files = disc.files()
    os.makedirs(os.path.join(ROOT, 'disc', 'gdi'), exist_ok=True)
    for name in ('1ST_READ.BIN', 'PRG.AFS', 'BOSS.AFS'):
        if name not in files:
            raise SystemExit(name + ' is not on this disc')
        lba, size = files[name]
        open(os.path.join(ROOT, 'disc', name), 'wb').write(disc.read(lba, size))
        print('extracted %s (%d bytes)' % (name, size))
    prg = afs_entries(open(os.path.join(ROOT, 'disc', 'PRG.AFS'), 'rb').read())
    boss = afs_entries(open(os.path.join(ROOT, 'disc', 'BOSS.AFS'), 'rb').read())
    if len(prg) < 2 or len(boss) < 6:
        raise SystemExit('unexpected PRG.AFS / BOSS.AFS layout')
    os.makedirs(os.path.join(ROOT, 'disc', 'PRG'), exist_ok=True)
    os.makedirs(os.path.join(ROOT, 'disc', 'BOSS'), exist_ok=True)
    open(os.path.join(ROOT, 'disc', 'PRG', 'game.bin'), 'wb').write(prg[0])
    open(os.path.join(ROOT, 'disc', 'PRG', 'test.bin'), 'wb').write(prg[1])
    for i in range(6):
        open(os.path.join(ROOT, 'disc', 'BOSS', 'bs%d.bin' % (i + 1)), 'wb').write(boss[i])
    # The game reads the disc by sector at run time: keep the data tracks beside it.
    shutil.copyfile(gdi, os.path.join(ROOT, 'disc', 'gdi', 'disc.gdi'))
    for t in tracks:
        if t['typ'] == 4 and t['lba'] >= 45000:
            dst = os.path.join(ROOT, 'disc', 'gdi', t['name'])
            src = os.path.join(folder, t['name'])
            if not (os.path.exists(dst) and os.path.getsize(dst) == os.path.getsize(src)):
                print('copying %s (%.0f MB)' % (t['name'], os.path.getsize(src) / 1e6))
                shutil.copyfile(src, dst)


def step_recompile():
    py = sys.executable
    os.makedirs(os.path.join(ROOT, 'build'), exist_ok=True)
    a = open(os.path.join(ROOT, 'disc', '1ST_READ.BIN'), 'rb').read()
    g = open(os.path.join(ROOT, 'disc', 'PRG', 'game.bin'), 'rb').read()
    img = bytearray(0x8C489680 - 0x8C010000 + len(g))
    img[:len(a)] = a
    img[0x8C489680 - 0x8C010000:] = g
    open(os.path.join(ROOT, 'build', 'combined.bin'), 'wb').write(img)
    print('recompiling (about ten minutes)...')
    def main_pass():
        with open(os.path.join(ROOT, 'build', 'regen.log'), 'w') as log:
            run([py, 'dcrecomp/tools/static_recompile.py', 'build/combined.bin', 'src/game', 'include/game',
                 '--base', '0x8C010000', '--entries', 'entries.txt'], stdout=log)
    # The main program first: the module scan compares against its function list
    # and appends to entries.txt anything only a module calls. entries.txt in the
    # repository is already complete for the tested release, so normally one pass.
    before = open(os.path.join(ROOT, 'entries.txt')).read()
    main_pass()
    run([py, 'tools/build_overlay.py', 'scan'])
    if open(os.path.join(ROOT, 'entries.txt')).read() != before:
        print('new entry points found, recompiling the main program again')
        main_pass()
    run([py, 'tools/build_overlay.py', 'emit'])
    run([py, 'tools/generate_stubs.py'], stdout=subprocess.DEVNULL)
    run([py, 'tools/instrument.py'])


def step_build():
    if os.name == 'nt':
        run(['cmd', '/c', os.path.join(ROOT, 'build.cmd')])
    else:
        run(['sh', os.path.join(ROOT, 'build.sh')])     # Linux (experimental): bin/totd


if __name__ == '__main__':
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('gdi_folder', nargs='?', help='folder with the .gdi file and its track files')
    ap.add_argument('--only', choices=['disc', 'recompile', 'build'], help='run a single step')
    a = ap.parse_args()
    os.chdir(ROOT)
    if a.only in (None, 'disc'):
        if not a.gdi_folder:
            ap.error('give the folder that holds your .gdi dump')
        step_disc(os.path.abspath(a.gdi_folder))
    if a.only in (None, 'recompile'):
        step_recompile()
    if a.only in (None, 'build'):
        step_build()
        print('\nDone. Start the game with play.cmd' if os.name == 'nt' else '\nDone. Start the game with: bin/totd disc')
