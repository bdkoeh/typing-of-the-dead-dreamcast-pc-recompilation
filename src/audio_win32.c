/*
 * AICA channel mixer and Windows audio output.
 *
 * dcrecomp already runs the game's sound driver on its ARM7 interpreter and
 * keeps the AICA register file; what was missing is the part that turns the
 * 64 channel register blocks into samples. This is that part: PCM16 / PCM8 /
 * Yamaha ADPCM playback with looping, pitch, envelope, level and pan, mixed at
 * 44.1 kHz and handed to waveOut. The DSP (reverb) is not implemented.
 *
 *   TOTD_MUTE=1       no audio at all
 *   TOTD_AUDIOLOG=1   print channel activity and output level every 5 s
 *   TOTD_WAV=file     also write the mix to a WAV file
 *   TOTD_HIDDEN       mix without opening an audio device (for tests)
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

uint32_t dc_aica_reg_read(uint32_t off);
uint8_t *sh4_get_aica_ram_ptr(void);
extern int (*dc_aica_read_hook)(uint32_t off, uint32_t *val);
extern void (*dc_aica_write_hook)(uint32_t off, uint32_t val);

#define RAM_MASK 0x1FFFFFu
#define NCH 64

typedef struct {
    volatile LONG cmd;      /* 1 = key on, 2 = key off (set by the emulation thread) */
    volatile LONG starting; /* keyed on, not yet picked up by the mixer thread */
    int keyed;              /* emulation thread's view of KYONB */
    int active;
    uint32_t pos;           /* current sample */
    double phase;
    int16_t cur, prev;
    int ad_sig, ad_step;    /* ADPCM decoder state, valid for sample `pos` */
    int lp_sig, lp_step, lp_valid;
    int eg;                 /* 0 attack, 1 decay1, 2 decay2, 3 release */
    float att;              /* envelope attenuation in dB, 0..96 */
    volatile LONG lp_flag;
    volatile LONG ended;    /* played to its end (or faded out) since the last key on */
} Chan;

static Chan g_ch[NCH];
static uint8_t *g_ram;
static int g_log;
static FILE *g_wav;
static uint32_t g_wav_bytes;
static unsigned g_keyons;

static uint32_t reg(int ch, int off) { return dc_aica_reg_read((uint32_t)(ch * 0x80 + off)) & 0xFFFF; }

static int adpcm_step(Chan *c, int nib) {
    static const int scale[8] = { 230, 230, 230, 230, 307, 409, 512, 614 };
    int delta = ((2 * (nib & 7) + 1) * c->ad_step) >> 3;
    if (nib & 8) delta = -delta;
    c->ad_sig += delta;
    if (c->ad_sig > 32767) c->ad_sig = 32767;
    if (c->ad_sig < -32768) c->ad_sig = -32768;
    c->ad_step = (c->ad_step * scale[nib & 7]) >> 8;
    if (c->ad_step < 127) c->ad_step = 127;
    if (c->ad_step > 24576) c->ad_step = 24576;
    return c->ad_sig;
}

/* Sample at c->pos. For ADPCM this must be called once per position, in order. */
static int16_t fetch(Chan *c, uint32_t sa, int fmt) {
    if (fmt == 0) {
        uint32_t a = (sa + c->pos * 2) & RAM_MASK & ~1u;
        return (int16_t)(g_ram[a] | (g_ram[a + 1] << 8));
    }
    if (fmt == 1)
        return (int16_t)((int8_t)g_ram[(sa + c->pos) & RAM_MASK] << 8);
    {
        uint8_t b = g_ram[(sa + (c->pos >> 1)) & RAM_MASK];
        return (int16_t)adpcm_step(c, (c->pos & 1) ? (b >> 4) : (b & 15));
    }
}

/* dB of envelope change per output sample for a 5-bit rate field. */
static float eg_rate(unsigned rate, int attack) {
    if (rate == 0) return 0.0f;
    unsigned eff = rate * 2;
    if (eff > 63) eff = 63;
    double ms = 59100.0 / pow(2.0, ((double)eff - 4.0) / 4.0);
    if (attack) { if (eff >= 62) return 96.0f; ms /= 14.0; }
    return (float)(96.0 / (ms * 44.1));
}

static unsigned g_rekeys_fwd(void);
static void mix(int16_t *out, int frames) {
    static float acc[2048 * 2];
    if (frames > 2048) frames = 2048;
    memset(acc, 0, sizeof(float) * 2 * (size_t)frames);
    int nactive = 0;

    for (int n = 0; n < NCH; n++) {
        Chan *c = &g_ch[n];
        LONG cmd = InterlockedExchange(&c->cmd, 0);
        uint32_t r0 = reg(n, 0x00);
        int fmt = (r0 >> 7) & 3;
        uint32_t sa = ((r0 & 0x7F) << 16) | reg(n, 0x04);
        if (cmd == 1) {
            InterlockedExchange(&c->starting, 0);
            c->active = 1; c->pos = 0; c->phase = 0; c->eg = 0; c->att = 96.0f;
            c->ad_sig = 0; c->ad_step = 127; c->lp_valid = 0; c->prev = 0;
            c->lp_flag = 0;
            InterlockedExchange(&c->ended, 0);
            if (eg_rate(reg(n, 0x10) & 0x1F, 1) >= 96.0f) c->att = 0.0f;
            c->cur = fetch(c, sa, fmt);
            { static int lv = -1; if (lv < 0) { const char *e = getenv("TOTD_AUDIOLOG"); lv = e ? atoi(e) : 0; }
              if (lv >= 2) printf("[KEYON] ch %2d fmt %d sa %06X lsa %5u lea %5u loop %d r18 %04X disdl %2u pan %02X tl %3u imxl %2u isel %2u r10 %04X r14 %04X\n",
                  n, fmt, sa, reg(n, 0x08), reg(n, 0x0C), (int)((r0 >> 9) & 1), reg(n, 0x18) & 0xFFFF, (reg(n, 0x24) >> 8) & 15,
                  reg(n, 0x24) & 0x1F, (reg(n, 0x28) >> 8) & 0xFF, (reg(n, 0x20) >> 4) & 15, reg(n, 0x20) & 15, reg(n, 0x10) & 0xFFFF, reg(n, 0x14) & 0xFFFF); }
        } else if (cmd == 2 && c->active) {
            c->eg = 3;
        }
        if (!c->active) continue;
        nactive++;

        uint32_t lsa = reg(n, 0x08), lea = reg(n, 0x0C);
        int loop = (r0 >> 9) & 1;
        uint32_t r10 = reg(n, 0x10), r14 = reg(n, 0x14), r18 = reg(n, 0x18);
        int oct = (int)((r18 >> 11) & 15); if (oct & 8) oct -= 16;
        double ratio = ldexp((double)(1024 + (r18 & 0x3FF)) / 1024.0, oct);
        float ar = eg_rate(r10 & 0x1F, 1), d1 = eg_rate((r10 >> 6) & 0x1F, 0);
        float d2 = eg_rate((r10 >> 11) & 0x1F, 0), rr = eg_rate(r14 & 0x1F, 0);
        float dl = (float)((r14 >> 5) & 0x1F) * 3.0f;
        uint32_t r24 = reg(n, 0x24), r28 = reg(n, 0x28);
        unsigned disdl = (r24 >> 8) & 15, pan = r24 & 0x1F, tl = (r28 >> 8) & 0xFF;
        float g = disdl ? (float)pow(2.0, -(double)(15 - disdl) / 2.0) : 0.0f;
        g *= (float)pow(10.0, -(double)tl * 0.375 / 20.0);
        float side = ((pan & 15) == 15) ? 0.0f : (float)pow(2.0, -(double)(pan & 15) / 2.0);
        float gl = g, gr = g;
        if (pan & 0x10) gr *= side; else gl *= side;
        if (lea == 0) lea = 1;

        for (int i = 0; i < frames; i++) {
            float t = (float)c->phase;
            float s = (float)c->prev + ((float)c->cur - (float)c->prev) * t;
            float e = (float)pow(10.0, -(double)c->att / 20.0);
            acc[i * 2] += s * e * gl;
            acc[i * 2 + 1] += s * e * gr;

            switch (c->eg) {
            case 0: c->att -= ar; if (c->att <= 0.0f) { c->att = 0.0f; c->eg = 1; } break;
            case 1: c->att += d1; if (c->att >= dl) c->eg = 2; break;
            case 2: c->att += d2; break;
            default: c->att += rr; break;
            }
            if (c->att >= 96.0f) { c->active = 0; break; }

            c->phase += ratio;
            while (c->phase >= 1.0) {
                c->phase -= 1.0;
                c->pos++;
                if (c->pos >= lea) {
                    InterlockedExchange(&c->lp_flag, 1);
                    if (!loop) { c->active = 0; break; }
                    c->pos = lsa;
                    if (fmt == 2 && c->lp_valid) { c->ad_sig = c->lp_sig; c->ad_step = c->lp_step; }
                }
                if (fmt >= 2 && c->pos == lsa && !c->lp_valid) {
                    c->lp_sig = c->ad_sig; c->lp_step = c->ad_step; c->lp_valid = 1;
                }
                c->prev = c->cur;
                c->cur = fetch(c, sa, fmt);
            }
            if (!c->active) break;
        }
        if (!c->active) InterlockedExchange(&c->ended, 1);
    }

    unsigned mvol = dc_aica_reg_read(0x2800) & 15;
    float mg = mvol ? (float)pow(2.0, -(double)(15 - mvol) / 2.0) : 0.0f;
    mg *= 0.7f;
    double sum = 0;
    for (int i = 0; i < frames * 2; i++) {
        float v = acc[i] * mg;
        if (v > 32767.0f) v = 32767.0f;
        if (v < -32768.0f) v = -32768.0f;
        out[i] = (int16_t)v;
        sum += (double)v * v;
    }
    if (g_wav) { fwrite(out, 4, (size_t)frames, g_wav); g_wav_bytes += (uint32_t)frames * 4; }
    if (g_log) {
        static double tot; static int nfr, peak_active; static unsigned last_keyons;
        tot += sum; nfr += frames; if (nactive > peak_active) peak_active = nactive;
        if (nfr >= 44100 * 5) {
            printf("[AUDIO] 5 s: rms=%.0f peak-channels=%d key-ons=%u (restarts so far %u) mvol=%u\n",
                   sqrt(tot / (nfr * 2.0)), peak_active, g_keyons - last_keyons, g_rekeys_fwd(), mvol);
            fflush(stdout);
            if (g_log >= 2)
                for (int n = 0; n < NCH; n++) if (g_ch[n].active)
                    printf("[CHAN] %2d fmt %d sa %06X pos %6u/%u att %.0f r18 %04X\n", n, (int)((reg(n, 0) >> 7) & 3),
                           (unsigned)(((reg(n, 0) & 0x7F) << 16) | reg(n, 4)), (unsigned)g_ch[n].pos, (unsigned)reg(n, 0x0C), g_ch[n].att, (unsigned)(reg(n, 0x18) & 0xFFFF));
            tot = 0; nfr = 0; peak_active = 0; last_keyons = g_keyons;
        }
    }
}

static unsigned g_rekeys, g_rekeys_other;
static unsigned g_rekeys_fwd(void) { return g_rekeys; }
static void on_write(uint32_t off, uint32_t val) {
    static uint8_t own[NCH];             /* channel's own register 0 written since its last start */
    if (off < 0x2000 && (off & 0x7F) == 0) own[off >> 7] = 1;
    if (g_log >= 3 && off < 0x2000 && (off & 0x7F) < 4)
        printf("[KEYW] ch %2u off+%u val %04X (reg now %04X, keyed %d, ended %ld)\n", (unsigned)(off >> 7), (unsigned)(off & 0x7F), (unsigned)val,
               (unsigned)dc_aica_reg_read(off & ~0x7Fu) & 0xFFFF, g_ch[off >> 7].keyed, (long)g_ch[off >> 7].ended);
    if (off < 0x2000 && (off & 0x7F) == 0 && (val & 0x8000)) {
        for (int n = 0; n < NCH; n++) {
            int kb = (dc_aica_reg_read((uint32_t)n * 0x80) >> 14) & 1;
            if (kb && !g_ch[n].keyed) { own[n] = 0; g_ch[n].keyed = 1; g_keyons++; InterlockedExchange(&g_ch[n].starting, 1); InterlockedExchange(&g_ch[n].cmd, 1); }
            else if (!kb && g_ch[n].keyed) { g_ch[n].keyed = 0; InterlockedExchange(&g_ch[n].cmd, 2); InterlockedExchange(&g_ch[n].starting, 0); }
            /* A channel that finished its sample and whose key-on register the driver
             * has written again is restarted, even with no key off in between. */
            else if (kb && g_ch[n].keyed && own[n] && InterlockedExchange(&g_ch[n].ended, 0)) { g_keyons++; g_rekeys++; InterlockedExchange(&g_ch[n].starting, 1); InterlockedExchange(&g_ch[n].cmd, 1); own[n] = 0; }
        }
    }
}

static int g_in_hook;
static int on_read(uint32_t off, uint32_t *val) {
    if (g_in_hook || (off != 0x2810 && off != 0x2814)) return 0;
    g_in_hook = 1;
    int n = (int)((dc_aica_reg_read(0x280C) >> 8) & 0x3F);
    g_in_hook = 0;
    Chan *c = &g_ch[n];
    /* A channel the driver has just keyed on is in its attack phase from that
     * moment, whether or not the mixer thread has got to it yet. Reporting the
     * previous sound's state here (finished, silent) made the driver free the
     * voice it had just started: music tracks and effects cut off at once. */
    if (c->starting) {
        if (off == 0x2814) *val = 0;
        else *val = 0x1FFF;                      /* attack, loop end not reached */
        return 1;
    }
    if (off == 0x2814) { *val = c->pos & 0xFFFF; return 1; }
    {
        uint32_t lvl = (uint32_t)(c->att * (8191.0f / 96.0f));
        if (lvl > 0x1FFF) lvl = 0x1FFF;
        if (!c->active) lvl = 0x1FFF;
        *val = ((uint32_t)InterlockedExchange(&c->lp_flag, 0) << 15) | ((uint32_t)(c->eg & 3) << 13) | lvl;
    }
    return 1;
}

static void wav_header(FILE *f, uint32_t bytes) {
    uint32_t v; uint16_t w;
    fwrite("RIFF", 1, 4, f); v = 36 + bytes; fwrite(&v, 4, 1, f);
    fwrite("WAVEfmt ", 1, 8, f); v = 16; fwrite(&v, 4, 1, f);
    w = 1; fwrite(&w, 2, 1, f); w = 2; fwrite(&w, 2, 1, f);
    v = 44100; fwrite(&v, 4, 1, f); v = 44100 * 4; fwrite(&v, 4, 1, f);
    w = 4; fwrite(&w, 2, 1, f); w = 16; fwrite(&w, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
}

void totd_audio_shutdown(void) {
    if (g_wav) {
        FILE *f = g_wav; g_wav = NULL;
        Sleep(60);
        fseek(f, 0, SEEK_SET); wav_header(f, g_wav_bytes); fclose(f);
    }
}

enum { NB = 4, FR = 882 };

/* Set from the window: master volume 0-100, and pause (no mixing, so every
 * voice stays exactly where it was). */
volatile LONG totd_audio_volume = 100, totd_audio_paused = 0;
static void mix_out(int16_t *out, int frames) {
    if (totd_audio_paused) { memset(out, 0, sizeof(int16_t) * 2 * (size_t)frames); return; }
    mix(out, frames);
    int vol = (int)totd_audio_volume;
    if (vol >= 100) return;
    int g = vol * vol * 256 / 10000;                 /* squared: even steps sound even */
    for (int i = 0; i < frames * 2; i++) out[i] = (int16_t)((out[i] * g) >> 8);
}

static DWORD WINAPI audio_thread(LPVOID arg) {
    static int16_t buf[NB][FR * 2];
    static WAVEHDR hdr[NB];
    HWAVEOUT h = NULL;
    int device = !getenv("TOTD_HIDDEN");
    (void)arg;
    if (device) {
        WAVEFORMATEX wf; memset(&wf, 0, sizeof wf);
        wf.wFormatTag = WAVE_FORMAT_PCM; wf.nChannels = 2; wf.nSamplesPerSec = 44100;
        wf.wBitsPerSample = 16; wf.nBlockAlign = 4; wf.nAvgBytesPerSec = 44100 * 4;
        if (waveOutOpen(&h, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
            printf("[AUDIO] no audio device - mixing silently\n");
            device = 0;
        }
    }
    if (device) {
        for (int i = 0; i < NB; i++) {
            hdr[i].lpData = (LPSTR)buf[i]; hdr[i].dwBufferLength = sizeof buf[i];
            waveOutPrepareHeader(h, &hdr[i], sizeof hdr[i]);
            hdr[i].dwFlags |= WHDR_DONE;
        }
        for (;;) {
            int did = 0;
            for (int i = 0; i < NB; i++) {
                if (hdr[i].dwFlags & WHDR_DONE) {
                    mix_out(buf[i], FR);
                    hdr[i].dwFlags &= ~WHDR_DONE;
                    waveOutWrite(h, &hdr[i], sizeof hdr[i]);
                    did = 1;
                }
            }
            if (!did) Sleep(2);
        }
    } else {
        LARGE_INTEGER f, t0, t; uint64_t done = 0;
        QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        for (;;) {
            QueryPerformanceCounter(&t);
            uint64_t want = (uint64_t)((double)(t.QuadPart - t0.QuadPart) * 44100.0 / (double)f.QuadPart);
            if (want - done > 44100) done = want - FR;    /* fell far behind: skip */
            while (done + FR <= want) { mix(buf[0], FR); done += FR; }
            Sleep(5);
        }
    }
    return 0;
}

void totd_audio_init(void) {
    if (getenv("TOTD_MUTE")) return;
    g_ram = sh4_get_aica_ram_ptr();
    if (!g_ram) { printf("[AUDIO] no sound RAM\n"); return; }
    g_log = getenv("TOTD_AUDIOLOG") ? atoi(getenv("TOTD_AUDIOLOG")) : 0; if (getenv("TOTD_AUDIOLOG") && g_log < 1) g_log = 1;
    { const char *w = getenv("TOTD_WAV");
      if (w && (g_wav = fopen(w, "wb")) != NULL) wav_header(g_wav, 0); }
    dc_aica_write_hook = on_write;
    dc_aica_read_hook = on_read;
    CreateThread(NULL, 0, audio_thread, NULL, 0, NULL);
    printf("[AUDIO] mixer started\n");
}
