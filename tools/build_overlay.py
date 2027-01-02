"""Recompile the code modules that load over part of the main image.

  test.bin (PRG.AFS)   loads at 0x8C489680 in place of game.bin
  bs1..bs6 (BOSS.AFS)  per-chapter programs, load at 0x8C5070E0 beside game.bin

Each is recompiled as base image + module, and only the module's own functions
are kept, renamed with a prefix and given their own dispatch table.

  build_overlay.py scan   recompile to temp dirs; append any main-image entry
                          points only a module calls to entries.txt
  build_overlay.py emit   post-process the temp output into src/game/
"""
import glob, os, re, subprocess, sys

BASE = 0x8C010000
OVL = 0x8C489680
BOSS = 0x8C5070E0
# name, prefix, load address, file, sits on top of game.bin?
MODULES = [('test', 't', OVL, 'disc/PRG/test.bin', False)] + \
          [('bs%d' % n, 'b%d' % n, BOSS, 'disc/BOSS/bs%d.bin' % n, True) for n in range(1, 7)]
NAME = re.compile(r'\b(func|impl)_(8C[0-9A-F]{6})\b')


def tmp(name):
    return 'build/ovl_' + name


def recompile():
    a = open('disc/1ST_READ.BIN', 'rb').read()
    g = open('disc/PRG/game.bin', 'rb').read()
    procs = []
    for name, _, addr, path, on_game in MODULES:
        t = open(path, 'rb').read()
        img = bytearray(addr - BASE + len(t))
        img[:len(a)] = a
        if on_game:
            img[OVL - BASE:OVL - BASE + len(g)] = g
        img[addr - BASE:] = t
        d = tmp(name)
        os.makedirs(d, exist_ok=True)
        open('build/combined_%s.bin' % name, 'wb').write(img)
        for f in glob.glob(d + '/src/*.c'):
            os.remove(f)
        ent = 'build/entries_%s.txt' % name
        with open(ent, 'w') as f:
            if os.path.exists('entries.txt'):
                f.write(open('entries.txt').read())
            f.write('0x%08X  # module start\n' % addr)
        procs.append(subprocess.Popen([sys.executable, 'dcrecomp/tools/static_recompile.py',
                                       'build/combined_%s.bin' % name, d + '/src', d + '/include',
                                       '--base', hex(BASE), '--entries', ent],
                                      stdout=subprocess.DEVNULL))
    for p in procs:
        if p.wait():
            raise SystemExit('recompile failed')


def overlay_text(name, addr):
    """Concatenated generated C from the module's first function onward."""
    out = []
    started = False
    for f in sorted(glob.glob(tmp(name) + '/src/game_code_*.c')):
        s = open(f).read()
        if not started:
            m = None
            for m2 in re.finditer(r'^(?:static void impl|void func)_(8C[0-9A-F]{6})\(', s, re.M):
                if int(m2.group(1), 16) >= addr:
                    m = m2
                    break
            if not m:
                continue
            s = s[m.start():]
            started = True
        else:
            s = s.split('#include <math.h>\n', 1)[1]
        out.append(s)
    return '\n'.join(out)


def scan():
    for attempt in range(3):
        recompile()
        known = set()
        if os.path.exists('entries.txt'):
            for l in open('entries.txt'):
                tok = l.split('#')[0].split()
                if tok:
                    known.add('%08X' % int(tok[0], 0))
        # The main recompile's own entry points: from the previous main header.
        declared = set()
        hdr = 'include/game/game_functions.h'
        if os.path.exists(hdr):
            declared = set(re.findall(r'void func_(8C[0-9A-F]{6})\(', open(hdr).read()))
        total = 0
        for name, _, addr, _, on_game in MODULES:
            limit = addr if on_game else OVL
            refs = {m.group(2) for m in NAME.finditer(overlay_text(name, addr))
                    if m.group(1) == 'func' and int(m.group(2), 16) < limit}
            # Functions the module build found below the module (through pointer
            # tables in the module's data) that the main build knows nothing about:
            # they are only ever called indirectly from this module.
            mh = open(tmp(name) + '/include/game_functions.h').read()
            refs |= {x for x in re.findall(r'void func_(8C[0-9A-F]{6})\(', mh) if int(x, 16) < limit}
            # A module on top of game.bin may call game.bin; test.bin replaces it.
            missing = sorted(refs - declared - known)
            known.update(missing)
            total += len(missing)
            if missing:
                with open('entries.txt', 'a') as f:
                    for a in missing:
                        f.write('0x%s  # called from %s\n' % (a, name))
            print('overlay scan %s: %d main refs, %d new entries' % (name, len(refs), len(missing)))
        if not total:
            break


def emit_module(name, pre, addr):
    text = overlay_text(name, addr)
    ren = lambda m: (pre + m.group(0)) if int(m.group(2), 16) >= addr else m.group(0)
    text = NAME.sub(ren, text)
    hdr = open(tmp(name) + '/include/game_functions.h').read()
    addrs = sorted({a for a in re.findall(r'void func_(8C[0-9A-F]{6})\(', hdr) if int(a, 16) >= addr})
    defined = set(re.findall(r'(?m)^void %sfunc_(8C[0-9A-F]{6})\(SH4CPU \*cpu\) \{' % pre, text))
    undefined = sorted(set(re.findall(r'\b%sfunc_(8C[0-9A-F]{6})\b' % pre, text)) - defined)
    # Newer compilers reject a call without a declaration, so the stubs need one too.
    with open('include/game/%s_functions.h' % name, 'w') as f:
        f.write('#ifndef %s_FUNCTIONS_H\n#define %s_FUNCTIONS_H\n#include "game/game_functions.h"\n' % (name.upper(), name.upper()))
        for a in sorted(set(addrs) | set(undefined)):
            f.write('void %sfunc_%s(SH4CPU *cpu);\n' % (pre, a))
        f.write('#endif\n')
    head = ('/* Auto-generated (%s module) - DO NOT EDIT */\n#include "recompiler/sh4_cpu.h"\n'
            '#include "game/%s_functions.h"\n#include <math.h>\n\n' % (name, name))
    # split into a few files at function boundaries
    parts = re.split(r'(?m)^(?=(?:static void %simpl|void %sfunc)_8C[0-9A-F]{6}\(SH4CPU \*cpu(?:, uint32_t entry)?\) \{\n)' % (pre, pre), text)
    per = max(1, len(parts) // 3 + 1)
    for i in range(0, len(parts), per):
        open('src/game/game_code_%s_%02d.c' % (pre, i // per), 'w').write(head + ''.join(parts[i:i + per]))
    with open('src/game/game_code_%s_dispatch.c' % pre, 'w') as f:
        f.write('/* Auto-generated (%s module dispatch) */\n#include "game/%s_functions.h"\n#include <stddef.h>\n\n' % (name, name))
        f.write('static const struct { uint32_t addr; void (*func)(SH4CPU *); } tbl[] = {\n')
        for a in addrs:
            f.write('    { 0x%su, %sfunc_%s },\n' % (a, pre, a))
        f.write('};\n')
        # Targets outside the module's own code (its bss, or data read as code).
        f.write('#include <stdio.h>\n')
        for u in undefined:
            f.write('void %sfunc_%s(SH4CPU *cpu) { (void)cpu; printf("[STUB] %s: call to 0x%s\\n"); }\n' % (pre, u, name, u))
        f.write('\nvoid (*%s_find_function(uint32_t addr))(SH4CPU *cpu) {\n'
                '    int lo = 0, hi = (int)(sizeof tbl / sizeof tbl[0]) - 1;\n'
                '    while (lo <= hi) {\n        int mid = (lo + hi) / 2;\n'
                '        if (tbl[mid].addr == addr) return tbl[mid].func;\n'
                '        if (tbl[mid].addr < addr) lo = mid + 1; else hi = mid - 1;\n    }\n    return NULL;\n}\n' % name)
    return addrs


def emit():
    for f in glob.glob('src/game/game_code_t*.c') + glob.glob('src/game/game_code_b[0-9]_*.c'):
        os.remove(f)
    addrs = []
    for name, pre, addr, _, _ in MODULES:
        addrs += emit_module(name, pre, addr)
    # teach the main dispatcher about the overlay
    p = 'src/game/dispatch_table.c'
    s = open(p).read()
    if 'test_find_function' not in s:
        s = s.replace('static void (*find_function(uint32_t addr))(SH4CPU *cpu) {\n',
                      'extern int g_overlay_id;   /* 0 = game.bin, 1 = test.bin */\n'
                      'extern int g_boss_id;      /* 0 = none, 1..6 = bsN.bin */\n'
                      + ''.join('void (*%s_find_function(uint32_t addr))(SH4CPU *cpu);\n' % m[0] for m in MODULES) +
                      'static void (*find_function(uint32_t addr))(SH4CPU *cpu) {\n'
                      '    if (addr >= 0x%08Xu && g_overlay_id == 1) return test_find_function(addr);\n' % OVL +
                      '    if (addr >= 0x%08Xu && g_overlay_id == 0) switch (g_boss_id) {\n' % BOSS +
                      ''.join('    case %d: return bs%d_find_function(addr);\n' % (n, n) for n in range(1, 7)) +
                      '    default: break;\n    }\n', 1)
        s = s.replace('            printf("[DISPATCH] unresolved call to 0x%08X (pr=0x%08X)\\n",\n                   cpu->pc, cpu->pr);\n',
                      '            printf("[DISPATCH] unresolved call to 0x%08X (pr=0x%08X)\\n",\n                   cpu->pc, cpu->pr);\n            totd_unresolved(cpu);\n')
        s = s.replace('extern int g_overlay_id;', 'void totd_unresolved(SH4CPU *cpu);\nextern int g_overlay_id;', 1)
        s = s.replace('    if (fn) { fn(cpu); }',
                      '    if (fn) { extern int g_verify_on; void totd_verify_call(SH4CPU *, void (*)(SH4CPU *), uint32_t);\n'
                      '               if (g_verify_on) totd_verify_call(cpu, fn, lookup); else fn(cpu); }', 1)
        s = s.replace('        if (unresolved_log < 100) {\n            unresolved_log++;',
                      '        { void totd_null_call(SH4CPU *); totd_null_call(cpu); }\n'
                      '        if (unresolved_log < 100) {\n            unresolved_log++;', 1)
        s = s.replace('        uint32_t target = cpu->pc, from = cpu->pr;\n        fn(cpu);',
                      '        uint32_t target = cpu->pc, from = cpu->pr;\n'
                      '        { extern int g_verify_on; void totd_verify_call(SH4CPU *, void (*)(SH4CPU *), uint32_t);\n'
                      '          if (g_verify_on) totd_verify_call(cpu, fn, lookup); else fn(cpu); }', 1)
        open(p, 'w').write(s)
    print('overlay emit: %d entry points' % len(addrs))


if __name__ == '__main__':
    {'scan': scan, 'emit': emit}[sys.argv[1]]()
