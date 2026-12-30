# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

#
# The source list of libsmbclient, the parts of an SMB 2.1 and 3.x client.
# No library is made of it: a program that uses it takes LIBSMBCLIENT_SOURCES
# together with LIBNTLM_SOURCES into its own build and links libcrypto.
#

LIBSMBCLIENT_SOURCES := \
	userland/base/libsmbclient/smb-client.c \
	userland/base/libsmbclient/smb-crypto.c \
	userland/base/libsmbclient/smb-file.c \
	userland/base/libsmbclient/smb-name.c \
	userland/base/libsmbclient/smb-path.c \
	userland/base/libsmbclient/smb-rpc.c \
	userland/base/libsmbclient/smb-session.c \
	userland/base/libsmbclient/smb-status.c \
	userland/base/libsmbclient/smb-wire.c
