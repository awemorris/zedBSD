# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libssl: zedBSD's own TLS client with the part of OpenSSL's libssl interface that the browser uses; no
# OpenSSL code.  It is built on libcrypto.  libbrowser and mailer link it: a build that makes either
# makes it first, and the image takes every shared library the build made.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

LIBSSL_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libssl.so=$(BUILD)/dynamic/libssl.so)
$(eval $(call USERLAND_PACKAGE,libssl,libssl,*,n,library,$(LIBSSL_SOURCES),y,base,base/libssl,base/libcrypto,,shared-library,$(LIBSSL_IMAGE_DATA),,lib))
