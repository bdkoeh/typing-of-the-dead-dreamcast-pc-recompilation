/*
 * sh4_verify.c - differential check of the recompiled code.
 *
 * A small SH-4 interpreter runs a function on a private copy of the CPU, with
 * its memory writes kept in an overlay. Then the recompiled function runs for
 * real, and the two results are compared. A difference is a recompiler bug
 * (or a bug here), and the report names the function, so the search for a
 * mis-translated instruction is one function wide instead of the whole game.
 *
 *   TOTD_VERIFY=leaf   check functions that make no calls (precise, cheap)
 *   TOTD_VERIFY=all    check whole call trees, outermost call only
 *   TOTD_VERIFY_RANGE=lo-hi   only functions in this address range (hex)
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "recompiler/sh4_cpu.h"

extern int dcrecomp_irq_block;

int g_verify_on = 0;
static int g_mode_all = 0;
static uint32_t g_lo = 0, g_hi = 0xFFFFFFFFu;
static int g_depth = 0;
static int g_mode_abi = 0;
static uint32_t g_tr_addr = 0; static int g_tr = 0; static uint32_t g_tr_last;
#define TR(pc) do { if (g_tr) { if ((pc) != g_tr_last + 2) printf(" %08X", (pc)); g_tr_last = (pc); } } while (0)

/* ---- write overlay ------------------------------------------------------ */
#define OV_BITS 17
#define OV_SIZE (1u << OV_BITS)
static uint32_t ov_addr[OV_SIZE];
static uint8_t  ov_val[OV_SIZE];
static uint8_t  ov_used[OV_SIZE];
static uint32_t ov_list[OV_SIZE / 2];
static unsigned ov_n;

static void ov_reset(void) {
    for (unsigned i = 0; i < ov_n; i++) ov_used[ov_list[i]] = 0;
    ov_n = 0;
}
static int ov_find(uint32_t a, int create) {
    uint32_t h = (a * 2654435761u) >> (32 - OV_BITS);
    for (;;) {
        if (!ov_used[h]) {
            if (!create) return -1;
            if (ov_n >= OV_SIZE / 2) return -2;
            ov_used[h] = 1; ov_addr[h] = a; ov_list[ov_n++] = h;
            return (int)h;
        }
        if (ov_addr[h] == a) return (int)h;
        h = (h + 1) & (OV_SIZE - 1);
    }
}

/* ---- interpreter -------------------------------------------------------- */
enum { ST_OK = 0, ST_CALL, ST_IO, ST_LIMIT, ST_OP, ST_FULL, ST_N };
static const char *st_name[ST_N] = { "ok", "call", "io", "limit", "op", "full" };
static unsigned long g_stat[ST_N], g_calls, g_bad;
static uint16_t g_unk[16]; static int g_nunk;

typedef struct {
    SH4CPU c;
    int status;
    unsigned long steps;
} Interp;

#define SENTINEL 0x0BADF00Cu

static int is_ram(uint32_t a) { uint32_t p = a & 0x1FFFFFFFu; return p >= 0x0C000000u && p < 0x10000000u; }
static uint32_t canon(uint32_t a) {
    if ((a & 0xFC000000u) == 0xE0000000u) return 0xE0000000u | (a & 0x3Fu);   /* two 32-byte store queues, aliased */
    return 0x0C000000u | (a & 0x00FFFFFFu);
}
static uint8_t rd8(Interp *s, uint32_t a) {
    int sq = (a & 0xFC000000u) == 0xE0000000u;
    if (!sq && !is_ram(a)) { s->status = ST_IO; return 0; }
    int h = ov_find(canon(a), 0);
    if (h >= 0) return ov_val[h];
    if (sq) { s->status = ST_IO; return 0; }
    return s->c.ram[a & s->c.ram_mask];
}
static void wr8(Interp *s, uint32_t a, uint8_t v) {
    int sq = (a & 0xFC000000u) == 0xE0000000u;
    if (!sq && !is_ram(a)) { s->status = ST_IO; return; }
    int h = ov_find(canon(a), 1);
    if (h < 0) { s->status = ST_FULL; return; }
    ov_val[h] = v;
}
static uint16_t rd16(Interp *s, uint32_t a) { return (uint16_t)(rd8(s, a) | (rd8(s, a + 1) << 8)); }
static uint32_t rd32(Interp *s, uint32_t a) { return (uint32_t)rd16(s, a) | ((uint32_t)rd16(s, a + 2) << 16); }
static void wr16(Interp *s, uint32_t a, uint16_t v) { wr8(s, a, (uint8_t)v); wr8(s, a + 1, (uint8_t)(v >> 8)); }
static void wr32(Interp *s, uint32_t a, uint32_t v) {
    if (a == 0xFF000038u) { s->c.qacr[0] = v; return; }      /* store-queue address registers */
    if (a == 0xFF00003Cu) { s->c.qacr[1] = v; return; }
    wr16(s, a, (uint16_t)v); wr16(s, a + 2, (uint16_t)(v >> 16)); }
/* Store-queue bursts, in order: the reference run's, then the real run's. */
#define PK_MAX 8192
static uint32_t ref_pk[PK_MAX][8], real_pk[PK_MAX][8];
static unsigned ref_npk, real_npk;
static uint32_t ref_dest[PK_MAX], real_dest[PK_MAX];
static void ref_pref(Interp *s, uint32_t a) {
    if ((a & 0xFC000000u) != 0xE0000000u) return;
    uint32_t base = 0xE0000000u | (a & 0x20u); int idx = (a >> 5) & 1;
    if (ref_npk >= PK_MAX) { ref_npk++; return; }
    for (int i = 0; i < 8; i++) {
        uint32_t w = s->c.sq[idx][i];
        for (int b = 0; b < 4; b++) { int h = ov_find(base + i * 4 + b, 0);
            if (h >= 0) w = (w & ~(0xFFu << (8 * b))) | ((uint32_t)ov_val[h] << (8 * b)); }
        ref_pk[ref_npk][i] = w;
        s->c.sq[idx][i] = w;
    }
    ref_npk++;
    /* The burst lands wherever QACR points; when that is RAM, later code reads it. */
    { uint32_t q = s->c.qacr[idx];
      uint32_t dest = (((q >> 2) & 7) << 26) | (a & 0x03FFFFE0u);
      if (ref_npk <= PK_MAX) ref_dest[ref_npk - 1] = dest;
      if (is_ram(dest)) for (int i = 0; i < 8; i++) {
          uint32_t w = ref_pk[ref_npk - 1][i];
          for (int b = 0; b < 4; b++) { int h = ov_find(canon(dest + i * 4 + b), 1); if (h < 0) { s->status = ST_FULL; return; } ov_val[h] = (uint8_t)(w >> (8 * b)); } } }
}
extern void (*dcrecomp_sq_hook)(uint32_t dest, const uint32_t *data);
static void real_pk_hook(uint32_t dest, const uint32_t *data) {
    if (real_npk < PK_MAX) { memcpy(real_pk[real_npk], data, 32); real_dest[real_npk] = dest; }
    real_npk++;
}
static float rdf(Interp *s, uint32_t a) { uint32_t u = rd32(s, a); float f; memcpy(&f, &u, 4); return f; }
static void wrf(Interp *s, uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); wr32(s, a, u); }
static uint16_t fetch(Interp *s, uint32_t pc) {
    if (!is_ram(pc) || (pc & 1)) { s->status = ST_IO; return 0x0009; }
    uint32_t o = pc & s->c.ram_mask;
    return (uint16_t)(s->c.ram[o] | (s->c.ram[o + 1] << 8));
}

#define R   (s->c.r)
#define FR  (s->c.fr)
#define XF  (s->c.xf)
#define T   (s->c.sr & SR_T)
#define SETT(x) do { if (x) s->c.sr |= SR_T; else s->c.sr &= ~(uint32_t)SR_T; } while (0)

static void frchg(Interp *s) {
    for (int i = 0; i < 16; i++) { float t = FR[i]; FR[i] = XF[i]; XF[i] = t; }
    s->c.fpscr ^= FPSCR_FR;
}
static void set_fpscr(Interp *s, uint32_t v) {
    if ((s->c.fpscr ^ v) & FPSCR_FR) frchg(s);
    s->c.fpscr = v & 0x003FFFFFu;
}
static float *pair(Interp *s, int n) { return (n & 1) ? &XF[n & 0xE] : &FR[n & 0xE]; }

/* Executes one instruction at pc. Returns the next pc. `slot` is nonzero when
 * the instruction is a delay slot (a branch there is illegal). */
static uint32_t step(Interp *s, uint32_t pc, int slot);

static uint32_t delay(Interp *s, uint32_t pc, uint32_t target) {
    step(s, pc + 2, 1);
    return target;
}

static uint32_t step(Interp *s, uint32_t pc, int slot) {
    uint16_t op = fetch(s, pc);
    int n = (op >> 8) & 15, m = (op >> 4) & 15;
    uint32_t next = pc + 2, t;
    int sz = (s->c.fpscr & FPSCR_SZ) != 0;
    s->steps++;

    switch (op >> 12) {
    case 0x0:
        switch (op & 0xF) {
        case 0x2:
            if (m == 0) R[n] = s->c.sr; else if (m == 1) R[n] = s->c.gbr; else if (m == 2) R[n] = s->c.vbr;
            else goto bad;
            break;
        case 0x3:
            if (m == 0 || m == 2) {            /* bsrf / braf */
                if (slot) goto bad;
                t = pc + 4 + R[n];
                if (m == 0) { s->status = ST_CALL; return next; }
                return delay(s, pc, t);
            }
            if (m == 8) { ref_pref(s, s->c.r[n]); break; }
            if (m == 9 || m == 10 || m == 11) break;     /* ocbi, ocbp, ocbwb */
            if (m == 12) { wr32(s, R[n], R[0]); break; }           /* movca.l */
            goto bad;
        case 0x4: wr8(s, R[0] + R[n], (uint8_t)R[m]); break;
        case 0x5: wr16(s, R[0] + R[n], (uint16_t)R[m]); break;
        case 0x6: wr32(s, R[0] + R[n], R[m]); break;
        case 0x7: s->c.macl = R[n] * R[m]; break;
        case 0x8:
            if (op == 0x0008) SETT(0); else if (op == 0x0018) SETT(1);
            else if (op == 0x0028) { s->c.mach = s->c.macl = 0; }
            else if (op == 0x0048) s->c.sr &= ~(uint32_t)SR_S;
            else if (op == 0x0058) s->c.sr |= SR_S;
            else goto bad;
            break;
        case 0x9:
            if (op == 0x0009) break;
            if (op == 0x0019) { s->c.sr &= ~(uint32_t)(SR_Q | SR_M | SR_T); break; }
            if (m == 2) { R[n] = T ? 1 : 0; break; }
            goto bad;
        case 0xA:
            if (m == 0) R[n] = s->c.mach; else if (m == 1) R[n] = s->c.macl; else if (m == 2) R[n] = s->c.pr;
            else if (m == 5) R[n] = s->c.fpul; else if (m == 6) R[n] = s->c.fpscr;
            else goto bad;
            break;
        case 0xB:
            if (op == 0x000B) { if (slot) goto bad; return delay(s, pc, s->c.pr); }
            goto bad;
        case 0xC: R[n] = (uint32_t)(int32_t)(int8_t)rd8(s, R[0] + R[m]); break;
        case 0xD: R[n] = (uint32_t)(int32_t)(int16_t)rd16(s, R[0] + R[m]); break;
        case 0xE: R[n] = rd32(s, R[0] + R[m]); break;
        case 0xF: {
            int64_t a = (int32_t)rd32(s, R[n]); R[n] += 4;
            int64_t b = (int32_t)rd32(s, R[m]); R[m] += 4;
            int64_t mac = (int64_t)(((uint64_t)s->c.mach << 32) | s->c.macl) + a * b;
            s->c.mach = (uint32_t)((uint64_t)mac >> 32); s->c.macl = (uint32_t)mac;
            break; }
        default: goto bad;
        }
        break;
    case 0x1: wr32(s, R[n] + (op & 15) * 4, R[m]); break;
    case 0x2:
        switch (op & 0xF) {
        case 0x0: wr8(s, R[n], (uint8_t)R[m]); break;
        case 0x1: wr16(s, R[n], (uint16_t)R[m]); break;
        case 0x2: wr32(s, R[n], R[m]); break;
        case 0x4: t = R[m]; R[n] -= 1; wr8(s, R[n], (uint8_t)t); break;
        case 0x5: t = R[m]; R[n] -= 2; wr16(s, R[n], (uint16_t)t); break;
        case 0x6: t = R[m]; R[n] -= 4; wr32(s, R[n], t); break;
        case 0x7: {
            uint32_t q = R[n] >> 31, mm = R[m] >> 31;
            s->c.sr &= ~(uint32_t)(SR_Q | SR_M | SR_T);
            if (q) s->c.sr |= SR_Q;
            if (mm) s->c.sr |= SR_M;
            if (q != mm) s->c.sr |= SR_T;
            break; }
        case 0x8: SETT((R[n] & R[m]) == 0); break;
        case 0x9: R[n] &= R[m]; break;
        case 0xA: R[n] ^= R[m]; break;
        case 0xB: R[n] |= R[m]; break;
        case 0xC: { uint32_t x = R[n] ^ R[m];
            SETT(!(x & 0xFF) || !(x & 0xFF00) || !(x & 0xFF0000) || !(x & 0xFF000000u)); break; }
        case 0xD: R[n] = (R[m] << 16) | (R[n] >> 16); break;
        case 0xE: s->c.macl = (uint32_t)(uint16_t)R[n] * (uint32_t)(uint16_t)R[m]; break;
        case 0xF: s->c.macl = (uint32_t)((int32_t)(int16_t)R[n] * (int32_t)(int16_t)R[m]); break;
        default: goto bad;
        }
        break;
    case 0x3:
        switch (op & 0xF) {
        case 0x0: SETT(R[n] == R[m]); break;
        case 0x2: SETT(R[n] >= R[m]); break;
        case 0x3: SETT((int32_t)R[n] >= (int32_t)R[m]); break;
        case 0x4: {
            uint32_t old_q = (s->c.sr & SR_Q) != 0, M = (s->c.sr & SR_M) != 0, Q, tmp0, tmp1, tmp2 = R[m];
            Q = R[n] >> 31;
            R[n] = (R[n] << 1) | (T ? 1 : 0);
            tmp0 = R[n];
            if (old_q == M) { R[n] -= tmp2; tmp1 = R[n] > tmp0; }
            else            { R[n] += tmp2; tmp1 = R[n] < tmp0; }
            if (old_q == 0) Q = M ? (Q ? tmp1 : !tmp1) : (Q ? !tmp1 : tmp1);
            else            Q = M ? (Q ? tmp1 : !tmp1) : (Q ? !tmp1 : tmp1);
            if (Q) s->c.sr |= SR_Q; else s->c.sr &= ~(uint32_t)SR_Q;
            SETT(Q == M);
            break; }
        case 0x5: { uint64_t p = (uint64_t)R[n] * (uint64_t)R[m];
            s->c.mach = (uint32_t)(p >> 32); s->c.macl = (uint32_t)p; break; }
        case 0x6: SETT(R[n] > R[m]); break;
        case 0x7: SETT((int32_t)R[n] > (int32_t)R[m]); break;
        case 0x8: R[n] -= R[m]; break;
        case 0xA: { uint32_t a = R[n], b = R[m], c = T ? 1 : 0, r = a - b - c;
            SETT(a < b || (a == b && c)); R[n] = r; break; }
        case 0xB: { int32_t a = (int32_t)R[n], b = (int32_t)R[m]; int64_t r = (int64_t)a - b;
            R[n] = (uint32_t)r; SETT(r > 2147483647LL || r < -2147483648LL); break; }
        case 0xC: R[n] += R[m]; break;
        case 0xD: { int64_t p = (int64_t)(int32_t)R[n] * (int64_t)(int32_t)R[m];
            s->c.mach = (uint32_t)((uint64_t)p >> 32); s->c.macl = (uint32_t)p; break; }
        case 0xE: { uint64_t r = (uint64_t)R[n] + R[m] + (T ? 1 : 0);
            R[n] = (uint32_t)r; SETT(r >> 32); break; }
        case 0xF: { int64_t r = (int64_t)(int32_t)R[n] + (int32_t)R[m];
            R[n] = (uint32_t)r; SETT(r > 2147483647LL || r < -2147483648LL); break; }
        default: goto bad;
        }
        break;
    case 0x4:
        switch (op & 0xFF) {
        case 0x00: SETT(R[n] >> 31); R[n] <<= 1; break;
        case 0x10: R[n]--; SETT(R[n] == 0); break;
        case 0x20: SETT(R[n] >> 31); R[n] <<= 1; break;
        case 0x01: SETT(R[n] & 1); R[n] >>= 1; break;
        case 0x11: SETT((int32_t)R[n] >= 0); break;
        case 0x21: SETT(R[n] & 1); R[n] = (uint32_t)((int32_t)R[n] >> 1); break;
        case 0x02: R[n] -= 4; wr32(s, R[n], s->c.mach); break;
        case 0x12: R[n] -= 4; wr32(s, R[n], s->c.macl); break;
        case 0x22: R[n] -= 4; wr32(s, R[n], s->c.pr); break;
        case 0x52: R[n] -= 4; wr32(s, R[n], s->c.fpul); break;
        case 0x62: R[n] -= 4; wr32(s, R[n], s->c.fpscr); break;
        case 0x03: R[n] -= 4; wr32(s, R[n], s->c.sr); break;
        case 0x13: R[n] -= 4; wr32(s, R[n], s->c.gbr); break;
        case 0x04: SETT(R[n] >> 31); R[n] = (R[n] << 1) | (R[n] >> 31); break;
        case 0x24: t = R[n] >> 31; R[n] = (R[n] << 1) | (T ? 1 : 0); SETT(t); break;
        case 0x05: SETT(R[n] & 1); R[n] = (R[n] >> 1) | (R[n] << 31); break;
        case 0x15: SETT((int32_t)R[n] > 0); break;
        case 0x25: t = R[n] & 1; R[n] = (R[n] >> 1) | (T ? 0x80000000u : 0); SETT(t); break;
        case 0x06: s->c.mach = rd32(s, R[n]); R[n] += 4; break;
        case 0x16: s->c.macl = rd32(s, R[n]); R[n] += 4; break;
        case 0x26: s->c.pr = rd32(s, R[n]); R[n] += 4; break;
        case 0x56: s->c.fpul = rd32(s, R[n]); R[n] += 4; break;
        case 0x66: t = rd32(s, R[n]); R[n] += 4; set_fpscr(s, t); break;
        case 0x17: s->c.gbr = rd32(s, R[n]); R[n] += 4; break;
        case 0x08: R[n] <<= 2; break;
        case 0x18: R[n] <<= 8; break;
        case 0x28: R[n] <<= 16; break;
        case 0x09: R[n] >>= 2; break;
        case 0x19: R[n] >>= 8; break;
        case 0x29: R[n] >>= 16; break;
        case 0x0A: s->c.mach = R[n]; break;
        case 0x1A: s->c.macl = R[n]; break;
        case 0x2A: s->c.pr = R[n]; break;
        case 0x5A: s->c.fpul = R[n]; break;
        case 0x6A: set_fpscr(s, R[n]); break;
        case 0x0B: s->status = ST_CALL; return next;                  /* jsr */
        case 0x1B: t = rd8(s, R[n]); SETT(t == 0); wr8(s, R[n], (uint8_t)(t | 0x80)); break;
        case 0x2B: if (slot) goto bad; return delay(s, pc, R[n]);     /* jmp */
        case 0x1E: s->c.gbr = R[n]; break;
        default:
            if ((op & 0xF) == 0xC) {            /* shad */
                int32_t sh = (int32_t)R[m];
                if (sh >= 0) R[n] <<= (sh & 31);
                else if ((sh & 31) == 0) R[n] = ((int32_t)R[n] < 0) ? 0xFFFFFFFFu : 0;
                else R[n] = (uint32_t)((int32_t)R[n] >> ((~sh & 31) + 1));
                break;
            }
            if ((op & 0xF) == 0xD) {            /* shld */
                int32_t sh = (int32_t)R[m];
                if (sh >= 0) R[n] <<= (sh & 31);
                else if ((sh & 31) == 0) R[n] = 0;
                else R[n] >>= ((~sh & 31) + 1);
                break;
            }
            if ((op & 0xF) == 0xF) {            /* mac.w */
                int64_t a = (int16_t)rd16(s, R[n]); R[n] += 2;
                int64_t b = (int16_t)rd16(s, R[m]); R[m] += 2;
                int64_t mac = (int64_t)(((uint64_t)s->c.mach << 32) | s->c.macl) + a * b;
                s->c.mach = (uint32_t)((uint64_t)mac >> 32); s->c.macl = (uint32_t)mac;
                break;
            }
            goto bad;
        }
        break;
    case 0x5: R[n] = rd32(s, R[m] + (op & 15) * 4); break;
    case 0x6:
        switch (op & 0xF) {
        case 0x0: R[n] = (uint32_t)(int32_t)(int8_t)rd8(s, R[m]); break;
        case 0x1: R[n] = (uint32_t)(int32_t)(int16_t)rd16(s, R[m]); break;
        case 0x2: R[n] = rd32(s, R[m]); break;
        case 0x3: R[n] = R[m]; break;
        case 0x4: t = (uint32_t)(int32_t)(int8_t)rd8(s, R[m]); if (n != m) R[m] += 1; R[n] = t; break;
        case 0x5: t = (uint32_t)(int32_t)(int16_t)rd16(s, R[m]); if (n != m) R[m] += 2; R[n] = t; break;
        case 0x6: t = rd32(s, R[m]); if (n != m) R[m] += 4; R[n] = t; break;
        case 0x7: R[n] = ~R[m]; break;
        case 0x8: R[n] = (R[m] & 0xFFFF0000u) | ((R[m] & 0xFF) << 8) | ((R[m] >> 8) & 0xFF); break;
        case 0x9: R[n] = (R[m] << 16) | (R[m] >> 16); break;
        case 0xA: { uint32_t tmp = 0 - R[m]; R[n] = tmp - (T ? 1 : 0); SETT(0 < tmp || tmp < R[n]); break; }
        case 0xB: R[n] = 0 - R[m]; break;
        case 0xC: R[n] = R[m] & 0xFF; break;
        case 0xD: R[n] = R[m] & 0xFFFF; break;
        case 0xE: R[n] = (uint32_t)(int32_t)(int8_t)R[m]; break;
        case 0xF: R[n] = (uint32_t)(int32_t)(int16_t)R[m]; break;
        }
        break;
    case 0x7: R[n] += (uint32_t)(int32_t)(int8_t)op; break;
    case 0x8:
        switch (n) {
        case 0x0: wr8(s, R[m] + (op & 15), (uint8_t)R[0]); break;
        case 0x1: wr16(s, R[m] + (op & 15) * 2, (uint16_t)R[0]); break;
        case 0x4: R[0] = (uint32_t)(int32_t)(int8_t)rd8(s, R[m] + (op & 15)); break;
        case 0x5: R[0] = (uint32_t)(int32_t)(int16_t)rd16(s, R[m] + (op & 15) * 2); break;
        case 0x8: SETT(R[0] == (uint32_t)(int32_t)(int8_t)op); break;
        case 0x9: if (slot) goto bad; if (T) return pc + 4 + (int32_t)(int8_t)op * 2; break;
        case 0xB: if (slot) goto bad; if (!T) return pc + 4 + (int32_t)(int8_t)op * 2; break;
        case 0xD: if (slot) goto bad; t = T; step(s, pc + 2, 1);
                  return t ? pc + 4 + (int32_t)(int8_t)op * 2 : pc + 4;
        case 0xF: if (slot) goto bad; t = T; step(s, pc + 2, 1);
                  return !t ? pc + 4 + (int32_t)(int8_t)op * 2 : pc + 4;
        default: goto bad;
        }
        break;
    case 0x9: R[n] = (uint32_t)(int32_t)(int16_t)rd16(s, pc + 4 + (op & 0xFF) * 2); break;
    case 0xA: if (slot) goto bad;
        return delay(s, pc, pc + 4 + (uint32_t)(((int32_t)(op << 20)) >> 20) * 2);
    case 0xB: s->status = ST_CALL; return next;
    case 0xC:
        switch (n) {
        case 0x0: wr8(s, s->c.gbr + (op & 0xFF), (uint8_t)R[0]); break;
        case 0x1: wr16(s, s->c.gbr + (op & 0xFF) * 2, (uint16_t)R[0]); break;
        case 0x2: wr32(s, s->c.gbr + (op & 0xFF) * 4, R[0]); break;
        case 0x4: R[0] = (uint32_t)(int32_t)(int8_t)rd8(s, s->c.gbr + (op & 0xFF)); break;
        case 0x5: R[0] = (uint32_t)(int32_t)(int16_t)rd16(s, s->c.gbr + (op & 0xFF) * 2); break;
        case 0x6: R[0] = rd32(s, s->c.gbr + (op & 0xFF) * 4); break;
        case 0x7: R[0] = ((pc + 4) & ~3u) + (op & 0xFF) * 4; break;
        case 0x8: SETT((R[0] & (op & 0xFF)) == 0); break;
        case 0x9: R[0] &= (op & 0xFF); break;
        case 0xA: R[0] ^= (op & 0xFF); break;
        case 0xB: R[0] |= (op & 0xFF); break;
        case 0xC: SETT((rd8(s, s->c.gbr + R[0]) & (op & 0xFF)) == 0); break;
        case 0xD: wr8(s, s->c.gbr + R[0], (uint8_t)(rd8(s, s->c.gbr + R[0]) & op)); break;
        case 0xE: wr8(s, s->c.gbr + R[0], (uint8_t)(rd8(s, s->c.gbr + R[0]) ^ (op & 0xFF))); break;
        case 0xF: wr8(s, s->c.gbr + R[0], (uint8_t)(rd8(s, s->c.gbr + R[0]) | (op & 0xFF))); break;
        default: goto bad;
        }
        break;
    case 0xD: R[n] = rd32(s, ((pc + 4) & ~3u) + (op & 0xFF) * 4); break;
    case 0xE: R[n] = (uint32_t)(int32_t)(int8_t)op; break;
    case 0xF:
        if (op == 0xF3FD) { s->c.fpscr ^= FPSCR_SZ; break; }
        if (op == 0xFBFD) { frchg(s); break; }
        switch (op & 0xF) {
        case 0x6: case 0x8: case 0x9: {                 /* loads */
            uint32_t a = ((op & 0xF) == 0x6) ? R[0] + R[m] : R[m];
            if (sz) { float *d = pair(s, n); d[0] = rdf(s, a); d[1] = rdf(s, a + 4); }
            else FR[n] = rdf(s, a);
            if ((op & 0xF) == 0x9) R[m] += sz ? 8 : 4;
            break; }
        case 0x7: case 0xA: case 0xB: {                 /* stores */
            uint32_t a;
            if ((op & 0xF) == 0xB) { R[n] -= sz ? 8 : 4; a = R[n]; }
            else a = ((op & 0xF) == 0x7) ? R[0] + R[n] : R[n];
            if (sz) { float *p = pair(s, m); wrf(s, a, p[0]); wrf(s, a + 4, p[1]); }
            else wrf(s, a, FR[m]);
            break; }
        case 0xC:
            if (sz) { float *d = pair(s, n), *p = pair(s, m); d[0] = p[0]; d[1] = p[1]; }
            else FR[n] = FR[m];
            break;
        default:
            if (s->c.fpscr & FPSCR_PR) goto bad;        /* double precision: not modelled */
            switch (op & 0xF) {
            case 0x0: FR[n] += FR[m]; break;
            case 0x1: FR[n] -= FR[m]; break;
            case 0x2: FR[n] *= FR[m]; break;
            case 0x3: FR[n] /= FR[m]; break;
            case 0x4: SETT(FR[n] == FR[m]); break;
            case 0x5: SETT(FR[n] > FR[m]); break;
            case 0xE: FR[n] = FR[0] * FR[m] + FR[n]; break;
            case 0xD:
                switch (m) {
                case 0x0: memcpy(&FR[n], &s->c.fpul, 4); break;
                case 0x1: memcpy(&s->c.fpul, &FR[n], 4); break;
                case 0x2: FR[n] = (float)(int32_t)s->c.fpul; break;
                case 0x3: {
                    float f = FR[n];
                    if (f != f) s->c.fpul = 0x80000000u;
                    else if (f >= 2147483648.0f) s->c.fpul = 0x7FFFFFFFu;
                    else if (f <= -2147483648.0f) s->c.fpul = 0x80000000u;
                    else s->c.fpul = (uint32_t)(int32_t)f;
                    break; }
                case 0x4: FR[n] = -FR[n]; break;
                case 0x5: FR[n] = fabsf(FR[n]); break;
                case 0x6: FR[n] = sqrtf(FR[n]); break;
                case 0x7: FR[n] = 1.0f / sqrtf(FR[n]); break;
                case 0x8: FR[n] = 0.0f; break;
                case 0x9: FR[n] = 1.0f; break;
                case 0xE: { int a = n & 0xC, b = (n & 3) << 2;
                    FR[a + 3] = FR[a] * FR[b] + FR[a + 1] * FR[b + 1] + FR[a + 2] * FR[b + 2] + FR[a + 3] * FR[b + 3];
                    break; }
                case 0xF:
                    if ((n & 3) == 1) {
                        int b = n & 0xC; float v[4] = { FR[b], FR[b + 1], FR[b + 2], FR[b + 3] };
                        for (int i = 0; i < 4; i++)
                            FR[b + i] = XF[i] * v[0] + XF[4 + i] * v[1] + XF[8 + i] * v[2] + XF[12 + i] * v[3];
                    } else if ((n & 1) == 0) {
                        float a = (float)(s->c.fpul & 0xFFFF) * (6.283185307179586f / 65536.0f);
                        FR[n] = sinf(a); FR[n + 1] = cosf(a);
                    } else goto bad;
                    break;
                default: goto bad;
                }
                break;
            default: goto bad;
            }
        }
        break;
    }
    return next;
bad:
    if (s->status == ST_OK) {
        s->status = ST_OP;
        for (int i = 0; i < g_nunk; i++) if (g_unk[i] == op) return next;
        if (g_nunk < 16) g_unk[g_nunk++] = op;
    }
    return next;
}

static void interp_run(Interp *s, uint32_t entry) {
    uint32_t pc = entry;
    s->status = ST_OK; s->steps = 0;
    s->c.pr = SENTINEL;
    while (s->status == ST_OK && pc != SENTINEL) {
        if (s->steps > 400000) { s->status = ST_LIMIT; break; }
        TR(pc);
        pc = step(s, pc, 0);
    }
}

/* ---- comparison --------------------------------------------------------- */
static int feq(float a, float b) {
    uint32_t ua, ub; memcpy(&ua, &a, 4); memcpy(&ub, &b, 4);
    if (ua == ub) return 1;
    int na = (ua & 0x7F800000u) == 0x7F800000u && (ua & 0x7FFFFF), nb = (ub & 0x7F800000u) == 0x7F800000u && (ub & 0x7FFFFF);
    if (na || nb) return na && nb;
    float d = fabsf(a - b), mx = fabsf(a) > fabsf(b) ? fabsf(a) : fabsf(b);
    return d <= mx * 2e-4f + 1e-30f;
}

static struct { uint32_t addr; int n; } g_seen[512]; static int g_nseen;
static int seen(uint32_t addr) {
    for (int i = 0; i < g_nseen; i++) if (g_seen[i].addr == addr) return g_seen[i].n++;
    if (g_nseen < 512) { g_seen[g_nseen].addr = addr; g_seen[g_nseen].n = 1; g_nseen++; return 0; }
    return 99;
}

static void dump_in(const SH4CPU *in) {
    printf("    in: r=");
    for (int i = 0; i < 16; i++) printf("%08X ", in->r[i]);
    printf("\n    in: sr=%08X fpscr=%08X fpul=%08X fr=", in->sr, in->fpscr, in->fpul);
    for (int i = 0; i < 16; i++) printf("%g ", in->fr[i]);
    printf("\n");
}

void totd_verify_stats(void) {
    if (!g_verify_on) return;
    printf("[VERIFY] calls=%lu matched=%lu", g_calls, g_stat[ST_OK] - g_bad);
    for (int i = 1; i < ST_N; i++) printf(" skip-%s=%lu", st_name[i], g_stat[i]);
    printf(" mismatching-calls=%lu funcs=%d\n", g_bad, g_nseen);
    if (g_nunk) { printf("[VERIFY] opcodes not modelled:"); for (int i = 0; i < g_nunk; i++) printf(" %04X", g_unk[i]); printf("\n"); }
    fflush(stdout);
}

void totd_verify_reset(void) { g_depth = 0; dcrecomp_irq_block = 0; }

void totd_verify_call(SH4CPU *cpu, void (*fn)(SH4CPU *), uint32_t addr) {
    static Interp s;
    static SH4CPU in;
    uint32_t a = addr | 0x80000000u;
    if (g_mode_abi) {
        /* Callee-saved check only: r8-r15 must come back unchanged. */
        uint32_t sv[8], pr = cpu->pr; for (int i = 0; i < 8; i++) sv[i] = cpu->r[8 + i];
        static uint32_t stack[256]; static int sp_n;
        int d0 = sp_n;
        if (d0 >= 0 && d0 < 256) stack[d0] = a;
        sp_n = d0 + 1;
        fn(cpu);
        sp_n = d0;
        for (int i = 0; i < 8; i++) if (cpu->r[8 + i] != sv[i]) {
            static uint32_t seen[64]; static int ns; int k;
            for (k = 0; k < ns; k++) if (seen[k] == a) break;
            if (k == ns && ns < 64) { seen[ns++] = a;
                printf("[ABI2] func_%08X (called with pr=%08X) changed r%d: %08X -> %08X; callers:", a, pr, 8 + i, sv[i], cpu->r[8 + i]);
                for (int j = sp_n - 1; j >= 0 && j >= sp_n - 6; j--) if (j < 256) printf(" %08X", stack[j]);
                printf("\n"); fflush(stdout); }
            break; }
        return;
    }
    if (g_depth || a < g_lo || a > g_hi || !is_ram(addr)) { fn(cpu); return; }
    /* Sample: every function's first calls, then one in 256. */
    { static struct { uint32_t addr; uint32_t n; } cnt[1 << 14];
      uint32_t h = (a * 2654435761u) >> 18;
      while (cnt[h].addr && cnt[h].addr != a) h = (h + 1) & ((1 << 14) - 1);
      cnt[h].addr = a;
      if (++cnt[h].n > 300 && (cnt[h].n & 255)) { fn(cpu); return; } }
    g_calls++;
    { static int lc = -1; if (lc < 0) lc = getenv("TOTD_VERIFY_LOG") ? 60 : 0;
      if (lc > 0) { lc--; printf("[VCALL] %08X r4=%08X r5=%08X pr=%08X\n", a, cpu->r[4], cpu->r[5], cpu->pr); fflush(stdout); } }
    { static unsigned long long last; extern unsigned long long platform_get_ticks_ms(void);
      unsigned long long now = (unsigned long long)platform_get_ticks_ms();
      if (now - last > 5000) { last = now; totd_verify_stats(); } }

    ov_reset();
    ref_npk = 0;
    in = *cpu;
    s.c = *cpu;
    interp_run(&s, addr);
    if (s.status == ST_CALL && g_mode_all) {
        /* Whole-tree mode: keep interpreting through calls. */
        /* (re-run with calls followed) */
        ov_reset();
        ref_npk = 0;
        s.c = *cpu;
        s.status = ST_OK; s.steps = 0; s.c.pr = SENTINEL;
        uint32_t pc = addr;
        while (s.status == ST_OK && pc != SENTINEL) {
            if (s.steps > 400000) { s.status = ST_LIMIT; break; }
            TR(pc);
            uint16_t op = fetch(&s, pc);
            int n = (op >> 8) & 15;
            if ((op & 0xF000) == 0xB000 || (op & 0xF0FF) == 0x400B || (op & 0xF0FF) == 0x0003) {
                uint32_t target = (op & 0xF000) == 0xB000 ? pc + 4 + (uint32_t)(((int32_t)(op << 20)) >> 20) * 2
                                : (op & 0xF0FF) == 0x400B ? s.c.r[n] : pc + 4 + s.c.r[n];
                s.c.pr = pc + 4;
                step(&s, pc + 2, 1);
                s.steps++;
                pc = target;
                continue;
            }
            pc = step(&s, pc, 0);
        }
    }
    g_stat[s.status]++;
    if (getenv("TOTD_VERIFY_LOG")) { static int n; if (n++ < 60) { printf("[VREF] %08X status=%d steps=%d\n", a, s.status, s.steps); fflush(stdout); } }
    if (s.status != ST_OK) { fn(cpu); return; }

    g_depth++; dcrecomp_irq_block++;
    real_npk = 0; dcrecomp_sq_hook = real_pk_hook;
    fn(cpu);
    dcrecomp_sq_hook = 0;
    dcrecomp_irq_block--; g_depth--;
    if (getenv("TOTD_VERIFY_LOG")) { static int n; if (n++ < 60) { printf("[VRET] %08X\n", a); fflush(stdout); } }

    /* compare */
    char why[512]; int w = 0; why[0] = 0;
    for (int i = 0; i < 16 && w < 400; i++)
        if (cpu->r[i] != s.c.r[i]) w += snprintf(why + w, sizeof why - w, " r%d:%08X/%08X", i, cpu->r[i], s.c.r[i]);
    if ((cpu->sr ^ s.c.sr) & SR_T) w += snprintf(why + w, sizeof why - w, " T:%d/%d", (int)(cpu->sr & 1), (int)(s.c.sr & 1));
    if (cpu->fpscr != s.c.fpscr) w += snprintf(why + w, sizeof why - w, " fpscr:%08X/%08X", cpu->fpscr, s.c.fpscr);
    if (cpu->fpul != s.c.fpul && w < 400) w += snprintf(why + w, sizeof why - w, " fpul:%08X/%08X", cpu->fpul, s.c.fpul);
    if ((cpu->macl != s.c.macl || cpu->mach != s.c.mach) && w < 400) w += snprintf(why + w, sizeof why - w, " mac:%08X%08X/%08X%08X", cpu->mach, cpu->macl, s.c.mach, s.c.macl);
    for (int i = 0; i < 16 && w < 400; i++) {
        if (!feq(cpu->fr[i], s.c.fr[i])) w += snprintf(why + w, sizeof why - w, " fr%d:%g/%g", i, cpu->fr[i], s.c.fr[i]);
        if (!feq(cpu->xf[i], s.c.xf[i])) w += snprintf(why + w, sizeof why - w, " xf%d:%g/%g", i, cpu->xf[i], s.c.xf[i]);
    }
    if (ref_npk != real_npk && w < 400) w += snprintf(why + w, sizeof why - w, " sq-bursts:%u/%u", real_npk, ref_npk);
    for (unsigned i = 0; i < ref_npk && i < real_npk && i < PK_MAX && w < 400; i++) {
        int bad = -1;
        if (ref_dest[i] != real_dest[i]) { w += snprintf(why + w, sizeof why - w, " sq-burst#%u dest:%08X/%08X", i, real_dest[i], ref_dest[i]); break; }
        for (int k = 0; k < 8; k++) if (ref_pk[i][k] != real_pk[i][k]) {
            float fa, fb; memcpy(&fa, &real_pk[i][k], 4); memcpy(&fb, &ref_pk[i][k], 4);
            if (!feq(fa, fb) || k == 0) { bad = k; break; } }
        if (bad >= 0) { w += snprintf(why + w, sizeof why - w, " sq-burst#%u word%d:%08X/%08X", i, bad, real_pk[i][bad], ref_pk[i][bad]); break; }
    }
    int memdiff = 0;
    for (unsigned i = 0; i < ov_n && w < 400; i++) {
        uint32_t ma = ov_addr[ov_list[i]];
        if ((ma & 0xFC000000u) == 0xE0000000u) continue;
        uint32_t wa = ma & ~3u, real, mine = 0;
        memcpy(&real, cpu->ram + (wa & cpu->ram_mask), 4);
        for (int b = 0; b < 4; b++) {
            int h = ov_find(wa + b, 0);
            uint8_t v = h >= 0 ? ov_val[h] : cpu->ram[(wa + b) & cpu->ram_mask];
            mine |= (uint32_t)v << (8 * b);
        }
        if (real == mine) continue;
        float fa, fb; memcpy(&fa, &real, 4); memcpy(&fb, &mine, 4);
        if (feq(fa, fb) && (real >> 24) != 0 && (real >> 24) != 0xFF) continue;
        if ((ma & 3) && memdiff) continue;
        if (memdiff++ < 3) w += snprintf(why + w, sizeof why - w, " [%08X]:%08X/%08X", wa, real, mine);
    }
    if (!w) return;
    g_bad++;
    int k = seen(a);
    if (k == 0 && a == g_tr_addr && !g_tr) {
        /* replay the reference run from the saved input, printing its path */
        static SH4CPU after; after = *cpu;
        printf("[VERIFY] reference path of func_%08X:", a);
        *cpu = in; g_tr = 1; g_tr_last = 0;
        { Interp *t = &s; ov_reset(); t->c = in; t->status = ST_OK; t->steps = 0; t->c.pr = SENTINEL;
          uint32_t pc = addr;
          while (t->status == ST_OK && pc != SENTINEL && t->steps < 400000) {
              TR(pc);
              uint16_t op = fetch(t, pc); int n = (op >> 8) & 15;
              if ((op & 0xF000) == 0xB000 || (op & 0xF0FF) == 0x400B || (op & 0xF0FF) == 0x0003) {
                  uint32_t target = (op & 0xF000) == 0xB000 ? pc + 4 + (uint32_t)(((int32_t)(op << 20)) >> 20) * 2
                                  : (op & 0xF0FF) == 0x400B ? t->c.r[n] : pc + 4 + t->c.r[n];
                  t->c.pr = pc + 4; step(t, pc + 2, 1); t->steps++; pc = target; continue;
              }
              pc = step(t, pc, 0);
          } }
        g_tr = 0; printf("\n");
        *cpu = after;
    }
    if (k < 2) {
        printf("[VERIFY] func_%08X (%lu insns) recompiled/reference:%s\n", a, s.steps, why);
        dump_in(&in);
        fflush(stdout);
    }
}

void totd_verify_init(void) {
    const char *e = getenv("TOTD_VERIFY");
    if (!e) return;
    g_verify_on = 1;
    g_mode_all = strcmp(e, "all") == 0;
    g_mode_abi = strcmp(e, "abi") == 0;
    e = getenv("TOTD_VERIFY_TRACE"); if (e) g_tr_addr = (uint32_t)strtoul(e, NULL, 16);
    e = getenv("TOTD_VERIFY_RANGE");
    if (e) { g_lo = (uint32_t)strtoul(e, NULL, 16); const char *d = strchr(e, '-'); if (d) g_hi = (uint32_t)strtoul(d + 1, NULL, 16); }
    printf("[VERIFY] on, mode %s, range %08X-%08X\n", g_mode_all ? "all" : "leaf", g_lo, g_hi);
}
