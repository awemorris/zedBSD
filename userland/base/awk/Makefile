# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ZEDBSD_AWK_SOURCES := userland/base/awk/main.c userland/base/awk/lex.c \
	userland/base/awk/parse.c userland/base/awk/value.c \
	userland/base/awk/record.c userland/base/awk/run.c \
	userland/base/awk/builtin.c userland/base/awk/io.c \
	userland/base/awk/gawk.c userland/base/awk/text.c \
	userland/base/common/multibyte.c

$(eval $(call USERLAND_PACKAGE,awk,awk,*,y,basic,$(ZEDBSD_AWK_SOURCES),y,base,,,,,,,usr/bin))
