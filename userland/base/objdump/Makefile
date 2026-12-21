# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

OBJDUMP_SOURCES := \
	userland/base/objdump/main.c \
	userland/base/objdump/dis.c \
	userland/base/objdump/dis-none.c \
	userland/base/objdump/dis-x86_64.c \
	userland/base/objdump/dis-x86_64-tables.c \
	userland/base/objdump/dis-arm64.c \
	userland/base/objdump/dis-arm64-tables.c \
	userland/base/objdump/dis-riscv64.c \
	userland/base/objdump/dis-riscv64-tables.c \
	userland/base/readelf/names.c \
	userland/base/common/elf_file.c

$(eval $(call USERLAND_PACKAGE,objdump,objdump,*,y,basic,$(OBJDUMP_SOURCES),y,base,,,,,,,usr/bin))
