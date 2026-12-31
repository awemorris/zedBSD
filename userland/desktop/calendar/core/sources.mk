# zedBSD
# Copyright (C) 2026 Awe Morris
#
# SPDX-License-Identifier: Zlib

# Core sources of Calendar that do not depend on libkeiland, the UI or network libraries.
CALENDAR_CORE_SOURCES := \
	userland/desktop/calendar/core/zone.c \
	userland/desktop/calendar/core/zone-data.c \
	userland/desktop/calendar/core/windows-zones.c \
	userland/desktop/calendar/core/ical.c \
	userland/desktop/calendar/core/recur.c \
	userland/desktop/calendar/core/event.c \
	userland/desktop/calendar/core/event-ics.c \
	userland/desktop/calendar/core/alarm.c \
	userland/desktop/calendar/core/folder.c \
	userland/desktop/calendar/core/copy.c

# Core sources that also need LIBONLINE_CORE_SOURCES, for the events of accounts.
CALENDAR_CORE_JSON_SOURCES := \
	userland/desktop/calendar/core/record.c \
	userland/desktop/calendar/core/item.c \
	userland/desktop/calendar/core/item-group.c \
	userland/desktop/calendar/core/compare.c \
	userland/desktop/calendar/core/change.c \
	userland/desktop/calendar/core/overlay.c \
	userland/desktop/calendar/core/join.c
