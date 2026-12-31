# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# The source list of librdp, shared by zedBSD Makefiles and mikuterm CMake.

LIBRDP_SOURCES := userland/desktop/librdp/tpkt.c \
	userland/desktop/librdp/mcs.c \
	userland/desktop/librdp/sec.c \
	userland/desktop/librdp/drdynvc.c \
	userland/desktop/librdp/cliprdr.c \
	userland/desktop/librdp/rdpsnd.c \
	userland/desktop/librdp/rdpegfx.c \
	userland/desktop/librdp/rdpedisp.c \
	userland/desktop/librdp/input.c \
	userland/desktop/librdp/client.c \
	userland/desktop/librdp/server.c \
	userland/desktop/librdp/ntlm.c \
	userland/desktop/librdp/credssp-wire.c \
	userland/desktop/librdp/credssp-client.c \
	userland/desktop/librdp/credssp.c \
	userland/desktop/librdp/zgfx.c \
	userland/desktop/librdp/gfx-surface.c \
	userland/desktop/librdp/codec-planar.c \
	userland/desktop/librdp/codec-nsc.c \
	userland/desktop/librdp/codec-clear.c \
	userland/desktop/librdp/codec-rfx.c
