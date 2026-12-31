/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The people of a meeting as Calendar shows them (meeting.c): the host, how
 * the others answered, and their order in the list.  Rooms are listed but
 * not counted: they answer for no one.
 */

#ifndef CALENDAR_MEETING_H
#define CALENDAR_MEETING_H

#include "userland/desktop/calendar/core/event.h"

#include <stddef.h>

/* What a meeting's event says of its people. */
struct cal_meeting {
	const struct ce_person *host;	/* NULL: not known */
	int mine;			/* the user is the host */
	size_t yes;			/* of the others, rooms left out */
	size_t maybe;
	size_t no;
	size_t none;
	size_t unseen;			/* known to the service only */
};

void cal_meeting_of(const struct ce_event *event, struct cal_meeting *meeting);
size_t cal_meeting_order(const struct ce_event *event, const struct ce_person **people, size_t room);	/* the others with a name or an address, by their answers, rooms last; how many there are */
const char *cal_person_name(const struct ce_person *person);						/* the name, the address, or NULL */

#endif
