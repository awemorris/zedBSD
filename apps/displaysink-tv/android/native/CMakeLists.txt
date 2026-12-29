# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# DisplaySink's native library for one ABI.  It is configured with the NDK's toolchain file
# by the top of the build (apps/displaysink-tv/android), once for each ABI.  DISPSINK_ROOT is
# the root of the tree.  The library is made of the app's own files (jni/) and of the files
# mikuterm's RDP display tab shares with it (apps/terminal/common), with libkeiland's Android
# layer; it has no terminal in it.
#

cmake_minimum_required(VERSION 3.20)
project(displaysink-native LANGUAGES C)

if(NOT DISPSINK_ROOT)
	get_filename_component(DISPSINK_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
endif()
file(TO_CMAKE_PATH "${DISPSINK_ROOT}" DISPSINK_ROOT)

# The lists mikuterm's builds share (the reader of the tree's sources.mk lists is among them,
# and it wants the tree's top in MIKUTERM_ROOT), and libkeiland's.
set(MIKUTERM_ROOT ${DISPSINK_ROOT})
include(${MIKUTERM_ROOT}/apps/terminal/common/cmake/mikuterm-sources.cmake)
include(${MIKUTERM_ROOT}/apps/libkeiland/cmake/keiland-sources.cmake)

mikuterm_read_sources(DISPSINK_TRUETYPE_SOURCES userland/desktop/libtruetype/sources.mk LIBTRUETYPE_SOURCES)
mikuterm_read_sources(DISPSINK_PNG_SOURCES userland/desktop/libpng/sources.mk LIBPNG_SOURCES)
mikuterm_read_sources(DISPSINK_Z_SOURCES userland/base/libz/sources.mk LIBZ_SOURCES)
mikuterm_read_sources(DISPSINK_CRYPTO_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_SOURCES)
mikuterm_read_sources(DISPSINK_CRYPTO_OS_SOURCES userland/base/libcrypto/sources.mk LIBCRYPTO_POSIX_SOURCES)
mikuterm_read_sources(DISPSINK_SSL_SOURCES userland/base/libssl/sources.mk LIBSSL_SOURCES)
mikuterm_read_sources(DISPSINK_RDP_SOURCES userland/desktop/librdp/sources.mk LIBRDP_SOURCES)
mikuterm_read_sources(DISPSINK_MEDIA_ALL_SOURCES userland/desktop/libmedia/sources.mk LIBMEDIA_SOURCES)
set(DISPSINK_H264SW_SOURCES "")
# The software H.264 decoder core. Not libmedia's back end, its pictures on the GPU
# (h264sw-backend.c, h264sw-gpu*.c: they use the zedBSD kernel's interfaces), or the encoder.
foreach(src IN LISTS DISPSINK_MEDIA_ALL_SOURCES)
	if(src MATCHES "/(h264sw-|vcodec-bitreader|vcodec-nal|vcodec-cabac|bits\\.c)" AND NOT src MATCHES "/(h264sw-backend|h264sw-enc|h264sw-gpu|h264sw-gpu-vulkan)\\.c$")
		list(APPEND DISPSINK_H264SW_SOURCES ${src})
	endif()
endforeach()
list(APPEND DISPSINK_H264SW_SOURCES ${DISPSINK_ROOT}/userland/desktop/libmedia/media-os-posix.c)

# libkeiland: the files every system shares with the POSIX platform layer, and the Android layer.
set(DISPSINK_KEILAND_COMMON ${KEILAND_COMMON_SOURCES} ${KEILAND_POSIX_SOURCES})
list(TRANSFORM DISPSINK_KEILAND_COMMON PREPEND ${DISPSINK_ROOT}/)
set(DISPSINK_KEILAND_ANDROID ${KEILAND_ANDROID_SOURCES})
list(TRANSFORM DISPSINK_KEILAND_ANDROID PREPEND ${DISPSINK_ROOT}/)

# The compat headers (<zlib/zlib.h> and the others), copied from zedBSD's C library side so
# that the rest of that side is not on the include path.
set(DISPSINK_INCLUDE ${CMAKE_CURRENT_BINARY_DIR}/include)
file(GLOB_RECURSE DISPSINK_COMPAT_HEADERS CONFIGURE_DEPENDS RELATIVE ${DISPSINK_ROOT}/include/libc
	${DISPSINK_ROOT}/include/libc/crypto/*.h ${DISPSINK_ROOT}/include/libc/ssl/*.h ${DISPSINK_ROOT}/include/libc/png/*.h
	${DISPSINK_ROOT}/include/libc/zlib/*.h ${DISPSINK_ROOT}/include/libc/webp/*.h
	${DISPSINK_ROOT}/include/libc/jpeglib.h ${DISPSINK_ROOT}/include/libc/gif_lib.h)
foreach(header IN LISTS DISPSINK_COMPAT_HEADERS)
	configure_file(${DISPSINK_ROOT}/include/libc/${header} ${DISPSINK_INCLUDE}/${header} COPYONLY)
endforeach()

#
# The flags every C file of the build is compiled with: GNU's and POSIX's interfaces, the tree's
# paths from its top, the copied compat headers; C11 with GNU's extensions.
#
add_library(displaysink_flags INTERFACE)
target_include_directories(displaysink_flags INTERFACE
	${DISPSINK_ROOT}
	${DISPSINK_ROOT}/apps/keiland/include
	${DISPSINK_INCLUDE})
target_compile_definitions(displaysink_flags INTERFACE _GNU_SOURCE)
target_compile_options(displaysink_flags INTERFACE
	$<$<COMPILE_LANGUAGE:C>:-std=gnu11 -Wall -Wextra -Werror -fvisibility=hidden>)

# The libraries, each a static library of the tree's files.
add_library(ds_z STATIC ${DISPSINK_Z_SOURCES})
add_library(ds_png STATIC ${DISPSINK_PNG_SOURCES})
add_library(ds_truetype STATIC ${DISPSINK_TRUETYPE_SOURCES})
add_library(ds_crypto STATIC ${DISPSINK_CRYPTO_SOURCES} ${DISPSINK_CRYPTO_OS_SOURCES})
add_library(ds_ssl STATIC ${DISPSINK_SSL_SOURCES})
add_library(ds_rdp STATIC ${DISPSINK_RDP_SOURCES})
add_library(ds_h264sw STATIC ${DISPSINK_H264SW_SOURCES})
add_library(keiland_common STATIC ${DISPSINK_KEILAND_COMMON})
add_library(keiland_android STATIC ${DISPSINK_KEILAND_ANDROID})
foreach(library ds_z ds_png ds_truetype ds_crypto ds_ssl ds_rdp ds_h264sw keiland_common keiland_android)
	target_link_libraries(${library} PRIVATE displaysink_flags)
endforeach()
target_include_directories(ds_h264sw PRIVATE ${DISPSINK_ROOT}/userland/desktop/libmedia)
target_include_directories(keiland_android PRIVATE ${DISPSINK_ROOT}/apps/libkeiland/android)
target_link_libraries(ds_png PUBLIC ds_z)
target_link_libraries(ds_ssl PUBLIC ds_crypto)
target_link_libraries(keiland_common PUBLIC ds_truetype ds_png)
target_link_libraries(keiland_android PUBLIC keiland_common)

# The app's own files, in jni/.  The list names the files that exist; a new file is added to it.
set(DISPSINK_JNI_DIR ${DISPSINK_ROOT}/apps/displaysink-tv/android/jni)
set(DISPSINK_JNI_SOURCES
	${DISPSINK_JNI_DIR}/entry.c
	${DISPSINK_JNI_DIR}/glue.c
	${DISPSINK_JNI_DIR}/bridge-jni.c
	${DISPSINK_JNI_DIR}/screen.c
	${DISPSINK_JNI_DIR}/session.c
	${DISPSINK_JNI_DIR}/keys.c
	${DISPSINK_JNI_DIR}/displaysink.c)

add_library(displaysink SHARED ${DISPSINK_JNI_SOURCES}
	${MIKUTERM_COMMON_DIR}/netdisp-proto.c
	${MIKUTERM_COMMON_DIR}/netdisp-sink.c
	${MIKUTERM_COMMON_DIR}/rdp-hosts.c
	${MIKUTERM_COMMON_DIR}/rdp-tab.c
	${MIKUTERM_COMMON_DIR}/rdp-thread.c
	${MIKUTERM_COMMON_DIR}/rdp-h264sw.c
	${DISPSINK_ROOT}/userland/desktop/librdp/rdp-tls.c
	${DISPSINK_ROOT}/apps/terminal/android/native/rdp-mediacodec.c)
target_include_directories(displaysink PRIVATE
	${DISPSINK_ROOT}
	${DISPSINK_ROOT}/apps/keiland/include
	${DISPSINK_ROOT}/apps/libkeiland/android
	${MIKUTERM_COMMON_DIR}
	${DISPSINK_ROOT}/userland/desktop/libmedia
	${DISPSINK_INCLUDE})
target_compile_definitions(displaysink PRIVATE
	_GNU_SOURCE
	DISPSINK_VERSION="${DISPSINK_VERSION}")
target_compile_options(displaysink PRIVATE -std=gnu11 -Wall -Wextra -Werror -fvisibility=hidden)
target_link_libraries(displaysink PRIVATE ds_rdp ds_ssl ds_h264sw keiland_android)

# The system's native-activity loader looks the entry point up in the library, and the runtime
# looks JNI_OnLoad up, so both stay in the library's symbols even though nothing in the library
# calls them.  Pages are 16 KB aligned for devices with 16 KB pages.
target_link_libraries(displaysink PRIVATE android log mediandk)
target_link_options(displaysink PRIVATE
	-Wl,-u,ANativeActivity_onCreate
	-Wl,-u,JNI_OnLoad
	-Wl,-z,max-page-size=16384
	-Wl,--gc-sections)
