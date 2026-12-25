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

$(eval $(call USERLAND_PACKAGE,keiland-pdf,keiland-pdf - PDF helper,x86_64,n,static,$(KEILAND_PDF_SOURCES),y,desktop,desktop/pdfhelper,,0755,program,,,usr/libexec))
