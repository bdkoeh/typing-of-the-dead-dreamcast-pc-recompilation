/**
 * Windows side of the platform interface (plat.h), with no external libraries:
 *   - a Win32 window and a WGL OpenGL context
 *   - key messages turned into HID usage codes, Raw Input for two keyboards
 *   - the settings panel's text, drawn with GDI into a bitmap
 *   - the clock, folders, threads and fibers
 * The audio device is in audio_win32.c.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "plat.h"

/* ------------------------------------------------------------------ */
/* Start-up, clock, folders, threads                                   */
/* ------------------------------------------------------------------ */
static LARGE_INTEGER g_qpf;

void plat_init(void) { QueryPerformanceFrequency(&g_qpf); }

uint64_t plat_ticks_us(void) {
    LARGE_INTEGER t;
    if (!g_qpf.QuadPart) QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&t);
    /* whole seconds and the remainder apart: the product would overflow after two days of uptime */
    return (uint64_t)(t.QuadPart / g_qpf.QuadPart) * 1000000u + (uint64_t)(t.QuadPart % g_qpf.QuadPart) * 1000000u / (uint64_t)g_qpf.QuadPart;
}

void plat_sleep_ms(uint32_t ms) { Sleep(ms); }
void plat_mkdir(const char *path) { CreateDirectoryA(path, NULL); }
void plat_exit(int code) { ExitProcess((UINT)code); }

typedef struct { void (*fn)(void *); void *arg; } Start;
static DWORD WINAPI thread_main(LPVOID p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
    return 0;
}
int plat_thread_start(void (*fn)(void *), void *arg) {
    Start *s = malloc(sizeof *s);
    if (!s) return 0;
    s->fn = fn; s->arg = arg;
    HANDLE h = CreateThread(NULL, 0, thread_main, s, 0, NULL);
    if (!h) { free(s); return 0; }
    CloseHandle(h);
    return 1;
}

int plat_list_dir(const char *dir, PlatDirFn fn, void *user) {
    char pat[600]; WIN32_FIND_DATAA fd;
    snprintf(pat, sizeof pat, "%s\\*", dir);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        if (fn(fd.cFileName, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0, user)) break;
    } while (FindNextFileA(h, &fd));
    FindClose(h);
    return 1;
}

/* The executable is linked with a 512 MB stack (CMakeLists.txt). */
int plat_run_main(int (*fn)(int, char **), int argc, char **argv) { return fn(argc, argv); }

/* ---- Coroutines: fibers ---- */
void *plat_co_current(void) {
    static int made;
    if (!made) { made = 1; ConvertThreadToFiber(NULL); }
    return GetCurrentFiber();
}
static void CALLBACK fiber_main(void *p) {
    Start s = *(Start *)p;
    free(p);
    s.fn(s.arg);
}
void *plat_co_create(size_t stack_bytes, void (*fn)(void *), void *arg) {
    Start *s = malloc(sizeof *s);
    if (!s) return NULL;
    s->fn = fn; s->arg = arg;
    void *f = CreateFiber(stack_bytes, fiber_main, s);
    if (!f) free(s);
    return f;
}
void plat_co_switch(void *co) { SwitchToFiber(co); }
void plat_co_delete(void *co) { DeleteFiber(co); }

/* ------------------------------------------------------------------ */
/* Window and OpenGL context                                           */
/* ------------------------------------------------------------------ */
static HWND g_hwnd;
static HDC g_hdc;
static HGLRC g_glrc;
static bool g_fullscreen;
static WINDOWPLACEMENT g_prev_place = { sizeof(WINDOWPLACEMENT) };

int plat_headless(void) { return 0; }

void plat_screen_size(int *w, int *h) {
    SetProcessDPIAware();
    *w = GetSystemMetrics(SM_CXSCREEN); *h = GetSystemMetrics(SM_CYSCREEN);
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

static unsigned key_mods(void) {
    unsigned m = 0;
    if (GetKeyState(VK_LCONTROL) & 0x8000) m |= 0x01;
    if (GetKeyState(VK_LSHIFT) & 0x8000) m |= 0x02;
    if (GetKeyState(VK_LMENU) & 0x8000) m |= 0x04;
    if (GetKeyState(VK_RCONTROL) & 0x8000) m |= 0x10;
    if (GetKeyState(VK_RSHIFT) & 0x8000) m |= 0x20;
    if (GetKeyState(VK_RMENU) & 0x8000) m |= 0x40;
    return m;
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CLOSE:
        totd_ev_close();
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) totd_ev_resize(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_KILLFOCUS:
        totd_ev_focus(0);
        return 0;
    case WM_SETFOCUS:
        totd_ev_focus(1);
        return 0;
    case WM_SYSKEYDOWN:
    case WM_KEYDOWN:
        totd_ev_key(vk_to_hid(wp, lp), 1, (lp & (1 << 30)) != 0, msg == WM_SYSKEYDOWN, key_mods());
        return 0;
    case WM_SYSKEYUP:
    case WM_KEYUP:
        totd_ev_key(vk_to_hid(wp, lp), 0, 0, 0, key_mods());
        return 0;
    case WM_INPUT: {
        RAWINPUT ri; UINT sz = sizeof ri;
        if (GetRawInputData((HRAWINPUT)lp, RID_INPUT, &ri, &sz, sizeof(RAWINPUTHEADER)) == (UINT)-1) break;
        if (ri.header.dwType != RIM_TYPEKEYBOARD) break;
        const RAWKEYBOARD *k = &ri.data.keyboard;
        int vk = k->VKey, down = !(k->Flags & RI_KEY_BREAK), e0 = (k->Flags & RI_KEY_E0) != 0;
        if (vk == 0xFF) break;
        unsigned bit = vk == VK_SHIFT ? (k->MakeCode == 0x36 ? 0x20u : 0x02u)
                     : vk == VK_CONTROL ? (e0 ? 0x10u : 0x01u) : vk == VK_MENU ? (e0 ? 0x40u : 0x04u) : 0u;
        totd_ev_raw_key(ri.header.hDevice, bit ? 0 : vk_to_hid((WPARAM)vk, e0 ? (LPARAM)1 << 24 : 0), down, bit);
        break;
    }
    case WM_SYSCHAR:
        return 0;   /* no beep on Alt+key */
    }
    return DefWindowProc(h, msg, wp, lp);
}

int plat_window_open(const char *title, int w, int h) {
    WNDCLASSA wc = { 0 };
    wc.style = CS_OWNDC;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandle(NULL);
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.lpszClassName = "TotdWindow";
    RegisterClassA(&wc);

    RECT r = { 0, 0, w, h };
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    g_hwnd = CreateWindowA("TotdWindow", title, WS_OVERLAPPEDWINDOW,
                           CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left, r.bottom - r.top,
                           NULL, NULL, wc.hInstance, NULL);
    if (!g_hwnd) return -1;
    g_hdc = GetDC(g_hwnd);
    return 0;
}

int plat_raw_keyboards(void) {
    RAWINPUTDEVICE rid = { 1, 6, 0, g_hwnd };       /* generic desktop, keyboard */
    return RegisterRawInputDevices(&rid, 1, sizeof rid) != 0;
}

void plat_device_name(void *device, char *out, size_t cap) {
    UINT n = (UINT)cap;
    GetRawInputDeviceInfoA((HANDLE)device, RIDI_DEVICENAME, out, &n);
}

int plat_gl_create(void) {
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
    return 1;
}

/* wglGetProcAddress knows only what came after OpenGL 1.1; the rest are
 * plain exports of opengl32.dll. */
void *plat_gl_proc(const char *name) {
    void *p = (void *)wglGetProcAddress(name);
    if (!p || p == (void *)1 || p == (void *)2 || p == (void *)3 || p == (void *)-1) {
        static HMODULE gl;
        if (!gl) gl = GetModuleHandleA("opengl32.dll");
        p = gl ? (void *)GetProcAddress(gl, name) : NULL;
    }
    return p;
}

void plat_gl_swap_interval(int n) {
    BOOL (APIENTRY *swap)(int) = (void *)wglGetProcAddress("wglSwapIntervalEXT");
    if (swap) swap(n);
}

void plat_gl_swap(void) { if (g_hdc) SwapBuffers(g_hdc); }

void plat_window_show(void) { ShowWindow(g_hwnd, SW_SHOW); SetForegroundWindow(g_hwnd); }

void plat_window_close(void) {
    if (g_glrc) { wglMakeCurrent(NULL, NULL); wglDeleteContext(g_glrc); g_glrc = NULL; }
    if (g_hwnd) { ReleaseDC(g_hwnd, g_hdc); DestroyWindow(g_hwnd); g_hwnd = NULL; g_hdc = NULL; }
}

void plat_set_title(const char *title) { if (g_hwnd) SetWindowTextA(g_hwnd, title); }

void plat_set_window_size(int w, int h) {
    if (!g_hwnd || g_fullscreen) return;
    if (IsZoomed(g_hwnd) || IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
    RECT r = { 0, 0, w, h };
    AdjustWindowRect(&r, (DWORD)GetWindowLongPtr(g_hwnd, GWL_STYLE), FALSE);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    MONITORINFO mi = { sizeof mi }; RECT now;
    GetWindowRect(g_hwnd, &now);
    int x = now.left, y = now.top;
    if (GetMonitorInfo(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {    /* centred on the screen it is on */
        x = mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2;
        y = mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2;
        if (y < mi.rcWork.top) y = mi.rcWork.top;
    }
    SetWindowPos(g_hwnd, NULL, x, y, ww, wh, SWP_NOZORDER | SWP_NOOWNERZORDER);
}

void plat_open_folder(const char *path) {
    char full[MAX_PATH];
    if (GetFullPathNameA(path, sizeof full, full, NULL)) ShellExecuteA(NULL, "open", full, NULL, NULL, SW_SHOWNORMAL);
}

int plat_set_fullscreen(int on) {
    if (!g_hwnd || (on != 0) == g_fullscreen) return g_fullscreen;
    DWORD style = (DWORD)GetWindowLongPtr(g_hwnd, GWL_STYLE);
    if (on) {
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
    return g_fullscreen;
}

void plat_pump_events(void) {
    MSG msg;
    while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) totd_ev_quit();
        TranslateMessage(&msg);
        DispatchMessage(&msg);
    }
}

void plat_wait_events(uint32_t ms) { MsgWaitForMultipleObjects(0, NULL, FALSE, ms, QS_ALLINPUT); }

int plat_post_key(int vk, int down) {
    if (vk) PostMessage(g_hwnd, down ? WM_KEYDOWN : WM_KEYUP, (WPARAM)vk, 0);
    return 1;
}

/* One character for the stand-in BIOS font (menu_soft.c): a bold serif, to
 * sit with the game's own lettering, without smoothing since the font is one
 * bit per pixel. */
int plat_font_glyph(int ch, int w, int h, uint8_t *out) {
    static HDC dc; static HBITMAP bmp; static uint32_t *px; static HFONT f_wide, f_half;
    if (w > 24 || h > 24) return 0;
    if (!dc) {
        BITMAPINFO bi; memset(&bi, 0, sizeof bi);
        bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = 24; bi.bmiHeader.biHeight = -24;
        bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
        dc = CreateCompatibleDC(NULL);
        bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
        if (!bmp) return 0;
        SelectObject(dc, bmp);
        f_wide = CreateFontA(-22, 0, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0, "Times New Roman");
        f_half = CreateFontA(-22, 5, 0, 0, FW_BOLD, 0, 0, 0, ANSI_CHARSET, 0, 0, NONANTIALIASED_QUALITY, 0, "Times New Roman");
        SetBkMode(dc, TRANSPARENT); SetTextColor(dc, RGB(0, 0, 0)); SetTextAlign(dc, TA_BASELINE | TA_LEFT);
    }
    if (!px) return 0;
    RECT all = { 0, 0, 24, 24 };
    FillRect(dc, &all, (HBRUSH)GetStockObject(WHITE_BRUSH));
    SelectObject(dc, w >= 24 ? f_wide : f_half);
    char c = (char)ch; SIZE sz = { 0, 0 };
    GetTextExtentPoint32A(dc, &c, 1, &sz);
    TextOutA(dc, sz.cx < w ? (w - sz.cx) / 2 : 0, h - 6, &c, 1);
    GdiFlush();
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) out[y * w + x] = (px[y * 24 + x] & 0xFF) < 128;
    return 1;
}

/* ------------------------------------------------------------------ */
/* Settings panel, drawn with GDI                                      */
/* ------------------------------------------------------------------ */
const uint32_t *plat_menu_paint(const PlatMenu *m) {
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
    const COLORREF BG = RGB(18, 18, 22), RED = RGB(132, 26, 26), DIM = RGB(150, 150, 156), TEXT = RGB(208, 208, 212), WHITE = RGB(255, 255, 255);
    RECT all = { 0, 0, MENU_W, MENU_H };
    HBRUSH bg = CreateSolidBrush(BG), hi = CreateSolidBrush(RED), edge = CreateSolidBrush(DIM),
           line = CreateSolidBrush(RGB(62, 62, 70)), track = CreateSolidBrush(RGB(58, 58, 66)), fill = CreateSolidBrush(RGB(214, 78, 78));
    FillRect(dc, &all, bg); FrameRect(dc, &all, edge);
    /* title, and what this is on the right */
    SelectObject(dc, f_title); SetTextColor(dc, RGB(236, 236, 236));
    RECT r = { 28, 10, 300, 54 };
    DrawTextA(dc, m->title, -1, &r, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    SelectObject(dc, f_small); SetTextColor(dc, DIM);
    RECT rv = { 300, 18, MENU_W - 28, 54 };
    if (m->version) DrawTextA(dc, m->version, -1, &rv, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
    /* the pages */
    SelectObject(dc, f_row);
    for (int i = 0; i < m->tabs; i++) {
        int tw = (MENU_W - 32) / m->tabs;
        RECT t = { 16 + i * tw, 60, 16 + (i + 1) * tw, 94 };
        if (i == m->tab) FillRect(dc, &t, hi);
        SetTextColor(dc, i == m->tab ? WHITE : DIM);
        DrawTextA(dc, m->tab_name[i], -1, &t, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    RECT under = { 16, 94, MENU_W - 16, 96 };
    FillRect(dc, &under, hi);
    /* the rows */
    for (int i = 0; i < m->rows; i++) {
        RECT row = { 16, 106 + i * 34, MENU_W - 16, 106 + i * 34 + 32 };
        int sel = i == m->sel, info = m->kind && m->kind[i] == PLAT_MENU_INFO;
        if (sel) FillRect(dc, &row, hi);
        SetTextColor(dc, sel ? WHITE : TEXT);
        RECT a = { 30, row.top, info ? 300 : 400, row.bottom }, b = { info ? 300 : 400, row.top, MENU_W - 30, row.bottom };
        DrawTextA(dc, m->name[i], -1, &a, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        if (info) SetTextColor(dc, DIM);
        if (m->bar && m->bar[i] >= 0) {         /* a slider, with its value to the right */
            int x0 = 430, x1 = 610, y = (row.top + row.bottom) / 2, at = x0 + (x1 - x0) * (m->bar[i] > 100 ? 100 : m->bar[i]) / 100;
            RECT tr = { x0, y - 4, x1, y + 4 }, fl = { x0, y - 4, at, y + 4 }, knob = { at - 4, y - 10, at + 4, y + 10 };
            HBRUSH kb = CreateSolidBrush(sel ? WHITE : TEXT);
            FillRect(dc, &tr, track); FillRect(dc, &fl, sel ? kb : fill); FillRect(dc, &knob, kb);
            DeleteObject(kb);
            b.left = 620;
        }
        DrawTextA(dc, m->value[i], -1, &b, (info ? DT_LEFT : DT_RIGHT) | DT_SINGLELINE | DT_VCENTER);
    }
    /* about the highlighted row */
    RECT sep = { 16, 420, MENU_W - 16, 421 };
    FillRect(dc, &sep, line);
    SelectObject(dc, f_small);
    SetTextColor(dc, TEXT);
    RECT d = { 30, 426, MENU_W - 30, 466 };
    if (m->desc) DrawTextA(dc, m->desc, -1, &d, DT_LEFT | DT_WORDBREAK);
    SetTextColor(dc, RGB(236, 176, 92));
    RECT n = { 30, 466, MENU_W - 30, 486 };
    if (m->note) DrawTextA(dc, m->note, -1, &n, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    SetTextColor(dc, DIM);
    RECT h = { 16, 490, MENU_W - 16, 514 };
    if (m->hint) DrawTextA(dc, m->hint, -1, &h, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    DeleteObject(bg); DeleteObject(hi); DeleteObject(edge); DeleteObject(line); DeleteObject(track); DeleteObject(fill);
    GdiFlush();
    return px;
}
