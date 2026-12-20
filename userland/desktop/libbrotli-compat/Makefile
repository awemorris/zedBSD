# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libbrotli-compat: zedBSD's own Brotli decoder (RFC 7932) with the interface of the Brotli library's
# <brotli/decode.h>; no code of the Brotli library.  dict.c is made from the RFC's text (tools/regenerate.sh);
# the Simplified BSD License that goes with that data is installed with the library.
LIBBROTLI_COMPAT_IMAGE_DATA := \
	/usr/share/licenses/libbrotli-compat/RFC7932-BSD-2-Clause=userland/desktop/libbrotli-compat/RFC7932-BSD-2-Clause

$(eval $(call USERLAND_PACKAGE,libbrotli-compat,libbrotli-compat,*,y,library,$(LIBBROTLI_COMPAT_SOURCES),y,desktop,desktop/libbrotli-compat,,,shared-library,$(LIBBROTLI_COMPAT_IMAGE_DATA),,usr/lib))
