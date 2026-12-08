include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The overlay probe: libvulkan's display overlay with real presents, NV12 pictures in linear rows and as the
# video decoder lays them out, and the compositor's answer to an overlay the output takes off (test images only).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
OVERLAY_PROBE_SOURCES := userland/tests/overlay-probe/main.c \
	userland/tests/overlay-probe/direct.c \
	userland/tests/overlay-probe/client.c \
	userland/tests/overlay-probe/picture.c \
	userland/tests/vkdemo/display.c \
	userland/tests/wltest/window.c
$(eval $(call USERLAND_PACKAGE,overlay-probe,Display overlay probe,x86_64,n,basic,$(OVERLAY_PROBE_SOURCES),y,tests,tests/overlay-probe,desktop/libvulkan desktop/libmedia desktop/libwayland,0755,program,,,bin))
