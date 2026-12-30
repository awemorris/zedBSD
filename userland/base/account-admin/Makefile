# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# account-admin:
# the administrator's changes to the people's accounts for Settings,
# set-user-ID root, in /usr/libexec (outside PATH).
#

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ACCOUNT_ADMIN_SOURCES := \
	userland/base/account-admin/main.c \
	userland/base/account-admin/edit.c \
	userland/base/common/account.c \
	userland/base/login/verify.c \
	userland/base/passkey/record.c \
	userland/base/passkey/request.c

ACCOUNT_ADMIN_DATA := \
	/etc/keiland/admin.d/system-language=userland/base/account-admin/system-language.action \
	/etc/keiland/admin.d/system-timezone=userland/base/account-admin/system-timezone.action

$(eval $(call USERLAND_PACKAGE,account-admin,account-admin,*,y,basic,$(ACCOUNT_ADMIN_SOURCES),y,base,,,4555,program,$(ACCOUNT_ADMIN_DATA),,usr/libexec))
