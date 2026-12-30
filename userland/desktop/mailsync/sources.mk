# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Compiled by both Mail and mailsync; LIBONLINE_CORE_SOURCES are needed too.
MAILSYNC_SHARED_SOURCES := \
	userland/desktop/mailsync/mailbox.c \
	userland/desktop/mailsync/waiting.c \
	userland/desktop/mailsync/local.c \
	userland/desktop/mailsync/draft.c \
	userland/desktop/mailsync/stage.c

# Only mailsync compiles these.
MAILSYNC_REMOTE_SOURCES := \
	userland/desktop/mailsync/gmail-json.c \
	userland/desktop/mailsync/gmail.c \
	userland/desktop/mailsync/gmail-fetch.c \
	userland/desktop/mailsync/gmail-known.c \
	userland/desktop/mailsync/gmail-read.c \
	userland/desktop/mailsync/gmail-send.c \
	userland/desktop/mailsync/gmail-write.c \
	userland/desktop/mailsync/graph-json.c \
	userland/desktop/mailsync/graph.c \
	userland/desktop/mailsync/graph-read.c \
	userland/desktop/mailsync/graph-fetch.c \
	userland/desktop/mailsync/graph-write.c \
	userland/desktop/mailsync/graph-send.c \
	userland/desktop/mailsync/graph-attach.c

# Sending and the other changes, which only mailsync makes; the draft of a
# message to send goes in base64, which Mail's message parts write.  Those
# parts also read the words of a message's head for Gmail.
MAILSYNC_SEND_SOURCES := \
	userland/desktop/mailsync/send.c \
	userland/desktop/mailsync/change.c \
	userland/desktop/mailer/mime.c \
	userland/desktop/mailer/code.c \
	userland/desktop/mailer/jis.c \
	userland/desktop/mailer/parts.c
