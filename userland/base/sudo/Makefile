# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# sudo, set-user-ID root.
#

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

SUDO_SOURCES := \
	userland/base/sudo/main.c \
	userland/base/sudo/options.c \
	userland/base/sudo/prompt.c \
	userland/base/sudo/environment.c \
	userland/base/sudo/record.c \
	userland/base/sudo/groups.c \
	userland/base/sudo/process.c \
	userland/base/sudo/command.c \
	userland/base/sudo/authenticate.c \
	userland/base/sudo/remember.c \
	userland/base/sudo/sudoers-read.c \
	userland/base/sudo/sudoers-parse.c \
	userland/base/sudo/sudoers-match.c \
	userland/base/sudo/sudoers-list.c \
	userland/base/common/account.c \
	userland/base/login/verify.c

$(eval $(call USERLAND_PACKAGE,sudo,sudo,*,y,basic,$(SUDO_SOURCES),y,base,,,4755,,,,usr/bin))
