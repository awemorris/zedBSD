# zedBSD userland package: hand-hershey, the handwriting templates made from the Hershey fonts.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
#
# The handwriting face's recognizer (userland/desktop/wayland/hand-cloud.c) compares what was written with a
# template of each character: the simplex Roman letters, digits and signs, and the hiragana and katakana of
# Dr. A. V. Hershey's fonts.  The data is the
# Usenet distribution (comp.sources.unix volume 4, "hershey", parts 2 to 5: hersh.oc1-4 and hersh.or1-4), kept here as
# the originals (hershey-1986-part2.Z to part5.Z, compress(1) files); convert.py takes the font files out of the shell archives as text (it never runs them) and
# writes the glyphs hershey-unicode.txt names as /usr/share/keiland/hand/hershey.txt.  Its terms ask that the
# acknowledgements go with the data: NOTICE, installed as /usr/share/licenses/hand-hershey/NOTICE.
#
# Origin: https://ftp.isc.org/pub/usenet/comp.sources.unix/volume4/hershey/part2.Z to part5.Z
#   part2.Z  size 32469, SHA-256 0e227df0675d577f865ff383752c69c4484a80223d3bf98b0c8bb9947761e723
#   part3.Z  size 33478, SHA-256 feb8c2fb565e94dfe615ae0c83c87004b569200490a8b20a1c92ec6cf5029a0e
#   part4.Z  size 31423, SHA-256 8e58672b6e3c81378b8742e28ca6c0f269163c0fc79ad65f5a85eb75798a426a
#   part5.Z  size 31260, SHA-256 ecfe957bf8969f33d0b8e883cd0845e10615853d68c9cf382df9847901f6d8ce
#
# To update: there is no newer data; a change of the glyphs taken is hershey-unicode.txt's.
HAND_HERSHEY_MAKEFILE := $(lastword $(MAKEFILE_LIST))
HAND_HERSHEY_DIR := $(patsubst %/,%,$(dir $(HAND_HERSHEY_MAKEFILE)))
include $(HAND_HERSHEY_DIR)/../../../base/package.mk

PYTHON ?= python3

# The four parts of the Usenet distribution, as compress(1) files.
HAND_HERSHEY_PARTS := part2 part3 part4 part5
HAND_HERSHEY_WORK := $(STANDALONE_BUILD_DIR)/packages/hand-hershey
HAND_HERSHEY_TEMPLATES := $(HAND_HERSHEY_WORK)/hershey.txt
HAND_HERSHEY_NOTICE := $(abspath $(HAND_HERSHEY_DIR)/NOTICE)

# The parts uncompressed (as text, never run), then the templates.
$(HAND_HERSHEY_TEMPLATES): $(foreach part,$(HAND_HERSHEY_PARTS),$(HAND_HERSHEY_DIR)/hershey-1986-$(part).Z) \
	$(HAND_HERSHEY_DIR)/convert.py $(HAND_HERSHEY_DIR)/hershey-unicode.txt
	@mkdir -p '$(HAND_HERSHEY_WORK)'
	$(foreach part,$(HAND_HERSHEY_PARTS),gzip -dc < '$(HAND_HERSHEY_DIR)/hershey-1986-$(part).Z' > '$(HAND_HERSHEY_WORK)/$(part).txt' &&) true
	$(PYTHON) -I '$(HAND_HERSHEY_DIR)/convert.py' '$(HAND_HERSHEY_DIR)/hershey-unicode.txt' '$@.tmp' \
		$(foreach part,$(HAND_HERSHEY_PARTS),'$(HAND_HERSHEY_WORK)/$(part).txt')
	mv -f '$@.tmp' '$@'

.PHONY: hand-hershey
hand-hershey: $(HAND_HERSHEY_TEMPLATES)
	@:

# ---------------------------------------------------------------- packaging

$(eval $(call USERLAND_PACKAGE,hand-hershey,Handwriting templates,*,n,package,,y,\
	desktop,desktop/fonts/hand-hershey,,0644,package,\
	/usr/share/keiland/hand/hershey.txt=$(HAND_HERSHEY_TEMPLATES) \
	/usr/share/licenses/hand-hershey/NOTICE=$(HAND_HERSHEY_NOTICE)))
