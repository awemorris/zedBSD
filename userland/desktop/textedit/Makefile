# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

TEXTEDIT_SOURCES := \
	userland/desktop/textedit/main.c \
	userland/desktop/textedit/queue.c \
	userland/desktop/textedit/menu.c \
	userland/desktop/textedit/glass.c \
	userland/desktop/textedit/app.c \
	userland/desktop/textedit/edit.c \
	userland/desktop/textedit/draw.c \
	userland/desktop/textedit/buffer.c \
	userland/desktop/textedit/undo.c \
	userland/desktop/textedit/file.c \
	userland/desktop/textedit/layout.c \
	userland/desktop/textedit/find.c \
	userland/desktop/textedit/canvas.c \
	userland/desktop/textedit/text.c \
	userland/desktop/textedit/encoding.c \
	userland/desktop/libbrowser/base/encoding.c \
	userland/desktop/libbrowser/base/encoding-table.c \
	userland/desktop/libbrowser/base/buffer.c \
	userland/desktop/libbrowser/base/utf.c \
	userland/desktop/picture/color-glyph.c \
	userland/desktop/drop-path/drop-path.c

# The notice of the tables the text encodings carry (libbrowser/base/encoding-table.c, the WHATWG Encoding Standard's).
TEXTEDIT_IMAGE_DATA := \
	/usr/share/licenses/textedit/WHATWG-encoding=userland/base/licenses/browser/WHATWG-encoding \
	/usr/share/licenses/textedit/+LICENSE=userland/base/licenses/textedit/+LICENSE

$(eval $(call USERLAND_PACKAGE,textedit,textedit - Text Editor,x86_64,y,basic,$(TEXTEDIT_SOURCES),y,desktop,desktop/textedit,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype desktop/libpng base/libz,0755,program,$(TEXTEDIT_IMAGE_DATA),,usr/bin))

# The encodings' headers are the browser engine's, named from its folder.
STANDALONE_CFLAGS_textedit += -I"$(REPO_ROOT)/userland/desktop/libbrowser"
