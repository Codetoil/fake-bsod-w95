# Fake BSOD for Windows 95

A Windows 9x-style "fatal exception" screen drawn with DirectDraw, for full-screen programs
that want to fake a crash.

- `fake-bsod/fake_bsod.c`, `fake_bsod.h`: the screen. `FakeBsod_run(hwnd, primary, palette, text)`
  draws on the primary surface (8, 16, 24 or 32 bpp), blinks the cursor, waits for a plain key
  press and returns; it returns nonzero if the program was asked to quit instead. While it is
  up, " - This is not an actual crash" is appended to the window title, so the Close Program
  dialogue (Ctrl+Alt+Del) lists it that way.
- `fake-bsod/main.c`: a test program. It opens a 640x480 full-screen window titled
  "FAKEBSOD", draws a test pattern and shows the screen on B or Space (Esc quits); it logs
  what happens to its console. `fake_bsod [8|16] [auto <seconds>] [cad allow|block|ssaver]`.
- `toolchain/`: the per-host Pentium (P5) mingw-w64 sysroot used to build for Windows 95; see
  `toolchain/README.md`.

## Text

No text is built in. A host program passes a `FakeBsodText` (title, lines, prompt) to
`FakeBsod_run`. The test program takes it from its arguments:

```
fake_bsod /T:Windows "A fatal exception has occurred." /P:"Press any key to continue"
fake_bsod 16 @fake_bsod.txt
```

`/T:` is the title, `/P:` the prompt, and `/L:` or any other argument a line. `@file` reads one item
per line without quotes; `fake-bsod/fake_bsod.txt` is an example. The same files work with the DOS
version: `/W:` lines are shown and `/D:` lines ignored. Up to 20 lines of 80 characters.

## Requirements for the host program

- Call `SetCooperativeLevel` with `DDSCL_EXCLUSIVE | DDSCL_FULLSCREEN | DDSCL_ALLOWREBOOT`.
  Without `DDSCL_ALLOWREBOOT`, Ctrl+Alt+Del does nothing in full screen, and the screen tells
  the user to press it.
- At 8 bpp, keep Windows' 20 static colours in palette entries 0-9 and 246-255. GDI draws the
  Close Program dialogue with them, and that dialogue neither deactivates the program nor takes
  the foreground, so there is no moment to switch palettes. The screen itself borrows entries
  4, 247 and 255 and restores them when it returns.

A program cannot see Ctrl+Alt+Del on Windows 95: the keyboard driver swallows the Del key even
with `SPI_SETSCREENSAVERRUNNING`, so the test program's `cad block` and `cad ssaver` modes only
log what does arrive.

## Building

Build the sysroot once per host (`toolchain/README.md`), then configure `fake-bsod/` with one
of its CMake presets, `win95-debug` or `win95-release`.

## License

This repository is licensed under the MIT License (see `LICENSE`), except for
`fake-bsod/include/`. Those are DirectX headers from mingw-w64, derived from the Wine
project, and remain under the GNU Lesser General Public License, version 2.1 or later, as
stated in each file.
