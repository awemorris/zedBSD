# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# CMakeLists.txt of this directory runs this file to get the lists of sources
# and headers; it builds nothing.  From the repository root:
#
#   make -rR --no-print-directory -f apps/browser/linux/lists.mk
#
# GNU make reads the lists, so that their conditions and appends mean here what
# they mean to the Makefile's build.  Every list is printed as a line NAME=paths,
# and the last one, MAKEFILE_LIST, names the files read.

.DEFAULT_GOAL := lists

# What rules.mk reads; no rule that would write there is run.
KEILAND_LINUX_BUILD := .lists
KEILAND_PREFIX := /
KEILAND_LINUX_OPT :=

# The rules the Linux Makefiles of the libraries are written with.
include apps/keiland/linux/rules.mk

# The libraries and the program that have a Linux Makefile or a list of their own.
include userland/base/libz/Makefile.linux
include userland/desktop/libpng/Makefile.linux
include userland/desktop/libjpeg/Makefile.linux
include userland/desktop/libgif/Makefile.linux
include userland/desktop/libwayland/Makefile.linux
include userland/desktop/libtruetype/Makefile.linux
include apps/keiland/linux/compat/Makefile.linux
include userland/desktop/libpdf/Makefile.linux
include userland/desktop/pdfhelper/Makefile.linux
include apps/libvulkan/Makefile.linux
include userland/desktop/libegl/Makefile.linux
include userland/desktop/libglesv2/Makefile.linux
include apps/libkeiland/linux/linux.mk

# The lists of the browser's engine and of the program.
include userland/desktop/libbrowser/sources.mk
include userland/desktop/libmedia/sources.mk
include userland/desktop/libwebp/sources.mk
include userland/desktop/libwoff/sources.mk
include userland/desktop/libbrotli/sources.mk
include userland/base/libzstd/sources.mk
include userland/base/libcrypto/sources.mk
include userland/base/libssl/sources.mk
include userland/desktop/browser/sources.mk

# The lists CMakeLists.txt asks for.
NAMES := \
	LIBZ_SOURCES \
	LIBPNG_SOURCES \
	LIBJPEG_SOURCES \
	LIBGIF_SOURCES \
	KEILAND_LINUX_WAYLAND_SOURCES \
	LIBTRUETYPE_SOURCES \
	KEILAND_LINUX_LIBPDF_SOURCES \
	KEILAND_LINUX_DIGEST_SOURCES \
	KEILAND_LINUX_PDF_HELPER_SOURCES \
	LIBVULKAN_COMPAT_SOURCES \
	LIBEGL_LINUX_SOURCES \
	LIBGLESV2_LINUX_SOURCES \
	LIBKEILAND_LINUX_SOURCES \
	LIBBROWSER_SOURCES \
	LIBBROWSER_WEBGL_SOURCES \
	LIBMEDIA_SOURCES \
	LIBWEBP_SOURCES \
	LIBWOFF_SOURCES \
	LIBBROTLI_SOURCES \
	LIBZSTD_SOURCES \
	LIBCRYPTO_SOURCES \
	LIBCRYPTO_POSIX_SOURCES \
	LIBSSL_SOURCES \
	KEILAND_BROWSER_SOURCES \
	KEILAND_LINUX_HEADERS \
	LIBEGL_LINUX_HEADERS

.PHONY: lists
lists:
	@:$(foreach name,$(NAMES) MAKEFILE_LIST,$(info $(name)=$(strip $($(name)))))
