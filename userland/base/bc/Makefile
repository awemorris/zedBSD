# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

ZEDBSD_BC_SOURCES := userland/base/bc/main.c userland/base/bc/number.c \
	userland/base/bc/decimal.c userland/base/bc/lex.c \
	userland/base/bc/parse.c userland/base/bc/run.c \
	userland/base/bc/array.c userland/base/bc/library.c

$(eval $(call USERLAND_PACKAGE,bc,bc,*,y,basic,$(ZEDBSD_BC_SOURCES),y,base,,,,,,,usr/bin))
