# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libbrotli: zedBSD's own Brotli decoder (RFC 7932) with the interface of the Brotli library's
# <brotli/decode.h>; no code of the Brotli library.  dict.c is made from the RFC's text (tools/regenerate.sh);
# the Simplified BSD License that goes with that data is installed with the library.
LIBBROTLI_IMAGE_DATA := \
	/usr/share/licenses/libbrotli/RFC7932-BSD-2-Clause=userland/desktop/libbrotli/RFC7932-BSD-2-Clause

$(eval $(call USERLAND_PACKAGE,libbrotli,libbrotli,*,y,library,$(LIBBROTLI_SOURCES),y,desktop,desktop/libbrotli,,,shared-library,$(LIBBROTLI_IMAGE_DATA),,usr/lib))
