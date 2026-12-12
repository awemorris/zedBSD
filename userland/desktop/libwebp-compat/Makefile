# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libwebp-compat,libwebp-compat,*,y,library,$(LIBWEBP_COMPAT_SOURCES),y,desktop,desktop/libwebp-compat,,,shared-library,,,usr/lib))
