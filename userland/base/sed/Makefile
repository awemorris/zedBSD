# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ZEDBSD_SED_SOURCES := userland/base/sed/main.c userland/base/sed/compile.c \
	userland/base/sed/execute.c userland/base/common/multibyte.c
$(eval $(call USERLAND_PACKAGE,sed,sed,*,y,basic,$(ZEDBSD_SED_SOURCES),y,base,,))
