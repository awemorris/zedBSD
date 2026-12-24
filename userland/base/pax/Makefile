# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# pax and tar are one program: run by the name tar, it reads tar's command line.
PAX_SOURCES := \
	userland/base/pax/main.c \
	userland/base/pax/cpio.c \
	userland/base/pax/options.c \
	userland/base/pax/listopt.c \
	userland/base/pax/tar.c \
	userland/base/common/multibyte.c

$(eval $(call USERLAND_PACKAGE,pax,pax,*,y,basic,$(PAX_SOURCES),y,base,,,,,,,usr/bin))
