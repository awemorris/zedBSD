# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

MORE_SOURCES := \
	userland/base/more/main.c \
	userland/base/more/more-options.c \
	userland/base/more/more-file.c \
	userland/base/more/more-screen.c \
	userland/base/more/more-command.c \
	userland/base/more/more-search.c \
	userland/base/more/more-examine.c

$(eval $(call USERLAND_PACKAGE,more,more,*,y,basic,$(MORE_SOURCES),y,base,,,,,,,usr/bin))
