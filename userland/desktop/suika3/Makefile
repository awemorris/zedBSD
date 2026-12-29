# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# suika3: visual novel engine and sample game.

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

SUIKA3_GAME_FILES := $(shell find suika3/game -type f ! -path '*/.*' | LC_ALL=C sort)
SUIKA3_IMAGE_DATA := \
	$(foreach f,$(SUIKA3_GAME_FILES),/usr/share/suika3/$(patsubst suika3/%,%,$(f))=$(SUIKA3_DIR)/$(patsubst suika3/%,%,$(f))) \
	/usr/share/licenses/suika3/LICENSE=userland/desktop/suika3/suika3/LICENSE \
	/usr/share/licenses/suika3/+LICENSE=userland/base/licenses/suika3/+LICENSE

$(eval $(call USERLAND_PACKAGE,suika3,suika3,*,n,desktop,$(SUIKA3_SOURCES),y,desktop,desktop/suika3,desktop/playfield/libplayfield desktop/libstrato,0755,program,$(SUIKA3_IMAGE_DATA),,usr/bin))

STANDALONE_CFLAGS_suika3 += \
	-I"$(REPO_ROOT)/$(SUIKA3_DIR)/include" \
	-I"$(REPO_ROOT)/userland/desktop/playfield/playfield/include" \
	-I"$(REPO_ROOT)/userland/desktop/libstrato/strato/include" \
	-I"$(REPO_ROOT)/userland/base/noct/noct/include" \
	$(SUIKA3_DEFINES)
