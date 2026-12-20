# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

READELF_SOURCES := \
	userland/base/readelf/main.c \
	userland/base/readelf/names.c \
	userland/base/common/elf_file.c

$(eval $(call USERLAND_PACKAGE,readelf,readelf,*,y,basic,$(READELF_SOURCES),y,base,,,,,,,usr/bin))
