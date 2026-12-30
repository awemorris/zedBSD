# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

include $(dir $(lastword $(MAKEFILE_LIST)))../package.mk
include $(REPO_ROOT)/userland/desktop/calendar/core/sources.mk
include $(REPO_ROOT)/userland/desktop/libonline/sources.mk

# Calendar: Keiland's calendar -- the months, a week or a day with the
# events of four calendars (kept as iCalendar files under
# ~/Documents/Calendar), a panel to add an event by dragging its kind
# onto a date, the memo, and a desk calendar drawn in 3D by a small
# software renderer.  The events of online accounts are read from the
# tables their daemon writes.

CALENDAR_SOURCES := \
	userland/desktop/calendar/main.c \
	userland/desktop/calendar/view.c \
	userland/desktop/calendar/side.c \
	userland/desktop/calendar/editor.c \
	userland/desktop/calendar/ask.c \
	userland/desktop/calendar/trouble.c \
	userland/desktop/calendar/sheet.c \
	userland/desktop/calendar/copy-page.c \
	userland/desktop/calendar/copy-all.c \
	userland/desktop/calendar/meeting.c \
	userland/desktop/calendar/meeting-draw.c \
	userland/desktop/calendar/store.c \
	userland/desktop/calendar/model.c \
	userland/desktop/calendar/feed.c \
	userland/desktop/calendar/account-read.c \
	userland/desktop/calendar/wish.c \
	userland/desktop/calendar/undo.c \
	userland/desktop/calendar/choices.c \
	userland/desktop/calendar/words.c \
	userland/desktop/calendar/labels.c \
	userland/desktop/calendar/date.c \
	userland/desktop/calendar/event-text.c \
	userland/desktop/calendar/scene.c \
	userland/desktop/calendar/render3d.c \
	userland/desktop/panes/panes.c \
	userland/desktop/panes/panes-keep.c \
	$(CALENDAR_CORE_SOURCES) \
	$(CALENDAR_CORE_JSON_SOURCES) \
	$(LIBONLINE_CORE_SOURCES)

$(eval $(call USERLAND_PACKAGE,calendar,calendar - Calendar,x86_64,n,basic,$(CALENDAR_SOURCES),y,desktop,desktop/calendar,desktop/libvulkan desktop/libwayland desktop/libkeiland desktop/libtruetype,0755,program,,,usr/bin))
