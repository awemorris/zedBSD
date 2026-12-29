# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# userfs-sample, the example daemon of libuserfs, whose sources are built into
# it.  No platform takes it by default: a configuration adds it to
# CONFIG_USERLAND_PROGRAMS.
USERFS_SAMPLE_SOURCES := userland/base/userfs-sample/main.c userland/base/userfs-sample/journal.c \
	userland/base/libuserfs/session.c userland/base/libuserfs/answer.c userland/base/libuserfs/list.c
$(eval $(call USERLAND_PACKAGE,userfs-sample,userfs-sample,*,n,basic,$(USERFS_SAMPLE_SOURCES),y,base,base/userfs-sample,,0755,program,,,usr/bin))
