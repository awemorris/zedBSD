/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the calendar daemon says when the synchronization does not work: the
 * changes that wait for the user's choice, and an account that has not been
 * synchronized for a day.  Each is said at most once a day for an account,
 * and what was said is kept in a file so that a restart does not say it
 * again.  No address is written to the file.
 */

#ifndef CALENDARSYNC_TROUBLE_H
#define CALENDARSYNC_TROUBLE_H

#include <stddef.h>
#include <stdint.h>

#define CS_TROUBLE_CHOICES	1U	/* changes wait for the user */
#define CS_TROUBLE_LATE		2U	/* an account is a day behind */

struct cs_trouble_seen {		/* one account at one look */
	char id[33];
	char address[321];
	size_t choices;			/* changes that wait for the user */
	int64_t last;			/* the last time it succeeded; 0: never */
	int quiet;			/* offline, to be signed in to again, or paused */
};

/* What is to be said now, and the record of what was said (kept in the file "notified", one JSON object). */
int cs_trouble_look(const char *file, const struct cs_trouble_seen *seen, size_t count, int64_t now, unsigned *what, size_t *which, size_t *changes);	/* 1: say it; CS_TROUBLE_CHOICES or CS_TROUBLE_LATE */
int cs_trouble_said(const char *file, const struct cs_trouble_seen *seen, unsigned what, int64_t now);
int64_t cs_trouble_since(const char *file, const struct cs_trouble_seen *seen, int64_t now);	/* the day to say an account is behind from */

#endif
