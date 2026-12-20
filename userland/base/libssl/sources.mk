# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The source list of libssl, read by its Makefile and by the builds of the other systems: the Windows build
# (apps/mikuscape-win32/Makefile) takes LIBSSL_SOURCES into one static library, the zedBSD build into a shared
# one.  No file depends on the operating system (the socket and the clock are libcrypto's cryc-os).
#

LIBSSL_SOURCES := \
	userland/base/libssl/api-ssl.c \
	userland/base/libssl/sslc-buf.c \
	userland/base/libssl/sslc-conn.c \
	userland/base/libssl/sslc-hs.c \
	userland/base/libssl/sslc-hs12.c \
	userland/base/libssl/sslc-hs13.c \
	userland/base/libssl/sslc-keysched.c \
	userland/base/libssl/sslc-msg.c \
	userland/base/libssl/sslc-record.c \
	userland/base/libssl/sslc-srv.c \
	userland/base/libssl/sslc-tls.c
