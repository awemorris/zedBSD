# zedBSD userland package: ime-dict-ja, the Japanese dictionaries of the input method.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# One SKK dictionary goes into the image as /usr/share/keiland/ime/ja/SKK-JISYO.ja.  The file has two parts, which
# merge.sh joined:
#
#   the supplement  written for zedBSD, looked in first for the everyday words REmacs's dictionary lacks; the input
#                   method weighs its words above the other part's;
#   the system part REmacs's dictionary, from the line ";; ==== part: system ====" on, its header kept as published.
#
# License: Awe Morris holds the copyright of both, and both are under zlib.  They are covered by the project's own
# license file, and no license file of their own is installed.
#
# The table of words, ja.model, goes beside it.  With it the input method weighs whole sentences instead of taking
# the first word of each reading.  It is the finished table in the binary form ja-model.py describes: words, their
# readings and costs, and costs of words side by side, counted from Japanese text.  It holds no text of its own.  The
# build installs it as it is; `ja-model.py --check` tells whether the file is whole.  It is under the project's
# license.
ZEDBSD_IME_DICT_MAKEFILE := $(lastword $(MAKEFILE_LIST))
ZEDBSD_IME_DICT_DIR := $(patsubst %/,%,$(dir $(ZEDBSD_IME_DICT_MAKEFILE)))
include $(ZEDBSD_IME_DICT_DIR)/../../package.mk

ZEDBSD_IME_DICT_JA := $(abspath $(ZEDBSD_IME_DICT_DIR)/SKK-JISYO.ja)
ZEDBSD_IME_MODEL_JA := $(abspath $(ZEDBSD_IME_DICT_DIR)/ja.model)

.PHONY: ime-dict-ja
ime-dict-ja: $(ZEDBSD_IME_DICT_JA) $(ZEDBSD_IME_MODEL_JA)
	@:

# ---------------------------------------------------------------- packaging

# Not chosen by default until the input method itself is a package,
# which then requires this one.
$(eval $(call USERLAND_PACKAGE,ime-dict-ja,ime-dict-ja - Japanese dictionaries of the input method,*,n,package,,y,\
	desktop,desktop/ime/dict,,0644,package,\
	/usr/share/keiland/ime/ja/SKK-JISYO.ja=$(ZEDBSD_IME_DICT_JA) \
	/usr/share/keiland/ime/ja/ja.model=$(ZEDBSD_IME_MODEL_JA)))
