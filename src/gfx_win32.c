/**
 * Native Windows backend for the Typing of the Dead port.
 *
 * Replaces dcrecomp's SDL2/GLEW backend with:
 *   - a Win32 window and WGL OpenGL context (no external libraries)
 *   - PC keyboard -> Dreamcast (Maple) keyboard on port A
 *   - a PowerVR2 renderer: parses the tile-accelerator packet stream itself,
 *     decodes textures out of video memory and draws with shaders at the
 *     window's resolution
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <GL/gl.h>
#include <stdio.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <math.h>

#include "recompiler/sh4_cpu.h"
#include "hal/dc_hardware.h"
#include "hal/pvr2.h"
#include "platform/platform.h"

/* ------------------------------------------------------------------ */
/* OpenGL beyond 1.1, loaded by hand                                   */
/* ------------------------------------------------------------------ */
typedef char GLchar;
typedef ptrdiff_t GLsizeiptr;
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_ARRAY_BUFFER 0x8892
#define GL_STREAM_DRAW 0x88E0
#define GL_FRAMEBUFFER 0x8D40
#define GL_READ_FRAMEBUFFER 0x8CA8
#define GL_DRAW_FRAMEBUFFER 0x8CA9
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_DEPTH_COMPONENT32F 0x8CAC
#define GL_TEXTURE0 0x84C0
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_MIRRORED_REPEAT 0x8370
#define GL_BGRA 0x80E1
#define GL_TEXTURE_MAX_ANISOTROPY_EXT 0x84FE

#define GLFUNCS \
    X(GLuint, glCreateShader, (GLenum)) \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, glCompileShader, (GLuint)) \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint *)) \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei *, GLchar *)) \
    X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint, GLuint)) \
    X(void, glBindAttribLocation, (GLuint, GLuint, const GLchar *)) \
    X(void, glLinkProgram, (GLuint)) \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, glUseProgram, (GLuint)) \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar *)) \
    X(void, glUniform1i, (GLint, GLint)) \
    X(void, glUniform1f, (GLint, GLfloat)) \
    X(void, glUniform2fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, glUniform3fv, (GLint, GLsizei, const GLfloat *)) \
    X(void, glUniform2f, (GLint, GLfloat, GLfloat)) \
    X(void, glGenBuffers, (GLsizei, GLuint *)) \
    X(void, glBindBuffer, (GLenum, GLuint)) \
    X(void, glBufferData, (GLenum, GLsizeiptr, const void *, GLenum)) \
    X(void, glEnableVertexAttribArray, (GLuint)) \
    X(void, glVertexAttribPointer, (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *)) \
    X(void, glGenFramebuffers, (GLsizei, GLuint *)) \
    X(void, glBindFramebuffer, (GLenum, GLuint)) \
    X(void, glFramebufferTexture2D, (GLenum, GLenum, GLenum, GLuint, GLint)) \
    X(void, glGenRenderbuffers, (GLsizei, GLuint *)) \
    X(void, glBindRenderbuffer, (GLenum, GLuint)) \
    X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(void, glBlitFramebuffer, (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, glActiveTexture, (GLenum)) \
    X(void, glGenerateMipmap, (GLenum))

#define X(ret, name, args) static ret (APIENTRY *name) args;
GLFUNCS
#undef X
static BOOL (APIENTRY *wglSwapIntervalEXT_)(int);

static int load_gl(void) {
    int ok = 1;
#define X(ret, name, args) \
    name = (void *)wglGetProcAddress(#name); \
    if (!name) { printf("[GFX] missing %s\n", #name); ok = 0; }
    GLFUNCS
#undef X
    wglSwapIntervalEXT_ = (void *)wglGetProcAddress("wglSwapIntervalEXT");
    return ok;
}

/* ------------------------------------------------------------------ */
/* Window                                                              */
/* ------------------------------------------------------------------ */
static HWND g_hwnd;
static HDC g_hdc;
static HGLRC g_glrc;
static int g_win_w = 1280, g_win_h = 960;
static bool g_quit, g_hidden, g_fullscreen;
static WINDOWPLACEMENT g_prev_place = { sizeof(WINDOWPLACEMENT) };
static LARGE_INTEGER g_qpf, g_qp0;
static void lat_key(void);
static void lat_read(int port);

/* Real key presses reach the game through a queue, one new key per keyboard
 * read. The game reads the keyboard once a frame and takes the keys in a
 * report in the order they are listed, so two keys pressed inside the same
 * frame used to arrive together and in key-code order: a fast roll such as
 * "th" came out as "ht" and counted as a miss. Queued, each press is seen in
 * its own read, in the order typed, and a key tapped faster than a frame is
 * still seen down once and up once.
 * There is one of these per player: [0] feeds the keyboard on port A, [1] the
 * one on port B when two keyboards are in use. */
typedef struct {
    uint8_t keydown[256];            /* by HID usage code */
    uint8_t mods;
    struct { uint8_t hid, down, mods; } q[256];
    unsigned head, tail;
    uint8_t pres[6], pres_mods; int npres;
} KbState;
static KbState g_kbs[2];
static unsigned g_type_keys;           /* typing keys pressed on keyboard 1 (for the typing log) */
static uint8_t g_type_hist[8];         /* the last eight of them */
#define g_mods (g_kbs[0].mods)
static uint8_t g_extra[6], g_extra_mods; static int g_extra_n;
static void kq_push(KbState *s, int hid, int down) {
    if (s->tail - s->head >= 256) return;
    unsigned k = s->tail++ & 255;
    s->q[k].hid = (uint8_t)hid; s->q[k].down = (uint8_t)down; s->q[k].mods = s->mods;
}
static void kq_reset(void) {
    for (int i = 0; i < 2; i++) { g_kbs[i].head = g_kbs[i].tail = 0; g_kbs[i].npres = 0;
        g_kbs[i].mods = 0; memset(g_kbs[i].keydown, 0, sizeof g_kbs[i].keydown); }
}
/* A key going down or up on one player's keyboard. */
static void key_edge(KbState *s, int hid, int down) {
    if (!hid) return;
    if (down && !s->keydown[hid]) { s->keydown[hid] = 1; lat_key(); kq_push(s, hid, 1);
        if (s == &g_kbs[0] && hid >= 0x04 && hid <= 0x38 && (hid < 0x28 || hid > 0x2B)) g_type_hist[g_type_keys++ & 7] = (uint8_t)hid; }
    else if (!down && s->keydown[hid]) { s->keydown[hid] = 0; kq_push(s, hid, 0); }
}
/* TOTD_KB2 (testing): a second, virtual keyboard on port B for player 2. It has
 * no real keys behind it: TOTD_KEYS2 presses keys on it on a schedule, and
 * TOTD_KB2=mirror gives it every scripted and auto-typed key of keyboard 1,
 * TOTD_KB2=only sends the auto-typist's keys to it instead of keyboard 1,
 * TOTD_KB2=raw sends the auto-typist's words by turns through two made-up
 * physical keyboards, the way two real ones arrive. */
static uint8_t g_extra2[6], g_extra2_mods; static int g_extra2_n;
static void kb_read(MapleKeyboard *kb, int port) {
    if (port != 0 && port != 1) return;
    KbState *s = &g_kbs[port];
    lat_read(port);
    uint8_t added[256] = {0}, removed[256] = {0};
    int downs = 0;
    while (s->head != s->tail) {
        unsigned k = s->head & 255;
        int hid = s->q[k].hid, at = -1;
        for (int i = 0; i < s->npres; i++) if (s->pres[i] == hid) at = i;
        if (s->q[k].down) {
            if (downs || removed[hid]) break;        /* next read */
            if (at < 0 && s->npres < 6) { s->pres[s->npres++] = (uint8_t)hid; added[hid] = 1; downs++; }
        } else {
            if (added[hid]) break;                   /* must be seen down first */
            if (at >= 0) { memmove(s->pres + at, s->pres + at + 1, (size_t)(s->npres - at - 1)); s->npres--; removed[hid] = 1; }
        }
        s->pres_mods = s->q[k].mods;
        s->head++;
    }
    if (s->head == s->tail) s->pres_mods = s->mods;
    const uint8_t *ex = port ? g_extra2 : g_extra; int exn = port ? g_extra2_n : g_extra_n;
    int n = 0;
    memset(kb->keys, 0, sizeof kb->keys);
    for (int i = 0; i < s->npres && n < 6; i++) kb->keys[n++] = s->pres[i];
    for (int i = 0; i < exn && n < 6; i++) kb->keys[n++] = ex[i];
    kb->modifiers = s->pres_mods | (port ? g_extra2_mods : g_extra_mods);
}

/* ---- Two keyboards (two_keyboards = 1 in save\settings.ini): the first keyboard
 * a key is pressed on is player 1's, the second one is player 2's (port B). Any
 * further keyboard, and keys that come from no device (on-screen keyboards,
 * remote desktop), count as player 1's. ---- */
static int g_two_kb = -1;
int totd_two_keyboards(void) {
    if (g_two_kb < 0) {
        g_two_kb = 0;
        if (getenv("TOTD_TWO_KB")) g_two_kb = atoi(getenv("TOTD_TWO_KB")) != 0;
        else { FILE *f = fopen("save/settings.ini", "r"); char line[128]; int v;
            while (f && fgets(line, sizeof line, f)) if (sscanf(line, " two_keyboards = %d", &v) == 1) g_two_kb = v != 0;
            if (f) fclose(f); }
    }
    return g_two_kb;
}
static HANDLE g_kb_dev[2];
static KbState *dev_state(HANDLE dev, int claim) {
    if (!dev) return &g_kbs[0];
    for (int i = 0; i < 2; i++) if (g_kb_dev[i] == dev) return &g_kbs[i];
    if (!claim) return NULL;
    for (int i = 0; i < 2; i++) if (!g_kb_dev[i]) {
        char name[256] = "?"; UINT n = sizeof name;
        g_kb_dev[i] = dev;
        if ((UINT_PTR)dev > 0xFFFF) GetRawInputDeviceInfoA(dev, RIDI_DEVICENAME, name, &n);
        printf("[KB] player %d keyboard: %s\n", i + 1, name);
        return &g_kbs[i];
    }
    return &g_kbs[0];
}

static uint64_t now_us(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (uint64_t)((t.QuadPart - g_qp0.QuadPart) * 1000000 / g_qpf.QuadPart);
}

/* ---- Player settings (save\settings.ini), pause, volume, screenshots ---- */
extern volatile LONG totd_audio_volume, totd_audio_paused;   /* audio_win32.c */
static struct { int fullscreen, volume, muted, pause_on_focus_loss, width, height, two_keyboards, typing_log, antialiasing, game_speed, widescreen; } g_set = { 0, 100, 0, 1, 0, 0, 0, 1, 2, 100, 0 };
static bool g_paused, g_auto_paused, g_want_shot, g_menu, g_menu_dirty, g_menu_test;
static float g_wide, g_wide_test;    /* widescreen factor, defined below */
static bool g_ui;                    /* settings and pause are live (off for hidden test runs; TOTD_TEST_UI=1 forces them on) */
static const char *const SETTINGS_PATH = "save/settings.ini";
static char g_set_profile[32]; static int g_set_profile_set;   /* profile to write to the file (the menu can change it for the next start) */
static char g_set_language[64] = "en";   /* read by src/wordpack.c at startup; kept here so saving does not lose it */

/* profile = name in settings.ini gives that player their own memory card and
 * typing log: save\memcard-name.bin and so on. No profile: the plain names. */
const char *totd_profile(void) {
    static char prof[32]; static int done;
    if (!done) { FILE *f = fopen("save/settings.ini", "r"); char line[128];
        done = 1;
        if (getenv("TOTD_PROFILE")) snprintf(prof, sizeof prof, "%s", getenv("TOTD_PROFILE"));
        else { while (f && fgets(line, sizeof line, f)) { char v[32]; if (sscanf(line, " profile = %31[A-Za-z0-9_-]", v) == 1) strcpy(prof, v); } }
        if (f) fclose(f);
        for (char *c = prof; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') *c = '_'; }
    return prof;
}
const char *totd_save_path(const char *stem, const char *ext) {
    static char buf[4][128]; static int n;
    char *b = buf[n++ & 3];
    if (*totd_profile()) snprintf(b, 128, "save/%s-%s.%s", stem, totd_profile(), ext);
    else snprintf(b, 128, "save/%s.%s", stem, ext);
    return b;
}

static void settings_load(void) {
    FILE *f = fopen(SETTINGS_PATH, "r");
    char line[128];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char key[64]; int v;
        if (sscanf(line, " language = %63[A-Za-z0-9_-]", key) == 1) { snprintf(g_set_language, sizeof g_set_language, "%s", key); continue; }
        if (sscanf(line, " %63[a-z_] = %d", key, &v) != 2) continue;
        if (!strcmp(key, "fullscreen")) g_set.fullscreen = v != 0;
        else if (!strcmp(key, "volume")) g_set.volume = v < 0 ? 0 : v > 100 ? 100 : v;
        else if (!strcmp(key, "muted")) g_set.muted = v != 0;
        else if (!strcmp(key, "pause_on_focus_loss")) g_set.pause_on_focus_loss = v != 0;
        else if (!strcmp(key, "window_width")) g_set.width = v;
        else if (!strcmp(key, "window_height")) g_set.height = v;
        else if (!strcmp(key, "two_keyboards")) g_set.two_keyboards = v != 0;
        else if (!strcmp(key, "typing_log")) g_set.typing_log = v != 0;
        else if (!strcmp(key, "antialiasing")) g_set.antialiasing = v < 1 ? 1 : v > 2 ? 2 : v;
        else if (!strcmp(key, "game_speed")) g_set.game_speed = v < 50 ? 50 : v > 150 ? 150 : v;
        else if (!strcmp(key, "widescreen")) g_set.widescreen = v != 0;
    }
    fclose(f);
}

static void settings_save(void) {
    if (!g_ui) return;
    CreateDirectoryA("save", NULL);
    FILE *f = fopen(SETTINGS_PATH, "w");
    if (!f) return;
    if (!g_fullscreen && g_win_w >= 320 && g_win_h >= 240) { g_set.width = g_win_w; g_set.height = g_win_h; }
    fprintf(f, "# The Typing of the Dead - settings. Written by the game; edit while it is closed.\n"
               "fullscreen = %d            # 1 = start in fullscreen (F11 or Alt+Enter toggles)\n"
               "volume = %d               # 0-100 (Ctrl+Up / Ctrl+Down)\n"
               "muted = %d                 # F10 toggles\n"
               "pause_on_focus_loss = %d   # 1 = pause when another window is in front\n"
               "window_width = %d\n"
               "window_height = %d\n"
               "language = %s             # words to type: en = the disc's own, or the name of a folder in lang\\ (fr)\n"
               "two_keyboards = %d         # 1 = two players: the first keyboard a key is pressed on is player 1's, the second is player 2's\n"
               "typing_log = %d            # 1 = keep save\\typing-log.csv (every word) and save\\typing-sessions.csv (speed and accuracy per session)\n"
               "antialiasing = %d          # 2 = draw at twice the window's size and scale down (smooth edges), 1 = off\n"
               "game_speed = %d          # percent, 50-150: below 100 slows the game down for practice (music keeps its own pace)\n"
               "widescreen = %d            # experimental. 1 = fill a wide window or screen: the 3D view gets wider, menus and full-screen pictures are stretched\n"
               "profile = %s               # a name here gives that player their own save and typing log (save\\memcard-name.bin)\n",
            g_fullscreen ? 1 : 0, g_set.volume, g_set.muted, g_set.pause_on_focus_loss, g_set.width, g_set.height, g_set_language, g_set.two_keyboards, g_set.typing_log,
            g_set.antialiasing, g_set.game_speed, g_set.widescreen, g_set_profile_set ? g_set_profile : totd_profile());
    fclose(f);
}

/* ---- Widescreen (experimental). The game sets its 3D camera through one
 * routine, 0x8C05B114(angle, aspect); tools/instrument.py renames the recompiled
 * entry so this wrapper can change the aspect it is given. g_wide is the factor
 * by which the picture is wider than 4:3 (1 = off). */
static float g_wide = 1.0f;
void func_8C05B114_orig(SH4CPU *cpu);
void func_8C05B114(SH4CPU *cpu) {
    if (g_wide != 1.0f) cpu->fr[4] *= g_wide;
    func_8C05B114_orig(cpu);
}
static float g_wide_test;               /* TOTD_WIDE=1.3333: fixed factor for hidden test runs */
/* The picture's size inside a w x h window: 4:3, or with widescreen on the
 * window's own shape between 4:3 and 21:9. Sets g_wide to match. */
static void view_size(int w, int h, int *vw, int *vh) {
    float a = 4.0f / 3.0f;
    if (g_wide_test > 0) a *= g_wide_test;
    else if (g_set.widescreen && h > 0) { a = (float)w / (float)h; if (a < 4.0f / 3.0f) a = 4.0f / 3.0f; if (a > 64.0f / 27.0f) a = 64.0f / 27.0f; }
    g_wide = a * 0.75f;
    if ((float)w > (float)h * a) { *vh = h; *vw = (int)((float)h * a + 0.5f); }
    else { *vw = w; *vh = (int)((float)w / a + 0.5f); }
}

static void apply_volume(void) {
    InterlockedExchange(&totd_audio_volume, g_set.muted ? 0 : g_set.volume);
}

static void update_title(void) {
    char t[160];
    if (!g_hwnd) return;
    snprintf(t, sizeof t, "The Typing of the Dead%s%s", g_menu ? "  -  settings" : g_paused ? "  -  paused (F9 to resume)" : "",
             g_set.muted ? "  -  muted (F10)" : "");
    if (!g_paused && !g_set.muted && g_set.volume != 100) snprintf(t + strlen(t), sizeof t - strlen(t), "  -  volume %d", g_set.volume);
    SetWindowTextA(g_hwnd, t);
}

static void set_paused(bool on, bool automatic) {
    if (!g_ui || on == g_paused) return;
    g_paused = on;
    g_auto_paused = on && automatic;
    InterlockedExchange(&totd_audio_paused, on ? 1 : 0);
    update_title();
}

/* ---- Settings menu (F1). The game is paused while it is open; the panel is
 * drawn with GDI into a bitmap and copied over the last frame. ---- */
static void toggle_fullscreen(void);
static int g_menu_sel;
enum { MI_LANG, MI_WIDE, MI_AA, MI_SPEED, MI_VOL, MI_MUTE, MI_FULL, MI_FOCUS, MI_TWOKB, MI_LOG, MI_PROFILE, MI_COUNT };
static const char *const g_menu_name[MI_COUNT] = { "Language of the words *", "Widescreen (experimental)", "Smooth edges (anti-aliasing)", "Game speed",
    "Volume", "Sound", "Fullscreen", "Pause when another window is in front", "Two keyboards (two players) *", "Typing log *", "Player profile *" };
/* Names found on disk: word packs in lang\, profiles as save\memcard-NAME.bin. */
static int menu_names(int what, char out[][32], int max) {
    int n = 0; WIN32_FIND_DATAA fd;
    snprintf(out[n++], 32, "%s", what ? "" : "en");
    HANDLE h = FindFirstFileA(what ? "save\\memcard-*.bin" : "lang\\*", &fd);
    if (h == INVALID_HANDLE_VALUE) return n;
    do {
        char nm[32]; int ok = 1;
        if (what) { size_t l = strlen(fd.cFileName); if (l < 13 || l - 12 >= sizeof nm) continue; memcpy(nm, fd.cFileName + 8, l - 12); nm[l - 12] = 0; }
        else { if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.' || strlen(fd.cFileName) >= sizeof nm) continue; strcpy(nm, fd.cFileName); }
        for (char *c = nm; *c; c++) if (!isalnum((unsigned char)*c) && *c != '_' && *c != '-') ok = 0;
        if (ok && n < max) strcpy(out[n++], nm);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return n;
}
static void menu_cycle(int what, char *cur, size_t cap, int dir) {
    char names[24][32]; int n = menu_names(what, names, 24), at = -1;
    for (int i = 0; i < n; i++) if (!strcmp(names[i], cur)) at = i;
    if (at < 0) { if (n < 24) { strncpy(names[n], cur, 31); names[n][31] = 0; at = n++; } else at = 0; }
    snprintf(cur, cap, "%s", names[(at + dir + n) % n]);
}
static void menu_value(int i, char *o, size_t cap) {
    switch (i) {
    case MI_LANG: { static const char *const k[][2] = { { "en", "English (the disc's own)" }, { "fr", "French" }, { "es", "Spanish" }, { "de", "German" },
                        { "it", "Italian" }, { "pt", "Portuguese" }, { "ja", "Japanese (romaji)" } };
        snprintf(o, cap, "%s", g_set_language);
        for (int j = 0; j < 7; j++) if (!strcmp(g_set_language, k[j][0])) snprintf(o, cap, "%s", k[j][1]);
        break; }
    case MI_WIDE: snprintf(o, cap, "%s", g_set.widescreen ? "On" : "Off"); break;
    case MI_AA: snprintf(o, cap, "%s", g_set.antialiasing == 2 ? "On" : "Off"); break;
    case MI_SPEED: snprintf(o, cap, "%d%%", g_set.game_speed); break;
    case MI_VOL: snprintf(o, cap, "%d", g_set.volume); break;
    case MI_MUTE: snprintf(o, cap, "%s", g_set.muted ? "Muted" : "On"); break;
    case MI_FULL: snprintf(o, cap, "%s", g_fullscreen ? "On" : "Off"); break;
    case MI_FOCUS: snprintf(o, cap, "%s", g_set.pause_on_focus_loss ? "On" : "Off"); break;
    case MI_TWOKB: snprintf(o, cap, "%s", g_set.two_keyboards ? "On" : "Off"); break;
    case MI_LOG: snprintf(o, cap, "%s", g_set.typing_log ? "On" : "Off"); break;
    case MI_PROFILE: snprintf(o, cap, "%s", *g_set_profile ? g_set_profile : "(none)"); break;
    default: *o = 0;
    }
}
static void menu_change(int i, int dir) {
    switch (i) {
    case MI_LANG: menu_cycle(0, g_set_language, sizeof g_set_language, dir); break;
    case MI_WIDE: g_set.widescreen = !g_set.widescreen; break;
    case MI_AA: g_set.antialiasing = g_set.antialiasing == 2 ? 1 : 2; break;
    case MI_SPEED: g_set.game_speed += dir * 10; if (g_set.game_speed < 50) g_set.game_speed = 50; if (g_set.game_speed > 150) g_set.game_speed = 150;
        { extern unsigned dcrecomp_vblank_us; dcrecomp_vblank_us = 16000u * 100u / (unsigned)g_set.game_speed; } break;
    case MI_VOL: g_set.volume += dir * 10; if (g_set.volume < 0) g_set.volume = 0; if (g_set.volume > 100) g_set.volume = 100; g_set.muted = 0; apply_volume(); break;
    case MI_MUTE: g_set.muted = !g_set.muted; apply_volume(); break;
    case MI_FULL: toggle_fullscreen(); break;
    case MI_FOCUS: g_set.pause_on_focus_loss = !g_set.pause_on_focus_loss; break;
    case MI_TWOKB: g_set.two_keyboards = !g_set.two_keyboards; break;
    case MI_LOG: g_set.typing_log = !g_set.typing_log; break;
    case MI_PROFILE: menu_cycle(1, g_set_profile, sizeof g_set_profile, dir); g_set_profile_set = 1; break;
    }
}
static void menu_open(bool on) {
    if (!g_ui || on == g_menu) return;
    if (on && !g_set_profile_set) { snprintf(g_set_profile, sizeof g_set_profile, "%s", totd_profile()); g_set_profile_set = 1; }
    g_menu = on; g_menu_dirty = true;
    if (on) set_paused(true, false);
    else { settings_save(); set_paused(false, false); }
    update_title();
}
/* A key while the menu is open. Returns false for keys it does not use. */
static bool menu_key(WPARAM vk) {
    if (vk == VK_UP) g_menu_sel = (g_menu_sel + MI_COUNT - 1) % MI_COUNT;
    else if (vk == VK_DOWN) g_menu_sel = (g_menu_sel + 1) % MI_COUNT;
    else if (vk == VK_LEFT) menu_change(g_menu_sel, -1);
    else if (vk == VK_RIGHT || vk == VK_SPACE) menu_change(g_menu_sel, 1);
    else if (vk == VK_RETURN || vk == VK_ESCAPE || vk == VK_F1) menu_open(false);
    else return false;
    g_menu_dirty = true;
    return true;
}
#define MENU_W 760
#define MENU_H 520
/* Draw the panel; returns its pixels (BGRA, top row first), valid until the next call. */
static const uint32_t *menu_paint(void) {
    static HDC dc; static HBITMAP bmp; static uint32_t *px; static HFONT f_title, f_row, f_small;
    if (!dc) {
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = MENU_W; bi.bmiHeader.biHeight = -MENU_H;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(NULL);
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
        if (!bmp) return NULL;
        SelectObject(dc, bmp);
        f_title = CreateFontA(-30, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        f_row = CreateFontA(-21, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        f_small = CreateFontA(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
        SetBkMode(dc, TRANSPARENT);
    }
    if (!px) return NULL;
    RECT all = { 0, 0, MENU_W, MENU_H };
    HBRUSH bg = CreateSolidBrush(RGB(18, 18, 22)), hi = CreateSolidBrush(RGB(120, 24, 24)), edge = CreateSolidBrush(RGB(150, 150, 150));
    FillRect(dc, &all, bg); FrameRect(dc, &all, edge);
    SelectObject(dc, f_title); SetTextColor(dc, RGB(235, 235, 235));
    RECT r = { 28, 14, MENU_W - 28, 60 };
    DrawTextA(dc, "Settings", -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, f_row);
    for (int i = 0; i < MI_COUNT; i++) {
        char v[64]; menu_value(i, v, sizeof v);
        RECT row = { 16, 70 + i * 34, MENU_W - 16, 70 + i * 34 + 32 };
        if (i == g_menu_sel) FillRect(dc, &row, hi);
        SetTextColor(dc, i == g_menu_sel ? RGB(255, 255, 255) : RGB(205, 205, 205));
        RECT a = { 30, row.top, 470, row.bottom }, b = { 470, row.top, MENU_W - 30, row.bottom };
        DrawTextA(dc, g_menu_name[i], -1, &a, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        if (i == g_menu_sel) { char t[80]; snprintf(t, sizeof t, "<  %s  >", v); DrawTextA(dc, t, -1, &b, DT_RIGHT | DT_SINGLELINE | DT_VCENTER); }
        else DrawTextA(dc, v, -1, &b, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    }
    SelectObject(dc, f_small); SetTextColor(dc, RGB(160, 160, 160));
    RECT f1 = { 30, MENU_H - 62, MENU_W - 30, MENU_H - 38 }, f2 = { 30, MENU_H - 36, MENU_W - 30, MENU_H - 12 };
    DrawTextA(dc, "* takes effect the next time the game starts", -1, &f1, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    DrawTextA(dc, "Up / Down: choose     Left / Right: change     Enter or F1: back to the game", -1, &f2, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    DeleteObject(bg); DeleteObject(hi); DeleteObject(edge);
    GdiFlush();
    return px;
}

/* Virtual key (plus the extended-key flag) to USB HID usage code, which is
 * what a Dreamcast keyboard reports. */
static int vk_to_hid(WPARAM vk, LPARAM lp) {
    int ext = (lp >> 24) & 1;
    if (vk >= 'A' && vk <= 'Z') return 0x04 + (int)(vk - 'A');
    if (vk >= '1' && vk <= '9') return 0x1E + (int)(vk - '1');
    if (vk == '0') return 0x27;
    if (vk >= VK_F1 && vk <= VK_F12) return 0x3A + (int)(vk - VK_F1);
    if (vk >= VK_NUMPAD1 && vk <= VK_NUMPAD9) return 0x59 + (int)(vk - VK_NUMPAD1);
    switch (vk) {
    case VK_RETURN: return ext ? 0x58 : 0x28;
    case VK_ESCAPE: return 0x29;
    case VK_BACK: return 0x2A;
    case VK_TAB: return 0x2B;
    case VK_SPACE: return 0x2C;
    case VK_OEM_MINUS: return 0x2D;
    case VK_OEM_PLUS: return 0x2E;
    case VK_OEM_4: return 0x2F;
    case VK_OEM_6: return 0x30;
    case VK_OEM_5: return 0x31;
    case VK_OEM_1: return 0x33;
    case VK_OEM_7: return 0x34;
    case VK_OEM_3: return 0x35;
    case VK_OEM_COMMA: return 0x36;
    case VK_OEM_PERIOD: return 0x37;
    case VK_OEM_2: return 0x38;
    case VK_CAPITAL: return 0x39;
    case VK_SNAPSHOT: return 0x46;
    case VK_SCROLL: return 0x47;
    case VK_PAUSE: return 0x48;
    case VK_INSERT: return 0x49;
    case VK_HOME: return 0x4A;
    case VK_PRIOR: return 0x4B;
    case VK_DELETE: return 0x4C;
    case VK_END: return 0x4D;
    case VK_NEXT: return 0x4E;
    case VK_RIGHT: return 0x4F;
    case VK_LEFT: return 0x50;
    case VK_DOWN: return 0x51;
    case VK_UP: return 0x52;
    case VK_NUMLOCK: return 0x53;
    case VK_DIVIDE: return 0x54;
    case VK_MULTIPLY: return 0x55;
    case VK_SUBTRACT: return 0x56;
    case VK_ADD: return 0x57;
    case VK_NUMPAD0: return 0x62;
    case VK_DECIMAL: return 0x63;
    }
    return 0;
}

static void toggle_fullscreen(void) {
    DWORD style = (DWORD)GetWindowLongPtr(g_hwnd, GWL_STYLE);
    if (!g_fullscreen) {
        MONITORINFO mi = { sizeof mi };
        if (GetWindowPlacement(g_hwnd, &g_prev_place) &&
            GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongPtr(g_hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(g_hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            g_fullscreen = true;
            ShowCursor(FALSE);
        }
    } else {
        SetWindowLongPtr(g_hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(g_hwnd, &g_prev_place);
        SetWindowPos(g_hwnd, NULL, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        g_fullscreen = false;
        ShowCursor(TRUE);
    }
    settings_save();
}

static void update_mods(void) {
    g_mods = 0;
    if (GetKeyState(VK_LCONTROL) & 0x8000) g_mods |= 0x01;
    if (GetKeyState(VK_LSHIFT) & 0x8000) g_mods |= 0x02;
    if (GetKeyState(VK_LMENU) & 0x8000) g_mods |= 0x04;
    if (GetKeyState(VK_RCONTROL) & 0x8000) g_mods |= 0x10;
    if (GetKeyState(VK_RSHIFT) & 0x8000) g_mods |= 0x20;
    if (GetKeyState(VK_RMENU) & 0x8000) g_mods |= 0x40;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        settings_save();
        g_quit = true;
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_win_w = LOWORD(lp) ? LOWORD(lp) : 1;
            g_win_h = HIWORD(lp) ? HIWORD(lp) : 1;
        }
        return 0;
    case WM_KILLFOCUS:
        kq_reset();
        if (g_set.pause_on_focus_loss) set_paused(true, true);
        return 0;
    case WM_SETFOCUS:
        if (g_auto_paused && !g_menu) set_paused(false, false);
        return 0;
    case WM_SYSKEYDOWN:
        if (wp == VK_RETURN && !(lp & (1 << 30))) { toggle_fullscreen(); return 0; }
        if (wp == VK_F4) { settings_save(); g_quit = true; return 0; }
        /* fall through */
    case WM_KEYDOWN: {
        if (wp == VK_F11 && !(lp & (1 << 30))) { toggle_fullscreen(); return 0; }
        /* Keys the player's side keeps for itself; the game never sees them. */
        if (wp == VK_F1 && !g_menu) { if (!(lp & (1 << 30))) menu_open(true); return 0; }
        if (g_menu) { menu_key(wp); return 0; }
        if (wp == VK_F9) { if (!(lp & (1 << 30))) set_paused(!g_paused, false); return 0; }
        if (wp == VK_F10) { if (!(lp & (1 << 30))) { g_set.muted = !g_set.muted; apply_volume(); update_title(); settings_save(); } return 0; }
        if (wp == VK_F12) { if (!(lp & (1 << 30))) g_want_shot = true; return 0; }
        if ((wp == VK_UP || wp == VK_DOWN) && (GetKeyState(VK_CONTROL) & 0x8000)) {
            g_set.volume += wp == VK_UP ? 10 : -10;
            if (g_set.volume > 100) g_set.volume = 100;
            if (g_set.volume < 0) g_set.volume = 0;
            g_set.muted = 0;
            apply_volume(); update_title(); settings_save();
            return 0;
        }
        if (g_paused) return 0;
        int hid = vk_to_hid(wp, lp);
        update_mods();
        if (g_two_kb > 0) return 0;          /* typing arrives per keyboard, in WM_INPUT */
        key_edge(&g_kbs[0], hid, 1);
        return 0;
    }
    case WM_SYSKEYUP:
    case WM_KEYUP: {
        int hid = vk_to_hid(wp, lp);
        update_mods();
        if (g_two_kb > 0) return 0;
        key_edge(&g_kbs[0], hid, 0);
        return 0;
    }
    case WM_INPUT: {
        RAWINPUT ri; UINT sz = sizeof ri;
        if (g_two_kb <= 0) break;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) break;
        if (ri.header.dwType != RIM_TYPEKEYBOARD) break;
        const RAWKEYBOARD *k = &ri.data.keyboard;
        int vk = k->VKey, down = !(k->Flags & RI_KEY_BREAK), e0 = (k->Flags & RI_KEY_E0) != 0;
        if (vk == 0xFF) break;
        KbState *s = dev_state(ri.header.hDevice, down && !g_paused);
        if (!s) break;
        int bit = vk == VK_SHIFT ? (k->MakeCode == 0x36 ? 0x20 : 0x02)
                : vk == VK_CONTROL ? (e0 ? 0x10 : 0x01) : vk == VK_MENU ? (e0 ? 0x40 : 0x04) : 0;
        if (bit) { if (down) s->mods |= (uint8_t)bit; else s->mods &= (uint8_t)~bit; break; }
        /* Keys the player's side keeps for itself (see WM_KEYDOWN). */
        if (vk >= VK_F9 && vk <= VK_F12) break;
        if (down && (vk == VK_UP || vk == VK_DOWN) && (s->mods & 0x11)) break;
        if (down && (vk == VK_RETURN || vk == VK_F4) && (s->mods & 0x44)) break;
        if (down && g_paused) break;
        key_edge(s, vk_to_hid((WPARAM)vk, e0 ? (LPARAM)1 << 24 : 0), down);
        break;
    }
    case WM_SYSCHAR:
        return 0;   /* no beep on Alt+key */
    }
    return DefWindowProc(h, msg, wp, lp);
}

int platform_init(int width, int height, const char *title) {
    (void)width; (void)height;
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_qp0);
    g_hidden = getenv("TOTD_HIDDEN") != NULL;
    g_ui = !g_hidden || getenv("TOTD_TEST_UI") != NULL;
    if (g_ui) settings_load();
    if (getenv("TOTD_WIDE")) g_wide_test = (float)atof(getenv("TOTD_WIDE"));
    if (getenv("TOTD_MENU_TEST")) {         /* "40,40,39": press those virtual keys in the menu, save build\\menu.bmp, quit */
        bool ui = g_ui; g_ui = false; g_menu = true;
        snprintf(g_set_profile, sizeof g_set_profile, "%s", totd_profile()); g_set_profile_set = 1;
        for (const char *e = getenv("TOTD_MENU_TEST"); *e; ) { char *end; long v = strtol(e, &end, 10); if (end == e) break; if (g_menu) menu_key((WPARAM)v); e = *end ? end + 1 : end; }
        g_menu = true;
        const uint32_t *px = menu_paint(); FILE *f = px ? fopen("build/menu.bmp", "wb") : NULL;
        if (f) { uint8_t hd[54] = { 'B', 'M' }; uint32_t sz = MENU_W * MENU_H * 4, v;
            v = 54 + sz; memcpy(hd + 2, &v, 4); v = 54; memcpy(hd + 10, &v, 4); v = 40; memcpy(hd + 14, &v, 4);
            v = MENU_W; memcpy(hd + 18, &v, 4); v = (uint32_t)-MENU_H; memcpy(hd + 22, &v, 4); hd[26] = 1; hd[28] = 32; memcpy(hd + 34, &sz, 4);
            fwrite(hd, 1, 54, f); fwrite(px, 4, MENU_W * MENU_H, f); fclose(f); }
        printf("[MENU] test: lang=%s wide=%d aa=%d speed=%d vol=%d profile=%s\n", g_set_language, g_set.widescreen, g_set.antialiasing, g_set.game_speed, g_set.volume, g_set_profile);
        fflush(stdout); g_menu = false; g_ui = ui; ExitProcess(0);
    }
    if (getenv("TOTD_SPEED")) g_set.game_speed = atoi(getenv("TOTD_SPEED"));
    if (g_set.game_speed < 25 || g_set.game_speed > 400) g_set.game_speed = 100;
    { extern unsigned dcrecomp_vblank_us; dcrecomp_vblank_us = 16000u * 100u / (unsigned)g_set.game_speed; }
    apply_volume();
    SetProcessDPIAware();

    WNDCLASSA wc = { 0 };
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "TotdWindow";
    RegisterClassA(&wc);

    /* Largest 4:3 window that fits comfortably on the primary monitor. */
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int scale = 1;
    while (640 * (scale + 1) <= sw - 80 && 480 * (scale + 1) <= sh - 120) scale++;
    g_win_w = 640 * scale; g_win_h = 480 * scale;
    if (g_set.width >= 320 && g_set.height >= 240 && g_set.width <= sw && g_set.height <= sh) {
        g_win_w = g_set.width; g_win_h = g_set.height;       /* the size the player left it at */
    }
    RECT r = { 0, 0, g_win_w, g_win_h };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowA("TotdWindow", title, WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                           NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) return -1;
    g_hdc = GetDC(g_hwnd);
    if (totd_two_keyboards()) {
        RAWINPUTDEVICE rid = { 1, 6, 0, g_hwnd };       /* generic desktop, keyboard */
        if (!RegisterRawInputDevices(&rid, 1, sizeof rid)) { printf("[KB] two keyboards: raw input unavailable, using one\n"); g_two_kb = 0; }
    }
    g_set.two_keyboards = g_two_kb > 0;

    PIXELFORMATDESCRIPTOR pfd = { 0 };
    pfd.nSize = sizeof pfd;
    pfd.nVersion = 1;
    pfd.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
    pfd.iPixelType = PFD_TYPE_RGBA;
    pfd.cColorBits = 32;
    pfd.cDepthBits = 24;
    int pf = ChoosePixelFormat(g_hdc, &pfd);
    if (!pf || !SetPixelFormat(g_hdc, pf, &pfd)) return -1;
    g_glrc = wglCreateContext(g_hdc);
    if (!g_glrc || !wglMakeCurrent(g_hdc, g_glrc)) return -1;
    printf("[GFX] OpenGL %s on %s\n", (const char *)glGetString(GL_VERSION),
           (const char *)glGetString(GL_RENDERER));
    if (!load_gl()) return -1;
    if (wglSwapIntervalEXT_) wglSwapIntervalEXT_(0);
    if (!g_hidden) {
        ShowWindow(g_hwnd, SW_SHOW); SetForegroundWindow(g_hwnd);
        if (g_set.fullscreen) toggle_fullscreen();
        update_title();
    }
    return 0;
}

void platform_shutdown(void) {
    if (g_glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(g_glrc); g_glrc = NULL; }
    if (g_hwnd) { ReleaseDC(g_hwnd, g_hdc); DestroyWindow(g_hwnd); g_hwnd = NULL; }
}

/* TOTD_KEYS="ms:hid[:holdms],..." presses keys on a schedule (for testing). */
static struct { uint32_t at, until; int hid; } g_script[64], g_script2[64];
static int g_script2_n;
static int g_script_n = -1;
static void script_load(void) {
    g_script_n = 0;
    const char *e = getenv("TOTD_KEYS");
    while (e && *e && g_script_n < 64) {
        char *end;
        uint32_t at = (uint32_t)strtoul(e, &end, 10);
        int hid = 0; uint32_t hold = 120;
        if (*end == ':') hid = (int)strtol(end + 1, &end, 16);
        if (*end == ':') hold = (uint32_t)strtoul(end + 1, &end, 10);
        g_script[g_script_n].at = at; g_script[g_script_n].until = at + hold;
        g_script[g_script_n].hid = hid & 0xFF; g_script_n++;
        e = (*end == ',') ? end + 1 : end;
        if (end == e && *e != 0 && *e != ',') break;
    }
}

/* ---- Auto-typist (TOTD_AUTOPLAY): reads the words the game is asking for out of
 * its task list and types them, so unattended runs can play through chapters. ---- */
extern uint8_t *sh4_get_ram_ptr(void);
static int g_auto = -1, g_auto_log, g_auto_burst, g_auto_words;
static uint32_t ap_r32(const uint8_t *ram, uint32_t a) { uint32_t v; memcpy(&v, ram + (a & 0xFFFFFF), 4); return v; }
static int ap_isram(uint32_t a) { return (a & 0x1F000000) == 0x0C000000 && (a & 0xFFFFFF) < 0xFFFF00; }
static int ap_key(int c, int *shift) {
    *shift = 0;
    if (c >= 'A' && c <= 'Z') return 0x04 + c - 'A';
    if (c >= 'a' && c <= 'z') return 0x04 + c - 'a';
    if (c >= '1' && c <= '9') return 0x1E + c - '1';
    switch (c) {
    case '0': return 0x27; case ' ': return 0x2C; case '-': return 0x2D; case '=': return 0x2E;
    case ';': return 0x33; case '\'': return 0x34; case ',': return 0x36; case '.': return 0x37; case '/': return 0x38;
    case '!': *shift = 1; return 0x1E; case '@': *shift = 1; return 0x1F; case '#': *shift = 1; return 0x20;
    case '$': *shift = 1; return 0x21; case '%': *shift = 1; return 0x22; case '&': *shift = 1; return 0x24;
    case '*': *shift = 1; return 0x25; case '(': *shift = 1; return 0x26; case ')': *shift = 1; return 0x27;
    case '_': *shift = 1; return 0x2D; case '+': *shift = 1; return 0x2E; case ':': *shift = 1; return 0x33;
    case '"': *shift = 1; return 0x34; case '<': *shift = 1; return 0x36; case '>': *shift = 1; return 0x37;
    case '?': *shift = 1; return 0x38;
    }
    return 0;
}
/* TOTD_LATENCY=1: time from a key going down to the game accepting the letter
 * (a word box's accepted-count byte rising) and to the frame after that being
 * presented. Printed as [LAT] lines; works for real and auto-typed keys. */
static int g_lat = -1, g_lat_state, g_lat_sum;
static uint64_t g_lat_t0, g_lat_acc, g_lat_rd;
static volatile LONGLONG g_lat_post;     /* when the test's key was posted to the window (TOTD_AUTOPLAY_POST) */
static void lat_key(void) {
    if (g_lat < 0) g_lat = getenv("TOTD_LATENCY") ? 1 : 0;
    if (g_lat && g_lat_state <= 1) { LONGLONG p = InterlockedExchange64(&g_lat_post, 0);
        g_lat_t0 = p ? (uint64_t)p : now_us(); g_lat_state = 1; g_lat_rd = 0; }
}
static void lat_read(int port) {         /* the first keyboard read after the key went down */
    if (g_lat > 0 && port == 0 && g_lat_state == 1 && !g_lat_rd) g_lat_rd = now_us();
}
/* TOTD_AUTOPLAY_POST (testing): the auto-typist's letters arrive as real key
 * messages, posted from another thread at a random moment within the frame,
 * the way a person's key presses fall. */
static volatile LONG g_post_vk;
static DWORD WINAPI post_thread(LPVOID arg) {
    (void)arg; unsigned r = 12345;
    for (;;) {
        LONG vk = InterlockedExchange(&g_post_vk, 0);
        if (!vk) { Sleep(1); continue; }
        r = r * 1103515245u + 12345u;
        LARGE_INTEGER a, b; QueryPerformanceCounter(&a);
        LONGLONG wait = (LONGLONG)((r >> 16) % 17000) * g_qpf.QuadPart / 1000000;
        do { QueryPerformanceCounter(&b); } while (b.QuadPart - a.QuadPart < wait);
        InterlockedExchange64(&g_lat_post, (LONGLONG)now_us());
        PostMessage(g_hwnd, WM_KEYDOWN, (WPARAM)vk, 0);
        Sleep(60);
        PostMessage(g_hwnd, WM_KEYUP, (WPARAM)vk, 0);
    }
}
/* TOTD_POKE="ms:addr:value[:size[:until_ms]],..." (addr and value in hex): from
 * that time on, write the value into game memory every frame. Test tool. */
static void poke_poll(void) {
    static struct { uint32_t from, to, addr, val; int size; } pk[16]; static int n = -1;
    if (n < 0) {
        n = 0;
        const char *e = getenv("TOTD_POKE");
        while (e && *e && n < 16) {
            char *end;
            pk[n].from = (uint32_t)strtoul(e, &end, 10); if (*end != ':') break;
            pk[n].addr = (uint32_t)strtoul(end + 1, &end, 16); if (*end != ':') break;
            pk[n].val = (uint32_t)strtoul(end + 1, &end, 16);
            pk[n].size = 1; pk[n].to = 0;
            if (*end == ':') pk[n].size = (int)strtoul(end + 1, &end, 10);
            if (*end == ':') pk[n].to = (uint32_t)strtoul(end + 1, &end, 10);
            n++; e = (*end == ',') ? end + 1 : "";
        }
    }
    { /* TOTD_SPEED_AFTER="ms:percent": change the game speed at that time (test tool). */
      static int at = -1, pct; extern unsigned dcrecomp_vblank_us;
      if (at == -1) { const char *e = getenv("TOTD_SPEED_AFTER"); at = -2; if (e && sscanf(e, "%d:%d", &at, &pct) != 2) at = -2; }
      if (at >= 0 && now_us() / 1000 >= (uint64_t)at && pct >= 10) { dcrecomp_vblank_us = 16000u * 100u / (unsigned)pct; at = -2; } }
    if (!n) return;
    uint32_t ms = (uint32_t)(now_us() / 1000);
    uint8_t *ram = sh4_get_ram_ptr();
    for (int i = 0; i < n; i++)
        if (ms >= pk[i].from && (!pk[i].to || ms < pk[i].to))
            memcpy(ram + (pk[i].addr & 0x00FFFFFF), &pk[i].val, (size_t)(pk[i].size == 4 ? 4 : pk[i].size == 2 ? 2 : 1));
}

static void lat_poll(void) {
    if (g_lat <= 0) return;
    const uint8_t *ram = sh4_get_ram_ptr();
    int sum = 0; uint32_t t = 0x0C5DBA48;
    for (int n = 0; n < 512; n++) {
        t = ap_r32(ram, t + 0x18);
        if (!ap_isram(t) || t == 0x0C5DBA48) break;
        if (ap_r32(ram, t) == 0x0C052E46) sum += ram[(t + 0x95) & 0xFFFFFF];
    }
    if (g_lat_state == 1) {
        uint64_t now = now_us();
        if (sum > g_lat_sum) { g_lat_acc = now; g_lat_state = 2; }
        else if (now - g_lat_t0 > 500000) g_lat_state = 0;
    }
    g_lat_sum = sum;
}
/* Returns the HID code to hold this poll (0 = none); *shift set when Shift is needed. */
static int autoplay(int *shift) {
    static uint32_t cur_task, last_word_ms, last_enter_ms;
    static char cur_text[68];
    static int idx, phase, key, key_shift;
    const uint8_t *ram = sh4_get_ram_ptr();
    uint32_t ms = (uint32_t)(now_us() / 1000);
    *shift = 0;
    static uint32_t key_at, skip_task, skip_at, prog_task, prog_at; static int prog_idx;
    if (phase) {                          /* hold the key 70 ms, then 50 ms with nothing held */
        if (ms - key_at < 70) { *shift = key_shift; return key; }
        if (ms - key_at < 120) return 0;
        phase = 0;
    }
    /* Walk the scheduler's task ring for word boxes: pointer to the word at +0x4C,
     * pointer to what follows it at +0x50, upper-cased copy to type at +0x54. */
    uint32_t found = 0, first = 0; char text[68] = {0}, ftext[68] = {0};
    uint32_t t = 0x0C5DBA48;
    for (int n = 0; n < 512; n++) {
        t = ap_r32(ram, t + 0x18);
        if (!ap_isram(t) || t == 0x0C5DBA48) break;
        uint32_t wp = ap_r32(ram, t + 0x4C), wp2 = ap_r32(ram, t + 0x50);
        if (!ap_isram(wp) || !ap_isram(wp2) || wp2 <= wp || wp2 - wp > 0x44) continue;
        const uint8_t *src = ram + (wp & 0xFFFFFF), *up = ram + ((t + 0x54) & 0xFFFFFF);
        int len = 0, ok = 1;
        for (; len < 64 && up[len]; len++) {
            int a = src[len], b = up[len];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != b || b < 0x20 || b > 0x7E) { ok = 0; break; }
        }
        if (!ok || len == 0 || src[len] != 0) continue;
        if (ap_r32(ram, t + 0x9C) == 9) continue;          /* already shot */
        if (t == skip_task && ms - skip_at < 4000) continue; /* made no progress on it: try the others */
        int typed = ram[(t + 0x95) & 0xFFFFFF];
        if (typed >= len) continue;
        memcpy(text, up, (size_t)len); text[len] = 0;
        if (typed > 0) { found = t; first = t; strcpy(ftext, text); break; }   /* the game is locked on this one */
        if (!first) { first = t; strcpy(ftext, text); }
        if (t == cur_task && !strcmp(text, cur_text)) found = t;
    }
    if (found && (found != cur_task || strcmp(ftext, cur_text)) && first == found) found = 0;
    if (!found && first) {                /* previous word is gone: start the next one */
        found = first; cur_task = first; strcpy(cur_text, ftext); idx = 0; g_auto_words++;
        if (g_auto_log) printf("[AUTO] %u ms: word \"%s\" (task %08X)\n", ms, cur_text, cur_task);
        /* TOTD_AUTOPLAY_BURST: type the whole word at once through the real-key
         * queue, keys overlapping, as a very fast typist would (tests the queue). */
        { static int burst = -1; if (burst < 0) burst = getenv("TOTD_AUTOPLAY_BURST") ? 1 : 0;
          g_auto_burst = burst;
          if (burst) { int prev = 0, sh = 0; uint8_t keep = g_mods;
              for (const char *c = cur_text; *c; c++) { int k = ap_key(*c, &sh); if (!k) continue;
                  g_mods = sh ? 0x02 : 0;
                  if (k == prev) { kq_push(&g_kbs[0], prev, 0); kq_push(&g_kbs[0], k, 1); }
                  else { kq_push(&g_kbs[0], k, 1); if (prev) kq_push(&g_kbs[0], prev, 0); }
                  prev = k; }
              if (prev) kq_push(&g_kbs[0], prev, 0);
              g_mods = keep; } }
    }
    if (found) {
        last_word_ms = ms;
        idx = ram[(cur_task + 0x95) & 0xFFFFFF];           /* letters the game has accepted */
        /* A box that takes no letters for 1.5 s is not the live one (the game leaves
         * finished boxes in the ring now and then): set it aside for a while. */
        /* A count that falls from one short of the end to zero is a finished
         * word whose box is still fading: leave it be. */
        if (prog_task == cur_task && idx == 0 && strlen(cur_text) > 1 && prog_idx == (int)strlen(cur_text) - 1) {
            skip_task = cur_task; skip_at = ms; prog_task = 0; cur_task = 0; return 0; }
        if (prog_task != cur_task || prog_idx != idx) { prog_task = cur_task; prog_idx = idx; prog_at = ms; }
        else if (ms - prog_at > 1500) { skip_task = cur_task; skip_at = ms; prog_task = 0; cur_task = 0;
            if (g_auto_log) printf("[AUTO] %u ms: no progress on \"%s\", setting it aside\n", ms, cur_text);
            return 0; }
        if (idx >= (int)strlen(cur_text)) return 0;
        if (g_auto_burst) return 0;                        /* already queued */
        key = ap_key(cur_text[idx], &key_shift);
        if (g_auto_log > 1) {
            printf("[AUTO] key '%c' idx %d:", cur_text[idx], idx);
            for (int i = 0x94; i < 0xD0; i += 4) printf(" %08X", ap_r32(ram, cur_task + i));
            printf("\n");
        }
        if (!key) return 0;
        { static int post = -1;
          if (post < 0) { post = getenv("TOTD_AUTOPLAY_POST") ? 1 : 0; if (post) CreateThread(NULL, 0, post_thread, NULL, 0, NULL); }
          int c = cur_text[idx];
          if (post && !key_shift && ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ' ')) {
              InterlockedExchange(&g_post_vk, c);          /* VK codes of letters, digits and space are their ASCII */
              phase = 1; key_at = ms; return 0; } }
        phase = 1; key_at = ms; lat_key();
        *shift = key_shift;
        return key;
    }
    cur_task = 0;
    /* Nothing to type: tap Enter now and then to get through menus and cutscenes. */
    if (ms - last_word_ms > 2500 && ms - last_enter_ms > 1500) {
        /* Idle keys, cycled: get through menus, name entry and its yes/no box.
         * TOTD_AUTOPLAY_IDLE=28,04,1C,... (HID codes in hex) replaces the cycle. */
        static unsigned taps; static uint8_t cyc[32]; static int ncyc;
        if (!ncyc) {
            const char *e = getenv("TOTD_AUTOPLAY_IDLE");
            if (!e) e = getenv("TOTD_AUTOPLAY_LEFT") ? "50,28" : "52,28";   /* Up then Enter: from any point this gets past name entry's yes/no box */
            while (*e && ncyc < 32) { char *end; unsigned long v = strtoul(e, &end, 16);
                if (end == e) break; cyc[ncyc++] = (uint8_t)v; e = (*end == ',') ? end + 1 : end; }
            if (!ncyc) cyc[ncyc++] = 0x28;
        }
        last_enter_ms = ms; key = cyc[taps++ % ncyc];
        /* Before the first word, and long after the last one, this is the title
         * menu, where anything but Enter wanders off into other screens. */
        if (!last_word_ms || ms - last_word_ms > 120000) {
            /* TOTD_AUTOPLAY_PRE=4F,4F,28: keys cycled there instead, to pick a chapter. */
            static uint8_t pre[32]; static int npre = -1; static unsigned pt;
            if (npre < 0) { npre = 0; const char *e = getenv("TOTD_AUTOPLAY_PRE");
                while (e && *e && npre < 32) { char *end; unsigned long v = strtoul(e, &end, 16);
                    if (end == e) break; pre[npre++] = (uint8_t)v; e = (*end == ',') ? end + 1 : end; } }
            key = (npre && !last_word_ms) ? pre[pt++ % npre] : 0x28;
            if (key != 0x28) last_enter_ms = ms - 1100;      /* arrows follow each other quickly */
        }
        key_shift = 0; phase = 1; key_at = ms;
        return key;
    }
    return 0;
}

/* ---- Typing log (typing_log = 1): what the player typed and how fast, read off
 * the game's word boxes. save\typing-log.csv gets a line per finished word,
 * save\typing-sessions.csv a line per session when the game is closed.
 * Player 1 only. ---- */
typedef struct { uint32_t task, t_seen, t_first; char text[68]; int len, typed, done; unsigned poll, keys_at; } StatWord;
static StatWord g_sw[24];
static struct { int on; FILE *f; unsigned poll, words, chars, keys, unfinished, last_keys; uint64_t active_us, last_us;
                uint32_t slow_ms; char slow[68]; SYSTEMTIME start; } g_st = { -1 };
static void stats_csv_word(FILE *f, const char *w) {      /* quoted, quotes doubled */
    fputc('"', f); for (; *w; w++) { if (*w == '"') fputc('"', f); fputc(*w, f); } fputc('"', f);
}
static void stats_done(StatWord *e, uint32_t ms) {
    int len = e->len;
    uint32_t react = e->t_first - e->t_seen, took = ms - e->t_first;
    e->done = 1; g_st.words++;
    if (ms - e->t_seen > g_st.slow_ms) { g_st.slow_ms = ms - e->t_seen; strcpy(g_st.slow, e->text); }
    if (!g_st.f) {
        CreateDirectoryA("save", NULL);
        g_st.f = fopen(totd_save_path("typing-log", "csv"), "a");
        if (g_st.f && ftell(g_st.f) == 0 && (fseek(g_st.f, 0, SEEK_END), ftell(g_st.f) == 0))
            fprintf(g_st.f, "date,time,word,letters,reaction_ms,typing_ms,wpm\n");
    }
    if (g_st.f) {
        SYSTEMTIME st; GetLocalTime(&st);
        fprintf(g_st.f, "%04d-%02d-%02d,%02d:%02d:%02d,", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        stats_csv_word(g_st.f, e->text);
        fprintf(g_st.f, ",%d,%u,%u,", len, react, took);
        if (len > 1 && took > 0) fprintf(g_st.f, "%.0f", (len - 1) / 5.0 * 60000.0 / took);
        fputc('\n', g_st.f); fflush(g_st.f);
    }
}
static void stats_poll(void) {
    if (g_st.on < 0) { g_st.on = g_set.typing_log && !getenv("TOTD_NO_TYPING_LOG"); GetLocalTime(&g_st.start); }
    if (!g_st.on) return;
    const uint8_t *ram = sh4_get_ram_ptr();
    uint64_t us = now_us(); uint32_t ms = (uint32_t)(us / 1000);
    int open = 0;
    g_st.poll++;
    uint32_t t = 0x0C5DBA48;
    for (int n = 0; n < 512; n++) {
        t = ap_r32(ram, t + 0x18);
        if (!ap_isram(t) || t == 0x0C5DBA48) break;
        uint32_t wp = ap_r32(ram, t + 0x4C), wp2 = ap_r32(ram, t + 0x50);
        if (!ap_isram(wp) || !ap_isram(wp2) || wp2 <= wp || wp2 - wp > 0x44) continue;
        const uint8_t *src = ram + (wp & 0xFFFFFF), *up = ram + ((t + 0x54) & 0xFFFFFF);
        int len = 0, ok = 1;
        for (; len < 64 && up[len]; len++) {
            int a = src[len], b = up[len];
            if (a >= 'a' && a <= 'z') a -= 32;
            if (a != b || b < 0x20 || b > 0x7E) { ok = 0; break; }
        }
        if (!ok || len == 0 || src[len] != 0) continue;
        int typed = ram[(t + 0x95) & 0xFFFFFF];
        if (typed > len) typed = len;
        StatWord *e = NULL, *spare = NULL;
        for (int i = 0; i < 24; i++) {
            if (g_sw[i].task == t && g_sw[i].len == len && !memcmp(g_sw[i].text, src, (size_t)len)) { e = &g_sw[i]; break; }
            if (!g_sw[i].task && !spare) spare = &g_sw[i];
        }
        if (!e) {
            if (!spare) continue;
            e = spare; memset(e, 0, sizeof *e);
            e->task = t; e->len = len; memcpy(e->text, src, (size_t)len); e->t_seen = ms;
            e->typed = typed; if (typed) e->t_first = ms;
            e->keys_at = g_type_keys;
        }
        e->poll = g_st.poll;
        if (e->done) continue;
        /* The game never shows a word's count at its full length: on the last
         * letter the count goes back to zero and the box lingers a second or so
         * before it is taken away. So a count that falls from one short of the
         * end to zero is a finished word. A one-letter word has no count to
         * watch; it is finished when its key is pressed. */
        if (len > 1 && e->typed == len - 1 && typed == 0) { g_st.chars++; e->typed = len; stats_done(e, ms); continue; }
        if (len == 1) {
            int sh, want = ap_key(e->text[0], &sh);
            unsigned nk = g_type_keys - e->keys_at; if (nk > 8) nk = 8;
            for (unsigned k = 1; k <= nk && !e->done; k++)
                if (want && g_type_hist[(g_type_keys - k) & 7] == want) { e->t_first = ms; g_st.chars++; e->typed = 1; stats_done(e, ms); }
            if (e->done) continue;
        }
        if (typed > e->typed) {
            if (!e->typed) e->t_first = ms;
            g_st.chars += (unsigned)(typed - e->typed);
            e->typed = typed; e->keys_at = g_type_keys;
        }
        if (!e->done && e->typed >= len) stats_done(e, ms);
        if (!e->done) open = 1;
    }
    for (int i = 0; i < 24; i++) if (g_sw[i].task && g_sw[i].poll != g_st.poll) {
        /* The game takes a word's box away on its last letter, so the count never
         * gets there: a box that goes with one letter left, after a press of that
         * letter's key, was finished. */
        StatWord *e = &g_sw[i];
        if (!e->done && e->typed == e->len - 1) {
            int sh, want = ap_key(e->text[e->len - 1], &sh);
            unsigned n = g_type_keys - e->keys_at; if (n > 8) n = 8;
            for (unsigned k = 1; k <= n && !e->done; k++)
                if (want && g_type_hist[(g_type_keys - k) & 7] == want) {
                    if (!e->typed) e->t_first = ms;
                    e->typed = e->len; g_st.chars++; stats_done(e, ms);
                }
        }
        if (!e->done && e->typed > 0) g_st.unfinished++;
        g_sw[i].task = 0;
    }
    /* Time and key presses count while there is something to type. */
    if (open && g_st.last_us) {
        uint64_t dt = us - g_st.last_us;
        g_st.active_us += dt > 100000 ? 100000 : dt;
        g_st.keys += g_type_keys - g_st.last_keys;
    }
    g_st.last_us = open ? us : 0; g_st.last_keys = g_type_keys;
}
static void stats_close(void) {
    if (g_st.on <= 0 || !g_st.words) return;
    double min = (double)g_st.active_us / 60e6;
    unsigned keys = g_st.keys < g_st.chars ? g_st.chars : g_st.keys;
    double acc = keys ? 100.0 * g_st.chars / keys : 0, wpm = min > 0 ? g_st.chars / 5.0 / min : 0;
    printf("[STATS] %u words, %u letters, %u keys, accuracy %.1f%%, %.1f wpm over %.1f min of typing, %u words left unfinished\n",
           g_st.words, g_st.chars, keys, acc, wpm, min, g_st.unfinished);
    FILE *f = fopen(totd_save_path("typing-sessions", "csv"), "a");
    if (!f) return;
    if (ftell(f) == 0 && (fseek(f, 0, SEEK_END), ftell(f) == 0))
        fprintf(f, "date,time,typing_minutes,words,letters,keys,accuracy_pct,wpm,unfinished_words,slowest_word,slowest_ms\n");
    fprintf(f, "%04d-%02d-%02d,%02d:%02d:%02d,%.2f,%u,%u,%u,%.1f,%.1f,%u,", g_st.start.wYear, g_st.start.wMonth, g_st.start.wDay,
            g_st.start.wHour, g_st.start.wMinute, g_st.start.wSecond, min, g_st.words, g_st.chars, keys, acc, wpm, g_st.unfinished);
    stats_csv_word(f, g_st.slow);
    fprintf(f, ",%u\n", g_st.slow_ms);
    fclose(f);
    if (g_st.f) fclose(g_st.f);
    g_st.words = 0;
}

bool platform_poll_events(DCHardware *hw) {
    MSG msg;
    while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) g_quit = true;
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
    { static long at = -1;                  /* TOTD_MENU_AT=ms (testing): open the menu then, save the window to build\menu_window.ppm, close it */
      if (at == -1) at = getenv("TOTD_MENU_AT") ? atol(getenv("TOTD_MENU_AT")) : 0;
      if (at > 0 && now_us() / 1000 >= (uint64_t)at) { at = 0; g_menu_sel = 3; menu_open(true); g_menu_test = true; } }
    if (g_paused && !g_quit) {
        /* Hold the whole machine here: no game code runs, and the time spent is
         * taken out of the clock everything else is paced by. */
        LARGE_INTEGER p0, p1;
        QueryPerformanceCounter(&p0);
        while (g_paused && !g_quit) {
            if (g_menu_dirty) { g_menu_dirty = false; platform_swap_buffers(); }
            MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT);
            while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) g_quit = true;
                TranslateMessage(&msg);
                DispatchMessage(&msg);
            }
        }
        QueryPerformanceCounter(&p1);
        g_qp0.QuadPart += p1.QuadPart - p0.QuadPart;
    }
    { static long quit_ms = -1; if (quit_ms < 0) quit_ms = getenv("TOTD_QUIT_MS") ? atol(getenv("TOTD_QUIT_MS")) : 0;   /* testing: close after this long */
      if (quit_ms && now_us() / 1000 >= (uint64_t)quit_ms) g_quit = true; }
    if (g_quit) { stats_close(); fflush(stdout); ExitProcess(0); }

    if (g_script_n < 0) script_load();
    uint32_t ms = (uint32_t)(now_us() / 1000);
    uint8_t held[256];                    /* scripted and auto-typed keys; real ones go through the queue */
    memset(held, 0, sizeof held);
    for (int i = 0; i < g_script_n; i++)
        if (ms >= g_script[i].at && ms < g_script[i].until) held[g_script[i].hid] = 1;

    uint8_t auto_mods = 0, held2[256], mods2 = 0;
    static int kb2 = -1;                  /* 0 none, 1 present, 2 mirror, 3 only */
    if (kb2 < 0) { const char *e = getenv("TOTD_KB2");
        kb2 = !e ? 0 : !strcmp(e, "mirror") ? 2 : !strcmp(e, "only") ? 3 : !strcmp(e, "raw") ? 4 : 1;
        e = getenv("TOTD_KEYS2");
        while (e && *e && g_script2_n < 64) { char *end;
            uint32_t at = (uint32_t)strtoul(e, &end, 10); int hid = 0; uint32_t hold = 120;
            if (end == e) break;
            if (*end == ':') hid = (int)strtol(end + 1, &end, 16);
            if (*end == ':') hold = (uint32_t)strtoul(end + 1, &end, 10);
            g_script2[g_script2_n].at = at; g_script2[g_script2_n].until = at + hold;
            g_script2[g_script2_n].hid = hid & 0xFF; g_script2_n++;
            if (*end != ',') break; e = end + 1; } }
    memset(held2, 0, sizeof held2);
    for (int i = 0; i < g_script2_n; i++)
        if (ms >= g_script2[i].at && ms < g_script2[i].until) held2[g_script2[i].hid] = 1;
    if (kb2 == 2) for (int i = 4; i < 256; i++) if (held[i]) held2[i] = 1;
    if (g_auto < 0) { const char *e = getenv("TOTD_AUTOPLAY"); g_auto = e ? 1 : 0; g_auto_log = e ? atoi(e) : 0; }
    if (g_auto) { int sh; int k = autoplay(&sh);
        if (kb2 == 4) {                   /* by turns, word by word, through two made-up devices */
            static int last; static KbState *ls;
            if (k != last) {
                if (last && ls) key_edge(ls, last, 0);
                ls = k ? dev_state((HANDLE)(UINT_PTR)(1 + (g_auto_words & 1)), 1) : NULL;
                if (ls) { ls->mods = sh ? 0x02 : 0; key_edge(ls, k, 1); }
                last = k;
            }
        }
        else if (kb2 == 3) { if (k) held2[k] = 1; if (sh) mods2 = 0x02; }
        else { if (k) held[k] = 1; if (sh) auto_mods = 0x02;
               if (kb2 == 2) { if (k) held2[k] = 1; if (sh) mods2 = 0x02; } } }
    g_extra2_n = 0;
    for (int i = 4; i < 256 && g_extra2_n < 6; i++)
        if (held2[i]) g_extra2[g_extra2_n++] = (uint8_t)i;
    g_extra2_mods = mods2;

    lat_poll();
    poke_poll();
    stats_poll();
    g_extra_n = 0;
    for (int i = 4; i < 256 && g_extra_n < 6; i++)
        if (held[i]) g_extra[g_extra_n++] = (uint8_t)i;
    g_extra_mods = auto_mods;
    dcrecomp_maple_kb_hook = kb_read;
    (void)hw;
    return true;
}

void platform_set_title(const char *title) { if (g_hwnd) SetWindowTextA(g_hwnd, title); }
uint64_t platform_get_ticks_ms(void) { return now_us() / 1000; }
uint64_t platform_get_ticks_us(void) { return now_us(); }
void platform_sleep_ms(uint32_t ms) { Sleep(ms); }

/* ------------------------------------------------------------------ */
/* Tile accelerator stream -> triangles                                */
/* ------------------------------------------------------------------ */
typedef struct {
    float x, y, z, u, v;
    uint8_t base[4];    /* r g b a */
    uint8_t offs[4];
} Vtx;

typedef struct {
    uint32_t pcw, isp, tsp, tcw;
    int first, count;   /* vertex range (triangle list) */
    float zmax;
} Poly;

#define MAX_VTX 600000
#define MAX_POLY 60000
static Vtx *g_vtx;
static int g_nvtx;
static Poly *g_polys[PVR2_NUM_LISTS];
static int g_npoly[PVR2_NUM_LISTS];

static unsigned g_frame_no, g_modvol_hdrs;
static struct {
    int list;               /* list being filled, -1 between lists */
    int mode;               /* 0 none, 1 polygon, 2 sprite, 3 modifier volume */
    uint32_t pcw, isp, tsp, tcw;
    float face[4], face_offs[4];        /* a r g b */
    uint32_t sprite_base, sprite_offs;
    int need;               /* 1: second half of a header, 2: second half of a vertex */
    uint32_t pend[16];
    Vtx strip[2];
    int strip_n;
    Poly *cur;
} ta;

static float f32(uint32_t w) { float f; memcpy(&f, &w, 4); return f; }
static uint8_t f2b(float f) { return (uint8_t)(f <= 0 ? 0 : f >= 1 ? 255 : (int)(f * 255.0f + 0.5f)); }
static void unpack_argb(uint32_t c, uint8_t *o) {
    o[0] = (uint8_t)(c >> 16); o[1] = (uint8_t)(c >> 8); o[2] = (uint8_t)c; o[3] = (uint8_t)(c >> 24);
}
static void float_argb(const uint32_t *w, uint8_t *o) {
    o[3] = f2b(f32(w[0])); o[0] = f2b(f32(w[1])); o[1] = f2b(f32(w[2])); o[2] = f2b(f32(w[3]));
}
static void intensity(const float *face, float i, uint8_t *o) {
    o[0] = f2b(face[1] * i); o[1] = f2b(face[2] * i); o[2] = f2b(face[3] * i); o[3] = f2b(face[0]);
}
static float uv16(uint32_t half) { return f32(half << 16); }

static Poly *begin_poly(void) {
    int l = ta.list;
    if (l < 0 || l >= PVR2_NUM_LISTS || g_npoly[l] >= MAX_POLY) return NULL;
    Poly *p = &g_polys[l][g_npoly[l]++];
    p->pcw = ta.pcw; p->isp = ta.isp; p->tsp = ta.tsp; p->tcw = ta.tcw;
    p->first = g_nvtx; p->count = 0; p->zmax = 0;
    return p;
}

static void emit_tri(const Vtx *a, const Vtx *b, const Vtx *c) {
    if (!ta.cur || g_nvtx + 3 > MAX_VTX) return;
    /* Back-face culling (ISP word bits 28-27): 2 drops triangles whose screen
     * area is negative, 3 those whose area is positive. One-sided geometry
     * depends on it: a door the camera has walked through, or the dark hull
     * around a tunnel, must not be drawn from behind. Sprites are never culled. */
    { static int mode = -1;               /* TOTD_CULL=0 off, 2 inverted (debug) */
      if (mode < 0) { const char *e = getenv("TOTD_CULL"); mode = e ? atoi(e) : 1; }
      int cull = (ta.isp >> 27) & 3;
      if (mode && cull >= 2 && ta.mode != 2) {
          float area = (b->x - a->x) * (c->y - a->y) - (c->x - a->x) * (b->y - a->y);
          if (mode == 2) area = -area;
          if (cull == 2 ? area < 0 : area > 0) return;
      } }
    Vtx *o = &g_vtx[g_nvtx];
    o[0] = *a; o[1] = *b; o[2] = *c;
    if (!(ta.pcw & 2)) {            /* flat shading: the last vertex colours the triangle */
        memcpy(o[0].base, c->base, 8);
        memcpy(o[1].base, c->base, 8);
    }
    g_nvtx += 3;
    ta.cur->count += 3;
    for (int i = 0; i < 3; i++) if (o[i].z > ta.cur->zmax) ta.cur->zmax = o[i].z;
}

static void strip_vertex(const Vtx *v, int end) {
    if (ta.strip_n >= 2) {
        if (ta.strip_n & 1) emit_tri(&ta.strip[1], &ta.strip[0], v);
        else emit_tri(&ta.strip[0], &ta.strip[1], v);
    }
    ta.strip[0] = ta.strip[1];
    ta.strip[1] = *v;
    ta.strip_n++;
    if (end) ta.strip_n = 0;
}

static int poly_header_words(uint32_t pcw) {
    int col = (pcw >> 4) & 3, vol = (pcw >> 6) & 1, tex = (pcw >> 3) & 1, off = (pcw >> 2) & 1;
    if (!vol) return (col == 2 && tex && off) ? 16 : 8;
    return (col == 2) ? 16 : 8;
}

static int vertex_words(void) {
    if (ta.mode == 2 || ta.mode == 3) return 16;
    uint32_t pcw = ta.pcw;
    int col = (pcw >> 4) & 3, vol = (pcw >> 6) & 1, tex = (pcw >> 3) & 1;
    if (tex && (col == 1 || vol)) return 16;
    return 8;
}

static void header(const uint32_t *w, int words) {
    ta.pcw = w[0]; ta.isp = w[1]; ta.tsp = w[2]; ta.tcw = w[3];
    ta.strip_n = 0;
    int col = (ta.pcw >> 4) & 3;
    if (ta.mode == 2) {
        ta.sprite_base = w[4]; ta.sprite_offs = w[5];
    } else if (ta.mode == 1 && col == 2) {
        if (words == 16) {
            for (int i = 0; i < 4; i++) { ta.face[i] = f32(w[8 + i]); ta.face_offs[i] = f32(w[12 + i]); }
        } else if (!((ta.pcw >> 6) & 1)) {
            for (int i = 0; i < 4; i++) ta.face[i] = f32(w[4 + i]);
        }
    }
    if (ta.mode == 3) g_modvol_hdrs++;
    ta.cur = (ta.mode == 3) ? NULL : begin_poly();
}

static void vertex(const uint32_t *w) {
    if (ta.mode == 3 || ta.mode == 0) return;
    Vtx v;
    memset(&v, 0, sizeof v);
    if (ta.mode == 2) {
        /* Sprite: A, B, C with positions, D with x/y only; uv for A, B, C. */
        Vtx q[4];
        memset(q, 0, sizeof q);
        for (int i = 0; i < 3; i++) {
            q[i].x = f32(w[1 + i * 3]); q[i].y = f32(w[2 + i * 3]); q[i].z = f32(w[3 + i * 3]);
            q[i].u = uv16(w[13 + i] >> 16); q[i].v = uv16(w[13 + i] & 0xFFFF);
        }
        q[3].x = f32(w[10]); q[3].y = f32(w[11]);
        q[3].z = q[0].z + q[2].z - q[1].z;
        q[3].u = q[0].u + q[2].u - q[1].u;
        q[3].v = q[0].v + q[2].v - q[1].v;
        for (int i = 0; i < 4; i++) { unpack_argb(ta.sprite_base, q[i].base); unpack_argb(ta.sprite_offs, q[i].offs); }
        uint32_t keep = ta.pcw; ta.pcw |= 2;
        emit_tri(&q[0], &q[1], &q[2]);
        emit_tri(&q[0], &q[2], &q[3]);
        ta.pcw = keep;
        return;
    }
    uint32_t pcw = ta.pcw;
    int col = (pcw >> 4) & 3, tex = (pcw >> 3) & 1, u16 = pcw & 1;
    v.x = f32(w[1]); v.y = f32(w[2]); v.z = f32(w[3]);
    v.base[0] = v.base[1] = v.base[2] = v.base[3] = 255;
    if (!tex) {
        if (col == 0) unpack_argb(w[6], v.base);
        else if (col == 1) float_argb(&w[4], v.base);
        else intensity(ta.face, f32(w[6]), v.base);
    } else {
        if (u16) { v.u = uv16(w[4] >> 16); v.v = uv16(w[4] & 0xFFFF); }
        else { v.u = f32(w[4]); v.v = f32(w[5]); }
        if (col == 0) { unpack_argb(w[6], v.base); unpack_argb(w[7], v.offs); }
        else if (col == 1) { float_argb(&w[8], v.base); float_argb(&w[12], v.offs); }
        else { intensity(ta.face, f32(w[6]), v.base); intensity(ta.face_offs, f32(w[7]), v.offs); }
    }
    strip_vertex(&v, (w[0] >> 28) & 1);
}

void sh4_dump_native_stack(const char *tag);
static void ta_packet(const uint32_t *data) {
    { static int once = -1; static uint32_t want_w0; const char *e;
      if (once < 0) { e = getenv("TOTD_TASTACK"); once = e ? 0 : 1; if (e) want_w0 = (uint32_t)strtoul(e, NULL, 16); }
      if (!once && data[0] == want_w0) { once = 1; extern uint32_t dcrecomp_ta_src_addr; printf("[TASRC] %08X\n", dcrecomp_ta_src_addr); sh4_dump_native_stack("ta"); } }
    { static int want = -2, n;
      if (want == -2) { const char *e = getenv("TOTD_TADUMP"); want = e ? atoi(e) : -1; }
      if ((int)g_frame_no == want && n < 6000) { n++;
          printf("[TA] %08X %08X %08X %08X %08X %08X %08X %08X (list %d mode %d need %d)\n", data[0], data[1], data[2],
                 data[3], data[4], data[5], data[6], data[7], ta.list, ta.mode, ta.need); } }
    if (ta.need) {
        memcpy(ta.pend + 8, data, 32);
        int what = ta.need;
        ta.need = 0;
        if (what == 1) header(ta.pend, 16); else vertex(ta.pend);
        return;
    }
    int para = (data[0] >> 29) & 7;
    switch (para) {
    case TA_PARAM_END_OF_LIST:
        ta.list = -1; ta.mode = 0; ta.cur = NULL; ta.strip_n = 0;
        break;
    case TA_PARAM_POLYGON:
    case TA_PARAM_SPRITE: {
        if (ta.list < 0) ta.list = (data[0] >> 24) & 7;
        if (ta.list == PVR2_LIST_OPAQUE_MOD || ta.list == PVR2_LIST_TRANS_MOD) ta.mode = 3;
        else ta.mode = (para == TA_PARAM_SPRITE) ? 2 : 1;
        int words = (ta.mode == 1) ? poly_header_words(data[0]) : 8;
        if (words == 16) { memcpy(ta.pend, data, 32); ta.need = 1; }
        else header(data, 8);
        break;
    }
    case TA_PARAM_VERTEX:
        if (vertex_words() == 16) { memcpy(ta.pend, data, 32); ta.need = 2; }
        else vertex(data);
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------ */
/* Textures                                                            */
/* ------------------------------------------------------------------ */
#define VRAM_MASK 0x7FFFFF
static const uint32_t *g_regs;      /* Holly register file */
static DCHardware *g_hw;
#define REG(addr) (g_regs[((addr) - 0x005F6800) / 4])

typedef struct {
    uint64_t key;
    uint64_t hash;
    GLuint tex;
    int w, h;
    unsigned checked_frame;
    int used;
} TexEntry;
#define TEX_SLOTS 4096
static unsigned g_frame;
static TexEntry g_tex[TEX_SLOTS];
static int g_tex_count;
static unsigned tex_slot(uint64_t key) { return (unsigned)((key * 0x9E3779B97F4A7C15ull) >> 52); }
/* The table never used to forget a texture, so after about twenty minutes of
 * play every slot was taken and each texture the game loaded after that drew
 * as nothing: the scenery of later chapters went black. When the table is
 * three quarters full, drop what has not been drawn for ten seconds. */
static void tex_purge(void) {
    static TexEntry keep[TEX_SLOTS];
    int before = g_tex_count, age = 600;
    for (;;) {
        memset(keep, 0, sizeof keep); g_tex_count = 0;
        for (int i = 0; i < TEX_SLOTS; i++) {
            TexEntry *c = &g_tex[i];
            if (!c->used) continue;
            if ((int)(g_frame - c->checked_frame) > age) { glDeleteTextures(1, &c->tex); c->used = 0; continue; }
            unsigned slot = tex_slot(c->key);
            while (keep[slot & (TEX_SLOTS - 1)].used) slot++;
            keep[slot & (TEX_SLOTS - 1)] = *c; g_tex_count++;
        }
        memcpy(g_tex, keep, sizeof keep);
        if (g_tex_count <= TEX_SLOTS / 2 || age <= 1) break;
        age /= 4;                                  /* still crowded: be less patient */
    }
    if (getenv("TOTD_TEXLOG")) printf("[TEX] cache purge at frame %d: %d -> %d textures\n", (int)g_frame, before, g_tex_count);
}
static uint32_t *g_texbuf;          /* 1024x1024 RGBA scratch */
static uint32_t g_twid[1024];
static int g_aniso;

static uint32_t px1555(uint16_t p) {
    uint32_t a = (p & 0x8000) ? 255u : 0u, r = (p >> 10) & 31, g = (p >> 5) & 31, b = p & 31;
    return (a << 24) | ((b << 3 | b >> 2) << 16) | ((g << 3 | g >> 2) << 8) | (r << 3 | r >> 2);
}
static uint32_t px565(uint16_t p) {
    uint32_t r = (p >> 11) & 31, g = (p >> 5) & 63, b = p & 31;
    return 0xFF000000u | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2);
}
static uint32_t px4444(uint16_t p) {
    uint32_t a = (p >> 12) & 15, r = (p >> 8) & 15, g = (p >> 4) & 15, b = p & 15;
    return ((a * 17) << 24) | ((b * 17) << 16) | ((g * 17) << 8) | (r * 17);
}
static uint32_t px16(int fmt, uint16_t p) {
    return fmt == 0 ? px1555(p) : fmt == 1 ? px565(p) : fmt == 2 ? px4444(p) : px565(p);
}
static uint32_t pal_color(uint32_t idx) {
    uint32_t e = REG(0x005F9000 + 4 * (idx & 1023));
    switch (REG(0x005F8108) & 3) {
    case 0: return px1555((uint16_t)e);
    case 1: return px565((uint16_t)e);
    case 2: return px4444((uint16_t)e);
    default: return (e & 0xFF00FF00u) | ((e & 0xFF) << 16) | ((e >> 16) & 0xFF);
    }
}
static int clampi(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static uint32_t yuv(int y, int u, int v) {
    int r = clampi(y + (11 * v) / 8), g = clampi(y - (11 * u + 22 * v) / 32), b = clampi(y + (110 * u) / 64);
    return 0xFF000000u | (b << 16) | (g << 8) | r;
}

static uint64_t hash_bytes(const uint8_t *p, size_t n, uint64_t h) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) { uint64_t w; memcpy(&w, p + i, 8); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 29; }
    for (; i < n; i++) h = (h ^ p[i]) * 0x100000001B3ull;
    return h;
}

/* Where a texture's pixels live and how many bytes they take. */
static void tex_span(uint32_t tsp, uint32_t tcw, uint32_t *addr, uint32_t *bytes, int *w, int *h) {
    int tw = 8 << ((tsp >> 3) & 7), th = 8 << (tsp & 7);
    int fmt = (tcw >> 27) & 7, vq = (tcw >> 30) & 1, mip = (tcw >> 31) & 1;
    int pal = (fmt == 5 || fmt == 6);
    int raster = !pal && ((tcw >> 26) & 1);
    uint32_t a = (tcw & 0x1FFFFF) << 3;
    if (raster) mip = 0;
    if (mip) th = tw;
    int n = 0; while ((8 << n) < tw) n++;
    n += 3;                                             /* log2(width) */
    uint32_t size;
    if (vq) {
        uint32_t off = mip ? 1 + ((1u << (2 * (n - 1))) - 1) / 3 : 0;
        a += 2048 + off;
        size = (uint32_t)(tw / 2) * (th / 2);
        a -= 2048; size += 2048 + 0;                    /* hash the codebook too */
        *addr = a; *bytes = size + off; *w = tw; *h = th;
        return;
    }
    int bpp = fmt == 5 ? 4 : fmt == 6 ? 8 : 16;
    uint32_t off = mip ? (3 + ((1u << (2 * n)) - 1) / 3) * bpp / 8 : 0;
    if (raster && ((tcw >> 25) & 1)) { int sw = (REG(0x005F80E4) & 31) * 32; if (sw) tw = sw; }
    size = (uint32_t)tw * th * bpp / 8;
    *addr = a + off; *bytes = size; *w = tw; *h = th;
}

static void decode_texture(uint32_t tsp, uint32_t tcw, int *ow, int *oh) {
    const uint8_t *vram = sh4_get_vram_ptr();
    int tw = 8 << ((tsp >> 3) & 7), th = 8 << (tsp & 7);
    int fmt = (tcw >> 27) & 7, vq = (tcw >> 30) & 1, mip = (tcw >> 31) & 1;
    int pal = (fmt == 5 || fmt == 6);
    int raster = !pal && ((tcw >> 26) & 1);
    uint32_t base = (tcw & 0x1FFFFF) << 3;
    if (raster) mip = 0;
    if (mip) th = tw;
    int n = 0; while ((1 << n) < tw) n++;
    int mn = tw < th ? tw : th;
    uint32_t *out = g_texbuf;
#define RD16(o) (*(const uint16_t *)(vram + (((o)) & VRAM_MASK & ~1u)))
#define TWID(x, y) ((g_twid[(y) & (mn - 1)] | (g_twid[(x) & (mn - 1)] << 1)) + (uint32_t)((x) / mn + (y) / mn) * mn * mn)

    if (vq) {
        uint32_t cb = base;
        uint32_t idx = base + 2048 + (mip ? 1 + ((1u << (2 * (n - 1))) - 1) / 3 : 0);
        int hw_ = tw / 2, hh = th / 2;
        int mn2 = hw_ < hh ? hw_ : hh;
        if (mn2 < 1) mn2 = 1;
        for (int y = 0; y < hh; y++)
            for (int x = 0; x < hw_; x++) {
                uint32_t t = (g_twid[y & (mn2 - 1)] | (g_twid[x & (mn2 - 1)] << 1)) +
                             (uint32_t)(x / mn2 + y / mn2) * mn2 * mn2;
                uint32_t code = vram[(idx + t) & VRAM_MASK];
                uint32_t e = cb + code * 8;
                out[(y * 2) * tw + x * 2] = px16(fmt, RD16(e));
                out[(y * 2 + 1) * tw + x * 2] = px16(fmt, RD16(e + 2));
                out[(y * 2) * tw + x * 2 + 1] = px16(fmt, RD16(e + 4));
                out[(y * 2 + 1) * tw + x * 2 + 1] = px16(fmt, RD16(e + 6));
            }
    } else if (fmt == 5 || fmt == 6) {
        int bpp = fmt == 5 ? 4 : 8;
        uint32_t a = base + (mip ? (3 + ((1u << (2 * n)) - 1) / 3) * bpp / 8 : 0);
        uint32_t pbase = fmt == 5 ? ((tcw >> 21) & 0x3F) << 4 : ((tcw >> 25) & 3) << 8;
        for (int y = 0; y < th; y++)
            for (int x = 0; x < tw; x++) {
                uint32_t t = TWID(x, y), i;
                if (fmt == 5) { uint8_t b = vram[(a + t / 2) & VRAM_MASK]; i = (t & 1) ? b >> 4 : b & 15; }
                else i = vram[(a + t) & VRAM_MASK];
                out[y * tw + x] = pal_color(pbase + i);
            }
    } else if (fmt == 3) {
        uint32_t a = base + (mip ? (3 + ((1u << (2 * n)) - 1) / 3) * 2 : 0);
        if (raster) {
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x += 2) {
                    uint32_t o = a + (uint32_t)(y * tw + x) * 2;
                    int u = vram[o & VRAM_MASK] - 128, y0 = vram[(o + 1) & VRAM_MASK];
                    int v = vram[(o + 2) & VRAM_MASK] - 128, y1 = vram[(o + 3) & VRAM_MASK];
                    out[y * tw + x] = yuv(y0, u, v);
                    out[y * tw + x + 1] = yuv(y1, u, v);
                }
        } else {
            for (int y = 0; y < th; y += 2)
                for (int x = 0; x < tw; x += 2) {
                    uint16_t p0 = RD16(a + TWID(x, y) * 2), p1 = RD16(a + TWID(x, y + 1) * 2);
                    uint16_t p2 = RD16(a + TWID(x + 1, y) * 2), p3 = RD16(a + TWID(x + 1, y + 1) * 2);
                    int u = (p0 & 0xFF) - 128, v = (p2 & 0xFF) - 128;
                    out[y * tw + x] = yuv(p0 >> 8, u, v);
                    out[(y + 1) * tw + x] = yuv(p1 >> 8, u, v);
                    out[y * tw + x + 1] = yuv(p2 >> 8, u, v);
                    out[(y + 1) * tw + x + 1] = yuv(p3 >> 8, u, v);
                }
        }
    } else {
        uint32_t a = base + (mip ? (3 + ((1u << (2 * n)) - 1) / 3) * 2 : 0);
        if (raster) {
            int sw = tw;
            if ((tcw >> 25) & 1) { int s = (REG(0x005F80E4) & 31) * 32; if (s) sw = s; }
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++)
                    out[y * tw + x] = px16(fmt, RD16(a + (uint32_t)(y * sw + x) * 2));
        } else {
            for (int y = 0; y < th; y++)
                for (int x = 0; x < tw; x++)
                    out[y * tw + x] = px16(fmt, RD16(a + TWID(x, y) * 2));
        }
    }
    *ow = tw; *oh = th;
#undef RD16
#undef TWID
}

static GLuint get_texture(uint32_t tsp, uint32_t tcw) {
    const uint8_t *vram = sh4_get_vram_ptr();
    int fmt = (tcw >> 27) & 7;
    uint64_t key = ((uint64_t)tcw << 8) | (tsp & 0x3F);
    if (g_tex_count >= TEX_SLOTS * 3 / 4) { static int off = -1; if (off < 0) off = getenv("TOTD_TEX_NOPURGE") ? 1 : 0; if (!off) tex_purge(); }
    unsigned slot = tex_slot(key);
    TexEntry *e = NULL;
    for (int probe = 0; probe < TEX_SLOTS; probe++) {
        TexEntry *c = &g_tex[(slot + probe) & (TEX_SLOTS - 1)];
        if (!c->used) { e = c; break; }
        if (c->key == key) { e = c; break; }
    }
    if (!e) return 0;
    { static int on = -1;                  /* TOTD_FONTLOG=1: every letter texture drawn, in drawing order, the first 2 frames it is seen */
      if (on < 0) on = getenv("TOTD_FONTLOG") ? 1 : 0;
      if (on && fmt == 5 && (tsp & 0x3F) == ((1 << 3) | 2)) {
          static uint64_t seen[4096]; static uint8_t cnt[4096]; static int ns; static int lastf[4096];
          uint32_t fa = ((tcw & 0x1FFFFF) << 3) & VRAM_MASK; uint64_t fh = hash_bytes(vram + fa, 256, 0xCBF29CE484222325ull);
          int i; for (i = 0; i < ns; i++) if (seen[i] == fh) break;
          if (i == ns && ns < 4096) { seen[ns] = fh; cnt[ns] = 0; lastf[ns] = -1; ns++; }
          if (i < 4096 && cnt[i] < 2 && lastf[i] != (int)g_frame) { cnt[i]++; lastf[i] = (int)g_frame;
              printf("[FONT] %u ms frame %d addr %06X hash %016llX\n", (unsigned)(now_us() / 1000), (int)g_frame, fa, (unsigned long long)fh); }
      } }
    if (e->used && e->checked_frame == g_frame) return e->tex;

    uint32_t addr, bytes; int w, h;
    tex_span(tsp, tcw, &addr, &bytes, &w, &h);
    addr &= VRAM_MASK;
    if (addr + bytes > VRAM_MASK + 1) bytes = VRAM_MASK + 1 - addr;
    uint64_t hsh = hash_bytes(vram + addr, bytes, 0xCBF29CE484222325ull);
    if (fmt == 5 || fmt == 6) {
        uint32_t pb = fmt == 5 ? ((tcw >> 21) & 0x3F) << 4 : ((tcw >> 25) & 3) << 8;
        hsh = hash_bytes((const uint8_t *)&REG(0x005F9000 + 4 * pb), fmt == 5 ? 64 : 1024, hsh);
        hsh ^= REG(0x005F8108) & 3;
    }
    e->checked_frame = g_frame;
    if (e->used && e->hash == hsh) return e->tex;

    if (!e->used) { glGenTextures(1, &e->tex); e->used = 1; e->key = key; g_tex_count++; }
    e->hash = hsh;
    decode_texture(tsp, tcw, &e->w, &e->h);
    { static int on = -1, n;               /* TOTD_TEXDUMP=1: save every decoded texture to build\tex (colour times alpha) */
      if (on < 0) { on = getenv("TOTD_TEXDUMP") ? 1 : 0; if (on) { CreateDirectoryA("build", NULL); CreateDirectoryA("build\\tex", NULL); } }
      if (on && n < 4000) { char path[96]; snprintf(path, sizeof path, "build/tex/%06X_%dx%d_f%d_%08X.ppm", (unsigned)((tcw & 0x1FFFFF) << 3), e->w, e->h, (int)((tcw >> 27) & 7), (unsigned)hsh);
          FILE *f = fopen(path, "wb");
          if (f) { n++; fprintf(f, "P6\n%d %d\n255\n", e->w, e->h);
              for (int i = 0; i < e->w * e->h; i++) { uint32_t c = g_texbuf[i]; unsigned al = c >> 24; uint8_t o[3] = { (uint8_t)((c & 255) * al / 255), (uint8_t)(((c >> 8) & 255) * al / 255), (uint8_t)(((c >> 16) & 255) * al / 255) }; fwrite(o, 1, 3, f); }
              fclose(f); } } }
    glBindTexture(GL_TEXTURE_2D, e->tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, e->w, e->h, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_texbuf);
    glGenerateMipmap(GL_TEXTURE_2D);
    return e->tex;
}

/* ------------------------------------------------------------------ */
/* Renderer                                                            */
/* ------------------------------------------------------------------ */
static GLuint g_prog, g_vbo, g_fbo, g_fbo_tex, g_fbo_depth;
static GLint u_mode, u_alpha_ref, u_tex, u_fog, u_fog_ram, u_fog_vert, u_fog_dens;
static int g_fog_on = -1, g_newdepth = -1;
static int g_fbo_w, g_fbo_h;
static bool g_have_frame;

static const char *VS =
    "#version 130\n"
    "in vec3 aPos; in vec2 aUV; in vec4 aBase; in vec4 aOffs;\n"
    "out vec4 vBase; out vec4 vOffs; out vec2 vUV; noperspective out float vZ;\n"
    "void main(){\n"
    "  float z = clamp(aPos.z, 1e-9, 1e9);\n"
    "  if (!(aPos.z > 0.0)) z = 1e-9;\n"
    "  float w = 1.0 / z;\n"
    "  gl_Position = vec4((aPos.x / 320.0 - 1.0) * w, (1.0 - aPos.y / 240.0) * w, 0.0, w);\n"
    "  vBase = aBase; vOffs = aOffs; vUV = aUV; vZ = z;\n"
    "}\n";
static const char *FS =
    "#version 130\n"
    "uniform sampler2D uTex; uniform int uMode; uniform float uAlphaRef;\n"
    "in vec4 vBase; in vec4 vOffs; in vec2 vUV; noperspective in float vZ;\n"
    "uniform vec2 uFog[128]; uniform vec3 uFogRam; uniform vec3 uFogVert; uniform float uFogDens;\n"
    "float fogCoef(){\n"
    "  float z = clamp(vZ * uFogDens, 1.0, 255.9999);\n"
    "  float e = floor(log2(z));\n"
    "  float m = z * 16.0 / exp2(e) - 16.0;\n"
    "  int i = int(clamp(floor(m) + e * 16.0, 0.0, 127.0));\n"
    "  return mix(uFog[i].x, uFog[i].y, fract(m));\n"
    "}\n"
    "out vec4 frag;\n"
    "void main(){\n"
    "  vec4 c = vBase;\n"
    "  if ((uMode & 8) == 0) c.a = 1.0;\n"
    "  if ((uMode & 4) != 0) {\n"
    "    vec4 t = texture(uTex, vUV);\n"
    "    if ((uMode & 16) != 0) t.a = 1.0;\n"
    "    int m = uMode & 3;\n"
    "    if (m == 0) { c.rgb = t.rgb; c.a = t.a; }\n"
    "    else if (m == 1) { c.rgb *= t.rgb; c.a = t.a; }\n"
    "    else if (m == 2) { c.rgb = mix(c.rgb, t.rgb, t.a); }\n"
    "    else { c *= t; }\n"
    "    if ((uMode & 32) != 0) c.rgb += vOffs.rgb;\n"
    "  }\n"
    "  if (c.a < uAlphaRef) discard;\n"
    "  c = clamp(c, 0.0, 1.0);\n"
    "  int fm = (uMode >> 6) & 3;\n"
    "  if (fm == 0) c.rgb = mix(c.rgb, uFogRam, fogCoef());\n"
    "  else if (fm == 1) c.rgb = mix(c.rgb, uFogVert, vOffs.a);\n"
    "  else if (fm == 3) c = vec4(uFogRam, fogCoef());\n"
    "  frag = clamp(c, 0.0, 1.0);\n"
    "  gl_FragDepth = log2(1.0 + vZ * 65536.0) / 48.0;\n"
    "}\n";

static GLuint compile(GLenum type, const char *src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, NULL);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) { char log[1024]; glGetShaderInfoLog(s, sizeof log, NULL, log); printf("[GFX] shader: %s\n", log); }
    return s;
}

static void fbo_ensure(void) {
    /* Largest 4:3 area inside the window (or the window's shape: view_size). */
    int w, h;
    if (g_hidden) view_size(100000, 960, &w, &h);
    else view_size(g_win_w, g_win_h, &w, &h);
    if (w < 320) { w = 320; h = 240; }
    /* Anti-aliasing by drawing larger: at twice the size, the scale-down to the
     * window averages four samples a pixel, which smooths polygon edges and
     * the edges inside cut-out textures alike. */
    { static int maxsz; int ss = g_hidden ? (getenv("TOTD_AA") ? atoi(getenv("TOTD_AA")) : 1) : g_set.antialiasing;
      if (ss < 1) ss = 1; if (ss > 2) ss = 2;
      if (!maxsz) glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxsz);
      if (ss == 2 && w * 2 <= maxsz && h * 2 <= maxsz) { w *= 2; h *= 2; } }
    if (w == g_fbo_w && h == g_fbo_h) return;
    if (!g_fbo) { glGenFramebuffers(1, &g_fbo); glGenTextures(1, &g_fbo_tex); glGenRenderbuffers(1, &g_fbo_depth); }
    g_fbo_w = w; g_fbo_h = h;
    glBindTexture(GL_TEXTURE_2D, g_fbo_tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, NULL);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glBindRenderbuffer(GL_RENDERBUFFER, g_fbo_depth);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, w, h);
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g_fbo_tex, 0);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, g_fbo_depth);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

static int g_perf_on = -1; static double g_perf[4]; static int g_perf_frames;
static double perf_now(void) { LARGE_INTEGER t, f; QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f); return (double)t.QuadPart * 1000.0 / (double)f.QuadPart; }
static void ta_hook(const uint32_t *data) {
    if (g_perf_on < 0) g_perf_on = getenv("TOTD_PERF") ? 1 : 0;
    if (g_perf_on) { double t = perf_now(); ta_packet(data); g_perf[0] += perf_now() - t; }
    else ta_packet(data);
}

int pvr2_render_init(int width, int height) {
    (void)width; (void)height;
    g_vtx = malloc(sizeof(Vtx) * MAX_VTX);
    for (int i = 0; i < PVR2_NUM_LISTS; i++) g_polys[i] = malloc(sizeof(Poly) * MAX_POLY);
    g_texbuf = malloc(1024 * 1024 * 4);
    for (uint32_t i = 0; i < 1024; i++) {
        uint32_t t = 0;
        for (int b = 0; b < 10; b++) t |= ((i >> b) & 1) << (2 * b);
        g_twid[i] = t;
    }
    ta.list = -1;
    g_hw = sh4_get_hardware();
    g_regs = dc_hw_regs(g_hw);

    GLuint vs = compile(GL_VERTEX_SHADER, VS), fs = compile(GL_FRAGMENT_SHADER, FS);
    g_prog = glCreateProgram();
    glAttachShader(g_prog, vs); glAttachShader(g_prog, fs);
    glBindAttribLocation(g_prog, 0, "aPos");
    glBindAttribLocation(g_prog, 1, "aUV");
    glBindAttribLocation(g_prog, 2, "aBase");
    glBindAttribLocation(g_prog, 3, "aOffs");
    glLinkProgram(g_prog);
    GLint ok = 0;
    glGetProgramiv(g_prog, GL_LINK_STATUS, &ok);
    if (!ok) { printf("[GFX] shader link failed\n"); return -1; }
    u_mode = glGetUniformLocation(g_prog, "uMode");
    u_alpha_ref = glGetUniformLocation(g_prog, "uAlphaRef");
    u_tex = glGetUniformLocation(g_prog, "uTex");
    u_fog = glGetUniformLocation(g_prog, "uFog");
    u_fog_ram = glGetUniformLocation(g_prog, "uFogRam");
    u_fog_vert = glGetUniformLocation(g_prog, "uFogVert");
    u_fog_dens = glGetUniformLocation(g_prog, "uFogDens");
    glGenBuffers(1, &g_vbo);
    const char *ext = (const char *)glGetString(GL_EXTENSIONS);
    g_aniso = ext && strstr(ext, "GL_EXT_texture_filter_anisotropic") != NULL;
    if (g_aniso) { glGetIntegerv(0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &g_aniso); if (g_aniso > 16) g_aniso = 16; if (g_aniso < 1) g_aniso = 0; }
    dcrecomp_ta_hook = ta_hook;
    return 0;
}

void pvr2_render_destroy(void) { }
void pvr2_render_resize(int width, int height) { (void)width; (void)height; }

static const GLenum SRC_BLEND[8] = { GL_ZERO, GL_ONE, GL_DST_COLOR, GL_ONE_MINUS_DST_COLOR,
                                     GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
static const GLenum DST_BLEND[8] = { GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR,
                                     GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA };
static const GLenum DEPTH_FUNC[8] = { GL_NEVER, GL_LESS, GL_EQUAL, GL_LEQUAL,
                                      GL_GREATER, GL_NOTEQUAL, GL_GEQUAL, GL_ALWAYS };

static void set_state(const Poly *p, int list) {
    int tex = (p->pcw >> 3) & 1, offs = (p->pcw >> 2) & 1;
    uint32_t tsp = p->tsp;
    int mode = (int)((tsp >> 6) & 3);
    if (tex) mode |= 4;
    if ((tsp >> 20) & 1) mode |= 8;
    if ((tsp >> 19) & 1) mode |= 16;
    if (tex && offs) mode |= 32;
    if (list == PVR2_LIST_OPAQUE) mode &= ~8, mode |= 16;
    /* Fog (TSP bits 23-22): 0 by depth through the fog table, 1 by the vertex
     * offset alpha, 2 none, 3 the fog colour itself with the table as alpha. */
    mode |= (g_fog_on ? (int)((tsp >> 22) & 3) : 2) << 6;
    glUniform1i(u_mode, mode);
    { static int dbg = -1; if (dbg < 0) dbg = getenv("TOTD_FLAT") ? atoi(getenv("TOTD_FLAT")) : 0;
      if (dbg) { glUniform1i(u_mode, dbg == 2 ? (mode | 16) & ~8 : 0); glDisable(GL_BLEND);
                 if (dbg == 2 && tex) glBindTexture(GL_TEXTURE_2D, get_texture(tsp, p->tcw));
                 glDepthFunc(DEPTH_FUNC[(p->isp >> 29) & 7]); glDepthMask(GL_TRUE); return; } }

    if (tex) {
        GLuint t = get_texture(tsp, p->tcw);
        glBindTexture(GL_TEXTURE_2D, t);
        int clamp_u = (tsp >> 16) & 1, clamp_v = (tsp >> 15) & 1;
        int flip_u = (tsp >> 18) & 1, flip_v = (tsp >> 17) & 1;
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, clamp_u ? GL_CLAMP_TO_EDGE : flip_u ? GL_MIRRORED_REPEAT : GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, clamp_v ? GL_CLAMP_TO_EDGE : flip_v ? GL_MIRRORED_REPEAT : GL_REPEAT);
        int filter = (tsp >> 13) & 3;
        if (filter == 0) {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        } else {
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            if (g_aniso) glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY_EXT, g_aniso);
        }
    }

    if (list == PVR2_LIST_TRANS) {
        glEnable(GL_BLEND);
        glBlendFunc(SRC_BLEND[(tsp >> 29) & 7], DST_BLEND[(tsp >> 26) & 7]);
    } else {
        glDisable(GL_BLEND);
    }
    /* Punch-through polygons always test "greater or equal" and always write
     * depth, whatever their own bits say. */
    if (list == PVR2_LIST_PUNCHTHRU && g_newdepth) { glDepthFunc(GL_GEQUAL); glDepthMask(GL_TRUE); return; }
    glDepthFunc(DEPTH_FUNC[(p->isp >> 29) & 7]);
    glDepthMask(((p->isp >> 26) & 1) ? GL_FALSE : GL_TRUE);
}

static int same_state(const Poly *a, const Poly *b) {
    return a->tsp == b->tsp && a->tcw == b->tcw &&
           ((a->pcw ^ b->pcw) & 0x0C) == 0 && ((a->isp ^ b->isp) & 0xFC000000u) == 0;
}

static void draw_list(int list) {
    Poly *ps = g_polys[list];
    int n = g_npoly[list];
    int i = 0;
    while (i < n) {
        if (ps[i].count == 0) { i++; continue; }
        int first = ps[i].first, count = ps[i].count, j = i + 1;
        while (j < n && same_state(&ps[i], &ps[j]) && ps[j].first == first + count) { count += ps[j].count; j++; }
        set_state(&ps[i], list);
        glDrawArrays(GL_TRIANGLES, first, count);
        i = j;
    }
}

/* Translucent list. The PowerVR2 sorts translucent pixels by depth itself, so games
 * submit them in any order; drawn in submission order with depth writes, a
 * transparent quad hides whatever is submitted after it (missing letters). Draw the
 * triangles far to near instead, tested against the opaque depth but not writing it. */
typedef struct { float z; int poly, first; } TransTri;
static TransTri *g_tt, *g_tt_tmp; static int g_tt_cap;
static void draw_trans_sorted(void) {
    Poly *ps = g_polys[PVR2_LIST_TRANS];
    int np = g_npoly[PVR2_LIST_TRANS], n = 0;
    for (int i = 0; i < np; i++) n += ps[i].count / 3;
    if (!n) return;
    if (n > g_tt_cap) {
        g_tt_cap = n + 1024;
        g_tt = realloc(g_tt, sizeof(TransTri) * (size_t)g_tt_cap);
        g_tt_tmp = realloc(g_tt_tmp, sizeof(TransTri) * (size_t)g_tt_cap);
    }
    n = 0;
    for (int i = 0; i < np; i++)
        for (int k = 0; k + 2 < ps[i].count; k += 3) {
            const Vtx *v = &g_vtx[ps[i].first + k];
            g_tt[n].z = (v[0].z + v[1].z + v[2].z) * (1.0f / 3.0f);
            g_tt[n].poly = i; g_tt[n].first = ps[i].first + k; n++;
        }
    /* Stable bottom-up merge sort, smallest 1/w (farthest) first. */
    TransTri *src = g_tt, *dst = g_tt_tmp;
    for (int w = 1; w < n; w *= 2) {
        for (int lo = 0; lo < n; lo += 2 * w) {
            int mid = lo + w < n ? lo + w : n, hi = lo + 2 * w < n ? lo + 2 * w : n;
            int a = lo, b = mid, o = lo;
            while (a < mid && b < hi) dst[o++] = (src[b].z < src[a].z) ? src[b++] : src[a++];
            while (a < mid) dst[o++] = src[a++];
            while (b < hi) dst[o++] = src[b++];
        }
        TransTri *t = src; src = dst; dst = t;
    }
    int i = 0;
    while (i < n) {
        int j = i + 1;
        while (j < n && src[j].first == src[j - 1].first + 3 &&
               (src[j].poly == src[i].poly || same_state(&ps[src[i].poly], &ps[src[j].poly]))) j++;
        set_state(&ps[src[i].poly], PVR2_LIST_TRANS);
        glDepthMask(GL_FALSE);
        /* Translucent polygons the chip sorts itself always test "greater or
         * equal": one lying exactly on an opaque surface must still show. */
        if (g_newdepth) glDepthFunc(GL_GEQUAL);
        glDrawArrays(GL_TRIANGLES, src[i].first, (j - i) * 3);
        i = j;
    }
}

static void background_color(float *rgb) {
    const uint8_t *vram = sh4_get_vram_ptr();
    uint32_t bgt = REG(0x005F808C);
    uint32_t base = (REG(0x005F8020) + ((bgt >> 3) & 0x1FFFFF) * 4) & VRAM_MASK & ~3u;
    uint32_t isp; memcpy(&isp, vram + base, 4);
    uint32_t off = base + 12 + 12 + (((isp >> 25) & 1) ? 8 : 0);
    uint32_t c; memcpy(&c, vram + (off & VRAM_MASK), 4);
    rgb[0] = ((c >> 16) & 255) / 255.0f; rgb[1] = ((c >> 8) & 255) / 255.0f; rgb[2] = (c & 255) / 255.0f;
}

/* TOTD_SHOT_MS="5000,9000": save build/shots/sNNNNNN.ppm at those times. */
static int g_stat_nvtx, g_stat_base, g_stat_offs, g_stat_polys[5];
static void dump_floats(void) {
    const char *e = getenv("TOTD_DUMPF");
    while (e && *e) {
        uint32_t a = (uint32_t)strtoul(e, (char **)&e, 16);
        const uint8_t *ram = sh4_get_ram_ptr();
        printf("[DUMPF] %08X:", a);
        for (int i = 0; i < 16; i++) { uint32_t w; memcpy(&w, ram + ((a + i * 4) & 0x00FFFFFF), 4); printf(" %08X(%g)", w, f32(w)); }
        printf("\n");
        if (*e == ',') e++;
    }
}
static void maybe_screenshot(void) {
    static uint32_t times[1024]; static int n = -1, next = 0;
    if (n < 0) {
        n = 0;
        const char *e = getenv("TOTD_SHOT_MS");
        while (e && *e && n < 1024) { char *end; times[n++] = (uint32_t)strtoul(e, &end, 10); e = (*end == ',') ? end + 1 : ""; }
    }
    uint32_t ms = (uint32_t)(now_us() / 1000);
    if (next < n && ms >= times[next]) {
        char path[128];
        snprintf(path, sizeof path, "build/shots/s%06u.ppm", times[next]);
        next++;
        pvr2_screenshot(path);
        dump_floats();
        printf("[LIGHT] %u ms: %d verts, mean base colour %d, mean offset colour %d, polys %d/%d/%d/%d/%d tex %d\n", times[next - 1],
               g_stat_nvtx, g_stat_base, g_stat_offs, g_stat_polys[0], g_stat_polys[1], g_stat_polys[2], g_stat_polys[3], g_stat_polys[4], g_tex_count);
        if (getenv("TOTD_RAMDUMP")) {
            extern uint8_t *sh4_get_ram_ptr(void);
            snprintf(path, sizeof path, "build/shots/r%06u.bin", times[next - 1]);
            FILE *rf = fopen(path, "wb");
            if (rf) { fwrite(sh4_get_ram_ptr(), 1, 16 * 1024 * 1024, rf); fclose(rf); }
        }
        { extern unsigned totd_typ[8]; printf("[TYP] r8>0:%u ==0:%u -1:%u -2:%u -3:%u other:%u\n", totd_typ[0], totd_typ[1], totd_typ[2], totd_typ[3], totd_typ[4], totd_typ[5]); }
        { extern unsigned totd_cnt[8]; printf("[CNT] frame %u: skipped=%u drawn=%u frustum-tested=%u groups=%u objects=%u\n", g_frame_no, totd_cnt[0], totd_cnt[1], totd_cnt[2], totd_cnt[3], totd_cnt[4]); }
    }
}

static void pvr2_render_frame_(void);
void pvr2_render_frame(void) {
    static double last;
    double t = perf_now();
    pvr2_render_frame_();
    if (g_perf_on > 0) {
        glFinish();
        g_perf[1] += perf_now() - t;
        if (++g_perf_frames >= 120) {
            double now = perf_now();
            printf("[PERF] per frame: wall %.2f ms, ta-parse %.2f ms, render %.2f ms, verts %d\n", (now - last) / 120.0, g_perf[0] / 120.0, g_perf[1] / 120.0, g_nvtx);
            g_perf[0] = g_perf[1] = 0; g_perf_frames = 0; last = now;
        }
    }
}
/* Widescreen: the 640-wide frame is stretched across a wider picture. The 3D
 * scene was projected narrower by the game to match (see func_8C05B114), but
 * flat 2D pieces placed in screen coordinates (text, the HUD) would come out
 * fat. Each group of touching flat triangles is narrowed around its own centre,
 * so it keeps its place and its shape. Pictures that span the whole frame (backdrops, fades,
 * letterbox bars) are left stretched so they still cover everything. */
static void wide_fix_2d(void) {
    if (g_wide < 1.01f && !getenv("TOTD_WIDELOG")) return;
    float inv = 1.0f / g_wide;
    int gs = -1; float gx0 = 0, gx1 = 0, gy0 = 0, gy1 = 0;
    for (int t = 0; t <= g_nvtx; t += 3) {
        int flat = 0; float x0 = 0, x1 = 0, y0 = 0, y1 = 0;
        if (t < g_nvtx) {
            Vtx *v = &g_vtx[t];
            flat = v[0].z == v[1].z && v[1].z == v[2].z;
            x0 = x1 = v[0].x; y0 = y1 = v[0].y;
            for (int i = 1; i < 3; i++) { if (v[i].x < x0) x0 = v[i].x; if (v[i].x > x1) x1 = v[i].x; if (v[i].y < y0) y0 = v[i].y; if (v[i].y > y1) y1 = v[i].y; }
            if (x1 - x0 >= 600.0f) flat = 0;
        }
        if (flat && gs >= 0 && x0 <= gx1 + 12 && x1 >= gx0 - 12 && y0 <= gy1 + 3 && y1 >= gy0 - 3) {
            if (x0 < gx0) gx0 = x0; if (x1 > gx1) gx1 = x1; if (y0 < gy0) gy0 = y0; if (y1 > gy1) gy1 = y1;
            continue;
        }
        if (gs >= 0) {
            float cx = (gx0 + gx1) * 0.5f;
            { static int lf = -1; if (lf < 0) lf = getenv("TOTD_WIDELOG") ? atoi(getenv("TOTD_WIDELOG")) : 0;
              if (lf && (int)g_frame % lf == 0) printf("[WIDE] tris %d z=%g x %.1f..%.1f y %.1f..%.1f\n", (t - gs) / 3, g_vtx[gs].z, gx0, gx1, gy0, gy1); }
            /* Pieces the game sizes through its camera (word boxes and their letters, sparks: depth below 1)
             * arrive narrowed already. So do the letterbox bars of cutscenes, which must be widened back to cover. */
            float k = inv;
            if (g_vtx[gs].z < 0.999f || gx1 - gx0 >= 600.0f) k = 1.0f;
            else if (fabsf(cx - 320.0f) < 4.0f && (gx1 - gx0) * g_wide >= 620.0f) k = g_wide;
            if (k != 1.0f) for (int i = gs; i < t; i++) g_vtx[i].x = cx + (g_vtx[i].x - cx) * k;
            gs = -1;
        }
        if (flat) { gs = t; gx0 = x0; gx1 = x1; gy0 = y0; gy1 = y1; }
    }
}

static void pvr2_render_frame_(void) {
    g_frame++; g_frame_no = g_frame;
    fbo_ensure();
    wide_fix_2d();
    glBindFramebuffer(GL_FRAMEBUFFER, g_fbo);
    glViewport(0, 0, g_fbo_w, g_fbo_h);
    float bg[3] = { 0, 0, 0 };
    background_color(bg);
    if (getenv("TOTD_BG")) { bg[0] = 1.0f; bg[1] = 0.0f; bg[2] = 1.0f; }
    glDepthMask(GL_TRUE);
    glClearColor(bg[0], bg[1], bg[2], 1);
    glClearDepth(0.0);
    glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

    glUseProgram(g_prog);
    glUniform1i(u_tex, 0);
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_ARRAY_BUFFER, g_vbo);
    glBufferData(GL_ARRAY_BUFFER, (GLsizeiptr)(sizeof(Vtx) * g_nvtx), g_vtx, GL_STREAM_DRAW);
    glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, sizeof(Vtx), (void *)0);
    glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vtx), (void *)12);
    glEnableVertexAttribArray(2); glVertexAttribPointer(2, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), (void *)20);
    glEnableVertexAttribArray(3); glVertexAttribPointer(3, 4, GL_UNSIGNED_BYTE, GL_TRUE, sizeof(Vtx), (void *)24);
    glEnable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);

    if (g_fog_on < 0) { g_fog_on = getenv("TOTD_NOFOG") ? 0 : 1; g_newdepth = getenv("TOTD_OLDDEPTH") ? 0 : 1; }
    {   /* Fog table: 128 entries, each the value at its start and at its end;
         * the density register is a mantissa/128 and a power of two. */
        float tab[256], col[3];
        for (int i = 0; i < 128; i++) { uint32_t e = REG(0x005F8200 + i * 4); tab[i * 2] = ((e >> 8) & 255) / 255.0f; tab[i * 2 + 1] = (e & 255) / 255.0f; }
        glUniform2fv(u_fog, 128, tab);
        uint32_t c = REG(0x005F80B0);
        col[0] = ((c >> 16) & 255) / 255.0f; col[1] = ((c >> 8) & 255) / 255.0f; col[2] = (c & 255) / 255.0f;
        glUniform3fv(u_fog_ram, 1, col);
        c = REG(0x005F80B4);
        col[0] = ((c >> 16) & 255) / 255.0f; col[1] = ((c >> 8) & 255) / 255.0f; col[2] = (c & 255) / 255.0f;
        glUniform3fv(u_fog_vert, 1, col);
        uint32_t d = REG(0x005F80B8);
        glUniform1f(u_fog_dens, (float)ldexp(((d >> 8) & 255) / 128.0, (int)(int8_t)(d & 255)));
    }
    glUniform1f(u_alpha_ref, -1.0f);
    draw_list(PVR2_LIST_OPAQUE);
    glUniform1f(u_alpha_ref, (REG(0x005F811C) & 0xFF) / 255.0f);
    draw_list(PVR2_LIST_PUNCHTHRU);
    glUniform1f(u_alpha_ref, -1.0f);
    { static int presort = -1; if (presort < 0) presort = getenv("TOTD_NOSORT") ? 1 : 0;
      if (presort) draw_list(PVR2_LIST_TRANS); else draw_trans_sorted(); }

    glDepthMask(GL_TRUE);
    glDisable(GL_BLEND);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_have_frame = true;

    if (getenv("TOTD_GFXLOG") && (g_frame % 120) == 0) {
        float zmin = 1e30f, zmax = -1e30f, xmin = 1e30f, xmax = -1e30f;
        for (int i = 0; i < g_nvtx; i++) {
            if (g_vtx[i].z < zmin) zmin = g_vtx[i].z; if (g_vtx[i].z > zmax) zmax = g_vtx[i].z;
            if (g_vtx[i].x < xmin) xmin = g_vtx[i].x; if (g_vtx[i].x > xmax) xmax = g_vtx[i].x;
        }
        printf("[GFX] f%u verts=%d op=%d pt=%d tr=%d z=[%g,%g] x=[%g,%g] hdr:", g_frame, g_nvtx,
               g_npoly[0], g_npoly[4], g_npoly[2], zmin, zmax, xmin, xmax);
        for (int l = 0; l < 5; l += 2) for (int i = 0; i < g_npoly[l] && i < 3; i++)
            printf(" L%d[pcw=%08X isp=%08X tsp=%08X tcw=%08X n=%d]", l, g_polys[l][i].pcw, g_polys[l][i].isp,
                   g_polys[l][i].tsp, g_polys[l][i].tcw, g_polys[l][i].count);
        printf("\n");
    }
    { static int log_n = 0;
      if (log_n < 8 && g_nvtx) { log_n++;
          printf("[GFX] frame %u: %d verts, polys op=%d pt=%d tr=%d\n", g_frame, g_nvtx,
                 g_npoly[0], g_npoly[4], g_npoly[2]); } }
    { static int lv = -1; static int pv, po, pp, pt; static unsigned same;
      if (lv < 0) lv = getenv("TOTD_GFXLOG") ? atoi(getenv("TOTD_GFXLOG")) : 0;
      if (lv >= 2) {
          if (g_nvtx != pv || g_npoly[0] != po || g_npoly[4] != pp || g_npoly[2] != pt) {
              printf("[FRM] %u (%u ms) verts %d op %d pt %d tr %d (previous held %u frames)\n", g_frame, (unsigned)(now_us() / 1000), g_nvtx, g_npoly[0], g_npoly[4], g_npoly[2], same);
              pv = g_nvtx; po = g_npoly[0]; pp = g_npoly[4]; pt = g_npoly[2]; same = 0;
          } else same++;
      } }
    { static int on = -1; static unsigned df[5][8], zwd[5], fog[5][4], shad[5], np[5], frames;
      if (on < 0) on = getenv("TOTD_RULES") ? 1 : 0;
      if (on) {
          for (int l = 0; l < 5; l += 2) for (int i = 0; i < g_npoly[l]; i++) {
              const Poly *p = &g_polys[l][i]; if (!p->count) continue;
              np[l]++; df[l][(p->isp >> 29) & 7]++; zwd[l] += (p->isp >> 26) & 1;
              fog[l][(p->tsp >> 22) & 3]++; shad[l] += (p->pcw >> 7) & 1;
          }
          if (++frames % 1800 == 0) {
              printf("[RULES] %u ms modvol=%u feed=%08X fpu=%08X fogram=%08X fogvert=%08X dens=%08X clamp=%08X/%08X shad=%08X\n",
                     (unsigned)(now_us() / 1000), g_modvol_hdrs, REG(0x005F8098), REG(0x005F807C), REG(0x005F80B0), REG(0x005F80B4),
                     REG(0x005F80B8), REG(0x005F80BC), REG(0x005F80C0), REG(0x005F8074));
              for (int l = 0; l < 5; l += 2) {
                  printf("[RULES]  list %d polys %u depth", l, np[l]);
                  for (int k = 0; k < 8; k++) printf(" %u", df[l][k]);
                  printf(" zwrite-off %u fog %u/%u/%u/%u shadow %u\n", zwd[l], fog[l][0], fog[l][1], fog[l][2], fog[l][3], shad[l]);
              }
              memset(df, 0, sizeof df); memset(zwd, 0, sizeof zwd); memset(fog, 0, sizeof fog); memset(shad, 0, sizeof shad); memset(np, 0, sizeof np);
              g_modvol_hdrs = 0;
              printf("[RULES]  fog table:"); for (int k = 0; k < 128; k += 4) printf(" %02X", (REG(0x005F8200 + k * 4) >> 8) & 255); printf("\n");
              { float zs[5] = {0}; int n = 0; for (int k = 0; k < g_nvtx; k += 97) { float z = g_vtx[k].z; n++; if (z < 0.001f) zs[0]++; else if (z < 0.003f) zs[1]++; else if (z < 0.01f) zs[2]++; else if (z < 0.1f) zs[3]++; else zs[4]++; }
                printf("[RULES]  vertex 1/w share: <.001 %d  <.003 %d  <.01 %d  <.1 %d  more %d of %d\n", (int)zs[0], (int)zs[1], (int)zs[2], (int)zs[3], (int)zs[4], n); }
          }
      } }
    maybe_screenshot();

    if (g_nvtx > 2000) {             /* a gameplay frame: remember how bright its vertices were */
        unsigned long long sb = 0, so = 0;
        for (int i = 0; i < g_nvtx; i += 7) { sb += g_vtx[i].base[0] + g_vtx[i].base[1] + g_vtx[i].base[2]; so += g_vtx[i].offs[0] + g_vtx[i].offs[1] + g_vtx[i].offs[2]; }
        int cnt = (g_nvtx + 6) / 7;
        g_stat_nvtx = g_nvtx; g_stat_base = (int)(sb / (3ull * cnt)); g_stat_offs = (int)(so / (3ull * cnt));
        for (int i = 0; i < 5 && i < PVR2_NUM_LISTS; i++) g_stat_polys[i] = g_npoly[i];
    }
    g_nvtx = 0;
    for (int i = 0; i < PVR2_NUM_LISTS; i++) g_npoly[i] = 0;
    ta.cur = NULL; ta.strip_n = 0;
}

/* F12: the frame as rendered, to screenshots\totd-<date>-<time>.bmp. */
static void save_screenshot_bmp(void) {
    if (!g_fbo) return;
    int w = g_fbo_w, h = g_fbo_h, row = (w * 3 + 3) & ~3;
    uint8_t *px = calloc((size_t)row, (size_t)h);
    if (!px) return;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 4);
    glReadPixels(0, 0, w, h, 0x80E0 /* GL_BGR */, GL_UNSIGNED_BYTE, px);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    SYSTEMTIME st; GetLocalTime(&st);
    char path[128];
    CreateDirectoryA("screenshots", NULL);
    snprintf(path, sizeof path, "screenshots/totd-%04d%02d%02d-%02d%02d%02d.bmp",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    FILE *f = fopen(path, "wb");
    if (f) {
        uint32_t size = (uint32_t)row * (uint32_t)h;
        uint8_t hd[54] = { 'B', 'M' };
        uint32_t v;
        v = 54 + size; memcpy(hd + 2, &v, 4);
        v = 54; memcpy(hd + 10, &v, 4);
        v = 40; memcpy(hd + 14, &v, 4);
        v = (uint32_t)w; memcpy(hd + 18, &v, 4);
        v = (uint32_t)h; memcpy(hd + 22, &v, 4);          /* positive height: rows bottom-up, as OpenGL reads them */
        hd[26] = 1; hd[28] = 24;
        memcpy(hd + 34, &size, 4);
        fwrite(hd, 1, 54, f);
        fwrite(px, 1, size, f);
        fclose(f);
        printf("[GFX] screenshot %s\n", path);
    }
    free(px);
}

void platform_swap_buffers(void) {
    if (!g_hdc) return;
    if (g_have_frame && g_fbo) {
        int w = g_win_w, h = g_win_h, vw, vh;
        view_size(w, h, &vw, &vh);
        int x0 = (w - vw) / 2, y0 = (h - vh) / 2;
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
        glViewport(0, 0, w, h);
        glClearColor(0, 0, 0, 1);
        glClear(GL_COLOR_BUFFER_BIT);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
        glBlitFramebuffer(0, 0, g_fbo_w, g_fbo_h, x0, y0, x0 + vw, y0 + vh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    }
    if (g_want_shot) { g_want_shot = false; save_screenshot_bmp(); }
    if (g_menu) {
        static GLuint tex, fbo;
        const uint32_t *px = menu_paint();
        if (px) {
            if (!tex) { glGenTextures(1, &tex); glGenFramebuffers(1, &fbo); }
            glBindTexture(GL_TEXTURE_2D, tex);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, MENU_W, MENU_H, 0, 0x80E1 /* GL_BGRA */, GL_UNSIGNED_BYTE, px);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            int w = g_win_w, h = g_win_h, ph = h * 3 / 4, pw = ph * MENU_W / MENU_H;
            if (pw > w * 9 / 10) { pw = w * 9 / 10; ph = pw * MENU_H / MENU_W; }
            int x0 = (w - pw) / 2, y0 = (h - ph) / 2;
            glBlitFramebuffer(0, MENU_H, MENU_W, 0, x0, y0, x0 + pw, y0 + ph, GL_COLOR_BUFFER_BIT, GL_LINEAR);
            glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
        }
        if (g_menu_test) {
            int w = g_win_w, h = g_win_h; uint8_t *b = malloc((size_t)w * h * 3); FILE *f = fopen("build/menu_window.ppm", "wb");
            glPixelStorei(GL_PACK_ALIGNMENT, 1); glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, b);
            if (f && b) { fprintf(f, "P6\n%d %d\n255\n", w, h); for (int y = h - 1; y >= 0; y--) fwrite(b + (size_t)y * w * 3, 1, (size_t)w * 3, f); }
            if (f) fclose(f);
            free(b); g_menu_test = false; menu_open(false);
        }
    }
    SwapBuffers(g_hdc);
    if (g_lat_state == 2) {
        glFinish();
        uint64_t now = now_us();
        printf("[LAT] read %.1f ms, accepted %.1f ms, frame presented %.1f ms after key down (down at %llu us)\n",
               g_lat_rd ? (g_lat_rd - g_lat_t0) / 1000.0 : -1.0,
               (g_lat_acc - g_lat_t0) / 1000.0, (now - g_lat_t0) / 1000.0, (unsigned long long)g_lat_t0);
        g_lat_state = 0;
    }
}

int pvr2_screenshot(const char *path) {
    if (!g_fbo) return -1;
    int w = g_fbo_w, h = g_fbo_h;
    uint8_t *px = malloc((size_t)w * h * 3);
    if (!px) return -1;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, g_fbo);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w, h, GL_RGB, GL_UNSIGNED_BYTE, px);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
    FILE *f = fopen(path, "wb");
    if (!f) { free(px); return -1; }
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (int y = h - 1; y >= 0; y--) fwrite(px + (size_t)y * w * 3, 1, (size_t)w * 3, f);
    fclose(f);
    free(px);
    printf("[GFX] screenshot %s\n", path);
    return 0;
}

/* Scan out a framebuffer the game drew into directly (no tile accelerator). */
int pvr2_present_framebuffer(uint32_t fb_addr, uint32_t fb_ctrl, int width, int height) {
    const uint8_t *vram = sh4_get_vram_ptr();
    if (!vram || !g_texbuf || width > 1024 || height > 1024) return 0;
    if (!(fb_ctrl & 1)) return 0;
    int fmt = (fb_ctrl >> 2) & 3, nonblack = 0;
    uint32_t a = fb_addr & VRAM_MASK;
    for (int y = 0; y < height; y++)
        for (int x = 0; x < width; x++) {
            uint32_t c;
            if (fmt == 0) c = px1555(*(const uint16_t *)(vram + ((a + (uint32_t)(y * width + x) * 2) & VRAM_MASK & ~1u))) | 0xFF000000u;
            else if (fmt == 1) c = px565(*(const uint16_t *)(vram + ((a + (uint32_t)(y * width + x) * 2) & VRAM_MASK & ~1u)));
            else {
                int bpp = fmt == 2 ? 3 : 4;
                const uint8_t *p = vram + ((a + (uint32_t)(y * width + x) * bpp) & VRAM_MASK);
                c = 0xFF000000u | (p[0] << 16) | (p[1] << 8) | p[2];
            }
            if (c & 0x00FFFFFF) nonblack++;
            g_texbuf[y * width + x] = c;
        }
    if (!nonblack) return 0;
    fbo_ensure();
    static GLuint tex, fbo;
    if (!tex) { glGenTextures(1, &tex); glGenFramebuffers(1, &fbo); }
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, g_texbuf);
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    glFramebufferTexture2D(GL_READ_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, tex, 0);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g_fbo);
    glBlitFramebuffer(0, height, width, 0, 0, 0, g_fbo_w, g_fbo_h, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    g_have_frame = true;
    return nonblack;
}
