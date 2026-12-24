# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

KEILAND_PREVIEW_SOURCES := \
	userland/desktop/preview/main.c \
	userland/desktop/preview/make.c \
	userland/desktop/preview/decode.c \
	userland/desktop/preview/scale.c \
	userland/desktop/preview/fonts.c \
	userland/desktop/preview/zedbsd/confine.c \
	userland/desktop/picture/picture.c \
	userland/desktop/preview/info.c \
	userland/desktop/photos/exif.c \
	$(wildcard $(REPO_ROOT)/userland/desktop/libpdf/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libtruetype/*.c) \
	$(wildcard $(REPO_ROOT)/userland/base/libz/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libpng/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libjpeg/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libjpeg/parts/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libgif/*.c)

# libjpeg's and libtruetype's sources are compiled into the program, so their licenses and notices come with it.
KEILAND_PREVIEW_DATA := \
	/usr/share/licenses/libjpeg/README.ijg=userland/desktop/libjpeg/README.ijg \
	/usr/share/licenses/libjpeg/LICENSE.md=userland/desktop/libjpeg/LICENSE.md \
	/usr/share/licenses/libjpeg/NOTICE=userland/desktop/libjpeg/NOTICE \
	/usr/share/licenses/libtruetype/FTL.TXT=userland/desktop/libtruetype/FTL.TXT \
	/usr/share/licenses/libtruetype/NOTICE=userland/desktop/libtruetype/FreeType-NOTICE

$(eval $(call USERLAND_PACKAGE,keiland-preview,keiland-preview - Preview maker,x86_64,n,static,$(KEILAND_PREVIEW_SOURCES),y,desktop,desktop/preview,,0755,program,$(KEILAND_PREVIEW_DATA),,usr/libexec))
