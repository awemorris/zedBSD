# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# Mikuscape (zedBSD's Browser App) for Linux: userland/desktop/browser on libbrowser and on
# libkeiland's plain Wayland layer, built to be installed.  The Makefile of this directory builds
# the same sources into one directory to try them there; this build has an install step.
#
# The build takes the source lists from the Makefiles of the tree (GNU make prints them, through
# lists.mk), and the data's list from the Makefile of this directory.  It downloads nothing.
#
#   cmake -S apps/browser/linux -B <build> -DCMAKE_INSTALL_PREFIX=<prefix>
#   cmake --build <build> -j4
#   cmake --install <build>
#   <prefix>/bin/mikuscape https://example.com/
#
#   -DMIKUSCAPE_VULKAN_INCLUDE=<directory>  the directory holding vulkan/vulkan_core.h
#                                           (empty: the system's headers)
#   -DMIKUSCAPE_COMMIT=<commit>             the commit About shows (empty: git's)
#   -DMIKUSCAPE_WERROR=OFF                  do not make warnings errors
#
# Installed: bin/mikuscape, bin/mikuscape-video-check (tells whether the GPU decodes the video),
# <libdir>/mikuscape (the tree's libraries, found by RUNPATH),
# libexec/mikuscape/keiland-pdf (the program that reads a PDF in a process of its own),
# share/mikuscape (the fonts, their licenses and the browser's own pages), and for the desktop the
# entry in share/applications, the metainfo in share/metainfo and the icons in share/icons/hicolor.
#
# The installed tree cannot be moved.  The paths of the libraries, the helper, the fonts and the
# pages are compiled into the program, so the prefix is chosen when the build is configured, and
# an install into another prefix stops (DESTDIR does work).
#

cmake_minimum_required(VERSION 3.20)
project(mikuscape VERSION 0.9.0 LANGUAGES C)

get_filename_component(MIKUSCAPE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(MIKUSCAPE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# The application's ID: the Wayland app_id of the window.
set(MIKUSCAPE_APP_ID io.noctvm.mikuscape)

# The metainfo's newest release names the version too; a version changed in one place only stops here.
set(MIKUSCAPE_METAINFO ${MIKUSCAPE_DIR}/freedesktop/${MIKUSCAPE_APP_ID}.metainfo.xml)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MIKUSCAPE_METAINFO})
file(STRINGS ${MIKUSCAPE_METAINFO} MIKUSCAPE_RELEASES REGEX "<release version=\"")
if(NOT MIKUSCAPE_RELEASES)
	message(FATAL_ERROR "${MIKUSCAPE_METAINFO} names no release")
endif()
list(GET MIKUSCAPE_RELEASES 0 MIKUSCAPE_RELEASE)
string(REGEX MATCH "<release version=\"([^\"]*)\"" MIKUSCAPE_RELEASE "${MIKUSCAPE_RELEASE}")
if(NOT CMAKE_MATCH_1 STREQUAL PROJECT_VERSION)
	message(FATAL_ERROR "The first release of ${MIKUSCAPE_METAINFO} is ${CMAKE_MATCH_1}, the project's version is ${PROJECT_VERSION}")
endif()

set(MIKUSCAPE_VULKAN_INCLUDE "" CACHE PATH "A directory holding vulkan/vulkan_core.h (empty: the system's headers)")
set(MIKUSCAPE_COMMIT "" CACHE STRING "The commit About shows (empty: git's)")
option(MIKUSCAPE_WERROR "Make every warning an error" ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
	set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "The kind of build" FORCE)
endif()

# The same code as the Makefile's build: no NDEBUG, so the assertions stay.
set(CMAKE_C_FLAGS_RELEASE "-O2")
set(CMAKE_C_FLAGS_RELWITHDEBINFO "-O2 -g")

include(GNUInstallDirs)
include(CheckPIESupported)
check_pie_supported()

#
# The prefix is compiled in, so an install into another one would not run: it stops before it puts
# anything there.  This rule comes first, before every other install rule.
#
string(REGEX REPLACE "/$" "" MIKUSCAPE_PREFIX "${CMAKE_INSTALL_PREFIX}")
install(CODE "
	string(REGEX REPLACE \"/$\" \"\" given \"\${CMAKE_INSTALL_PREFIX}\")
	if(NOT given STREQUAL \"${MIKUSCAPE_PREFIX}\")
		message(FATAL_ERROR \"Mikuscape is built for ${CMAKE_INSTALL_PREFIX}: configure again with -DCMAKE_INSTALL_PREFIX=\${CMAKE_INSTALL_PREFIX}\")
	endif()")

# The tree's libraries are private to Mikuscape, and found by RUNPATH (as the Makefile's build links them).
set(MIKUSCAPE_PRIVATE_LIBDIR ${CMAKE_INSTALL_LIBDIR}/mikuscape)
set(CMAKE_INSTALL_RPATH "${CMAKE_INSTALL_FULL_LIBDIR}/mikuscape")
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/bin)
add_link_options(LINKER:--enable-new-dtags)

# The commit of the About card: the one given, else git's, else unknown.
set(MIKUSCAPE_BUILD_COMMIT "${MIKUSCAPE_COMMIT}")
if(NOT MIKUSCAPE_BUILD_COMMIT)
	find_program(MIKUSCAPE_GIT git)
	if(MIKUSCAPE_GIT)
		execute_process(COMMAND ${MIKUSCAPE_GIT} rev-parse --short=10 HEAD
			WORKING_DIRECTORY ${MIKUSCAPE_ROOT}
			OUTPUT_VARIABLE MIKUSCAPE_GIT_COMMIT
			OUTPUT_STRIP_TRAILING_WHITESPACE
			RESULT_VARIABLE MIKUSCAPE_GIT_RESULT
			ERROR_QUIET)
		if(MIKUSCAPE_GIT_RESULT STREQUAL "0")
			set(MIKUSCAPE_BUILD_COMMIT "${MIKUSCAPE_GIT_COMMIT}")
		endif()
	endif()
endif()
if(NOT MIKUSCAPE_BUILD_COMMIT)
	set(MIKUSCAPE_BUILD_COMMIT unknown)
endif()

#
# The source and header lists, printed by GNU make through lists.mk: each line NAME=paths becomes
# MIKUSCAPE_LIST_NAME, with absolute paths.
#
find_program(MIKUSCAPE_GNU_MAKE NAMES gmake make REQUIRED)
execute_process(COMMAND ${MIKUSCAPE_GNU_MAKE} -rR --no-print-directory -f apps/browser/linux/lists.mk
	WORKING_DIRECTORY ${MIKUSCAPE_ROOT}
	OUTPUT_VARIABLE MIKUSCAPE_LISTS
	COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" MIKUSCAPE_LISTS "${MIKUSCAPE_LISTS}")
foreach(line IN LISTS MIKUSCAPE_LISTS)
	if(line MATCHES "^([A-Z0-9_]+)=(.*)$")
		set(name ${CMAKE_MATCH_1})
		string(REGEX MATCHALL "[^ ]+" words "${CMAKE_MATCH_2}")
		set(paths)
		foreach(word IN LISTS words)
			get_filename_component(path "${word}" ABSOLUTE BASE_DIR ${MIKUSCAPE_ROOT})
			list(APPEND paths ${path})
		endforeach()
		set(MIKUSCAPE_LIST_${name} "${paths}")
	endif()
endforeach()

# Puts the files of the named lists into a variable; a list that is not there or empty stops the configure.
function(mikuscape_list out)
	set(files)
	foreach(name IN LISTS ARGN)
		if(NOT MIKUSCAPE_LIST_${name})
			message(FATAL_ERROR "apps/browser/linux/lists.mk gave no ${name}")
		endif()
		list(APPEND files ${MIKUSCAPE_LIST_${name}})
	endforeach()
	set(${out} "${files}" PARENT_SCOPE)
endfunction()

# A change in a file the lists came from, or in the Makefile the data's list is read from, configures again.
mikuscape_list(MIKUSCAPE_MAKEFILES MAKEFILE_LIST)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${MIKUSCAPE_MAKEFILES} ${MIKUSCAPE_DIR}/Makefile)

#
# The headers the build takes from zedBSD's C library side and from its kernel interface, copied
# so that include/libc is not on the include path (it would hide the C library's headers).
#
set(MIKUSCAPE_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
mikuscape_list(MIKUSCAPE_LIBC_HEADERS KEILAND_LINUX_HEADERS LIBEGL_LINUX_HEADERS)
foreach(header IN LISTS MIKUSCAPE_LIBC_HEADERS)
	file(RELATIVE_PATH name ${MIKUSCAPE_ROOT}/include/libc ${header})
	configure_file(${header} ${MIKUSCAPE_INCLUDE}/${name} COPYONLY)
endforeach()
file(GLOB_RECURSE MIKUSCAPE_UAPI_HEADERS CONFIGURE_DEPENDS RELATIVE ${MIKUSCAPE_ROOT}/include ${MIKUSCAPE_ROOT}/include/uapi/*.h)
foreach(header IN LISTS MIKUSCAPE_UAPI_HEADERS)
	configure_file(${MIKUSCAPE_ROOT}/include/${header} ${MIKUSCAPE_INCLUDE}/${header} COPYONLY)
endforeach()

#
# Vulkan's headers, from the given directory or the system's.  vulkan_zedbsd.h, zedBSD's extension
# header, reads the vulkan_core.h beside it, so that one and vk_platform.h are copied next to it.
#
if(MIKUSCAPE_VULKAN_INCLUDE)
	set(MIKUSCAPE_VULKAN_HEADERS ${MIKUSCAPE_VULKAN_INCLUDE})
else()
	find_path(MIKUSCAPE_SYSTEM_VULKAN_INCLUDE vulkan/vulkan_core.h)
	set(MIKUSCAPE_VULKAN_HEADERS ${MIKUSCAPE_SYSTEM_VULKAN_INCLUDE})
endif()
if(NOT EXISTS ${MIKUSCAPE_VULKAN_HEADERS}/vulkan/vulkan_core.h)
	message(FATAL_ERROR "The Vulkan headers were not found: install them (libvulkan-dev on Debian), or give -DMIKUSCAPE_VULKAN_INCLUDE=<the directory holding vulkan/vulkan_core.h>")
endif()
configure_file(${MIKUSCAPE_ROOT}/include/libc/vulkan/vulkan_zedbsd.h ${MIKUSCAPE_INCLUDE}/vulkan/vulkan_zedbsd.h COPYONLY)
foreach(header vulkan_core.h vk_platform.h)
	configure_file(${MIKUSCAPE_VULKAN_HEADERS}/vulkan/${header} ${MIKUSCAPE_INCLUDE}/vulkan/${header} COPYONLY)
endforeach()

#
# The flags every C file of the build is compiled with: GNU's and POSIX's interfaces, the tree's
# paths from its top, the desktop's headers, the copied headers, and where the installed program
# finds its files.
#
add_library(mikuscape_flags INTERFACE)
target_include_directories(mikuscape_flags INTERFACE
	${MIKUSCAPE_ROOT}
	${MIKUSCAPE_ROOT}/apps/keiland/include
	${MIKUSCAPE_INCLUDE}
	${MIKUSCAPE_VULKAN_INCLUDE})
target_compile_definitions(mikuscape_flags INTERFACE
	_GNU_SOURCE
	KEILAND_BINDIR="${CMAKE_INSTALL_FULL_BINDIR}"
	KEILAND_LIBEXECDIR="${CMAKE_INSTALL_FULL_LIBEXECDIR}/mikuscape"
	KEILAND_DATADIR="${CMAKE_INSTALL_FULL_DATADIR}/mikuscape"
	KEILAND_SYSCONFDIR="${CMAKE_INSTALL_FULL_SYSCONFDIR}/mikuscape")
# -Wno-format-truncation: GCC's guess that a bounded snprintf may cut its text (the texts are cut on purpose).
target_compile_options(mikuscape_flags INTERFACE -std=gnu17 -Wall -Wextra -Wno-format-truncation)
if(MIKUSCAPE_WERROR)
	target_compile_options(mikuscape_flags INTERFACE -Werror)
endif()

# A shared library of the tree under its own file name, with no symbol left undefined and with its version script, if it has one.
function(mikuscape_library target file map)
	add_library(${target} SHARED ${ARGN})
	set_target_properties(${target} PROPERTIES PREFIX "" OUTPUT_NAME ${file} SUFFIX "")
	target_link_libraries(${target} PRIVATE mikuscape_flags)
	target_link_options(${target} PRIVATE LINKER:-z,defs)
	if(map)
		target_link_options(${target} PRIVATE LINKER:--version-script=${map})
		set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${map})
	endif()
	install(TARGETS ${target} LIBRARY DESTINATION ${MIKUSCAPE_PRIVATE_LIBDIR})
endfunction()

# The compression and picture libraries, the Wayland client library and the font library.
set(MIKUSCAPE_USERLAND ${MIKUSCAPE_ROOT}/userland)
mikuscape_list(sources LIBZ_SOURCES)
mikuscape_library(mikuscape_z libz.so ${MIKUSCAPE_USERLAND}/base/libz/exports.map ${sources})
mikuscape_list(sources LIBPNG_SOURCES)
mikuscape_library(mikuscape_png libpng.so ${MIKUSCAPE_USERLAND}/desktop/libpng/exports.map ${sources})
target_link_libraries(mikuscape_png PRIVATE mikuscape_z m)
mikuscape_list(sources LIBJPEG_SOURCES)
mikuscape_library(mikuscape_jpeg libjpeg.so ${MIKUSCAPE_USERLAND}/desktop/libjpeg/exports.map ${sources})
target_link_libraries(mikuscape_jpeg PRIVATE m)
mikuscape_list(sources LIBGIF_SOURCES)
mikuscape_library(mikuscape_gif libgif.so ${MIKUSCAPE_USERLAND}/desktop/libgif/exports.map ${sources})
mikuscape_list(sources KEILAND_LINUX_WAYLAND_SOURCES)
mikuscape_library(mikuscape_wayland libwayland-client.so ${MIKUSCAPE_USERLAND}/desktop/libwayland/exports.map ${sources})
mikuscape_list(sources LIBTRUETYPE_SOURCES)
mikuscape_library(mikuscape_truetype libtruetype.so ${MIKUSCAPE_USERLAND}/desktop/libtruetype/exports.map ${sources})
target_link_libraries(mikuscape_truetype PRIVATE m)

# The PDF reader (with the digests of the tree's C library) and the helper that reads a document in a process of its own.
mikuscape_list(sources KEILAND_LINUX_LIBPDF_SOURCES)
mikuscape_list(digest KEILAND_LINUX_DIGEST_SOURCES)
mikuscape_library(mikuscape_pdf libpdf.so "" ${sources} ${digest})
target_link_libraries(mikuscape_pdf PRIVATE mikuscape_z mikuscape_jpeg mikuscape_truetype m)
mikuscape_list(sources KEILAND_LINUX_PDF_HELPER_SOURCES)
add_executable(keiland-pdf ${sources} ${digest})
target_link_libraries(keiland-pdf PRIVATE mikuscape_flags mikuscape_pdf mikuscape_truetype mikuscape_jpeg mikuscape_z m)
install(TARGETS keiland-pdf RUNTIME DESTINATION ${CMAKE_INSTALL_LIBEXECDIR}/mikuscape)

#
# The tree's Vulkan layer, libvulkan.so.1, over the host's Vulkan, which it opens by name.  Its
# forwarders and its version script are generated.
#
set(MIKUSCAPE_GEN ${CMAKE_CURRENT_BINARY_DIR}/gen)
set(MIKUSCAPE_LIBVULKAN ${MIKUSCAPE_ROOT}/apps/libvulkan)
add_custom_command(OUTPUT ${MIKUSCAPE_GEN}/forward.inc ${MIKUSCAPE_GEN}/exports.map
	COMMAND ${CMAKE_COMMAND} -E make_directory ${MIKUSCAPE_GEN}
	COMMAND sh ${MIKUSCAPE_LIBVULKAN}/gen-forward.sh ${MIKUSCAPE_LIBVULKAN}/functions.tsv ${MIKUSCAPE_GEN}
	DEPENDS ${MIKUSCAPE_LIBVULKAN}/functions.tsv ${MIKUSCAPE_LIBVULKAN}/gen-forward.sh
	VERBATIM)
mikuscape_list(sources LIBVULKAN_COMPAT_SOURCES)
mikuscape_library(mikuscape_vulkan libvulkan.so.1 ${MIKUSCAPE_GEN}/exports.map ${sources} ${MIKUSCAPE_GEN}/forward.inc)
target_include_directories(mikuscape_vulkan PRIVATE ${MIKUSCAPE_GEN})
# Where the host's libvulkan.so.1 is looked for: the multiarch directory first, if there is one.
set(MIKUSCAPE_VULKAN_BACKENDS /usr/lib64/libvulkan.so.1:/usr/lib/libvulkan.so.1)
if(CMAKE_LIBRARY_ARCHITECTURE)
	set(MIKUSCAPE_VULKAN_BACKENDS /usr/lib/${CMAKE_LIBRARY_ARCHITECTURE}/libvulkan.so.1:${MIKUSCAPE_VULKAN_BACKENDS})
endif()
target_compile_definitions(mikuscape_vulkan PRIVATE KEILAND_VULKAN_BACKEND_PATHS="${MIKUSCAPE_VULKAN_BACKENDS}")
target_link_options(mikuscape_vulkan PRIVATE LINKER:-Bsymbolic)
target_link_libraries(mikuscape_vulkan PRIVATE mikuscape_wayland ${CMAKE_DL_LIBS})

# zedBSD's EGL and OpenGL ES over that Vulkan; each finds the other by these names.
mikuscape_list(sources LIBEGL_LINUX_SOURCES)
mikuscape_library(mikuscape_egl libzed-egl.so ${MIKUSCAPE_USERLAND}/desktop/libegl/exports.map ${sources})
target_compile_definitions(mikuscape_egl PRIVATE ZEGL_GLES_LIBRARY="libzed-gles.so")
target_link_libraries(mikuscape_egl PRIVATE mikuscape_vulkan mikuscape_wayland ${CMAKE_DL_LIBS} pthread)
mikuscape_list(sources LIBGLESV2_LINUX_SOURCES)
mikuscape_library(mikuscape_gles libzed-gles.so ${MIKUSCAPE_USERLAND}/desktop/libglesv2/exports.map ${sources})
target_link_libraries(mikuscape_gles PRIVATE mikuscape_egl mikuscape_vulkan m pthread)

# libkeiland's plain Wayland layer.
mikuscape_list(sources LIBKEILAND_LINUX_SOURCES)
mikuscape_library(mikuscape_keiland libkeiland.so ${MIKUSCAPE_USERLAND}/desktop/libkeiland/exports.map ${sources})
target_link_libraries(mikuscape_keiland PRIVATE mikuscape_wayland mikuscape_truetype mikuscape_png mikuscape_vulkan m)

# libmedia, compiled once for both the browser's engine and the video check, with the engine's options.
mikuscape_list(sources LIBMEDIA_SOURCES)
add_library(mikuscape_media OBJECT ${sources})
target_link_libraries(mikuscape_media PRIVATE mikuscape_flags)
target_include_directories(mikuscape_media PRIVATE ${MIKUSCAPE_USERLAND}/desktop/libmedia)
target_compile_options(mikuscape_media PRIVATE -fwrapv)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
	target_compile_options(mikuscape_media PRIVATE -Wno-maybe-uninitialized)
endif()

#
# The browser's engine, libbrowser.so: with the media, picture, compression, TLS and crypto code
# built in; its version script lets only the engine's own calls out.
#
mikuscape_list(sources LIBBROWSER_SOURCES LIBBROWSER_WEBGL_SOURCES LIBWEBP_SOURCES LIBWOFF_SOURCES
	LIBBROTLI_SOURCES LIBZSTD_SOURCES LIBCRYPTO_SOURCES LIBCRYPTO_POSIX_SOURCES LIBSSL_SOURCES)
mikuscape_library(mikuscape_browser libbrowser.so ${MIKUSCAPE_USERLAND}/desktop/libbrowser/exports.map ${sources})
target_include_directories(mikuscape_browser PRIVATE
	${MIKUSCAPE_USERLAND}/desktop/libbrowser
	${MIKUSCAPE_USERLAND}/desktop/browser
	${MIKUSCAPE_USERLAND}/desktop/libmedia)
target_compile_definitions(mikuscape_browser PRIVATE VM_HEAP_NEW=1)
# Sums of a page's extreme lengths wrap, as in the engine's own Makefile.
target_compile_options(mikuscape_browser PRIVATE -fwrapv)
# gcc cannot see through some of the engine's initialisation; clang rejects the option.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
	target_compile_options(mikuscape_browser PRIVATE -Wno-maybe-uninitialized)
endif()
target_link_libraries(mikuscape_browser PRIVATE mikuscape_media mikuscape_truetype mikuscape_jpeg mikuscape_png mikuscape_z mikuscape_gif
	mikuscape_vulkan mikuscape_egl mikuscape_gles m ${CMAKE_DL_LIBS} pthread)

# The program.  Its entry (start.c) sets the host's allocator up, then calls the one the POSIX systems share under another name.
mikuscape_list(sources KEILAND_BROWSER_SOURCES)
add_executable(mikuscape ${sources} ${MIKUSCAPE_DIR}/start.c)
set_source_files_properties(${MIKUSCAPE_USERLAND}/desktop/browser/main-posix.c
	PROPERTIES COMPILE_DEFINITIONS main=browser_posix_main)
# Only about.c takes the commit, so that a new commit does not build everything again.
set_source_files_properties(${MIKUSCAPE_USERLAND}/desktop/browser/shell/about.c
	PROPERTIES COMPILE_DEFINITIONS "SHELL_BUILD_COMMIT=\"${MIKUSCAPE_BUILD_COMMIT}\"")
# A Linux desktop opens the downloads' folder in the file manager of the user's choice.
set_source_files_properties(${MIKUSCAPE_USERLAND}/desktop/browser/shell/downloads.c
	PROPERTIES COMPILE_DEFINITIONS "DOWNLOADS_PROGRAM=\"/usr/bin/xdg-open\"")
target_include_directories(mikuscape PRIVATE ${MIKUSCAPE_USERLAND}/desktop/browser)
target_compile_definitions(mikuscape PRIVATE
	SHELL_APPLICATION_ID="${MIKUSCAPE_APP_ID}"
	SHELL_VERSION="${PROJECT_VERSION}")
target_link_libraries(mikuscape PRIVATE mikuscape_flags mikuscape_browser mikuscape_keiland mikuscape_vulkan
	mikuscape_wayland mikuscape_z m pthread)
install(TARGETS mikuscape RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

# The program that tells whether this machine's GPU decodes the video: libmedia, as the browser asks it, over the same Vulkan layer.
add_executable(mikuscape-video-check ${MIKUSCAPE_DIR}/video-check.c)
target_compile_definitions(mikuscape-video-check PRIVATE
	CHECK_APPLICATION_ID="${MIKUSCAPE_APP_ID}"
	CHECK_VERSION="${PROJECT_VERSION}")
target_link_libraries(mikuscape-video-check PRIVATE mikuscape_flags mikuscape_media mikuscape_vulkan m pthread ${CMAKE_DL_LIBS})
install(TARGETS mikuscape-video-check RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

#
# The data of share/mikuscape: the fonts, the licenses and the browser's own pages, as the
# KEILAND_LINUX_DATA lines of the Makefile of this directory name them.
#
file(STRINGS ${MIKUSCAPE_DIR}/Makefile MIKUSCAPE_DATA_LINES REGEX "call KEILAND_LINUX_DATA,")
if(NOT MIKUSCAPE_DATA_LINES)
	message(FATAL_ERROR "apps/browser/linux/Makefile has no KEILAND_LINUX_DATA line")
endif()
foreach(line IN LISTS MIKUSCAPE_DATA_LINES)
	if(NOT line MATCHES "^\\$\\(eval \\$\\(call KEILAND_LINUX_DATA,share/(.+)/([^,/]+),(.+)\\)\\)$")
		message(FATAL_ERROR "apps/browser/linux/Makefile: cannot read this line: ${line}")
	endif()
	set(directory ${CMAKE_MATCH_1})
	set(name ${CMAKE_MATCH_2})
	string(REPLACE "$(KEILAND_BROWSER_DIR)" "userland/desktop/browser" from "${CMAKE_MATCH_3}")
	if(NOT EXISTS ${MIKUSCAPE_ROOT}/${from})
		message(FATAL_ERROR "apps/browser/linux/Makefile names a file that is not there: ${from}")
	endif()
	# The notice of clang's <arm_neon.h> goes with the program only when clang compiles for arm64.
	if(name STREQUAL "arm_neon-LICENSE"
	    AND NOT (CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$" AND CMAKE_C_COMPILER_ID MATCHES "Clang"))
		continue()
	endif()
	install(FILES ${MIKUSCAPE_ROOT}/${from} DESTINATION ${CMAKE_INSTALL_DATADIR}/mikuscape/${directory} RENAME ${name})
endforeach()

# The desktop entry, the metainfo and the icons, each named by the application's ID.
install(FILES ${MIKUSCAPE_DIR}/freedesktop/${MIKUSCAPE_APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES ${MIKUSCAPE_METAINFO} DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
foreach(size 16 24 32 48 64 128 256 512)
	install(FILES ${MIKUSCAPE_DIR}/freedesktop/icons/${MIKUSCAPE_APP_ID}-${size}.png
		DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/${size}x${size}/apps
		RENAME ${MIKUSCAPE_APP_ID}.png)
endforeach()
install(FILES ${MIKUSCAPE_DIR}/freedesktop/icons/${MIKUSCAPE_APP_ID}.svg
	DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/scalable/apps)
