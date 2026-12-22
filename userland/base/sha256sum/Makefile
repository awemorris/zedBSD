# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# sha256sum is cksum's program run by the name sha256sum (cksum -a sha256).
SHA256SUM_SOURCES := \
	userland/base/cksum/main.c \
	userland/base/common/sha256.c

$(eval $(call USERLAND_PACKAGE,sha256sum,sha256sum,*,y,basic,$(SHA256SUM_SOURCES),y,base,))
