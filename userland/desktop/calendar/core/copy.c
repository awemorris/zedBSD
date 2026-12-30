/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Calendar core's copies (copy.h).
 *
 * A copy is a new event of one's own made from an account's: it has a UID of
 * its own, it names the event it came from, and no line of it names another
 * person, so that putting it into an account later sends nobody anything.
 * Its turns fall at the same moments as the source's.  What it could not
 * keep is told to the caller, and what is written to a file is read back
 * before it is kept.
 */

#include "copy.h"

#include "zone.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

/* The longest path, with its NUL. */
#define COPY_PATH_MAX	2048U

/* The most temporary names tried beside the file of a copy. */
#define COPY_TEMPORARY_MAX	100U

/* Seconds in a day. */
#define COPY_DAY_SECONDS	86400

/* The marks a written copy does not keep, left out when it is read back. */
#define COPY_UNKEPT_MARKS	(CE_NOTES_RICH | CE_NOTES_CUT | CE_PRIVATE | CE_END_UNREAD)

/* A test can read back other bytes than were written. */
#ifdef CE_COPY_TEST_READ
ssize_t CE_COPY_TEST_READ(int fd, void *bytes, size_t length);
#else
#define CE_COPY_TEST_READ	read
#endif

static unsigned copy_lacks_of(const struct ce_group *group);
static unsigned copy_event_lacks(const struct ce_event *event);
static int copy_work(const struct ce_group *group, const char *new_uid, struct ce_group **work);
static int copy_strip(struct ce_event *event, const char *new_uid);
static int copy_rules_readable(const struct ce_group *group);
static int copy_needs_held(const struct ce_group *group);
static int copy_times(struct ce_group *work);
static int copy_event_times(struct ce_event *event, int memo);
static int copy_to_zone(struct ce_when *when, const struct ce_zone *zone, const char *name);
static int copy_held(struct ce_group *work);
static size_t copy_held_events(const struct ce_group *work, struct ce_event **held);
static int copy_gone(const struct ce_group *work, const char *name);
static int copy_changed(const struct ce_group *work, const char *name);
static int copy_held_fill(struct ce_group *work, const struct ce_event *series, int64_t length, struct ce_event **held, size_t count, const char *new_uid);
static int copy_differs(const struct ce_event *series, int64_t length, const struct ce_event *turn);
static int64_t copy_length(const struct ce_event *event);
static int copy_words(struct ce_event *to, const struct ce_event *from);
static int copy_order(const void *left, const void *right);
static int copy_texts_same(const char *a, const char *b);
static int copy_over_raw(const struct ce_group *group, const struct ce_group *work, const char *raw, int64_t stamp, struct ce_ics **ics);
static int copy_sources(const struct ce_group *before, const struct ce_group *work, struct ce_group **after);
static int copy_finish(struct ce_ics *ics, const struct ce_group *work, const char *new_uid, const char *copied_from, char **text, size_t *length, unsigned *lacks);
static int copy_clean(struct ce_part *part, unsigned depth, const char *new_uid, const char *copied_from, unsigned *lacks);
static int copy_name_goes(const char *name);
static int copy_marked(struct ce_part *part, const char *new_uid, const char *copied_from);
static int copy_read_back(const char *text, size_t length, const struct ce_group *work);
static void copy_normal(struct ce_group *group);
static int copy_temporary(const char *folder, const char *file, char *path, size_t room, int *fd);
static int copy_fill(int fd, const char *text, size_t length);
static int copy_compare(const char *path, const char *text, size_t length);
static int copy_folder_sync(const char *folder);

/*
 * Makes the name of a calendar made here from a wanted one: the spaces around
 * it are taken off, a slash, a control character and a dot at the start
 * become a hyphen, and the name is cut between two characters.  EINVAL says
 * nothing is left, or that it is the memos' folder.
 */
int
ce_copy_name(
	const char *wanted,
	char name[CE_COPY_NAME_MAX + 1U])
{
	const char *from;
	size_t length;
	size_t i;
	unsigned char byte;
	int space;
	int same;

	/* Refuses missing arguments. */
	if (wanted == NULL || name == NULL)
		return EINVAL;
	name[0] = '\0';

	/* The spaces around the name are not part of it. */
	from = wanted;
	for (;;) {
		byte = (unsigned char)from[0];
		space = byte < 0x80U && isspace(byte);
		if (space == 0)
			break;
		from++;
	}
	length = strlen(from);
	while (length > 0U) {
		byte = (unsigned char)from[length - 1U];
		space = byte < 0x80U && isspace(byte);
		if (space == 0)
			break;
		length--;
	}

	/* The name is cut between two characters. */
	if (length > CE_COPY_NAME_MAX) {
		length = CE_COPY_NAME_MAX;
		while (length > 0U && ((unsigned char)from[length] & 0xC0U) == 0x80U)
			length--;
		while (length > 0U && from[length - 1U] == ' ')
			length--;
	}
	if (length == 0U)
		return EINVAL;
	memcpy(name, from, length);
	name[length] = '\0';

	/* A folder cannot take these, and a dot at the start would hide it. */
	for (i = 0; i < length; i++) {
		byte = (unsigned char)name[i];
		if (byte == '/' || byte < 0x20U || byte == 0x7fU)
			name[i] = '-';
	}
	for (i = 0; i < length && name[i] == '.'; i++)
		name[i] = '-';

	/* The memos' folder is no calendar. */
	same = strcasecmp(name, "Memos");
	if (same == 0) {
		name[0] = '\0';
		return EINVAL;
	}

	/* Succeeded: the name can be a calendar's. */
	return 0;
}

/*
 * Makes the iCalendar of one's own copy of an event or a series.  The moments
 * of its turns are the source's; a series whose rule or zone cannot be read is
 * written as the turns held here.  raw, when the service gave one, keeps the
 * lines the group does not hold.  lacks tells what was left out.  ENOTSUP
 * says a turn has neither a zone nor a moment, or nothing is held.
 */
int
ce_copy_ics(
	const struct ce_group *group,
	const char *raw,
	const char *new_uid,
	int64_t stamp,
	char **text,
	size_t *length,
	unsigned *lacks)
{
	struct ce_group *work;
	struct ce_ics *ics;
	const char *copied_from;
	unsigned missing;
	int held;
	int error;

	/* Refuses missing arguments and empties the output. */
	if (text == NULL || length == NULL || lacks == NULL)
		return EINVAL;
	*text = NULL;
	*length = 0;
	*lacks = 0;
	if (group == NULL || group->master == NULL || new_uid == NULL || new_uid[0] == '\0')
		return EINVAL;

	/* The event it came from: what it already names, or the source's UID. */
	copied_from = group->master->copied_from;
	if (copied_from == NULL || copied_from[0] == '\0')
		copied_from = group->master->uid;

	/* A group of one's own, its clocks ones a file can keep. */
	missing = copy_lacks_of(group);
	error = copy_work(group, new_uid, &work);
	if (error != 0)
		return error;
	held = copy_needs_held(work);
	if (held != 0) {
		missing |= CE_COPY_SPAN;
		error = copy_held(work);
	}
	if (error == 0)
		error = copy_times(work);
	if (error != 0) {
		ce_group_free(work);
		return error;
	}

	/* Over the service's own file when it can be, so its other lines stay. */
	ics = NULL;
	if (raw != NULL && held == 0) {
		error = copy_over_raw(group, work, raw, stamp, &ics);
		if (error == 0) {
			*lacks = missing;
			error = copy_finish(ics, work, new_uid, copied_from, text, length, lacks);
		}
		if (error == ENOMEM) {
			ce_group_free(work);
			*lacks = 0;
			return error;
		}
		if (error == 0) {
			ce_group_free(work);
			return 0;
		}
	}

	/* Else a file of its own; the service's other lines are lost. */
	if (raw != NULL)
		missing |= CE_COPY_MORE;
	*lacks = missing;
	error = ce_ics_new(work, stamp, &ics);
	if (error == 0)
		error = copy_finish(ics, work, new_uid, copied_from, text, length, lacks);
	ce_group_free(work);
	if (error != 0) {
		*lacks = 0;
		return error;
	}

	/* Succeeded: the copy is the caller's. */
	return 0;
}

/*
 * Writes a copy into a folder under a name that is not there yet: beside it
 * first, synced and read back, then renamed.  A failure leaves only what was
 * there before.
 */
int
ce_copy_write(
	const char *folder,
	const char *file,
	const char *text,
	size_t length)
{
	char path[COPY_PATH_MAX];
	char temporary[COPY_PATH_MAX];
	struct stat found;
	const char *slash;
	int needed;
	int status;
	int error;
	int fd;

	/* Refuses missing arguments and a name that leaves the folder or hides. */
	if (folder == NULL || file == NULL || text == NULL || folder[0] == '\0')
		return EINVAL;
	slash = strchr(file, '/');
	if (file[0] == '\0' || file[0] == '.' || slash != NULL)
		return EINVAL;
	fd = -1;
	needed = snprintf(path, sizeof(path), "%s/%s", folder, file);
	if (needed < 0 || (size_t)needed >= sizeof(path))
		return ENAMETOOLONG;

	/* A file of the name is never written over. */
	status = lstat(path, &found);
	if (status == 0)
		return EEXIST;
	if (errno != ENOENT)
		return errno;

	/* The bytes go beside it first, and are read back. */
	error = copy_temporary(folder, file, temporary, sizeof(temporary), &fd);
	if (error != 0)
		return error;
	error = copy_fill(fd, text, length);
	status = close(fd);
	if (status != 0 && error == 0)
		error = errno;
	if (error == 0)
		error = copy_compare(temporary, text, length);

	/* The name is taken only while it is still free. */
	if (error == 0) {
		status = lstat(path, &found);
		if (status == 0) {
			error = EEXIST;
		} else if (errno != ENOENT) {
			error = errno;
		}
	}
	if (error == 0) {
		status = rename(temporary, path);
		if (status != 0)
			error = errno;
	}
	if (error != 0) {
		(void)unlink(temporary);
		return error;
	}

	/* The new name is on the disk with the folder. */
	error = copy_folder_sync(folder);
	if (error != 0) {
		(void)unlink(path);
		return error;
	}

	/* Succeeded: the copy is kept. */
	return 0;
}

/* Tells what a copy of a group leaves out. */
static unsigned
copy_lacks_of(
	const struct ce_group *group)
{
	unsigned lacks;
	size_t i;

	/* Every event the group holds is looked at. */
	lacks = copy_event_lacks(group->master);
	for (i = 0; i < group->change_count; i++)
		lacks |= copy_event_lacks(group->changes[i]);
	for (i = 0; i < group->turn_count; i++)
		lacks |= copy_event_lacks(group->turns[i]);

	return lacks;
}

/* Tells what a copy of one event leaves out. */
static unsigned
copy_event_lacks(
	const struct ce_event *event)
{
	unsigned lacks;

	lacks = 0;
	if (event->person_count != 0 || event->people_all != 0U)
		lacks |= CE_COPY_PEOPLE;
	if ((event->marks & CE_NOTES_CUT) != 0U)
		lacks |= CE_COPY_CUT;
	if (event->more != 0U)
		lacks |= CE_COPY_MORE;

	return lacks;
}

/* Gives a copy of a group without the others, the service's ids or answers. */
static int
copy_work(
	const struct ce_group *group,
	const char *new_uid,
	struct ce_group **work)
{
	struct ce_group *made;
	size_t i;
	int error;

	*work = NULL;
	error = ce_group_copy(group, &made);
	if (error != 0)
		return error;

	/* Every event loses what belongs to the account. */
	error = copy_strip(made->master, new_uid);
	for (i = 0; error == 0 && i < made->change_count; i++)
		error = copy_strip(made->changes[i], new_uid);
	for (i = 0; error == 0 && i < made->turn_count; i++)
		error = copy_strip(made->turns[i], new_uid);
	if (error != 0) {
		ce_group_free(made);
		return error;
	}

	/* Succeeded: the copy is the caller's. */
	*work = made;
	return 0;
}

/* Takes the people, the answers and the service's ids off one event. */
static int
copy_strip(
	struct ce_event *event,
	const char *new_uid)
{
	size_t i;
	int error;

	for (i = 0; i < event->person_count; i++) {
		free(event->people[i].name);
		free(event->people[i].mail);
	}
	free(event->people);
	event->people = NULL;
	event->person_count = 0;
	event->people_all = 0;
	event->answer = CE_ANSWER_NONE;
	free(event->id);
	event->id = NULL;
	free(event->etag);
	event->etag = NULL;
	free(event->copied_from);
	event->copied_from = NULL;

	/* The copy is an event of its own. */
	error = ce_event_text(&event->uid, new_uid);
	if (error != 0)
		return error;

	/* Succeeded: the event is one's own. */
	return 0;
}

/* Tells whether a group has rules that are read whole. */
static int
copy_rules_readable(
	const struct ce_group *group)
{
	size_t i;

	if (group->rule_count == 0)
		return 0;
	for (i = 0; i < group->rule_count; i++) {
		if (group->rules[i].strange != 0U || group->rule_text[i] == NULL)
			return 0;
	}

	return 1;
}

/*
 * Tells whether a series can only be written as the turns held here: its zone
 * is unknown, or the service spread it or shows it in part and its rule cannot
 * be read.
 */
static int
copy_needs_held(
	const struct ce_group *group)
{
	const struct ce_when *start;
	int readable;
	int series;

	series = group->spread != 0 || group->rule_count != 0 || group->date_count != 0 ||
		 group->turn_count != 0 || group->change_count != 0 || group->gone_count != 0;
	start = &group->master->start;
	if (series != 0 && start->all_day == 0 && start->zone == NULL && start->zone_name[0] != '\0')
		return 1;

	/* A rule that can be read tells the series by itself. */
	readable = copy_rules_readable(group);
	if (readable != 0)
		return 0;

	return group->spread != 0 || group->partly != 0U;
}

/*
 * Makes every time of a group one a file can keep, and drops the turns a
 * service spread when the rule tells them.
 */
static int
copy_times(
	struct ce_group *work)
{
	size_t i;
	int error;

	/* The master and every changed turn. */
	error = copy_event_times(work->master, work->memo);
	for (i = 0; error == 0 && i < work->change_count; i++)
		error = copy_event_times(work->changes[i], work->memo);
	if (error != 0)
		return error;

	/* The rule gives the spread turns; a single event has no name of a turn. */
	for (i = 0; i < work->turn_count; i++)
		ce_event_free(work->turns[i]);
	work->turn_count = 0;
	work->spread = 0;
	work->partly = 0;
	if (work->rule_count == 0 && work->date_count == 0 && work->change_count == 0)
		memset(work->master->original, 0, sizeof(work->master->original));

	/* Succeeded: the times can be written. */
	return 0;
}

/* Makes the start and end of one event ones a file can keep. */
static int
copy_event_times(
	struct ce_event *event,
	int memo)
{
	int64_t start;
	int64_t end;
	int error;

	/* A date keeps its date and no zone; it lasts a day at least. */
	if (event->start.all_day != 0) {
		event->start.zone = NULL;
		event->start.zone_name[0] = '\0';
		event->start.instant = CE_NO_INSTANT;
		event->end.zone = NULL;
		event->end.zone_name[0] = '\0';
		event->end.instant = CE_NO_INSTANT;
		event->end.all_day = 1;
		start = ce_days(event->start.clock.year, event->start.clock.month, event->start.clock.day);
		end = ce_days(event->end.clock.year, event->end.clock.month, event->end.clock.day);
		if (end <= start || memo != 0) {
			event->end.clock = event->start.clock;
			ce_clock_add(&event->end.clock, 1, 0);
		}
		return 0;
	}

	/* A zone nobody knows is written by its moment, in UTC. */
	if (event->start.zone == NULL && event->start.zone_name[0] != '\0') {
		error = copy_to_zone(&event->start, ce_zone_utc(), "UTC");
		if (error != 0)
			return error;
	}
	if (event->end.zone == NULL && event->end.zone_name[0] != '\0') {
		error = copy_to_zone(&event->end, ce_zone_utc(), "UTC");
		if (error != 0)
			return error;
	}

	/* A memo has no end, and an end before the start is the start. */
	start = ce_when_instant(&event->start, ce_zone_utc());
	end = ce_when_instant(&event->end, ce_zone_utc());
	if (end < start || memo != 0)
		event->end = event->start;

	/* Succeeded: the times are known. */
	return 0;
}

/* Puts a timed start or end on a zone's clock, at the same moment. */
static int
copy_to_zone(
	struct ce_when *when,
	const struct ce_zone *zone,
	const char *name)
{
	int64_t instant;
	int east;

	/* Neither a zone nor a moment leaves nothing to go by. */
	if (when->zone == NULL && when->zone_name[0] != '\0' && when->instant == CE_NO_INSTANT)
		return ENOTSUP;

	/* A floating clock is read as the zone's own, so it stays. */
	instant = ce_when_instant(when, zone);
	ce_zone_clock(zone, instant, &when->clock, &east);
	when->zone = zone;
	(void)snprintf(when->zone_name, sizeof(when->zone_name), "%s", name);
	when->instant = instant;

	/* Succeeded: the time is on the zone's clock. */
	return 0;
}

/*
 * Rewrites a series as the turns held here: the first becomes the start, the
 * others added dates, and a turn that says something else a changed turn.
 */
static int
copy_held(
	struct ce_group *work)
{
	const struct ce_when *start;
	const struct ce_zone *zone;
	struct ce_event **held;
	struct ce_event *series;
	char name[CE_ZONE_NAME_ROOM];
	int64_t length;
	size_t count;
	size_t i;
	int error;

	/* The turns held, the removed ones left out. */
	held = calloc(work->change_count + work->turn_count + 1U, sizeof(*held));
	if (held == NULL)
		return ENOMEM;
	count = copy_held_events(work, held);
	if (count == 0) {
		free(held);
		return ENOTSUP;
	}

	/* What the series says, kept aside before any turn is moved. */
	error = ce_event_copy(work->master, &series);
	if (error != 0) {
		free(held);
		return error;
	}
	length = copy_length(series);

	/* The series' clock: UTC for a zone nobody knows, else its own. */
	start = &series->start;
	zone = start->zone;
	(void)snprintf(name, sizeof(name), "%s", start->zone_name);
	if (zone == NULL && name[0] != '\0') {
		zone = ce_zone_utc();
		(void)snprintf(name, sizeof(name), "UTC");
	}

	/* A spread turn leaves its notes to the series. */
	for (i = 0; error == 0 && i < work->turn_count; i++) {
		if (work->turns[i]->notes == NULL)
			error = ce_event_text(&work->turns[i]->notes, series->notes);
	}

	/* Every turn keeps its moment on that clock. */
	for (i = 0; error == 0 && i < count; i++) {
		if (held[i]->start.all_day != 0 || zone == NULL)
			continue;
		error = copy_to_zone(&held[i]->start, zone, name);
		if (error == 0)
			error = copy_to_zone(&held[i]->end, zone, name);
	}
	if (error == 0) {
		qsort(held, count, sizeof(*held), copy_order);
		error = copy_held_fill(work, series, length, held, count, work->master->uid);
	}

	ce_event_free(series);
	free(held);
	if (error != 0)
		return error;

	/* Succeeded: the group is the turns held. */
	return 0;
}

/*
 * Gathers the turns a group holds: the spread and changed ones, or for a
 * series of its own the start and the changed ones.  Gives how many.
 */
static size_t
copy_held_events(
	const struct ce_group *work,
	struct ce_event **held)
{
	char name[CE_NAME_ROOM];
	size_t count;
	size_t i;
	int error;
	int gone;
	int changed;

	/* The start of a series of its own is a turn unless it was taken out. */
	count = 0;
	if (work->spread == 0) {
		error = ce_name_of(&work->master->start.clock, work->master->start.all_day, name);
		if (error != 0)
			name[0] = '\0';
		gone = copy_gone(work, name);
		changed = copy_changed(work, name);
		if (gone == 0 && changed == 0) {
			held[count] = work->master;
			count++;
		}
	}

	/* The changed turns, then the spread ones they do not replace. */
	for (i = 0; i < work->change_count; i++) {
		gone = copy_gone(work, work->changes[i]->original);
		if (gone != 0)
			continue;
		held[count] = work->changes[i];
		count++;
	}
	for (i = 0; i < work->turn_count; i++) {
		gone = copy_gone(work, work->turns[i]->original);
		changed = copy_changed(work, work->turns[i]->original);
		if (gone != 0 || changed != 0)
			continue;
		held[count] = work->turns[i];
		count++;
	}

	return count;
}

/* Tells whether a turn of a name was removed. */
static int
copy_gone(
	const struct ce_group *work,
	const char *name)
{
	size_t i;
	int order;

	if (name[0] == '\0')
		return 0;
	for (i = 0; i < work->gone_count; i++) {
		order = strcmp(work->gone[i], name);
		if (order == 0)
			return 1;
	}

	return 0;
}

/* Tells whether a turn of a name was changed. */
static int
copy_changed(
	const struct ce_group *work,
	const char *name)
{
	size_t i;
	int order;

	if (name[0] == '\0')
		return 0;
	for (i = 0; i < work->change_count; i++) {
		order = strcmp(work->changes[i]->original, name);
		if (order == 0)
			return 1;
	}

	return 0;
}

/* Puts the sorted held turns into the group as a start, dates and changes. */
static int
copy_held_fill(
	struct ce_group *work,
	const struct ce_event *series,
	int64_t length,
	struct ce_event **held,
	size_t count,
	const char *new_uid)
{
	struct ce_event **changes;
	struct ce_event *master;
	struct ce_event *change;
	struct ce_time *dates;
	char name[CE_NAME_ROOM];
	char last[CE_NAME_ROOM];
	struct ce_when start;
	struct ce_when end;
	size_t change_count;
	size_t date_count;
	size_t turns;
	size_t i;
	int differs;
	int same;
	int error;

	dates = calloc(count, sizeof(*dates));
	changes = calloc(count, sizeof(*changes));
	if (dates == NULL || changes == NULL) {
		free(dates);
		free(changes);
		return ENOMEM;
	}

	/* The start is the first turn's time. */
	start = held[0]->start;
	end = held[0]->end;

	/* How many turns are left once the same start counts once. */
	turns = 0;
	memset(last, 0, sizeof(last));
	for (i = 0; i < count; i++) {
		error = ce_name_of(&held[i]->start.clock, held[i]->start.all_day, name);
		if (error != 0)
			continue;
		same = strcmp(name, last);
		if (same == 0)
			continue;
		memcpy(last, name, sizeof(last));
		turns++;
	}

	/* Each turn after the first is a date; one that says else is a change. */
	change_count = 0;
	date_count = 0;
	memset(last, 0, sizeof(last));
	error = 0;
	for (i = 0; error == 0 && i < count; i++) {
		error = ce_name_of(&held[i]->start.clock, held[i]->start.all_day, name);
		if (error != 0) {
			error = 0;
			continue;
		}
		same = strcmp(name, last);
		if (same == 0)
			continue;
		if (last[0] != '\0') {
			dates[date_count] = held[i]->start.clock;
			date_count++;
		}
		memcpy(last, name, sizeof(last));

		differs = copy_differs(series, length, held[i]);
		if (differs == 0 || turns == 1U)
			continue;
		error = ce_event_copy(held[i], &change);
		if (error != 0)
			break;
		changes[change_count] = change;
		change_count++;
		change->source = 0;
		memcpy(change->original, name, sizeof(change->original));
		error = ce_event_text(&change->uid, new_uid);
	}

	/* A single turn says what it says; else the series' words are the master's. */
	master = work->master;
	if (error == 0 && turns == 1U) {
		error = copy_words(master, held[0]);
	} else if (error == 0) {
		error = copy_words(master, series);
	}
	if (error != 0) {
		for (i = 0; i < change_count; i++)
			ce_event_free(changes[i]);
		free(changes);
		free(dates);
		return error;
	}
	master->start = start;
	master->end = end;
	memset(master->original, 0, sizeof(master->original));

	/* The rules, the removed turns and the spread ones are gone. */
	for (i = 0; i < work->rule_count; i++) {
		free(work->rule_text[i]);
		work->rule_text[i] = NULL;
	}
	work->rule_count = 0;
	for (i = 0; i < work->change_count; i++)
		ce_event_free(work->changes[i]);
	free(work->changes);
	for (i = 0; i < work->turn_count; i++)
		ce_event_free(work->turns[i]);
	free(work->turns);
	free(work->dates);
	free(work->gone);
	free(work->gone_source);
	work->changes = changes;
	work->change_count = change_count;
	work->turns = NULL;
	work->turn_count = 0;
	work->dates = dates;
	work->date_count = date_count;
	work->gone = NULL;
	work->gone_source = NULL;
	work->gone_count = 0;
	work->spread = 0;
	work->partly = 0;

	/* Succeeded: the group holds the turns. */
	return 0;
}

/* Tells whether a turn says something else than its series. */
static int
copy_differs(
	const struct ce_event *series,
	int64_t length,
	const struct ce_event *turn)
{
	int64_t own;
	unsigned i;
	int same;

	same = copy_texts_same(series->title, turn->title);
	if (same == 0)
		return 1;
	same = copy_texts_same(series->place, turn->place);
	if (same == 0)
		return 1;
	same = copy_texts_same(series->notes, turn->notes);
	if (same == 0)
		return 1;
	own = copy_length(turn);
	if (own != length)
		return 1;
	if (series->alarm_count != turn->alarm_count)
		return 1;
	for (i = 0; i < series->alarm_count; i++) {
		if (series->alarms[i] != turn->alarms[i])
			return 1;
	}

	return 0;
}

/* Gives how long an event lasts: days for a date, seconds else. */
static int64_t
copy_length(
	const struct ce_event *event)
{
	int64_t start;
	int64_t end;

	if (event->start.all_day != 0) {
		start = ce_days(event->start.clock.year, event->start.clock.month, event->start.clock.day);
		end = ce_days(event->end.clock.year, event->end.clock.month, event->end.clock.day);
		return end - start;
	}
	start = ce_when_instant(&event->start, ce_zone_utc());
	end = ce_when_instant(&event->end, ce_zone_utc());

	return end - start;
}

/* Gives one event the words and alarms of another. */
static int
copy_words(
	struct ce_event *to,
	const struct ce_event *from)
{
	int error;

	if (to == from)
		return 0;
	error = ce_event_text(&to->title, from->title);
	if (error == 0)
		error = ce_event_text(&to->place, from->place);
	if (error == 0)
		error = ce_event_text(&to->notes, from->notes);
	if (error == 0)
		error = ce_event_text(&to->link, from->link);
	if (error != 0)
		return error;
	memcpy(to->alarms, from->alarms, sizeof(to->alarms));
	to->alarm_count = from->alarm_count;
	to->marks = from->marks;
	to->show = from->show;

	/* Succeeded: the words are copied. */
	return 0;
}

/* Orders held turns by their moments. */
static int
copy_order(
	const void *left,
	const void *right)
{
	const struct ce_event *a;
	const struct ce_event *b;
	int64_t first;
	int64_t second;

	a = *(const struct ce_event *const *)left;
	b = *(const struct ce_event *const *)right;
	first = ce_when_instant(&a->start, ce_zone_utc());
	second = ce_when_instant(&b->start, ce_zone_utc());
	if (first < second)
		return -1;
	if (first > second)
		return 1;

	return 0;
}

/* Compares two texts, with a missing text the same as an empty one. */
static int
copy_texts_same(
	const char *a,
	const char *b)
{
	int order;

	if (a == NULL)
		a = "";
	if (b == NULL)
		b = "";
	order = strcmp(a, b);

	return order == 0;
}

/*
 * Writes what differs in the copy over the service's own file, keeping only
 * the series' components.  Any error but ENOMEM says the file cannot be used.
 */
static int
copy_over_raw(
	const struct ce_group *group,
	const struct ce_group *work,
	const char *raw,
	int64_t stamp,
	struct ce_ics **ics)
{
	struct ce_group **list;
	struct ce_group *before;
	struct ce_group *after;
	struct ce_ics *read;
	size_t count;
	size_t i;
	const char *uid;
	int whole;
	int order;
	int error;

	/* The file is read as a file is, and must be whole. */
	*ics = NULL;
	error = ce_ics_read(raw, strlen(raw), &read);
	if (error != 0)
		return error;
	whole = ce_ics_whole(read);
	if (whole == 0) {
		ce_ics_free(read);
		return ENOTSUP;
	}
	error = ce_ics_groups(read, &list, &count);
	if (error != 0) {
		ce_ics_free(read);
		return error;
	}
	if (count == 0) {
		ce_groups_free(list, count);
		ce_ics_free(read);
		return ENOTSUP;
	}

	/* The series of the source's UID, else the first. */
	before = list[0];
	uid = group->master->uid;
	for (i = 0; uid != NULL && i < count; i++) {
		if (list[i]->master->uid == NULL)
			continue;
		order = strcmp(list[i]->master->uid, uid);
		if (order == 0) {
			before = list[i];
			break;
		}
	}

	/* The copy, its components named as the file's, written over the file. */
	error = copy_sources(before, work, &after);
	if (error == 0) {
		error = ce_ics_split(read, before, after, stamp, ics);
		ce_group_free(after);
	}
	ce_groups_free(list, count);
	ce_ics_free(read);
	if (error != 0)
		return error;

	/* Succeeded: the file holds the copy. */
	return 0;
}

/* Gives the copy with its changed and removed turns named as the file's. */
static int
copy_sources(
	const struct ce_group *before,
	const struct ce_group *work,
	struct ce_group **after)
{
	struct ce_group *made;
	size_t i;
	size_t j;
	int order;
	int error;

	*after = NULL;
	error = ce_group_copy(work, &made);
	if (error != 0)
		return error;
	made->memo = before->memo;
	made->master->source = before->master->source;

	/* A changed turn keeps the component of the same name, else it is new. */
	for (i = 0; i < made->change_count; i++) {
		made->changes[i]->source = 0;
		for (j = 0; j < before->change_count; j++) {
			order = strcmp(made->changes[i]->original, before->changes[j]->original);
			if (order == 0)
				made->changes[i]->source = before->changes[j]->source;
		}
	}
	for (i = 0; made->gone_source != NULL && i < made->gone_count; i++) {
		made->gone_source[i] = 0;
		for (j = 0; before->gone_source != NULL && j < before->gone_count; j++) {
			order = strcmp(made->gone[i], before->gone[j]);
			if (order == 0)
				made->gone_source[i] = before->gone_source[j];
		}
	}

	/* Succeeded: the copy is the caller's. */
	*after = made;
	return 0;
}

/*
 * Cleans a made file of the others' lines, names the copy in it, writes it and
 * reads it back against the copy.  The file is released.
 */
static int
copy_finish(
	struct ce_ics *ics,
	const struct ce_group *work,
	const char *new_uid,
	const char *copied_from,
	char **text,
	size_t *length,
	unsigned *lacks)
{
	char *written;
	char *ended;
	size_t size;
	int error;

	error = copy_clean(ce_ics_root(ics), 0, new_uid, copied_from, lacks);
	written = NULL;
	size = 0;
	if (error == 0)
		error = ce_ics_write(ics, &written, &size);
	ce_ics_free(ics);
	if (error != 0)
		return error;

	/* The caller gets a text that ends with a NUL. */
	ended = realloc(written, size + 1U);
	if (ended == NULL) {
		free(written);
		return ENOMEM;
	}
	ended[size] = '\0';
	error = copy_read_back(ended, size, work);
	if (error != 0) {
		free(ended);
		return error;
	}

	/* Succeeded: the text holds the copy. */
	*text = ended;
	*length = size;
	return 0;
}

/*
 * Takes the lines that name others or an online meeting out of every
 * component, and names the copy in every event and memo.
 */
static int
copy_clean(
	struct ce_part *part,
	unsigned depth,
	const char *new_uid,
	const char *copied_from,
	unsigned *lacks)
{
	struct ce_line *line;
	struct ce_line *next;
	struct ce_part *child;
	const char *name;
	const char *part_name;
	int event;
	int memo;
	int goes;
	int people;
	int cut;
	int error;

	/* The lines of this component. */
	cut = (*lacks & CE_COPY_CUT) != 0U;
	for (line = ce_line_next(part, NULL, NULL); line != NULL; line = next) {
		next = ce_line_next(part, NULL, line);
		name = ce_line_name(line);
		goes = copy_name_goes(name);
		if (cut != 0 && goes == 0)
			goes = strcmp(name, "X-ALT-DESC") == 0;
		if (goes == 0)
			continue;
		people = strcmp(name, "ATTENDEE") == 0 || strcmp(name, "ORGANIZER") == 0;
		if (people != 0)
			*lacks |= CE_COPY_PEOPLE;
		ce_line_remove(line);
	}

	/* The event or memo is the copy's. */
	part_name = ce_part_name(part);
	event = strcmp(part_name, "VEVENT");
	memo = strcmp(part_name, "VJOURNAL");
	if (event == 0 || memo == 0) {
		error = copy_marked(part, new_uid, copied_from);
		if (error != 0)
			return error;
	}

	/* The components inside, as deep as a file may go. */
	if (depth >= CE_ICS_DEPTH)
		return 0;
	for (child = ce_part_next(part, NULL, NULL); child != NULL; child = ce_part_next(part, NULL, child)) {
		error = copy_clean(child, depth + 1U, new_uid, copied_from, lacks);
		if (error != 0)
			return error;
	}

	/* Succeeded: nothing of the others is left. */
	return 0;
}

/* Tells whether a line of a name is left out of a copy. */
static int
copy_name_goes(
	const char *name)
{
	static const char *const names[] = { "METHOD", "ATTENDEE", "ORGANIZER", "REQUEST-STATUS", "CONFERENCE", "X-GOOGLE-CONFERENCE" };
	static const char prefix[] = "X-MICROSOFT-";
	size_t i;
	int order;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		order = strcmp(name, names[i]);
		if (order == 0)
			return 1;
	}
	order = strncmp(name, prefix, sizeof(prefix) - 1U);

	return order == 0;
}

/* Names a component as the copy, with the event it came from. */
static int
copy_marked(
	struct ce_part *part,
	const char *new_uid,
	const char *copied_from)
{
	struct ce_line *line;
	struct ce_line *next;
	char *value;
	int error;

	error = ce_part_set(part, "UID", NULL, new_uid);
	if (error != 0)
		return error;

	/* A source without a UID names no event. */
	if (copied_from == NULL || copied_from[0] == '\0') {
		for (line = ce_line_next(part, "X-KEILAND-COPIED-FROM", NULL); line != NULL; line = next) {
			next = ce_line_next(part, "X-KEILAND-COPIED-FROM", line);
			ce_line_remove(line);
		}
		return 0;
	}
	error = ce_text_write(copied_from, &value);
	if (error != 0)
		return error;
	error = ce_part_set(part, "X-KEILAND-COPIED-FROM", NULL, value);
	free(value);
	if (error != 0)
		return error;

	/* Succeeded: the component names both. */
	return 0;
}

/* Reads a written copy again and tells EIO when it does not hold the copy. */
static int
copy_read_back(
	const char *text,
	size_t length,
	const struct ce_group *work)
{
	struct ce_group **list;
	struct ce_group *wanted;
	struct ce_ics *ics;
	size_t count;
	int same;
	int error;

	error = ce_ics_read(text, length, &ics);
	if (error != 0)
		return error;
	error = ce_ics_groups(ics, &list, &count);
	ce_ics_free(ics);
	if (error != 0)
		return error;
	error = ce_group_copy(work, &wanted);
	if (error != 0) {
		ce_groups_free(list, count);
		return error;
	}

	/* What a file does not keep is left out of both sides. */
	same = 0;
	if (count == 1U) {
		copy_normal(wanted);
		copy_normal(list[0]);
		same = ce_group_same(wanted, list[0]);
	}
	ce_group_free(wanted);
	ce_groups_free(list, count);
	if (same == 0)
		return EIO;

	/* Succeeded: the text reads back as the copy. */
	return 0;
}

/* Takes off the marks a written copy does not keep. */
static void
copy_normal(
	struct ce_group *group)
{
	struct ce_event *event;
	size_t i;

	for (i = 0; i <= group->change_count; i++) {
		/* The master first, then each changed turn. */
		event = group->master;
		if (i != 0U)
			event = group->changes[i - 1U];

		event->marks &= ~COPY_UNKEPT_MARKS;
		if (event->alarm_count != 0U)
			event->marks &= ~CE_ALARM_NONE;
	}
}

/*
 * Opens a temporary file of its own beside the file of a copy; one left
 * over is never written over.
 */
static int
copy_temporary(
	const char *folder,
	const char *file,
	char *path,
	size_t room,
	int *fd)
{
	unsigned i;
	int needed;
	int opened;

	/* The plain name first, then numbered ones. */
	for (i = 0; i < COPY_TEMPORARY_MAX; i++) {
		if (i == 0U) {
			needed = snprintf(path, room, "%s/.%s.new", folder, file);
		} else {
			needed = snprintf(path, room, "%s/.%s.new.%u", folder, file, i);
		}
		if (needed < 0 || (size_t)needed >= room)
			return ENAMETOOLONG;
		opened = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
		if (opened >= 0) {
			*fd = opened;
			return 0;
		}
		if (errno != EEXIST)
			return errno;
	}

	/* Every name is taken. */
	return EEXIST;
}

/* Writes the bytes into a file and syncs it. */
static int
copy_fill(
	int fd,
	const char *text,
	size_t length)
{
	ssize_t written;
	size_t done;
	int status;

	/* Writes until everything is in the file. */
	for (done = 0; done < length; done += (size_t)written) {
		written = write(fd, text + done, length - done);
		if (written < 0)
			return errno;
		if (written == 0)
			return EIO;
	}
	status = fsync(fd);
	if (status != 0)
		return errno;

	/* Succeeded: the bytes are on the disk. */
	return 0;
}

/* Tells whether a file holds exactly the bytes; EIO when it does not. */
static int
copy_compare(
	const char *path,
	const char *text,
	size_t length)
{
	char bytes[4096];
	ssize_t got;
	size_t done;
	int error;
	int same;
	int fd;

	/* Reads the file again, as it is on the disk. */
	fd = open(path, O_RDONLY | O_NOFOLLOW);
	if (fd < 0)
		return errno;
	error = 0;
	done = 0;
	for (;;) {
		got = CE_COPY_TEST_READ(fd, bytes, sizeof(bytes));
		if (got < 0) {
			error = errno;
			break;
		}
		if (got == 0)
			break;
		if ((size_t)got > length - done) {
			error = EIO;
			break;
		}
		same = memcmp(bytes, text + done, (size_t)got);
		if (same != 0) {
			error = EIO;
			break;
		}
		done += (size_t)got;
	}
	(void)close(fd);
	if (error != 0)
		return error;
	if (done != length)
		return EIO;

	/* Succeeded: the file holds the copy. */
	return 0;
}

/* Puts a folder's entries on the disk. */
static int
copy_folder_sync(
	const char *folder)
{
	int status;
	int error;
	int fd;

	fd = open(folder, O_RDONLY | O_DIRECTORY);
	if (fd < 0)
		return errno;

	/* A file system that cannot sync a folder says EINVAL. */
	error = 0;
	status = fsync(fd);
	if (status != 0 && errno != EINVAL)
		error = errno;
	(void)close(fd);
	if (error != 0)
		return error;

	/* Succeeded: the folder is on the disk. */
	return 0;
}
