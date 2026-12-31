# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSLOCKS_SOURCES := \
	userland/base/lslocks/main.c \
	userland/base/common/procfile.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lslocks,lslocks,*,y,basic,$(LSLOCKS_SOURCES),y,base,,,,,,,usr/bin))
