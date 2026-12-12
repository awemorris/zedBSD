# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The pages of the sections other than the commands' are kept here, each
# section in a directory of its own, and this package installs them.
MAN_DIRS := man2 man3 man4 man5 man7 man9

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

MAN_SOURCES := \
	userland/base/man/main.c \
	userland/base/man/format.c

$(eval $(call USERLAND_PACKAGE,man,man,*,y,basic,$(MAN_SOURCES),y,base,,,,,,,usr/bin))
