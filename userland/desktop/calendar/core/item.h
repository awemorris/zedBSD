/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Items of accounts' events, as the synchronization daemon writes them into an
 * account's table and the application reads them.
 *
 * An item is one JSON object.  It is read into the event that every calendar
 * shares, together with what the table adds to it.
 */

#ifndef CALENDAR_CORE_ITEM_H
#define CALENDAR_CORE_ITEM_H

#include "event.h"

#include <stddef.h>
#include "userland/desktop/mediastorage/json.h"

/* What one item of the table is. */
#define CE_ITEM_ONE 1U		/* an event that happens once */
#define CE_ITEM_SERIES 2U	/* the master of a series */
#define CE_ITEM_CHANGE 3U	/* a changed turn */
#define CE_ITEM_TURN 4U		/* a turn the service spread: its time only */
#define CE_ITEM_GONE 5U		/* a removed turn */

/* Limits of an item, in bytes and in lines. */
#define CE_ITEM_ID_MAX 2048U
#define CE_ITEM_ETAG_MAX 1024U
#define CE_ITEM_UID_MAX 1024U
#define CE_ITEM_SERIES_MAX 512U
#define CE_ITEM_RULES_MAX 64U
#define CE_ITEM_RULE_MAX (128U * 1024U)

/* The most a whole item takes, and the most of its larger parts, in bytes. */
#define CE_ITEM_BYTES_MAX (900U * 1024U)
#define CE_ITEM_RAW_MAX (512U * 1024U)
#define CE_ITEM_ZONES_MAX (64U * 1024U)
#define CE_ITEM_SVC_MAX (64U * 1024U)
#define CE_PERSON_NAME_MAX 256U
#define CE_PERSON_MAIL_MAX 320U

/* How many of the others stay when the people of a large item are cut. */
#define CE_ITEM_PEOPLE_KEPT 10U

/*
 * One event of an account, as the table holds it under i/<stream>/<id>.
 *
 * The event carries what every calendar shares; the rest is what the table
 * adds.  Everything is owned.  The caller sets key and gone_there: they are
 * not in the record.
 */
struct ce_item {
	char *key;
	unsigned kind;
	int gone_there;		/* the service has it no more, and a change of ours waits */
	struct ce_event *event;
	char *series;		/* the key of the master of a change, turn or removed turn */
	char **rules;		/* RRULE, RDATE, EXDATE and EXRULE lines, as in iCalendar */
	size_t rule_count;
	int partly;		/* the service's rule could not be put in these lines */
	int spread;		/* the turns come as items of their own */
	char *zones;		/* VTIMEZONE components for the names nobody knows */
	struct mj_value *svc;	/* the service's own part, for the daemon */
	char *raw;		/* the whole iCalendar object */
};

struct ce_item *ce_item_new(void);	/* with an empty event; NULL: no memory */
void ce_item_free(struct ce_item *item);
int ce_item_read(const void *bytes, size_t length, struct ce_item **item);	/* ENOTSUP: a newer version's; EINVAL, EMSGSIZE, ENOMEM */
int ce_item_write(const struct ce_item *item, char **text, size_t *length);	/* EINVAL, EMSGSIZE, ENOMEM; the text is the caller's */

/* The items of one series put together. */
int ce_items_group(const struct ce_item *const *items, size_t count, struct ce_group **group);	/* EINVAL, ENOENT, ENOMEM */

/* One time as {"t","z","u"}. */
int ce_when_from_json(struct mj_value *json, struct ce_when *when);
int ce_when_to_json(const struct ce_when *when, struct mj_value **json);

#endif
