/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * One object of a CalDAV calendar, the whole text of an iCalendar file, as a
 * record of Calendar's table (caldav-item.c).  Neither the network, the table
 * nor the clock is used here.
 */

#ifndef CALENDARSYNC_CALDAV_ITEM_H
#define CALENDARSYNC_CALDAV_ITEM_H

#include "userland/desktop/calendar/core/item.h"

#include <stddef.h>

/* Who the account's user is at the server, and what the server does by itself. */
struct cd_self {
	const char *const *mails;	/* without "mailto:" */
	size_t count;
	int scheduling;			/* it tells the others of invitations and answers */
};

int cd_item_read(const char *text, size_t length, const char *id, const char *etag, const struct cd_self *self, struct ce_item **item);	/* ENOENT: no event; EINVAL, EMSGSIZE, ENOMEM; the caller's */

#endif
