include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The cached NV12 probe: a picture written by the CPU into the Raspberry Pi 5's cached memory type, imported by a
# second device and sampled, every byte compared (test images only).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
$(eval $(call USERLAND_PACKAGE,nv12-cached-probe,NV12 cached memory probe,rpi5,n,basic,userland/tests/nv12-cached-probe/main.c,y,tests,tests/nv12-cached-probe,desktop/libvulkan,0755,program,,,bin))
