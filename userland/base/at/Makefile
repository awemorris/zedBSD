# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# at writes the spool, which belongs to root, so it is set-user-ID root
# and gives that up but for the work in the spool.  The empty deny list lets
# every user use it until the administrator names someone there.
#

AT_SOURCES := \
	userland/base/at/main.c \
	userland/base/at/timespec.c \
	userland/base/common/allow.c

AT_DATA := /etc/at.deny=userland/base/at/at.deny

$(eval $(call USERLAND_PACKAGE,at,at,*,y,basic,$(AT_SOURCES),y,base,,,4755,program,$(AT_DATA),,usr/bin))
