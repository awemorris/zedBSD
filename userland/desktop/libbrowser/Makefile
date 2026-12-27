# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# make WB_PDF_ENTRY=1 builds the engine with the PDF viewer as the way a PDF
# is shown (page/page.h); it is off without it.
ifeq ($(WB_PDF_ENTRY),1)
STANDALONE_SHLIB_CFLAGS += -DWB_PDF_ENTRY=1
endif

# Each function begins a 64-byte line, so that a change elsewhere, which moves
# the functions after it, does not change how fast the hot ones run.  A
# compiler without the option ignores it.


LIBBROWSER_IMAGE_DATA := \
	/usr/share/licenses/browser/WHATWG-entities=userland/base/licenses/browser/WHATWG-entities \
	/usr/share/licenses/browser/WHATWG-encoding=userland/base/licenses/browser/WHATWG-encoding \
	/usr/share/licenses/browser/Unicode-License-V3=userland/base/licenses/browser/Unicode-License-V3 \
	/usr/share/licenses/browser/Public-Suffix-List-MPL-2.0=userland/base/licenses/browser/Public-Suffix-List-MPL-2.0 \
	/usr/share/licenses/browser/+LICENSE=userland/base/licenses/browser/+LICENSE

$(eval $(call USERLAND_PACKAGE,libbrowser,libbrowser,x86_64,n,library,$(LIBBROWSER_SOURCES),y,desktop,desktop/libbrowser,desktop/libwoff desktop/libbrotli desktop/libtruetype desktop/libvulkan desktop/libmedia desktop/libjpeg desktop/libpng base/libz desktop/libgif desktop/libwebp base/libssl base/libcrypto,,shared-library,$(LIBBROWSER_IMAGE_DATA),include/libc/browser/browser.h include/libc/browser/storage.h,usr/lib))

# So does the interpreter's dispatch, which every instruction passes through
# and which fits in half a line.
$(STANDALONE_OBJ_DIR_libbrowser)/$(LIBBROWSER_DIR)/vm/interpreter.o: private STANDALONE_SHLIB_CFLAGS += -falign-loops=64

# https goes through libssl and libcrypto, zedBSD's own TLS library: net/tls.c calls them
# directly, and libbrowser.so links them (libssl.so, libcrypto.so).  OpenSSL is never used.
