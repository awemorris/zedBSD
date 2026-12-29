include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# Floating-point environment target test (runs on zedBSD and host glibc).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,libc-fenv,floating-point environment test,*,n,,userland/tests/libc-fenv/main.c,y,tests,tests/libc-fenv,,0755,program,,,bin))

STANDALONE_CFLAGS_libc-fenv += -O1 -frounding-math -fno-builtin
