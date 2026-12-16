cmake_minimum_required(VERSION 3.20)
project(fake_bsod C)

add_executable(fake_bsod main.c fake_bsod.c fake_bsod.h)
set_target_properties(fake_bsod PROPERTIES
        C_STANDARD 90
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
)

# Strict C90: language deviations are hard errors. (The C++-only options the old block named,
# -Wold-style-cast and /Zc:__cplusplus, do not apply to a C project.)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU" OR CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(fake_bsod PRIVATE -pedantic-errors)
elseif(MSVC)
    target_compile_options(fake_bsod PRIVATE /Za /W4)   # no Microsoft extensions; high warning level
endif()

# Pentium (P54C) codegen; Win95-era API surface in the headers.
target_compile_options(fake_bsod PRIVATE -march=pentium -mtune=pentium)
target_compile_definitions(fake_bsod PRIVATE _WIN32_WINNT=0x0400 WINVER=0x0400 _WIN32_WINDOWS=0x0400)
# Use CRTDLL's own printf family. Otherwise C99+ mode routes printf to mingw-w64's
# __mingw_printf (libmingwex), which is prebuilt for i686 and contains CMOV -> #UD on a P5.
# Side effect: no %lld/%zu/%Lf (CRTDLL doesn't support them).
target_compile_definitions(fake_bsod PRIVATE __USE_MINGW_ANSI_STDIO=0)

# --- DirectX 5.0 ---
# include/ holds DX5-pinned copies of the mingw-w64 (Wine-derived, LGPL) DirectX headers;
# it is searched before the toolchain's own headers. The *_VERSION macros select the DX5
# struct layouts (DDCAPS, DSBUFFERDESC, DIDEVCAPS, D3DDEVICEDESC, ...) - the DX5 runtime
# rejects the larger DX6+/DX7+ dwSize values, and DirectInputCreate rejects version > 0x0500.
# SYSTEM: the Wine-derived headers are not C90-clean (unnamed unions etc.); -pedantic-errors
# applies to our sources only, as it already does for the toolchain's own headers.
target_include_directories(fake_bsod SYSTEM BEFORE PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_compile_definitions(fake_bsod PRIVATE
        DIRECTDRAW_VERSION=0x0500
        DIRECT3D_VERSION=0x0500
        DIRECTSOUND_VERSION=0x0500
        DIRECTINPUT_VERSION=0x0500)
# Import libs for ddraw.dll / dsound.dll / dinput.dll (DX5 runtime) + static GUIDs.
# Add d3drm / dplayx here if you use Retained Mode or DirectPlay.
target_link_libraries(fake_bsod PRIVATE ddraw dsound dinput dxguid user32 gdi32)

# PE header: subsystem + OS version 4.0, otherwise Win95's loader refuses the image.
# Use "console" for main()/printf programs, "windows" for WinMain GUI programs.
target_link_options(fake_bsod PRIVATE
        -static
        -Wl,--subsystem,windows:4.0
        -Wl,--major-os-version,4 -Wl,--minor-os-version,0)

# P5 / Win95 guard (see cmake/check-p5.cmake: P6-only instructions, pseudo-relocations, imports), run on the unstripped image so function names are
# available; Release/MinSizeRel are stripped afterwards (replaces the old -s link flag).
add_custom_command(TARGET fake_bsod POST_BUILD
        COMMAND ${CMAKE_COMMAND} -DOBJDUMP=${CMAKE_OBJDUMP} -DNM=${CMAKE_NM}
                -DWIN95_EXPORTS=${WIN95_EXPORTS}
                -DEXE=$<TARGET_FILE:fake_bsod> -P ${CMAKE_SOURCE_DIR}/cmake/check-p5.cmake
        VERBATIM)
if(CMAKE_BUILD_TYPE MATCHES "^(Release|MinSizeRel)$")
    add_custom_command(TARGET fake_bsod POST_BUILD
            COMMAND ${CMAKE_STRIP} $<TARGET_FILE:fake_bsod>
            VERBATIM)
endif()
