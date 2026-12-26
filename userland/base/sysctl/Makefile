# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

SYSCTL_SOURCES := \
	userland/base/sysctl/main.c \
	userland/base/common/command.c

# /usr/share/zedbsd/abi-version holds the base ABI version, which is made
# from the header the kernel and the ports read, so that the number is
# written once.
ifndef TOPLEVEL_BUILD
SYSCTL_ABI_HEADER := $(REPO_ROOT)/include/uapi/abi.h
SYSCTL_ABI_FILE := $(STANDALONE_BUILD_DIR)/abi/abi-version
SYSCTL_DATA := /usr/share/zedbsd/abi-version=$(SYSCTL_ABI_FILE)

$(SYSCTL_ABI_FILE): $(SYSCTL_ABI_HEADER)
	$(call standalone_log,GEN,abi-version)
	$(Q)mkdir -p "$(@D)"
	$(Q)sed -n 's/^#define[ 	][ 	]*KERN_ABI_VERSION[ 	][ 	]*\([0-9][0-9]*\).*/\1/p' $< > $@.tmp
	$(Q)test -s $@.tmp
	$(Q)mv -f $@.tmp $@
endif

$(eval $(call USERLAND_PACKAGE,sysctl,sysctl,*,y,core,$(SYSCTL_SOURCES),n,base,,,0755,program,$(SYSCTL_DATA),,sbin))
