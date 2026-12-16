/*
 * fake-bsod-test: exercises fake_bsod.c on its own.
 *
 * fake-bsod-test.exe [8|16] [auto <seconds>] [cad allow|block|ssaver] TEXT...
 *
 * TEXT is what the crash screen says; none of it is built in:
 *   /T:title  /P:prompt  /L:line, or any other argument (a line)  @file (one item per line)
 *   /W:line is a line too; /D:line (plain DOS only, in the DOS version) is ignored here.
 *
 * Opens a 640x480 exclusive full-screen DirectDraw window titled "FAKEBSOD" at 8 bpp (default)
 * or 16 bpp and draws a test pattern. Keys:
 * B or Space   show the crash screen
 * Esc          quit
 * "auto N" also shows the crash screen N seconds after start (and N seconds after each return).
 *
 * What to check (the console window behind it logs everything; Alt+Tab to read it):
 * - the crash screen looks right and the cursor blinks
 * - Ctrl+Alt+Del lists "FAKEBSOD - This is not an actual crash"; after the screen closes the
 * title is "FAKEBSOD" again (logged)
 * - End Task in that dialogue quits (logged as "returned: quit")
 * - the key that dismisses the screen does not reach the program (no "key leaked" line)
 * - 8 bpp: the palette is restored (the swatches at the top are dark blue, grey and white
 * again, and the ramp below is unbroken); the Close Program dialogue shows in its normal
 * colours, over the crash screen and over the test pattern
 * - Alt+Tab away and back while the screen is up: it redraws
 */
#include "fake_bsod.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The crash screen's text, from the command line. */
enum { MAX_LINES = 20, LINE_MAX_CHARS = 80 };
static char g_title[LINE_MAX_CHARS + 1];
static char g_prompt[LINE_MAX_CHARS + 1];
static char g_lines[MAX_LINES][LINE_MAX_CHARS + 1];
static const char* g_body[MAX_LINES + 1]; /* NULL-terminated */
static int g_lineCount;
static const FakeBsodText g_text = { g_title, g_body, g_prompt };

/* One argument, or one line of a text file. Returns FALSE if there are too many lines. */
static int addText(const char* item) {
    if (item[0] == '/' && item[1] && item[2] == ':') {
        switch (item[1] | 0x20) { /* lower case */
            case 't': strncpy(g_title, item + 3, LINE_MAX_CHARS); return TRUE;
            case 'p': strncpy(g_prompt, item + 3, LINE_MAX_CHARS); return TRUE;
            case 'l':
            case 'w': item += 3; break;
            case 'd': return TRUE; /* for plain DOS only */
            default: break;
        }
    }
    if (g_lineCount == MAX_LINES) { printf("more than %d lines of text\n", MAX_LINES); return FALSE; }
    strncpy(g_lines[g_lineCount], item, LINE_MAX_CHARS);
    g_body[g_lineCount] = g_lines[g_lineCount];
    g_lineCount++;
    return TRUE;
}

static int addTextFile(const char* name) {
    char line[256];
    int ok = TRUE;
    FILE* f = fopen(name, "r");
    if (!f) { printf("cannot open %s\n", name); return FALSE; }
    while (ok && fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        int whole = n && line[n - 1] == '\n';
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r' || line[n - 1] == 0x1a)) line[--n] = 0;
        ok = addText(line);
        if (!whole && !feof(f)) { /* skip the rest of an over-long line */
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {}
        }
    }
    fclose(f);
    return ok;
}

static HWND g_hwnd;
static IDirectDraw* g_dd;
static IDirectDrawSurface* g_primary;
static IDirectDrawPalette* g_palette;
static int g_bpp = 8;
static int g_inBsod; /* set while FakeBsod_run is running */
static int g_quit;
static int g_wantBsod;
static int g_needRedraw;
/*
 * Ctrl+Alt+Del experiment: "allow" = DDSCL_ALLOWREBOOT (Windows handles it), "block" = without it,
 * "ssaver" = without it and SPI_SETSCREENSAVERRUNNING (the Win9x screen-saver switch that turns
 * Ctrl+Alt+Del and Alt+Tab off system-wide; reset on exit). Logs what the program can see.
 */
enum { CAD_ALLOW, CAD_BLOCK, CAD_SSAVER };
static int g_cad = CAD_ALLOW;
static int g_ssaverSet;
#ifndef SPI_SETSCREENSAVERRUNNING
#define SPI_SETSCREENSAVERRUNNING 97
#endif
static void ssaverOff(void) {
    if (g_ssaverSet) { UINT old; SystemParametersInfoA(SPI_SETSCREENSAVERRUNNING, FALSE, &old, 0); g_ssaverSet = FALSE; }
}
static DWORD g_dismissedAt; /* GetTickCount() when the crash screen returned */

static void tlog(const char* fmt, ...) {
    va_list va;
    DWORD t = GetTickCount();
    printf("[%6lu.%03lu] ", (unsigned long) (t / 1000) % 1000000, (unsigned long) t % 1000);
    va_start(va, fmt);
    vprintf(fmt, va);
    va_end(va);
    fflush(stdout);
}

static void bsodLog(const char* m) { tlog("  crash screen: %s\n", m); }

static int maskShift(DWORD m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int maskBits(DWORD m) { int b = 0; m >>= maskShift(m); while (m & 1) { m >>= 1; b++; } return b; }
static DWORD pack(const DDPIXELFORMAT* pf, int r, int g, int b) {
    return ((((DWORD) r >> (8 - maskBits(pf->dwRBitMask))) << maskShift(pf->dwRBitMask)) & pf->dwRBitMask) |
           ((((DWORD) g >> (8 - maskBits(pf->dwGBitMask))) << maskShift(pf->dwGBitMask)) & pf->dwGBitMask) |
           ((((DWORD) b >> (8 - maskBits(pf->dwBBitMask))) << maskShift(pf->dwBBitMask)) & pf->dwBBitMask);
}

/*
 * 8 bpp palette laid out as a host program's must be: Windows' 20 static colours stay in 0-9 and
 * 246-255 (so GDI's Close Program dialogue is readable over us; it does not deactivate us or
 * take the foreground, so there is no moment to switch palettes), and a colour ramp fills
 * 10-245. The swatches at the top show 4, 247 and 255, which the crash screen borrows.
 */
enum { SW0 = 4, SW1 = 247, SW2 = 255, RAMP_FIRST = 10, RAMP_N = 236 };
static void makePalette(PALETTEENTRY pe[256]) {
    static const BYTE lo[10][3] = { {0,0,0}, {128,0,0}, {0,128,0}, {128,128,0}, {0,0,128},
                                    {128,0,128}, {0,128,128}, {192,192,192}, {192,220,192}, {166,202,240} };
    static const BYTE hi[10][3] = { {255,251,240}, {160,160,164}, {128,128,128}, {255,0,0}, {0,255,0},
                                    {255,255,0}, {0,0,255}, {255,0,255}, {0,255,255}, {255,255,255} };
    int i;
    memset(pe, 0, 256 * sizeof *pe);
    for (i = 0; i < 10; i++) {
        pe[i].peRed = lo[i][0]; pe[i].peGreen = lo[i][1]; pe[i].peBlue = lo[i][2];
        pe[246 + i].peRed = hi[i][0]; pe[246 + i].peGreen = hi[i][1]; pe[246 + i].peBlue = hi[i][2];
    }
    for (i = RAMP_FIRST; i < RAMP_FIRST + RAMP_N; i++) {
        int h = (i - RAMP_FIRST) * 6 * 256 / RAMP_N, seg = h >> 8, f = h & 255;
        int r = 0, g = 0, b = 0;
        switch (seg) {
            case 0: r = 255; g = f; break;
            case 1: r = 255 - f; g = 255; break;
            case 2: g = 255; b = f; break;
            case 3: g = 255 - f; b = 255; break;
            case 4: r = f; b = 255; break;
            default: r = 255; b = 255 - f; break;
        }
        pe[i].peRed = (BYTE) r; pe[i].peGreen = (BYTE) g; pe[i].peBlue = (BYTE) b;
    }
}

static void drawPattern(void) {
    DDSURFACEDESC sd;
    HRESULT hr;
    int x, y;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    hr = IDirectDrawSurface_Lock(g_primary, NULL, &sd, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL);
    if (hr == DDERR_SURFACELOST && SUCCEEDED(IDirectDrawSurface_Restore(g_primary)))
        hr = IDirectDrawSurface_Lock(g_primary, NULL, &sd, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL);
    if (FAILED(hr)) { tlog("Lock failed: 0x%08lx\n", (unsigned long) hr); return; }
    for (y = 0; y < (int) sd.dwHeight; y++) {
        BYTE* row = (BYTE*) sd.lpSurface + y * sd.lPitch;
        for (x = 0; x < (int) sd.dwWidth; x++) {
            /* top band: three big swatches (palette entries 0, 1, 2 at 8 bpp); below: ramp + grid */
            int idx;
            if (y < 80) idx = x < 213 ? SW0 : x < 426 ? SW1 : SW2;
            else idx = RAMP_FIRST + (x * RAMP_N) / (int) sd.dwWidth;
            if (y >= 80 && ((x % 64) == 0 || (y % 64) == 0)) idx = SW2;
            if (g_bpp == 8) row[x] = (BYTE) idx;
            else {
                static PALETTEENTRY pe[256];
                static int init;
                PALETTEENTRY* p;
                if (!init) { makePalette(pe); init = TRUE; }
                p = &pe[idx];
                ((WORD*) row)[x] = (WORD) pack(&sd.ddpfPixelFormat, p->peRed, p->peGreen, p->peBlue);
            }
        }
    }
    IDirectDrawSurface_Unlock(g_primary, NULL);
}

static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_SYSKEYDOWN:
            tlog("WM_SYSKEYDOWN 0x%02x (Ctrl %s, Alt %s)\n", (unsigned) wp,
                 GetKeyState(VK_CONTROL) < 0 ? "down" : "up", GetKeyState(VK_MENU) < 0 ? "down" : "up");
            break;
        case WM_KEYDOWN:
            if (!(lp & (1L << 30)))
                tlog("WM_KEYDOWN 0x%02x (Ctrl %s, Alt %s)%s\n", (unsigned) wp,
                     GetKeyState(VK_CONTROL) < 0 ? "down" : "up", GetKeyState(VK_MENU) < 0 ? "down" : "up",
                     (wp == VK_DELETE && GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0) ? "  <-- Ctrl+Alt+Del reached us" : "");
            if (g_inBsod) { tlog("BUG: key 0x%02x reached the window procedure during the crash screen\n", (unsigned) wp); return 0; }
            if (GetTickCount() - g_dismissedAt < 300 && g_dismissedAt)
                tlog("key leaked? key down 0x%02x %lu ms after the crash screen closed\n", (unsigned) wp,
                     (unsigned long) (GetTickCount() - g_dismissedAt));
            if (wp == VK_ESCAPE) { tlog("Esc: quitting\n"); PostMessageA(hwnd, WM_CLOSE, 0, 0); }
            else if (wp == 'B' || wp == VK_SPACE) g_wantBsod = TRUE;
            return 0;
        case WM_CHAR:
            if (g_dismissedAt && GetTickCount() - g_dismissedAt < 300)
                tlog("key leaked? WM_CHAR 0x%02x after the crash screen closed\n", (unsigned) wp);
            return 0;
        case WM_ACTIVATEAPP:
            tlog("WM_ACTIVATEAPP %s\n", wp ? "active" : "inactive");
            if (wp) g_needRedraw = TRUE;
            break;
        case WM_SETCURSOR:
            SetCursor(NULL);
            return TRUE;
        case WM_CLOSE:
            tlog("WM_CLOSE (Esc, Alt+F4 or End Task)\n");
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

static int initDirectDraw(void) {
    DDSURFACEDESC sd;
    HRESULT hr;
    if (FAILED(hr = DirectDrawCreate(NULL, &g_dd, NULL))) { tlog("DirectDrawCreate: 0x%08lx\n", (unsigned long) hr); return FALSE; }
    if (FAILED(hr = IDirectDraw_SetCooperativeLevel(g_dd, g_hwnd, DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | (g_cad == CAD_ALLOW ? DDSCL_ALLOWREBOOT : 0)))) {
        tlog("SetCooperativeLevel: 0x%08lx\n", (unsigned long) hr); return FALSE;
    }
    if (FAILED(hr = IDirectDraw_SetDisplayMode(g_dd, 640, 480, (DWORD) g_bpp))) {
        tlog("SetDisplayMode 640x480x%d: 0x%08lx\n", g_bpp, (unsigned long) hr); return FALSE;
    }
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    sd.dwFlags = DDSD_CAPS;
    sd.ddsCaps.dwCaps = DDSCAPS_PRIMARYSURFACE;
    if (FAILED(hr = IDirectDraw_CreateSurface(g_dd, &sd, &g_primary, NULL))) {
        tlog("CreateSurface(primary): 0x%08lx\n", (unsigned long) hr); return FALSE;
    }
    if (g_bpp == 8) {
        PALETTEENTRY pe[256];
        makePalette(pe);
        if (FAILED(hr = IDirectDraw_CreatePalette(g_dd, DDPCAPS_8BIT | DDPCAPS_ALLOW256, pe, &g_palette, NULL))) {
            tlog("CreatePalette: 0x%08lx\n", (unsigned long) hr); return FALSE;
        }
        IDirectDrawSurface_SetPalette(g_primary, g_palette);
    } else {
        memset(&sd, 0, sizeof sd);
        sd.dwSize = sizeof sd;
        IDirectDrawSurface_GetSurfaceDesc(g_primary, &sd);
        tlog("16 bpp masks R %04lx G %04lx B %04lx\n", (unsigned long) sd.ddpfPixelFormat.dwRBitMask,
             (unsigned long) sd.ddpfPixelFormat.dwGBitMask, (unsigned long) sd.ddpfPixelFormat.dwBBitMask);
    }
    return TRUE;
}

static void checkPaletteRestored(void) {
    PALETTEENTRY now[256], want[256];
    int i;
    if (!g_palette) return;
    makePalette(want);
    IDirectDrawPalette_GetEntries(g_palette, 0, 0, 256, now);
    for (i = 0; i < 256; i++) {
        if (now[i].peRed != want[i].peRed || now[i].peGreen != want[i].peGreen || now[i].peBlue != want[i].peBlue) {
            tlog("FAIL: palette entry %d is %u,%u,%u, expected %u,%u,%u\n", i, now[i].peRed, now[i].peGreen,
                 now[i].peBlue, want[i].peRed, want[i].peGreen, want[i].peBlue);
            return;
        }
    }
    tlog("palette restored (all 256 entries)\n");
}

int main(int argc, char** argv) {
    WNDCLASSA wc;
    HINSTANCE inst = GetModuleHandleA(NULL);
    DWORD autoMs = 0, nextAuto = 0;
    int i, shown = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "8")) g_bpp = 8;
        else if (!strcmp(argv[i], "16")) g_bpp = 16;
        else if (!strcmp(argv[i], "auto") && i + 1 < argc) autoMs = (DWORD) atoi(argv[++i]) * 1000;
        else if (!strcmp(argv[i], "cad") && i + 1 < argc) {
            const char* m = argv[++i];
            g_cad = !strcmp(m, "block") ? CAD_BLOCK : !strcmp(m, "ssaver") ? CAD_SSAVER : CAD_ALLOW;
        }
        else if (argv[i][0] == '@') { if (!addTextFile(argv[i] + 1)) return 1; }
        else if (!addText(argv[i])) return 1;
    }
    if (!g_title[0] && !g_prompt[0] && !g_lineCount) {
        printf("usage: fake-bsod-test [8|16] [auto <seconds>] [cad allow|block|ssaver] TEXT...\n"
               "TEXT: /T:title /P:prompt /L:line \"line\" @file\n");
        return 2;
    }
    if (g_cad == CAD_SSAVER) {
        UINT old;
        g_ssaverSet = SystemParametersInfoA(SPI_SETSCREENSAVERRUNNING, TRUE, &old, 0) != 0;
        atexit(ssaverOff);
        tlog("SPI_SETSCREENSAVERRUNNING: %s (Ctrl+Alt+Del and Alt+Tab off until exit)\n", g_ssaverSet ? "ok" : "FAILED");
    }
    FakeBsod_log = bsodLog;
    tlog("Ctrl+Alt+Del mode: %s\n", g_cad == CAD_ALLOW ? "allow (DDSCL_ALLOWREBOOT)" : g_cad == CAD_BLOCK ? "block (no DDSCL_ALLOWREBOOT)" : "ssaver");
    tlog("fake-bsod-test: %d bpp%s. B/Space = crash screen, Esc = quit.\n", g_bpp, autoMs ? ", auto" : "");

    memset(&wc, 0, sizeof wc);
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH) GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = "FakeBsodTest";
    if (!RegisterClassA(&wc)) { tlog("RegisterClass failed\n"); return 1; }
    g_hwnd = CreateWindowExA(WS_EX_TOPMOST, "FakeBsodTest", "FAKEBSOD", WS_POPUP, 0, 0,
                             GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), NULL, NULL, inst, NULL);
    if (!g_hwnd) { tlog("CreateWindow failed\n"); return 1; }
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    if (!initDirectDraw()) { DestroyWindow(g_hwnd); return 1; }
    drawPattern();
    if (autoMs) nextAuto = GetTickCount() + autoMs;

    while (!g_quit) {
        MSG msg;
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { g_quit = TRUE; break; }
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        if (g_quit) break;
        if (autoMs && (int) (GetTickCount() - nextAuto) >= 0) g_wantBsod = TRUE;
        if (g_wantBsod) {
            char title[256];
            int quit;
            g_wantBsod = FALSE;
            tlog("showing the crash screen (#%d)\n", ++shown);
            g_inBsod = TRUE;
            quit = FakeBsod_run(g_hwnd, g_primary, g_palette, &g_text);
            g_inBsod = FALSE;
            g_dismissedAt = GetTickCount();
            /* End Task destroys the window during FakeBsod_run; there is then no title to check. */
            if (IsWindow(g_hwnd)) {
                GetWindowTextA(g_hwnd, title, sizeof title);
                tlog("returned: %s; window title now \"%s\"%s\n", quit ? "quit" : "continue", title,
                     strcmp(title, "FAKEBSOD") ? "  <-- FAIL: not restored" : "");
            } else {
                tlog("returned: %s; window destroyed, title not checked\n", quit ? "quit" : "continue");
            }
            checkPaletteRestored();
            if (quit) break;
            g_needRedraw = TRUE;
            if (autoMs) nextAuto = GetTickCount() + autoMs;
        }
        if (g_needRedraw) { g_needRedraw = FALSE; drawPattern(); }
        /* Log foreground changes (the Close Program dialogue turned out not to take it). */
        {
            static HWND lastFg = (HWND) -1;
            HWND fg = GetForegroundWindow();
            if (fg != lastFg) {
                char t[128] = "";
                if (fg) GetWindowTextA(fg, t, sizeof t);
                tlog("foreground: \"%s\"%s\n", t, fg == g_hwnd ? " (us)" : fg ? "" : " (none)");
                lastFg = fg;
            }
        }
        /*
         * Poll the asynchronous key state too: if Windows swallows the Del key message, the
         * key state may still show it.
         */
        if (g_cad != CAD_ALLOW) {
            /*
             * Bit 15: held now. Bit 0: pressed since the last call, which catches a press
             * and release that fall between two polls (86Box's menu item taps the keys).
             */
            SHORT del = GetAsyncKeyState(VK_DELETE);
            if (del & (SHORT) 0x8001)
                tlog("GetAsyncKeyState: Del %s (Ctrl %s, Alt %s)%s\n", del < 0 ? "held" : "was pressed",
                     GetAsyncKeyState(VK_CONTROL) < 0 ? "down" : "up", GetAsyncKeyState(VK_MENU) < 0 ? "down" : "up",
                     "  <-- detectable by polling");
            MsgWaitForMultipleObjects(0, NULL, FALSE, 10, QS_ALLINPUT);
        } else
        /* nothing animates: sleep until input, or until the auto timer is due */
        if (autoMs) {
            int left = (int) (nextAuto - GetTickCount());
            MsgWaitForMultipleObjects(0, NULL, FALSE, left > 0 ? (DWORD) left : 0, QS_ALLINPUT);
        } else {
            MsgWaitForMultipleObjects(0, NULL, FALSE, 100, QS_ALLINPUT); /* wake to poll the foreground */
        }
    }

    tlog("exiting\n");
    ssaverOff();
    if (g_palette) IDirectDrawPalette_Release(g_palette);
    if (g_primary) IDirectDrawSurface_Release(g_primary);
    if (g_dd) {
        IDirectDraw_RestoreDisplayMode(g_dd);
        IDirectDraw_SetCooperativeLevel(g_dd, g_hwnd, DDSCL_NORMAL);
        IDirectDraw_Release(g_dd);
    }
    if (IsWindow(g_hwnd)) DestroyWindow(g_hwnd);
    return 0;
}