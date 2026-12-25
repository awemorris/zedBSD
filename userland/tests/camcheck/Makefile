include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Judges the frames of /dev/camN against the test pattern a PC shows through an HDMI capture device.
# The MJPEG frames are decoded by libjpeg's sources built into the program, since a basic
# test program links with the C library alone.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
CAMCHECK_SOURCES := userland/tests/camcheck/main.c userland/tests/camcheck/analyze.c \
	userland/tests/camcommon/camcommon.c \
	userland/desktop/libjpeg/error.c userland/desktop/libjpeg/memory.c \
	userland/desktop/libjpeg/source.c userland/desktop/libjpeg/marker.c \
	userland/desktop/libjpeg/huffman.c userland/desktop/libjpeg/decompress.c \
	userland/desktop/libjpeg/parts/block_transform.c userland/desktop/libjpeg/parts/band_scan.c \
	userland/desktop/libjpeg/parts/chroma_expand.c userland/desktop/libjpeg/parts/color_convert.c \
	userland/desktop/libjpeg/parts/notice.c userland/desktop/libjpeg/parts/stream_rules.c \
	userland/desktop/libjpeg/parts/code_table.c userland/desktop/libjpeg/parts/entropy_scan.c \
	userland/desktop/libjpeg/parts/error_manager.c userland/desktop/libjpeg/parts/byte_source.c

$(eval $(call USERLAND_PACKAGE,camcheck,camera pattern check,*,n,basic,$(CAMCHECK_SOURCES),y,tests,tests/camcheck,,0755,program,,,bin))
