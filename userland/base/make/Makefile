# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Installed as /bin/make.
ZEDBSD_MAKE_SOURCES := userland/base/make/main.c userland/base/make/read.c \
	userland/base/make/variable.c userland/base/make/expand.c \
	userland/base/make/function.c userland/base/make/rule.c \
	userland/base/make/update.c userland/base/make/job.c \
	userland/base/make/util.c userland/base/make/dircache.c
$(eval $(call USERLAND_PACKAGE,make,make,*,y,basic,$(ZEDBSD_MAKE_SOURCES),y,base,,,,,,,usr/bin))
