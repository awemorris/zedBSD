include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The long double test: the conversions of strtold and printf and the functions whose results the C standard fixes,
# compared bit for bit on the machine it runs on.  Statically linked.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,libc-longdouble,long double conversion and function test,*,n,static,userland/tests/libc-longdouble/main.c,y,tests,tests/libc-longdouble,,0755,program,,,bin))
