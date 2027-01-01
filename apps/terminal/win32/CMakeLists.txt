# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# mikuterm (Micro Unicode Terminal): zedBSD's terminal (userland/desktop/terminal) on
# libkeiland's Windows backend, with zedBSD's own SSH client engine (userland/base/ssh) for
# each tab, as one Windows program that runs from the folder its zip unpacks to.
#
# The build is its own: it reads no Makefile of the tree but the source lists the libraries
# keep (sources.mk), and names the rest here.  Two ways to build it:
#
#   llvm-mingw (cross, x64 or arm64):
#     cmake -S apps/terminal/win32 -B <build> -G Ninja \
#       -DCMAKE_TOOLCHAIN_FILE=$PWD/apps/terminal/win32/cmake/llvm-mingw-x86_64.cmake -DLLVM_MINGW=<root>
#     cmake --build <build> --target zip
#   Visual Studio (MSVC or clang-cl, x64 or ARM64):
#     cmake -S apps/terminal/win32 -B <build> -A x64
#     cmake --build <build> --config Release --target zip
#
# The frames are painted on the processor and shown by libkeiland (no Vulkan).  MIKUTERM_VULKAN
# keeps libkeiland's Vulkan surface in the build; off, libkeiland reads no Vulkan header.  The X
# server's drawing and showing (present-vulkan.c, render-vulkan.c, win32/vulkan.c) always read
# Vulkan's headers (MIKUTERM_VULKAN_INCLUDE, or the release's tarball: a copy in
# MIKUTERM_DISTFILES first, else fetched, checked against its SHA-256) and open vulkan-1.dll at
# run time; the program imports no Vulkan library.  The zip's fonts are the tree's.
#

cmake_minimum_required(VERSION 3.20)
project(mikuterm VERSION 0.1.0 LANGUAGES C RC)

get_filename_component(MIKUTERM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(MIKUTERM_DIR ${CMAKE_CURRENT_SOURCE_DIR})

option(MIKUTERM_VULKAN "Keep libkeiland's Vulkan surface (needs Vulkan's headers)" OFF)
set(MIKUTERM_VULKAN_INCLUDE "" CACHE PATH "A directory holding vulkan/vulkan.h (empty: fetch the headers)")
set(MIKUTERM_DISTFILES "${MIKUTERM_ROOT}/build/distfiles" CACHE PATH "Where downloaded files may already be")

# The warnings: every one is an error with a GNU-style compiler (clang, llvm-mingw's); MSVC's
# warnings stay warnings unless MIKUTERM_WERROR is set.
if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
	set(MIKUTERM_MSVC_STYLE ON)
	set(MIKUTERM_WERROR_DEFAULT OFF)
else()
	set(MIKUTERM_MSVC_STYLE OFF)
	set(MIKUTERM_WERROR_DEFAULT ON)
endif()
option(MIKUTERM_WERROR "Make every warning an error" ${MIKUTERM_WERROR_DEFAULT})

# The architecture's name in the zip's name.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|ARM64|arm64)$" OR CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64")
	set(MIKUTERM_ZIP_ARCH arm64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86|i686|i586|i486|i386)$")
	set(MIKUTERM_ZIP_ARCH x86)
else()
	set(MIKUTERM_ZIP_ARCH x64)
endif()

# The lists mikuterm's builds share, and the reader of the tree's sources.mk lists.
include(${MIKUTERM_ROOT}/apps/terminal/common/cmake/mikuterm-sources.cmake)

mikuterm_read_sources(MIKUTERM_TRUETYPE_SOURCES userland/desktop/libtruetype/sources.mk LIBTRUETYPE_SOURCES)
mikuterm_read_sources(MIKUTERM_PNG_SOURCES userland/desktop/libpng/sources.mk LIBPNG_SOURCES)
mikuterm_read_sources(MIKUTERM_Z_SOURCES userland/base/libz/sources.mk LIBZ_SOURCES)
mikuterm_read_sources(MIKUTERM_CRYPTO_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
mikuterm_read_sources(MIKUTERM_CRYPTO_OS_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_WIN32_SOURCES)
mikuterm_read_sources(MIKUTERM_SSL_SOURCES userland/base/libssl/sources.mk LIBSSL_SOURCES)
mikuterm_read_sources(MIKUTERM_RDP_SOURCES userland/desktop/librdp/sources.mk LIBRDP_SOURCES)

# libkeiland on Windows: the files every system shares, the Windows ones, and the stubs of what Windows has not
# (the lists are in apps/libkeiland/cmake/keiland-sources.cmake, shared by the programs that use libkeiland).
include(${MIKUTERM_ROOT}/apps/libkeiland/cmake/keiland-sources.cmake)
set(MIKUTERM_KEILAND_SOURCES ${KEILAND_COMMON_SOURCES} ${KEILAND_WIN32_SOURCES})
list(TRANSFORM MIKUTERM_KEILAND_SOURCES PREPEND ${MIKUTERM_ROOT}/)

# mikuterm's own files: the Windows ones here, and the ones every build shares (apps/terminal/common).
set(MIKUTERM_SOURCES
	${MIKUTERM_COMMON_SOURCES}
	${MIKUTERM_COMMON_SFTP_SOURCES}
	${MIKUTERM_COMMON_RDP_SOURCES}
	${MIKUTERM_COMMON_MEDIA_SOURCES}
	${MIKUTERM_COMMON_X11_SOURCES}
	${MIKUTERM_COMMON_PROGRAM_SOURCES}
	${MIKUTERM_DIR}/main.c
	${MIKUTERM_DIR}/folder.c
	${MIKUTERM_DIR}/wsl.c
	${MIKUTERM_DIR}/program.c
	${MIKUTERM_DIR}/proxy.c
	${MIKUTERM_DIR}/credential.c
	${MIKUTERM_DIR}/extdisp.c
	${MIKUTERM_DIR}/extdisp-gpu.c
	${MIKUTERM_DIR}/extdisp-d3d12.c
	${MIKUTERM_DIR}/sftp-local-win32.c
	${MIKUTERM_DIR}/sftp-drag-win32.c
	${MIKUTERM_DIR}/vi-connection-win32.c
	${MIKUTERM_DIR}/x11-spawn-win32.c
	${MIKUTERM_DIR}/x11-child.c
	${MIKUTERM_DIR}/x11-tab-child.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/client.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/glyphs.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/keymap.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/protocol.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/rootless.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/selection.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/window.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/resource.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/event.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/property.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/region.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/render-cpu.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/render-vulkan.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/present-vulkan.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/gc.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/draw.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/shape.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/colormap.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/colornames.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/input.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/wm.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/font.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/cursor.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/xkb.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/xinput.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/rooted.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/extension.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/shape-ext.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/xfixes.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/sync.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/render-ext.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/render-composite.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/coverage.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/randr.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/xinerama.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/backend.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/window.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/input.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/ime.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/layout.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/clipboard.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/scancode.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/keysyms.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/scale.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/text.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/vulkan.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/cursor.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/decor.c
	${MIKUTERM_DIR}/resources/mikuterm.rc)

# The compat headers (<zlib/zlib.h> and the others), copied from zedBSD's C library side so
# that the rest of that side is not on the include path.
set(MIKUTERM_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
file(GLOB_RECURSE MIKUTERM_COMPAT_HEADERS CONFIGURE_DEPENDS RELATIVE ${MIKUTERM_ROOT}/include/libc
	${MIKUTERM_ROOT}/include/libc/crypto/*.h ${MIKUTERM_ROOT}/include/libc/ssl/*.h ${MIKUTERM_ROOT}/include/libc/png/*.h
	${MIKUTERM_ROOT}/include/libc/zlib/*.h ${MIKUTERM_ROOT}/include/libc/webp/*.h
	${MIKUTERM_ROOT}/include/libc/jpeglib.h ${MIKUTERM_ROOT}/include/libc/gif_lib.h)
foreach(header IN LISTS MIKUTERM_COMPAT_HEADERS)
	configure_file(${MIKUTERM_ROOT}/include/libc/${header} ${MIKUTERM_INCLUDE}/${header} COPYONLY)
endforeach()

# The headers vi needs from zedBSD's C library side (<regex.h>, <terminfo.h>), copied apart so
# that the rest of include/libc is not on the include path.
set(MIKUTERM_VI_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/vi-include)
configure_file(${MIKUTERM_ROOT}/include/libc/regex.h ${MIKUTERM_VI_INCLUDE}/regex.h COPYONLY)
configure_file(${MIKUTERM_ROOT}/include/libc/terminfo.h ${MIKUTERM_VI_INCLUDE}/terminfo.h COPYONLY)
configure_file(${MIKUTERM_ROOT}/include/libc/locale-format.h ${MIKUTERM_VI_INCLUDE}/locale-format.h COPYONLY)

# The version, for the resource and Help > About.
configure_file(${MIKUTERM_VERSION_IN} ${MIKUTERM_INCLUDE}/mikuterm-version.h @ONLY)

# Vulkan's headers: the given directory, or the release's tarball (MIKUTERM_DISTFILES' copy first).
set(MIKUTERM_VULKAN_SDK_TAG vulkan-sdk-1.4.309.0)
set(MIKUTERM_VULKAN_SHA256 2bc1b4127950badc80212abf1edfa5c3b5032f3425edf37255863ba7592c1969)
if(NOT MIKUTERM_VULKAN_INCLUDE)
	set(tarball ${CMAKE_CURRENT_BINARY_DIR}/sources/Vulkan-Headers-${MIKUTERM_VULKAN_SDK_TAG}.tar.gz)
	set(local ${MIKUTERM_DISTFILES}/Vulkan-Headers-${MIKUTERM_VULKAN_SDK_TAG}.tar.gz)
	if(NOT EXISTS ${tarball} AND EXISTS ${local})
		file(SHA256 ${local} local_sha256)
		if(local_sha256 STREQUAL MIKUTERM_VULKAN_SHA256)
			configure_file(${local} ${tarball} COPYONLY)
		endif()
	endif()
	if(NOT EXISTS ${tarball})
		file(DOWNLOAD
			https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/${MIKUTERM_VULKAN_SDK_TAG}.tar.gz
			${tarball}
			EXPECTED_HASH SHA256=${MIKUTERM_VULKAN_SHA256}
			TLS_VERIFY ON)
	endif()
	file(ARCHIVE_EXTRACT INPUT ${tarball} DESTINATION ${CMAKE_CURRENT_BINARY_DIR}/vulkan-headers
		PATTERNS Vulkan-Headers-${MIKUTERM_VULKAN_SDK_TAG}/include)
	set(MIKUTERM_VULKAN_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/vulkan-headers/Vulkan-Headers-${MIKUTERM_VULKAN_SDK_TAG}/include)
endif()

#
# The flags every C file of the build is compiled with: Windows 10's API in UTF-16, the tree's
# paths from its top, the copied compat headers; C11 with GNU's extensions where the compiler
# has them.
#
add_library(mikuterm_flags INTERFACE)
target_include_directories(mikuterm_flags INTERFACE
	${MIKUTERM_ROOT}
	${MIKUTERM_ROOT}/apps/keiland/include
	${MIKUTERM_INCLUDE})
target_compile_definitions(mikuterm_flags INTERFACE
	_WIN32_WINNT=0x0A00 WINVER=0x0A00 UNICODE _UNICODE)
if(MIKUTERM_VULKAN)
	target_include_directories(mikuterm_flags INTERFACE ${MIKUTERM_VULKAN_INCLUDE})
else()
	target_compile_definitions(mikuterm_flags INTERFACE KEILAND_WIN32_NO_VULKAN)
endif()
# The X server's Vulkan files read Vulkan's headers whether libkeiland's surface is kept or not.
set_source_files_properties(
	${MIKUTERM_DIR}/extdisp-gpu.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/render-vulkan.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/present-vulkan.c
	${MIKUTERM_ROOT}/userland/desktop/xserver/win32/vulkan.c
	PROPERTIES INCLUDE_DIRECTORIES ${MIKUTERM_VULKAN_INCLUDE})
if(MIKUTERM_MSVC_STYLE)
	target_compile_options(mikuterm_flags INTERFACE $<$<COMPILE_LANGUAGE:C>:/std:c11 /W3 /utf-8>)
	target_compile_definitions(mikuterm_flags INTERFACE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
	if(MIKUTERM_WERROR)
		target_compile_options(mikuterm_flags INTERFACE $<$<COMPILE_LANGUAGE:C>:/WX>)
	endif()
else()
	target_compile_options(mikuterm_flags INTERFACE
		$<$<COMPILE_LANGUAGE:C>:-std=gnu11 -Wall -Wextra -Wno-unknown-warning-option -Wno-maybe-uninitialized>)
	if(MIKUTERM_WERROR)
		target_compile_options(mikuterm_flags INTERFACE $<$<COMPILE_LANGUAGE:C>:-Werror>)
	endif()
endif()

# Static libmedia (Vulkan Video H.264 with h264sw fallback), reusing the fetched Vulkan headers.
set(LIBMEDIA_VULKAN_INCLUDE "${MIKUTERM_VULKAN_INCLUDE}" CACHE PATH "" FORCE)
set(LIBMEDIA_DISTFILES "${MIKUTERM_DISTFILES}" CACHE PATH "" FORCE)
add_subdirectory(${MIKUTERM_ROOT}/apps/libmedia ${CMAKE_CURRENT_BINARY_DIR}/libmedia)

# The libraries, each a static library of the tree's files.
add_library(mikuterm_z STATIC ${MIKUTERM_Z_SOURCES})
add_library(mikuterm_png STATIC ${MIKUTERM_PNG_SOURCES})
add_library(mikuterm_truetype STATIC ${MIKUTERM_TRUETYPE_SOURCES})
add_library(mikuterm_crypto STATIC ${MIKUTERM_CRYPTO_SOURCES} ${MIKUTERM_CRYPTO_OS_SOURCES})
add_library(mikuterm_ssl STATIC ${MIKUTERM_SSL_SOURCES})
add_library(mikuterm_rdp STATIC ${MIKUTERM_RDP_SOURCES})
add_library(mikuterm_ssh STATIC ${MIKUTERM_SSH_SOURCES})
add_library(mikuterm_keiland STATIC ${MIKUTERM_KEILAND_SOURCES})
add_library(mikuterm_terminal STATIC ${MIKUTERM_TERMINAL_SOURCES})
foreach(library z png truetype crypto ssl rdp ssh keiland terminal)
	target_link_libraries(mikuterm_${library} PRIVATE mikuterm_flags)
endforeach()
target_link_libraries(mikuterm_png PUBLIC mikuterm_z)
target_link_libraries(mikuterm_ssl PUBLIC mikuterm_crypto)
target_link_libraries(mikuterm_ssh PUBLIC mikuterm_crypto)
target_link_libraries(mikuterm_keiland PUBLIC mikuterm_truetype mikuterm_png)
target_link_libraries(mikuterm_terminal PUBLIC mikuterm_keiland mikuterm_ssh)

# The system's libraries the program imports (each a DLL that comes with Windows, and the UCRT).
set(MIKUTERM_SYSTEM_LIBRARIES
	ws2_32 iphlpapi bcrypt crypt32 dwmapi shcore imm32 shell32 ole32 uuid gdi32 user32 advapi32)

# The program, with its features (1 or 0): no login shell (WSL is Windows' own), ProxyCommand and GitHub Codespaces.
add_executable(mikuterm WIN32 ${MIKUTERM_SOURCES})
target_compile_definitions(mikuterm PRIVATE
	MIKUTERM_HAVE_WSL=1
	MIKUTERM_HAVE_OPENER=1
	MIKUTERM_HAVE_X11=1
	MIKUTERM_HAVE_KEY_PASTE=0
	MIKUTERM_HAVE_LOGIN_SHELL=0
	MIKUTERM_HAVE_PROXY_COMMAND=1
	MIKUTERM_HAVE_CODESPACES=1
	MIKUTERM_HAVE_LIBMEDIA=1
	MIKUTERM_HAVE_SFTP_DRAG=1
	MIKUTERM_HAVE_EXTDISP=1)
target_link_libraries(mikuterm PRIVATE mikuterm_flags mikuterm_terminal mikuterm_ssh mikuterm_rdp mikuterm_ssl libmedia ${MIKUTERM_SYSTEM_LIBRARIES})
set_source_files_properties(${MIKUTERM_DIR}/resources/mikuterm.rc PROPERTIES
	OBJECT_DEPENDS "${MIKUTERM_DIR}/resources/mikuterm.manifest;${MIKUTERM_DIR}/resources/mikuterm.ico")
target_include_directories(mikuterm PRIVATE ${MIKUTERM_DIR}/resources ${MIKUTERM_COMMON_DIR})

#
# The link: the C runtime's own parts static (the program needs no DLL of the toolchain), the
# entry wWinMain, the debug information kept apart, and the system's DLLs looked for in System32
# alone (no DLL next to the program is loaded in their place).
#
if(MIKUTERM_MSVC_STYLE)
	set_property(TARGET mikuterm PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
	target_link_options(mikuterm PRIVATE /DEPENDENTLOADFLAG:0x800)
else()
	target_compile_definitions(mikuterm PRIVATE MIKUTERM_MANIFEST_RESOURCE)
	target_link_options(mikuterm PRIVATE -static -municode -Wl,--dependent-load-flag=0x800)
endif()

# Regular expressions for vi, with the Windows UTF-8 mbrtowc shim.
set(MIKUTERM_VI_TRE_SOURCES
	${MIKUTERM_ROOT}/src/libc/regex/rx-api.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-base.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-chain.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-error.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-memo.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-nfa.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-parse.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-prog.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-resolve.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-scan.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-search.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-set.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-text.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-tree.c
	${MIKUTERM_ROOT}/src/libc/regex/rx-walk.c
	${MIKUTERM_DIR}/vi-tre-win32.c)
add_library(vi_tre STATIC ${MIKUTERM_VI_TRE_SOURCES})
target_include_directories(vi_tre PRIVATE ${MIKUTERM_ROOT} ${MIKUTERM_VI_INCLUDE} ${MIKUTERM_DIR})
target_compile_definitions(vi_tre PRIVATE VI_TRE_BUILD _WIN32_WINNT=0x0A00 WINVER=0x0A00 UNICODE _UNICODE)
if(MIKUTERM_MSVC_STYLE)
	target_compile_options(vi_tre PRIVATE /std:c11 /W3 /utf-8 /FI${MIKUTERM_DIR}/vi-tre-win32.h)
	target_compile_definitions(vi_tre PRIVATE _CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS)
	if(MIKUTERM_WERROR)
		target_compile_options(vi_tre PRIVATE /WX)
	endif()
else()
	target_compile_options(vi_tre PRIVATE
		-std=gnu11 -Wall -Wextra -Wno-unknown-warning-option -Wno-maybe-uninitialized -Wno-pointer-to-int-cast
		-include ${MIKUTERM_DIR}/vi-tre-win32.h)
	if(MIKUTERM_WERROR)
		target_compile_options(vi_tre PRIVATE -Werror)
	endif()
endif()

# The embedded vi editor (runs standalone in Windows Console or as mikuterm's child over pipes).
set(MIKUTERM_VI_SOURCES
	${MIKUTERM_ROOT}/userland/base/vi/main.c
	${MIKUTERM_ROOT}/userland/base/vi/command.c
	${MIKUTERM_ROOT}/userland/base/vi/ex.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-address.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-parse.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-cmd.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-subst.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-line.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-option.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-init.c
	${MIKUTERM_ROOT}/userland/base/vi/ex-map.c
	${MIKUTERM_ROOT}/userland/base/vi/search.c
	${MIKUTERM_ROOT}/userland/base/vi/motion-text.c
	${MIKUTERM_ROOT}/userland/base/vi/screen.c
	${MIKUTERM_ROOT}/userland/base/vi/terminal.c
	${MIKUTERM_ROOT}/userland/base/vi/buffer.c
	${MIKUTERM_ROOT}/userland/base/vi/undo.c
	${MIKUTERM_ROOT}/userland/base/vi/mark.c
	${MIKUTERM_ROOT}/userland/base/vi/register.c
	${MIKUTERM_ROOT}/userland/base/vi/input.c
	${MIKUTERM_ROOT}/userland/base/vi/file.c
	${MIKUTERM_ROOT}/userland/base/common/terminfo.c
	${MIKUTERM_ROOT}/userland/desktop/terminal/width.c
	${MIKUTERM_DIR}/vi-terminal-win32.c
	${MIKUTERM_DIR}/vi-file-win32.c)
add_executable(vi ${MIKUTERM_VI_SOURCES})
target_include_directories(vi PRIVATE ${MIKUTERM_ROOT} ${MIKUTERM_VI_INCLUDE})
target_link_libraries(vi PRIVATE mikuterm_flags vi_tre)
if(MIKUTERM_MSVC_STYLE)
	set_property(TARGET vi PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
	target_link_options(vi PRIVATE /DEPENDENTLOADFLAG:0x800)
else()
	target_link_options(vi PRIVATE -static -Wl,--dependent-load-flag=0x800)
endif()

# The fonts of the zip's share\fonts (the names libkeiland and the terminal look for) and their licenses.
set(MIKUTERM_SHARE
	"fonts/keiland.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Regular.ttf"
	"fonts/keiland-bold.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Bold.ttf"
	"fonts/keiland-mono.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	"fonts/keiland-fallback-mono.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf"
	"fonts/keiland-fallback.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
	"fonts/keiland-arabic.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf"
	"fonts/keiland-hebrew.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf"
	"fonts/keiland-thai.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf"
	"fonts/keiland-hangul.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf"
	"fonts/keiland-symbols2.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf"
	"fonts/keiland-symbols.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf"
	"fonts/keiland-math.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf"
	"fonts/keiland-latin.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf"
	"fonts/keiland-yi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf"
	"fonts/keiland-devanagari.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf"
	"fonts/keiland-bengali.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf"
	"fonts/keiland-kannada.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf"
	"fonts/keiland-canadian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf"
	"fonts/keiland-tibetan.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf"
	"fonts/keiland-armenian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf"
	"fonts/keiland-georgian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf"
	"fonts/keiland-ethiopic.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf"
	"fonts/keiland-lao.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf"
	"fonts/keiland-thaana.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf"
	"fonts/keiland-cham.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-cham/NotoSansCham-Regular.ttf"
	"fonts/keiland-batak.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-batak/NotoSansBatak-Regular.ttf"
	"fonts/keiland-tai-viet.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf"
	"fonts/keiland-tai-le.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-le/NotoSansTaiLe-Regular.ttf"
	"fonts/keiland-vai.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-vai/NotoSansVai-Regular.ttf"
	"fonts/keiland-linear-a.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-linear-a/NotoSansLinearA-Regular.ttf"
	"fonts/keiland-tagbanwa.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf"
	"fonts/keiland-lepcha.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lepcha/NotoSansLepcha-Regular.ttf"
	"fonts/keiland-pahlavi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf"
	"fonts/keiland-balinese.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-balinese/NotoSansBalinese-Regular.ttf"
	"fonts/keiland-egyptian.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf"
	"fonts/keiland-tamil.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tamil/NotoSansTamil-Regular.ttf"
	"fonts/keiland-telugu.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-telugu/NotoSansTelugu-Regular.ttf"
	"fonts/keiland-gujarati.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gujarati/NotoSansGujarati-Regular.ttf"
	"fonts/keiland-gurmukhi.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf"
	"fonts/keiland-malayalam.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-malayalam/NotoSansMalayalam-Regular.ttf"
	"fonts/keiland-sinhala.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-sinhala/NotoSansSinhala-Regular.ttf"
	"fonts/keiland-oriya.ttf=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-oriya/NotoSansOriya-Regular.ttf"
	"licenses/README.txt=${MIKUTERM_DIR}/files/licenses-README.txt"
	"licenses/zedBSD-LICENSE.txt=${MIKUTERM_ROOT}/LICENSE"
	"licenses/Mahora-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/mahora/LICENSE.txt"
	"licenses/JetBrainsMono-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/jetbrains-mono/LICENSE.txt"
	"licenses/DroidSansFallback-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/droid-sans-fallback/LICENSE.txt"
	"licenses/NotoSansArabic-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-arabic/LICENSE.txt"
	"licenses/NotoSansHebrew-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt"
	"licenses/NotoSansThai-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thai/LICENSE.txt"
	"licenses/GothicA1-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/gothic-a1/LICENSE.txt"
	"licenses/NotoSansSymbols2-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt"
	"licenses/NotoSansSymbols-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-symbols/LICENSE.txt"
	"licenses/NotoSansMath-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-math/LICENSE.txt"
	"licenses/NotoSans-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans/LICENSE.txt"
	"licenses/NotoSansYi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-yi/LICENSE.txt"
	"licenses/NotoSansDevanagari-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt"
	"licenses/NotoSansBengali-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-bengali/LICENSE.txt"
	"licenses/NotoSansKannada-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-kannada/LICENSE.txt"
	"licenses/NotoSansCanadianAboriginal-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt"
	"licenses/NotoSerifTibetan-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt"
	"licenses/NotoSansArmenian-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-armenian/LICENSE.txt"
	"licenses/NotoSansGeorgian-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-georgian/LICENSE.txt"
	"licenses/NotoSansEthiopic-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt"
	"licenses/NotoSansLao-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lao/LICENSE.txt"
	"licenses/NotoSansThaana-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-thaana/LICENSE.txt"
	"licenses/NotoSansCham-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-cham/LICENSE.txt"
	"licenses/NotoSansBatak-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-batak/LICENSE.txt"
	"licenses/NotoSansTaiViet-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/LICENSE.txt"
	"licenses/NotoSansTaiLe-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tai-le/LICENSE.txt"
	"licenses/NotoSansVai-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-vai/LICENSE.txt"
	"licenses/NotoSansLinearA-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-linear-a/LICENSE.txt"
	"licenses/NotoSansTagbanwa-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/LICENSE.txt"
	"licenses/NotoSansLepcha-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-lepcha/LICENSE.txt"
	"licenses/NotoSansInscriptionalPahlavi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/LICENSE.txt"
	"licenses/NotoSansBalinese-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-balinese/LICENSE.txt"
	"licenses/NotoSansEgyptianHieroglyphs-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/LICENSE.txt"
	"licenses/NotoSansTamil-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-tamil/LICENSE.txt"
	"licenses/NotoSansTelugu-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-telugu/LICENSE.txt"
	"licenses/NotoSansGujarati-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gujarati/LICENSE.txt"
	"licenses/NotoSansGurmukhi-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/LICENSE.txt"
	"licenses/NotoSansMalayalam-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-malayalam/LICENSE.txt"
	"licenses/NotoSansSinhala-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-sinhala/LICENSE.txt"
	"licenses/NotoSansOriya-OFL.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-sans-oriya/LICENSE.txt"
	"licenses/NotoColorEmoji-OFL-1.1.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/noto-color-emoji/LICENSE.txt"
	"licenses/Unifont-OFL-1.1.txt=${MIKUTERM_ROOT}/userland/desktop/fonts/unifont/LICENSE.txt"
	"licenses/Unicode-License-V3.txt=${MIKUTERM_ROOT}/userland/base/licenses/browser/Unicode-License-V3")

# On arm64 clang compiles the H.264 decoder's NEON code with its <arm_neon.h>, whose permission notice goes with it
# (MSVC's cl.exe does not compile that code).
if(MIKUTERM_ZIP_ARCH STREQUAL "arm64" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
	list(APPEND MIKUTERM_SHARE "licenses/arm_neon-LICENSE.txt=${MIKUTERM_ROOT}/userland/desktop/libmedia/arm_neon-LICENSE")
endif()

# The folder's own files: the guide, the samples a user edits, and where a user puts fonts.
set(MIKUTERM_FOLDER_FILES
	"README.txt=${MIKUTERM_DIR}/files/README.txt"
	"config/mikuterm.conf=${MIKUTERM_DIR}/files/config/mikuterm.conf"
	"ssh/config=${MIKUTERM_DIR}/files/ssh/config"
	"fonts/README.txt=${MIKUTERM_DIR}/files/fonts/README.txt")

# Noto Color Emoji and GNU Unifont, the files of their font directories.
set(MIKUTERM_NOTO_FILE ${MIKUTERM_ROOT}/userland/desktop/fonts/noto-color-emoji/NotoColorEmoji-2.047.ttf)
set(MIKUTERM_UNIFONT_FILE ${MIKUTERM_ROOT}/userland/desktop/fonts/unifont/unifont_jp-15.0.06.ttf)

#
# The folder the zip holds (mikuterm\ in the build directory): the program without its debug
# information (kept in mikuterm.dbg beside it, or the linker's .pdb), the folder's files, the
# fonts and the licenses.
#
set(MIKUTERM_DIST ${CMAKE_CURRENT_BINARY_DIR}/mikuterm)
set(MIKUTERM_DIST_OUTPUTS ${MIKUTERM_DIST}/mikuterm.exe ${MIKUTERM_DIST}/vi.exe)
if(MIKUTERM_MSVC_STYLE)
	add_custom_command(OUTPUT ${MIKUTERM_DIST}/mikuterm.exe
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DIST}
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:mikuterm> ${MIKUTERM_DIST}/mikuterm.exe
		DEPENDS mikuterm
		VERBATIM)
	add_custom_command(OUTPUT ${MIKUTERM_DIST}/vi.exe
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DIST}
		COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:vi> ${MIKUTERM_DIST}/vi.exe
		DEPENDS vi
		VERBATIM)
else()
	add_custom_command(OUTPUT ${MIKUTERM_DIST}/mikuterm.exe
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DIST}
		COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:mikuterm> ${CMAKE_CURRENT_BINARY_DIR}/mikuterm.dbg
		COMMAND ${CMAKE_OBJCOPY} --strip-debug --add-gnu-debuglink=${CMAKE_CURRENT_BINARY_DIR}/mikuterm.dbg
			$<TARGET_FILE:mikuterm> ${MIKUTERM_DIST}/mikuterm.exe
		DEPENDS mikuterm
		VERBATIM)
	add_custom_command(OUTPUT ${MIKUTERM_DIST}/vi.exe
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DIST}
		COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:vi> ${CMAKE_CURRENT_BINARY_DIR}/vi.dbg
		COMMAND ${CMAKE_OBJCOPY} --strip-debug --add-gnu-debuglink=${CMAKE_CURRENT_BINARY_DIR}/vi.dbg
			$<TARGET_FILE:vi> ${MIKUTERM_DIST}/vi.exe
		DEPENDS vi
		VERBATIM)
endif()
foreach(pair IN LISTS MIKUTERM_SHARE MIKUTERM_FOLDER_FILES)
	string(REPLACE "=" ";" parts "${pair}")
	list(GET parts 0 name)
	list(GET parts 1 from)
	if(pair IN_LIST MIKUTERM_SHARE)
		set(name share/${name})
	endif()
	add_custom_command(OUTPUT ${MIKUTERM_DIST}/${name}
		COMMAND ${CMAKE_COMMAND} -E copy ${from} ${MIKUTERM_DIST}/${name}
		DEPENDS ${from}
		VERBATIM)
	list(APPEND MIKUTERM_DIST_OUTPUTS ${MIKUTERM_DIST}/${name})
endforeach()
# What an earlier build of the directory left in share\licenses and the list no longer has.
file(GLOB MIKUTERM_OLD_LICENSES ${MIKUTERM_DIST}/share/licenses/*)
list(REMOVE_ITEM MIKUTERM_OLD_LICENSES ${MIKUTERM_DIST_OUTPUTS})
if(MIKUTERM_OLD_LICENSES)
	file(REMOVE ${MIKUTERM_OLD_LICENSES})
endif()
add_custom_command(OUTPUT ${MIKUTERM_DIST}/share/fonts/keiland-emoji.ttf
	COMMAND ${CMAKE_COMMAND} -E copy ${MIKUTERM_NOTO_FILE} ${MIKUTERM_DIST}/share/fonts/keiland-emoji.ttf
	DEPENDS ${MIKUTERM_NOTO_FILE}
	VERBATIM)
list(APPEND MIKUTERM_DIST_OUTPUTS ${MIKUTERM_DIST}/share/fonts/keiland-emoji.ttf)
add_custom_command(OUTPUT ${MIKUTERM_DIST}/share/fonts/unifont.ttf
	COMMAND ${CMAKE_COMMAND} -E copy ${MIKUTERM_UNIFONT_FILE} ${MIKUTERM_DIST}/share/fonts/unifont.ttf
	DEPENDS ${MIKUTERM_UNIFONT_FILE}
	VERBATIM)
list(APPEND MIKUTERM_DIST_OUTPUTS ${MIKUTERM_DIST}/share/fonts/unifont.ttf)
# Optional pre-staged Virtual-Display-Driver package (vdd\MttVDD.inf, .cat, .dll, vdd_settings.xml, LICENSE).
set(MIKUTERM_VDD_DIR "" CACHE PATH "Optional directory containing signed Virtual-Display-Driver files")
if(NOT MIKUTERM_VDD_DIR)
	if(EXISTS "${MIKUTERM_DIR}/vdd/MttVDD.inf")
		set(MIKUTERM_VDD_DIR "${MIKUTERM_DIR}/vdd")
	elseif(EXISTS "${MIKUTERM_DISTFILES}/vdd/MttVDD.inf")
		set(MIKUTERM_VDD_DIR "${MIKUTERM_DISTFILES}/vdd")
	endif()
endif()
if(MIKUTERM_VDD_DIR AND EXISTS "${MIKUTERM_VDD_DIR}/MttVDD.inf")
	file(GLOB MIKUTERM_VDD_FILES CONFIGURE_DEPENDS "${MIKUTERM_VDD_DIR}/*")
	foreach(vdd_file IN LISTS MIKUTERM_VDD_FILES)
		if(NOT IS_DIRECTORY "${vdd_file}")
			get_filename_component(vdd_name "${vdd_file}" NAME)
			add_custom_command(OUTPUT ${MIKUTERM_DIST}/vdd/${vdd_name}
				COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUTERM_DIST}/vdd
				COMMAND ${CMAKE_COMMAND} -E copy ${vdd_file} ${MIKUTERM_DIST}/vdd/${vdd_name}
				DEPENDS ${vdd_file}
				VERBATIM)
			list(APPEND MIKUTERM_DIST_OUTPUTS ${MIKUTERM_DIST}/vdd/${vdd_name})
		endif()
	endforeach()
endif()

add_custom_target(dist DEPENDS ${MIKUTERM_DIST_OUTPUTS})

# The zip of the folder, its entries in a fixed order and time (the same files make the same zip).
find_package(Python3 COMPONENTS Interpreter)
set(MIKUTERM_ZIP ${CMAKE_CURRENT_BINARY_DIR}/mikuterm-${PROJECT_VERSION}-${MIKUTERM_ZIP_ARCH}.zip)
if(Python3_Interpreter_FOUND)
	add_custom_command(OUTPUT ${MIKUTERM_ZIP}
		COMMAND ${Python3_EXECUTABLE} -I ${MIKUTERM_ROOT}/apps/browser/win32/tools/make-zip.py ${MIKUTERM_DIST} ${MIKUTERM_ZIP}
		DEPENDS ${MIKUTERM_DIST_OUTPUTS} ${MIKUTERM_ROOT}/apps/browser/win32/tools/make-zip.py
		VERBATIM)
	add_custom_target(zip DEPENDS ${MIKUTERM_ZIP})
endif()
