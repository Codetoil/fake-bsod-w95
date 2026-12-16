# Post-build guard for Windows 95 on a P5 Pentium. Fails the build if the linked image
#
#  1. contains instructions a P5 (P54C) would fault on with #UD: CMOVcc, FCMOVcc, FCOMI/FUCOMI,
#     SYSENTER, RDPMC, multi-byte NOPs, or anything using MMX/SSE,
#  2. has a non-empty runtime pseudo-relocation list (see below), or
#  3. imports from a DLL that is not on the allowlist, in particular msvcrt.dll (Win95 ships
#     CRTDLL.DLL only), or, if WIN95_EXPORTS is given, imports a function that the real
#     Windows 95 DLL does not export (the Win95 loader refuses to start such an image).
#
# The prebuilt mingw-w64 runtime and libgcc are compiled for i686, so -march=pentium on our
# own sources does not cover code pulled in from those libraries.
#
# UD2 is not flagged: GCC emits it for __builtin_trap()/__builtin_unreachable() and isolated
# erroneous paths, purely to raise #UD. 0F 0B is an undefined opcode on a P5 as well, so it
# raises the same #UD there; documenting it as an instruction was the only change in the P6.
#
# Known-unreachable exceptions: the two CMOVs in the CRT pseudo-relocation handler
# (_mark_section_writable, __GetPEImageBase) run only if the pseudo-reloc list is non-empty.
# The check verifies that the list is empty instead of silently trusting it. A non-empty list
# usually means a function was linked as an auto-imported DATA symbol (e.g. a CRTDLL export
# marked DATA in mingw-w64's crtdll.def with no code elsewhere in the sysroot), which also
# breaks the call itself.
#
# Invoked as: cmake -DOBJDUMP=... -DNM=... -DEXE=... [-DALLOWED_DLLS=a.dll;b.dll]
#                   [-DWIN95_EXPORTS=<dir>] -P check-p5.cmake
#   ALLOWED_DLLS   DLLs the image may import (case-insensitive). Default: the DLLs that ship
#                  with Windows 95 OSR2 or the DirectX 5 runtime and that these projects use.
#   WIN95_EXPORTS  Directory with one <dll>.txt per DLL (lower case, e.g. kernel32.dll.txt),
#                  listing that DLL's exported names one per line, as written by
#                  toolchain/dump-exports.sh from a real Windows 95 install. DLLs without a
#                  list are only checked against ALLOWED_DLLS.

cmake_minimum_required(VERSION 3.20)   # script mode: enables IN_LIST (CMP0057) etc.

if(NOT DEFINED ALLOWED_DLLS OR ALLOWED_DLLS STREQUAL "")
    set(ALLOWED_DLLS
            crtdll.dll kernel32.dll user32.dll gdi32.dll advapi32.dll winmm.dll shell32.dll
            comdlg32.dll comctl32.dll version.dll wsock32.dll ole32.dll oleaut32.dll
            ddraw.dll dsound.dll dinput.dll dplayx.dll d3drm.dll)
endif()
string(TOLOWER "${ALLOWED_DLLS}" ALLOWED_DLLS)
if(WIN95_EXPORTS AND NOT IS_DIRECTORY "${WIN95_EXPORTS}")
    set(WIN95_EXPORTS "")   # optional: no export lists collected on this host
endif()

set(bad "")

# --- 1. P6-only instructions -------------------------------------------------------------
execute_process(COMMAND ${OBJDUMP} -d ${EXE} OUTPUT_VARIABLE dis RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "check-p5: objdump -d failed on ${EXE}")
endif()
string(REPLACE ";" "\;" dis "${dis}")
string(REPLACE "\n" ";" lines "${dis}")
set(fn "?")
set(sse_users "")
set(sse_testers "")
foreach(l IN LISTS lines)
    if(l MATCHES "^[0-9a-f]+ <(.*)>:$")
        set(fn "${CMAKE_MATCH_1}")
    elseif(l MATCHES "call .*<___mingw_setfp_sse>")
        list(APPEND sse_users "${fn}")
    elseif(l MATCHES "call .*<___mingw_has_sse>")
        list(APPEND sse_testers "${fn}")
    elseif(l MATCHES "\t(cmov|fcmov|fcomi|fucomi|sysenter|rdpmc|emms|ldmxcsr|stmxcsr|fxsave|fxrstor|((cs|data16) +)*nop[wl])"
            OR l MATCHES "%[xy]?mm[0-9]")
        # ___mingw_setfp_sse runs only after mingw-w64 has tested for SSE with CPUID.
        if(NOT fn MATCHES "^(_mark_section_writable|__GetPEImageBase|___mingw_setfp_sse)$")
            string(STRIP "${l}" l)
            list(APPEND bad "  ${fn}: ${l}")
        endif()
    endif()
endforeach()

# The SSE code exempted above is safe only if every caller tests for SSE.
foreach(f IN LISTS sse_users)
    if(NOT f IN_LIST sse_testers)
        list(APPEND bad "  ${f}: calls __mingw_setfp_sse (STMXCSR) without testing for SSE")
    endif()
endforeach()

# --- 2. Runtime pseudo-relocations ------------------------------------------------------
execute_process(COMMAND ${NM} ${EXE} OUTPUT_VARIABLE syms)
string(REGEX MATCH "([0-9a-f]+) R __RUNTIME_PSEUDO_RELOC_LIST__\n" _ "${syms}")
set(lo "${CMAKE_MATCH_1}")
string(REGEX MATCH "([0-9a-f]+) R __RUNTIME_PSEUDO_RELOC_LIST_END__\n" _ "${syms}")
set(hi "${CMAKE_MATCH_1}")
if(NOT lo STREQUAL hi)
    string(REGEX MATCHALL "[0-9a-f]+ T __fu[0-9]+_[^\n]+" fus "${syms}")
    set(names "")
    foreach(f IN LISTS fus)
        string(REGEX REPLACE "^[0-9a-f]+ T __fu[0-9]+__?" "" f "${f}")
        list(APPEND names "${f}")
    endforeach()
    list(REMOVE_DUPLICATES names)
    list(JOIN names ", " names)
    list(APPEND bad "  pseudo-relocation list is non-empty (${lo}..${hi}): the CRT's CMOV in _mark_section_writable WILL run")
    if(names)
        list(APPEND bad "    auto-imported as data: ${names}")
    endif()
endif()

# --- 3. Imports ---------------------------------------------------------------------------
execute_process(COMMAND ${OBJDUMP} -p ${EXE} OUTPUT_VARIABLE hdr RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
    message(FATAL_ERROR "check-p5: objdump -p failed on ${EXE}")
endif()
string(REPLACE ";" "\;" hdr "${hdr}")
string(REPLACE "\n" ";" hlines "${hdr}")
set(dll "")
set(nimports 0)
set(ndlls 0)
foreach(l IN LISTS hlines)
    set(fname "")
    # GNU objdump indents with a tab, llvm-objdump with spaces.
    if(l MATCHES "^[ \t]+DLL Name: (.+)$")
        math(EXPR ndlls "${ndlls} + 1")
        string(TOLOWER "${CMAKE_MATCH_1}" dll)
        string(STRIP "${dll}" dll)
        if(dll STREQUAL "msvcrt.dll")
            list(APPEND bad "  imports msvcrt.dll, which Windows 95 does not ship: linked against the distro CRT, not CRTDLL.\n    Did -DCMAKE_C_FLAGS=... on the command line replace the toolchain's CMAKE_C_FLAGS_INIT? Pass flags via CFLAGS=... or target options instead.")
        elseif(NOT dll IN_LIST ALLOWED_DLLS)
            list(APPEND bad "  imports ${dll}, which is not in ALLOWED_DLLS")
        endif()
        set(exports_file "")
        if(WIN95_EXPORTS AND EXISTS "${WIN95_EXPORTS}/${dll}.txt")
            set(exports_file "${WIN95_EXPORTS}/${dll}.txt")
            file(STRINGS "${exports_file}" exports)
        endif()
    # Import lines, one layout per objdump flavour (ordinal-only imports have no name and are skipped):
    #   GNU objdump up to 2.45:  "\t<vma>\t  <hint>  <name>"
    #   GNU objdump 2.45.90+:    "\t<vma>  <ordinal|<none>>  <hint, hex>  <name>"
    #   llvm-objdump:            "      <hint>  <name>"
    elseif(dll AND l MATCHES "^\t[0-9a-f]+\t +[0-9]+ +([^ \t]+)$")
        set(fname "${CMAKE_MATCH_1}")
    elseif(dll AND l MATCHES "^\t[0-9a-f]+ +[^ \t]+ +[0-9a-f]+ +([^ \t<][^ \t]*)$")
        set(fname "${CMAKE_MATCH_1}")
    elseif(dll AND l MATCHES "^ +[0-9]+ +([^ \t]+)$")
        set(fname "${CMAKE_MATCH_1}")
    elseif(l MATCHES "^$")
        # a blank line ends the import list of the current DLL
        set(dll "")
        set(exports_file "")
    endif()
    if(fname)
        math(EXPR nimports "${nimports} + 1")
        if(exports_file AND NOT fname IN_LIST exports)
            list(APPEND bad "  ${dll}!${fname} is not exported by the Windows 95 ${dll} (${exports_file})")
        endif()
    endif()
endforeach()

# Fail closed: every Win32 image imports at least KERNEL32, so finding nothing means the
# objdump output format was not recognised, and the import checks above silently did nothing.
if(ndlls EQUAL 0 OR nimports EQUAL 0)
    list(APPEND bad "  could not parse the import table (${ndlls} DLLs, ${nimports} functions found in '${OBJDUMP} -p' output): unrecognised objdump format, so imports were NOT checked")
endif()

if(bad)
    list(JOIN bad "\n" msg)
    message(FATAL_ERROR "check-p5: ${EXE} would not run on Windows 95 / a P5 Pentium:\n${msg}")
endif()
if(WIN95_EXPORTS)
    set(how "checked against ${WIN95_EXPORTS}")
else()
    set(how "DLL allowlist only; set WIN95_EXPORTS to check functions")
endif()
message(STATUS "check-p5: ${EXE} OK (no reachable P6-only instructions, ${nimports} imports from ${ndlls} DLLs, ${how})")
