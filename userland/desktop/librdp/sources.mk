# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The source list of librdp, shared by zedBSD Makefiles and mikuterm CMake.

LIBRDP_SOURCES := userland/desktop/librdp/tpkt.c \
	userland/desktop/librdp/mcs.c \
	userland/desktop/librdp/sec.c \
	userland/desktop/librdp/drdynvc.c \
	userland/desktop/librdp/rdpegfx.c \
	userland/desktop/librdp/rdpedisp.c \
	userland/desktop/librdp/input.c \
	userland/desktop/librdp/client.c \
	userland/desktop/librdp/server.c \
	userland/desktop/librdp/ntlm.c \
	userland/desktop/librdp/credssp-wire.c \
	userland/desktop/librdp/credssp-client.c \
	userland/desktop/librdp/credssp.c
