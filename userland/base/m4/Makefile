# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk


ZEDBSD_M4_SOURCES := userland/base/m4/main.c userland/base/m4/engine.c
$(eval $(call USERLAND_PACKAGE,m4,m4,*,y,basic,$(ZEDBSD_M4_SOURCES),y,base,,,,,,,usr/bin))
