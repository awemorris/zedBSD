# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Mikuscape (the web browser) for Windows: the browser app (userland/desktop/browser) on
# libbrowser and libkeiland's Windows backend, as one Windows program that runs from the folder
# its zip unpacks to.
#
# This build makes the same program as apps/browser/win32/Makefile (the same files, defines,
# resources and libraries) and exists so that it can be built and debugged in Visual Studio.  It
# reads no Makefile of the tree but the source lists the libraries keep (sources.mk), and names
# the rest here.  The compilers are Visual Studio's own cl.exe (the MSVC toolset), clang-cl (the
# "C++ Clang tools for Windows" component; it takes MSVC's command line), and llvm-mingw's clang
# (a cross build).  The sources are written for all three: what cl.exe does not spell the way clang
# does is behind userland/desktop/portable.h.
#
# Three ways to build it, from the root of the tree:
#
#   Visual Studio, "Open Folder": open the folder apps/browser/win32 (File > Open > Folder).
#     CMakePresets.json offers "x64 Debug (MSVC)", "x64 Release (MSVC)" and the ARM64 ones (cl.exe,
#     with Ninja; Visual Studio sets up the compiler's environment, rc.exe included, itself).
#     Pick one in the configuration list, let CMake configure, pick "Mikuscape.exe" as the
#     startup item and press F5.  The "(clang-cl)" presets are the same with clang-cl.
#   Visual Studio's solution, from a Developer PowerShell or Command Prompt (x64; -A ARM64 for ARM64):
#     cmake -S apps/browser/win32 -B build/mikuscape-vs -A x64
#     cmake --build build/mikuscape-vs --config Debug
#     build\mikuscape-vs\bin\Debug\Mikuscape.exe, or open build\mikuscape-vs\Mikuscape.sln
#     (the startup project is Mikuscape; F5 debugs it).  Add -T ClangCL for clang-cl.
#   llvm-mingw (cross, x64 or arm64, on any host):
#     cmake -S apps/browser/win32 -B <build> -G Ninja \
#       -DCMAKE_TOOLCHAIN_FILE=$PWD/apps/browser/win32/cmake/llvm-mingw-x86_64.cmake -DLLVM_MINGW=<root>
#     cmake --build <build> --target zip
#
# The program is built to <build>/bin/<config>/Mikuscape.exe with the folder share\ beside it
# (the program reads its fonts, pages and certificates from there), so it runs and is debugged
# where it is built.  Every configuration has debug information: a .pdb with cl.exe and clang-cl,
# DWARF with llvm-mingw.  The C runtime is linked static (/MT, /MTd in Debug).  Targets besides the program:
#   dist  <build>/Mikuscape, the folder the zip holds (with llvm-mingw the program in it has
#         its debug information in <build>/Mikuscape.dbg)
#   zip   <build>/Mikuscape-<version>-win64.zip (winarm64 on ARM64), the same files in the same
#         order as the Makefile's zip
#   jit-selftest  (x64 only) builds tests/script-core.exe, libbrowser's script core alone, and
#         tests/jit-unwind-test.exe over the same library, and runs the self-tests of the
#         just-in-time compilers with them (cmake/jit-selftest.cmake); the build of the program
#         and the zip make none of it
#
# Files are fetched when the build is configured, each from the shared copy in
# MIKUSCAPE_DISTFILES first and checked against its SHA-256: Vulkan's headers (or
# MIKUSCAPE_VULKAN_INCLUDE, a directory that holds vulkan/vulkan.h), the Vulkan loader's list of
# exports (the program imports vulkan-1.dll, and the build makes its import library from the
# list) and the certificate bundle of the zip's share\certs.  The version is the Makefile's
# (version.mk).  With llvm-mingw the icon is drawn by a tool compiled for the host (cc); with
# Visual Studio the tool is built with the program.
#

cmake_minimum_required(VERSION 3.21)

get_filename_component(MIKUSCAPE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(MIKUSCAPE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# The version, from the file the Makefile reads.
file(STRINGS ${MIKUSCAPE_DIR}/version.mk MIKUSCAPE_VERSION_LINE REGEX "^MIKUSCAPE_VERSION[ \t]*:=")
string(REGEX REPLACE "^[^=]*=[ \t]*" "" MIKUSCAPE_VERSION "${MIKUSCAPE_VERSION_LINE}")
string(STRIP "${MIKUSCAPE_VERSION}" MIKUSCAPE_VERSION)
if(NOT MIKUSCAPE_VERSION MATCHES "^[0-9]+\\.[0-9]+\\.[0-9]+$")
	message(FATAL_ERROR "version.mk has no MIKUSCAPE_VERSION of three numbers")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MIKUSCAPE_DIR}/version.mk)

# The C runtime's own parts static with the linker of Visual Studio (the program needs no
# redistributable); llvm-mingw's build links the UCRT's import library.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# The resource compiler is enabled below, once the C compiler is known (a Visual Studio build
# finds rc.exe with the Windows SDK's tools, which the compiler's environment names).
project(Mikuscape VERSION ${MIKUSCAPE_VERSION} LANGUAGES C)

if(NOT WIN32)
	message(FATAL_ERROR "Mikuscape for Windows builds for Windows: use Visual Studio, or llvm-mingw "
		"(-DCMAKE_TOOLCHAIN_FILE=${MIKUSCAPE_DIR}/cmake/llvm-mingw-x86_64.cmake -DLLVM_MINGW=<root>)")
endif()

set(MIKUSCAPE_VULKAN_INCLUDE "" CACHE PATH "A directory holding vulkan/vulkan.h (empty: fetch the headers)")
set(MIKUSCAPE_DISTFILES "${MIKUSCAPE_ROOT}/build/distfiles" CACHE PATH "Where downloaded files may already be")

# Visual Studio's compilers take MSVC's command line: cl.exe (the compiler ID is MSVC) and clang-cl.
# MIKUSCAPE_MSVC_STYLE is either of them, MIKUSCAPE_CL cl.exe alone.  The warnings are errors with a
# GNU-style compiler (llvm-mingw's clang); Visual Studio's headers and C runtime differ from
# llvm-mingw's, so its warnings stay warnings unless MIKUSCAPE_WERROR is set.
if(CMAKE_C_COMPILER_FRONTEND_VARIANT STREQUAL "MSVC")
	set(MIKUSCAPE_MSVC_STYLE ON)
	set(MIKUSCAPE_WERROR_DEFAULT OFF)
else()
	set(MIKUSCAPE_MSVC_STYLE OFF)
	set(MIKUSCAPE_WERROR_DEFAULT ON)
endif()
if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
	set(MIKUSCAPE_CL ON)
else()
	set(MIKUSCAPE_CL OFF)
endif()
option(MIKUSCAPE_WERROR "Make every warning an error" ${MIKUSCAPE_WERROR_DEFAULT})
set(LIBBROWSER_HEAP "new" CACHE STRING "The heap libbrowser builds with (new or old)")

# The resource compiler (the manifest, the icon and the version are resources).  With Visual
# Studio's compilers and Ninja it is rc.exe, which the compiler's environment puts on the PATH with
# the Windows SDK (Visual Studio's "Open Folder" makes the environment from the preset; a Developer
# prompt has it); it is looked for beside the compiler and in the SDK's directory too, so that a
# configuration with none stops here with a message.  Visual Studio's own generators find it
# themselves, and llvm-mingw's toolchain file names its own.
if(MIKUSCAPE_MSVC_STYLE AND NOT CMAKE_GENERATOR MATCHES "^Visual Studio")
	get_filename_component(MIKUSCAPE_COMPILER_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
	find_program(MIKUSCAPE_RC_TOOL NAMES rc HINTS "${MIKUSCAPE_COMPILER_DIR}" "$ENV{WindowsSdkVerBinPath}/x64" "$ENV{WindowsSdkBinPath}/x64")
	if(NOT MIKUSCAPE_RC_TOOL)
		message(FATAL_ERROR "rc.exe (the Windows SDK's resource compiler) is not found.  Install the "
			"\"Windows 10/11 SDK\" component with Visual Studio's \"Desktop development with C++\" workload, and "
			"configure from Visual Studio (File > Open > Folder, a preset named \"(MSVC)\") or from a Developer "
			"PowerShell or Command Prompt.")
	endif()
	set(CMAKE_RC_COMPILER "${MIKUSCAPE_RC_TOOL}")
endif()
enable_language(RC)

# The architecture: x64 or ARM64.
set(MIKUSCAPE_ARCH_ID "${CMAKE_C_COMPILER_ARCHITECTURE_ID}")
if(NOT MIKUSCAPE_ARCH_ID)
	set(MIKUSCAPE_ARCH_ID "${CMAKE_SYSTEM_PROCESSOR}")
endif()
if(CMAKE_GENERATOR_PLATFORM)
	set(MIKUSCAPE_ARCH_ID "${CMAKE_GENERATOR_PLATFORM}")
endif()
string(TOLOWER "${MIKUSCAPE_ARCH_ID}" MIKUSCAPE_ARCH_ID)
if(MIKUSCAPE_ARCH_ID MATCHES "^(arm64|aarch64)$")
	set(MIKUSCAPE_ARCH aarch64)
	set(MIKUSCAPE_ZIP_NAME winarm64)
	set(MIKUSCAPE_LIB_MACHINE ARM64)
	set(MIKUSCAPE_DLLTOOL_MACHINE arm64)
elseif(MIKUSCAPE_ARCH_ID MATCHES "^(x64|amd64|x86_64)$")
	set(MIKUSCAPE_ARCH x86_64)
	set(MIKUSCAPE_ZIP_NAME win64)
	set(MIKUSCAPE_LIB_MACHINE X64)
	set(MIKUSCAPE_DLLTOOL_MACHINE i386:x86-64)
else()
	message(FATAL_ERROR "Mikuscape builds for x64 and ARM64, not '${MIKUSCAPE_ARCH_ID}'")
endif()
set(MIKUSCAPE_TRIPLE ${MIKUSCAPE_ARCH}-w64-mingw32)

# The build types: the debug information is always kept, and NDEBUG is never defined (the tree's
# assertions stay on), as in the Makefile's build.
get_property(MIKUSCAPE_MULTI_CONFIG GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT MIKUSCAPE_MULTI_CONFIG AND NOT CMAKE_BUILD_TYPE)
	set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "The build type" FORCE)
endif()
if(MIKUSCAPE_MSVC_STYLE)
	# (Debug keeps CMake's own: /Zi /Ob0 /Od /RTC1.)
	set(CMAKE_C_FLAGS_RELEASE "/Zi /O2 /Ob2")
	set(CMAKE_C_FLAGS_RELWITHDEBINFO "/Zi /O2 /Ob1")
	set(CMAKE_C_FLAGS_MINSIZEREL "/Zi /O1 /Ob1")
else()
	set(CMAKE_C_FLAGS_DEBUG "-O0 -g")
	set(CMAKE_C_FLAGS_RELEASE "-O2 -g")
	set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O2 -g")
	set(CMAKE_C_FLAGS_MINSIZEREL "-Os -g")
endif()

include(${MIKUSCAPE_DIR}/cmake/make-lists.cmake)
include(${MIKUSCAPE_ROOT}/apps/libkeiland/cmake/keiland-sources.cmake)

set(MIKUSCAPE_BIN ${CMAKE_CURRENT_BINARY_DIR})

#
# The files the build needs from outside the tree, fetched once when it is configured (the shared
# copy first, checked either way) with the script mikuterm's build uses.
#
set(MIKUSCAPE_FETCH_SCRIPT ${MIKUSCAPE_ROOT}/apps/terminal/win32/cmake/fetch.cmake)
function(mikuscape_fetch output url sha256)
	get_filename_component(archive ${url} NAME)
	if(EXISTS ${output})
		file(SHA256 ${output} found)
		if(found STREQUAL sha256)
			return()
		endif()
	endif()
	execute_process(
		COMMAND ${CMAKE_COMMAND} -DURL=${url} -DSHA256=${sha256} -DOUTPUT=${output}
			-DLOCAL=${MIKUSCAPE_DISTFILES}/${archive} -P ${MIKUSCAPE_FETCH_SCRIPT}
		RESULT_VARIABLE result
		ERROR_VARIABLE message)
	if(NOT result EQUAL 0)
		message(FATAL_ERROR "${archive} could not be fetched (a copy in ${MIKUSCAPE_DISTFILES} is used first): ${message}")
	endif()
endfunction()

# Vulkan's headers (the given directory, or the release's tarball) and the loader's list of exports.
set(MIKUSCAPE_VULKAN_SDK_TAG vulkan-sdk-1.4.309.0)
set(MIKUSCAPE_SOURCES_DIR ${MIKUSCAPE_BIN}/sources)
if(NOT MIKUSCAPE_VULKAN_INCLUDE)
	set(tarball ${MIKUSCAPE_SOURCES_DIR}/Vulkan-Headers-${MIKUSCAPE_VULKAN_SDK_TAG}.tar.gz)
	mikuscape_fetch(${tarball}
		https://github.com/KhronosGroup/Vulkan-Headers/archive/refs/tags/${MIKUSCAPE_VULKAN_SDK_TAG}.tar.gz
		2bc1b4127950badc80212abf1edfa5c3b5032f3425edf37255863ba7592c1969)
	file(ARCHIVE_EXTRACT INPUT ${tarball} DESTINATION ${MIKUSCAPE_BIN}/vulkan-headers
		PATTERNS Vulkan-Headers-${MIKUSCAPE_VULKAN_SDK_TAG}/include)
	set(MIKUSCAPE_VULKAN_INCLUDE
		${MIKUSCAPE_BIN}/vulkan-headers/Vulkan-Headers-${MIKUSCAPE_VULKAN_SDK_TAG}/include)
endif()
set(tarball ${MIKUSCAPE_SOURCES_DIR}/Vulkan-Loader-${MIKUSCAPE_VULKAN_SDK_TAG}.tar.gz)
mikuscape_fetch(${tarball}
	https://github.com/KhronosGroup/Vulkan-Loader/archive/refs/tags/${MIKUSCAPE_VULKAN_SDK_TAG}.tar.gz
	ddfeca84a868899fbb2c7f28b7c8fd1006e34b2b13ce653a63bddfb65cbc8d13)
file(ARCHIVE_EXTRACT INPUT ${tarball} DESTINATION ${MIKUSCAPE_BIN}/vulkan-loader
	PATTERNS Vulkan-Loader-${MIKUSCAPE_VULKAN_SDK_TAG}/loader/vulkan-1.def)
set(MIKUSCAPE_VULKAN_DEF
	${MIKUSCAPE_BIN}/vulkan-loader/Vulkan-Loader-${MIKUSCAPE_VULKAN_SDK_TAG}/loader/vulkan-1.def)

# The certificate bundle of the zip (the file the ca-certificates package names).
set(MIKUSCAPE_CA_PACKAGE ${MIKUSCAPE_ROOT}/userland/base/ca-certificates/Makefile)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MIKUSCAPE_CA_PACKAGE})
foreach(field ARCHIVE URL SHA256)
	file(STRINGS ${MIKUSCAPE_CA_PACKAGE} line REGEX "^CA_CERTIFICATES_${field}[ \t]*:=")
	string(REGEX REPLACE "^[^=]*=[ \t]*" "" MIKUSCAPE_CA_${field} "${line}")
	string(STRIP "${MIKUSCAPE_CA_${field}}" MIKUSCAPE_CA_${field})
	if(NOT MIKUSCAPE_CA_${field})
		message(FATAL_ERROR "CA_CERTIFICATES_${field} is not defined in ${MIKUSCAPE_CA_PACKAGE}")
	endif()
endforeach()
set(MIKUSCAPE_CA_FILE ${MIKUSCAPE_SOURCES_DIR}/${MIKUSCAPE_CA_ARCHIVE})
mikuscape_fetch(${MIKUSCAPE_CA_FILE} ${MIKUSCAPE_CA_URL} ${MIKUSCAPE_CA_SHA256})

#
# The headers the sources read by a name of their own: the compat headers (<zlib/zlib.h>
# and the others), copied from zedBSD's C library side so that the rest of that side is not on
# the include path, the kernel's interface headers (<uapi/gpu.h>) and Vulkan's zedBSD extension.
#
set(MIKUSCAPE_INCLUDE ${MIKUSCAPE_BIN}/include)
file(GLOB_RECURSE MIKUSCAPE_COMPAT_HEADERS CONFIGURE_DEPENDS RELATIVE ${MIKUSCAPE_ROOT}/include/libc
	${MIKUSCAPE_ROOT}/include/libc/crypto/*.h ${MIKUSCAPE_ROOT}/include/libc/ssl/*.h ${MIKUSCAPE_ROOT}/include/libc/png/*.h
	${MIKUSCAPE_ROOT}/include/libc/zlib/*.h ${MIKUSCAPE_ROOT}/include/libc/webp/*.h ${MIKUSCAPE_ROOT}/include/libc/brotli/*.h ${MIKUSCAPE_ROOT}/include/libc/zstd/*.h ${MIKUSCAPE_ROOT}/include/libc/woff/*.h
	${MIKUSCAPE_ROOT}/include/libc/jpeglib.h ${MIKUSCAPE_ROOT}/include/libc/gif_lib.h)
foreach(header IN LISTS MIKUSCAPE_COMPAT_HEADERS)
	configure_file(${MIKUSCAPE_ROOT}/include/libc/${header} ${MIKUSCAPE_INCLUDE}/${header} COPYONLY)
endforeach()
file(GLOB MIKUSCAPE_UAPI_HEADERS CONFIGURE_DEPENDS RELATIVE ${MIKUSCAPE_ROOT}/include
	${MIKUSCAPE_ROOT}/include/uapi/*.h)
foreach(header IN LISTS MIKUSCAPE_UAPI_HEADERS)
	configure_file(${MIKUSCAPE_ROOT}/include/${header} ${MIKUSCAPE_INCLUDE}/${header} COPYONLY)
endforeach()
configure_file(${MIKUSCAPE_ROOT}/include/libc/vulkan/vulkan_zedbsd.h
	${MIKUSCAPE_INCLUDE}/vulkan/vulkan_zedbsd.h COPYONLY)

# The version, for the resource.
set(MIKUSCAPE_RC_INCLUDE ${MIKUSCAPE_BIN}/resource)
string(REPLACE "." ";" version_numbers ${MIKUSCAPE_VERSION})
list(GET version_numbers 0 MIKUSCAPE_VERSION_MAJOR)
list(GET version_numbers 1 MIKUSCAPE_VERSION_MINOR)
list(GET version_numbers 2 MIKUSCAPE_VERSION_PATCH)
file(CONFIGURE OUTPUT ${MIKUSCAPE_RC_INCLUDE}/mikuscape-version.h @ONLY CONTENT
"#define MIKUSCAPE_VERSION_MAJOR @MIKUSCAPE_VERSION_MAJOR@
#define MIKUSCAPE_VERSION_MINOR @MIKUSCAPE_VERSION_MINOR@
#define MIKUSCAPE_VERSION_PATCH @MIKUSCAPE_VERSION_PATCH@
#define MIKUSCAPE_VERSION_TEXT \"@MIKUSCAPE_VERSION@\"
")

#
# The flags every C file of the build is compiled with: Windows 10's API in UTF-16, the tree's
# paths from its top, the copied headers and Vulkan's; C17 (with GNU's extensions where the compiler
# is a GNU-style one, and none with cl.exe, which the sources are written for: they are checked
# against strict C17).  The libraries of the tree also make a warning an error (MIKUSCAPE_WERROR);
# the compat libraries, which are other projects' code, do not.
#
add_library(mikuscape_flags INTERFACE)
target_include_directories(mikuscape_flags INTERFACE
	${MIKUSCAPE_ROOT}
	${MIKUSCAPE_ROOT}/apps/keiland/include
	${MIKUSCAPE_ROOT}/userland/desktop/libbrowser
	${MIKUSCAPE_ROOT}/userland/desktop/libmedia
	${MIKUSCAPE_INCLUDE}
	${MIKUSCAPE_VULKAN_INCLUDE})
target_compile_definitions(mikuscape_flags INTERFACE
	$<$<COMPILE_LANGUAGE:C>:_WIN32_WINNT=0x0A00 WINVER=0x0A00 UNICODE _UNICODE>)
if(NOT LIBBROWSER_HEAP STREQUAL "old")
	target_compile_definitions(mikuscape_flags INTERFACE $<$<COMPILE_LANGUAGE:C>:VM_HEAP_NEW=1>)
endif()
add_library(mikuscape_strict INTERFACE)
target_link_libraries(mikuscape_strict INTERFACE mikuscape_flags)
if(MIKUSCAPE_MSVC_STYLE)
	# The C runtime's POSIX names (strdup, open, read ...) and <math.h>'s constants (M_PI).
	target_compile_definitions(mikuscape_flags INTERFACE
		$<$<COMPILE_LANGUAGE:C>:_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS _USE_MATH_DEFINES>)
	if(MIKUSCAPE_CL)
		# C17, UTF-8 source and execution character sets, the conforming preprocessor (a macro
		# that forwards __VA_ARGS__ works), and /FS (one compiler's .pdb is written by several
		# compilers at once).
		target_compile_options(mikuscape_flags INTERFACE
			$<$<COMPILE_LANGUAGE:C>:/std:c17 /W3 /utf-8 /Zc:preprocessor /FS>)
	else()
		target_compile_options(mikuscape_flags INTERFACE
			$<$<COMPILE_LANGUAGE:C>:/clang:-std=gnu11 /W3 /utf-8 -Wno-unknown-warning-option -Wno-maybe-uninitialized>)
	endif()
	if(MIKUSCAPE_WERROR)
		target_compile_options(mikuscape_strict INTERFACE $<$<COMPILE_LANGUAGE:C>:/WX>)
	endif()
else()
	target_compile_options(mikuscape_flags INTERFACE
		$<$<COMPILE_LANGUAGE:C>:-std=gnu11 -Wall -Wextra -Wno-unknown-warning-option -Wno-maybe-uninitialized>)
	if(MIKUSCAPE_WERROR)
		target_compile_options(mikuscape_strict INTERFACE $<$<COMPILE_LANGUAGE:C>:-Werror>)
	endif()
endif()

# Static libmedia, reusing the fetched headers; its Windows layer loads vulkan-1.dll when it runs.
set(LIBMEDIA_VULKAN_INCLUDE "${MIKUSCAPE_VULKAN_INCLUDE}" CACHE PATH "" FORCE)
set(LIBMEDIA_DISTFILES "${MIKUSCAPE_DISTFILES}" CACHE PATH "" FORCE)
set(LIBMEDIA_WERROR ${MIKUSCAPE_WERROR} CACHE BOOL "" FORCE)
add_subdirectory(${MIKUSCAPE_ROOT}/apps/libmedia ${MIKUSCAPE_BIN}/libmedia)

#
# The libraries, each a static library of the tree's files.
#

# libbrowser: all of it but the POSIX operating-system layer, with the Windows layer and the storage.
mikuscape_make_list(MIKUSCAPE_BROWSER_SOURCES userland/desktop/libbrowser/sources.mk LIBBROWSER_SOURCES)
mikuscape_make_list(MIKUSCAPE_BROWSER_POSIX_SOURCES userland/desktop/libbrowser/sources.mk LIBBROWSER_OS_SOURCES)
mikuscape_make_list(MIKUSCAPE_BROWSER_POSIX_NET_SOURCES userland/desktop/libbrowser/sources.mk LIBBROWSER_OS_NET_SOURCES)
list(REMOVE_ITEM MIKUSCAPE_BROWSER_SOURCES ${MIKUSCAPE_BROWSER_POSIX_SOURCES} ${MIKUSCAPE_BROWSER_POSIX_NET_SOURCES})
# Windows has no EGL and OpenGL ES: WebGL's bindings answer that there is none.
mikuscape_make_list(MIKUSCAPE_BROWSER_WEBGL_NONE_SOURCES userland/desktop/libbrowser/sources.mk LIBBROWSER_WEBGL_NONE_SOURCES)
list(APPEND MIKUSCAPE_BROWSER_SOURCES ${MIKUSCAPE_BROWSER_WEBGL_NONE_SOURCES})
set(MIKUSCAPE_BROWSER_WIN32_SOURCES
	userland/desktop/libbrowser/base/os-win32.c
	userland/desktop/libbrowser/base/os-system-win32.c
	userland/desktop/libbrowser/base/os-file-win32.c
	userland/desktop/libbrowser/base/os-net-win32.c
	userland/desktop/libbrowser/base/os-time-win32.c
	userland/desktop/libbrowser/base/os-child-win32.c
	userland/desktop/libbrowser/base/os-zones.c
	userland/desktop/libbrowser/gpu/share-fd-win32.c
	userland/desktop/libbrowser/storage/records.c
	userland/desktop/libbrowser/storage/files.c
	userland/desktop/libbrowser/storage/queue.c)
list(TRANSFORM MIKUSCAPE_BROWSER_WIN32_SOURCES PREPEND ${MIKUSCAPE_ROOT}/)
list(APPEND MIKUSCAPE_BROWSER_SOURCES ${MIKUSCAPE_BROWSER_WIN32_SOURCES})
list(REMOVE_DUPLICATES MIKUSCAPE_BROWSER_SOURCES)
add_library(mikuscape_browser STATIC ${MIKUSCAPE_BROWSER_SOURCES})

# The browser app's user interface, without the POSIX entry, with the one of the Windows program that protects its data.
mikuscape_make_list(MIKUSCAPE_UI_SOURCES userland/desktop/browser/sources.mk KEILAND_BROWSER_SOURCES)
list(REMOVE_ITEM MIKUSCAPE_UI_SOURCES ${MIKUSCAPE_ROOT}/userland/desktop/browser/main-posix.c
  ${MIKUSCAPE_ROOT}/userland/desktop/browser/shell/library-file.c)
list(APPEND MIKUSCAPE_UI_SOURCES ${MIKUSCAPE_DIR}/protect.c ${MIKUSCAPE_DIR}/library-file.c)
add_library(mikuscape_ui STATIC ${MIKUSCAPE_UI_SOURCES})
target_include_directories(mikuscape_ui PRIVATE ${MIKUSCAPE_ROOT}/userland/desktop/browser)
target_compile_definitions(mikuscape_ui PRIVATE SHELL_APPLICATION_ID="Mikuscape")
# --version and the About card say Mikuscape's version, and the About card the commit the build was configured at.
target_compile_definitions(mikuscape_ui PRIVATE SHELL_VERSION="${MIKUSCAPE_VERSION}")
execute_process(COMMAND git rev-parse --short=10 HEAD WORKING_DIRECTORY ${MIKUSCAPE_ROOT}
	OUTPUT_VARIABLE MIKUSCAPE_COMMIT OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT MIKUSCAPE_COMMIT)
	set(MIKUSCAPE_COMMIT unknown)
endif()
set_source_files_properties(${MIKUSCAPE_ROOT}/userland/desktop/browser/shell/about.c
	PROPERTIES COMPILE_DEFINITIONS "SHELL_BUILD_COMMIT=\"${MIKUSCAPE_COMMIT}\"")

# libkeiland on Windows: the files every system shares, the Windows ones, and the stubs of what Windows has not.
set(MIKUSCAPE_KEILAND_SOURCES ${KEILAND_COMMON_SOURCES} ${KEILAND_WIN32_SOURCES})
list(TRANSFORM MIKUSCAPE_KEILAND_SOURCES PREPEND ${MIKUSCAPE_ROOT}/)
add_library(mikuscape_keiland STATIC ${MIKUSCAPE_KEILAND_SOURCES})

# The compat libraries and libtruetype.
mikuscape_make_list(MIKUSCAPE_TRUETYPE_SOURCES userland/desktop/libtruetype/sources.mk LIBTRUETYPE_SOURCES)
mikuscape_make_list(MIKUSCAPE_PNG_SOURCES userland/desktop/libpng/sources.mk LIBPNG_SOURCES)
mikuscape_make_list(MIKUSCAPE_JPEG_SOURCES userland/desktop/libjpeg/sources.mk LIBJPEG_SOURCES)
mikuscape_make_list(MIKUSCAPE_GIF_SOURCES userland/desktop/libgif/sources.mk LIBGIF_SOURCES)
mikuscape_make_list(MIKUSCAPE_WEBP_SOURCES userland/desktop/libwebp/sources.mk LIBWEBP_SOURCES)
mikuscape_make_list(MIKUSCAPE_WOFF_SOURCES userland/desktop/libwoff/sources.mk LIBWOFF_SOURCES)
mikuscape_make_list(MIKUSCAPE_BROTLI_SOURCES userland/desktop/libbrotli/sources.mk LIBBROTLI_SOURCES)
mikuscape_make_list(MIKUSCAPE_ZSTD_SOURCES userland/base/libzstd/sources.mk LIBZSTD_SOURCES)
mikuscape_make_list(MIKUSCAPE_Z_SOURCES userland/base/libz/sources.mk LIBZ_SOURCES)
add_library(mikuscape_truetype STATIC ${MIKUSCAPE_TRUETYPE_SOURCES})
add_library(mikuscape_png STATIC ${MIKUSCAPE_PNG_SOURCES})
add_library(mikuscape_jpeg STATIC ${MIKUSCAPE_JPEG_SOURCES})
add_library(mikuscape_gif STATIC ${MIKUSCAPE_GIF_SOURCES})
add_library(mikuscape_webp STATIC ${MIKUSCAPE_WEBP_SOURCES})
add_library(mikuscape_woff STATIC ${MIKUSCAPE_WOFF_SOURCES})
add_library(mikuscape_brotli STATIC ${MIKUSCAPE_BROTLI_SOURCES})
add_library(mikuscape_zstd STATIC ${MIKUSCAPE_ZSTD_SOURCES})
add_library(mikuscape_z STATIC ${MIKUSCAPE_Z_SOURCES})

# TLS: the OpenSSL-compatible libraries over the system's cryptography.
mikuscape_make_list(MIKUSCAPE_SSL_SOURCES userland/base/libssl/sources.mk LIBSSL_SOURCES)
mikuscape_make_list(MIKUSCAPE_CRYPTO_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
mikuscape_make_list(MIKUSCAPE_CRYPTO_OS_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_WIN32_SOURCES)
add_library(mikuscape_ssl STATIC ${MIKUSCAPE_SSL_SOURCES})
add_library(mikuscape_crypto STATIC ${MIKUSCAPE_CRYPTO_SOURCES} ${MIKUSCAPE_CRYPTO_OS_SOURCES})

foreach(library browser ui keiland ssl crypto)
	target_link_libraries(mikuscape_${library} PRIVATE mikuscape_strict)
endforeach()
foreach(library truetype png jpeg gif webp woff brotli zstd z)
	target_link_libraries(mikuscape_${library} PRIVATE mikuscape_flags)
endforeach()

#
# The Vulkan loader's import library (the program imports vulkan-1.dll: it needs Vulkan to
# start), made from the export list of the loader's release.
#
if(MIKUSCAPE_MSVC_STYLE)
	# lib.exe is beside the compiler and the linker of the Visual Studio that was chosen.
	get_filename_component(MIKUSCAPE_COMPILER_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
	get_filename_component(MIKUSCAPE_LINKER_DIR "${CMAKE_LINKER}" DIRECTORY)
	find_program(MIKUSCAPE_LIB_TOOL NAMES lib llvm-lib HINTS "${MIKUSCAPE_LINKER_DIR}" "${MIKUSCAPE_COMPILER_DIR}")
	if(NOT MIKUSCAPE_LIB_TOOL)
		message(FATAL_ERROR "lib.exe is not found: run cmake from a Visual Studio Developer prompt, "
			"or open the folder in Visual Studio")
	endif()
	set(MIKUSCAPE_VULKAN_LIBRARY ${MIKUSCAPE_BIN}/lib/vulkan-1.lib)
	add_custom_command(OUTPUT ${MIKUSCAPE_VULKAN_LIBRARY}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_BIN}/lib
		COMMAND ${MIKUSCAPE_LIB_TOOL} /NOLOGO /DEF:${MIKUSCAPE_VULKAN_DEF} /MACHINE:${MIKUSCAPE_LIB_MACHINE}
			/OUT:${MIKUSCAPE_VULKAN_LIBRARY}
		DEPENDS ${MIKUSCAPE_VULKAN_DEF}
		VERBATIM)
else()
	get_filename_component(MIKUSCAPE_COMPILER_DIR "${CMAKE_C_COMPILER}" DIRECTORY)
	find_program(MIKUSCAPE_DLLTOOL NAMES ${MIKUSCAPE_TRIPLE}-dlltool llvm-dlltool dlltool HINTS "${MIKUSCAPE_COMPILER_DIR}")
	if(NOT MIKUSCAPE_DLLTOOL)
		message(FATAL_ERROR "dlltool is not found beside ${CMAKE_C_COMPILER}")
	endif()
	set(MIKUSCAPE_VULKAN_LIBRARY ${MIKUSCAPE_BIN}/lib/libvulkan-1.a)
	add_custom_command(OUTPUT ${MIKUSCAPE_VULKAN_LIBRARY}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_BIN}/lib
		COMMAND ${MIKUSCAPE_DLLTOOL} -m ${MIKUSCAPE_DLLTOOL_MACHINE} -d ${MIKUSCAPE_VULKAN_DEF} -D vulkan-1.dll
			-l ${MIKUSCAPE_VULKAN_LIBRARY}
		DEPENDS ${MIKUSCAPE_VULKAN_DEF}
		VERBATIM)
endif()
add_custom_target(mikuscape_vulkan_library DEPENDS ${MIKUSCAPE_VULKAN_LIBRARY})
add_library(mikuscape_vulkan_loader STATIC IMPORTED)
set_target_properties(mikuscape_vulkan_loader PROPERTIES IMPORTED_LOCATION ${MIKUSCAPE_VULKAN_LIBRARY})

#
# The icon, drawn by a tool of the tree (tools/make-ico.c).  With llvm-mingw the tool must run
# on the build's computer, so it is compiled with the host's compiler; with Visual Studio it is
# a program of this build.
#
set(MIKUSCAPE_ICON ${MIKUSCAPE_BIN}/icon/Mikuscape.ico)
set(MIKUSCAPE_MAKE_ICO_SOURCES
	${MIKUSCAPE_DIR}/tools/make-ico.c
	${MIKUSCAPE_DIR}/tools/ico.c
	${MIKUSCAPE_ROOT}/userland/desktop/wayland/icons.c
	${MIKUSCAPE_ROOT}/userland/desktop/picture/png-write.c)
if(CMAKE_CROSSCOMPILING)
	find_program(MIKUSCAPE_HOST_CC NAMES cc gcc clang NO_CMAKE_FIND_ROOT_PATH)
	if(NOT MIKUSCAPE_HOST_CC)
		message(FATAL_ERROR "the icon's tool needs a C compiler of the build's computer (cc): set MIKUSCAPE_HOST_CC")
	endif()
	add_custom_command(OUTPUT ${MIKUSCAPE_ICON}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_BIN}/icon
		COMMAND ${MIKUSCAPE_HOST_CC} -std=gnu11 -O2 -Wall -Wextra -Werror
			-I${MIKUSCAPE_ROOT} -I${MIKUSCAPE_INCLUDE} -I${MIKUSCAPE_ROOT}/userland/base/libz
			-o ${MIKUSCAPE_BIN}/icon/make-ico ${MIKUSCAPE_MAKE_ICO_SOURCES} ${MIKUSCAPE_Z_SOURCES} -lm
		COMMAND ${MIKUSCAPE_BIN}/icon/make-ico ${MIKUSCAPE_ICON}.new
		COMMAND ${CMAKE_COMMAND} -E rename ${MIKUSCAPE_ICON}.new ${MIKUSCAPE_ICON}
		DEPENDS ${MIKUSCAPE_MAKE_ICO_SOURCES} ${MIKUSCAPE_Z_SOURCES}
		VERBATIM)
else()
	add_executable(mikuscape_make_ico ${MIKUSCAPE_MAKE_ICO_SOURCES})
	target_include_directories(mikuscape_make_ico PRIVATE ${MIKUSCAPE_ROOT}/userland/base/libz)
	target_link_libraries(mikuscape_make_ico PRIVATE mikuscape_flags mikuscape_z)
	set_target_properties(mikuscape_make_ico PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${MIKUSCAPE_BIN}/icon/$<CONFIG>)
	add_custom_command(OUTPUT ${MIKUSCAPE_ICON}
		COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_BIN}/icon
		COMMAND mikuscape_make_ico ${MIKUSCAPE_ICON}.new
		COMMAND ${CMAKE_COMMAND} -E rename ${MIKUSCAPE_ICON}.new ${MIKUSCAPE_ICON}
		DEPENDS mikuscape_make_ico
		VERBATIM)
endif()
add_custom_target(mikuscape_icon DEPENDS ${MIKUSCAPE_ICON})

#
# The program: its two files and its resources (the manifest, the icon and the version).  The
# libraries are linked in the order the Makefile's build uses.
#
set(MIKUSCAPE_SYSTEM_LIBRARIES
	ws2_32 iphlpapi bcrypt crypt32 dwmapi shcore imm32 shell32 ole32 uuid gdi32 user32 advapi32)
set(MIKUSCAPE_RESOURCE ${MIKUSCAPE_DIR}/resources/Mikuscape.rc)
add_executable(Mikuscape WIN32 ${MIKUSCAPE_DIR}/main.c ${MIKUSCAPE_DIR}/single.c ${MIKUSCAPE_RESOURCE})
target_link_libraries(Mikuscape PRIVATE
	mikuscape_flags
	mikuscape_ui mikuscape_browser libmedia mikuscape_keiland
	mikuscape_truetype mikuscape_png mikuscape_jpeg mikuscape_gif mikuscape_webp mikuscape_woff mikuscape_brotli mikuscape_zstd mikuscape_z
	mikuscape_ssl mikuscape_crypto
	mikuscape_vulkan_loader ${MIKUSCAPE_SYSTEM_LIBRARIES})
target_link_libraries(Mikuscape PRIVATE mikuscape_strict)
target_include_directories(Mikuscape PRIVATE ${MIKUSCAPE_DIR}/resources ${MIKUSCAPE_RC_INCLUDE} ${MIKUSCAPE_BIN}/icon)
set_source_files_properties(${MIKUSCAPE_RESOURCE} PROPERTIES
	OBJECT_DEPENDS "${MIKUSCAPE_DIR}/resources/Mikuscape.manifest;${MIKUSCAPE_RC_INCLUDE}/mikuscape-version.h;${MIKUSCAPE_ICON}")
add_dependencies(Mikuscape mikuscape_icon mikuscape_vulkan_library)
set_target_properties(Mikuscape PROPERTIES
	OUTPUT_NAME Mikuscape
	RUNTIME_OUTPUT_DIRECTORY ${MIKUSCAPE_BIN}/bin/$<CONFIG>
	VS_DEBUGGER_WORKING_DIRECTORY ${MIKUSCAPE_BIN}/bin/$<CONFIG>)
set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT Mikuscape)

# The program is static (it needs no DLL of the toolchain nor the C runtime's redistributable) and
# starts at wWinMain.  Its manifest is the resource's: the linker makes none.
# It reserves the Makefile's 8 MiB of stack for its main thread, which the engine's bounds on recursion count on.
if(MIKUSCAPE_MSVC_STYLE)
	target_link_options(Mikuscape PRIVATE /DEBUG /MANIFEST:NO /STACK:8388608
		$<$<NOT:$<CONFIG:Debug>>:/OPT:REF> $<$<NOT:$<CONFIG:Debug>>:/OPT:ICF>)
else()
	target_link_options(Mikuscape PRIVATE -static -municode LINKER:--stack,8388608)
endif()

#
# The files the program reads, in share\ beside it: the fonts under the names libkeiland looks
# for, the browser's pages, the certificates and the licenses.  They are made in the build
# directory once and copied to where the program is built and to the zip's folder.
#
set(MIKUSCAPE_SHARE
	"fonts/keiland.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/mahora/Mahora-Regular.ttf"
	"fonts/keiland-bold.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/mahora/Mahora-Bold.ttf"
	"fonts/keiland-mono.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/mahora/Mahora-Mono.ttf"
	"fonts/keiland-fallback-mono.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf"
	"fonts/keiland-fallback.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/droid-sans-fallback/DroidSansFallbackFull.ttf"
	"fonts/keiland-fallback-ja.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/vl-gothic/VL-Gothic-Regular.ttf"
	"fonts/keiland-emoji.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-color-emoji/NotoColorEmoji-2.047.ttf"
	"fonts/keiland-arabic.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-arabic/NotoSansArabic-Regular.ttf"
	"fonts/keiland-hebrew.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-hebrew/NotoSansHebrew-Regular.ttf"
	"fonts/keiland-thai.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-thai/NotoSansThai-Regular.ttf"
	"fonts/keiland-hangul.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/gothic-a1/GothicA1-Regular.ttf"
	"fonts/keiland-symbols2.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-symbols2/NotoSansSymbols2-Regular.ttf"
	"fonts/keiland-symbols.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-symbols/NotoSansSymbols-Regular.ttf"
	"fonts/keiland-math.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-math/NotoSansMath-Regular.ttf"
	"fonts/keiland-latin.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans/NotoSans-Regular.ttf"
	"fonts/keiland-yi.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-yi/NotoSansYi-Regular.ttf"
	"fonts/keiland-devanagari.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-devanagari/NotoSansDevanagari-Regular.ttf"
	"fonts/keiland-bengali.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-bengali/NotoSansBengali-Regular.ttf"
	"fonts/keiland-kannada.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-kannada/NotoSansKannada-Regular.ttf"
	"fonts/keiland-canadian.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/NotoSansCanadianAboriginal-Regular.ttf"
	"fonts/keiland-tibetan.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-serif-tibetan/NotoSerifTibetan-Regular.ttf"
	"fonts/keiland-armenian.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-armenian/NotoSansArmenian-Regular.ttf"
	"fonts/keiland-georgian.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-georgian/NotoSansGeorgian-Regular.ttf"
	"fonts/keiland-ethiopic.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/NotoSansEthiopic-Regular.ttf"
	"fonts/keiland-lao.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-lao/NotoSansLao-Regular.ttf"
	"fonts/keiland-thaana.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-thaana/NotoSansThaana-Regular.ttf"
	"fonts/keiland-cham.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-cham/NotoSansCham-Regular.ttf"
	"fonts/keiland-batak.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-batak/NotoSansBatak-Regular.ttf"
	"fonts/keiland-tai-viet.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/NotoSansTaiViet-Regular.ttf"
	"fonts/keiland-tai-le.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tai-le/NotoSansTaiLe-Regular.ttf"
	"fonts/keiland-vai.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-vai/NotoSansVai-Regular.ttf"
	"fonts/keiland-linear-a.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-linear-a/NotoSansLinearA-Regular.ttf"
	"fonts/keiland-tagbanwa.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/NotoSansTagbanwa-Regular.ttf"
	"fonts/keiland-lepcha.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-lepcha/NotoSansLepcha-Regular.ttf"
	"fonts/keiland-pahlavi.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/NotoSansInscriptionalPahlavi-Regular.ttf"
	"fonts/keiland-balinese.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-balinese/NotoSansBalinese-Regular.ttf"
	"fonts/keiland-egyptian.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/NotoSansEgyptianHieroglyphs-Regular.ttf"
	"fonts/keiland-tamil.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tamil/NotoSansTamil-Regular.ttf"
	"fonts/keiland-telugu.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-telugu/NotoSansTelugu-Regular.ttf"
	"fonts/keiland-gujarati.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-gujarati/NotoSansGujarati-Regular.ttf"
	"fonts/keiland-gurmukhi.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/NotoSansGurmukhi-Regular.ttf"
	"fonts/keiland-malayalam.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-malayalam/NotoSansMalayalam-Regular.ttf"
	"fonts/keiland-sinhala.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-sinhala/NotoSansSinhala-Regular.ttf"
	"fonts/keiland-oriya.ttf=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-oriya/NotoSansOriya-Regular.ttf"
	"browser/start.html=${MIKUSCAPE_ROOT}/userland/desktop/browser/data/start.html"
	"browser/about.html=${MIKUSCAPE_ROOT}/userland/desktop/browser/data/about.html"
	"browser/text.html=${MIKUSCAPE_ROOT}/userland/desktop/browser/data/text.html"
	"certs/ca-certificates.pem=${MIKUSCAPE_CA_FILE}"
	"licenses/README.txt=${MIKUSCAPE_DIR}/resources/licenses-README.txt"
	"licenses/zedBSD-LICENSE.txt=${MIKUSCAPE_ROOT}/LICENSE"
	"licenses/Mahora-LICENSE.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/mahora/LICENSE.txt"
	"licenses/JetBrainsMono-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/jetbrains-mono/LICENSE.txt"
	"licenses/DroidSansFallback-LICENSE.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/droid-sans-fallback/LICENSE.txt"
	"licenses/VL-Gothic-LICENSE.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/vl-gothic/LICENSE.txt"
	"licenses/NotoColorEmoji-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-color-emoji/LICENSE.txt"
	"licenses/NotoSansArabic-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-arabic/LICENSE.txt"
	"licenses/NotoSansHebrew-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-hebrew/LICENSE.txt"
	"licenses/NotoSansThai-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-thai/LICENSE.txt"
	"licenses/GothicA1-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/gothic-a1/LICENSE.txt"
	"licenses/NotoSansSymbols2-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-symbols2/LICENSE.txt"
	"licenses/NotoSansSymbols-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-symbols/LICENSE.txt"
	"licenses/NotoSansMath-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-math/LICENSE.txt"
	"licenses/NotoSans-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans/LICENSE.txt"
	"licenses/NotoSansYi-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-yi/LICENSE.txt"
	"licenses/NotoSansDevanagari-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-devanagari/LICENSE.txt"
	"licenses/NotoSansBengali-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-bengali/LICENSE.txt"
	"licenses/NotoSansKannada-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-kannada/LICENSE.txt"
	"licenses/NotoSansCanadianAboriginal-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-canadian-aboriginal/LICENSE.txt"
	"licenses/NotoSerifTibetan-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-serif-tibetan/LICENSE.txt"
	"licenses/NotoSansArmenian-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-armenian/LICENSE.txt"
	"licenses/NotoSansGeorgian-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-georgian/LICENSE.txt"
	"licenses/NotoSansEthiopic-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-ethiopic/LICENSE.txt"
	"licenses/NotoSansLao-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-lao/LICENSE.txt"
	"licenses/NotoSansThaana-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-thaana/LICENSE.txt"
	"licenses/NotoSansCham-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-cham/LICENSE.txt"
	"licenses/NotoSansBatak-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-batak/LICENSE.txt"
	"licenses/NotoSansTaiViet-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tai-viet/LICENSE.txt"
	"licenses/NotoSansTaiLe-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tai-le/LICENSE.txt"
	"licenses/NotoSansVai-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-vai/LICENSE.txt"
	"licenses/NotoSansLinearA-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-linear-a/LICENSE.txt"
	"licenses/NotoSansTagbanwa-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tagbanwa/LICENSE.txt"
	"licenses/NotoSansLepcha-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-lepcha/LICENSE.txt"
	"licenses/NotoSansInscriptionalPahlavi-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-inscriptional-pahlavi/LICENSE.txt"
	"licenses/NotoSansBalinese-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-balinese/LICENSE.txt"
	"licenses/NotoSansEgyptianHieroglyphs-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-egyptian-hieroglyphs/LICENSE.txt"
	"licenses/NotoSansTamil-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-tamil/LICENSE.txt"
	"licenses/NotoSansTelugu-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-telugu/LICENSE.txt"
	"licenses/NotoSansGujarati-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-gujarati/LICENSE.txt"
	"licenses/NotoSansGurmukhi-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-gurmukhi/LICENSE.txt"
	"licenses/NotoSansMalayalam-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-malayalam/LICENSE.txt"
	"licenses/NotoSansSinhala-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-sinhala/LICENSE.txt"
	"licenses/NotoSansOriya-OFL.txt=${MIKUSCAPE_ROOT}/userland/desktop/fonts/noto-sans-oriya/LICENSE.txt"
	"licenses/WHATWG-entities.txt=${MIKUSCAPE_ROOT}/userland/base/licenses/browser/WHATWG-entities"
	"licenses/WHATWG-encoding.txt=${MIKUSCAPE_ROOT}/userland/base/licenses/browser/WHATWG-encoding"
	"licenses/W3C-MathML-Core.txt=${MIKUSCAPE_ROOT}/userland/base/licenses/browser/W3C-MathML-Core"
	"licenses/Unicode-License-V3.txt=${MIKUSCAPE_ROOT}/userland/base/licenses/browser/Unicode-License-V3"
	"licenses/ca-certificates-MPL-2.0.txt=${MIKUSCAPE_ROOT}/userland/base/ca-certificates/MPL-2.0.txt"
	"licenses/Public-Suffix-List-MPL-2.0.txt=${MIKUSCAPE_ROOT}/userland/base/licenses/browser/Public-Suffix-List-MPL-2.0"
	"licenses/RFC7932-BSD-2-Clause.txt=${MIKUSCAPE_ROOT}/userland/desktop/libbrotli/RFC7932-BSD-2-Clause"
	"licenses/RFC8878-BSD-2-Clause.txt=${MIKUSCAPE_ROOT}/userland/base/libzstd/RFC8878-BSD-2-Clause")
set(MIKUSCAPE_STAGE ${MIKUSCAPE_BIN}/stage)
set(MIKUSCAPE_STAGE_OUTPUTS)
# On ARM64 clang compiles the H.264 decoder's NEON code with its <arm_neon.h>, whose permission notice goes with it
# (MSVC's cl.exe does not compile that code).
if(MIKUSCAPE_ARCH STREQUAL "aarch64" AND CMAKE_C_COMPILER_ID MATCHES "Clang")
	list(APPEND MIKUSCAPE_SHARE "licenses/arm_neon-LICENSE.txt=${MIKUSCAPE_ROOT}/userland/desktop/libmedia/arm_neon-LICENSE")
endif()
foreach(pair IN LISTS MIKUSCAPE_SHARE)
	string(REPLACE "=" ";" parts "${pair}")
	list(GET parts 0 name)
	list(GET parts 1 from)
	add_custom_command(OUTPUT ${MIKUSCAPE_STAGE}/share/${name}
		COMMAND ${CMAKE_COMMAND} -E copy ${from} ${MIKUSCAPE_STAGE}/share/${name}
		DEPENDS ${from}
		VERBATIM)
	list(APPEND MIKUSCAPE_STAGE_OUTPUTS ${MIKUSCAPE_STAGE}/share/${name})
endforeach()
# What an earlier build of the directory left there and the list no longer has.
file(GLOB MIKUSCAPE_STAGED_LICENSES ${MIKUSCAPE_STAGE}/share/licenses/*)
list(REMOVE_ITEM MIKUSCAPE_STAGED_LICENSES ${MIKUSCAPE_STAGE_OUTPUTS})
if(MIKUSCAPE_STAGED_LICENSES)
	file(REMOVE ${MIKUSCAPE_STAGED_LICENSES})
endif()
add_custom_target(mikuscape_share DEPENDS ${MIKUSCAPE_STAGE_OUTPUTS})
add_dependencies(Mikuscape mikuscape_share)
add_custom_command(TARGET Mikuscape POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E copy_directory ${MIKUSCAPE_STAGE}/share $<TARGET_FILE_DIR:Mikuscape>/share
	VERBATIM)

#
# The folder the zip holds (Mikuscape\ in the build directory): the program, and with llvm-mingw
# its debug information apart (Mikuscape.dbg, the program keeps the link to it; the symbol table
# stays, so a stack has names without it), and share\.
#
set(MIKUSCAPE_DIST ${MIKUSCAPE_BIN}/Mikuscape)
if(NOT MIKUSCAPE_MSVC_STYLE AND CMAKE_OBJCOPY)
	set(MIKUSCAPE_DIST_PROGRAM
		COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:Mikuscape> ${MIKUSCAPE_BIN}/Mikuscape.dbg
		COMMAND ${CMAKE_OBJCOPY} --strip-debug --add-gnu-debuglink=${MIKUSCAPE_BIN}/Mikuscape.dbg
			$<TARGET_FILE:Mikuscape> ${MIKUSCAPE_DIST}/Mikuscape.exe)
else()
	set(MIKUSCAPE_DIST_PROGRAM COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:Mikuscape> ${MIKUSCAPE_DIST}/Mikuscape.exe)
endif()
add_custom_target(dist
	COMMAND ${CMAKE_COMMAND} -E remove_directory ${MIKUSCAPE_DIST}
	COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_DIST}
	${MIKUSCAPE_DIST_PROGRAM}
	COMMAND ${CMAKE_COMMAND} -E copy_directory ${MIKUSCAPE_STAGE}/share ${MIKUSCAPE_DIST}/share
	VERBATIM)
add_dependencies(dist Mikuscape mikuscape_share)

# The zip of the folder, its entries in a fixed order and time (the same files make the same zip).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
	set(MIKUSCAPE_ZIP ${MIKUSCAPE_BIN}/Mikuscape-${MIKUSCAPE_VERSION}-${MIKUSCAPE_ZIP_NAME}.zip)
	add_custom_target(zip
		COMMAND ${Python3_EXECUTABLE} -I ${MIKUSCAPE_DIR}/tools/make-zip.py ${MIKUSCAPE_DIST} ${MIKUSCAPE_ZIP}
		VERBATIM)
	add_dependencies(zip dist)
endif()

#
# script-core.exe: libbrowser's script core (the base library, the virtual machine, JavaScript and
# the operating-system layer) alone, the same files as the Makefile's libbrowser-script.a, in a
# console program that links nothing else of the tree and no Vulkan.  It is not part of a build
# that does not name it.
#
mikuscape_make_list(MIKUSCAPE_SCRIPT_SOURCES userland/desktop/libbrowser/sources.mk LIBBROWSER_SCRIPT_SOURCES)
list(REMOVE_ITEM MIKUSCAPE_SCRIPT_SOURCES ${MIKUSCAPE_BROWSER_POSIX_SOURCES})
set(MIKUSCAPE_SCRIPT_WIN32_SOURCES
	userland/desktop/libbrowser/base/os-win32.c
	userland/desktop/libbrowser/base/os-system-win32.c
	userland/desktop/libbrowser/base/os-file-win32.c
	userland/desktop/libbrowser/base/os-time-win32.c
	userland/desktop/libbrowser/base/os-zones.c)
list(TRANSFORM MIKUSCAPE_SCRIPT_WIN32_SOURCES PREPEND ${MIKUSCAPE_ROOT}/)
add_library(mikuscape_script STATIC EXCLUDE_FROM_ALL ${MIKUSCAPE_SCRIPT_SOURCES} ${MIKUSCAPE_SCRIPT_WIN32_SOURCES})
target_link_libraries(mikuscape_script PRIVATE mikuscape_strict)
add_executable(script-core EXCLUDE_FROM_ALL ${MIKUSCAPE_DIR}/tools/script-core-main.c)
target_link_libraries(script-core PRIVATE mikuscape_strict mikuscape_script ${MIKUSCAPE_SYSTEM_LIBRARIES})
set_target_properties(script-core PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${MIKUSCAPE_BIN}/tests)

# 8 MiB of stack for the main thread, which the engine's bounds on recursion count on (the linkers' default is 1 MiB).
if(MIKUSCAPE_MSVC_STYLE)
	target_link_options(script-core PRIVATE /STACK:8388608)
else()
	target_link_options(script-core PRIVATE -static LINKER:--stack,8388608)
endif()

#
# The self-tests of the just-in-time compilers, run with script-core.exe (x64 only: the engine runs
# no machine code on ARM64 Windows).  MIKUSCAPE_EXPECT_JIT says whether script-core.exe is to have
# the compilers: the tests fail when the build is not what it says.
#
if(MIKUSCAPE_ARCH STREQUAL "x86_64")
	set(MIKUSCAPE_EXPECT_JIT ON)
	add_custom_target(jit-selftest
		COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:script-core> -DTESTS=${MIKUSCAPE_ROOT}/tests
			-DUNWIND_TEST=$<TARGET_FILE:jit-unwind-test>
			-DEXPECT_JIT=${MIKUSCAPE_EXPECT_JIT} -P ${MIKUSCAPE_DIR}/cmake/jit-selftest.cmake
		VERBATIM)
	add_dependencies(jit-selftest script-core)

	# The test of the system's unwinding through machine code, which handles structured exceptions: the
	# compilers of Visual Studio take __try as it is, and clang by its own name with the Microsoft extensions.
	add_executable(jit-unwind-test EXCLUDE_FROM_ALL ${MIKUSCAPE_ROOT}/tests/browser-jit-unwind-win32-test.c)
	target_link_libraries(jit-unwind-test PRIVATE mikuscape_strict mikuscape_script ${MIKUSCAPE_SYSTEM_LIBRARIES})
	set_target_properties(jit-unwind-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY ${MIKUSCAPE_BIN}/tests)
	if(MIKUSCAPE_MSVC_STYLE)
		target_link_options(jit-unwind-test PRIVATE /STACK:8388608)
	else()
		target_compile_options(jit-unwind-test PRIVATE -fms-extensions)
		target_link_options(jit-unwind-test PRIVATE -static LINKER:--stack,8388608)
	endif()
	add_dependencies(jit-selftest jit-unwind-test)
endif()
