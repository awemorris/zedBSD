# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

KEILAND_PDF_SOURCES := \
	userland/desktop/pdfhelper/main.c \
	userland/desktop/pdfhelper/serve.c \
	userland/desktop/pdfhelper/protocol.c \
	userland/desktop/pdfhelper/fonts.c \
	userland/desktop/pdfhelper/zedbsd/confine.c \
	$(wildcard $(REPO_ROOT)/userland/desktop/libpdf/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libtruetype/*.c) \
	$(wildcard $(REPO_ROOT)/userland/base/libz/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libjpeg/*.c) \
	$(wildcard $(REPO_ROOT)/userland/desktop/libjpeg/parts/*.c)

# The sandbox opens no file, so libpdf reads no substitute font file; the fonts are in the program.
STANDALONE_PROGRAM_CFLAGS += -DPDF_FONT_FILES=0

# libjpeg's and libtruetype's sources are compiled into the program, so their licenses and notices come with it.
KEILAND_PDF_DATA := \
	/usr/share/licenses/libjpeg/README.ijg=userland/desktop/libjpeg/README.ijg \
	/usr/share/licenses/libjpeg/LICENSE.md=userland/desktop/libjpeg/LICENSE.md \
	/usr/share/licenses/libjpeg/NOTICE=userland/desktop/libjpeg/NOTICE \
	/usr/share/licenses/libtruetype/FTL.TXT=userland/desktop/libtruetype/FTL.TXT \
	/usr/share/licenses/libtruetype/NOTICE=userland/desktop/libtruetype/FreeType-NOTICE

$(eval $(call USERLAND_PACKAGE,keiland-pdf,keiland-pdf - PDF helper,x86_64,n,static,$(KEILAND_PDF_SOURCES),y,desktop,desktop/pdfhelper,,0755,program,$(KEILAND_PDF_DATA),,usr/libexec))
