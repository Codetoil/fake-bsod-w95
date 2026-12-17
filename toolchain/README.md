# Per-host Win95 (P5) toolchain sysroot

The projects in this repository cross-compile for Windows 95 on a P5 Pentium (86Box). The distro
mingw-w64 runtime (libcrtdll.a, libmingwex.a, libmingw32.a) is prebuilt for i686 and contains
Pentium Pro-only instructions (CMOV etc.), e.g. in `sqrt`, `pow`, `strtof` and mingw's printf.
Running those on a P5 crashes with "invalid instruction".

`build-sysroot.sh` rebuilds the mingw-w64 headers and CRT from source with `-march=pentium` and
`--with-default-msvcrt=crtdll`, and GCC's target libraries from source with `--with-arch=pentium`. The CRT has to match the host's own `i686-w64-mingw32-gcc`,
which differs between distributions and releases. So each host builds its own sysroot inside
the repository (`<repo>` below is wherever it's checked out; it need not
be in your home directory):

```
<repo>/toolchain/sysroot/<hostname>/include   mingw-w64 headers (__MSVCRT_VERSION__ = 0x00, CRTDLL)
<repo>/toolchain/sysroot/<hostname>/lib       crt2.o, libcrtdll.a (= libmsvcrt.a), libmingwex.a, import libs
```

The script finds `<repo>` from its own location (`toolchain/..`), so it can be run from any
directory. Each project's `win95-toolchain.cmake` finds it as the project's parent directory,
then looks up `<repo>/toolchain/sysroot/<hostname>` (hostname as reported by CMake, which
matches `hostname`). If that sysroot is present, the toolchain uses it.
If it is missing, the toolchain falls back to the distro mingw-w64 with the old CRTDLL specs
patch, and configure prints which one it picked:

```
-- win95: using per-host sysroot <repo>/toolchain/sysroot/<hostname>
-- win95: no sysroot at ...; using distro mingw-w64 + CRTDLL specs (run <repo>/toolchain/build-sysroot.sh ...)
```

## Building on a host

Do this once per machine, and again after the distro's mingw-w64 GCC is upgraded.

1. **Prerequisites** (Debian/Ubuntu package names):
   `gcc-mingw-w64-i686-win32 binutils-mingw-w64-i686 make cmake ninja-build`, and for GCC's
   libraries `g++ libgmp-dev libmpfr-dev libmpc-dev flex bison texinfo` (and `wine` if you
   want to run the test exes locally). Projects are built with the distro cross compiler; only
   its libraries are replaced.

2. **mingw-w64 source.** The build was written against the `v14.x` release branch at commit
   `8acff4e19` (2026-05-23; `v14.0.0` plus two fixes). Check out the same commit on every host
   so the sysroots agree:
   ```sh
   git clone -b v14.x https://git.code.sf.net/p/mingw-w64/mingw-w64 <mingw-w64 source>
   git -C <mingw-w64 source> checkout 8acff4e19
   ```

3. **GCC source**, the same major release as `i686-w64-mingw32-gcc -dumpversion`. For GCC 13:
   ```sh
   curl -O https://ftp.gnu.org/gnu/gcc/gcc-13.2.0/gcc-13.2.0.tar.xz
   curl -O https://ftp.gnu.org/gnu/gcc/gcc-13.2.0/gcc-13.2.0.tar.xz.sig
   curl -O https://ftp.gnu.org/gnu/gnu-keyring.gpg
   gpg --no-default-keyring --keyring ./gnu-keyring.gpg --verify gcc-13.2.0.tar.xz.sig
   tar -xf gcc-13.2.0.tar.xz
   ```

4. **Build** (about 10–20 min depending on the machine; `JOBS` defaults to `nproc`; the build
   tree takes about 2 GB and can be deleted afterwards):
   ```sh
   <repo>/toolchain/build-sysroot.sh <mingw-w64 source> <GCC source>
   # add WITH_WINPTHREADS=1 to also build static winpthreads (not needed; GCC uses win32 threads)
   ```
   What the script does:
   - Runs `make distclean` in the source tree if it was configured in-tree (an in-tree
     configure blocks out-of-tree builds).
   - Builds out-of-tree in `<mingw-w64 source>/build-<hostname>/`, so hosts sharing one source tree
     don't collide. It logs to `configure.log`/`make.log` in each step's directory.
   - Wipes and reinstalls `<repo>/toolchain/sysroot/<hostname>/`.
   - Adds `toolchain/p5math.c` (`asin`, `atan`) to the sysroot's `libmingwex.a`. mingw-w64's
     `crtdll.def` exports `asin`, `atan`, `atan2`, `cos`, `exp`, `fabs` and `ldexp` only as
     `DATA`, and nothing in mingw-w64 supplies code for `asin` or `atan`. Without it, a call
     to either links as an auto-imported data reference. The call then jumps into the import
     table, and fixing up that reference at startup runs a CMOV in the CRT.
   - Builds GCC's compiler proper (not installed), then `libgcc`, `libgcc_eh`, `libgcc_s`,
     `libatomic`, `libssp` and `libquadmath` for the Pentium, and installs them into the
     sysroot, where the toolchain's `-B<sysroot>/lib/` makes GCC use them instead of its own.
     It also installs `quadmath.h` and `quadmath_weak.h` from the same GCC source, for a GCC
     that comes without them (a distribution GCC's own copies are searched first).
   - Replaces `ssp.o` in `libssp.a` with `toolchain/win95ssp.c`: GCC's version imports CryptoAPI
     functions the original Windows 95 does not export, so `-fstack-protector` programs would
     not load.
   - Rebuilds `fegetenv` and `fegetexceptflag` in `libmingwex.a` with an SSE test: upstream calls `STMXCSR`
     unconditionally, so they, `feclearexcept` and friends fault on a P5.
   - Verifies the result: the installed objects must contain no P6, MMX or SSE instructions,
     every `DATA`-only CRTDLL math function must have code in the sysroot, and the headers must
     default to CRTDLL. It exits non-zero if any check fails.

5. **Reconfigure projects** so CMake picks up the sysroot (the toolchain file is only read at
   configure time):
   ```sh
   cd <repo>/<project>
   cmake --preset win95-release --fresh && cmake --build --preset win95-release
   ```

### Multiple hosts

Each machine has its own checkout of this repository, at whatever path suits it. Its
`.gitignore` excludes `toolchain/sysroot/` and `cmake-build-*/`: both are per-host build output
(absolute paths, host-specific CMake caches, CRTs matched to that host's GCC) and must not be shared.
On each host, check out the repository, clone mingw-w64 and get GCC (steps 2 and 3), build the
sysroot (step 4), and configure the projects there (step 5).

If you copy instead of using git, leave the same directories out:

```sh
rsync -a --exclude /toolchain/sysroot --exclude 'cmake-build-*' <repo>/ <user>@<host>:<dest>/
```

## Options

- `-DWIN95_SYSROOT=<dir>`: use a sysroot somewhere else.
- `-DWIN95_SYSROOT=OFF`: force the distro fallback even if a sysroot exists.

## Post-build guard (`cmake/check-p5.cmake`)

Each project runs it on the unstripped image. It fails the build if the image:

- contains instructions a P54C lacks (CMOVcc, FCMOVcc, FCOMI/FUCOMI, SYSENTER, RDPMC,
  multi-byte NOPs, MMX, SSE; `__mingw_setfp_sse`, which is guarded by a CPU test, is exempt). `UD2` is not
  flagged: GCC emits it only to raise #UD on purpose (`__builtin_trap`, unreachable paths),
  and on a P5 `0F 0B` is an undefined opcode that raises the same #UD;
- has a non-empty runtime pseudo-relocation list. That runs the CRT's CMOV, and it usually
  means a function was auto-imported as data; the message names the symbols;
- imports from a DLL outside `ALLOWED_DLLS`, or from `msvcrt.dll` at all. That one usually
  means the sysroot flags were lost: `-DCMAKE_C_FLAGS=...` on the command line replaces the
  toolchain's `CMAKE_C_FLAGS_INIT`, which carries them. Pass extra flags through `CFLAGS=...`
  or target options instead;
- imports a function that the real Windows 95 DLL does not export. This check runs only if
  `WIN95_EXPORTS` (default `<repo>/toolchain/win95-exports`) holds export lists. Make them once
  from the DLLs of a Windows 95 install, e.g. copied out of the 86Box disk image:

  ```sh
  <repo>/toolchain/dump-exports.sh <repo>/toolchain/win95-exports \
      <win95>/WINDOWS/SYSTEM/{KERNEL32,USER32,GDI32,ADVAPI32,WINMM,CRTDLL,DDRAW,DSOUND,DINPUT}.DLL
  ```

  The lists hold export names only, so they are the same on every host and can be committed.

## What it does not cover

- **Half-precision types.** libgcc's `_Float16`, `__bf16` and `_Complex _Float16` helpers, and
  its `_Float16` <-> `_Decimal32/64/128` conversions, are built with SSE2 by GCC's own build rules. GCC rejects those types when SSE2 is not enabled,
  so a P5 build cannot reach them.
- **Guarded SSE control access.** The check accepts library members whose only P6-and-later
  instructions are `stmxcsr`/`ldmxcsr` when they call or define an SSE test (`__mingw_has_sse`,
  or GCC's `__builtin_cpu_supports` via `__cpu_model`): mingw-w64's `fe*` functions up to 12.0
  and libgcc's decimal-float division. It lists them, but cannot prove that every such
  instruction sits behind the test.
- **libgomp (OpenMP)** is not rebuilt; `-fopenmp` would link the distro's i686 copy, and
  `cmake/check-p5.cmake` fails such a build.
- **C++.** Statically linked libstdc++ doesn't link against CRTDLL with or without the
  sysroot: `random.o` imports `rand_s`, which only msvcrt.dll has, and it gets pulled in even
  for trivial programs. The projects are C, so this hasn't mattered yet.
- **`__USE_MINGW_ANSI_STDIO=0`** stays in the projects. mingw's printf would be P5-safe with
  the sysroot, but it is large and its float formatting may still pull in the libgcc helpers
  above.
