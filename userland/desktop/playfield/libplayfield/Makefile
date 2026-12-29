# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# libplayfield: Playfield Engine runtime and single-threaded Noct VM.

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../../package.mk

LIBPLAYFIELD_IMAGE_DATA := \
	/usr/share/licenses/playfield/LICENSE=userland/desktop/playfield/playfield/LICENSE \
	/usr/share/licenses/playfield/+LICENSE=userland/base/licenses/playfield/+LICENSE

$(eval $(call USERLAND_PACKAGE,libplayfield,libplayfield,*,y,library,$(LIBPLAYFIELD_SOURCES),y,desktop,desktop/playfield/libplayfield,desktop/libstrato,,shared-library,$(LIBPLAYFIELD_IMAGE_DATA),,usr/lib))

STANDALONE_CFLAGS_libplayfield += \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_DIR)/include" \
	-I"$(REPO_ROOT)/userland/desktop/libstrato/strato/include" \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_NOCT_DIR)/include" \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_NOCT_DIR)/include/noct" \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_NOCT_DIR)/src/core" \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_NOCT_DIR)/src/optimizer" \
	-I"$(REPO_ROOT)/$(LIBPLAYFIELD_NOCT_DIR)/src/cli" \
	$(LIBPLAYFIELD_DEFINES) -Wno-error
