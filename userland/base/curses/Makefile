# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

override CFLAGS += -fPIC

# The archive goes to /usr/lib: rootfs.mk copies $(BUILD)/usr/lib to the root.
CURSES_DATA = /usr/lib/libcurses.a=$(STANDALONE_LIB_DIR)/libcurses.a

CURSES_SOURCES := \
	userland/base/curses/curses.c \
	userland/base/curses/termcap.c \
	userland/base/common/terminfo.c

$(eval $(call USERLAND_PACKAGE,curses,libcurses,*,y,\
	library,$(CURSES_SOURCES),y,\
	base,base/curses,base/terminfo,,library,$(CURSES_DATA),\
	include/libc/curses.h))
