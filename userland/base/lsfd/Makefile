# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSFD_SOURCES := \
	userland/base/lsfd/main.c \
	userland/base/common/procfile.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lsfd,lsfd,*,y,basic,$(LSFD_SOURCES),y,base,,,,,,,usr/bin))
