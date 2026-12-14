# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

STRIP_SOURCES := \
	userland/base/strip/main.c \
	userland/base/common/archive.c \
	userland/base/common/archive_index.c \
	userland/base/common/elf_strip.c \
	userland/base/common/elf_symbols.c

$(eval $(call USERLAND_PACKAGE,strip,strip,*,y,basic,$(STRIP_SOURCES),y,base,,,,,,,usr/bin))
