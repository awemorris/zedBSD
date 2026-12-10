# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# gzip, gunzip and zcat are one program run by three names; the deflate
# streams are libz-compat's, and .Z data is expanded with compress's LZW
# decoder.
GZIP_SOURCES := \
	userland/base/gzip/main.c \
	userland/base/common/lzw.c

$(eval $(call USERLAND_PACKAGE,gzip,gzip,*,y,basic,$(GZIP_SOURCES),y,base,base/gzip,base/libz-compat,,program,,,bin))
