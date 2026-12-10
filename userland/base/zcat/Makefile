# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# zcat is gzip's program run by the name zcat (gzip -dc): it expands gzip
# data, and compress's .Z data with compress's LZW decoder.
ZCAT_SOURCES := \
	userland/base/gzip/main.c \
	userland/base/common/lzw.c

$(eval $(call USERLAND_PACKAGE,zcat,zcat,*,y,basic,$(ZCAT_SOURCES),y,base,base/zcat,base/libz-compat,,program,,,bin))
