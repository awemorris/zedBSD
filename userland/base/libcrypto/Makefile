# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))sources.mk
include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

# libcrypto: zedBSD's own libcrypto interface (the part of OpenSSL's libcrypto that the TLS library, the
# browser, Mail and the SSH programs use); no OpenSSL code.  libssl, libbrowser, mailer, ssh, fidoctl and
# passkey-fido2 link it: a build that makes one of them makes it first, and the image takes every shared library
# the build made.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib

# The license is that of BearSSL, whose carry-less product cryc-gcm.c follows.
LIBCRYPTO_IMAGE_DATA := $(if $(TOPLEVEL_BUILD),/lib/libcrypto.so=$(BUILD)/dynamic/libcrypto.so) \
	/usr/share/licenses/libcrypto/BearSSL-LICENSE=userland/base/libcrypto/BearSSL-LICENSE
$(eval $(call USERLAND_PACKAGE,libcrypto,libcrypto,*,n,library,$(LIBCRYPTO_SOURCES) $(LIBCRYPTO_POSIX_SOURCES),y,base,base/libcrypto,,,shared-library,$(LIBCRYPTO_IMAGE_DATA),,lib))
