/* Accented letters in the word boxes.
 *
 * The game's word-box font is one 256x256 texture of 80 cells (10 across, 8
 * down), every one of them taken, and each letter is a small model of its own:
 * a quad whose texture coordinates pick a cell. A letter is drawn by
 * 0x8C0525EA(box, character), which looks the character up in a table of
 * model numbers (one 16-bit number per character from 0x20 to 0x7F, at
 * 0x8C0C53AC), and the model number in the table of loaded models (16 bytes
 * each, at 0x8C2C81E0 + 16 * number).
 *
 * An accented letter gets a model of its own here: a copy of its plain
 * letter's model whose texture coordinates point one whole texture further
 * down, at cells that do not exist. The renderer sees those coordinates and
 * draws from a second sheet instead, which totd_accent_sheet() composes from
 * the game's own letters plus an accent mark.
 *
 * Which letters of a word are accented is written by the word pack loader
 * (src/wordpack.c) behind the entry's text in the rebuilt word file, where the
 * game never looks: FE FD, then one byte per key (0x20 = plain). tools/
 * instrument.py renames the recompiled 0x8C0525EA so the wrapper below can
 * read that and put the accented model in for the one call. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>
#include "recompiler/sh4_cpu.h"

#define MAX_ACC 80
#define CHAR_TABLE  0x0C0C53ACu     /* model number of each character, from 0x20 */
#define MODEL_TABLE 0x0C2C81E0u     /* loaded models by number: { pointer, links, flags, 0 } */
#define MODEL_RAM   0x0C004000u     /* unused low memory: one 0x100-byte model per accented letter */
#define SCRATCH_CHAR 0x7F           /* a character the game has no letter for */
#define CALLER_WORDBOX 0x8C04FFB2u  /* the word box's loop over its letters */

static struct { uint8_t base, mark; } g_acc[MAX_ACC];
static int g_nacc;
uint32_t totd_accent_font_tcw;      /* texture word of the word-box font, once a model has been seen */

/* Number (1..) of the accented letter made of `base` and `mark`, 0 if there is no room.
 * Marks: ' acute, ` grave, ^ circumflex, : diaeresis, ~ tilde, , cedilla, o ring. */
int totd_accent_glyph(int base, int mark) {
    for (int i = 0; i < g_nacc; i++) if (g_acc[i].base == base && g_acc[i].mark == mark) return i + 1;
    if (g_nacc >= MAX_ACC) return 0;
    g_acc[g_nacc].base = (uint8_t)base; g_acc[g_nacc].mark = (uint8_t)mark;
    return ++g_nacc;
}
int totd_accent_count(void) { return g_nacc; }

static uint32_t r32(const uint8_t *ram, uint32_t a) { uint32_t v; memcpy(&v, ram + (a & 0xFFFFFF), 4); return v; }
static float rf(const uint8_t *ram, uint32_t a) { float v; memcpy(&v, ram + (a & 0xFFFFFF), 4); return v; }
static void w32(uint8_t *ram, uint32_t a, uint32_t v) { memcpy(ram + (a & 0xFFFFFF), &v, 4); }
static void wf(uint8_t *ram, uint32_t a, float v) { memcpy(ram + (a & 0xFFFFFF), &v, 4); }
static int in_ram(uint32_t a) { return (a & 0x1F000000u) == 0x0C000000u && (a & 0xFFFFFF) >= 0x10000 && (a & 0xFFFFFF) < 0xFFFE00; }

void func_8C0525EA_orig(SH4CPU *cpu);
void func_8C0525EA(SH4CPU *cpu) {
    static const uint16_t spare[] = { 7064, 7066, 7070, 7071, 7073, 7074 };   /* model numbers the font leaves free */
    if (!g_nacc || cpu->pr != CALLER_WORDBOX) { func_8C0525EA_orig(cpu); return; }
    uint8_t *ram = sh4_get_ram_ptr();
    uint32_t box = cpu->r[12], i = cpu->r[14];
    if (!in_ram(box) || i >= 96) { func_8C0525EA_orig(cpu); return; }
    uint32_t shown = r32(ram, box + 0x50);
    if (!in_ram(shown)) { func_8C0525EA_orig(cpu); return; }
    const uint8_t *s = ram + (shown & 0xFFFFFF);
    uint32_t n = 0;
    while (n < 96 && s[n]) n++;
    if (n >= 96 || i >= n || s[n + 1] != 0xFE || s[n + 2] != 0xFD) { func_8C0525EA_orig(cpu); return; }
    int a = s[n + 3 + i] - 0x20;                 /* 1.. = accented letter, 0 = plain */
    if (a <= 0 || a > g_nacc) { func_8C0525EA_orig(cpu); return; }
    a--;

    /* The plain letter's model, as loaded right now. */
    uint16_t id; memcpy(&id, ram + ((CHAR_TABLE + (uint32_t)(g_acc[a].base - 0x20) * 2) & 0xFFFFFF), 2);
    uint32_t src = id ? r32(ram, MODEL_TABLE + (uint32_t)id * 16) : 0;
    if (!in_ram(src) || rf(ram, src + 0x74) != 1.0f || rf(ram, src + 0x84) != 1.0f ||
        rf(ram, src + 0x70) != -rf(ram, src + 0x90) || rf(ram, src + 0x88) < 0.0f || rf(ram, src + 0x88) >= 1.0f) {
        func_8C0525EA_orig(cpu); return;
    }
    uint32_t slot = 0;
    for (size_t k = 0; k < sizeof spare / sizeof spare[0] && !slot; k++) {
        uint32_t e = MODEL_TABLE + (uint32_t)spare[k] * 16;
        if (!r32(ram, e) && !r32(ram, e + 4) && !r32(ram, e + 8)) slot = spare[k];
    }
    if (!slot) { func_8C0525EA_orig(cpu); return; }

    /* Its copy, pointing at cell `a` of the second sheet. */
    uint32_t m = MODEL_RAM + (uint32_t)a * 0x100;
    memcpy(ram + (m & 0xFFFFFF), ram + (src & 0xFFFFFF), 0x100);
    totd_accent_font_tcw = r32(ram, src + 0x24);
    float u0 = (float)(a % 10) * (25.0f / 256.0f) + 0.0005f, u1 = u0 + 24.0f / 256.0f;
    float v0 = -1.0f - (float)(a / 10) * 0.125f, v1 = v0 - 0.125f;
    wf(ram, m + 0x70 + 0x18, u0); wf(ram, m + 0x70 + 0x1C, v0);
    wf(ram, m + 0x90 + 0x18, u1); wf(ram, m + 0x90 + 0x1C, v0);
    wf(ram, m + 0xB0 + 0x18, u0); wf(ram, m + 0xB0 + 0x1C, v1);
    wf(ram, m + 0xD0 + 0x18, u1); wf(ram, m + 0xD0 + 0x1C, v1);

    uint32_t e = MODEL_TABLE + slot * 16, ce = (CHAR_TABLE + (SCRATCH_CHAR - 0x20) * 2) & 0xFFFFFF;
    uint16_t keep, sid = (uint16_t)slot; memcpy(&keep, ram + ce, 2);
    w32(ram, e, m); w32(ram, e + 8, r32(ram, MODEL_TABLE + (uint32_t)id * 16 + 8));
    memcpy(ram + ce, &sid, 2);
    cpu->r[5] = SCRATCH_CHAR;
    func_8C0525EA_orig(cpu);
    memcpy(ram + ce, &keep, 2);
    w32(ram, e, 0); w32(ram, e + 8, 0);
}

/* ---- The second sheet ---- */
#define CW 25
#define CH 32
static const char ATLAS[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ$.,?!\"@/#%0123456789abcdefghijklmnopqrstuvwxyz'-()&*:";

static float seg_dist(float px, float py, float ax, float ay, float bx, float by) {
    float dx = bx - ax, dy = by - ay, l = dx * dx + dy * dy;
    float t = l > 0 ? ((px - ax) * dx + (py - ay) * dy) / l : 0;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    float qx = ax + t * dx - px, qy = ay + t * dy - py;
    return sqrtf(qx * qx + qy * qy);
}
static void stroke(float c[CH][CW], const float *pts, int n, float half) {
    for (int y = 0; y < CH; y++) for (int x = 0; x < CW; x++) {
        float d = 1e9f;
        for (int k = 0; k + 1 < n; k++) {
            float e = seg_dist(x + 0.5f, y + 0.5f, pts[k * 2], pts[k * 2 + 1], pts[k * 2 + 2], pts[k * 2 + 3]);
            if (e < d) d = e;
        }
        float v = half + 0.5f - d;
        if (v > 1) v = 1;
        if (v > c[y][x]) c[y][x] = v;
    }
}
static void ink_box(float c[CH][CW], int *top, int *bot, int *left, int *right) {
    *top = CH; *bot = -1; *left = CW; *right = -1;
    for (int y = 0; y < CH; y++) for (int x = 0; x < CW; x++) if (c[y][x] > 0.35f) {
        if (y < *top) *top = y;
        if (y > *bot) *bot = y;
        if (x < *left) *left = x;
        if (x > *right) *right = x;
    }
}
/* Resample rows [s0, s1) of the cell into rows [d0, d1). */
static void squash(float c[CH][CW], float s0, float s1, float d0, float d1) {
    static float o[CH][CW];
    memset(o, 0, sizeof o);
    for (int y = 0; y < CH; y++) {
        float yc = y + 0.5f;
        if (yc < d0 || yc >= d1) continue;
        float sy = s0 + (yc - d0) * (s1 - s0) / (d1 - d0) - 0.5f;
        int y0 = (int)floorf(sy); float f = sy - (float)y0;
        for (int x = 0; x < CW; x++) {
            float a = (y0 >= 0 && y0 < CH) ? c[y0][x] : 0, b = (y0 + 1 >= 0 && y0 + 1 < CH) ? c[y0 + 1][x] : 0;
            o[y][x] = a + (b - a) * f;
        }
    }
    memcpy(c, o, sizeof o);
}

/* Compose the second sheet from the game's font. Both are 256x256 RGBA (red in
 * the low byte) in the order the texture is stored, which is bottom row first. */
void totd_accent_sheet(const uint32_t *font, uint32_t *out) {
    /* Ink is where the font is both opaque and bright; paper is its most transparent pixel. */
    int lo = 0, hi = 1, amin = 256; uint32_t ink = 0xFFFFFFFFu, paper = 0;
    for (int i = 0; i < 65536; i++) {
        int a = (int)(font[i] >> 24), v = a * (int)(font[i] & 255) / 255;
        if (v > hi) { hi = v; ink = font[i]; }
        if (a < amin) { amin = a; paper = font[i]; }
    }
    for (int i = 0; i < 65536; i++) out[i] = paper;

    for (int a = 0; a < g_nacc; a++) {
        static float c[CH][CW];
        const char *at = g_acc[a].base ? strchr(ATLAS, g_acc[a].base) : NULL;
        if (!at) continue;
        int cell = (int)(at - ATLAS), sx = (cell % 10) * 25, sy = (cell / 10) * 32;
        for (int y = 0; y < CH; y++) for (int x = 0; x < CW; x++) {
            uint32_t p = font[(255 - (sy + y)) * 256 + sx + x];
            int v = (int)(p >> 24) * (int)(p & 255) / 255;
            c[y][x] = (float)(v - lo) / (float)(hi - lo);
        }
        for (int y = 0; y < CH; y++) c[y][CW - 1] = 0;      /* the 25th column belongs to the next letter */
        int top, bot, left, right, mark = g_acc[a].mark;
        ink_box(c, &top, &bot, &left, &right);
        if (bot < 0) continue;
        if (mark != ',' && (g_acc[a].base == 'i' || g_acc[a].base == 'j')) {   /* the mark replaces the dot */
            int gap = -1;
            for (int y = top; y < top + 12 && y < CH && gap < 0; y++) {
                float row = 0;
                for (int x = 0; x < CW; x++) if (c[y][x] > row) row = c[y][x];
                if (row < 0.2f) gap = y;
            }
            if (gap > 0) { for (int y = 0; y < gap; y++) memset(c[y], 0, sizeof c[y]); ink_box(c, &top, &bot, &left, &right); }
        }
        float cx = (float)(left + right + 1) * 0.5f, half = 1.2f;
        if (mark == ',') {                                  /* cedilla: room below the letter */
            float b = (float)(bot + 1);
            if (b > 26.0f) {
                float need = b - 26.0f;
                if ((float)top - need >= 1.0f) squash(c, (float)top, b, (float)top - need, 26.0f);
                else squash(c, (float)top, b, (float)top, 26.0f);
                b = 26.0f;
            }
            float p[] = { cx + 0.4f, b - 0.8f, cx - 0.2f, b + 1.7f, cx + 1.9f, b + 2.6f, cx + 1.5f, b + 4.3f, cx - 1.9f, b + 4.6f };
            stroke(c, p, 5, 0.85f);
        } else {
            float t = (float)top, room = 8.6f;
            if (t < room) { squash(c, t, (float)(bot + 1), room, (float)(bot + 1)); t = room; }
            float yb = t - 1.8f;                            /* lowest point of the mark */
            if (mark == '\'') { float p[] = { cx - 2.0f, yb, cx + 2.6f, yb - 4.6f }; stroke(c, p, 2, half); }
            else if (mark == '`') { float p[] = { cx + 2.0f, yb, cx - 2.6f, yb - 4.6f }; stroke(c, p, 2, half); }
            else if (mark == '^') { float p[] = { cx - 3.8f, yb, cx, yb - 4.4f, cx + 3.8f, yb }; stroke(c, p, 3, half - 0.15f); }
            else if (mark == ':') {
                float p[] = { cx - 3.3f, yb - 1.6f, cx - 3.3f, yb - 1.5f }, q[] = { cx + 3.3f, yb - 1.6f, cx + 3.3f, yb - 1.5f };
                stroke(c, p, 2, 1.45f); stroke(c, q, 2, 1.45f);
            }
            else if (mark == '~') { float p[] = { cx - 5.0f, yb - 0.8f, cx - 2.6f, yb - 3.6f, cx + 2.6f, yb - 0.8f, cx + 5.0f, yb - 3.6f }; stroke(c, p, 4, half - 0.25f); }
            else if (mark == 'o') {
                float p[26];
                for (int k = 0; k < 13; k++) { p[k * 2] = cx + 2.3f * cosf((float)k * 0.5236f); p[k * 2 + 1] = yb - 2.6f + 2.3f * sinf((float)k * 0.5236f); }
                stroke(c, p, 13, 0.75f);
            }
        }
        int dx = (a % 10) * 25, dy = (a / 10) * 32;
        for (int y = 0; y < CH; y++) for (int x = 0; x < CW; x++) {
            float v = c[y][x] < 0 ? 0 : c[y][x] > 1 ? 1 : c[y][x];
            uint32_t px = 0;
            for (int k = 0; k < 4; k++) {
                float p0 = (float)((paper >> (k * 8)) & 255), p1 = (float)((ink >> (k * 8)) & 255);
                px |= (uint32_t)(p0 + (p1 - p0) * v + 0.5f) << (k * 8);
            }
            out[(255 - (dy + y)) * 256 + dx + x] = px;
        }
    }
}
