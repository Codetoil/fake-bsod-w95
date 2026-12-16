#ifndef FAKE_BSOD_H
#define FAKE_BSOD_H

/*
 * Windows 9x-style "fatal exception" screen, for full-screen programs that want to fake a crash.
 * Draws onto the primary surface through DirectDraw, waits for a key, and returns.
 *
 * Works on 8 bpp (loads Windows' 20 static colours into entries 0-9 and 246-255, using 4, 247
 * and 255 for its own blue, grey and white; restored on return) and 16/24/32 bpp surfaces. The text is rendered with GDI's OEM fixed font into a 1-bpp DIB and copied in, so
 * nothing depends on GDI's palette matching on a DirectDraw DC.
 */

#include <windows.h>
#include <ddraw.h>

/*
 * What the screen says. None of it is built in. title and prompt may be NULL or "" to leave them
 * out (without a prompt there is no cursor either); body is a NULL-terminated array of lines,
 * or NULL for none. The screen is laid out as on an 80-column display.
 */
typedef struct {
    const char* title;
    const char* const* body;
    const char* prompt;
} FakeBsodText;

/*
 * If the text tells the user Ctrl+Alt+Del opens the Close Program dialogue, the host program must
 * allow it: in exclusive full-screen mode DirectDraw disables Ctrl+Alt+Del unless
 * SetCooperativeLevel gets DDSCL_ALLOWREBOOT (DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN |
 * DDSCL_ALLOWREBOOT).
 */

/*
 * Loads Windows' 20 static colours into palette entries 0-9 and 246-255, where GDI expects
 * them when it draws over a 256-colour full-screen program (the Close Program dialogue). The
 * crash screen does this itself; the host program should simply never change those entries.
 */
void FakeBsod_loadSystemColors(IDirectDrawPalette* palette);

/* Optional diagnostics (title changes, keys, focus); NULL = silent. */
extern void (*FakeBsod_log)(const char* msg);

/*
 * Returns true if the user asked to quit instead (WM_QUIT arrived; it is re-posted).
 * hwnd: the program's window. primary: the visible surface. palette: the 8-bit palette attached to
 * primary, or NULL in 16/24/32 bpp.
 */
int FakeBsod_run(HWND hwnd, IDirectDrawSurface* primary, IDirectDrawPalette* palette,
                 const FakeBsodText* text);

#endif