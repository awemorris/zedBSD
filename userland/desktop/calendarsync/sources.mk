# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Sources of calendarsync that need neither TLS nor network libraries.
CALENDARSYNC_GRAPH_SOURCES := \
	userland/desktop/calendarsync/graph-event.c \
	userland/desktop/calendarsync/graph-json.c \
	userland/desktop/calendarsync/graph-rule.c \
	userland/desktop/calendarsync/notes.c

CALENDARSYNC_GOOGLE_SOURCES := \
	userland/desktop/calendarsync/google-event.c \
	userland/desktop/calendarsync/google-json.c \
	userland/desktop/calendarsync/google-read.c \
	userland/desktop/calendarsync/google-turn.c \
	userland/desktop/calendarsync/google-write.c \
	userland/desktop/calendarsync/google.c

CALENDARSYNC_CALDAV_SOURCES := \
	userland/desktop/calendarsync/caldav-item.c \
	userland/desktop/calendarsync/caldav.c \
	userland/desktop/calendarsync/caldav-read.c \
	userland/desktop/calendarsync/xml.c
