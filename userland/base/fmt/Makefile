# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

FMT_SOURCES := \
	userland/base/fmt/main.c \
	userland/base/common/multibyte.c

$(eval $(call USERLAND_PACKAGE,fmt,fmt,*,y,basic,$(FMT_SOURCES),y,base,,,,,,,usr/bin))
