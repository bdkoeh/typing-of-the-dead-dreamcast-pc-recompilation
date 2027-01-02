/**
 * Headless platform layer: no window, no OpenGL, no audio device, no keys.
 *
 * The game's own code runs in full - boot, disc, memory card, sound driver,
 * scheduler - and the display lists it sends are dropped unparsed. With
 * TOTD_AUTOPLAY the automatic typist plays it. This is what builds where no
 * SDL2 development package is installed, and what the unattended checks use.
 * Ctrl+C (or a TERM signal) ends the run the way closing the window would.
 */
#define _POSIX_C_SOURCE 200809L
#include <signal.h>
#include <stdio.h>

#include "plat.h"

static volatile sig_atomic_t g_stop;
static void on_signal(int sig) { (void)sig; g_stop = 1; }

void plat_init(void) {
    struct sigaction sa;
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
}

int plat_headless(void) { return 1; }
void plat_screen_size(int *w, int *h) { *w = 640; *h = 480; }
int plat_window_open(const char *title, int w, int h) { (void)title; (void)w; (void)h; return 0; }
int plat_gl_create(void) { return 0; }
void *plat_gl_proc(const char *name) { (void)name; return NULL; }
void plat_gl_swap_interval(int n) { (void)n; }
void plat_gl_swap(void) { }
void plat_window_show(void) { }
void plat_window_close(void) { }
void plat_set_title(const char *title) { (void)title; }
int plat_set_fullscreen(int on) { (void)on; return 0; }
void plat_set_window_size(int w, int h) { (void)w; (void)h; }

void plat_pump_events(void) { if (g_stop) { g_stop = 0; totd_ev_close(); } }
void plat_wait_events(uint32_t ms) { plat_sleep_ms(ms); }
int plat_raw_keyboards(void) { return 0; }
void plat_device_name(void *device, char *out, size_t cap) { (void)device; snprintf(out, cap, "?"); }
int plat_post_key(int vk, int down) { (void)vk; (void)down; return 0; }

const uint32_t *plat_menu_paint(const PlatMenu *m) { return menu_soft_paint(m); }

int plat_audio_run(void (*fill)(int16_t *out, int frames)) { (void)fill; return 0; }
