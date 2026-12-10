# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBVULKAN_SOURCES := \
	userland/desktop/libvulkan/objects.c \
	userland/desktop/libvulkan/wire.c \
	userland/desktop/libvulkan/context.c \
	userland/desktop/libvulkan/codec.c \
	userland/desktop/libvulkan/dispatch.c \
	userland/desktop/libvulkan/lost.c \
	userland/desktop/libvulkan/instance.c \
	userland/desktop/libvulkan/version.c \
	userland/desktop/libvulkan/core11.c \
	userland/desktop/libvulkan/core12.c \
	userland/desktop/libvulkan/device.c \
	userland/desktop/libvulkan/external-properties.c \
	userland/desktop/libvulkan/external-fence.c \
	userland/desktop/libvulkan/resources.c \
	userland/desktop/libvulkan/pipeline.c \
	userland/desktop/libvulkan/descriptors.c \
	userland/desktop/libvulkan/commands.c \
	userland/desktop/libvulkan/sender.c \
	userland/desktop/libvulkan/content.c \
	userland/desktop/libvulkan/memory.c \
	userland/desktop/libvulkan/dedicated.c \
	userland/desktop/libvulkan/sync.c \
	userland/desktop/libvulkan/sync2.c \
	userland/desktop/libvulkan/video.c \
	userland/desktop/libvulkan/queue.c \
	userland/desktop/libvulkan/query.c \
	userland/desktop/libvulkan/wsi.c \
	userland/desktop/libvulkan/wsi-display.c \
	userland/desktop/libvulkan/wsi-swapchain.c \
	userland/desktop/libvulkan/wsi-wayland.c \
	userland/desktop/libvulkan/wsi-image.c \
	userland/desktop/libvulkan/wsi-display-nodes.c \
	userland/desktop/libvulkan/wsi-display-control.c

LIBVULKAN_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libvulkan.so=$(BUILD)/dynamic/libvulkan.so)

$(eval $(call USERLAND_PACKAGE,libvulkan,libvulkan,x86_64,y,library,$(LIBVULKAN_SOURCES),y,desktop,desktop/libvulkan,desktop/libwayland,,shared-library,$(LIBVULKAN_IMAGE_DATA),,lib))

# A test build (LIBVULKAN_IMPORT_FAULT=y on make's command line) can refuse an
# image import its test names (VULKAN_ZEDBSD_IMPORT_FAULT, memory.c); an
# ordinary build has no such code.
ifeq ($(LIBVULKAN_IMPORT_FAULT),y)
STANDALONE_CFLAGS_libvulkan += -DVULKAN_IMPORT_FAULT_TESTING
endif
