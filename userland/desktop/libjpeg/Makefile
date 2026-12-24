# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The licenses of libjpeg-turbo, which parts of the decoder come from, and the statement they ask for.
LIBJPEG_IMAGE_DATA := \
	/usr/share/licenses/libjpeg/README.ijg=userland/desktop/libjpeg/README.ijg \
	/usr/share/licenses/libjpeg/LICENSE.md=userland/desktop/libjpeg/LICENSE.md \
	/usr/share/licenses/libjpeg/NOTICE=userland/desktop/libjpeg/NOTICE

$(eval $(call USERLAND_PACKAGE,libjpeg,libjpeg,*,y,library,$(LIBJPEG_SOURCES),y,desktop,desktop/libjpeg,,,shared-library,$(LIBJPEG_IMAGE_DATA),,usr/lib))
