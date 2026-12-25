# zedBSD userland package: noto-color-emoji (Google's Noto Color Emoji, the colour emoji font).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# The font the desktop's text falls back to for emoji, drawn in
# colour (libtruetype's truetype_color_glyph reads its CBDT bitmaps, and
# userland/desktop/picture/color-glyph.c decodes and scales them).  The CBDT
# build is used (PNG images at 109 pixels per em, about 10 MB) rather than
# the COLRv1 one (vector paints, about 5 MB), whose gradients, transforms
# and compositing would need far more code in libtruetype.
#
# The font is the release's file as published (NotoColorEmoji-2.047.ttf, beside
# this Makefile); nothing converts it.  It is under the SIL Open Font License
# 1.1, whose text (the release's fonts/LICENSE) is LICENSE.txt beside it.  It is
# installed as /usr/share/fonts/keiland-emoji.ttf, the path libkeiland's text
# and the compositor open.
#
# Origin: Noto Emoji v2.047 (Unicode 16.0), fonts/NotoColorEmoji.ttf,
#   https://github.com/googlefonts/noto-emoji/raw/v2.047/fonts/NotoColorEmoji.ttf
#   size 10643852, SHA-256 39ee3c587e10e89669b9ff32703261d10d5f9c4dd5ad147b6b5a1c5200591817
#
# To update: take fonts/NotoColorEmoji.ttf of a newer tag of
# https://github.com/googlefonts/noto-emoji, replace the file here, record its
# size and SHA-256 above, and check its license file is still OFL-1.1.
NOTO_COLOR_EMOJI_MAKEFILE := $(lastword $(MAKEFILE_LIST))
NOTO_COLOR_EMOJI_DIR := $(patsubst %/,%,$(dir $(NOTO_COLOR_EMOJI_MAKEFILE)))
include $(NOTO_COLOR_EMOJI_DIR)/../../../base/package.mk

NOTO_COLOR_EMOJI_FONT := $(abspath $(NOTO_COLOR_EMOJI_DIR)/NotoColorEmoji-2.047.ttf)
NOTO_COLOR_EMOJI_LICENSE := $(abspath $(NOTO_COLOR_EMOJI_DIR)/LICENSE.txt)

# Nothing is made: the font is the committed file.
.PHONY: noto-color-emoji
noto-color-emoji:
	@:

# ---------------------------------------------------------------- packaging

$(eval $(call USERLAND_PACKAGE,noto-color-emoji,Colour emoji font,*,n,package,,y,\
	desktop,desktop/fonts/noto-color-emoji,,0644,custom,\
	/usr/share/fonts/keiland-emoji.ttf=$(NOTO_COLOR_EMOJI_FONT) \
	/usr/share/licenses/noto-color-emoji/OFL-1.1.txt=$(NOTO_COLOR_EMOJI_LICENSE) \
	/usr/share/licenses/noto-color-emoji/+LICENSE=userland/base/licenses/noto-color-emoji/+LICENSE))
