# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSOF_SOURCES := \
	userland/base/lsof/main.c \
	userland/base/common/procfile.c

$(eval $(call USERLAND_PACKAGE,lsof,lsof,*,y,basic,$(LSOF_SOURCES),y,base,,,,,,,usr/bin))
