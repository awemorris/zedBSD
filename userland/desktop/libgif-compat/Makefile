# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libgif-compat,libgif-compat,*,y,library,$(LIBGIF_COMPAT_SOURCES),y,desktop,desktop/libgif-compat,,,shared-library,,,usr/lib))
