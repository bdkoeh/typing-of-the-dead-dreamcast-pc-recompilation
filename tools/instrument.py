"""Insert TRACE_FN(addr) at each recompiled function's primary entry label."""
import re,glob
hdr='include/game/game_functions.h'
h=open(hdr).read()
# Wrappers added by later versions of this port. Each is a plain rename that is
# safe on code already patched by an older version, so these run every time.
LATE = ['8C0525EA']     # draw one letter of a word box: wrapped in src/accents.c
def late(h):
    done = 0
    for a in LATE:
        if 'func_%s_orig' % a in h: continue
        for f in glob.glob('src/game/game_code_*.c'):
            s = open(f).read()
            t = s.replace('void func_%s(SH4CPU *cpu) {' % a, 'void func_%s_orig(SH4CPU *cpu) {' % a)
            if t != s: open(f, 'w').write(t)
        h = h.replace('#endif /* GAME_FUNCTIONS_H */', 'void func_%s_orig(SH4CPU *cpu);\n#endif /* GAME_FUNCTIONS_H */' % a)
        done += 1
    if done: open(hdr, 'w').write(h)
    return h, done
# These patches must be applied exactly once to freshly recompiled code: a second pass breaks it.
if 'func_8C05B114_orig' in h:
    h, done = late(h)
    print('game code is already patched' + (', added %d newer wrapper(s)' % done if done else ', nothing to do')); raise SystemExit(0)
if 'TRACE_FN' in h:
    raise SystemExit('The game code was recompiled by an older version of this port.\nRecompile it: python tools\\setup.py --only recompile')
if 'TRACE_FN' not in h:
    h=h.replace('#endif /* GAME_FUNCTIONS_H */',
      'extern int g_trace_on;\nvoid totd_trace(SH4CPU *cpu, uint32_t addr);\n#define TRACE_FN(a) do { if (g_trace_on) totd_trace(cpu, (a)); } while (0)\n#include <setjmp.h>\njmp_buf *totd_setjmp_slot(SH4CPU *cpu);\nvoid func_8C06A636_orig(SH4CPU *cpu);\n/* The guest setjmp, called in the frame that stays alive: pair it with a host setjmp. */\n#define SH4_SETJMP_CALL(cpu) do { jmp_buf *jb_ = totd_setjmp_slot(cpu); if (setjmp(*jb_) == 0) sh4_call_indirect(cpu); } while (0)\n/* The C library setjmp (0x8C06F9D4), which the memory card library threads switch stacks with. */\njmp_buf *totd_co_setjmp(SH4CPU *cpu);\nvoid func_8C06F960_orig(SH4CPU *cpu);\n#define SH4_COSETJMP_CALL(cpu) do { jmp_buf *jb_ = totd_co_setjmp(cpu); if (setjmp(*jb_) == 0) sh4_call_indirect(cpu); } while (0)\n#ifdef DCRECOMP_ABI_CHECK\nvoid totd_abi_check(SH4CPU *cpu, const uint32_t *saved, uint32_t addr);\n#define ABI_BSR(f, a) do { uint32_t s_[8]; for (int i_ = 0; i_ < 8; i_++) s_[i_] = cpu->r[8 + i_]; f(cpu); totd_abi_check(cpu, s_, (a)); } while (0)\n#else\nextern int g_verify_on;\nvoid totd_verify_call(SH4CPU *cpu, void (*fn)(SH4CPU *), uint32_t addr);\n#define ABI_BSR(f, a) do { void f(SH4CPU *); if (g_verify_on) totd_verify_call(cpu, f, (a)); else f(cpu); } while (0)\n#endif\n\n#endif /* GAME_FUNCTIONS_H */')
    open(hdr,'w').write(h)
h=open(hdr).read()
if 'func_8C05B114_orig' not in h:
    h=h.replace('#endif /* GAME_FUNCTIONS_H */','void func_8C05B114_orig(SH4CPU *cpu);\n#endif /* GAME_FUNCTIONS_H */')
    open(hdr,'w').write(h)
pat=re.compile(r'^((?:static void t?impl|void t?func)_([0-9A-F]{8})\(SH4CPU \*cpu(?:, uint32_t entry)?\) \{\n(?:    switch \(entry\) \{\n(?:.*\n)*?    \}\n)?L_\2:;\n)(?!    TRACE_FN)',re.M)
n=0
for f in glob.glob('src/game/game_code_*.c'):
    s=open(f).read()
    s=re.sub(r'^    (t?func)_([0-9A-F]{8})\(cpu\); /\* bsr \*/$',r'    ABI_BSR(\1_\2, 0x\2u); /* bsr */',s,flags=re.M)
    # guest setjmp (0x8C06A5D0) call sites and guest longjmp (0x8C06A636) definition
    def sj(m):
        return m.group(1) + m.group(2).replace('sh4_call_indirect(cpu);', 'SH4_SETJMP_CALL(cpu);', 1)
    s=re.sub(r'(cpu->r\[(\d+)\] = 0x0C06A5D0u;[^\n]*\n)((?:.*\n){0,12}?.*/\* jsr @r\2 \*/\n.*\n    sh4_call_indirect\(cpu\);)', lambda m: m.group(1)+m.group(3).replace('sh4_call_indirect(cpu);','SH4_SETJMP_CALL(cpu);'), s)
    s=s.replace('void func_8C06A636(SH4CPU *cpu) {\n','void func_8C06A636_orig(SH4CPU *cpu) {\n')
    s=re.sub(r'(cpu->r\[(\d+)\] = 0x0C06F9D4u;[^\n]*\n)((?:.*\n){0,12}?.*/\* jsr @r\2 \*/\n.*\n    sh4_call_indirect\(cpu\);)', lambda m: m.group(1)+m.group(3).replace('sh4_call_indirect(cpu);','SH4_COSETJMP_CALL(cpu);'), s)
    s=s.replace('void func_8C06F960(SH4CPU *cpu) {\n','void func_8C06F960_orig(SH4CPU *cpu) {\n')
    # set-perspective (angle, aspect): wrapped in src/gfx.c for the widescreen setting
    s=s.replace('void func_8C05B114(SH4CPU *cpu) {','void func_8C05B114_orig(SH4CPU *cpu) {')
    # scheduler loop: remember the last tasks run (printed if it ever calls a null task)
    sl='    cpu->pr = 0x8C05F2E6u; cpu->pc = cpu->r[3]; /* jsr @r3 */\n'
    if 'totd_sched_ring' not in s: s=s.replace(sl,'    { extern uint32_t totd_sched_ring[]; extern unsigned totd_sched_n; totd_sched_ring[totd_sched_n & 31] = cpu->r[14]; totd_sched_ring[32 + (totd_sched_n & 31)] = cpu->r[3]; totd_sched_n++; }\n'+sl)
    s2,k=pat.subn(lambda m:m.group(1)+'    TRACE_FN(0x%su);\n'%m.group(2),s)
    n+=k
    open(f,'w').write(s2)
print('instrumented',n)
late(open(hdr).read())
