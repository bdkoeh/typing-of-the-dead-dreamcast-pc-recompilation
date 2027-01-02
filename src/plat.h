/*
 * Host platform interface.
 *
 * Everything the port needs from the operating system goes through here, so
 * the renderer, input queue, settings, test switches and mixer (gfx.c,
 * audio.c, main.c) hold no Windows, SDL or POSIX calls of their own.
 *
 *   plat_win32.c + audio_win32.c   Windows: Win32 window, WGL, Raw Input, GDI, waveOut, fibers
 *   plat_posix.c                   Linux, shared: clock, folders, threads, ucontext
 *   plat_headless.c                Linux: no window, no graphics, no audio device
 *   plat_sdl2.c                    Linux: SDL2 window, OpenGL context, keyboard and audio
 *   menu_soft.c                    settings panel drawn with a built-in bitmap font (not Windows)
 *
 * Keys are USB HID usage codes (what a Dreamcast keyboard reports); modifier
 * state is in the Dreamcast keyboard's layout: 0x01/0x10 left/right Ctrl,
 * 0x02/0x20 left/right Shift, 0x04/0x40 left/right Alt.
 */
#ifndef TOTD_PLAT_H
#define TOTD_PLAT_H

#include <stddef.h>
#include <stdint.h>

/* ---- A value two threads exchange (emulation, mixer, test threads) ---- */
#ifdef _MSC_VER
#include <intrin.h>
typedef volatile long PlatAtomic;
typedef volatile __int64 PlatAtomic64;
#define plat_xchg(p, v)   _InterlockedExchange((p), (long)(v))
#define plat_xchg64(p, v) _InterlockedExchange64((p), (__int64)(v))
#else
typedef volatile int PlatAtomic;
typedef volatile long long PlatAtomic64;
#define plat_xchg(p, v)   __atomic_exchange_n((p), (int)(v), __ATOMIC_SEQ_CST)
#define plat_xchg64(p, v) __atomic_exchange_n((p), (long long)(v), __ATOMIC_SEQ_CST)
#endif

/* ---- Start-up, clock, folders, threads ---- */
void plat_init(void);                       /* once, before anything else here */
uint64_t plat_ticks_us(void);               /* monotonic microseconds, origin unspecified */
void plat_sleep_ms(uint32_t ms);
void plat_mkdir(const char *path);          /* one level; fine if it exists */
void plat_exit(int code);                   /* leave at once; does not return */
int plat_thread_start(void (*fn)(void *), void *arg);   /* detached; 0 on failure */

/* Calls fn(name, is_dir, user) for each entry of dir, in name order, until it
 * returns non-zero. Returns 0 when the folder cannot be read. */
typedef int (*PlatDirFn)(const char *name, int is_dir, void *user);
int plat_list_dir(const char *dir, PlatDirFn fn, void *user);

/* Runs fn(argc, argv) on a stack large enough for the recompiled code's
 * deepest call chains and returns its result. Windows links with a large
 * stack and calls fn directly. */
int plat_run_main(int (*fn)(int, char **), int argc, char **argv);

/* ---- Coroutines with a stack of their own (the memory card library's
 * cooperative threads, see main.c). The first call to plat_co_current turns
 * the calling context into one. ---- */
void *plat_co_current(void);
void *plat_co_create(size_t stack_bytes, void (*fn)(void *), void *arg);   /* fn must not return */
void plat_co_switch(void *co);
void plat_co_delete(void *co);

/* ---- Window and OpenGL context ---- */
int plat_headless(void);                    /* 1: this build has no window or graphics at all */
void plat_screen_size(int *w, int *h);      /* primary display, pixels */
int plat_window_open(const char *title, int w, int h);   /* client size; not shown yet. <0 on failure */
int plat_gl_create(void);                   /* context made current: 1 = ready, 0 = no graphics here, <0 = failure */
void *plat_gl_proc(const char *name);       /* address of an OpenGL function, NULL if missing */
void plat_gl_swap_interval(int n);
void plat_gl_swap(void);
void plat_window_show(void);
void plat_window_close(void);
void plat_set_title(const char *title);
int plat_set_fullscreen(int on);            /* returns the state afterwards (unchanged if it failed) */
void plat_set_window_size(int w, int h);    /* client size, when not fullscreen; the new size arrives as a resize event */
void plat_open_folder(const char *path);    /* show a folder in the system's file manager */

/* ---- Events. plat_pump_events delivers what has arrived through the totd_ev_*
 * functions below; plat_wait_events sleeps until something arrives or the
 * time is up. ---- */
void plat_pump_events(void);
void plat_wait_events(uint32_t ms);
/* Two keyboards: ask for key events per physical keyboard (totd_ev_raw_key).
 * Returns 0 where that is not available. */
int plat_raw_keyboards(void);
void plat_device_name(void *device, char *out, size_t cap);
/* Test aid (TOTD_AUTOPLAY_POST): queue a key event as if it came from the
 * keyboard; may be called from another thread. vk is a letter, digit or space
 * in ASCII. Returns 0 where that is not available. */
int plat_post_key(int vk, int down);

/* Implemented by gfx.c, called by the platform from plat_pump_events: */
void totd_ev_close(void);                   /* the window's close button */
void totd_ev_quit(void);                    /* the session is ending */
void totd_ev_resize(int w, int h);          /* new client size */
void totd_ev_focus(int gained);
/* A key of the keyboard that has the focus. hid is 0 for keys the game has no
 * use for (they still update the modifiers). repeat: auto-repeat of a held
 * key. alt: the system reports it as an Alt combination (WM_SYSKEYDOWN). */
void totd_ev_key(int hid, int down, int repeat, int alt, unsigned mods);
/* A key of one physical keyboard (after plat_raw_keyboards). mod_bit is the
 * modifier bit when the key is Ctrl, Shift or Alt, else 0. */
void totd_ev_raw_key(void *device, int hid, int down, unsigned mod_bit);

/* ---- Settings panel (F1): BGRA pixels, top row first, MENU_W x MENU_H,
 * valid until the next call; NULL if it cannot be drawn. ---- */
#define MENU_W 760
#define MENU_H 520
enum { PLAT_MENU_OPTION, PLAT_MENU_BUTTON, PLAT_MENU_INFO };
typedef struct {
    const char *title, *version;            /* top left, top right */
    int tabs, tab;                          /* the pages, and the one shown */
    const char *const *tab_name;            /* [tabs] */
    int rows, sel;                          /* sel: the highlighted row, -1 for none */
    const char *const *name;                /* [rows] left column */
    const char *const *value;               /* [rows] right column, as it should be shown */
    const int *bar;                         /* [rows] a slider filled 0-100 beside the value, or -1 */
    const int *kind;                        /* [rows] PLAT_MENU_OPTION, _BUTTON or _INFO (a line to read, never highlighted) */
    const char *desc;                       /* about the highlighted row; wrapped over two lines */
    const char *note;                       /* one highlighted line under it, or "" */
    const char *hint;                       /* the keys; three or more spaces mark where it may break */
} PlatMenu;
const uint32_t *plat_menu_paint(const PlatMenu *m);
/* One character drawn into a w x h cell, a byte per pixel (non-zero = ink).
 * Returns 0 if the platform has no text drawing; the caller then uses its
 * own bitmap font. */
int plat_font_glyph(int ch, int w, int h, uint8_t *px);
/* The built-in bitmap font version (menu_soft.c), for platforms without a text API. */
const uint32_t *menu_soft_paint(const PlatMenu *m);

/* ---- Audio output: 44.1 kHz, 16-bit stereo. Pulls samples with fill() from
 * a thread of the platform's choosing. Returns 0 when no device can be opened
 * (the caller then mixes without one). May not return while the device is
 * open. ---- */
int plat_audio_run(void (*fill)(int16_t *out, int frames));

#endif
