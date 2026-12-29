include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# OpenCL vector scale-add test (c[i] = a[i] * s + b[i] via SPIR-V IL).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,clvadd,OpenCL vector add test,x86_64,n,basic,userland/tests/clvadd/clvadd.c,y,tests,tests/clvadd,desktop/libopencl,0755,program,,,bin))
