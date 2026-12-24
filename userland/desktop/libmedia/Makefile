# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

$(eval $(call USERLAND_PACKAGE,libmedia,libmedia,x86_64,n,library,$(LIBMEDIA_SOURCES),y,desktop,desktop/libmedia,,,shared-library,,,usr/lib))

# The NEON code of arm64 includes the compiler's <arm_neon.h>, which -nostdinc hides.
ifneq ($(findstring aarch64,$(STANDALONE_TARGET_TRIPLE)),)
LIBMEDIA_RESOURCE_DIR := $(shell $(CC) -print-resource-dir 2>/dev/null)
ifneq ($(wildcard $(addsuffix /include/arm_neon.h,$(LIBMEDIA_RESOURCE_DIR))),)
STANDALONE_CFLAGS_libmedia += -idirafter "$(LIBMEDIA_RESOURCE_DIR)/include"
else
$(warning warning: libmedia: $(CC) has no <arm_neon.h>; the H.264 decoder is built without its NEON code)
endif
endif
