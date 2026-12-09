include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The NV12 plane probe: an NV12 picture on a display's first overlay below and above the primary, and the shapes
# the display refuses, through GPU_DISPLAY_COMMIT directly (test images only).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,nv12-plane-probe,NV12 plane probe,rpi5,n,basic,userland/tests/nv12-plane-probe/main.c,y,tests,tests/nv12-plane-probe,,0755,program,,,bin))
