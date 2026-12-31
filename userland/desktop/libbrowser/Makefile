# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# make LIBBROWSER_HEAP=old builds the engine with the heap of vm/heap.c; new,
# which it is without it, with the one of vm/cell.h.
ifneq ($(LIBBROWSER_HEAP),old)
STANDALONE_SHLIB_CFLAGS += -DVM_HEAP_NEW=1
endif

# Sums of a page's extreme lengths may leave an int's range: they wrap, rather than let the compiler assume they never do.
STANDALONE_SHLIB_CFLAGS += -fwrapv

LIBBROWSER_IMAGE_DATA := \
	/usr/share/licenses/browser/WHATWG-entities=userland/base/licenses/browser/WHATWG-entities \
	/usr/share/licenses/browser/WHATWG-encoding=userland/base/licenses/browser/WHATWG-encoding \
	/usr/share/licenses/browser/W3C-MathML-Core=userland/base/licenses/browser/W3C-MathML-Core \
	/usr/share/licenses/browser/Unicode-License-V3=userland/base/licenses/browser/Unicode-License-V3 \
	/usr/share/licenses/browser/Public-Suffix-List-MPL-2.0=userland/base/licenses/browser/Public-Suffix-List-MPL-2.0 \
	/usr/share/licenses/browser/+LICENSE=userland/base/licenses/browser/+LICENSE

$(eval $(call USERLAND_PACKAGE,libbrowser,libbrowser,x86_64,n,library,$(LIBBROWSER_SOURCES) $(LIBBROWSER_WEBGL_SOURCES),y,desktop,desktop/libbrowser,desktop/libegl desktop/libglesv2 desktop/libwoff desktop/libbrotli base/libzstd desktop/libtruetype desktop/libvulkan desktop/libmedia desktop/libjpeg desktop/libpng base/libz desktop/libgif desktop/libwebp base/libssl base/libcrypto,,shared-library,$(LIBBROWSER_IMAGE_DATA),include/libc/browser/browser.h include/libc/browser/storage.h,usr/lib))

ifndef TOPLEVEL_BUILD
# The heap the engine's objects were built with (LIBBROWSER_HEAP): all of them are built again for the other one, for their structures differ.
$(STANDALONE_WORK_DIR_libbrowser)/engine-heap: FORCE
	$(Q)mkdir -p "$(@D)"
	$(Q)printf '%s\n' '$(if $(filter old,$(LIBBROWSER_HEAP)),old,new)' > $@.tmp
	$(Q)if cmp -s $@.tmp $@; then rm -f $@.tmp; else mv -f $@.tmp $@; fi
$(STANDALONE_OBJECTS_libbrowser): $(STANDALONE_WORK_DIR_libbrowser)/engine-heap
endif

# https goes through libssl and libcrypto, zedBSD's own TLS library: net/tls.c calls them
# directly, and libbrowser.so links them (libssl.so, libcrypto.so).  OpenSSL is never used.
