include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The protection round trip test: a shared mapping made inaccessible and then accessible again must be readable and writable from user mode.  Test images only.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,protremap,protection round trip test,*,n,basic,userland/tests/protremap/main.c,y,tests,tests/protremap,,0755,program,,,bin))
