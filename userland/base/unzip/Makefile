# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# unzip reads ZIP archives (lists, tests and expands them); the deflate
# data is expanded with libz.
UNZIP_SOURCES := \
	userland/base/unzip/main.c \
	userland/base/unzip/open.c \
	userland/base/unzip/end.c \
	userland/base/unzip/directory.c \
	userland/base/unzip/names.c \
	userland/base/unzip/extract.c \
	userland/base/unzip/place.c

$(eval $(call USERLAND_PACKAGE,unzip,unzip,*,y,basic,$(UNZIP_SOURCES),y,base,base/unzip,base/libz,,program,,,usr/bin))
