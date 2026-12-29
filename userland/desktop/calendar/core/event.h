/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's events and series (event.c), and their form in iCalendar
 * files (event-ics.c).
 *
 * A ce_group is one series, or one event: its master, its rules, added and
 * removed dates and its changed turns.  The changes "this one", "this and
 * later" and "all" make new groups and leave the old one alone.  The
 * iCalendar side writes into the file only the lines that differ.
 */

#ifndef CALENDAR_CORE_EVENT_H
#define CALENDAR_CORE_EVENT_H

#include "ical.h"
#include "recur.h"
#include "zone.h"

#include <stddef.h>
#include <stdint.h>

/* The moment of a time that has none known. */
#define CE_NO_INSTANT INT64_MIN

/* The most text an event keeps, and the most of its parts. */
#define CE_TITLE_MAX 1024U
#define CE_PLACE_MAX 2048U
#define CE_NOTES_MAX (64U * 1024U)
#define CE_PEOPLE_MAX 200U
#define CE_ALARM_MAX 10U
#define CE_CHANGE_MAX 2000U
#define CE_GROUP_MAX 1000U
#define CE_DATE_MAX 5000U
#define CE_ZONE_NAME_ROOM 128

/* Marks of an event. */
#define CE_NOTES_RICH 0x001U
#define CE_NOTES_CUT 0x002U
#define CE_PRIVATE 0x004U
#define CE_TELLS_CHANGE 0x008U
#define CE_TELLS_DELETE 0x010U
#define CE_TELLS_ALARM 0x020U
#define CE_ALARM_DEFAULT 0x040U
#define CE_ALARM_NONE 0x080U
#define CE_ALARM_UNWRITTEN 0x100U
#define CE_END_UNREAD 0x200U
#define CE_LENGTH_DURATION 0x400U

/* What may be done with an event. */
#define CE_CAN_CHANGE 0x01U
#define CE_CAN_WHEN 0x02U
#define CE_CAN_NOTES 0x04U
#define CE_CAN_DELETE 0x08U
#define CE_CAN_ANSWER 0x10U
#define CE_CAN_ALARM 0x20U
#define CE_CAN_QUIET 0x40U
#define CE_CAN_QUIET_ONE 0x80U

/* What an event holds that this form does not. */
#define CE_MORE_ATTACHMENTS 0x01U
#define CE_MORE_ONLINE 0x02U
#define CE_MORE_CATEGORIES 0x04U
#define CE_MORE_COLOR 0x08U
#define CE_MORE_PRIVATE 0x10U
#define CE_MORE_SHOW 0x20U
#define CE_MORE_RICH 0x40U
#define CE_MORE_OTHER 0x80U

/* How the time shows to others. */
#define CE_SHOW_BUSY 0U
#define CE_SHOW_FREE 1U
#define CE_SHOW_TENTATIVE 2U
#define CE_SHOW_AWAY 3U
#define CE_SHOW_ELSEWHERE 4U

/* An answer to an invitation. */
#define CE_ANSWER_NONE 0U
#define CE_ANSWER_YES 1U
#define CE_ANSWER_MAYBE 2U
#define CE_ANSWER_NO 3U
#define CE_ANSWER_HOST 4U

/* What a person is in the meeting. */
#define CE_PART_MUST 0U
#define CE_PART_MAY 1U
#define CE_PART_ROOM 2U

/* How far a change reaches. */
#define CE_REACH_ONE 1U
#define CE_REACH_LATER 2U
#define CE_REACH_ALL 3U

/* What an edit changes. */
#define CE_F_TITLE 0x01U
#define CE_F_PLACE 0x02U
#define CE_F_NOTES 0x04U
#define CE_F_WHEN 0x08U
#define CE_F_ALARMS 0x10U
#define CE_F_RULE 0x20U

/*
 * A start or end.  A NULL zone with no name is the reader's own clock; a
 * NULL zone with a name is a zone nobody knows.
 */
struct ce_when {
	struct ce_time clock;
	int all_day;
	const struct ce_zone *zone;
	char zone_name[CE_ZONE_NAME_ROOM];
	int64_t instant;
};

/* One other person, or oneself, in a meeting. */
struct ce_person {
	char *name;
	char *mail;
	unsigned answer;
	unsigned part;
	int self;
	int host;
};

/*
 * One event: a single one, the master of a series, or one changed turn.
 * Every text is owned by the event.  source says which component of a file
 * it was read from, counting from 1; 0 is none.
 */
struct ce_event {
	char *id;
	char *etag;
	char *uid;
	char *copied_from;
	char original[CE_NAME_ROOM];
	char *title;
	char *place;
	char *notes;
	char *link;
	unsigned marks;
	struct ce_when start;
	struct ce_when end;
	int alarms[CE_ALARM_MAX];
	unsigned alarm_count;
	unsigned show;
	unsigned answer;
	unsigned can;
	unsigned more;
	struct ce_person *people;
	size_t person_count;
	unsigned people_all;
	unsigned source;
};

/* The zones a file defines for itself, shared by the groups read from it. */
struct ce_zone_set {
	unsigned holders;
	struct ce_zone **zones;
	char (*names)[CE_ZONE_NAME_ROOM];
	size_t count;
};

/*
 * One series, or one event.  turns are what a service spread for itself; then
 * the rules are not used.  They are in the order given, and none has the name
 * of a changed or removed turn.  gone_source says which component of a file
 * cancelled that turn; 0 is an EXDATE or none.
 */
struct ce_group {
	struct ce_event *master;
	struct ce_rule rules[4];
	char *rule_text[4];
	size_t rule_count;
	struct ce_time *dates;
	size_t date_count;
	char (*gone)[CE_NAME_ROOM];
	unsigned *gone_source;
	size_t gone_count;
	struct ce_event **changes;
	size_t change_count;
	struct ce_event **turns;
	size_t turn_count;
	int spread;	/* the turns are what the service spread, also when none is left */
	unsigned partly;
	struct ce_zone_set *zones;
	int memo;
};

/* The new values of an edit, and which of them are meant. */
struct ce_edit {
	const struct ce_event *event;
	unsigned fields;
	const char *rule;
};

struct ce_event *ce_event_new(void);
int ce_event_copy(const struct ce_event *from, struct ce_event **event);
void ce_event_free(struct ce_event *event);
int ce_event_text(char **field, const char *text);
int ce_event_follow(struct ce_event *turn, const struct ce_event *master);	/* ENOMEM */
struct ce_group *ce_group_new(void);
int ce_group_copy(const struct ce_group *from, struct ce_group **group);
void ce_group_free(struct ce_group *group);
void ce_zone_set_release(struct ce_zone_set *set);

int ce_group_each(const struct ce_group *group, int64_t from, int64_t to, const struct ce_zone *shown, int (*each)(void *context, const struct ce_event *event, const struct ce_turn *turn, int64_t end), void *context, unsigned *partly);
int ce_group_change(const struct ce_group *group, unsigned reach, const char *name, const struct ce_edit *edit, const char *new_uid, struct ce_group **kept, struct ce_group **made);
int ce_group_remove(const struct ce_group *group, unsigned reach, const char *name, struct ce_group **kept);
int ce_group_lost(const struct ce_group *group, unsigned reach, const char *name, const struct ce_edit *edit, unsigned *changed, unsigned *gone);
int ce_group_others(const struct ce_group *group);
unsigned ce_group_tells(const struct ce_group *group);
size_t ce_group_people(const struct ce_group *group);
int ce_until_for(const struct ce_event *master, const struct ce_turn *last, struct ce_rule *rule);
int ce_group_same(const struct ce_group *a, const struct ce_group *b);

/* The clock arithmetic the two halves share. */
int64_t ce_when_instant(const struct ce_when *when, const struct ce_zone *shown);
void ce_clock_add(struct ce_time *clock, int64_t days, int64_t seconds);

int ce_ics_groups(struct ce_ics *ics, struct ce_group ***groups, size_t *count);
void ce_groups_free(struct ce_group **groups, size_t count);
int ce_ics_apply(struct ce_ics *ics, const struct ce_group *before, const struct ce_group *after, int64_t stamp);
int ce_ics_new(const struct ce_group *group, int64_t stamp, struct ce_ics **ics);
int ce_ics_split(struct ce_ics *ics, const struct ce_group *before, const struct ce_group *made, int64_t stamp, struct ce_ics **fresh);
int ce_ics_master(struct ce_ics *ics, const struct ce_group *group, struct ce_part **part);
int ce_ics_foreign(struct ce_ics *ics, const struct ce_group *group);
int ce_ics_empty(struct ce_ics *ics);

#endif
