# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libwoff: zedBSD's own reader of WOFF 2.0 web font files (the W3C Recommendation), which turns one into the
# sfnt (TrueType) file it carries.  The compressed stream is read with libbrotli.
$(eval $(call USERLAND_PACKAGE,libwoff,libwoff,*,y,library,$(LIBWOFF_SOURCES),y,desktop,desktop/libwoff,desktop/libbrotli,,shared-library,,,usr/lib))
