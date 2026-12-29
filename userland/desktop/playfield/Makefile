# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# playfield: standalone Playfield Engine runner.

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

PLAYFIELD_DIR := userland/desktop/playfield/playfield
PLAYFIELD_SOURCES := \
	$(PLAYFIELD_DIR)/src/app.c \
	$(PLAYFIELD_DIR)/src/library.c

$(eval $(call USERLAND_PACKAGE,playfield,playfield,*,n,desktop,$(PLAYFIELD_SOURCES),y,desktop,desktop/playfield,desktop/playfield/libplayfield desktop/libstrato,0755,program,,,usr/bin))

STANDALONE_CFLAGS_playfield += \
	-I"$(REPO_ROOT)/$(PLAYFIELD_DIR)/include" \
	-I"$(REPO_ROOT)/userland/desktop/libstrato/strato/include" \
	-I"$(REPO_ROOT)/userland/base/noct/noct/include"
