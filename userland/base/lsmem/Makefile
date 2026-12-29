# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSMEM_SOURCES := \
	userland/base/lsmem/main.c \
	userland/base/common/fdt-read.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lsmem,lsmem,*,y,basic,$(LSMEM_SOURCES),y,base,,,,,,,usr/bin))
