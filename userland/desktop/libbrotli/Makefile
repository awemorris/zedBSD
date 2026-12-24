# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libbrotli: zedBSD's Brotli decoder (RFC 7932) with the interface of the Brotli library's
# <brotli/decode.h>.  Its reading of a complex prefix code follows the Brotli library (MIT License,
# brotli-MIT).  dictionary.c (the static dictionary and the word transformations) is made from the RFC's text
# (tools/regenerate.sh) and is under the Simplified BSD License (RFC7932-BSD-2-Clause); brotli.c's short tables
# of the format's codes give the values of sections 3.5, 5 and 6 of the RFC.
LIBBROTLI_IMAGE_DATA := \
	/usr/share/licenses/libbrotli/RFC7932-BSD-2-Clause=userland/desktop/libbrotli/RFC7932-BSD-2-Clause \
	/usr/share/licenses/libbrotli/brotli-MIT=userland/desktop/libbrotli/brotli-MIT

$(eval $(call USERLAND_PACKAGE,libbrotli,libbrotli,*,y,library,$(LIBBROTLI_SOURCES),y,desktop,desktop/libbrotli,,,shared-library,$(LIBBROTLI_IMAGE_DATA),,usr/lib))
