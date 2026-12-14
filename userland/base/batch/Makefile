# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# batch is the at program under another name: set-user-ID root as at is,
# with the same allow and deny lists.
#

BATCH_SOURCES := \
	userland/base/at/main.c \
	userland/base/at/timespec.c \
	userland/base/common/allow.c

BATCH_DATA := /etc/at.deny=userland/base/at/at.deny

$(eval $(call USERLAND_PACKAGE,batch,batch,*,y,basic,$(BATCH_SOURCES),y,base,,,4755,program,$(BATCH_DATA),,usr/bin))
