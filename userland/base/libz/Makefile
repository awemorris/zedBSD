# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libz: zedBSD's own zlib interface for the base programs; no zlib code.
# It decompresses and compresses (deflate.c).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

LIBZ_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libz.so=$(BUILD)/dynamic/libz.so)
$(eval $(call USERLAND_PACKAGE,libz,libz,*,y,library,$(LIBZ_SOURCES),y,base,base/libz,,,shared-library,$(LIBZ_IMAGE_DATA),,lib))
