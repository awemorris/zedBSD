# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSIPC_SOURCES := \
	userland/base/lsipc/main.c \
	userland/base/lsipc/posix.c \
	userland/base/lsipc/mqueue.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lsipc,lsipc,*,y,basic,$(LSIPC_SOURCES),y,base,,,,,,,usr/bin))
