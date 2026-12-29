# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Core sources of libonline that do not depend on TLS or network libraries.
LIBONLINE_CORE_SOURCES := \
	userland/desktop/libonline/db.c \
	userland/desktop/libonline/json.c \
	userland/desktop/libonline/words.c \
	userland/desktop/libonline/stall.c \
	userland/desktop/libonline/detail.c \
	userland/desktop/mediastorage/json.c
