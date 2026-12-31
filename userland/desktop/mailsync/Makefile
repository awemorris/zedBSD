# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk

include $(REPO_ROOT)/userland/desktop/libonline/sources.mk
include $(REPO_ROOT)/userland/desktop/mailsync/sources.mk

# mailsync (docs/architecture/mail.md): the resident that keeps the mail of each account in a table that Mail's window
# reads.  The compositor starts it while an account is used for mail.
MAILSYNC_SOURCES := \
	userland/desktop/mailsync/main.c \
	userland/desktop/mailsync/round.c \
	userland/desktop/mailsync/fetch.c \
	userland/desktop/mailsync/tidy.c \
	userland/desktop/mailsync/services.c \
	userland/desktop/mailsync/keep.c \
	userland/desktop/mailsync/arrive.c \
	userland/desktop/mailer/compose.c \
	$(MAILSYNC_SHARED_SOURCES) \
	$(MAILSYNC_REMOTE_SOURCES) \
	$(MAILSYNC_SEND_SOURCES) \
	$(LIBONLINE_CORE_SOURCES) \
	$(LIBONLINE_NET_SOURCES)

$(eval $(call USERLAND_PACKAGE,mailsync,mailsync - Mail sync daemon,*,y,basic,$(MAILSYNC_SOURCES),y,desktop,desktop/mailsync,desktop/libwayland desktop/libkeiland base/libssl base/libcrypto,0755,program,,,usr/libexec))
