# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk

LIBKEILAND_MAKEFILE_DIR := $(dir $(lastword $(MAKEFILE_LIST)))

include $(LIBKEILAND_MAKEFILE_DIR)../package.mk

LIBKEILAND_CATALOGS := $(sort $(wildcard $(REPO_ROOT)/userland/desktop/locale/*/*.tr))

# The catalogs are looked for by name, so a new one is seen only when this
# make runs: it runs again when a file is added to the directory of a language
# or a language to the directory of them all.
STANDALONE_INPUTS += userland/desktop/locale $(patsubst $(REPO_ROOT)/%/,%,$(sort $(dir $(LIBKEILAND_CATALOGS))))

LIBKEILAND_IMAGE_DATA := $(foreach catalog,$(LIBKEILAND_CATALOGS),/usr/share/keiland/locale/$(patsubst $(REPO_ROOT)/userland/desktop/locale/%,%,$(catalog))=$(catalog))

$(eval $(call USERLAND_PACKAGE,libkeiland,libkeiland,x86_64,y,library,$(LIBKEILAND_SOURCES) $(LIBKEILAND_SECURITY_KEY_SOURCES) $(LIBKEILAND_SECURITY_KEY_ZEDBSD_SOURCES),y,desktop,desktop/libkeiland,desktop/libwayland desktop/libtruetype desktop/libvulkan desktop/libpng base/libz base/libcrypto,,shared-library,$(LIBKEILAND_IMAGE_DATA),,usr/lib))
