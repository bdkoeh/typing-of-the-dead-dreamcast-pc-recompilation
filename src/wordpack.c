/* Word packs: play with the words of another language.
 *
 * Every word and phrase the game asks you to type lives in one archive on
 * the disc, WORD.AFS: 434 small files, each a table of
 *     { difficulty, offset of the keys to type, offset of the glyphs to show }
 * ended by a difficulty of 0xFFFFFFFF, followed by the strings.
 *
 * A word pack is a folder lang/<name> with a text file words.txt (and, if
 * you like, a second one, script.txt, read the same way) that replaces any
 * of those files. Nothing on the disc changes: when the game reads the sectors
 * of WORD.AFS it is handed an archive rebuilt in memory from the disc's own
 * copy plus the pack. Choose a pack with "language = <name>" in
 * save/settings.ini (or TOTD_LANG=<name>).
 *
 * words.txt is UTF-8:
 *     # comment
 *     @34                 start of file 34 of the archive
 *     Quelle est la capitale ?      one line per entry, in the disc's order
 *     =120 Texte          an entry with an explicit difficulty
 *     @words              a free list: each line goes to whichever of the
 *                         game's dictionaries (files 0-19, one per range of
 *                         difficulty) its difficulty belongs in
 * A file the pack does not mention keeps the disc's words. Difficulty is the
 * sum of a cost per key, as on the disc; where a line replaces an entry of
 * the disc, that entry's hand-made bonus and answer flags are kept.
 * Accented letters are typed as their plain letter, and shown with their
 * accent (src/accents.c draws them; "accents = 0" in save/settings.ini or
 * TOTD_ACCENTS=0 shows the plain letter instead). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

extern const uint8_t *(*dcrecomp_gd_sector_hook)(uint32_t lba);
extern int dcrecomp_gd_read_raw(uint32_t lba, uint8_t *out2048);

#define SEC 2048
static uint8_t *g_afs;            /* the rebuilt archive */
static uint32_t g_afs_lba, g_afs_secs;

static const uint8_t *hook(uint32_t lba) {
    if (lba < g_afs_lba || lba >= g_afs_lba + g_afs_secs) return NULL;
    return g_afs + (size_t)(lba - g_afs_lba) * SEC;
}

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }

/* Glyph number of an ASCII character in the game's font, 0 if it has none. */
static uint8_t glyph_of(int c) {
    static const char punct[] = "?!....% '$#@.,-\"&/():*";   /* glyphs E3.. in order; '.' fills gaps */
    if (c >= '0' && c <= '9') return (uint8_t)(0xA2 + c - '0');
    if (c >= 'A' && c <= 'Z') return (uint8_t)(0xAC + c - 'A');
    if (c >= 'a' && c <= 'z') return (uint8_t)(0xC6 + c - 'a');
    switch (c) {
    case '?': return 0xE3; case '!': return 0xE4; case '%': return 0xE9; case ' ': return 0xEA;
    case '\'': return 0xEB; case '$': return 0xEC; case '#': return 0xED; case '@': return 0xEE;
    case '.': return 0xEF; case ',': return 0xF0; case '-': return 0xF1; case '"': return 0xF2;
    case '&': return 0xF3; case '/': return 0xF4; case '(': return 0xF5; case ')': return 0xF6;
    case ':': return 0xF7; case '*': return 0xF8;
    }
    (void)punct;
    return 0;
}
/* What a key costs towards an entry's difficulty (taken from the disc's own tables). */
static int cost_of(int c) {
    static const uint8_t letter[26] = { 3,4,5,4,4,4,4,3,4,4,4,4,5,5,4,6,6,4,3,3,4,5,4,5,4,5 };
    static const uint8_t digit[10] = { 10,9,10,10,11,12,12,11,11,10 };
    if (c >= 'a' && c <= 'z') return letter[c - 'a'];
    if (c >= 'A' && c <= 'Z') return letter[c - 'A'];
    if (c >= '0' && c <= '9') return digit[c - '0'];
    switch (c) {
    case ' ': return 2; case '\'': return 8; case '.': case ',': case '/': return 10; case '-': return 11;
    case '?': case '!': case '(': case ')': case ':': case '"': return 12; case '&': case '@': return 13;
    }
    return 14;
}
static int cost_sum(const char *s) { int n = 0; for (; *s; s++) n += cost_of((unsigned char)*s); return n; }

/* One UTF-8 character -> the keys that type it (1 or 2) and the glyphs that show it. */
typedef struct { uint32_t cp; const char *keys; uint8_t glyph[2]; } Accent;
static Accent g_accent[] = {
    { 0xE0, "a", {0} }, { 0xE2, "a", {0} }, { 0xE4, "a", {0} }, { 0xE7, "c", {0} },
    { 0xE8, "e", {0} }, { 0xE9, "e", {0} }, { 0xEA, "e", {0} }, { 0xEB, "e", {0} },
    { 0xEE, "i", {0} }, { 0xEF, "i", {0} }, { 0xF4, "o", {0} }, { 0xF6, "o", {0} },
    { 0xF9, "u", {0} }, { 0xFB, "u", {0} }, { 0xFC, "u", {0} }, { 0xFF, "y", {0} },
    { 0xC0, "A", {0} }, { 0xC2, "A", {0} }, { 0xC7, "C", {0} }, { 0xC8, "E", {0} },
    { 0xC9, "E", {0} }, { 0xCA, "E", {0} }, { 0xCB, "E", {0} }, { 0xCE, "I", {0} },
    { 0xCF, "I", {0} }, { 0xD4, "O", {0} }, { 0xD9, "U", {0} }, { 0xDB, "U", {0} },
    { 0x153, "oe", {0} }, { 0x152, "Oe", {0} }, { 0xE6, "ae", {0} }, { 0xC6, "Ae", {0} },
    { 0x2019, "'", {0} }, { 0xAB, "\"", {0} }, { 0xBB, "\"", {0} }, { 0xA0, " ", {0} }, { 0x202F, " ", {0} },
    { 0x2026, "...", {0} }, { 0x2013, "-", {0} }, { 0x2014, "-", {0} },
    /* Spanish, Italian, Portuguese, German */
    { 0xE1, "a", {0} }, { 0xE3, "a", {0} }, { 0xED, "i", {0} }, { 0xEC, "i", {0} },
    { 0xF3, "o", {0} }, { 0xF2, "o", {0} }, { 0xF5, "o", {0} }, { 0xFA, "u", {0} },
    { 0xF1, "n", {0} }, { 0xFD, "y", {0} }, { 0xDF, "ss", {0} },
    { 0xC1, "A", {0} }, { 0xC3, "A", {0} }, { 0xC4, "A", {0} }, { 0xCD, "I", {0} },
    { 0xCC, "I", {0} }, { 0xD3, "O", {0} }, { 0xD2, "O", {0} }, { 0xD5, "O", {0} },
    { 0xD6, "O", {0} }, { 0xDA, "U", {0} }, { 0xDC, "U", {0} }, { 0xD1, "N", {0} },
    { 0xBF, "", {0} }, { 0xA1, "", {0} },            /* inverted ? and !: not typed, not shown */
    { 0x2018, "'", {0} }, { 0x201C, "\"", {0} }, { 0x201D, "\"", {0} }, { 0x201E, "\"", {0} },
};
/* The accent on a Latin-1 letter, as src/accents.c names them (0 = none it can draw). */
int totd_accent_glyph(int base, int mark);
static int g_show_accents = 1;
static int mark_of(uint32_t cp) {
    static const char marks[32] = { '`', '\'', '^', '~', ':', 'o', 0, ',', '`', '\'', '^', ':', '`', '\'', '^', ':',
                                    0, '~', '`', '\'', '^', '~', ':', 0, 0, '`', '\'', '^', ':', '\'', 0, 0 };
    if (cp == 0xFF) return ':';
    if (cp < 0xC0 || cp > 0xFF) return 0;
    return marks[cp & 0x1F];
}
/* Convert a UTF-8 line to keys and glyphs. Returns the length, or -1 naming the bad character.
 * acc[i] is the accented letter to show for key i (see totd_accent_glyph), 0 for a plain one. */
static int convert(const char *in, char *keys, uint8_t *glyphs, uint8_t *acc, int max, uint32_t *bad) {
    int n = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        uint32_t cp; int len;
        if (*p < 0x80) { cp = *p; len = 1; }
        else if ((*p & 0xE0) == 0xC0 && p[1]) { cp = (*p & 0x1F) << 6 | (p[1] & 0x3F); len = 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { cp = (*p & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F); len = 3; }
        else { *bad = *p; return -1; }
        p += len;
        const char *k = NULL; const uint8_t *g = NULL; char one[2] = { 0, 0 };
        if (cp == '\\' && p[0] == 'x' && p[1] && p[2]) {       /* \xNN: glyph NN of the font, typed as 'e' (for testing) */
            char hx[3] = { (char)p[1], (char)p[2], 0 };
            if (n >= max - 1) { *bad = 0; return -1; }
            keys[n] = 'e'; glyphs[n] = (uint8_t)strtoul(hx, NULL, 16); acc[n] = 0; n++; p += 3;
            continue;
        }
        if (cp < 0x80 && glyph_of((int)cp)) { one[0] = (char)cp; k = one; }
        else for (size_t i = 0; i < sizeof g_accent / sizeof g_accent[0]; i++)
            if (g_accent[i].cp == cp) { k = g_accent[i].keys; g = g_accent[i].glyph; break; }
        if (!k) { *bad = cp; return -1; }
        for (int i = 0; k[i]; i++) {
            if (n >= max - 1) { *bad = 0; return -1; }
            keys[n] = k[i];
            glyphs[n] = (g && g[i]) ? g[i] : glyph_of((unsigned char)k[i]);
            acc[n] = 0;
            if (g_show_accents && cp >= 0x80 && !k[1] && mark_of(cp)) acc[n] = (uint8_t)totd_accent_glyph((unsigned char)k[0], mark_of(cp));
            n++;
        }
    }
    keys[n] = 0; glyphs[n] = 0;
    return n;
}

typedef struct { uint32_t score; char keys[96]; uint8_t glyphs[96]; uint8_t acc[96]; } Entry;
static int has_accent(const Entry *e) { for (size_t i = 0; e->keys[i]; i++) if (e->acc[i]) return 1; return 0; }
typedef struct { Entry *e; int n, cap; int given; } Section;
#define MAX_FILES 1024

static int cmp_entry(const void *a, const void *b) {
    const Entry *x = a, *y = b;
    return x->score < y->score ? -1 : x->score > y->score;
}

/* Build one archive file from a section. `orig` is the disc's file (for bonuses and flags). */
static uint8_t *build_file(Section *s, const uint8_t *orig, uint32_t orig_len, uint32_t *out_len) {
    /* the disc's entries */
    int on = 0, sorted = 1; uint32_t prev = 0;
    while ((uint32_t)(on + 1) * 12 <= orig_len && rd32(orig + on * 12) != 0xFFFFFFFFu) {
        uint32_t v = rd32(orig + on * 12);
        if (v < prev) sorted = 0;
        prev = v; on++;
    }
    for (int i = 0; i < s->n; i++) {
        Entry *e = &s->e[i];
        if (e->score != 0xFFFFFFFFu) continue;               /* explicit difficulty given */
        uint32_t sum = (uint32_t)cost_sum(e->keys);
        e->score = sum;
        if (!sorted && i < on) {                              /* same slot as on the disc: keep its bonus and flags */
            uint32_t v = rd32(orig + i * 12), a = rd32(orig + i * 12 + 4);
            if (a < orig_len) {
                int osum = cost_sum((const char *)orig + a), bonus = (int)(v & 0xFFFF) - osum;
                if (bonus < 0) bonus = 0;
                e->score = (v & 0xFFFF0000u) | ((sum + (uint32_t)bonus) & 0xFFFF);
            }
        }
    }
    if (sorted && on > 3) qsort(s->e, (size_t)s->n, sizeof(Entry), cmp_entry);   /* a dictionary: ordered by difficulty */

    uint32_t size = (uint32_t)(s->n + 1) * 12;
    for (int i = 0; i < s->n; i++) {
        uint32_t len = (uint32_t)strlen(s->e[i].keys) + 1;
        size += ((len + 3) & ~3u) + ((len + (has_accent(&s->e[i]) ? 2 + len : 0) + 3) & ~3u);
    }
    uint8_t *b = malloc(size);
    if (!b) return NULL;
    memset(b, 0xFF, size);
    uint32_t at = (uint32_t)(s->n + 1) * 12;
    for (int i = 0; i < s->n; i++) {
        uint32_t len = (uint32_t)strlen(s->e[i].keys) + 1, pad = (len + 3) & ~3u;
        wr32(b + i * 12, s->e[i].score);
        wr32(b + i * 12 + 4, at); memcpy(b + at, s->e[i].keys, len); at += pad;
        wr32(b + i * 12 + 8, at); memcpy(b + at, s->e[i].glyphs, len);
        if (has_accent(&s->e[i])) {                 /* behind the text: FE FD, then the accented letter of each key */
            uint8_t *x = b + at + len;
            x[0] = 0xFE; x[1] = 0xFD;
            for (uint32_t k = 0; k + 1 < len; k++) x[2 + k] = (uint8_t)(0x20 + s->e[i].acc[k]);
            x[1 + len] = 0;
            at += (len + 2 + len + 3) & ~3u;
        } else at += pad;
    }
    wr32(b + s->n * 12, 0xFFFFFFFFu); wr32(b + s->n * 12 + 4, 0); wr32(b + s->n * 12 + 8, 0);
    *out_len = size;
    return b;
}

/* Find a file in the disc's root directory. */
static int find_file(const char *name, uint32_t *lba, uint32_t *bytes) {
    uint8_t sec[SEC];
    static const uint32_t starts[] = { 45150, 150 };      /* sector numbers on the disc are 150 past the file system's */
    for (int k = 0; k < 2; k++) {
        if (dcrecomp_gd_read_raw(starts[k] + 16, sec) || memcmp(sec + 1, "CD001", 5)) continue;
        uint32_t dir = rd32(sec + 156 + 2) + 150, dlen = rd32(sec + 156 + 10);
        for (uint32_t s = 0; s < (dlen + SEC - 1) / SEC; s++) {
            if (dcrecomp_gd_read_raw(dir + s, sec)) break;
            for (uint32_t o = 0; o < SEC && sec[o]; o += sec[o]) {
                uint32_t nl = sec[o + 32];
                if (nl >= strlen(name) && !memcmp(sec + o + 33, name, strlen(name)) &&
                    (nl == strlen(name) || sec[o + 33 + strlen(name)] == ';')) {
                    *lba = rd32(sec + o + 2) + 150; *bytes = rd32(sec + o + 10);
                    return 1;
                }
            }
        }
    }
    return 0;
}

static void pick_language(char *out, size_t max) {
    out[0] = 0;
    const char *e = getenv("TOTD_LANG"), *ea = getenv("TOTD_ACCENTS");
    if (e) snprintf(out, max, "%s", e);
    FILE *f = fopen("save/settings.ini", "r");
    if (!f) { if (ea) g_show_accents = atoi(ea) != 0; return; }
    char line[256];
    while (fgets(line, sizeof line, f)) {
        char v[64];
        if (!e && sscanf(line, " language = %63[A-Za-z0-9_-]", v) == 1) snprintf(out, max, "%s", v);
        if (sscanf(line, " accents = %63[A-Za-z0-9_-]", v) == 1) g_show_accents = atoi(v) != 0;
    }
    fclose(f);
    if (ea) g_show_accents = atoi(ea) != 0;
}

void totd_wordpack_init(void) {
    char lang[64], path[256];
    pick_language(lang, sizeof lang);
    /* German writes its umlauts out when it cannot show them: Baer, schoen, muede. */
    if (!g_show_accents && !strncmp(lang, "de", 2)) {
        static const struct { uint32_t cp; const char *keys; } de[] = {
            { 0xE4, "ae" }, { 0xF6, "oe" }, { 0xFC, "ue" }, { 0xC4, "Ae" }, { 0xD6, "Oe" }, { 0xDC, "Ue" } };
        for (size_t i = 0; i < sizeof de / sizeof de[0]; i++)
            for (size_t j = 0; j < sizeof g_accent / sizeof g_accent[0]; j++)
                if (g_accent[j].cp == de[i].cp) g_accent[j].keys = de[i].keys;
    }
    if (!lang[0] || !strcmp(lang, "en") || !strcmp(lang, "english")) return;
    snprintf(path, sizeof path, "lang/%s/words.txt", lang);
    FILE *f = fopen(path, "rb");
    if (!f) { printf("[WORDS] language '%s': cannot open %s, keeping the disc's words\n", lang, path); return; }
    int pass = 0;

    uint32_t lba, bytes;
    if (!find_file("WORD.AFS", &lba, &bytes)) { printf("[WORDS] WORD.AFS not found on the disc\n"); fclose(f); return; }
    uint32_t secs = (bytes + SEC - 1) / SEC;
    uint8_t *disc = malloc((size_t)secs * SEC);
    for (uint32_t i = 0; disc && i < secs; i++) dcrecomp_gd_read_raw(lba + i, disc + (size_t)i * SEC);
    if (!disc || memcmp(disc, "AFS", 3)) { printf("[WORDS] WORD.AFS is not an AFS archive\n"); fclose(f); free(disc); return; }
    uint32_t nfiles = rd32(disc + 4);
    if (nfiles > MAX_FILES) nfiles = MAX_FILES;

    static Section sec[MAX_FILES + 1];              /* the last one is the free list */
    char line[1024]; int cur = -1, lineno = 0, errors = 0, total = 0;
read_file:
    while (fgets(line, sizeof line, f)) {
        lineno++;
        char *p = line;
        if (lineno == 1 && !memcmp(p, "\xEF\xBB\xBF", 3)) p += 3;
        size_t n = strlen(p);
        while (n && (p[n - 1] == '\n' || p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) p[--n] = 0;
        if (!n || p[0] == '#') continue;
        if (!strncmp(p, "@words", 6)) { cur = MAX_FILES; continue; }
        if (p[0] == '@') { cur = atoi(p + 1); if (cur < 0 || (uint32_t)cur >= nfiles) { printf("[WORDS] %s:%d: no file %d in the archive\n", path, lineno, cur); cur = -1; errors++; } else sec[cur].given = 1; continue; }
        if (cur < 0) continue;
        uint32_t score = 0xFFFFFFFFu;
        if (p[0] == '=') { score = (uint32_t)strtoul(p + 1, &p, 0); while (*p == ' ' || *p == '\t') p++; }
        Section *s = &sec[cur];
        if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 32; s->e = realloc(s->e, (size_t)s->cap * sizeof(Entry)); }
        Entry *e = &s->e[s->n]; uint32_t bad = 0;
        if (convert(p, e->keys, e->glyphs, e->acc, sizeof e->keys, &bad) <= 0) {
            if (errors < 20) { if (bad) printf("[WORDS] %s:%d: no key for character U+%04X, line skipped\n", path, lineno, bad); else printf("[WORDS] %s:%d: line too long or empty, skipped\n", path, lineno); }
            errors++; continue;
        }
        e->score = score; s->n++; total++;
    }
    fclose(f);
    if (pass++ == 0) {
        snprintf(path, sizeof path, "lang/%s/script.txt", lang);
        f = fopen(path, "rb"); cur = -1; lineno = 0;
        if (f) goto read_file;
    }

    /* Hand the free list out to the dictionaries by difficulty. */
    for (uint32_t i = 0; i < 20 && i < nfiles && sec[MAX_FILES].n; i++) {
        uint32_t o = rd32(disc + 8 + i * 8), l = rd32(disc + 12 + i * 8), lo = 0xFFFFFFFFu, hi = 0;
        if (sec[i].given || o + l > (size_t)secs * SEC) continue;
        for (uint32_t k = 0; (k + 1) * 12 <= l && rd32(disc + o + k * 12) != 0xFFFFFFFFu; k++) {
            uint32_t v = rd32(disc + o + k * 12) & 0xFFFF;
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        if (i == 0) lo = 0;
        Section *s = &sec[i];
        for (int k = 0; k < sec[MAX_FILES].n; k++) {
            Entry *e = &sec[MAX_FILES].e[k];
            uint32_t v = e->score != 0xFFFFFFFFu ? e->score : (uint32_t)cost_sum(e->keys);
            if (v < lo || v > hi) continue;
            if (s->n == s->cap) { s->cap = s->cap ? s->cap * 2 : 64; s->e = realloc(s->e, (size_t)s->cap * sizeof(Entry)); }
            s->e[s->n] = *e; s->e[s->n].score = v; s->n++;
        }
        if (s->n >= 8) s->given = 1;                 /* too few to play with: keep the disc's */
        else if (s->n) { printf("[WORDS] dictionary %u (difficulty %u-%u) has only %d entries in the pack, keeping the disc's\n", i, lo, hi, s->n); s->n = 0; }
        else printf("[WORDS] dictionary %u (difficulty %u-%u) has no entries in the pack, keeping the disc's\n", i, lo, hi);
    }

    /* Rebuild the archive: same header size, files one after another on sector boundaries. */
    uint32_t first = rd32(disc + 8), at = first;
    size_t cap = (size_t)secs * SEC;
    uint8_t *out = calloc(1, cap);
    memcpy(out, disc, first < cap ? first : cap);
    int replaced = 0, ok = 1;
    for (uint32_t i = 0; i < nfiles && ok; i++) {
        uint32_t o = rd32(disc + 8 + i * 8), l = rd32(disc + 12 + i * 8), nl = l; const uint8_t *src = disc + o; uint8_t *made = NULL;
        if (o + l > cap) { ok = 0; break; }
        if (sec[i].given && sec[i].n) { made = build_file(&sec[i], disc + o, l, &nl); if (made) { src = made; replaced++; } else nl = l; }
        if (at + nl > cap) { printf("[WORDS] the pack does not fit in the archive (%u sectors), keeping the disc's words\n", secs); ok = 0; free(made); break; }
        memcpy(out + at, src, nl);
        wr32(out + 8 + i * 8, at); wr32(out + 12 + i * 8, nl);
        at = (at + nl + SEC - 1) & ~(uint32_t)(SEC - 1);
        free(made);
    }
    free(disc);
    if (!ok) { free(out); return; }
    g_afs = out; g_afs_lba = lba; g_afs_secs = secs;
    dcrecomp_gd_sector_hook = hook;
    { int totd_accent_count(void);
      printf("[WORDS] language '%s': %d entries in %d of %u word files replaced (%d lines skipped), %d accented letters\n", lang, total, replaced, nfiles, errors, totd_accent_count()); }
}
