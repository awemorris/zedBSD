# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

#
# crontab writes the spool, which belongs to root, so it is set-user-ID root
# and gives that up but for the work in the spool.  The empty deny list lets
# every user use it until the administrator names someone there.
#

CRONTAB_SOURCES := \
	userland/base/crontab/main.c \
	userland/base/common/allow.c

CRONTAB_DATA := /etc/cron.deny=userland/base/crontab/cron.deny

$(eval $(call USERLAND_PACKAGE,crontab,crontab,*,y,basic,$(CRONTAB_SOURCES),y,base,,,4755,program,$(CRONTAB_DATA),,usr/bin))
