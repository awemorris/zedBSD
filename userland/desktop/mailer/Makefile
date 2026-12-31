# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk
include $(REPO_ROOT)/userland/desktop/mailsync/sources.mk

# Mail's TLS (tls.c) is libssl and libcrypto, zedBSD's own TLS library, which the program links.
# OpenSSL is never used.

MAILER_SOURCES := \
	userland/desktop/mailer/main.c \
	userland/desktop/mailer/view.c \
	userland/desktop/mailer/services.c \
	userland/desktop/mailer/offers.c \
	userland/desktop/mailer/writing.c \
	userland/desktop/mailer/store.c \
	userland/desktop/mailer/shown.c \
	userland/desktop/mailer/outbox.c \
	userland/desktop/mailer/restore.c \
	userland/desktop/mailer/account-read.c \
	userland/desktop/mailer/feed.c \
	userland/desktop/mailer/sync.c \
	userland/desktop/mailer/tls.c \
	userland/desktop/mailer/conn.c \
	userland/desktop/mailer/imap.c \
	userland/desktop/mailer/smtp.c \
	userland/desktop/mailer/mime.c \
	userland/desktop/mailer/parts.c \
	userland/desktop/mailer/jis.c \
	userland/desktop/mailer/structure.c \
	userland/desktop/mailer/compose.c \
	userland/desktop/mailer/code.c \
	userland/desktop/mailer/account.c \
	userland/desktop/mailer/secret.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c \
	$(LIBONLINE_CORE_SOURCES) \
	$(MAILSYNC_SHARED_SOURCES)

$(eval $(call USERLAND_PACKAGE,mailer,mailer - Mail,x86_64,n,basic,$(MAILER_SOURCES),y,desktop,desktop/mailer,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype base/libssl base/libcrypto,0755,program,,,usr/bin))
