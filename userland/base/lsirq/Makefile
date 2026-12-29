# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSIRQ_SOURCES := \
	userland/base/lsirq/main.c \
	userland/base/lsirq/group.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lsirq,lsirq,*,y,basic,$(LSIRQ_SOURCES),y,base,,,,,,,usr/bin))
