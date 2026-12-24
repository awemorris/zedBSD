# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# tar is pax's program run by the name tar: tar's command line on pax's
# archive engine, with gzip run as a filter for compressed archives.
TAR_SOURCES := \
	userland/base/pax/main.c \
	userland/base/pax/cpio.c \
	userland/base/pax/options.c \
	userland/base/pax/listopt.c \
	userland/base/pax/tar.c \
	userland/base/common/multibyte.c

$(eval $(call USERLAND_PACKAGE,tar,tar,*,y,basic,$(TAR_SOURCES),y,base,))
