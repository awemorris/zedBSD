# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The source lists of libcrypto, read by its Makefile and by the builds of the other systems: the Windows
# build (apps/browser/win32/Makefile) takes LIBCRYPTO_SOURCES and LIBCRYPTO_WIN32_SOURCES into one
# static library, the zedBSD build takes LIBCRYPTO_SOURCES and LIBCRYPTO_POSIX_SOURCES into a shared one.
# Every file that does not depend on the operating system.
# The files that depend on the operating system, one per system.
#

LIBCRYPTO_SOURCES := \
	userland/base/libcrypto/api-err.c \
	userland/base/libcrypto/api-evp.c \
	userland/base/libcrypto/api-kdf.c \
	userland/base/libcrypto/api-param.c \
	userland/base/libcrypto/api-pkey.c \
	userland/base/libcrypto/api-x509.c \
	userland/base/libcrypto/cryc-aes-x86.c \
	userland/base/libcrypto/cryc-aes.c \
	userland/base/libcrypto/cryc-bn.c \
	userland/base/libcrypto/cryc-ccm.c \
	userland/base/libcrypto/cryc-chacha.c \
	userland/base/libcrypto/cryc-chain.c \
	userland/base/libcrypto/cryc-cmac.c \
	userland/base/libcrypto/cryc-der.c \
	userland/base/libcrypto/cryc-ecc.c \
	userland/base/libcrypto/cryc-ecp.c \
	userland/base/libcrypto/cryc-ed25519.c \
	userland/base/libcrypto/cryc-err.c \
	userland/base/libcrypto/cryc-f25519.c \
	userland/base/libcrypto/cryc-gcm.c \
	userland/base/libcrypto/cryc-hash.c \
	userland/base/libcrypto/cryc-mlkem-poly.c \
	userland/base/libcrypto/cryc-mlkem.c \
	userland/base/libcrypto/cryc-name.c \
	userland/base/libcrypto/cryc-pem.c \
	userland/base/libcrypto/cryc-rsa.c \
	userland/base/libcrypto/cryc-sha1.c \
	userland/base/libcrypto/cryc-sha2.c \
	userland/base/libcrypto/cryc-sha3.c \
	userland/base/libcrypto/cryc-sigver.c \
	userland/base/libcrypto/cryc-util.c \
	userland/base/libcrypto/cryc-x25519.c \
	userland/base/libcrypto/cryc-x509.c

LIBCRYPTO_POSIX_SOURCES := userland/base/libcrypto/cryc-os-posix.c
LIBCRYPTO_WIN32_SOURCES := userland/base/libcrypto/cryc-os-win32.c
