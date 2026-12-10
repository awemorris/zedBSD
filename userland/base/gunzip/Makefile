# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# gunzip is gzip's program run by the name gunzip (gzip -d).
GUNZIP_SOURCES := \
	userland/base/gzip/main.c \
	userland/base/common/lzw.c

$(eval $(call USERLAND_PACKAGE,gunzip,gunzip,*,y,basic,$(GUNZIP_SOURCES),y,base,base/gunzip,base/libz-compat,,program,,,bin))
