# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The license and the notice of the FreeType Project, whose steps the bold outlines follow.
LIBTRUETYPE_IMAGE_DATA := \
	/usr/share/licenses/libtruetype/FTL.TXT=userland/desktop/libtruetype/FTL.TXT \
	/usr/share/licenses/libtruetype/NOTICE=userland/desktop/libtruetype/FreeType-NOTICE

$(eval $(call USERLAND_PACKAGE,libtruetype,libtruetype,*,y,library,$(LIBTRUETYPE_SOURCES),y,desktop,desktop/libtruetype,,,shared-library,$(LIBTRUETYPE_IMAGE_DATA),,usr/lib))
