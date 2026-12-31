# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libzstd: zedBSD's Zstandard decoder (RFC 8878) with the interface of the
# Zstandard library's <zstd.h>.  block.c's short tables of the format's codes
# give the values of RFC 8878 (RFC8878-BSD-2-Clause).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

LIBZSTD_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libzstd.so=$(BUILD)/dynamic/libzstd.so) \
	/usr/share/licenses/libzstd/RFC8878-BSD-2-Clause=userland/base/libzstd/RFC8878-BSD-2-Clause \
	/usr/share/licenses/libzstd/+LICENSE=userland/base/licenses/libzstd/+LICENSE

$(eval $(call USERLAND_PACKAGE,libzstd,libzstd,*,y,library,$(LIBZSTD_SOURCES),y,base,base/libzstd,,,shared-library,$(LIBZSTD_IMAGE_DATA),,lib))
