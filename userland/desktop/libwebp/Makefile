# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libwebp,libwebp,*,y,library,$(LIBWEBP_SOURCES),y,desktop,desktop/libwebp,,,shared-library,,,usr/lib))
