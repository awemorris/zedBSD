# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libpng,libpng,*,y,library,$(LIBPNG_SOURCES),y,desktop,desktop/libpng,base/libz,,shared-library,,,usr/lib))
