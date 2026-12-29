# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LSCPU_SOURCES := \
	userland/base/lscpu/main.c \
	userland/base/lscpu/summary.c \
	userland/base/lscpu/x86-cpuid.c \
	userland/base/lscpu/fdt-cpu.c \
	userland/base/common/fdt-read.c \
	userland/base/common/lstable.c

$(eval $(call USERLAND_PACKAGE,lscpu,lscpu,*,y,basic,$(LSCPU_SOURCES),y,base,,,,,,,usr/bin))
