# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSBLK_SOURCES := \
	userland/base/lsblk/main.c \
	userland/base/lsblk/collect.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lsblk,lsblk,*,y,basic,$(LSBLK_SOURCES),y,base,,,,,,,usr/bin))
