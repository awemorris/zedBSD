# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# libstrato: StratoHAL, the platform layer of the Playfield engine and of
# suika3, on libkeiland and Vulkan.  Only the programs of this tree use it.

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBSTRATO_IMAGE_DATA := \
	/usr/share/licenses/libstrato/LICENSE=userland/desktop/libstrato/strato/LICENSE \
	/usr/share/licenses/libstrato/+LICENSE=userland/base/licenses/libstrato/+LICENSE

$(eval $(call USERLAND_PACKAGE,libstrato,libstrato,*,y,library,$(LIBSTRATO_SOURCES),y,desktop,desktop/libstrato,desktop/libkeiland desktop/libwayland desktop/libvulkan desktop/libtruetype desktop/libpng base/libz desktop/libjpeg desktop/libwebp,,shared-library,$(LIBSTRATO_IMAGE_DATA),,usr/lib))

# The library's own headers, and its branches for the tree.
STANDALONE_CFLAGS_libstrato += -I"$(REPO_ROOT)/$(LIBSTRATO_DIR)/include" $(LIBSTRATO_DEFINES)
