# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

LIBBROWSER_IMAGE_DATA := \
	/usr/share/licenses/browser/WHATWG-entities=userland/base/licenses/browser/WHATWG-entities \
	/usr/share/licenses/browser/Unicode-License-V3=userland/base/licenses/browser/Unicode-License-V3 \
	/usr/share/licenses/browser/Public-Suffix-List-MPL-2.0=userland/base/licenses/browser/Public-Suffix-List-MPL-2.0

$(eval $(call USERLAND_PACKAGE,libbrowser,libbrowser,x86_64,n,library,$(LIBBROWSER_SOURCES),y,desktop,desktop/libbrowser,desktop/libbrotli-compat desktop/libtruetype desktop/libvulkan desktop/libmedia desktop/libjpeg-compat desktop/libpng-compat base/libz-compat desktop/libgif-compat desktop/libwebp-compat base/libssl-compat base/libcrypto-compat,,shared-library,$(LIBBROWSER_IMAGE_DATA),userland/desktop/include/browser/browser.h userland/desktop/include/browser/storage.h,usr/lib))

# https goes through libssl-compat and libcrypto-compat, zedBSD's own TLS library: net/tls.c calls them
# directly, and libbrowser.so links them (libssl-compat.so, libcrypto-compat.so).  OpenSSL is never used.
