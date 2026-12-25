# zedBSD userland package: unifont (GNU Unifont, the bitmap-style TrueType font).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# GNU Unifont 15.0.06 (Japanese JIS glyph variant, unifont_jp-15.0.06.ttf):
# the last upstream release providing prebuilt TrueType (glyf) outlines,
# which libtruetype rasterizes crisply at 16px and integer multiples.
# Dual-licensed under SIL OFL 1.1 and GNU GPLv2+ with the GNU Font
# Embedding Exception; redistributed here under SIL OFL 1.1, whose text
# is LICENSE.txt beside this Makefile.
#
# The font is the release's file as published (unifont_jp-15.0.06.ttf, beside
# this Makefile).  Installed as /usr/share/fonts/unifont.ttf for the X11
# server's fixed core fonts.
#
# Origin: https://ftp.gnu.org/gnu/unifont/unifont-15.0.06/unifont_jp-15.0.06.ttf
#   size 12366012, SHA-256 7a5697ebb9d1451896371d294cc14a42b8f3c5158ce481acc81c2af6307ba160
UNIFONT_MAKEFILE := $(lastword $(MAKEFILE_LIST))
UNIFONT_DIR := $(patsubst %/,%,$(dir $(UNIFONT_MAKEFILE)))
include $(UNIFONT_DIR)/../../../base/package.mk

UNIFONT_FONT := $(abspath $(UNIFONT_DIR)/unifont_jp-15.0.06.ttf)
UNIFONT_LICENSE := $(abspath $(UNIFONT_DIR)/LICENSE.txt)

# Nothing is made: the font is the committed file.
.PHONY: unifont
unifont:
	@:

# ---------------------------------------------------------------- packaging

$(eval $(call USERLAND_PACKAGE,unifont,GNU Unifont core font,*,n,package,,y,\
	desktop,desktop/fonts/unifont,,0644,custom,\
	/usr/share/fonts/unifont.ttf=$(UNIFONT_FONT) \
	/usr/share/licenses/unifont/OFL-1.1.txt=$(UNIFONT_LICENSE) \
	/usr/share/licenses/unifont/+LICENSE=userland/base/licenses/unifont/+LICENSE))
