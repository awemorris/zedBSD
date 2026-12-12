# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBEGL_SOURCES := userland/desktop/libegl/egl.c userland/desktop/libegl/vulkan.c
$(eval $(call USERLAND_PACKAGE,libegl,libEGL,x86_64,y,library,$(LIBEGL_SOURCES),y,desktop,desktop/libegl,desktop/libvulkan desktop/libwayland desktop/libwayland-egl,,shared-library,,,usr/lib))
