# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The license and the patent grant of Google's libwebp, whose values and steps the decoder follows.
LIBWEBP_IMAGE_DATA := \
	/usr/share/licenses/libwebp/libwebp-COPYING=userland/desktop/libwebp/libwebp-COPYING \
	/usr/share/licenses/libwebp/libwebp-PATENTS=userland/desktop/libwebp/libwebp-PATENTS

$(eval $(call USERLAND_PACKAGE,libwebp,libwebp,*,y,library,$(LIBWEBP_SOURCES),y,desktop,desktop/libwebp,,,shared-library,$(LIBWEBP_IMAGE_DATA),,usr/lib))
