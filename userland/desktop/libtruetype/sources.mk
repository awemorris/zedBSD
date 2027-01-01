# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The source list of libtruetype, read by its Makefile, Makefile.linux, Makefile.freebsd and apps/browser/win32/Makefile.

LIBTRUETYPE_SOURCES := userland/desktop/libtruetype/face.c \
	userland/desktop/libtruetype/cmap.c userland/desktop/libtruetype/outline.c \
	userland/desktop/libtruetype/render.c userland/desktop/libtruetype/glyph.c \
	userland/desktop/libtruetype/design.c \
	userland/desktop/libtruetype/contour.c userland/desktop/libtruetype/color.c \
	userland/desktop/libtruetype/companion.c userland/desktop/libtruetype/cff.c \
	userland/desktop/libtruetype/script.c userland/desktop/libtruetype/indic.c \
	userland/desktop/libtruetype/variation.c userland/desktop/libtruetype/bidi.c \
	userland/desktop/libtruetype/arabic.c
