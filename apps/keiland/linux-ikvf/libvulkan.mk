# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Raise the default thread stack size (PT_GNU_STACK) to 1 MiB to match zedBSD.
# Many compositor and libkeiland threads use the C library's default stack
# size, and musl's 128 KiB default can overflow on deep call paths; glibc
# ignores this flag.
KEILAND_LINUX_LDFLAGS += -Wl,-z,stack-size=0x100000

# Link the prebuilt hidden compatibility object into every library and program.
KEILAND_LINUX_LDFLAGS += $(KEILAND_LINUX_BUILD)/obj/apps/keiland/linux-ikvf/compat/compat.o

LIBVULKAN_IKVF_SOURCES := \
	userland/desktop/libvulkan/objects.c \
	userland/desktop/libvulkan/wire.c \
	userland/desktop/libvulkan/context.c \
	userland/desktop/libvulkan/codec.c \
	userland/desktop/libvulkan/dispatch.c \
	userland/desktop/libvulkan/lost.c \
	userland/desktop/libvulkan/instance.c \
	userland/desktop/libvulkan/device-select.c \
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
	userland/desktop/libvulkan/native-compute.c \
	userland/desktop/libvulkan/queue.c \
	userland/desktop/libvulkan/query.c \
	userland/desktop/libvulkan/wsi.c \
	userland/desktop/libvulkan/wsi-display.c \
	userland/desktop/libvulkan/wsi-swapchain.c \
	userland/desktop/libvulkan/wsi-wayland.c \
	userland/desktop/libvulkan/wsi-image.c \
	userland/desktop/libvulkan/wsi-display-nodes.c \
	userland/desktop/libvulkan/wsi-display-control.c

$(eval $(call KEILAND_LINUX_LIBRARY,vulkan,libvulkan.so.1,$(LIBVULKAN_IKVF_SOURCES),libwayland-client.so,-lm -lpthread,userland/desktop/libvulkan/exports.map,))

# Keep the development symlink in the build directory, matching apps/libvulkan/Makefile.linux.
$(KEILAND_LINUX_BUILD)/lib/libvulkan.so: $(KEILAND_LINUX_BUILD)/lib/libvulkan.so.1
	ln -sf libvulkan.so.1 $@

KEILAND_LINUX_ALL += $(KEILAND_LINUX_BUILD)/lib/libvulkan.so
