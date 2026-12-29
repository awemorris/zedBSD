# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

OBJCOPY_SOURCES := \
	userland/base/objcopy/main.c \
	userland/base/objcopy/binary.c \
	userland/base/objcopy/rewrite.c \
	userland/base/objcopy/pe.c \
	userland/base/objcopy/elf32.c \
	userland/base/common/elf_file.c \
	userland/base/common/elf_strip.c \
	userland/base/common/elf_symbols.c

$(eval $(call USERLAND_PACKAGE,objcopy,objcopy,*,y,basic,$(OBJCOPY_SOURCES),y,base,,,,,,,usr/bin))
