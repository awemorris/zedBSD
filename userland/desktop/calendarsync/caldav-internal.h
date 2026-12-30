/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the parts of the CalDAV side of calendarsync share: the calendar home
 * that was found, one request that reads, and the walking of its answer.
 */

#ifndef CALENDARSYNC_CALDAV_INTERNAL_H
#define CALENDARSYNC_CALDAV_INTERNAL_H

#include "userland/desktop/calendarsync/caldav.h"

#include "userland/desktop/calendarsync/xml.h"
#include "userland/desktop/libonline/db.h"
#include "userland/desktop/libonline/session.h"
#include "userland/desktop/libonline/sync.h"

#include <stddef.h>
#include <stdint.h>

/* The name spaces of the elements that are read. */
#define CD_DAV			"DAV:"
#define CD_CALDAV		"urn:ietf:params:xml:ns:caldav"
#define CD_APPLE		"http://apple.com/ns/ical/"
#define CD_SERVER		"http://calendarserver.org/ns/"

/*
 * Where an account's calendars are, as the discovery found it.  It is kept in
 * the account's table (k/home) so that a round does not ask the service for
 * it again; cd_home_read gives a copy that cd_home_clear releases.
 */
struct cd_home {
	char *url;		/* the collection of the calendars; absolute */
	char **mails;		/* the user's own, without "mailto:" */
	size_t mail_count;
	int scheduling;
};

int cd_home_read(struct ol_db *db, struct cd_home *home, int64_t *at);		/* ENOENT, EINVAL, ENOMEM */
void cd_home_clear(struct cd_home *home);

/* One request that reads: its answer as XML.  *url is replaced by the one that answered. */
void cd_ask(struct ol_worker *worker, const char *method, char **url, const char *depth, const char *body, struct cs_xml **xml, struct ol_outcome *outcome);	/* depth NULL: none; xml: the caller's on OL_DONE */
int cd_resolve(const char *base, const char *href, char **url);			/* EINVAL: not https, or a host written with a user */
size_t cd_property(const struct cs_xml *xml, size_t response, const char *space, const char *name);	/* of a propstat that went well; 0: none */
int cd_status(const char *line);						/* 207 from "HTTP/1.1 207 Multi-Status"; 0 */

/* The reading of a calendar's events (caldav-read.c). */
void cd_page(void *context, const char *mark, int whole, struct ol_page *page, struct ol_outcome *outcome);	/* ol_page_fn; context: struct cs_stream */
void cd_page_end(struct cs_stream *stream);
int cd_scope(const struct ce_calendar *calendar, int64_t now, char *text, size_t room, char from[9], char to[9]);
int cd_collection(const struct cd_home *home, const char *calendar_id, char **url);				/* where a calendar is */

#endif
