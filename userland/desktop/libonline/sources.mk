# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Core sources of libonline that do not depend on TLS or network libraries.
LIBONLINE_CORE_SOURCES := \
	userland/desktop/libonline/db.c \
	userland/desktop/libonline/json.c \
	userland/desktop/libonline/sync-core.c \
	userland/desktop/libonline/queue.c \
	userland/desktop/libonline/control.c \
	userland/desktop/libonline/words.c \
	userland/desktop/libonline/stall.c \
	userland/desktop/libonline/detail.c \
	userland/desktop/libonline/keep.c \
	userland/desktop/libonline/pending.c \
	userland/desktop/libonline/link.c \
	userland/desktop/mediastorage/json.c

# Network sources of libonline that depend on libssl and libcrypto.
LIBONLINE_NET_SOURCES := \
	userland/desktop/libonline/tls.c \
	userland/desktop/libonline/http.c \
	userland/desktop/libonline/accounts.c \
	userland/desktop/libonline/session.c \
	userland/desktop/libonline/sync.c \
	userland/desktop/libonline/queue-run.c \
	userland/desktop/libonline/daemon.c \
	userland/desktop/libonline/leave.c
