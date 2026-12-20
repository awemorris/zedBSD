# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libz: zedBSD's own zlib interface for the base programs (plan/ws035/ws.md D1 to D6); no zlib code.
# It decompresses (ws071-p010) and compresses (deflate.c, ws175-p006).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

LIBZ_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libz.so=$(BUILD)/dynamic/libz.so)
$(eval $(call USERLAND_PACKAGE,libz,libz,*,y,library,$(LIBZ_SOURCES),y,base,base/libz,,,shared-library,$(LIBZ_IMAGE_DATA),,lib))
