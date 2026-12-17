#!/usr/bin/env bash
# Build a Pentium (P5)-safe mingw-w64 headers + CRT sysroot for THIS host.
#
# The CRT must match the host's own i686-w64-mingw32-gcc, so every machine builds its own copy
# into <repo>/toolchain/sysroot/<hostname>/, where <repo> is the parent of this script's directory
# (wherever the repository is checked out, whatever the current directory is).
# win95-toolchain.cmake picks that directory up automatically (matched by hostname) and falls back to the distro's mingw-w64 when it is missing.
#
# usage: build-sysroot.sh <mingw-w64-source-dir> <gcc-source-dir>
# The GCC source must be the same major release as the host's i686-w64-mingw32-gcc. Only its
# target libraries are used; the host compiler itself is left alone.
# env:   JOBS=<n>          parallel make jobs (default: nproc)
#        WITH_WINPTHREADS=1  also build static winpthreads (not needed for win32-threads GCC)
set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $(basename "$0") <mingw-w64-source-dir> <gcc-source-dir>" >&2; exit 2; }
SRC=$(realpath "$1")
GCC_SRC=$(realpath "$2")
HOST_NAME=$(hostname)                      # must match CMake's cmake_host_system_information(HOSTNAME)
BUILD="$SRC/build-$HOST_NAME"              # per-host out-of-tree build dir
TARGET=i686-w64-mingw32
JOBS=${JOBS:-$(nproc)}
P5="-O2 -march=pentium -mtune=pentium"

die() { echo "build-sysroot: $*" >&2; exit 1; }

# From the script's own location, not the current directory: `git rev-parse` would pick up
# whatever repository (or none) the caller is standing in.
REPO=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd -P)
[ -f "$REPO/toolchain/build-sysroot.sh" ] || die "cannot locate the repository from $0"
PREFIX="$REPO/toolchain/sysroot/$HOST_NAME"

[ -f "$SRC/mingw-w64-crt/configure" ] || die "$SRC does not look like a mingw-w64 source tree"
command -v "$TARGET-gcc" >/dev/null     || die "$TARGET-gcc not found (install the i686 win32-threads mingw-w64 cross compiler)"
command -v "$TARGET-objdump" >/dev/null || die "$TARGET-objdump not found (install binutils-mingw-w64-i686)"
command -v "$TARGET-ar" >/dev/null      || die "$TARGET-ar not found (install binutils-mingw-w64-i686)"
command -v "$TARGET-nm" >/dev/null      || die "$TARGET-nm not found (install binutils-mingw-w64-i686)"
command -v make >/dev/null              || die "make not found"
[ -f "$GCC_SRC/libgcc/configure" ]      || die "$GCC_SRC does not look like a GCC source tree"
GCC_VER=$(cat "$GCC_SRC/gcc/BASE-VER")
HOST_GCC_VER=$($TARGET-gcc -dumpversion)
HOST_GCC_MAJOR=${HOST_GCC_VER%%[.-]*}
[ "${GCC_VER%%.*}" = "$HOST_GCC_MAJOR" ] || die "GCC source is $GCC_VER but $TARGET-gcc is $HOST_GCC_VER"

echo "host:     $HOST_NAME ($TARGET-gcc $($TARGET-gcc -dumpversion))"
echo "source:   $SRC"
echo "build:    $BUILD"
echo "prefix:   $PREFIX"
echo

# Out-of-tree builds are refused while the source tree itself is configured.
if [ -f "$SRC/config.status" ] || [ -f "$SRC/mingw-w64-headers/config.status" ] || [ -f "$SRC/mingw-w64-crt/config.status" ]; then
    echo "== source tree was configured in-tree; running 'make distclean' there"
    for d in "$SRC" "$SRC/mingw-w64-headers" "$SRC/mingw-w64-crt"; do
        if [ -f "$d/config.status" ]; then
            if [ -f "$d/Makefile" ]; then make -C "$d" distclean >/dev/null; else rm -f "$d/config.status"; fi
        fi
    done
fi

rm -rf "$BUILD" "$PREFIX"
mkdir -p "$BUILD"

echo "== 1/3 headers"
mkdir -p "$BUILD/headers" && cd "$BUILD/headers"
"$SRC/mingw-w64-headers/configure" \
    --host=$TARGET \
    --prefix="$PREFIX" \
    --with-default-msvcrt=crtdll > configure.log
make install > make.log

echo "== 2/3 crt (CFLAGS: $P5)"
mkdir -p "$BUILD/crt" && cd "$BUILD/crt"
"$SRC/mingw-w64-crt/configure" \
    --host=$TARGET \
    --prefix="$PREFIX" \
    --with-sysroot="$PREFIX" \
    --enable-lib32 --disable-lib64 \
    --with-default-msvcrt=crtdll \
    CFLAGS="$P5" CXXFLAGS="$P5" CCASFLAGS="$P5" > configure.log
make -j"$JOBS" > make.log
make install > install.log

# asin/atan: CRTDLL exports them only as DATA and mingw-w64 supplies no code (see p5math.c).
echo "== +   p5math (asin, atan) -> libmingwex.a"
mkdir -p "$BUILD/p5math" && cd "$BUILD/p5math"
"$TARGET-gcc" $P5 -fno-builtin -nostdinc \
    -isystem "$("$TARGET-gcc" -print-file-name=include)" -isystem "$PREFIX/include" \
    -c "$REPO/toolchain/p5math.c" -o p5math.o
"$TARGET-ar" rs "$PREFIX/lib/libmingwex.a" p5math.o

# fegetenv() and fegetexceptflag() in mingw-w64 call __mingw_setfp_sse (STMXCSR) without testing
# for SSE, unlike their siblings, so they and feclearexcept, feholdexcept, ... fault on a P5.
# Rebuild both with the test.
echo "== +   fegetenv, fegetexceptflag with SSE test -> libmingwex.a"
mkdir -p "$BUILD/fenv" && cd "$BUILD/fenv"
for f in fegetenv fegetexceptflag; do
    # Only v13/v14 need this: older releases test for SSE inline, newer ones are fixed upstream.
    c="$SRC/mingw-w64-crt/misc/$f.c"
    grep -q '__mingw_setfp_sse(' "$c" && ! grep -q '__mingw_has_sse' "$c" || continue
    sed -e 's/unsigned int x87, sse;/unsigned int x87, sse = 0;/' \
        -e 's/^\( *\)\(__mingw_setfp_sse(.*);\)/\1if (__mingw_has_sse())\n\1    \2/' \
        "$SRC/mingw-w64-crt/misc/$f.c" > "$f.c"
    [ "$(grep -c '__mingw_has_sse' "$f.c")" = 1 ] || die "$f.c has changed upstream; check the SSE patch"
    "$TARGET-gcc" $P5 -nostdinc \
        -isystem "$("$TARGET-gcc" -print-file-name=include)" -isystem "$PREFIX/include" \
        -I"$SRC/mingw-w64-crt/include" -c "$f.c" -o "lib32_libmingwex_a-$f.o"
    "$TARGET-ar" rs "$PREFIX/lib/libmingwex.a" "lib32_libmingwex_a-$f.o"
done

# On i386, setjmp.h's setjmp() calls _setjmp3(buf, 0). CRTDLL exports only the older _setjmp(buf),
# which is ABI compatible with that call (the caller pops the extra argument; _setjmp's jmp_buf is
# smaller). mingw-w64 v14 aliases _setjmp3 to _setjmp in libcrtdll.a; older releases do not, so
# any program using setjmp fails to link. Add the same alias as a tail jump to CRTDLL's _setjmp.
# libmsvcrt.a is a copy of libcrtdll.a (--with-default-msvcrt=crtdll), and is the one GCC links.
if ! "$TARGET-nm" "$PREFIX/lib/libcrtdll.a" 2>/dev/null | grep -q ' T __setjmp3$'; then
    echo "== +   _setjmp3 -> CRTDLL _setjmp alias -> libcrtdll.a, libmsvcrt.a"
    mkdir -p "$BUILD/setjmp3" && cd "$BUILD/setjmp3"
    printf '%s\n' '.text' '.globl __setjmp3' '.def __setjmp3; .scl 2; .type 32; .endef' \
        '__setjmp3:' '    jmp *__imp___setjmp' > setjmp3.s
    "$TARGET-gcc" $P5 -c setjmp3.s -o crtdll_setjmp3.o
    for a in libcrtdll.a libmsvcrt.a; do
        "$TARGET-ar" rs "$PREFIX/lib/$a" crtdll_setjmp3.o
    done
fi

# GCC's own target libraries. The distro builds them for i686, so build them again from the GCC
# source with --with-arch=pentium. This needs the compiler proper (all-gcc) first; it is only
# used to compile these libraries and is not installed.
echo "== +   GCC $GCC_VER target libraries (libgcc, libatomic, libssp, libquadmath)"
ROOT="$BUILD/gcc-root"          # the sysroot layout GCC expects for a mingw target
mkdir -p "$ROOT" "$BUILD/gcc" && cd "$BUILD/gcc"
ln -sfn "$PREFIX" "$ROOT/mingw"
ln -sfn "$PREFIX" "$ROOT/$TARGET"
"$GCC_SRC/configure" \
    --target=$TARGET \
    --prefix="$BUILD/gcc-inst" \
    --with-sysroot="$ROOT" \
    --with-arch=pentium --with-tune=pentium \
    --enable-languages=c \
    --enable-threads=win32 --disable-sjlj-exceptions --with-dwarf2 \
    --disable-multilib --enable-shared=libgcc --disable-bootstrap --disable-nls --disable-libgomp \
    --with-as="$(command -v $TARGET-as)" --with-ld="$(command -v $TARGET-ld)" > configure.log
make -j"$JOBS" all-gcc > make-gcc.log 2>&1
make -j"$JOBS" all-target-libgcc all-target-libatomic all-target-libssp all-target-libquadmath > make-libs.log 2>&1
T="$BUILD/gcc/$TARGET"
# --enable-shared=libgcc so that libgcc is split like the distro's (libgcc.a, libgcc_eh.a, libgcc_s);
# otherwise the host compiler's i686 libgcc_eh.a would still be the one linked. Only libgcc: the
# others are used as static archives, and libssp's DLL does not link against older mingw-w64
# releases (its ssp.o needs open/write/close, which their CRTDLL libmoldname.a lacks).
for f in "$T"/libgcc/{libgcc.a,libgcc_eh.a,libgcov.a,crtbegin.o,crtend.o,crtfastmath.o} \
         "$T"/libgcc/shlib/{libgcc_s.a,libgcc_s_dw2-1.dll} \
         "$T"/libatomic/.libs/libatomic.a "$T"/libquadmath/.libs/libquadmath.a \
         "$T"/libssp/.libs/libssp.a "$T"/libssp/.libs/libssp_nonshared.a; do
    cp "$f" "$PREFIX/lib/"
done
# libquadmath's headers, from the same GCC source. A distribution GCC ships its own in GCC's
# include directory, which is searched first; a GCC built without libquadmath has none.
cp "$GCC_SRC"/libquadmath/{quadmath.h,quadmath_weak.h} "$PREFIX/include/"

# libssp's ssp.o imports CryptoAPI functions that Windows 95 does not export (see win95ssp.c).
echo "== +   win95ssp -> libssp.a"
mkdir -p "$BUILD/ssp" && cd "$BUILD/ssp"
"$TARGET-gcc" $P5 -nostdinc -fno-stack-protector \
    -isystem "$("$TARGET-gcc" -print-file-name=include)" -isystem "$PREFIX/include" \
    -c "$REPO/toolchain/win95ssp.c" -o ssp.o
"$TARGET-ar" rs "$PREFIX/lib/libssp.a" ssp.o

if [ "${WITH_WINPTHREADS:-0}" = 1 ]; then
    echo "== +   winpthreads (static)"
    mkdir -p "$BUILD/winpthreads" && cd "$BUILD/winpthreads"
    "$SRC/mingw-w64-libraries/winpthreads/configure" \
        --host=$TARGET --prefix="$PREFIX" --disable-shared \
        CFLAGS="$P5 -nostdinc -isystem $($TARGET-gcc -print-file-name=include) -isystem $($TARGET-gcc -print-file-name=include-fixed) -isystem $PREFIX/include" \
        LDFLAGS="-B$PREFIX/lib/" > configure.log
    make -j"$JOBS" > make.log
    make install > install.log
fi

echo "== 3/3 verify: instructions a P5 Pentium (P54C) lacks, in installed runtime"
# P6 integer/x87 instructions, multi-byte NOPs, and MMX/SSE.
P6='[ \t](cmov|fcmov|fcomi|fucomi|sysenter|rdpmc|nopw|nopl|emms|ldmxcsr|stmxcsr|fxsave|fxrstor)|%[xy]?mm[0-9]'
# Members that may contain them, because a program cannot reach them on a P5 by accident:
#   *hf*, *bf*, *hc3   _Float16 / __bf16 helpers; GCC builds them with SSE2 and rejects the types without it
#   _hf_to_[sdt]d, _[sdt]d_to_hf   _Float16 <-> decimal float conversions, likewise SSE2 (config/i386/t-softfp)
#   mingw_setfp        its SSE half is called only after __mingw_has_sse()
#   crtfastmath        tests CPUID before touching MXCSR (linked only with -ffast-math)
# Also accepted, and listed as such: members whose only flagged instructions are stmxcsr/ldmxcsr
# (the SSE control register) and that call or define an SSE test, ___mingw_has_sse (mingw-w64's
# fe* functions up to 12.0) or ___cpu_model (GCC's __builtin_cpu_supports, e.g. the rounding-mode
# code in libgcc's decimal-float bid*_div). Any other flagged instruction still fails.
ALLOWED='(hf|bf)[a-z0-9]*\.o$|_(mul|div)hc3\.o$|_(hf_to_[sdt]d|[sdt]d_to_hf)\.o$|mingw_setfp\.o$|^crtfastmath\.o$'
bad=0
for f in "$PREFIX"/lib/{crt2.o,dllcrt2.o,crtbegin.o,crtend.o,crtfastmath.o} \
         "$PREFIX"/lib/{libcrtdll.a,libmsvcrt.a,libmingwex.a,libmingw32.a,libmoldname.a,libwinpthread.a} \
         "$PREFIX"/lib/{libgcc.a,libgcc_eh.a,libgcc_s.a,libgcov.a,libatomic.a,libquadmath.a,libssp.a,libssp_nonshared.a}; do
    [ -f "$f" ] || continue
    # member <TAB> mxcsr|other, for every flagged instruction
    hits=$("$TARGET-objdump" -d --no-show-raw-insn "$f" 2>/dev/null \
        | awk -v re="$P6" '/file format/ {m=$0; sub(/:[ \t]+file format.*/,"",m); sub(/.*\//,"",m); next}
              $0 ~ re {print m "\t" ($0 ~ /[ \t](st|ld)mxcsr[ \t]/ && $0 !~ /%[xy]?mm[0-9]/ ? "mxcsr" : "other")}' | sort -u)
    found=$(cut -f1 <<<"$hits" | sort -u)
    left=$(grep -vE "$ALLOWED" <<<"$found" || true)
    # members that call or define an SSE test
    tested=$("$TARGET-nm" "$f" 2>/dev/null | awk '/:$/ {m=$1; sub(/:$/,"",m); sub(/.*\//,"",m); next}
              $NF == "___mingw_has_sse" || $NF == "___cpu_model" {print m}' | sort -u)
    guarded= unguarded=
    for m in $left; do
        if ! grep -qx "$m"$'\t'other <<<"$hits" && grep -qxF "$m" <<<"$tested"; then
            guarded+="$m "
        else
            unguarded+="$m"$'\n'
        fi
    done
    n=$(grep -c . <<<"$unguarded" || true)
    printf '   %-20s %s\n' "$(basename "$f")" "$n"
    [ -z "$guarded" ] || printf '      (MXCSR access after an SSE test: %s)\n' "${guarded% }"
    [ "$n" = 0 ] || { bad=1; head -20 <<<"$unguarded" | sed '/^$/d; s/^/      /'; }
done
# The shared libgcc is a single image: judge it by function. Same exemption for the SSE2-only
# _Float16 / __bf16 helpers.
left=$("$TARGET-objdump" -d --no-show-raw-insn "$PREFIX/lib/libgcc_s_dw2-1.dll" \
    | awk -v re="$P6" '/^[0-9a-f]+ <.*>:$/ {fn=$2; gsub(/[<>:]/,"",fn); next} $0 ~ re {print fn}' | sort -u \
    | grep -vE '^___[a-z]*(hf|bf)[a-z0-9]*$|^___(mul|div)hc3$|^___bid_(extendhf[sdt]d|trunc[sdt]dhf)$' || true)
n=$(grep -c . <<<"$left" || true)
printf '   %-20s %s\n' libgcc_s_dw2-1.dll "$n"
[ "$n" = 0 ] || { bad=1; head -20 <<<"$left" | sed 's/^/      /'; }
# Anything calling the SSE floating-point environment code must test for SSE first.
unguarded=$("$TARGET-nm" "$PREFIX/lib/libmingwex.a" \
    | awk '/\.o:$/ {if (u && !g) print m; m=$1; u=0; g=0; next}
           $1 == "U" && $2 == "___mingw_setfp_sse" {u=1} $1 == "U" && $2 == "___mingw_has_sse" {g=1}
           END {if (u && !g) print m}')
printf '   %-20s %s\n' "unguarded SSE" "$(grep -c . <<<"$unguarded" || true)"
[ -z "$unguarded" ] || { bad=1; sed 's/^/      /' <<<"$unguarded"; }
# Every CRTDLL function exported only as DATA needs code from somewhere in the sysroot, or
# calls to it link as auto-imported data (see p5math.c).
# (nm output captured first: with pipefail, `nm | grep -q` fails when grep exits early.)
defined=$("$TARGET-nm" "$PREFIX"/lib/libmingwex.a "$PREFIX"/lib/libcrtdll.a 2>/dev/null)
for fn in asin atan atan2 cos exp fabs ldexp; do
    if grep -qE " T _$fn\$" <<<"$defined"; then
        printf '   %-20s code present\n' "$fn()"
    else
        printf '   %-20s NO CODE (would link as DATA import)\n' "$fn()"; bad=1
    fi
done
grep -q '__MSVCRT_VERSION__ 0x00' "$PREFIX/include/_mingw.h" \
    && echo "   _mingw.h: default __MSVCRT_VERSION__ is 0x00 (crtdll)" \
    || { echo "   _mingw.h: default __MSVCRT_VERSION__ is NOT crtdll"; bad=1; }

echo
if [ $bad = 0 ]; then
    echo "OK: $PREFIX is ready. Reconfigure projects (delete cmake-build-* or 'cmake --preset ... --fresh')."
else
    echo "WARNING: see above; the sysroot is not P5-clean."
    exit 1
fi
