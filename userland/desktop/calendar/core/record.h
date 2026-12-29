/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Records of accounts' calendars, as the synchronization daemon writes them
 * into an account's table and the application reads them.
 *
 * A record is one JSON object.  The functions here also give the names used in
 * the table's keys and read and write single fields of a record within limits.
 */

#ifndef CALENDAR_CORE_RECORD_H
#define CALENDAR_CORE_RECORD_H

#include <stddef.h>
#include <stdint.h>
#include "userland/desktop/mediastorage/json.h"

/* The version of the records written here. */
#define CE_RECORD_VERSION 1

/* Limits of a calendar's record, in bytes. */
#define CE_CALENDAR_ID_MAX	2048U
#define CE_CALENDAR_NAME_MAX	1024U
#define CE_CALENDAR_ETAG_MAX	1024U
#define CE_CALENDAR_ZONE_MAX	127U
#define CE_CALENDAR_ALARM_MAX	10U

/* The farthest an alarm lies from the start of its event, in minutes. */
#define CE_ALARM_FAR		1666666

/* Room of a stream's name and of an item's id in a key, with their end. */
#define CE_STREAM_ROOM		17
#define CE_ITEM_ID_ROOM		204

/* How the service tells what changed: by itself, or only when all is asked. */
#define CE_MODE_POLL		0U
#define CE_MODE_DELTA		1U

/*
 * One calendar of an account, as the table holds it under k/cal/<stream>.
 * The texts are owned; ce_calendar_clear releases them.
 */
struct ce_calendar {
	char stream[CE_STREAM_ROOM];	/* from id; not written */
	char *id;
	char *name;
	char *zone;			/* NULL: not told */
	char *etag;
	int has_color;
	uint32_t color;			/* 0xRRGGBB */
	int first;			/* the account's main calendar */
	int can_write;
	int selected;			/* shown while the user has not chosen */
	int one_alarm;			/* an event has one alarm at most */
	unsigned mode;
	char from[9];			/* the days held here, "" for no limit */
	char to[9];
	int alarms[CE_CALENDAR_ALARM_MAX];	/* the calendar's own, in minutes before the start */
	unsigned alarm_count;
	unsigned absent;		/* how many lists in a row were without it */
	int64_t absent_since;		/* and when the first of them was */
	char month[7];			/* the month the turns were last spread for: 202612 */
	int order;
};

int ce_stream_of(const char *calendar_id, char stream[CE_STREAM_ROOM]);
int ce_item_id(const char *service_id, char id[CE_ITEM_ID_ROOM]);
int ce_calendar_read(const void *bytes, size_t length, struct ce_calendar *calendar);	/* ENOTSUP: a newer version's; EINVAL, EMSGSIZE, ENOMEM */
int ce_calendar_write(const struct ce_calendar *calendar, char **text, size_t *length);	/* EINVAL, EMSGSIZE, ENOMEM; the text is the caller's */
void ce_calendar_clear(struct ce_calendar *calendar);

/* Fields of a record, each checked against a limit. */
int ce_json_open(const void *bytes, size_t length, struct mj_value **root);
int ce_json_copy(struct mj_value *object, const char *key, size_t most, char **text);
int ce_json_put(struct mj_value *object, const char *key, const char *text, size_t most, int *cut);
int ce_json_number(struct mj_value *object, const char *key, int64_t least, int64_t most, int64_t absent, int64_t *number);
int ce_json_numbers(struct mj_value *object, const char *key, int least, int most, int *list, unsigned room, unsigned *count);
int ce_json_put_numbers(struct mj_value *object, const char *key, const int *list, unsigned count);

#endif
