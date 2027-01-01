# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

PDFVIEWER_SOURCES := \
	userland/desktop/pdfviewer/main.c \
	userland/desktop/pdfviewer/menu.c \
	userland/desktop/pdfviewer/titlebar.c \
	userland/desktop/pdfviewer/bar.c \
	userland/desktop/pdfviewer/view.c \
	userland/desktop/pdfviewer/find.c \
	userland/desktop/pdfviewer/draw.c \
	userland/desktop/pdfviewer/document.c \
	userland/desktop/pdfviewer/canvas.c \
	userland/desktop/pdfviewer/contents.c \
	userland/desktop/pdfviewer/touch.c \
	userland/desktop/pdfviewer/touch-sidebar.c \
	userland/desktop/pdfviewer/helper-child.c \
	userland/desktop/pdfviewer/talk.c \
	userland/desktop/pdfviewer/reader.c \
	userland/desktop/pdfviewer/worker.c \
	userland/desktop/pdfhelper/protocol.c \
	userland/desktop/libbrowser/base/os-child-posix.c \
	userland/desktop/picture/png-write.c \
	userland/desktop/drop-path/drop-path.c

$(eval $(call USERLAND_PACKAGE,pdfviewer,pdfviewer - PDF Viewer,x86_64,y,basic,$(PDFVIEWER_SOURCES),y,desktop,desktop/pdfviewer,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype base/libz,0755,program,,,usr/bin))

# The helper's child process is started through the browser engine's layer, named from its folder.
STANDALONE_CFLAGS_pdfviewer += -I"$(REPO_ROOT)/userland/desktop/libbrowser"
