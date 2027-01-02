/**
 * SDL2 platform layer (Linux desktop, Steam Deck): window, OpenGL context,
 * keyboard, fullscreen and the audio device. The clock, threads and stacks
 * are in plat_posix.c; the settings panel's text is menu_soft.c.
 *
 * STATUS: NOT YET COMPILED OR RUN. Written against the SDL 2.0.x API on a
 * machine without the SDL2 headers; only its syntax has been checked, against
 * a hand-written stand-in for SDL.h. Expect to fix things the first time it
 * is built with the SDL2 development package installed, and treat window,
 * picture, keys and sound on Linux as untested until someone has played it.
 *
 * Not here yet: two keyboards (SDL2 does not say which keyboard a key came
 * from; plat_raw_keyboards answers no and the game uses one).
 */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plat.h"

static SDL_Window *g_win;
static SDL_GLContext g_ctx;
static int g_fullscreen;
static volatile int g_sdl_up;               /* SDL_Init has finished (the mixer thread waits for it) */

void plat_init(void) {
    if (g_sdl_up) return;
    /* Ctrl+C in the terminal arrives as SDL_QUIT, so the settings and the
     * typing log are written the way they are when the window is closed. */
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0)
        printf("[SDL] cannot start: %s\n", SDL_GetError());
    g_sdl_up = 1;
}

int plat_headless(void) { return 0; }

void plat_screen_size(int *w, int *h) {
    SDL_DisplayMode dm;
    if (SDL_GetDesktopDisplayMode(0, &dm) == 0 && dm.w > 0 && dm.h > 0) { *w = dm.w; *h = dm.h; }
    else { *w = 1280; *h = 800; }
}

static void report_size(void) {
    int w = 0, h = 0;
    if (!g_win) return;
    SDL_GL_GetDrawableSize(g_win, &w, &h);      /* pixels, which is what the renderer works in */
    totd_ev_resize(w, h);
}

int plat_window_open(const char *title, int w, int h) {
    if (!SDL_WasInit(SDL_INIT_VIDEO)) return -1;
    /* The renderer is written for a compatibility context: GLSL 1.30 and
     * vertex attributes without a vertex array object. Asking for 3.0 with no
     * profile gets that from Mesa and from the vendor drivers. */
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
    SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
    SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
    g_win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, w, h,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN);
    if (!g_win) { printf("[SDL] cannot create the window: %s\n", SDL_GetError()); return -1; }
    return 0;
}

int plat_gl_create(void) {
    if (!g_win) return -1;
    g_ctx = SDL_GL_CreateContext(g_win);
    if (!g_ctx) {
        /* Some drivers only offer a compatibility context when no version is asked for. */
        SDL_GL_ResetAttributes();
        SDL_GL_SetAttribute(SDL_GL_DOUBLEBUFFER, 1);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 24);
        g_ctx = SDL_GL_CreateContext(g_win);
    }
    if (!g_ctx) { printf("[SDL] cannot create an OpenGL context: %s\n", SDL_GetError()); return -1; }
    if (SDL_GL_MakeCurrent(g_win, g_ctx) != 0) { printf("[SDL] cannot use the OpenGL context: %s\n", SDL_GetError()); return -1; }
    report_size();
    return 1;
}

void *plat_gl_proc(const char *name) { return SDL_GL_GetProcAddress(name); }
void plat_gl_swap_interval(int n) { SDL_GL_SetSwapInterval(n); }
void plat_gl_swap(void) { if (g_win) SDL_GL_SwapWindow(g_win); }

void plat_window_show(void) {
    if (!g_win) return;
    SDL_ShowWindow(g_win);
    SDL_RaiseWindow(g_win);
    report_size();
}

void plat_window_close(void) {
    if (g_ctx) { SDL_GL_DeleteContext(g_ctx); g_ctx = NULL; }
    if (g_win) { SDL_DestroyWindow(g_win); g_win = NULL; }
    SDL_Quit();
}

void plat_set_title(const char *title) { if (g_win) SDL_SetWindowTitle(g_win, title); }

void plat_set_window_size(int w, int h) {
    if (!g_win || g_fullscreen) return;
    SDL_SetWindowSize(g_win, w, h);
    SDL_SetWindowPosition(g_win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    report_size();
}

int plat_set_fullscreen(int on) {
    if (!g_win || (on != 0) == g_fullscreen) return g_fullscreen;
    /* The desktop's own mode: no mode switch, and what a Steam Deck expects. */
    if (SDL_SetWindowFullscreen(g_win, on ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0) == 0) {
        g_fullscreen = on != 0;
        SDL_ShowCursor(on ? SDL_DISABLE : SDL_ENABLE);
        report_size();
    }
    return g_fullscreen;
}

/* ------------------------------------------------------------------ */
/* Keyboard                                                            */
/* ------------------------------------------------------------------ */
/* An SDL scancode is the key's USB HID usage code already - the same thing a
 * Dreamcast keyboard reports - so most keys pass straight through.
 *
 * Letters go by what the key types in the user's layout instead, as they do
 * on Windows: the game reads the codes as a US keyboard, so on an AZERTY
 * layout the key marked A must arrive as the code for A, not as the code of
 * the position it sits in. Digits and punctuation go by position. */
static int key_to_hid(const SDL_Keysym *k) {
    int sc = (int)k->scancode;
    if (k->sym >= 'a' && k->sym <= 'z') return 0x04 + (int)(k->sym - 'a');
    if (sc >= 0x04 && sc <= 0x1D) {                         /* a letter position that types no letter here */
        switch (k->sym) {
        case '-': return 0x2D; case '=': return 0x2E; case ';': return 0x33; case '\'': return 0x34;
        case ',': return 0x36; case '.': return 0x37; case '/': return 0x38;
        default: return 0;
        }
    }
    if (sc >= 0x1E && sc <= 0x63 && sc != 0x32) return sc;  /* digits, Enter .. keypad '.', as the Windows table */
    return 0;
}

/* Modifier state in the Dreamcast keyboard's bit layout. */
static unsigned mods_of(Uint16 m) {
    unsigned o = 0;
    if (m & KMOD_LCTRL) o |= 0x01;
    if (m & KMOD_LSHIFT) o |= 0x02;
    if (m & KMOD_LALT) o |= 0x04;
    if (m & KMOD_RCTRL) o |= 0x10;
    if (m & KMOD_RSHIFT) o |= 0x20;
    if (m & KMOD_RALT) o |= 0x40;
    return o;
}
static unsigned mod_bit(SDL_Scancode sc) {
    switch (sc) {
    case SDL_SCANCODE_LCTRL: return 0x01;
    case SDL_SCANCODE_LSHIFT: return 0x02;
    case SDL_SCANCODE_LALT: return 0x04;
    case SDL_SCANCODE_RCTRL: return 0x10;
    case SDL_SCANCODE_RSHIFT: return 0x20;
    case SDL_SCANCODE_RALT: return 0x40;
    default: return 0;
    }
}

static void on_key(const SDL_KeyboardEvent *k) {
    int down = k->type == SDL_KEYDOWN;
    unsigned mods = mods_of(k->keysym.mod), own = mod_bit(k->keysym.scancode);
    /* The state the event carries may or may not count the key itself yet. */
    if (own) { if (down) mods |= own; else mods &= ~own; }
    /* alt: what Windows reports as a system key - Alt held, Ctrl not. */
    int alt = down && (mods & 0x44) && !(mods & 0x11);
    totd_ev_key(key_to_hid(&k->keysym), down, down && k->repeat, alt, mods);
}

void plat_pump_events(void) {
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
            totd_ev_close();
            break;
        case SDL_WINDOWEVENT:
            if (e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED) report_size();
            else if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) totd_ev_focus(0);
            else if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED) totd_ev_focus(1);
            break;
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            on_key(&e.key);
            break;
        default:
            break;
        }
    }
}

void plat_wait_events(uint32_t ms) { SDL_WaitEventTimeout(NULL, (int)ms); }

int plat_raw_keyboards(void) { return 0; }
void plat_device_name(void *device, char *out, size_t cap) { (void)device; snprintf(out, cap, "?"); }

/* Test aid: a key event from another thread. vk is an upper-case letter, a
 * digit or a space in ASCII (which is what the Windows key codes are). */
int plat_post_key(int vk, int down) {
    SDL_Event e;
    if (!vk) return 1;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.windowID = g_win ? SDL_GetWindowID(g_win) : 0;
    if (vk >= 'A' && vk <= 'Z') { e.key.keysym.sym = (SDL_Keycode)(vk - 'A' + 'a'); e.key.keysym.scancode = (SDL_Scancode)(SDL_SCANCODE_A + (vk - 'A')); }
    else if (vk >= '1' && vk <= '9') { e.key.keysym.sym = (SDL_Keycode)vk; e.key.keysym.scancode = (SDL_Scancode)(SDL_SCANCODE_1 + (vk - '1')); }
    else if (vk == '0') { e.key.keysym.sym = SDLK_0; e.key.keysym.scancode = SDL_SCANCODE_0; }
    else if (vk == ' ') { e.key.keysym.sym = SDLK_SPACE; e.key.keysym.scancode = SDL_SCANCODE_SPACE; }
    else return 1;
    SDL_PushEvent(&e);
    return 1;
}

const uint32_t *plat_menu_paint(const PlatMenu *m) { return menu_soft_paint(m); }

/* ------------------------------------------------------------------ */
/* Audio                                                               */
/* ------------------------------------------------------------------ */
static void (*g_fill)(int16_t *out, int frames);

static void SDLCALL audio_cb(void *user, Uint8 *stream, int len) {
    int16_t *out = (int16_t *)stream;
    int frames = len / 4;
    (void)user;
    while (frames > 0) {                    /* the mixer takes at most 2048 frames a call */
        int n = frames > 1024 ? 1024 : frames;
        g_fill(out, n);
        out += n * 2; frames -= n;
    }
}

/* Called on the mixer's thread, which was started before the window exists:
 * wait for SDL itself first. The device then pulls from fill() on SDL's audio
 * thread, and this returns. */
int plat_audio_run(void (*fill)(int16_t *out, int frames)) {
    SDL_AudioSpec want, have;
    SDL_AudioDeviceID dev;
    for (int i = 0; i < 1000 && !g_sdl_up; i++) plat_sleep_ms(10);
    if (!g_sdl_up || SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return 0;
    memset(&want, 0, sizeof want);
    want.freq = 44100;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = 1024;                    /* 23 ms */
    want.callback = audio_cb;
    g_fill = fill;
    dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);    /* no changes allowed: SDL converts if the device differs */
    if (!dev) { printf("[SDL] no audio device: %s\n", SDL_GetError()); return 0; }
    SDL_PauseAudioDevice(dev, 0);
    return 1;
}
