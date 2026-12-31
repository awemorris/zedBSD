/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Makes the changes that wait to be sent from the user's operations
 * (change.h).
 *
 * The series arithmetic is that of event.c: an operation is run on the series
 * as it is shown, and only the fields that came out different are written,
 * with the values they had before.  Added and removed days are not values of
 * a change; they stay with the series, and the new series of a parted one
 * carries those from the cut on.
 */

#include "userland/desktop/calendar/core/change.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/types.h>
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/libonline/json.h"

/* The digits of a stream, and the room of a change's uuid and new object. */
#define CHANGE_STREAM 16U
#define CHANGE_UUID_ROOM 37U
#define CHANGE_OBJECT_ROOM 64U

/* The most rules a series holds, and the fields a change can carry. */
#define CHANGE_RULE_MAX 4U
#define CHANGE_FIELDS 6U

/* The values of one side of a comparison: an event and the rules beside it. */
struct change_side {
	const struct ce_event *event;
	const char *const *rules;	/* without "RRULE:" */
	size_t rule_count;
};

/* One field of a change, in the order it is written, and the edits that may move it. */
struct change_name {
	const char *name;
	unsigned bits;
};

static int change_create(const char *stream, const struct ce_event *event, const char *rule, const struct ce_group *series, const char *from, struct ce_changes *changes);
static int change_target_check(const struct ce_target *target, unsigned reach);
static int change_stream_valid(const char *stream);
static int change_series(const struct ce_group *group);
static const struct ce_event *change_named(const struct ce_group *group, const char *name);
static int change_allowed(const struct ce_event *event, unsigned need);
static unsigned change_needs(unsigned fields);
static int change_uuid(char uuid[CHANGE_UUID_ROOM]);
static void change_series_side(const struct ce_group *group, struct change_side *side);
static int change_field(const struct change_side *side, const char *field, struct mj_value **value);
static int change_differ(const struct change_side *before, const struct change_side *after, unsigned fields, struct mj_value **set, struct mj_value **was);
static int change_event_value(const struct change_side *side, struct mj_value **value);
static int change_days_value(const struct ce_group *made, struct mj_value *event);
static int change_days_attach(struct mj_value *event, const char *key, char (*names)[CE_NAME_ROOM], size_t count);
static int change_day_order(const void *a, const void *b);
static int change_patch_new(struct mj_value **patch);
static int change_attach(struct mj_value *object, const char *key, struct mj_value *value);
static int change_values_patch(const char *original, struct mj_value *set, struct mj_value *was, int tell, struct mj_value **patch);
static int change_rules_value(const struct ce_group *group, struct mj_value **value);
static int change_cut_patch(const char *cut, int part, const struct ce_group *kept, const struct ce_group *group, int tell, struct mj_value **patch);
static int change_put(struct ce_changes *changes, const char *uuid, const char *object, unsigned op, struct mj_value *patch, const char *base, const char *after);
static int change_turn_before(const struct ce_group *group, const char *name, const struct ce_edit *edit, struct ce_group **before);
static int change_edit_one(const struct ce_target *target, const char *name, const struct ce_edit *edit, int tell, const char *uuid, struct ce_changes *changes);
static int change_edit_series(const struct ce_target *target, const struct ce_group *kept, const struct ce_edit *edit, int tell, const char *uuid, struct ce_changes *changes);
static int change_edit_split(const struct ce_target *target, const char *name, const struct ce_group *kept, const struct ce_group *made, const struct ce_edit *edit, int tell, const char *uuid, struct ce_changes *changes);
static int change_split_create(const struct ce_target *target, const char *name, const struct ce_group *made, const char *uuid, struct ce_changes *changes);
static int change_delete_patch(const struct ce_event *master, int tell, struct mj_value **patch);
static int change_again_patch(const struct ol_change *refused, const struct ce_group *now, int tell, struct mj_value **patch);
static int change_was_now(const struct change_side *side, struct mj_value *patch);

/* The fields of a change.  The rules move with the start as well as with the rule. */
static const struct change_name change_names[CHANGE_FIELDS] = {
	{ "title", CE_F_TITLE },
	{ "place", CE_F_PLACE },
	{ "notes", CE_F_NOTES },
	{ "when", CE_F_WHEN },
	{ "rules", CE_F_WHEN | CE_F_RULE },
	{ "alarms", CE_F_ALARMS }
};

/*
 * Makes the change that creates an event in a calendar.
 *
 * The object is a new one of the stream, named after the change's uuid, so
 * that the changes that follow can point at it before the service knows it.
 */
int
ce_change_create(
	const char *stream,
	const struct ce_event *event,
	const char *rule,
	const char *from,
	struct ce_changes *changes)
{
	int error;

	/* The event alone, with no days of a series. */
	error = change_create(stream, event, rule, NULL, from, changes);
	if (error != 0)
		return error;

	/* Succeeded: one change waits to create the event. */
	return 0;
}

/*
 * Makes the change that creates a whole series anew in a calendar.
 *
 * The master and the first rule are made as a new event is, with the added and
 * removed days of the series.  The turns changed on their own are left out.
 */
int
ce_change_create_series(
	const char *stream,
	const struct ce_group *group,
	const char *from,
	struct ce_changes *changes)
{
	const char *rule;
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));

	/* Refuses a series that is missing its master. */
	if (group == NULL || group->master == NULL)
		return EINVAL;

	/* Only the first rule is kept. */
	rule = NULL;
	if (group->rule_count != 0)
		rule = group->rule_text[0];
	error = change_create(stream, group->master, rule, group, from, changes);
	if (error != 0)
		return error;

	/* Succeeded: one change waits to create the series. */
	return 0;
}

/*
 * Makes the changes of an edit of an event.
 *
 * One turn gives a change of that turn; all of a series gives one change of
 * the series; "this and later" from a later turn gives two, the new series
 * first and then the old one cut short.  Nothing is made when nothing differs.
 */
int
ce_change_edit(
	const struct ce_target *target,
	unsigned reach,
	const char *name,
	const struct ce_edit *edit,
	int tell,
	struct ce_changes *changes)
{
	const struct ce_event *seen;
	struct ce_group *kept;
	struct ce_group *made;
	char uuid[CHANGE_UUID_ROOM];
	unsigned need;
	int series;
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));

	/* Refuses a missing or odd argument. */
	if (edit == NULL || edit->event == NULL)
		return EINVAL;
	if ((edit->fields & CE_F_RULE) != 0 && edit->rule == NULL)
		return EINVAL;
	error = change_target_check(target, reach);
	if (error != 0)
		return error;

	/* An event that happens once has only itself. */
	series = change_series(target->group);
	if (series == 0)
		reach = CE_REACH_ALL;
	if (reach != CE_REACH_ALL && (name == NULL || name[0] == '\0'))
		return EINVAL;

	/* The event the user opened says what may be changed. */
	need = change_needs(edit->fields);
	if (reach == CE_REACH_LATER)
		need |= CE_CAN_WHEN;
	seen = target->group->master;
	if (reach == CE_REACH_ONE)
		seen = change_named(target->group, name);
	error = change_allowed(seen, need);
	if (error != 0)
		return error;

	/* A series with cut notes cannot give them to a new series. */
	if (reach == CE_REACH_LATER && (target->group->master->marks & CE_NOTES_CUT) != 0U)
		return ENOTSUP;

	/* The uuid comes first: a new series is named after it. */
	error = change_uuid(uuid);
	if (error != 0)
		return error;

	/* One turn only. */
	if (reach == CE_REACH_ONE) {
		error = change_edit_one(target, name, edit, tell, uuid, changes);
		if (error != 0)
			ce_changes_clear(changes);
		return error;
	}

	/* The series as it would be, parted when "later" starts after its first turn. */
	kept = NULL;
	made = NULL;
	error = ce_group_change(target->group, reach, name, edit, uuid, &kept, &made);
	if (error != 0)
		return error;
	if (made == NULL)
		error = change_edit_series(target, kept, edit, tell, uuid, changes);
	else
		error = change_edit_split(target, name, kept, made, edit, tell, uuid, changes);
	ce_group_free(kept);
	ce_group_free(made);
	if (error != 0) {
		ce_changes_clear(changes);
		return error;
	}

	/* Succeeded: the changes are in order. */
	return 0;
}

/*
 * Makes the change of a removal.
 *
 * "This and later" cuts the series short; from its first turn on it is the
 * removal of the whole series.
 */
int
ce_change_remove(
	const struct ce_target *target,
	unsigned reach,
	const char *name,
	int tell,
	struct ce_changes *changes)
{
	const struct ce_event *seen;
	struct ce_group *kept;
	struct mj_value *patch;
	char uuid[CHANGE_UUID_ROOM];
	unsigned need;
	unsigned op;
	int series;
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));

	/* Refuses a missing or odd argument. */
	error = change_target_check(target, reach);
	if (error != 0)
		return error;

	/* An event that happens once goes whole. */
	series = change_series(target->group);
	if (series == 0)
		reach = CE_REACH_ALL;
	if (reach != CE_REACH_ALL && (name == NULL || name[0] == '\0'))
		return EINVAL;

	/* Cutting a series changes its times; removing needs the word delete. */
	need = CE_CAN_DELETE;
	if (reach == CE_REACH_LATER)
		need = CE_CAN_WHEN;
	seen = target->group->master;
	if (reach == CE_REACH_ONE)
		seen = change_named(target->group, name);
	error = change_allowed(seen, need);
	if (error != 0)
		return error;

	/* What would be left says whether the turn is there and what is cut. */
	kept = NULL;
	if (reach != CE_REACH_ALL) {
		error = ce_group_remove(target->group, reach, name, &kept);
		if (error != 0)
			return error;
	}

	/* Nothing left from the first turn on is the removal of the series. */
	if (reach == CE_REACH_LATER && kept == NULL) {
		error = change_allowed(target->group->master, CE_CAN_DELETE);
		if (error != 0)
			return error;
		reach = CE_REACH_ALL;
	}

	/* One turn, the end of a series, or the whole event. */
	patch = NULL;
	if (reach == CE_REACH_ONE) {
		op = CE_OP_DELETE_ONE;
		error = change_patch_new(&patch);
		if (error == 0)
			error = ol_json_set_text(patch, "original", name);
		if (error == 0)
			error = ol_json_set_integer(patch, "tell", tell != 0);
	} else if (reach == CE_REACH_LATER) {
		op = CE_OP_CHANGE;
		error = change_cut_patch(name, 0, kept, target->group, tell, &patch);
	} else {
		op = CE_OP_DELETE;
		error = change_delete_patch(target->group->master, tell, &patch);
	}
	ce_group_free(kept);
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* Stores it; the store takes the patch. */
	error = change_uuid(uuid);
	if (error != 0) {
		mj_free(patch);
		return error;
	}
	error = change_put(changes, uuid, target->key, op, patch, target->etag, NULL);
	if (error != 0) {
		ce_changes_clear(changes);
		return error;
	}

	/* Succeeded: one change waits to remove. */
	return 0;
}

/* Makes the change of an answer to an invitation, for a series or one turn. */
int
ce_change_answer(
	const struct ce_target *target,
	const char *name,
	unsigned answer,
	int tell,
	struct ce_changes *changes)
{
	static const char *const words[] = { "yes", "maybe", "no" };
	const struct ce_event *seen;
	struct ce_group *turn;
	struct ce_edit probe;
	struct mj_value *patch;
	char uuid[CHANGE_UUID_ROOM];
	int series;
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));

	/* Refuses a missing or odd argument. */
	error = change_target_check(target, CE_REACH_ALL);
	if (error != 0)
		return error;
	if (answer != CE_ANSWER_YES && answer != CE_ANSWER_MAYBE && answer != CE_ANSWER_NO)
		return EINVAL;

	/* An event that happens once has no turn to name. */
	series = change_series(target->group);
	if (series == 0)
		name = NULL;
	if (name != NULL && name[0] == '\0')
		return EINVAL;

	/* The event the user opened says whether it can be answered. */
	seen = target->group->master;
	if (name != NULL)
		seen = change_named(target->group, name);
	error = change_allowed(seen, CE_CAN_ANSWER);
	if (error != 0)
		return error;

	/* A named turn must be one the series has. */
	if (name != NULL) {
		probe.event = target->group->master;
		probe.fields = 0;
		probe.rule = NULL;
		turn = NULL;
		error = change_turn_before(target->group, name, &probe, &turn);
		if (error != 0)
			return error;
		ce_group_free(turn);
	}

	/* The patch says the answer, and the turn when only one is answered. */
	error = change_patch_new(&patch);
	if (error != 0)
		return error;
	if (name != NULL)
		error = ol_json_set_text(patch, "original", name);
	if (error == 0)
		error = ol_json_set_text(patch, "answer", words[answer - CE_ANSWER_YES]);
	if (error == 0)
		error = ol_json_set_integer(patch, "tell", tell != 0);
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* Stores it; the store takes the patch. */
	error = change_uuid(uuid);
	if (error != 0) {
		mj_free(patch);
		return error;
	}
	error = change_put(changes, uuid, target->key, CE_OP_ANSWER, patch, target->etag, NULL);
	if (error != 0) {
		ce_changes_clear(changes);
		return error;
	}

	/* Succeeded: one change waits to answer. */
	return 0;
}

/*
 * Makes a refused change again, against the event as the service has it now:
 * the same patch with what is there now as its was, the etag as its base and
 * a uuid of its own.  It waits for what the refused one waited for.
 */
int
ce_change_again(
	const struct ol_change *refused,
	const struct ce_group *now,
	const char *etag,
	int tell,
	struct ce_changes *changes)
{
	struct mj_value *patch;
	char uuid[CHANGE_UUID_ROOM];
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));
	if (refused == NULL || refused->patch == NULL || refused->object == NULL || now == NULL || now->master == NULL)
		return EINVAL;

	/* Only a change or removal is made against what is there. */
	if (refused->op != CE_OP_CHANGE && refused->op != CE_OP_CHANGE_ONE && refused->op != CE_OP_DELETE && refused->op != CE_OP_DELETE_ONE)
		return ENOTSUP;

	/* The patch against now. */
	patch = NULL;
	error = change_again_patch(refused, now, tell, &patch);
	if (error != 0)
		return error;

	/* Stores it; the store takes the patch. */
	error = change_uuid(uuid);
	if (error != 0) {
		mj_free(patch);
		return error;
	}
	error = change_put(changes, uuid, refused->object, refused->op, patch, etag, NULL);
	if (error != 0) {
		ce_changes_clear(changes);
		return error;
	}
	memcpy(changes->change[0].after, refused->after, sizeof(changes->change[0].after));

	/* Succeeded: the change waits to be sent. */
	return 0;
}

/* Releases what the changes hold and leaves none. */
void
ce_changes_clear(
	struct ce_changes *changes)
{
	size_t at;

	/* A missing set holds nothing. */
	if (changes == NULL)
		return;

	/* Each change releases its own parts and is zeroed. */
	for (at = 0; at < sizeof(changes->change) / sizeof(changes->change[0]); at++)
		ol_change_clear(&changes->change[at]);
	changes->count = 0;
	changes->lost = 0;
}

/* Makes the creation of an event, with the days of its series when one is given. */
static int
change_create(
	const char *stream,
	const struct ce_event *event,
	const char *rule,
	const struct ce_group *series,
	const char *from,
	struct ce_changes *changes)
{
	struct change_side side;
	struct mj_value *patch;
	struct mj_value *value;
	char object[CHANGE_OBJECT_ROOM];
	char uuid[CHANGE_UUID_ROOM];
	int valid;
	int order;
	int error;

	/* Empties the output before anything else. */
	if (changes == NULL)
		return EINVAL;
	memset(changes, 0, sizeof(*changes));

	/* Refuses a missing or odd argument. */
	if (stream == NULL || event == NULL)
		return EINVAL;
	valid = change_stream_valid(stream);
	if (valid == 0 || stream[CHANGE_STREAM] != '\0')
		return EINVAL;
	if (from != NULL) {
		order = strcmp(from, "copy");
		if (order != 0)
			return EINVAL;
	}

	/* The new object is named after the change. */
	error = change_uuid(uuid);
	if (error != 0)
		return error;
	snprintf(object, sizeof(object), "i/%s/new-%s", stream, uuid);

	/* The event's six values, with the one rule it was given. */
	side.event = event;
	side.rules = &rule;
	side.rule_count = 0;
	if (rule != NULL && rule[0] != '\0')
		side.rule_count = 1;
	error = change_event_value(&side, &value);
	if (error != 0)
		return error;

	/* A series with a rule keeps its added and removed days. */
	if (series != NULL && side.rule_count != 0) {
		error = change_days_value(series, value);
		if (error != 0) {
			mj_free(value);
			return error;
		}
	}

	/* The patch says which calendar it goes into. */
	error = change_patch_new(&patch);
	if (error != 0) {
		mj_free(value);
		return error;
	}
	error = ol_json_set_text(patch, "stream", stream);
	if (error != 0) {
		mj_free(value);
		mj_free(patch);
		return error;
	}
	error = change_attach(patch, "event", value);
	if (error == 0 && from != NULL)
		error = ol_json_set_text(patch, "from", from);
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* Stores it; the store takes the patch. */
	error = change_put(changes, uuid, object, CE_OP_CREATE, patch, NULL, NULL);
	if (error != 0) {
		ce_changes_clear(changes);
		return error;
	}

	/* Succeeded: one change waits to create the event. */
	return 0;
}

/* Refuses a target that cannot be named, or a reach that is none of the three. */
static int
change_target_check(
	const struct ce_target *target,
	unsigned reach)
{
	const char *key;
	int valid;

	/* The series and its key must be there. */
	if (target == NULL || target->group == NULL || target->group->master == NULL || target->key == NULL)
		return EINVAL;
	if (reach != CE_REACH_ONE && reach != CE_REACH_LATER && reach != CE_REACH_ALL)
		return EINVAL;

	/* The key is i/<stream>/<id> with an id that is not empty. */
	key = target->key;
	if (key[0] != 'i' || key[1] != '/')
		return EINVAL;
	valid = change_stream_valid(key + 2);
	if (valid == 0 || key[2 + CHANGE_STREAM] != '/' || key[3 + CHANGE_STREAM] == '\0')
		return EINVAL;

	/* Succeeded: the target can be used. */
	return 0;
}

/* Tells whether a text starts with the digits of a stream. */
static int
change_stream_valid(
	const char *stream)
{
	size_t at;

	/* A stream is lowercase hexadecimal digits. */
	for (at = 0; at < CHANGE_STREAM; at++) {
		if (stream[at] >= '0' && stream[at] <= '9')
			continue;
		if (stream[at] >= 'a' && stream[at] <= 'f')
			continue;
		return 0;
	}

	/* Succeeded: there are enough of them. */
	return 1;
}

/* Tells whether an event repeats. */
static int
change_series(
	const struct ce_group *group)
{
	/* A rule, an added day or a spreading makes a series. */
	if (group->rule_count != 0 || group->date_count != 0 || group->spread != 0)
		return 1;

	/* The event happens once. */
	return 0;
}

/* Gives the changed turn of a name, or the master when there is none. */
static const struct ce_event *
change_named(
	const struct ce_group *group,
	const char *name)
{
	size_t at;
	int order;

	/* Looks among the changed turns. */
	for (at = 0; at < group->change_count; at++) {
		order = strcmp(group->changes[at]->original, name);
		if (order == 0)
			return group->changes[at];
	}

	/* The turn says what the master says. */
	return group->master;
}

/* Refuses an event that does not allow everything needed. */
static int
change_allowed(
	const struct ce_event *event,
	unsigned need)
{
	/* Every word asked for must be there. */
	if ((event->can & need) != need)
		return EACCES;

	/* Succeeded: it is allowed. */
	return 0;
}

/* Gives the words an edit of some fields needs. */
static unsigned
change_needs(
	unsigned fields)
{
	unsigned need;

	/* The title and the place need the word change. */
	need = 0;
	if ((fields & (CE_F_TITLE | CE_F_PLACE)) != 0U)
		need |= CE_CAN_CHANGE;

	/* The notes have a word of their own, and so do the alarms. */
	if ((fields & CE_F_NOTES) != 0U)
		need |= CE_CAN_NOTES;
	if ((fields & CE_F_ALARMS) != 0U)
		need |= CE_CAN_ALARM;

	/* The times and the repetition are both "when". */
	if ((fields & (CE_F_WHEN | CE_F_RULE)) != 0U)
		need |= CE_CAN_WHEN;

	/* Succeeded: the words. */
	return need;
}

/* Writes a new random uuid. */
static int
change_uuid(
	char uuid[CHANGE_UUID_ROOM])
{
	unsigned char bytes[16];
	size_t done;
	ssize_t got;
	int error;

	/* Fills the bytes, going on after a short read or a signal. */
	done = 0;
	while (done < sizeof(bytes)) {
		got = getrandom(bytes + done, sizeof(bytes) - done, 0U);
		if (got < 0) {
			error = errno;
			if (error == EINTR)
				continue;
			return error;
		}
		done += (size_t)got;
	}

	/* Marks it as a random uuid of version 4. */
	bytes[6] = (unsigned char)((bytes[6] & 0x0fU) | 0x40U);
	bytes[8] = (unsigned char)((bytes[8] & 0x3fU) | 0x80U);
	snprintf(uuid, CHANGE_UUID_ROOM, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
		bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
		bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);

	/* Succeeded: the uuid is written. */
	return 0;
}

/* Describes the master of a series and its rules as one side. */
static void
change_series_side(
	const struct ce_group *group,
	struct change_side *side)
{
	side->event = group->master;
	side->rules = (const char *const *)group->rule_text;
	side->rule_count = group->rule_count;
}

/* Gives the value of one field of a side, with the rules as their lines. */
static int
change_field(
	const struct change_side *side,
	const char *field,
	struct mj_value **value)
{
	const char *lines[CHANGE_RULE_MAX];
	char *owned[CHANGE_RULE_MAX];
	size_t length;
	size_t count;
	size_t at;
	int error;

	/* Writes each rule as its line of iCalendar. */
	error = 0;
	count = 0;
	for (at = 0; at < side->rule_count && at < CHANGE_RULE_MAX; at++) {
		length = strlen(side->rules[at]);
		owned[at] = malloc(length + sizeof("RRULE:"));
		if (owned[at] == NULL) {
			error = ENOMEM;
			break;
		}
		memcpy(owned[at], "RRULE:", 6);
		memcpy(owned[at] + 6, side->rules[at], length + 1);
		lines[at] = owned[at];
		count = at + 1;
	}

	/* The value is made as a comparison reads it. */
	if (error == 0)
		error = ce_field_value(side->event, lines, count, field, value);
	for (at = 0; at < count; at++)
		free(owned[at]);
	if (error != 0)
		return error;

	/* Succeeded: the value is the caller's. */
	return 0;
}

/*
 * Makes the new and the old values of the fields an edit moved and that came
 * out different.  set and was are NULL when none did.
 */
static int
change_differ(
	const struct change_side *before,
	const struct change_side *after,
	unsigned fields,
	struct mj_value **set,
	struct mj_value **was)
{
	struct mj_value *new_values;
	struct mj_value *old_values;
	struct mj_value *old;
	struct mj_value *new;
	const struct change_name *field;
	size_t at;
	size_t found;
	int same;
	int error;

	/* Makes the two objects the values go into. */
	*set = NULL;
	*was = NULL;
	new_values = mj_new(MJ_OBJECT);
	old_values = mj_new(MJ_OBJECT);
	if (new_values == NULL || old_values == NULL) {
		mj_free(new_values);
		mj_free(old_values);
		return ENOMEM;
	}

	/* Looks at each field the edit may have moved. */
	error = 0;
	found = 0;
	for (at = 0; at < CHANGE_FIELDS && error == 0; at++) {
		field = &change_names[at];
		if ((fields & field->bits) == 0U)
			continue;
		old = NULL;
		new = NULL;
		error = change_field(before, field->name, &old);
		if (error == 0)
			error = change_field(after, field->name, &new);
		same = 0;
		if (error == 0)
			error = ce_field_same(field->name, old, &before->event->start.clock, new, &after->event->start.clock, &same);
		if (error != 0 || same != 0) {
			mj_free(old);
			mj_free(new);
			continue;
		}

		/* The value changed: it is carried with the one it had. */
		error = change_attach(new_values, field->name, new);
		if (error != 0) {
			mj_free(old);
			continue;
		}
		error = change_attach(old_values, field->name, old);
		found++;
	}

	/* A failure, or nothing different, leaves neither. */
	if (error != 0 || found == 0) {
		mj_free(new_values);
		mj_free(old_values);
		return error;
	}
	*set = new_values;
	*was = old_values;

	/* Succeeded: the caller owns both. */
	return 0;
}

/* Makes the six values of an event as a creation carries them. */
static int
change_event_value(
	const struct change_side *side,
	struct mj_value **value)
{
	struct mj_value *object;
	struct mj_value *field;
	size_t at;
	int error;

	/* Every field is written, empty ones too. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	for (at = 0; at < CHANGE_FIELDS; at++) {
		error = change_field(side, change_names[at].name, &field);
		if (error == 0)
			error = change_attach(object, change_names[at].name, field);
		if (error != 0) {
			mj_free(object);
			return error;
		}
	}
	*value = object;

	/* Succeeded: the caller owns the object. */
	return 0;
}

/*
 * Adds the added days of a series as "dates" and its removed days as "gone"
 * to the event of a creation, each only when there are some.
 */
static int
change_days_value(
	const struct ce_group *made,
	struct mj_value *event)
{
	char (*names)[CE_NAME_ROOM];
	size_t at;
	int error;

	/* The added days are named by the clock of the series. */
	if (made->date_count != 0) {
		names = calloc(made->date_count, sizeof(*names));
		if (names == NULL)
			return ENOMEM;
		error = 0;
		for (at = 0; at < made->date_count && error == 0; at++)
			error = ce_name_of(&made->dates[at], made->master->start.all_day, names[at]);
		if (error == 0)
			error = change_days_attach(event, "dates", names, made->date_count);
		free(names);
		if (error != 0)
			return error;
	}

	/* The removed days are names already. */
	if (made->gone_count != 0) {
		names = calloc(made->gone_count, sizeof(*names));
		if (names == NULL)
			return ENOMEM;
		memcpy(names, made->gone, made->gone_count * sizeof(*names));
		error = change_days_attach(event, "gone", names, made->gone_count);
		free(names);
		if (error != 0)
			return error;
	}

	/* Succeeded: the days are in the event. */
	return 0;
}

/* Puts the names, in time order, into an object as an array. */
static int
change_days_attach(
	struct mj_value *event,
	const char *key,
	char (*names)[CE_NAME_ROOM],
	size_t count)
{
	struct mj_value *array;
	struct mj_value *name;
	size_t at;
	int error;

	/* Names of one kind sort by their letters as by their times. */
	qsort(names, count, sizeof(*names), change_day_order);

	/* Makes one string of each name. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;
	for (at = 0; at < count; at++) {
		name = mj_new(MJ_STRING);
		if (name == NULL) {
			mj_free(array);
			return ENOMEM;
		}
		name->text = strdup(names[at]);
		mj_append(array, name);
		if (name->text == NULL) {
			mj_free(array);
			return ENOMEM;
		}
	}
	error = change_attach(event, key, array);
	if (error != 0)
		return error;

	/* Succeeded: the event owns the array. */
	return 0;
}

/* Orders two names of days. */
static int
change_day_order(
	const void *a,
	const void *b)
{
	int order;

	order = strcmp(a, b);
	return order;
}

/* Makes a patch that holds only its version. */
static int
change_patch_new(
	struct mj_value **patch)
{
	struct mj_value *object;
	int error;

	/* Every patch says which form it has. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = ol_json_set_integer(object, "v", 1);
	if (error != 0) {
		mj_free(object);
		return error;
	}
	*patch = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Adds a value to an object, releasing it when it cannot be added. */
static int
change_attach(
	struct mj_value *object,
	const char *key,
	struct mj_value *value)
{
	int error;

	error = mj_attach(object, key, value);
	if (error != 0) {
		mj_free(value);
		return error;
	}

	/* Succeeded: the object owns the value. */
	return 0;
}

/*
 * Makes the patch of new and old values, of one turn when original is not
 * NULL.  set and was are taken.
 */
static int
change_values_patch(
	const char *original,
	struct mj_value *set,
	struct mj_value *was,
	int tell,
	struct mj_value **patch)
{
	struct mj_value *object;
	int error;

	/* The members are written in the order the form names them. */
	error = change_patch_new(&object);
	if (error != 0) {
		mj_free(set);
		mj_free(was);
		return error;
	}
	if (original != NULL)
		error = ol_json_set_text(object, "original", original);
	if (error == 0) {
		error = change_attach(object, "set", set);
		set = NULL;
	}
	if (error == 0) {
		error = change_attach(object, "was", was);
		was = NULL;
	}
	if (error == 0)
		error = ol_json_set_integer(object, "tell", tell != 0);
	if (error != 0) {
		mj_free(set);
		mj_free(was);
		mj_free(object);
		return error;
	}
	*patch = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Makes {"rules"} of the lines of a series. */
static int
change_rules_value(
	const struct ce_group *group,
	struct mj_value **value)
{
	struct change_side side;
	struct mj_value *object;
	struct mj_value *rules;
	int error;

	/* Reads the lines of the series. */
	change_series_side(group, &side);
	error = change_field(&side, "rules", &rules);
	if (error != 0)
		return error;

	/* Puts them into an object of their own. */
	object = mj_new(MJ_OBJECT);
	if (object == NULL) {
		mj_free(rules);
		return ENOMEM;
	}
	error = change_attach(object, "rules", rules);
	if (error != 0) {
		mj_free(object);
		return error;
	}
	*value = object;

	/* Succeeded: the caller owns the object. */
	return 0;
}

/*
 * Makes the patch that cuts a series at a turn: no turn from cut on is left.
 * part is set when a new series takes what is cut away.
 */
static int
change_cut_patch(
	const char *cut,
	int part,
	const struct ce_group *kept,
	const struct ce_group *group,
	int tell,
	struct mj_value **patch)
{
	struct mj_value *object;
	struct mj_value *set;
	struct mj_value *was;
	int error;

	/* The rules that are left and those that were. */
	error = change_rules_value(kept, &set);
	if (error != 0)
		return error;
	error = change_rules_value(group, &was);
	if (error != 0) {
		mj_free(set);
		return error;
	}

	/* The members are written in the order the form names them. */
	error = change_patch_new(&object);
	if (error != 0) {
		mj_free(set);
		mj_free(was);
		return error;
	}
	if (part != 0)
		error = ol_json_set_integer(object, "part", part);
	if (error == 0)
		error = ol_json_set_text(object, "cut", cut);
	if (error == 0) {
		error = change_attach(object, "set", set);
		set = NULL;
	}
	if (error == 0) {
		error = change_attach(object, "was", was);
		was = NULL;
	}
	if (error == 0)
		error = ol_json_set_integer(object, "tell", tell != 0);
	if (error != 0) {
		mj_free(set);
		mj_free(was);
		mj_free(object);
		return error;
	}
	*patch = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/*
 * Adds a change to the set.  The patch is taken, also on an error.  after,
 * when not NULL, is the change that must be settled first.
 */
static int
change_put(
	struct ce_changes *changes,
	const char *uuid,
	const char *object,
	unsigned op,
	struct mj_value *patch,
	const char *base,
	const char *after)
{
	struct ol_change *change;
	char *text;
	size_t length;
	int error;

	/* A patch the queue would refuse is refused here. */
	text = NULL;
	length = 0;
	error = ol_json_write(patch, &text, &length);
	free(text);
	if (error == 0 && length > OL_QUEUE_PATCH_MAX)
		error = EMSGSIZE;
	if (error != 0) {
		mj_free(patch);
		return error;
	}

	/* The set owns the patch from here, so clearing it releases it. */
	change = &changes->change[changes->count];
	change->patch = patch;
	change->op = op;
	memcpy(change->uuid, uuid, CHANGE_UUID_ROOM);
	changes->count++;

	/* Copies what the change is on and what it was made from. */
	change->object = strdup(object);
	if (change->object == NULL)
		return ENOMEM;
	if (base != NULL) {
		change->base = strdup(base);
		if (change->base == NULL)
			return ENOMEM;
	}
	if (after != NULL)
		snprintf(change->after[0], sizeof(change->after[0]), "%s", after);

	/* Succeeded: the change is stored. */
	return 0;
}

/* Makes a series in which the named turn is a changed turn of its own. */
static int
change_turn_before(
	const struct ce_group *group,
	const char *name,
	const struct ce_edit *edit,
	struct ce_group **before)
{
	struct ce_edit probe;
	struct ce_group *kept;
	struct ce_group *made;
	int error;

	/* An edit of no field leaves the values and makes the turn. */
	probe = *edit;
	probe.fields = 0;
	probe.rule = NULL;
	kept = NULL;
	made = NULL;
	error = ce_group_change(group, CE_REACH_ONE, name, &probe, NULL, &kept, &made);
	if (error != 0)
		return error;
	ce_group_free(made);
	*before = kept;

	/* Succeeded: the caller owns the series. */
	return 0;
}

/* Makes the change of one turn. */
static int
change_edit_one(
	const struct ce_target *target,
	const char *name,
	const struct ce_edit *edit,
	int tell,
	const char *uuid,
	struct ce_changes *changes)
{
	struct change_side old;
	struct change_side new;
	struct ce_group *before;
	struct ce_group *kept;
	struct ce_group *made;
	struct mj_value *set;
	struct mj_value *was;
	struct mj_value *patch;
	int error;

	/* The turn as it is, and as it would be. */
	before = NULL;
	error = change_turn_before(target->group, name, edit, &before);
	if (error != 0)
		return error;
	kept = NULL;
	made = NULL;
	error = ce_group_change(target->group, CE_REACH_ONE, name, edit, NULL, &kept, &made);
	if (error != 0) {
		ce_group_free(before);
		return error;
	}
	ce_group_free(made);

	/* A turn has no rules of its own. */
	old.event = change_named(before, name);
	old.rules = NULL;
	old.rule_count = 0;
	new.event = change_named(kept, name);
	new.rules = NULL;
	new.rule_count = 0;
	error = change_differ(&old, &new, edit->fields, &set, &was);
	ce_group_free(before);
	ce_group_free(kept);
	if (error != 0)
		return error;

	/* Nothing differs: there is nothing to send. */
	if (set == NULL)
		return 0;

	/* The change is of the series' key, so that the queue keeps their order. */
	error = change_values_patch(name, set, was, tell, &patch);
	if (error != 0)
		return error;
	error = change_put(changes, uuid, target->key, CE_OP_CHANGE_ONE, patch, target->etag, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the turn waits to be changed. */
	return 0;
}

/* Makes the change of a whole event or series. */
static int
change_edit_series(
	const struct ce_target *target,
	const struct ce_group *kept,
	const struct ce_edit *edit,
	int tell,
	const char *uuid,
	struct ce_changes *changes)
{
	struct change_side old;
	struct change_side new;
	struct mj_value *set;
	struct mj_value *was;
	struct mj_value *patch;
	const struct mj_value *rules;
	int error;

	/* Added days alone cannot be made to stop repeating through a rule. */
	if ((edit->fields & CE_F_RULE) != 0U && edit->rule[0] == '\0' && target->group->rule_count == 0 && target->group->date_count != 0)
		return ENOTSUP;

	/* The master and the rules before and after. */
	change_series_side(target->group, &old);
	change_series_side(kept, &new);
	error = change_differ(&old, &new, edit->fields, &set, &was);
	if (error != 0)
		return error;

	/* Nothing differs: there is nothing to send. */
	if (set == NULL)
		return 0;

	/* More than one rule cannot be written back as a changed rule. */
	rules = mj_get(set, "rules");
	if (rules != NULL && (target->group->rule_count >= 2 || kept->rule_count >= 2)) {
		mj_free(set);
		mj_free(was);
		return ENOTSUP;
	}

	/* The change of the series. */
	error = change_values_patch(NULL, set, was, tell, &patch);
	if (error != 0)
		return error;
	error = change_put(changes, uuid, target->key, CE_OP_CHANGE, patch, target->etag, NULL);
	if (error != 0)
		return error;

	/* Succeeded: the series waits to be changed. */
	return 0;
}

/*
 * Makes the two changes of a series parted at a turn: the new series first,
 * and after it the old one cut short.
 */
static int
change_edit_split(
	const struct ce_target *target,
	const char *name,
	const struct ce_group *kept,
	const struct ce_group *made,
	const struct ce_edit *edit,
	int tell,
	const char *uuid,
	struct ce_changes *changes)
{
	struct change_side old;
	struct change_side new;
	struct ce_group *before;
	struct mj_value *set;
	struct mj_value *was;
	struct mj_value *patch;
	char second[CHANGE_UUID_ROOM];
	int same;
	int error;

	/* The opened turn as it is shows whether the edit asks for anything. */
	before = NULL;
	error = change_turn_before(target->group, name, edit, &before);
	if (error != 0)
		return error;
	change_series_side(target->group, &old);
	old.event = change_named(before, name);
	new = old;
	new.event = edit->event;
	if ((edit->fields & CE_F_RULE) != 0U) {
		new.rules = &edit->rule;
		new.rule_count = 0;
		if (edit->rule[0] != '\0')
			new.rule_count = 1;
	}
	error = change_differ(&old, &new, edit->fields, &set, &was);
	ce_group_free(before);
	if (error != 0)
		return error;
	same = set == NULL;
	mj_free(set);
	mj_free(was);
	if (same != 0)
		return 0;

	/* The new series comes first: stopping here leaves turns twice, not none. */
	error = change_split_create(target, name, made, uuid, changes);
	if (error != 0)
		return error;

	/* The old series is cut once the new one is stored. */
	error = change_cut_patch(name, 1, kept, target->group, tell, &patch);
	if (error != 0)
		return error;
	error = change_uuid(second);
	if (error != 0) {
		mj_free(patch);
		return error;
	}
	error = change_put(changes, second, target->key, CE_OP_CHANGE, patch, target->etag, uuid);
	if (error != 0)
		return error;

	/* The turns changed on their own are not carried to the new series. */
	changes->lost = made->change_count;

	/* Succeeded: both changes wait. */
	return 0;
}

/* Makes the creation of the new series of a parted series. */
static int
change_split_create(
	const struct ce_target *target,
	const char *name,
	const struct ce_group *made,
	const char *uuid,
	struct ce_changes *changes)
{
	struct change_side side;
	struct mj_value *patch;
	struct mj_value *value;
	struct mj_value *of;
	char stream[CHANGE_STREAM + 1];
	char object[CHANGE_OBJECT_ROOM];
	int error;

	/* The new series goes into the calendar of the old one. */
	memcpy(stream, target->key + 2, CHANGE_STREAM);
	stream[CHANGE_STREAM] = '\0';
	snprintf(object, sizeof(object), "i/%s/new-%s", stream, uuid);

	/* The six values of the new series and where it came from. */
	change_series_side(made, &side);
	error = change_event_value(&side, &value);
	if (error != 0)
		return error;

	/* Its added and removed days go with it. */
	error = change_days_value(made, value);
	if (error != 0) {
		mj_free(value);
		return error;
	}
	of = mj_new(MJ_OBJECT);
	if (of == NULL) {
		mj_free(value);
		return ENOMEM;
	}
	error = ol_json_set_text(of, "key", target->key);
	if (error == 0)
		error = ol_json_set_text(of, "original", name);
	if (error != 0) {
		mj_free(value);
		mj_free(of);
		return error;
	}

	/* The members are written in the order the form names them. */
	patch = NULL;
	error = change_patch_new(&patch);
	if (error == 0)
		error = ol_json_set_text(patch, "stream", stream);
	if (error != 0) {
		mj_free(value);
		mj_free(of);
		mj_free(patch);
		return error;
	}
	error = change_attach(patch, "event", value);
	if (error == 0)
		error = ol_json_set_text(patch, "from", "split");
	if (error == 0) {
		error = change_attach(patch, "of", of);
		of = NULL;
	}
	if (error != 0) {
		mj_free(of);
		mj_free(patch);
		return error;
	}

	/* It waits for the last change of the old series. */
	error = change_put(changes, uuid, object, CE_OP_CREATE, patch, NULL, target->last);
	if (error != 0)
		return error;

	/* Succeeded: the creation is stored. */
	return 0;
}

/* Makes the patch of the removal of a whole event: what it was. */
static int
change_delete_patch(
	const struct ce_event *master,
	int tell,
	struct mj_value **patch)
{
	struct mj_value *object;
	struct mj_value *was;
	struct mj_value *start;
	const char *title;
	int error;

	/* The title and the start say which event was meant. */
	title = master->title;
	if (title == NULL)
		title = "";
	was = mj_new(MJ_OBJECT);
	if (was == NULL)
		return ENOMEM;
	error = ol_json_set_text(was, "title", title);
	if (error == 0)
		error = ce_when_to_json(&master->start, &start);
	if (error == 0)
		error = change_attach(was, "start", start);
	if (error != 0) {
		mj_free(was);
		return error;
	}

	/* The members are written in the order the form names them. */
	error = change_patch_new(&object);
	if (error != 0) {
		mj_free(was);
		return error;
	}
	error = change_attach(object, "was", was);
	if (error == 0)
		error = ol_json_set_integer(object, "tell", tell != 0);
	if (error != 0) {
		mj_free(object);
		return error;
	}
	*patch = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/*
 * The patch of a refused change against the event as it is now; ENOENT when
 * the one turn it is of is no more.
 */
static int
change_again_patch(
	const struct ol_change *refused,
	const struct ce_group *now,
	int tell,
	struct mj_value **patch)
{
	struct change_side side;
	struct ce_group *turn;
	struct ce_edit probe;
	struct mj_value *copy;
	const char *original;
	char *text;
	size_t length;
	int series;
	int one;
	int error;

	/* A removal of the whole event says what is there now. */
	if (refused->op == CE_OP_DELETE) {
		error = change_delete_patch(now->master, tell, patch);
		return error;
	}

	/* A copy of the patch: the refused one is left as it was. */
	text = NULL;
	length = 0;
	error = ol_json_write(refused->patch, &text, &length);
	if (error != 0)
		return error;
	copy = NULL;
	error = ol_json_parse(text, length, &copy);
	free(text);
	if (error != 0)
		return error;

	/* The turn it is of, where it is of one. */
	turn = NULL;
	one = refused->op == CE_OP_CHANGE_ONE || refused->op == CE_OP_DELETE_ONE;
	change_series_side(now, &side);
	if (one) {
		original = ol_json_text(copy, "original");
		series = change_series(now);
		if (original == NULL) {
			error = EINVAL;
		} else if (series == 0) {
			error = ENOENT;
		} else {
			probe.event = now->master;
			probe.fields = 0;
			probe.rule = NULL;
			error = change_turn_before(now, original, &probe, &turn);
		}
		if (error == 0)
			side.event = change_named(turn, original);
	}

	/* What is there now is what the change was made from. */
	if (error == 0 && refused->op != CE_OP_DELETE_ONE)
		error = change_was_now(&side, copy);
	ce_group_free(turn);
	if (error == 0)
		error = ol_json_set_integer(copy, "tell", tell != 0);
	if (error != 0) {
		mj_free(copy);
		return error;
	}
	*patch = copy;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Makes a change's was hold what the side has now for each field the change sets. */
static int
change_was_now(
	const struct change_side *side,
	struct mj_value *patch)
{
	struct mj_value *set;
	struct mj_value *was;
	struct mj_value *fresh;
	struct mj_value *field;
	struct mj_value *value;
	int error;

	set = mj_get(patch, "set");
	was = mj_get(patch, "was");
	if (set == NULL || was == NULL)
		return EINVAL;

	fresh = mj_new(MJ_OBJECT);
	if (fresh == NULL)
		return ENOMEM;
	for (field = set->child; field != NULL; field = field->next) {
		error = change_field(side, field->key, &value);
		if (error == 0)
			error = change_attach(fresh, field->key, value);
		if (error != 0) {
			mj_free(fresh);
			return error;
		}
	}

	/* The new members take the old ones' place, keeping the order of the patch. */
	mj_free(was->child);
	was->child = fresh->child;
	was->tail = fresh->tail;
	fresh->child = NULL;
	fresh->tail = NULL;
	mj_free(fresh);

	/* Succeeded: was says what is there. */
	return 0;
}
