# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# The NEON code of arm64 includes the compiler's <arm_neon.h>, which -nostdinc hides.
LIBMEDIA_NEON_INCLUDE :=
ifneq ($(findstring aarch64,$(STANDALONE_TARGET_TRIPLE)),)
LIBMEDIA_RESOURCE_DIR := $(shell $(CC) -print-resource-dir 2>/dev/null)
ifneq ($(wildcard $(addsuffix /include/arm_neon.h,$(LIBMEDIA_RESOURCE_DIR))),)
LIBMEDIA_NEON_INCLUDE := $(LIBMEDIA_RESOURCE_DIR)/include
else
$(warning warning: libmedia: $(CC) has no <arm_neon.h>; the H.264 decoder is built without its NEON code)
endif
endif

# <arm_neon.h> carries its own permission notice, which goes into the image with the code that includes it.
LIBMEDIA_IMAGE_DATA := $(if $(LIBMEDIA_NEON_INCLUDE),/usr/share/licenses/libmedia/arm_neon-LICENSE=userland/desktop/libmedia/arm_neon-LICENSE \
	/usr/share/licenses/libmedia/+LICENSE=userland/base/licenses/libmedia/+LICENSE)

$(eval $(call USERLAND_PACKAGE,libmedia,libmedia,x86_64,n,library,$(LIBMEDIA_SOURCES),y,desktop,desktop/libmedia,,,shared-library,$(LIBMEDIA_IMAGE_DATA),,usr/lib))

ifneq ($(LIBMEDIA_NEON_INCLUDE),)
STANDALONE_CFLAGS_libmedia += -idirafter "$(LIBMEDIA_NEON_INCLUDE)"
endif
