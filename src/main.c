/**
 * The Typing of the Dead - Static Recompilation
 *
 * Native port of The Typing of the Dead (Sega, Dreamcast, 2000, US v1.004) built from the
 * original SH-4 binary translated ahead of time to C. Not an emulator.
 *
 * Uses the dcrecomp framework for CPU state, hardware abstraction and platform.
 */

#include "recompiler/sh4_cpu.h"
#include "hal/dc_hardware.h"
#include "hal/dc_bios.h"
#include "hal/pvr2.h"
#include "platform/platform.h"
#include "game/game_functions.h"
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "plat.h"
static int totd_dbg_on(void) { static int v = -1; if (v < 0) v = getenv("TOTD_DBG") ? 1 : 0; return v; }

#define DC_SCREEN_WIDTH  640
#define DC_SCREEN_HEIGHT 480

#define GAME_DATA_DIR "disc"
#define GAME_TITLE    "The Typing of the Dead"

/* The binary's own entry point. Its bootstrap only configures CCR and jumps to 0x8C0DA540, so it can run for real:
 *
 *   0x8C01000C  mov.l @(0x8C010024), r0   ; r0 = 0xFF00001C (CCR)
 *   0x8C01000E  mov.l @r0, r1
 *   0x8C010010  mov.l @(0x8C010028), r2   ; r2 = 0x000089AF
 *   0x8C010012  and   r2, r1
 *   0x8C010014  mov.w @(0x8C010020), r2   ; r2 = 0x0800
 *   0x8C010016  or    r2, r1
 *   0x8C010018  mov.l r1, @r0             ; write CCR
 *   0x8C01001A  mov.l @(0x8C01002C), r0   ; r0 = 0x8C0DA540
 *   0x8C01001C  jmp   @r0                 ; -> the real main
 */
#define GAME_ENTRY_FUNC func_8C010000

/* Indirect dispatch (implemented in dispatch_table.c) */
void sh4_call_indirect(SH4CPU *cpu);
void sh4_jump_indirect(SH4CPU *cpu);

/* Function-entry trace, armed by environment:
 *   TOTD_TRACE_FROM=8C0F49A8  start when this function is entered (0 = at boot)
 *   TOTD_TRACE_MAX=400        entries to print */
int g_trace_on = 0;
static uint32_t g_trace_from = 0xFFFFFFFFu;
static long g_trace_left = 0;
/* TOTD_RING_FAD=479225: keep the last 512 function entries and dump them when
 * the game reads that disc sector. */
static struct { uint32_t addr, r4, r5, pr; } g_ring[4096];
static unsigned g_ring_n = 0;
static uint32_t g_ring_fad = 0;
extern void (*dcrecomp_gdrom_read_hook)(uint32_t fad, uint32_t count, uint32_t dest);
/* Which program is loaded at 0x8C489680: both PRG.AFS entries load there, and
 * the dispatcher has to know which set of recompiled functions is live. */
int g_overlay_id = 0;
unsigned totd_cnt[8]; uint32_t totd_sched_ring[64]; unsigned totd_sched_n; unsigned totd_typ[8];
#define FAD_GAME_BIN 478718u   /* PRG.AFS + 1 sector  */
#define FAD_TEST_BIN 479225u   /* PRG.AFS + 0xFE000   */
/* The per-chapter programs (BOSS.AFS bs1..bs6) all load at 0x8C5070E0. */
int g_boss_id = 0;
static const uint32_t FAD_BOSS[6] = { 478650u, 478657u, 478670u, 478682u, 478691u, 478700u };
static void ring_dump(uint32_t fad, uint32_t count, uint32_t dest) {
    (void)count;
    if ((dest & 0x1FFFFFFFu) == 0x0C5070E0u) {
        g_boss_id = 0;
        for (int i = 0; i < 6; i++) if (fad == FAD_BOSS[i]) g_boss_id = i + 1;
        printf("[OVL] chapter program bs%d loaded (fad %u)\n", g_boss_id, fad);
    }
    if ((dest & 0x1FFFFFFFu) == 0x0C489680u) {
        g_overlay_id = (fad == FAD_TEST_BIN) ? 1 : 0;
        printf("[OVL] %s loaded (fad %u)\n", g_overlay_id ? "test.bin" : "game.bin", fad);
    }
    if (!g_ring_fad || fad != g_ring_fad) return;
    unsigned total = g_ring_n < 512 ? g_ring_n : 512;
    for (unsigned i = total; i > 0; i--) {
        unsigned k = (g_ring_n - i) & 511;
        printf("[R] %08X r4=%08X r5=%08X pr=%08X\n", g_ring[k].addr, g_ring[k].r4, g_ring[k].r5, g_ring[k].pr);
    }
    g_ring_fad = 0;
}
/* TOTD_PROFILE=1: count function entries, print the top ones every 3 s. */
static int g_profile;
static SH4CPU *g_prof_cpu;
static struct { uint32_t addr; uint32_t n; } g_prof[65536];
static void profile_hit(uint32_t addr) {
    static clock_t last;
    unsigned h = (addr * 2654435761u) >> 16;
    while (g_prof[h].addr && g_prof[h].addr != addr) h = (h + 1) & 65535;
    g_prof[h].addr = addr; g_prof[h].n++;
    static unsigned tick;
    if ((++tick & 0xFFFFF) || clock() - last < 3 * CLOCKS_PER_SEC) return;
    last = clock();
    { const char *pk = getenv("TOTD_PEEK2");
      if (pk) { int deref = (*pk == '*'); uint32_t p = (uint32_t)strtoul(pk + deref, NULL, 16);
        if (deref) p = sh4_read32(g_prof_cpu, p);
        if ((p & 0x1F000000u) != 0x0C000000u) p = 0x8C000000u;
        printf("[PEEK] %08X:", p);
        for (int i = 0; i < 40; i++) printf(" %08X", sh4_read32(g_prof_cpu, p + i * 4));
        printf("\n"); } }
    printf("[PROF]");
    for (int k = 0; k < (g_profile > 1 ? g_profile : 44); k++) {
        int best = -1;
        for (int i = 0; i < 65536; i++) if (g_prof[i].n && (best < 0 || g_prof[i].n > g_prof[best].n)) best = i;
        if (best < 0) break;
        printf(" %08X:%u", g_prof[best].addr, g_prof[best].n);
        g_prof[best].n = 0;
    }
    printf("\n");
    memset(g_prof, 0, sizeof g_prof);
}
void totd_trace(SH4CPU *cpu, uint32_t addr) {
    if (addr == 0x8C0637A4u) { static int on = -1, n; static unsigned long calls;
        if (on < 0) on = getenv("TOTD_XMTRX") ? atoi(getenv("TOTD_XMTRX")) : 0;
        calls++;
        if (on && calls >= (unsigned long)on && n < 12) { n++;
            printf("[XM] call %lu r4=%08X r5=%08X fr0=%g fr1=%g fr4=%g xf:", calls, cpu->r[4], cpu->r[5], cpu->fr[0], cpu->fr[1], cpu->fr[4]);
            for (int i = 0; i < 16; i++) printf(" %g", cpu->xf[i]);
            printf(" | center+R:");
            for (int i = 0; i < 4; i++) { uint32_t w = sh4_read32(cpu, cpu->r[4] + 12 + i * 4); float f; memcpy(&f, &w, 4); printf(" %g", f); }
            printf(" | r5:");
            for (int i = 0; i < 8; i++) { uint32_t w = sh4_read32(cpu, cpu->r[5] + i * 4); float f; memcpy(&f, &w, 4); printf(" %g", f); }
            printf("\n"); } }
    { static int mw = -1; static uint32_t mwa, last, prevfn, prevpr;
      if (mw < 0) { const char *e = getenv("TOTD_MEMWATCH"); mw = e ? 1 : 0; if (e) mwa = (uint32_t)strtoul(e, NULL, 16); }
      if (mw) { uint32_t v = sh4_read32(cpu, mwa);
          if (v != last) { printf("[MEM] %08X: %08X -> %08X seen at entry of %08X (pr=%08X), previous entry %08X (pr=%08X)\n",
                                  mwa, last, v, addr, cpu->pr, prevfn, prevpr); last = v; }
          prevfn = addr; prevpr = cpu->pr; } }
    { static int nw = -1, was, reports; static uint32_t last[12]; static unsigned ln;
      if (nw < 0) nw = getenv("TOTD_NANWATCH") != NULL;
      if (nw) {
          int bad = 0;
          for (int i = 0; i < 16; i++) { uint32_t u1, u2; memcpy(&u1, &cpu->fr[i], 4); memcpy(&u2, &cpu->xf[i], 4);
              if ((u1 & 0x7F800000u) == 0x7F800000u || (u2 & 0x7F800000u) == 0x7F800000u) bad |= 1; }
          if (bad && !was && reports < 8) { reports++;
              printf("[NAN] first seen entering %08X (pr=%08X fpscr=%08X); previous:", addr, cpu->pr, cpu->fpscr);
              for (int i = 1; i <= 12; i++) printf(" %08X", last[(ln - i) % 12]);
              printf("\n   fr="); for (int i = 0; i < 16; i++) printf("%g ", cpu->fr[i]);
              printf("\n   xf="); for (int i = 0; i < 16; i++) printf("%g ", cpu->xf[i]);
              printf("\n"); }
          was = bad; last[ln++ % 12] = addr; return;
      } }
    if (g_profile) { g_prof_cpu = cpu; profile_hit(addr); return; }
    if (g_ring_fad && (addr < 0x8C063700u || addr >= 0x8C489680u)) {   /* game-level code only: skip libraries and IRQ noise */
        unsigned k = g_ring_n++ & 4095;
        g_ring[k].addr = addr; g_ring[k].r4 = cpu->r[4]; g_ring[k].r5 = cpu->r[15]; g_ring[k].pr = cpu->pr;
        if (g_trace_from == 0xFFFFFFFFu) return;
    }
    { static int armed = -1; static uint32_t after;
      if (armed < 0) { const char *e = getenv("TOTD_TRACE_AFTER_MS"); after = e ? (uint32_t)atoi(e) : 0; armed = after ? 0 : 1; }
      if (!armed) { static unsigned c; if ((++c & 1023) || platform_get_ticks_ms() < after) return; armed = 1; } }
    if (g_trace_from != 0) {
        if (addr != g_trace_from) return;
        g_trace_from = 0;
    }
    if (g_trace_left-- <= 0) { g_trace_on = 0; return; }
    printf("[T] %08X r4=%08X r5=%08X r6=%08X r0=%08X pr=%08X sp=%08X\n",
           addr, cpu->r[4], cpu->r[5], cpu->r[6], cpu->r[0], cpu->pr, cpu->r[15]);
}
#ifdef DCRECOMP_ABI_CHECK
void totd_abi_check(SH4CPU *cpu, const uint32_t *saved, uint32_t addr) {
    static uint32_t seen[64]; static int nseen = 0;
    for (int i = 0; i < 8; i++) {
        if (cpu->r[8 + i] == saved[i]) continue;
        for (int k = 0; k < nseen; k++) if (seen[k] == addr) return;
        if (nseen >= 64) return;
        seen[nseen++] = addr;
        printf("[ABI-BSR] func_%08X changed r%d: %08X -> %08X\n", addr, 8 + i, saved[i], cpu->r[8 + i]);
        return;
    }
}
#endif

/* setjmp/longjmp. The game's scheduler setjmps and its tasks longjmp back out;
 * recompiled code cannot unwind a native stack by restoring guest registers,
 * so each guest setjmp is paired with a host one (see SH4_SETJMP_CALL in
 * game_functions.h).
 *
 * The scheduler is re-entrant: a task can run it again, and the inner run
 * saves the one guest jmp_buf (0x0C52D648) on its stack and puts it back when
 * it leaves. The host buffers therefore cannot be keyed by the guest buffer's
 * address - the outer run's host frame would be replaced by the inner one's,
 * and a later longjmp would land in a frame that has returned. They are keyed
 * by the guest stack pointer at the setjmp, which the guest longjmp restores. */
static struct { uint32_t sp; jmp_buf host; } g_jmp[8];
jmp_buf *totd_setjmp_slot(SH4CPU *cpu) {
    uint32_t sp = cpu->r[15];
    int slot = -1;
    for (int i = 0; i < 8; i++) {
        if (g_jmp[i].sp && g_jmp[i].sp < sp) g_jmp[i].sp = 0;   /* deeper frames have returned */
        if (g_jmp[i].sp == sp) slot = i;
    }
    for (int i = 0; slot < 0 && i < 8; i++) if (!g_jmp[i].sp) slot = i;
    if (slot < 0) { printf("[SETJMP] more than 8 nested schedulers\n"); slot = 0; }
    g_jmp[slot].sp = sp;
    { static int deepest = 1; int live = 0;
      for (int i = 0; i < 8; i++) live += g_jmp[i].sp != 0;
      if (live > deepest) { deepest = live; printf("[SETJMP] scheduler nested %d deep\n", live); } }
    return &g_jmp[slot].host;
}
uint32_t totd_lj_ring[16][4]; unsigned totd_lj_n;
void func_8C06A636(SH4CPU *cpu) {
    { uint32_t *e = totd_lj_ring[totd_lj_n++ & 15];       /* code, pending task, current task, caller */
      e[0] = cpu->r[5]; e[1] = sh4_read32(cpu, 0x0C52D6E4u); e[2] = sh4_read32(cpu, 0x0C52D6E0u); e[3] = cpu->pr; }
    func_8C06A636_orig(cpu);            /* restores guest registers, sets r0 */
    uint32_t sp = cpu->r[15];
    for (int i = 0; i < 8; i++)
        if (g_jmp[i].sp == sp) { void totd_verify_reset(void); totd_verify_reset(); longjmp(g_jmp[i].host, 1); }
    printf("[LONGJMP] no host frame for guest sp %08X\n", sp);
}

/* A second setjmp/longjmp pair: the C library's (0x8C06F9D4 / 0x8C06F960),
 * used by the memory card library. That library runs each drive's work on a
 * cooperative thread with a stack of its own: a tick, called from the bus
 * interrupt, setjmps and then longjmps into each thread that is due, and a
 * thread waits by setjmp-ing its own buffer and longjmp-ing back to the tick.
 * Jumping *into* a context like that is not an unwind, so host longjmp alone
 * cannot do it. Each guest thread therefore gets a coroutine with a stack of
 * its own (plat_co_*: a fiber on Windows, a ucontext elsewhere; "fiber" below):
 *   - a guest setjmp records a host jmp_buf and the fiber it was made on;
 *   - a guest longjmp to a buffer of this fiber is a host longjmp;
 *   - to a buffer of another fiber, a switch to it, which then longjmps;
 *   - to a buffer nothing has setjmp-ed with its current contents (a new
 *     thread: the library fills in a stack pointer and entry point by hand),
 *     a new fiber that calls the entry point.
 * Buffers are matched by address plus the stack pointer and return address
 * stored in them, because the library reuses thread slots. */
typedef struct { uint32_t buf, sp, pr; void *fiber; jmp_buf host; } CoSlot;
static CoSlot g_co[96];
static void *g_co_main;
static CoSlot *g_co_resume;
static SH4CPU *g_co_cpu;
static void co_init(void) {
    if (g_co_main) return;
    g_co_main = plat_co_current();
}
static CoSlot *co_find(uint32_t buf) {
    CoSlot *spare = NULL;
    for (int i = 0; i < 96; i++) {
        if (g_co[i].buf == buf) return &g_co[i];
        if (!g_co[i].buf && !spare) spare = &g_co[i];
    }
    if (!spare) { printf("[CO] out of jmp_buf slots\n"); spare = &g_co[0]; }
    memset(spare, 0, sizeof *spare);
    spare->buf = buf;
    return spare;
}
jmp_buf *totd_co_setjmp(SH4CPU *cpu) {
    co_init();
    CoSlot *s = co_find(cpu->r[4]);
    s->sp = cpu->r[15]; s->pr = cpu->pr; s->fiber = plat_co_current();
    return &s->host;
}
static void co_fiber_main(void *arg) {
    SH4CPU *cpu = g_co_cpu;
    (void)arg;
    cpu->pc = cpu->pr;                  /* the entry point the library put in the buffer */
    sh4_call_indirect(cpu);
    printf("[CO] a memory card thread returned from its entry point\n");
    for (;;) plat_co_switch(g_co_main);
}
/* Running again on this fiber: whoever switched here named the buffer to resume. */
static void co_arrive(void) {
    CoSlot *s = g_co_resume;
    g_co_resume = NULL;
    if (s) longjmp(s->host, 1);
    printf("[CO] fiber resumed with nothing to resume\n");
}
void func_8C06F960(SH4CPU *cpu) {
    uint32_t buf = cpu->r[4];
    co_init();
    func_8C06F960_orig(cpu);            /* restores the guest registers, sets r0 */
    CoSlot *s = co_find(buf);
    int live = s->fiber && s->sp == sh4_read32(cpu, buf) && s->pr == sh4_read32(cpu, buf + 8);
    if (live && s->fiber == plat_co_current()) longjmp(s->host, 1);
    if (live) { g_co_resume = s; plat_co_switch(s->fiber); co_arrive(); return; }
    if (s->fiber && s->fiber != g_co_main && s->fiber != plat_co_current()) plat_co_delete(s->fiber);
    s->fiber = plat_co_create(1 << 20, co_fiber_main, NULL);
    s->sp = s->pr = 0xFFFFFFFFu;        /* not resumable until the thread setjmps it itself */
    if (!s->fiber) { printf("[CO] cannot create a fiber\n"); return; }
    g_co_cpu = cpu; g_co_resume = NULL;
    plat_co_switch(s->fiber);
    co_arrive();
}

/* Debug aid: on a call to an address with no code, show registers and the
 * object r14 points at (usually the table the null pointer came from). */
void totd_null_call(SH4CPU *cpu) {
    if (cpu->pr == 0x8C05F2E6u) { static int once; if (!once) { once = 1;
        printf("[SCHED] last tasks before the null (oldest first):");
        for (unsigned i = 0; i < 32; i++) { unsigned k = (totd_sched_n + i) & 31; printf(" %08X(fn %08X next-now %08X)", totd_sched_ring[k], totd_sched_ring[32 + k], sh4_read32(cpu, totd_sched_ring[k] + 24)); }
        if (g_ring_fad) { printf("\n[SCHED] last function entries (addr sp pr r4):\n");
            for (unsigned i = 4096 - 160; i < 4096; i++) { unsigned k = (g_ring_n + i) & 4095; printf("  %08X sp=%08X pr=%08X r4=%08X\n", g_ring[k].addr, g_ring[k].r5, g_ring[k].pr, g_ring[k].r4); } }
        printf("\n[SCHED] last longjmps (code, pending, current, caller):");
        for (unsigned i = 0; i < 16; i++) { uint32_t *e = totd_lj_ring[(totd_lj_n + i) & 15]; printf(" %u,%08X,%08X,%08X", e[0], e[1], e[2], e[3]); }
        printf("\n"); } }
    { static uint32_t seen[256][2]; static int ns; int k;
      for (k = 0; k < ns; k++) if (seen[k][0] == cpu->pc && seen[k][1] == cpu->pr) break;
      if (k == ns && ns < 256) { seen[ns][0] = cpu->pc; seen[ns][1] = cpu->pr; ns++;
          printf("[UNRES2] call to %08X from pr=%08X (r4=%08X r5=%08X)\n", cpu->pc, cpu->pr, cpu->r[4], cpu->r[5]); } }
    { static int once2;
      if (!once2 && cpu->pr == 0x8C05F2E6u && cpu->pc == 0) { once2 = 1;
          static const uint32_t ad[] = { 0x0C9398E0u, 0x0C60E7D0u, 0x0C60E790u, 0x0C60E6E0u, 0x0C52D640u, 0x0C52D6E0u };
          printf("[NULLTASK] r14=%08X r4=%08X\n", cpu->r[14], cpu->r[4]);
          { uint32_t t = 0x0C5DBA48u; printf("[WALK]");
            for (int h = 0; h < 80 && (t & 0x1F000000u) == 0x0C000000u; h++) { printf(" %08X(%08X)", t, sh4_read32(cpu, t)); t = sh4_read32(cpu, t + 24); if (t == 0x0C5DBA48u) break; }
            printf(" -> %08X\n", t); }
          { uint32_t t = 0x0C9398E0u;
            for (int h = 0; h < 14 && (t & 0x1F000000u) == 0x0C000000u; h++) { printf("[CHAIN] %08X:", t);
                for (int i = 0; i < 12; i++) printf(" %08X", sh4_read32(cpu, t + i * 4)); printf("\n"); t = sh4_read32(cpu, t + 24); }
            printf("[CHAIN] end %08X\n", t);
            t = 0x0C5DBA48u; printf("[CHAIN] root %08X:", t); for (int i = 0; i < 28; i++) printf(" %08X", sh4_read32(cpu, t + i * 4)); printf("\n"); }
          for (int k = 0; k < 6; k++) { printf("[NULLTASK] %08X:", ad[k]);
              for (int i = 0; i < 16; i++) printf(" %08X", sh4_read32(cpu, ad[k] + i * 4)); printf("\n"); } } }
    { static int once;
      if (!once && g_ring_fad == 1 && cpu->pr == 0x8C05F2E6u && cpu->pc == 0) { once = 1;
          unsigned total = g_ring_n < 700 ? g_ring_n : 700;
          for (unsigned i = total; i >= 1; i--) { unsigned k = (g_ring_n - i) & 4095;
              printf("[R] %08X r4=%08X r5=%08X pr=%08X\n", g_ring[k].addr, g_ring[k].r4, g_ring[k].r5, g_ring[k].pr); } } }
}
void totd_unresolved(SH4CPU *cpu) {
    static uint32_t seen[16]; static int n;
    for (int i = 0; i < n; i++) if (seen[i] == cpu->pr) return;
    if (n < 16) seen[n++] = cpu->pr;
    printf("[UNRES] r0-7 :"); for (int i = 0; i < 8; i++) printf(" %08X", cpu->r[i]); printf("\n");
    printf("[UNRES] r8-15:"); for (int i = 8; i < 16; i++) printf(" %08X", cpu->r[i]); printf("\n");
    const char *pk = getenv("TOTD_PEEK");
    if (pk) {
        uint32_t p = (uint32_t)strtoul(pk, NULL, 16);
        uint32_t q = sh4_read32(cpu, p);
        printf("[UNRES] peek [%08X]=%08X:", p, q);
        if ((q & 0x1F000000u) == 0x0C000000u)
            for (int i = 0; i < 24; i++) printf(" %08X", sh4_read32(cpu, q + i * 4));
        printf("\n");
    }
    for (int k = 0; k < 16; k++) {
        uint32_t p = cpu->r[k];
        if ((p & 0x1F000000u) != 0x0C000000u || (p & 3)) continue;
        printf("[UNRES] @r%d %08X:", k, p);
        for (int i = 0; i < 24; i++) printf(" %08X", sh4_read32(cpu, p + i * 4));
        printf("\n");
    }
}

static void trace_setup(void) {
    if (getenv("TOTD_PROFILE")) { g_profile = atoi(getenv("TOTD_PROFILE")); if (g_profile < 1) g_profile = 1; g_trace_on = 1; }
    if (getenv("TOTD_NANWATCH")) g_trace_on = 1;
    { void totd_install_crash_hook(void); totd_install_crash_hook(); }
    { void totd_verify_init(void); totd_verify_init(); }
    const char *f = getenv("TOTD_TRACE_FROM"), *m = getenv("TOTD_TRACE_MAX");
    dcrecomp_gdrom_read_hook = ring_dump;
    const char *rf = getenv("TOTD_RING_FAD");
    if (rf) { g_ring_fad = (uint32_t)strtoul(rf, NULL, 10); dcrecomp_gdrom_read_hook = ring_dump; g_trace_on = 1; }
    if (!f) return;
    g_trace_from = (uint32_t)strtoul(f, NULL, 16);
    g_trace_left = m ? atol(m) : 300;
    g_trace_on = 1;
}

static SH4CPU g_cpu;
static DCHardware *g_hw = NULL;

/* VBlank/IRQ entry.
 *
 * Byte-for-byte the same Katana SDK dispatcher Crazy Taxi uses, at a different
 * link address: seven register pushes at 0x8C13E090 falling into the body at
 * 0x8C13E09E, which reads SB_ISTNRM, tests bit 3 and calls the VBlank ISR at
 * 0x8C13DA40. That ISR increments the frame counter at 0x8C2D1A34 that the
 * init wait loop in func_8C103D74 spins on.
 *
 * On hardware this is reached through VBR+0x600, via a trampoline copied into
 * low RAM at boot that the recompiler never sees - so it has to be registered
 * explicitly. Reproduce the pushes here rather than editing generated code.
 */
static void cc_irq_handler(SH4CPU *cpu) {
    /* The game routes Holly's interrupts to two levels. Level 13 (video) goes
     * to the dispatcher below. Level 11 - controller bus transfer finished,
     * disc and sound events - has its own, func_8C10670A, which takes the
     * interrupt code (0x360) in r4 and walks the handler chains the game
     * registered. The memory card library runs entirely off that one: without
     * it a card is detected on the bus and never mounted. */
    { uint32_t nrm = dc_hw_get_istnrm(g_hw), ext = dc_hw_get_istext(g_hw);
      if (!(nrm & dc_hw_read32(g_hw, 0x005F6930)) && !(ext & dc_hw_read32(g_hw, 0x005F6934)) &&
          ((nrm & dc_hw_read32(g_hw, 0x005F6920)) || (ext & dc_hw_read32(g_hw, 0x005F6924)))) {
          static int off = -1; if (off < 0) off = getenv("TOTD_NO_IRL11") ? 1 : 0;
          if (!off) { cpu->r[4] = 0x360; func_8C10670A(cpu); return; }
      } }
    for (int i = 14; i >= 8; i--) {
        cpu->r[15] -= 4;
        sh4_write32(cpu, cpu->r[15], cpu->r[i]);
    }
    func_8C101580(cpu);
}

/* dir/name with the name spelled the way it is on disk. Windows does not
 * care about the case of file names; a disc dump made there can name a track
 * "Track03.bin" in its .gdi and "track03.bin" in the folder. */
typedef struct { const char *want; char found[300]; } NameMatch;
static int name_match(const char *name, int is_dir, void *user) {
    NameMatch *m = user; size_t i = 0;
    (void)is_dir;
    for (; name[i] && m->want[i]; i++) if (tolower((unsigned char)name[i]) != tolower((unsigned char)m->want[i])) return 0;
    if (name[i] || m->want[i] || i >= sizeof m->found) return 0;
    strcpy(m->found, name);
    return 1;
}
static void disc_path(char *out, size_t cap, const char *dir, const char *name) {
    snprintf(out, cap, "%s/%s", dir, name);
    FILE *f = fopen(out, "rb");
    if (f) { fclose(f); return; }
    NameMatch m; m.want = name; m.found[0] = 0;
    plat_list_dir(dir, name_match, &m);
    if (m.found[0]) snprintf(out, cap, "%s/%s", dir, m.found);
}

static int load_game_binary(SH4CPU *cpu, const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "ERROR: Cannot open %s\n", path);
        return -1;
    }

    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    uint32_t load_offset = GAME_LOAD_ADDR & cpu->ram_mask;
    if ((uint32_t)(load_offset + size) > cpu->ram_size) {
        fprintf(stderr, "ERROR: Binary too large (%ld bytes)\n", size);
        fclose(f);
        return -1;
    }

    size_t read = fread(cpu->ram + load_offset, 1, size, f);
    fclose(f);

    printf("[BOOT] Loaded %s: %zu bytes at 0x%08X\n", path, read, GAME_LOAD_ADDR);
    return 0;
}

/* BIOS-like state the game expects to find already set up. */
static void dc_bios_init(SH4CPU *cpu) {
    /* The BIOS leaves "SEGA" repeating through this region. */
    uint32_t bios_start = 0x8C00C000 & cpu->ram_mask;
    uint32_t bios_end   = 0x8C00F400 & cpu->ram_mask;
    uint32_t sega = 0x41474553u; /* "SEGA" little-endian */
    for (uint32_t off = bios_start; off < bios_end; off += 4) {
        memcpy(cpu->ram + off, &sega, 4);
    }

    cpu->pc     = GAME_LOAD_ADDR;
    cpu->r[15]  = 0x8C00FC00u;   /* stack pointer */
    cpu->vbr    = 0x8C00F400u;   /* vector base */
    cpu->sr     = 0x700000F0u;   /* supervisor, interrupts masked */
    cpu->fpscr  = 0x00040001u;   /* DN=1, round to nearest */
    cpu->pr     = 0;             /* top of the call chain */

    printf("[BOOT] Dreamcast BIOS state initialized\n");
    printf("[BOOT]   SR=0x%08X VBR=0x%08X SP=0x%08X FPSCR=0x%08X\n",
           cpu->sr, cpu->vbr, cpu->r[15], cpu->fpscr);
}

/* Mount the data tracks named in <datadir>/gdi/<anything>.gdi. Returns how many. */
static int gdi_match(const char *name, int is_dir, void *user) {       /* the first *.gdi */
    NameMatch *m = user; size_t l = strlen(name);
    if (is_dir || l < 4 || l >= sizeof m->found) return 0;
    for (int i = 0; i < 4; i++) if (tolower((unsigned char)name[l - 4 + i]) != m->want[i]) return 0;
    strcpy(m->found, name);
    return 1;
}
static int totd_mount_gdi(const char *datadir) {
    char dir[600], path[900], line[512];
    int mounted = 0;
    NameMatch gdi; gdi.want = ".gdi"; gdi.found[0] = 0;
    snprintf(dir, sizeof dir, "%s/gdi", datadir);
    if (!plat_list_dir(dir, gdi_match, &gdi) || !gdi.found[0]) return 0;
    snprintf(path, sizeof path, "%s/%s", dir, gdi.found);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    while (fgets(line, sizeof line, f)) {
        int num, lba, type, ssz; char name[300];
        /* <track> <lba> <type> <sector size> <file name, maybe quoted> <offset> */
        if (sscanf(line, "%d %d %d %d \"%299[^\"]\"", &num, &lba, &type, &ssz, name) != 5 &&
            sscanf(line, "%d %d %d %d %299s", &num, &lba, &type, &ssz, name) != 5) continue;
        for (char *c = name + strlen(name); c > name && (c[-1] == '\r' || c[-1] == '\n'); ) *--c = 0;
        if (type != 4 || lba < 45000) continue;
        static char keep[8][900]; if (mounted >= 8) break;
        disc_path(keep[mounted], sizeof keep[0], dir, name);
        sh4_bios_set_gdrom_track(keep[mounted], (uint32_t)lba + 150);
        printf("[BOOT] disc track %d: %s at FAD %d\n", num, keep[mounted], lba + 150);
        mounted++;
    }
    fclose(f);
    return mounted;
}

static int totd_main(int argc, char *argv[]) {
    const char *datadir = GAME_DATA_DIR;

    /* Unbuffered: this process is normally killed rather than exited, and a
     * block-buffered tail is lost exactly when the log matters most. MSVC
     * rejects _IOLBF with a zero size outright, so _IONBF it is. */
    setvbuf(stdout, NULL, _IONBF, 0);

    printf("=== %s ===\n", GAME_TITLE);
    printf("Static Recompilation (Sega Dreamcast / SH-4)\n");
    printf("Powered by dcrecomp framework\n\n");

    if (argc > 1) {
        datadir = argv[1];
    }

    sh4_init_ex(&g_cpu, DC_RAM_SIZE_16MB);

    g_hw = dc_hw_init();
    if (!g_hw) {
        fprintf(stderr, "FATAL: Hardware init failed\n");
        sh4_destroy(&g_cpu);
        return 1;
    }

    sh4_set_hardware(g_hw);
    sh4_set_cpu_ref(&g_cpu);
    { extern SH4CPU *dcrecomp_watch_cpu; dcrecomp_watch_cpu = &g_cpu;
    { void totd_audio_init(void); totd_audio_init(); } }

    dc_pvr_init(g_hw);
    dc_maple_init(g_hw);
    /* Port A: keyboard (player 1). Port B: a pad for anything that wants one. */
    dc_maple_set_device(g_hw, 0, MAPLE_DEV_KEYBOARD);
    /* With two_keyboards = 1 (or TOTD_KB2 for testing): a second keyboard there
     * instead, for player 2. */
    extern int totd_two_keyboards(void);
    dc_maple_set_device(g_hw, 1, (getenv("TOTD_KB2") || totd_two_keyboards()) ? MAPLE_DEV_KEYBOARD : MAPLE_DEV_CONTROLLER);
    /* Port C: the pad the game wants its memory card in ("Controller with memory
     * card -> Port C or D"). */
    dc_maple_set_device(g_hw, 2, MAPLE_DEV_CONTROLLER);
    /* A memory card in that pad, kept in save\memcard.bin (TOTD_MEMCARD=path
     * to use another file, TOTD_MEMCARD=none for no card). */
    { const char *mc = getenv("TOTD_MEMCARD");
      if (!mc) { plat_mkdir("save"); { extern const char *totd_save_path(const char *, const char *); mc = totd_save_path("memcard", "bin"); } }
      if (strcmp(mc, "none")) dc_maple_attach_vmu(g_hw, 2, mc); }
    dc_aica_init(g_hw);
    dc_gdrom_init(g_hw);

    char path[512];
    disc_path(path, sizeof(path), datadir, "1ST_READ.BIN");
    printf("[BOOT] Loading game data from %s/...\n", datadir);
    if (load_game_binary(&g_cpu, path) < 0) {
        printf("\nNo game binary at '%s'.\n", path);
        printf("Run setup first with your own disc image:\n");
        printf("  python tools/setup.py <folder containing the .gdi file>\n");
        goto cleanup;
    }

    if (platform_init(DC_SCREEN_WIDTH, DC_SCREEN_HEIGHT, GAME_TITLE) < 0) {
        fprintf(stderr, "FATAL: Platform init failed\n");
        goto cleanup;
    }

    pvr2_ta_init();
    if (pvr2_render_init(DC_SCREEN_WIDTH, DC_SCREEN_HEIGHT) < 0) {
        fprintf(stderr, "WARNING: PVR2 renderer init failed (running without rendering)\n");
    }

    dc_bios_init(&g_cpu);

    /* The BIOS leaves a table of syscall entry points in low RAM; this game
     * reads its system settings through it (thunks at 0x8C143368 jump via
     * 0x8C0000B8). Booting without a BIOS leaves that table zeroed, so those
     * calls land on address 0. */
    sh4_bios_install_vectors(&g_cpu);

    /* The game asks the drive for absolute sectors, so serve raw sectors from
     * the dump's own track files (copied to <data>/gdi by tools/setup.py). The
     * .gdi lists them: every data track (type 4) of the high-density area,
     * which starts at LBA 45000. A GD-ROM command addresses frames (FAD), 150
     * higher than the LBA. */
    if (!totd_mount_gdi(datadir)) {
        printf("\nNo .gdi with data tracks under '%s/gdi'. Run tools/setup.py again.\n", datadir);
        goto cleanup;
    }
    { extern void totd_wordpack_init(void); totd_wordpack_init(); }   /* src/wordpack.c: words of another language */

    /* The sound driver runs on the AICA's ARM7, which dcrecomp executes, so the
     * driver is the real one off the disc; src/audio.c mixes the channels
     * it programs. */

    /* Katana IRQ dispatcher: pushes r14..r8 at 0x8C101572, body at 0x8C101580. */
    sh4_set_irq_handler(cc_irq_handler);

    trace_setup();
    printf("[BOOT] Starting game execution at 0x%08X...\n\n", g_cpu.pc);

    GAME_ENTRY_FUNC(&g_cpu);

    printf("[BOOT] Entry returned, entering main loop\n");

    uint64_t last_time = platform_get_ticks_ms();
    int frames = 0;

    while (g_cpu.running && platform_poll_events(g_hw)) {
        dc_pvr_wait_vblank(g_hw);
        platform_swap_buffers();

        frames++;
        uint64_t now = platform_get_ticks_ms();
        if (now - last_time >= 1000) {
            char title[128];
            snprintf(title, sizeof(title), "%s [%d FPS]", GAME_TITLE, frames);
            platform_set_title(title);
            frames = 0;
            last_time = now;
        }

        uint64_t frame_time = platform_get_ticks_ms() - now;
        if (frame_time < 16) {
            platform_sleep_ms(16 - (uint32_t)frame_time);
        }
    }

cleanup:
    printf("\n[BOOT] Shutting down...\n");
    pvr2_render_destroy();
    pvr2_ta_destroy();
    platform_shutdown();
    dc_hw_destroy(g_hw);
    sh4_destroy(&g_cpu);

    printf("Goodbye!\n");
    return 0;
}

/* The recompiled code's call chains are deep: the game runs on a large stack
 * (the linker's on Windows, one the platform layer makes elsewhere). */
int main(int argc, char *argv[]) { return plat_run_main(totd_main, argc, argv); }

void totd_dbg(SH4CPU *cpu, int id) {
    static int n; static unsigned calls;
    calls++;
    if (!totd_dbg_on() || n >= 12 || (calls % 997) != 1) return;
    n++;
    printf("[DBG%d] #%u fpscr=%08X r12=%08X r8=%08X r1=%08X fr0=%g fr1=%g fr4..7=%g %g %g %g fr11=%g\n", id, calls, cpu->fpscr,
           cpu->r[12], cpu->r[8], cpu->r[1], cpu->fr[0], cpu->fr[1], cpu->fr[4], cpu->fr[5], cpu->fr[6], cpu->fr[7], cpu->fr[11]);
    printf("       xf=");
    for (int i = 0; i < 16; i++) printf("%g ", cpu->xf[i]);
    printf("\n");
}

void totd_dbg2(SH4CPU *cpu) {
    static struct { uint32_t r[16]; uint32_t w[24]; uint32_t fpscr; } ring[8]; static unsigned n;
    static int on = -1;
    if (on < 0) on = getenv("TOTD_DBG") != NULL;
    if (!on) return;
    if (cpu == NULL) {
        for (unsigned k = (n > 4 ? n - 4 : 0); k < n; k++) {
            printf("[DBG2] call %u fpscr=%08X\n   r:", k, ring[k & 7].fpscr);
            for (int i = 0; i < 16; i++) printf(" %08X", ring[k & 7].r[i]);
            printf("\n   [r4]:");
            for (int i = 0; i < 24; i++) printf(" %08X", ring[k & 7].w[i]);
            printf("\n");
        }
        return;
    }
    memcpy(ring[n & 7].r, cpu->r, sizeof ring[0].r);
    ring[n & 7].fpscr = cpu->fpscr;
    for (int i = 0; i < 24; i++) ring[n & 7].w[i] = sh4_read32(cpu, cpu->r[4] + i * 4);
    n++;
}

extern void (*dcrecomp_crash_hook)(void);
void totd_dbg3_dump(void);
void totd_verify_stats(void);
static void totd_on_crash(void) { totd_verify_stats(); totd_dbg2(NULL); totd_dbg3_dump(); }
void totd_install_crash_hook(void) { dcrecomp_crash_hook = totd_on_crash; }

static struct { int id; uint32_t r[16]; uint32_t w[12]; } g_d3[64]; static unsigned g_d3n;
void totd_dbg3(SH4CPU *cpu, int id) {
    if (!totd_dbg_on()) return;
    g_d3[g_d3n & 63].id = id; memcpy(g_d3[g_d3n & 63].r, cpu->r, 64);
    for (int i = 0; i < 12; i++) g_d3[g_d3n & 63].w[i] = sh4_read32(cpu, cpu->r[4] + i * 4);
    g_d3n++;
}
void totd_dbg3_dump(void) {
    for (unsigned k = (g_d3n > 40 ? g_d3n - 40 : 0); k < g_d3n; k++) {
        printf("[D3 %d] r3=%08X r14=%08X r0=%08X r1=%08X r4=%08X r5=%08X r6=%08X r8=%08X r12=%08X [r4]:", g_d3[k & 63].id, g_d3[k & 63].r[3], g_d3[k & 63].r[14], g_d3[k & 63].r[0], g_d3[k & 63].r[1],
               g_d3[k & 63].r[4], g_d3[k & 63].r[5], g_d3[k & 63].r[6], g_d3[k & 63].r[8], g_d3[k & 63].r[12]);
        for (int i = 0; i < 12; i++) printf(" %08X", g_d3[k & 63].w[i]);
        printf("\n");
    }
}
