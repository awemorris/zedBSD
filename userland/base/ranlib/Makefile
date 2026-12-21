# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

RANLIB_SOURCES := \
	userland/base/ranlib/main.c \
	userland/base/common/archive.c \
	userland/base/common/archive_index.c \
	userland/base/common/elf_symbols.c

$(eval $(call USERLAND_PACKAGE,ranlib,ranlib,*,y,basic,$(RANLIB_SOURCES),y,base,,,,,,,usr/bin))
