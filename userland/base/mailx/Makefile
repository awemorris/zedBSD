# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# mailx sends and reads mail.  It is not set-user-ID, because it starts
# editors and shells; the system mailboxes are written by mail-deliver.
#

MAILX_SOURCES := \
	userland/base/mailx/main.c \
	userland/base/mailx/util.c \
	userland/base/mailx/vars.c \
	userland/base/mailx/header.c \
	userland/base/mailx/alias.c \
	userland/base/mailx/cmd.c \
	userland/base/mailx/collect.c \
	userland/base/mailx/send.c \
	userland/base/mailx/receive.c \
	userland/base/mailx/cmd-box.c \
	userland/base/mailx/cmd-msg.c \
	userland/base/mailx/cmd-compose.c \
	userland/base/mailx/box.c \
	userland/base/mailx/msglist.c \
	userland/base/mailx/msgout.c

$(eval $(call USERLAND_PACKAGE,mailx,mailx,*,y,basic,$(MAILX_SOURCES),y,base,,,,,,,usr/bin))

USERLAND_mailx_PROVIDER := mail
