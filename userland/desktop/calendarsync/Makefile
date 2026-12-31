# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/calendar/core/sources.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk
include $(REPO_ROOT)/userland/desktop/calendarsync/sources.mk

# calendarsync: the daemon that keeps the calendars of online accounts in the
# tables Calendar reads.  The compositor starts it when an account is used for
# calendars (docs/architecture/calendar.md).

CALENDARSYNC_SOURCES := \
	userland/desktop/calendarsync/main.c \
	userland/desktop/calendarsync/alarms.c \
	userland/desktop/calendarsync/trouble.c \
	userland/desktop/calendarsync/round.c \
	userland/desktop/calendarsync/calendars.c \
	userland/desktop/calendarsync/graph.c \
	userland/desktop/calendarsync/graph-read.c \
	userland/desktop/calendarsync/graph-write.c \
	userland/desktop/calendarsync/graph-turn.c \
	userland/desktop/calendarsync/queue.c \
	userland/desktop/calendarsync/services.c \
	$(CALENDARSYNC_GRAPH_SOURCES) \
	$(CALENDARSYNC_GOOGLE_SOURCES) \
	$(CALENDARSYNC_CALDAV_SOURCES) \
	userland/desktop/calendar/choices.c \
	userland/desktop/calendar/account-read.c \
	userland/desktop/calendar/date.c \
	userland/desktop/calendar/words.c \
	$(CALENDAR_CORE_SOURCES) \
	$(CALENDAR_CORE_JSON_SOURCES) \
	$(LIBONLINE_CORE_SOURCES) \
	$(LIBONLINE_NET_SOURCES)

$(eval $(call USERLAND_PACKAGE,calendarsync,calendarsync - Calendar synchronization daemon,*,n,basic,$(CALENDARSYNC_SOURCES),y,desktop,desktop/calendarsync,desktop/libwayland desktop/libkeiland base/libssl base/libcrypto,0755,program,,,usr/libexec))
