#include "fake_bsod.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

void (*FakeBsod_log)(const char* msg) = NULL;

static void dlog(const char* fmt, ...) {
    char buf[256];
    va_list va;
    if (!FakeBsod_log) return;
    va_start(va, fmt);
    _vsnprintf(buf, sizeof buf - 1, fmt, va);   /* CRTDLL has _vsnprintf, not vsnprintf */
    va_end(va);
    buf[sizeof buf - 1] = 0;
    FakeBsod_log(buf);
}

/*
 * Layout follows the Windows 9x exception screen: a light-grey title block with blue text,
 * centred, then white-on-blue text in an 80-column grid, then a centred prompt with a blinking
 * cursor. The wording is the caller's (FakeBsodText).
 */
/*
 * Appended to the window title while the screen is up, so the Close Program dialogue
 * (Ctrl+Alt+Del) lists e.g. "FAKEBSOD - This is not an actual crash".
 */
static const char* const kTitleSuffix = " - This is not an actual crash";

enum { COLS = 80, BLINK_MS = 500 };

/*
 * Windows' 20 static colours: GDI draws its own windows (the Close Program dialogue, message
 * boxes) with palette entries 0-9 and 246-255, assuming these values. In a 256-colour mode
 * with our own palette there, those windows come out in the host program's colours.
 */
static const PALETTEENTRY kStaticLo[10] = {
    {0x00,0x00,0x00,0}, {0x80,0x00,0x00,0}, {0x00,0x80,0x00,0}, {0x80,0x80,0x00,0}, {0x00,0x00,0x80,0},
    {0x80,0x00,0x80,0}, {0x00,0x80,0x80,0}, {0xC0,0xC0,0xC0,0}, {0xC0,0xDC,0xC0,0}, {0xA6,0xCA,0xF0,0},
};
static const PALETTEENTRY kStaticHi[10] = {
    {0xFF,0xFB,0xF0,0}, {0xA0,0xA0,0xA4,0}, {0x80,0x80,0x80,0}, {0xFF,0x00,0x00,0}, {0x00,0xFF,0x00,0},
    {0xFF,0xFF,0x00,0}, {0x00,0x00,0xFF,0}, {0xFF,0x00,0xFF,0}, {0x00,0xFF,0xFF,0}, {0xFF,0xFF,0xFF,0},
};
/*
 * The crash screen borrows three of them, close to what the dialogue expects:
 * 4 (dark blue, 00 00 80 -> 00 00 AA), 247 (grey, A0 A0 A4 -> AA AA AA), 255 (white).
 */
enum { IDX_BLUE = 4, IDX_GREY = 247, IDX_WHITE = 255 };

void FakeBsod_loadSystemColors(IDirectDrawPalette* palette) {
    if (!palette) return;
    IDirectDrawPalette_SetEntries(palette, 0, 0, 10, (PALETTEENTRY*) kStaticLo);
    IDirectDrawPalette_SetEntries(palette, 0, 246, 10, (PALETTEENTRY*) kStaticHi);
}

static void loadCrashColors(IDirectDrawPalette* palette) {
    static const PALETTEENTRY blue = {0x00,0x00,0xAA,0}, grey = {0xAA,0xAA,0xAA,0};
    FakeBsod_loadSystemColors(palette);
    IDirectDrawPalette_SetEntries(palette, 0, IDX_BLUE, 1, (PALETTEENTRY*) &blue);
    IDirectDrawPalette_SetEntries(palette, 0, IDX_GREY, 1, (PALETTEENTRY*) &grey);
}

typedef struct {
    DWORD blue, grey, white; /* pixel values in the surface's format */
    int bytesPerPixel;
} Colours;

static int maskShift(DWORD m) { int s = 0; if (!m) return 0; while (!(m & 1)) { m >>= 1; s++; } return s; }
static int maskBits(DWORD m) { int b = 0; m >>= maskShift(m); while (m & 1) { m >>= 1; b++; } return b; }

static DWORD packRgb(const DDPIXELFORMAT* pf, int r, int g, int b) {
    DWORD out = 0;
    out |= ((DWORD) (r >> (8 - maskBits(pf->dwRBitMask))) << maskShift(pf->dwRBitMask)) & pf->dwRBitMask;
    out |= ((DWORD) (g >> (8 - maskBits(pf->dwGBitMask))) << maskShift(pf->dwGBitMask)) & pf->dwGBitMask;
    out |= ((DWORD) (b >> (8 - maskBits(pf->dwBBitMask))) << maskShift(pf->dwBBitMask)) & pf->dwBBitMask;
    return out;
}

static void putPixel(BYTE* row, int x, int bpp, DWORD v) {
    switch (bpp) {
        case 1: row[x] = (BYTE) v; break;
        case 2: ((WORD*) row)[x] = (WORD) v; break;
        case 3: row[3 * x] = (BYTE) v; row[3 * x + 1] = (BYTE) (v >> 8); row[3 * x + 2] = (BYTE) (v >> 16); break;
        default: ((DWORD*) row)[x] = v; break;
    }
}

/* Text renderer: one line at a time into a 1-bpp top-down DIB, then expanded into the surface. */
typedef struct {
    HDC dc;
    HBITMAP bmp, oldBmp;
    HFONT oldFont;
    BYTE* bits;
    int w, h, stride; /* DIB size (one text line) and bytes per DIB row */
    int cw, ch; /* character cell */
} Text;

static int Text_init(Text* t, int surfaceW) {
    struct { BITMAPINFOHEADER h; RGBQUAD pal[2]; } bi;
    TEXTMETRIC tm;
    memset(t, 0, sizeof *t);
    t->dc = CreateCompatibleDC(NULL);
    if (!t->dc) return FALSE;
    t->oldFont = (HFONT) SelectObject(t->dc, GetStockObject(OEM_FIXED_FONT));
    GetTextMetrics(t->dc, &tm);
    t->cw = tm.tmAveCharWidth > 0 ? tm.tmAveCharWidth : 8;
    t->ch = tm.tmHeight > 0 ? tm.tmHeight : 12;
    t->w = surfaceW;
    t->h = t->ch;
    memset(&bi, 0, sizeof bi);
    bi.h.biSize = sizeof bi.h;
    bi.h.biWidth = t->w;
    bi.h.biHeight = -t->h; /* top-down */
    bi.h.biPlanes = 1;
    bi.h.biBitCount = 1;
    bi.h.biCompression = BI_RGB;
    bi.pal[1].rgbRed = bi.pal[1].rgbGreen = bi.pal[1].rgbBlue = 255;
    t->bmp = CreateDIBSection(t->dc, (BITMAPINFO*) &bi, DIB_RGB_COLORS, (void**) &t->bits, NULL, 0);
    if (!t->bmp || !t->bits) { SelectObject(t->dc, t->oldFont); DeleteDC(t->dc); return FALSE; }
    t->oldBmp = (HBITMAP) SelectObject(t->dc, t->bmp);
    t->stride = ((t->w + 31) / 32) * 4;
    SetBkMode(t->dc, OPAQUE);
    SetBkColor(t->dc, RGB(0, 0, 0)); /* DIB index 0 = background */
    SetTextColor(t->dc, RGB(255, 255, 255)); /* DIB index 1 = ink */
    return TRUE;
}

static void Text_free(Text* t) {
    if (!t->dc) return;
    SelectObject(t->dc, t->oldBmp);
    SelectObject(t->dc, t->oldFont);
    DeleteObject(t->bmp);
    DeleteDC(t->dc);
}

/*
 * Draws `s` at pixel x0 on text row y0 of the locked surface: ink in `fg`, the cell background in
 * `bg` (only under the string's own cells, as on the real screen's title block).
 */
static void Text_draw(Text* t, const DDSURFACEDESC* sd, const Colours* c, int x0, int y0,
                      const char* s, DWORD fg, DWORD bg) {
    int n = (int) strlen(s), x, y;
    int wpx = n * t->cw;
    RECT r;
    r.left = 0;
    r.top = 0;
    r.right = t->w;
    r.bottom = t->h;
    if (x0 < 0) x0 = 0;
    if (x0 + wpx > (int) sd->dwWidth) wpx = (int) sd->dwWidth - x0;
    if (wpx <= 0) return;
    FillRect(t->dc, &r, (HBRUSH) GetStockObject(BLACK_BRUSH));
    TextOutA(t->dc, 0, 0, s, n);
    GdiFlush();
    for (y = 0; y < t->h && y0 + y < (int) sd->dwHeight; y++) {
        const BYTE* src = t->bits + y * t->stride;
        BYTE* dst = (BYTE*) sd->lpSurface + (y0 + y) * sd->lPitch;
        for (x = 0; x < wpx; x++) {
            int ink = (src[x >> 3] >> (7 - (x & 7))) & 1;
            putPixel(dst, x0 + x, c->bytesPerPixel, ink ? fg : bg);
        }
    }
}

static HRESULT lockSurface(IDirectDrawSurface* s, DDSURFACEDESC* sd) {
    HRESULT hr;
    memset(sd, 0, sizeof *sd);
    sd->dwSize = sizeof *sd;
    hr = IDirectDrawSurface_Lock(s, NULL, sd, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL);
    if (hr == DDERR_SURFACELOST && SUCCEEDED(IDirectDrawSurface_Restore(s)))
        hr = IDirectDrawSurface_Lock(s, NULL, sd, DDLOCK_WAIT | DDLOCK_WRITEONLY, NULL);
    return hr;
}

/* Where the text goes (computed once per surface size). */
typedef struct {
    int left, top, lines, cols;
    int promptX, promptY, cursorX;
} Layout;

static void layoutFor(Layout* L, const Text* t, const FakeBsodText* text, int w, int h) {
    int len = text->prompt ? (int) strlen(text->prompt) + 1 : 0; /* one blank before the cursor */
    L->cols = w / t->cw;
    if (L->cols > COLS) L->cols = COLS;
    L->left = (w - L->cols * t->cw) / 2; /* centre the 80-column grid */
    for (L->lines = 0; text->body && text->body[L->lines]; L->lines++) {}
    /* title, blank, body, blank, blank, prompt; vertically centred */
    L->top = (h - (L->lines + 5) * t->ch) / 2;
    if (L->top < 0) L->top = 0;
    L->promptX = L->left + (L->cols - len - 1 > 0 ? (L->cols - len - 1) / 2 : 0) * t->cw;
    L->promptY = L->top + (L->lines + 4) * t->ch;
    L->cursorX = L->promptX + len * t->cw;
}

/*
 * Full redraw: at the start and after the surface was lost (Alt+Tab). Only the cursor cell
 * changes after that; redrawing everything on each blink made the text flash on slow cards.
 */
static void drawScreen(IDirectDrawSurface* primary, Text* t, const Colours* c, const Layout* L,
                       const FakeBsodText* text, int cursorOn) {
    DDSURFACEDESC sd;
    int y, i;
    if (FAILED(lockSurface(primary, &sd))) return;
    for (y = 0; y < (int) sd.dwHeight; y++) {
        BYTE* row = (BYTE*) sd.lpSurface + y * sd.lPitch;
        if (c->bytesPerPixel == 1) memset(row, (int) c->blue, sd.dwWidth);
        else { int x; for (x = 0; x < (int) sd.dwWidth; x++) putPixel(row, x, c->bytesPerPixel, c->blue); }
    }
    if (text->title && text->title[0]) {
        char block[COLS + 3];
        int n;
        _snprintf(block, sizeof block, " %.*s ", COLS, text->title);
        n = (int) strlen(block);
        Text_draw(t, &sd, c, L->left + (L->cols - n > 0 ? (L->cols - n) / 2 : 0) * t->cw, L->top, block,
                  c->blue, c->grey);
    }
    for (i = 0; i < L->lines; i++)
        Text_draw(t, &sd, c, L->left + 2 * t->cw, L->top + (2 + i) * t->ch, text->body[i], c->white, c->blue);
    if (text->prompt && text->prompt[0]) {
        Text_draw(t, &sd, c, L->promptX, L->promptY, text->prompt, c->white, c->blue);
        Text_draw(t, &sd, c, L->cursorX, L->promptY, cursorOn ? "_" : " ", c->white, c->blue);
    }
    IDirectDrawSurface_Unlock(primary, NULL);
}

static void drawCursor(IDirectDrawSurface* primary, Text* t, const Colours* c, const Layout* L, int cursorOn) {
    DDSURFACEDESC sd;
    if (FAILED(lockSurface(primary, &sd))) return;
    Text_draw(t, &sd, c, L->cursorX, L->promptY, cursorOn ? "_" : " ", c->white, c->blue);
    IDirectDrawSurface_Unlock(primary, NULL);
}

int FakeBsod_run(HWND hwnd, IDirectDrawSurface* primary, IDirectDrawPalette* palette,
                 const FakeBsodText* text) {
    DDSURFACEDESC sd;
    PALETTEENTRY savedLo[10], savedHi[10];
    Colours c;
    Text t;
    int quit = FALSE, cursorOn = TRUE, waitingForRelease = FALSE, dirty = FALSE, blink = FALSE;
    Layout L;
    UINT releaseKey = 0;
    DWORD nextBlink;
    char oldTitle[256];
    int retitled = FALSE;

    if (!primary || !text) return FALSE;
    memset(&sd, 0, sizeof sd);
    sd.dwSize = sizeof sd;
    if (FAILED(IDirectDrawSurface_GetSurfaceDesc(primary, &sd))) return FALSE;

    memset(&c, 0, sizeof c);
    c.bytesPerPixel = (int) (sd.ddpfPixelFormat.dwRGBBitCount + 7) / 8;
    if (sd.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8) {
        /*
         * Static colours in 0-9 / 246-255 (so the Close Program dialogue is readable over the
         * crash screen), with the screen's blue, grey and white among them. The caller may
         * rebuild its palette itself, but restore anyway.
         */
        if (!palette || FAILED(IDirectDrawPalette_GetEntries(palette, 0, 0, 10, savedLo)) ||
            FAILED(IDirectDrawPalette_GetEntries(palette, 0, 246, 10, savedHi))) return FALSE;
        loadCrashColors(palette);
        c.blue = IDX_BLUE; c.grey = IDX_GREY; c.white = IDX_WHITE;
    } else {
        c.blue = packRgb(&sd.ddpfPixelFormat, 0x00, 0x00, 0xAA);
        c.grey = packRgb(&sd.ddpfPixelFormat, 0xAA, 0xAA, 0xAA);
        c.white = packRgb(&sd.ddpfPixelFormat, 0xFF, 0xFF, 0xFF);
    }
    if (!Text_init(&t, (int) sd.dwWidth)) {
        if (palette && (sd.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8)) {
            IDirectDrawPalette_SetEntries(palette, 0, 0, 10, savedLo);
            IDirectDrawPalette_SetEntries(palette, 0, 246, 10, savedHi);
        }
        return FALSE;
    }

    if (hwnd) {
        char title[256 + 64];
        int n = GetWindowTextA(hwnd, oldTitle, (int) sizeof oldTitle);
        if (n < 0) n = 0;
        oldTitle[n] = 0;
        memcpy(title, oldTitle, (size_t) n);
        strcpy(title + n, kTitleSuffix);
        retitled = SetWindowTextA(hwnd, title) != 0;
        {
            char check[256 + 64];
            GetWindowTextA(hwnd, check, (int) sizeof check);
            dlog("title: SetWindowText %s, now \"%s\"", retitled ? "ok" : "FAILED", check);
        }
    }

    layoutFor(&L, &t, text, (int) sd.dwWidth, (int) sd.dwHeight);
    drawScreen(primary, &t, &c, &L, text, cursorOn);
    nextBlink = GetTickCount() + BLINK_MS;
    for (;;) {
        MSG msg;
        DWORD now = GetTickCount();
        DWORD wait = (int) (nextBlink - now) > 0 ? nextBlink - now : 0;
        MsgWaitForMultipleObjects(0, NULL, FALSE, wait, QS_ALLINPUT);
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) { dlog("WM_QUIT: quitting"); PostQuitMessage((int) msg.wParam); quit = TRUE; goto done; }
            if (msg.message == WM_KEYDOWN || msg.message == WM_SYSKEYDOWN) {
                UINT vk = (UINT) msg.wParam;
                /*
                 * Only a plain key press dismisses the screen. Windows 95 still delivers the Del of
                 * Ctrl+Alt+Del to the program, so without the Ctrl/Alt check that combination
                 * closed the screen (and restored the title) before the Close Program dialogue
                 * appeared. GetKeyState is the state when this message was posted. (Alt alone turns
                 * keys into WM_SYSKEYDOWN; Ctrl+Alt+key arrives as WM_KEYDOWN, hence both checks.)
                 */
                int chord = msg.message == WM_SYSKEYDOWN ||
                             (GetKeyState(VK_CONTROL) < 0 && GetKeyState(VK_MENU) < 0);
                int repeat = (msg.lParam & (1L << 30)) != 0;
                int modifier = vk == VK_SHIFT || vk == VK_CONTROL || vk == VK_MENU;
                if (!chord && !repeat && !modifier) {
                    /* A new press replaces a pending one whose key-up went to another window. */
                    waitingForRelease = TRUE;
                    releaseKey = vk;
                    dlog("key down 0x%02x: waiting for its release", vk);
                } else {
                    dlog("key down 0x%02x ignored (%s)", vk, chord ? "with Ctrl+Alt or Alt" : repeat ? "repeat" : "modifier");
                }
                continue; /* keys never reach the host's window procedure while this is up */
            }
            if (msg.message == WM_KEYUP || msg.message == WM_SYSKEYUP) {
                if (waitingForRelease && msg.wParam == releaseKey) { dlog("key up 0x%02x: dismissed", releaseKey); goto done; }
                continue;
            }
            if (msg.message == WM_CHAR || msg.message == WM_SYSCHAR) continue;
            if (msg.message == WM_PAINT || msg.message == WM_ACTIVATEAPP || msg.message == WM_ACTIVATE) dirty = TRUE;
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
        /*
         * Diagnostics only: log foreground changes (WM_ACTIVATEAPP is sent, not posted, so it
         * never shows up in this loop).
         */
        if (FakeBsod_log && hwnd) {
            static HWND lastFg;
            HWND fg = GetForegroundWindow();
            if (fg != lastFg) {
                char t[128] = "";
                if (fg) GetWindowTextA(fg, t, sizeof t);
                dlog("foreground: \"%s\"%s", t, fg == hwnd ? " (us)" : "");
                lastFg = fg;
            }
        }
        if ((int) (GetTickCount() - nextBlink) >= 0) {
            cursorOn = !cursorOn;
            nextBlink = GetTickCount() + BLINK_MS;
            blink = TRUE;
        }
        if (IDirectDrawSurface_IsLost(primary) == DDERR_SURFACELOST) {
            if (FAILED(IDirectDrawSurface_Restore(primary))) continue; /* still in the background */
            dirty = TRUE;
        }
        if (dirty) {
            /* back from the background: the host's window procedure may have touched the palette */
            if (palette && (sd.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8)) loadCrashColors(palette);
            drawScreen(primary, &t, &c, &L, text, cursorOn);
            dirty = blink = FALSE;
        } else if (blink && text->prompt && text->prompt[0]) {
            drawCursor(primary, &t, &c, &L, cursorOn);
            blink = FALSE;
        }
    }
done:
    if (retitled) SetWindowTextA(hwnd, oldTitle);
    Text_free(&t);
    if (palette && (sd.ddpfPixelFormat.dwFlags & DDPF_PALETTEINDEXED8)) {
        IDirectDrawPalette_SetEntries(palette, 0, 0, 10, savedLo);
        IDirectDrawPalette_SetEntries(palette, 0, 246, 10, savedHi);
    }
    return quit;
}