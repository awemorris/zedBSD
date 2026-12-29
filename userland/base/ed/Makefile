# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ED_SOURCES := \
	userland/base/ed/main.c \
	userland/base/ed/buffer.c \
	userland/base/ed/address.c \
	userland/base/ed/substitute.c \
	userland/base/ed/file.c \
	userland/base/ed/global.c \
	userland/base/common/multibyte.c

$(eval $(call USERLAND_PACKAGE,ed,ed,*,y,basic,$(ED_SOURCES),y,base,,))
