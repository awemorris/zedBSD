# zedBSD userland package: ime-dict-skk, the dictionaries of the input method's SKK engine.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# REmacs's two SKK dictionaries, copies of the ones in userland/base/emacs/dict/, kept apart from them and from the
# Japanese engine's dictionary.  They go into the image as /usr/share/keiland/ime/skk/SKK-JISYO.X (the fuller) and
# SKK-JISYO.remacs (the compact one), which the SKK engine looks in after the user's dictionary, in that order.
#
# License: Awe Morris holds the copyright; REmacs and its dictionaries are under zlib, covered by the project's own
# license file.  No entry is copied from SKK-JISYO.L (the files' headers say so).
ZEDBSD_IME_DICT_SKK_MAKEFILE := $(lastword $(MAKEFILE_LIST))
ZEDBSD_IME_DICT_SKK_DIR := $(patsubst %/,%,$(dir $(ZEDBSD_IME_DICT_SKK_MAKEFILE)))
include $(ZEDBSD_IME_DICT_SKK_DIR)/../../package.mk

ZEDBSD_IME_DICT_SKK := $(ZEDBSD_IME_DICT_SKK_DIR)/SKK-JISYO.X $(ZEDBSD_IME_DICT_SKK_DIR)/SKK-JISYO.remacs

.PHONY: ime-dict-skk
ime-dict-skk: $(ZEDBSD_IME_DICT_SKK)
	@:

# ---------------------------------------------------------------- packaging

# The input method (keiland-ime) requires it, so every image with the input method has it.
$(eval $(call USERLAND_PACKAGE,ime-dict-skk,ime-dict-skk - Dictionaries of the SKK input method,*,n,package,,y,\
	desktop,desktop/ime/skk-dict,,0644,package,\
	/usr/share/keiland/ime/skk/SKK-JISYO.X=$(abspath $(ZEDBSD_IME_DICT_SKK_DIR)/SKK-JISYO.X) \
	/usr/share/keiland/ime/skk/SKK-JISYO.remacs=$(abspath $(ZEDBSD_IME_DICT_SKK_DIR)/SKK-JISYO.remacs)))
