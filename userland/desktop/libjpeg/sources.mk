# The source list of libjpeg, read by its Makefile, Makefile.linux, Makefile.freebsd and apps/browser/win32/Makefile.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
LIBJPEG_SOURCES := userland/desktop/libjpeg/error.c \
	userland/desktop/libjpeg/memory.c \
	userland/desktop/libjpeg/source.c \
	userland/desktop/libjpeg/marker.c \
	userland/desktop/libjpeg/huffman.c \
	userland/desktop/libjpeg/decompress.c \
	userland/desktop/libjpeg/parts/block_transform.c \
	userland/desktop/libjpeg/parts/band_scan.c \
	userland/desktop/libjpeg/parts/chroma_expand.c \
	userland/desktop/libjpeg/parts/color_convert.c \
	userland/desktop/libjpeg/parts/notice.c \
	userland/desktop/libjpeg/parts/stream_rules.c \
	userland/desktop/libjpeg/parts/code_table.c \
	userland/desktop/libjpeg/parts/entropy_scan.c \
	userland/desktop/libjpeg/parts/error_manager.c \
	userland/desktop/libjpeg/parts/byte_source.c
