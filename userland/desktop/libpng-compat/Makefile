# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libpng-compat,libpng-compat,*,y,library,$(LIBPNG_COMPAT_SOURCES),y,desktop,desktop/libpng-compat,base/libz-compat,,shared-library,,,usr/lib))
