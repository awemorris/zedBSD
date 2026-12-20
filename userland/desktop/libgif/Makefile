# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libgif,libgif,*,y,library,$(LIBGIF_SOURCES),y,desktop,desktop/libgif,,,shared-library,,,usr/lib))
