# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ZEDBSD_VI_SOURCES := userland/base/vi/main.c userland/base/vi/command.c \
	userland/base/vi/ex.c userland/base/vi/ex-address.c \
	userland/base/vi/ex-parse.c userland/base/vi/ex-cmd.c \
	userland/base/vi/ex-subst.c userland/base/vi/ex-line.c \
	userland/base/vi/ex-option.c userland/base/vi/ex-init.c userland/base/vi/ex-map.c \
	userland/base/vi/search.c userland/base/vi/motion-text.c userland/base/vi/mark.c userland/base/vi/register.c userland/base/vi/input.c \
	userland/base/vi/screen.c userland/base/vi/terminal.c \
	userland/base/vi/buffer.c userland/base/vi/undo.c \
	userland/base/vi/file.c userland/base/common/terminfo.c

$(eval $(call USERLAND_PACKAGE,vi,vi,*,y,basic,$(ZEDBSD_VI_SOURCES),y,base,base/vi,base/terminfo,,,,,usr/bin))
