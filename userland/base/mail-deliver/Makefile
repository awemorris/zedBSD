# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# mail-deliver is the only program that writes the mailboxes in /var/mail,
# which belong to their users, so it is set-user-ID root, in /usr/libexec
# (outside PATH).  The mail commands start it; people do not.
#

MAIL_DELIVER_SOURCES := \
	userland/base/mail-deliver/main.c \
	userland/base/mail-deliver/deliver.c

$(eval $(call USERLAND_PACKAGE,mail-deliver,mail-deliver,*,y,basic,$(MAIL_DELIVER_SOURCES),y,base,,,4755,program,,,usr/libexec))
