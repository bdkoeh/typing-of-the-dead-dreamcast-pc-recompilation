/**
 * The parts of the platform interface (plat.h) that are the same for every
 * Linux build, headless or SDL2: the clock, folders, threads, the coroutines
 * for the memory card library and the large stack the game runs on.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#include "plat.h"

#ifndef MAP_STACK
#define MAP_STACK 0
#endif
#ifndef MAP_NORESERVE
#define MAP_NORESERVE 0
#endif

/* ------------------------------------------------------------------ */
/* Clock, folders, threads                                             */
/* ------------------------------------------------------------------ */
uint64_t plat_ticks_us(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

void plat_sleep_ms(uint32_t ms) {
    struct timespec t = { (time_t)(ms / 1000), (long)(ms % 1000) * 1000000L };
    while (nanosleep(&t, &t) != 0) { }
}

void plat_mkdir(const char *path) { mkdir(path, 0777); }

void plat_exit(int code) { fflush(NULL); _exit(code); }

typedef struct { void (*fn)(void *); void *arg; } Start;
static void *thread_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return NULL;
}
int plat_thread_start(void (*fn)(void *), void *arg) {
    pthread_t t;
    Start *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn; s->arg = arg;
    if (pthread_create(&t, NULL, thread_main, s) != 0) { free(s); return 0; }
    pthread_detach(t);
    return 1;
}

int plat_list_dir(const char *dir, PlatDirFn fn, void *user) {
    struct dirent **list;
    int n = scandir(dir, &list, NULL, alphasort), stop = 0;
    if (n < 0) return 0;
    for (int i = 0; i < n; i++) {
        const char *name = list[i]->d_name;
        if (!stop && strcmp(name, ".") && strcmp(name, "..")) {
            char path[1024]; struct stat st;
            snprintf(path, sizeof path, "%s/%s", dir, name);
            stop = fn(name, stat(path, &st) == 0 && S_ISDIR(st.st_mode), user);
        }
        free(list[i]);
    }
    free(list);
    return 1;
}

/* ------------------------------------------------------------------ */
/* Stacks                                                              */
/* ------------------------------------------------------------------ */
/* Address space only: pages that are never touched cost nothing. The lowest
 * pages are made inaccessible, so running off the end is a clean fault. */
static void *stack_map(size_t bytes) {
    void *p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_STACK, -1, 0);
    if (p == MAP_FAILED) return NULL;
    mprotect(p, 65536, PROT_NONE);
    return p;
}

/* The recompiled code recurses deeply (the scene graph traversal most of
 * all): Windows links with a 512 MB stack. A process's main stack is 8 MB
 * here and its limit is the user's to set, so the game gets a stack of its
 * own instead and stays on the main thread, which is where a window system
 * wants its events handled. TOTD_STACK_MB=n changes the size. */
static ucontext_t g_back, g_game;
static int (*g_fn)(int, char **);
static int g_argc, g_result;
static char **g_argv;
static void game_entry(void) { g_result = g_fn(g_argc, g_argv); }

int plat_run_main(int (*fn)(int, char **), int argc, char **argv) {
    size_t mb = 512;
    const char *e = getenv("TOTD_STACK_MB");
    if (e && atoi(e) >= 16) mb = (size_t)atoi(e);
    void *stack = stack_map(mb << 20);
    if (!stack || getcontext(&g_game) != 0) {
        fprintf(stderr, "[PLAT] cannot make a %zu MB stack, running on the default one\n", mb);
        return fn(argc, argv);
    }
    g_fn = fn; g_argc = argc; g_argv = argv;
    g_game.uc_stack.ss_sp = stack;
    g_game.uc_stack.ss_size = mb << 20;
    g_game.uc_link = &g_back;
    makecontext(&g_game, game_entry, 0);
    swapcontext(&g_back, &g_game);
    return g_result;
}

/* ---- Coroutines: ucontext. The one that was running first (the game's own
 * stack) has no stack of ours; its context is filled in when it is left. ---- */
typedef struct Co { ucontext_t uc; void (*fn)(void *); void *arg; void *stack; size_t bytes; } Co;
static Co g_co_first, *g_co_cur;

void *plat_co_current(void) {
    if (!g_co_cur) g_co_cur = &g_co_first;
    return g_co_cur;
}
static void co_entry(void) {
    Co *c = g_co_cur;
    c->fn(c->arg);
    fprintf(stderr, "[PLAT] a coroutine returned\n");
    abort();
}
void *plat_co_create(size_t stack_bytes, void (*fn)(void *), void *arg) {
    /* A Windows fiber gets the executable's stack reserve whatever it asks
     * for; these run the same recompiled code, so be as generous. */
    size_t bytes = stack_bytes < ((size_t)64 << 20) ? ((size_t)64 << 20) : stack_bytes;
    Co *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->stack = stack_map(bytes);
    if (!c->stack || getcontext(&c->uc) != 0) { if (c->stack) munmap(c->stack, bytes); free(c); return NULL; }
    c->bytes = bytes; c->fn = fn; c->arg = arg;
    c->uc.uc_stack.ss_sp = c->stack;
    c->uc.uc_stack.ss_size = bytes;
    c->uc.uc_link = NULL;
    makecontext(&c->uc, co_entry, 0);
    return c;
}
void plat_co_switch(void *co) {
    Co *from = plat_co_current(), *to = co;
    if (from == to) return;
    g_co_cur = to;
    swapcontext(&from->uc, &to->uc);
}
void plat_co_delete(void *co) {
    Co *c = co;
    if (!c || c == &g_co_first || c == g_co_cur) return;
    munmap(c->stack, c->bytes);
    free(c);
}
