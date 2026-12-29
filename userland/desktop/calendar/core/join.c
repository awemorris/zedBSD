/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Joins two waiting changes of an event (join.h).
 *
 * Only three pairs join: a change into a creation, two changes of a series and
 * two changes of the same turn.  A removal and an answer are kept apart so
 * that a choice to tell the others, or not, stays with what it was made for,
 * and a change that waits for another or cuts a series is never joined, so
 * that the order that keeps turns from being lost stays.  A creation with
 * added or removed days takes no new time or rule: the days would be left
 * where they were.  The new patch is built aside and put in only when all of
 * it is made.
 */

#include "userland/desktop/calendar/core/join.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include "userland/desktop/calendar/core/compare.h"
#include "userland/desktop/libonline/json.h"

/* The places of the fields that matter together, and how many fields there are. */
#define JOIN_WHEN 3U
#define JOIN_RULES 4U
#define JOIN_FIELDS 6U

/* The values of the two changes for one field, borrowed from their patches. */
struct join_field {
	struct mj_value *new;	/* what is to be there */
	struct mj_value *old;	/* what was there before both, or NULL when not known */
	int back;		/* the new value is the old one again */
};

/* The fields of a change, in the order they are written. */
static const char *const join_names[JOIN_FIELDS] = {
	"title",
	"place",
	"notes",
	"when",
	"rules",
	"alarms"
};

static int join_refused(const struct ol_change *earlier, const struct ol_change *later);
static int join_days_refused(struct mj_value *earlier, struct mj_value *later);
static int join_copy(const struct mj_value *from, struct mj_value **copy);
static int join_attach_copy(struct mj_value *object, const char *key, const struct mj_value *from);
static int join_creation(struct mj_value *earlier, struct mj_value *later, struct mj_value **patch);
static int join_event(struct mj_value *event, struct mj_value *set, struct mj_value **joined);
static int join_values(struct mj_value *earlier, struct mj_value *later, struct mj_value **patch);
static int join_fields(struct mj_value *earlier, struct mj_value *later, struct join_field *fields);
static int join_known(struct mj_value *set);
static int join_start(struct mj_value *when, struct ce_time *clock, int *known);
static int join_back(struct join_field *fields);
static int join_write(const char *original, const struct join_field *fields, int tell, struct mj_value **patch);
static int join_side(const struct join_field *fields, int new, struct mj_value **side);
static int join_tell(struct mj_value *patch);

/*
 * Puts a later change of an event into the one that waits before it.
 */
int
ce_change_join(
	struct ol_change *earlier,
	const struct ol_change *later)
{
	struct mj_value *patch;
	char *text;
	size_t length;
	int refused;
	int error;

	/* Refuses what may not be joined. */
	refused = join_refused(earlier, later);
	if (refused != 0)
		return 0;

	/* Builds the patch that holds both. */
	patch = NULL;
	if (earlier->op == CE_OP_CREATE)
		error = join_creation(earlier->patch, later->patch, &patch);
	else
		error = join_values(earlier->patch, later->patch, &patch);
	if (error != 0)
		return 0;

	/* A patch too large for the queue is not made; the two stay two. */
	text = NULL;
	length = 0;
	error = ol_json_write(patch, &text, &length);
	free(text);
	if (error != 0 || length > OL_QUEUE_PATCH_MAX) {
		mj_free(patch);
		return 0;
	}

	/* The new patch takes the place of the old one. */
	mj_free(earlier->patch);
	earlier->patch = patch;

	/* Succeeded: earlier holds both. */
	return 1;
}

/* Tells whether two changes must stay two. */
static int
join_refused(
	const struct ol_change *earlier,
	const struct ol_change *later)
{
	const char *first;
	const char *second;
	struct mj_value *cut;
	struct mj_value *part;
	int refused;
	int order;

	/* Both must be there with a patch each. */
	if (earlier == NULL || later == NULL || earlier->patch == NULL || later->patch == NULL)
		return 1;
	if (earlier->patch->type != MJ_OBJECT || later->patch->type != MJ_OBJECT)
		return 1;

	/* A change that waits for another one, and one that may have got through. */
	if (earlier->after[0][0] != '\0' || later->after[0][0] != '\0' || earlier->unsure != 0)
		return 1;

	/* A change that cuts a series, on either side. */
	cut = mj_get(earlier->patch, "cut");
	part = mj_get(earlier->patch, "part");
	if (cut != NULL || part != NULL)
		return 1;
	cut = mj_get(later->patch, "cut");
	part = mj_get(later->patch, "part");
	if (cut != NULL || part != NULL)
		return 1;

	/* Only three pairs of ops join. */
	if (earlier->op == CE_OP_CREATE && later->op == CE_OP_CHANGE) {
		refused = join_days_refused(earlier->patch, later->patch);
		return refused;
	}
	if (earlier->op == CE_OP_CHANGE && later->op == CE_OP_CHANGE)
		return 0;
	if (earlier->op != CE_OP_CHANGE_ONE || later->op != CE_OP_CHANGE_ONE)
		return 1;

	/* Two changes of one turn need to name the same turn. */
	first = ol_json_text(earlier->patch, "original");
	second = ol_json_text(later->patch, "original");
	if (first == NULL || second == NULL)
		return 1;
	order = strcmp(first, second);

	/* Succeeded: refused unless the names are the same. */
	return order != 0;
}

/* Tells whether a change would move the turns of a creation with days. */
static int
join_days_refused(
	struct mj_value *earlier,
	struct mj_value *later)
{
	struct mj_value *event;
	struct mj_value *set;
	struct mj_value *dates;
	struct mj_value *gone;
	struct mj_value *when;
	struct mj_value *rules;

	/* A patch of another shape is refused where it is put together. */
	event = mj_get(earlier, "event");
	set = mj_get(later, "set");
	if (event == NULL || event->type != MJ_OBJECT || set == NULL || set->type != MJ_OBJECT)
		return 0;

	/* Without days of its own the creation takes any value. */
	dates = mj_get(event, "dates");
	gone = mj_get(event, "gone");
	if (dates == NULL && gone == NULL)
		return 0;
	when = mj_get(set, "when");
	rules = mj_get(set, "rules");

	/* Succeeded: refused when the times or the rule would change. */
	return when != NULL || rules != NULL;
}

/* Copies a value by writing and reading it. */
static int
join_copy(
	const struct mj_value *from,
	struct mj_value **copy)
{
	char *text;
	size_t length;
	int error;

	text = NULL;
	length = 0;
	error = ol_json_write(from, &text, &length);
	if (error != 0)
		return error;
	error = ol_json_parse(text, length, copy);
	free(text);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/* Adds a copy of a value to an object under a key. */
static int
join_attach_copy(
	struct mj_value *object,
	const char *key,
	const struct mj_value *from)
{
	struct mj_value *copy;
	int error;

	copy = NULL;
	error = join_copy(from, &copy);
	if (error != 0)
		return error;
	error = mj_attach(object, key, copy);
	if (error != 0) {
		mj_free(copy);
		return error;
	}

	/* Succeeded: the object owns the copy. */
	return 0;
}

/* Makes a creation whose event holds the later change's new values. */
static int
join_creation(
	struct mj_value *earlier,
	struct mj_value *later,
	struct mj_value **patch)
{
	struct mj_value *event;
	struct mj_value *set;
	struct mj_value *made;
	struct mj_value *joined;
	struct mj_value *child;
	int order;
	int error;

	/* The event to change and what changes it. */
	event = mj_get(earlier, "event");
	set = mj_get(later, "set");
	if (event == NULL || event->type != MJ_OBJECT || set == NULL || set->type != MJ_OBJECT)
		return EINVAL;
	error = join_known(set);
	if (error != 0)
		return error;

	/* The members keep their order, the event in its place. */
	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;
	for (child = earlier->child; child != NULL && error == 0; child = child->next) {
		order = strcmp(child->key, "event");
		if (order != 0) {
			error = join_attach_copy(made, child->key, child);
			continue;
		}
		joined = NULL;
		error = join_event(event, set, &joined);
		if (error != 0)
			continue;
		error = mj_attach(made, "event", joined);
		if (error != 0)
			mj_free(joined);
	}
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*patch = made;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Makes the event with the values of set in place of its own. */
static int
join_event(
	struct mj_value *event,
	struct mj_value *set,
	struct mj_value **joined)
{
	struct mj_value *made;
	struct mj_value *child;
	struct mj_value *value;
	struct mj_value *old;
	int error;

	made = mj_new(MJ_OBJECT);
	if (made == NULL)
		return ENOMEM;

	/* Each field of the event, from set when it says one. */
	error = 0;
	for (child = event->child; child != NULL && error == 0; child = child->next) {
		value = mj_get(set, child->key);
		if (value == NULL)
			value = child;
		error = join_attach_copy(made, child->key, value);
	}

	/* A field only set says is added. */
	for (child = set->child; child != NULL && error == 0; child = child->next) {
		old = mj_get(event, child->key);
		if (old == NULL)
			error = join_attach_copy(made, child->key, child);
	}
	if (error != 0) {
		mj_free(made);
		return error;
	}
	*joined = made;

	/* Succeeded: the caller owns the event. */
	return 0;
}

/* Makes a change that holds the values of two changes of one thing. */
static int
join_values(
	struct mj_value *earlier,
	struct mj_value *later,
	struct mj_value **patch)
{
	struct join_field fields[JOIN_FIELDS];
	const char *original;
	int tell;
	int later_tell;
	int error;

	/* What is new and what was old, field by field. */
	error = join_fields(earlier, later, fields);
	if (error != 0)
		return error;

	/* A value that came back to the old one is not sent. */
	error = join_back(fields);
	if (error != 0)
		return error;

	/* Telling the others once is enough to tell them. */
	tell = join_tell(earlier);
	later_tell = join_tell(later);
	if (later_tell > tell)
		tell = later_tell;

	/* Writes the patch; the turn's name is the earlier one. */
	original = ol_json_text(earlier, "original");
	error = join_write(original, fields, tell, patch);
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Picks the new and the old value of each field from the two changes. */
static int
join_fields(
	struct mj_value *earlier,
	struct mj_value *later,
	struct join_field *fields)
{
	struct mj_value *earlier_set;
	struct mj_value *earlier_was;
	struct mj_value *later_set;
	struct mj_value *later_was;
	struct mj_value *before;
	size_t at;
	int error;

	/* Both changes have new and old values. */
	earlier_set = mj_get(earlier, "set");
	earlier_was = mj_get(earlier, "was");
	later_set = mj_get(later, "set");
	later_was = mj_get(later, "was");
	if (earlier_set == NULL || earlier_set->type != MJ_OBJECT || earlier_was == NULL || earlier_was->type != MJ_OBJECT)
		return EINVAL;
	if (later_set == NULL || later_set->type != MJ_OBJECT || later_was == NULL || later_was->type != MJ_OBJECT)
		return EINVAL;
	error = join_known(earlier_set);
	if (error != 0)
		return error;
	error = join_known(later_set);
	if (error != 0)
		return error;

	/* The later value wins; the old one is the earlier's. */
	for (at = 0; at < JOIN_FIELDS; at++) {
		fields[at].back = 0;
		fields[at].old = NULL;
		before = mj_get(earlier_set, join_names[at]);
		fields[at].new = mj_get(later_set, join_names[at]);
		if (fields[at].new == NULL)
			fields[at].new = before;
		if (fields[at].new == NULL)
			continue;

		/* The later's old value is the earlier's new one, not the original. */
		fields[at].old = mj_get(earlier_was, join_names[at]);
		if (fields[at].old == NULL && before == NULL)
			fields[at].old = mj_get(later_was, join_names[at]);
	}

	/* Succeeded: the fields are picked. */
	return 0;
}

/* Refuses a set that names a field a change does not have. */
static int
join_known(
	struct mj_value *set)
{
	struct mj_value *child;
	size_t at;
	int order;

	for (child = set->child; child != NULL; child = child->next) {
		for (at = 0; at < JOIN_FIELDS; at++) {
			order = strcmp(child->key, join_names[at]);
			if (order == 0)
				break;
		}
		if (at == JOIN_FIELDS)
			return EINVAL;
	}

	/* Succeeded: every name is a field. */
	return 0;
}

/* Gives the clock of a value of "when", when there is one. */
static int
join_start(
	struct mj_value *when,
	struct ce_time *clock,
	int *known)
{
	struct mj_value *start;
	struct ce_when read;
	int error;

	/* Without "when" the rules are compared with no start. */
	*known = 0;
	if (when == NULL)
		return 0;
	start = mj_get(when, "start");
	error = ce_when_from_json(start, &read);
	if (error != 0)
		return error;
	*clock = read.clock;
	*known = 1;

	/* Succeeded: the clock is read. */
	return 0;
}

/* Marks the fields whose new value is the old one again. */
static int
join_back(
	struct join_field *fields)
{
	struct ce_time new_clock;
	struct ce_time old_clock;
	const struct ce_time *new_start;
	const struct ce_time *old_start;
	size_t at;
	int new_known;
	int old_known;
	int same;
	int error;

	/* Each side's rules are read against the start of its own times. */
	error = join_start(fields[JOIN_WHEN].new, &new_clock, &new_known);
	if (error != 0)
		return error;
	error = join_start(fields[JOIN_WHEN].old, &old_clock, &old_known);
	if (error != 0)
		return error;
	new_start = NULL;
	if (new_known != 0)
		new_start = &new_clock;
	old_start = NULL;
	if (old_known != 0)
		old_start = &old_clock;

	/* A field with no old value cannot be known to be back. */
	for (at = 0; at < JOIN_FIELDS; at++) {
		if (fields[at].new == NULL || fields[at].old == NULL)
			continue;
		same = 0;
		error = ce_field_same(join_names[at], fields[at].new, new_start, fields[at].old, old_start, &same);
		if (error != 0)
			return error;
		fields[at].back = same;
	}

	/* The times and the rules go together: both back, or neither taken out. */
	if (fields[JOIN_WHEN].new != NULL && fields[JOIN_RULES].new != NULL &&
	    (fields[JOIN_WHEN].back == 0 || fields[JOIN_RULES].back == 0)) {
		fields[JOIN_WHEN].back = 0;
		fields[JOIN_RULES].back = 0;
	}

	/* Succeeded: the returned fields are marked. */
	return 0;
}

/* Writes {"v","original","set","was","tell"}. */
static int
join_write(
	const char *original,
	const struct join_field *fields,
	int tell,
	struct mj_value **patch)
{
	struct mj_value *object;
	struct mj_value *side;
	int error;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	error = ol_json_set_integer(object, "v", 1);
	if (error == 0 && original != NULL)
		error = ol_json_set_text(object, "original", original);

	/* The new values. */
	side = NULL;
	if (error == 0)
		error = join_side(fields, 1, &side);
	if (error == 0) {
		error = mj_attach(object, "set", side);
		if (error != 0)
			mj_free(side);
	}

	/* The old values. */
	side = NULL;
	if (error == 0)
		error = join_side(fields, 0, &side);
	if (error == 0) {
		error = mj_attach(object, "was", side);
		if (error != 0)
			mj_free(side);
	}

	if (error == 0)
		error = ol_json_set_integer(object, "tell", tell);
	if (error != 0) {
		mj_free(object);
		return error;
	}
	*patch = object;

	/* Succeeded: the caller owns the patch. */
	return 0;
}

/* Makes "set" (new) or "was" of the fields that are still to be sent. */
static int
join_side(
	const struct join_field *fields,
	int new,
	struct mj_value **side)
{
	struct mj_value *object;
	const struct mj_value *value;
	size_t at;
	int error;

	object = mj_new(MJ_OBJECT);
	if (object == NULL)
		return ENOMEM;
	for (at = 0; at < JOIN_FIELDS; at++) {
		if (fields[at].new == NULL || fields[at].back != 0)
			continue;
		value = fields[at].old;
		if (new != 0)
			value = fields[at].new;
		if (value == NULL)
			continue;
		error = join_attach_copy(object, join_names[at], value);
		if (error != 0) {
			mj_free(object);
			return error;
		}
	}
	*side = object;

	/* Succeeded: the caller owns the object. */
	return 0;
}

/* Tells whether a patch says the others may be told. */
static int
join_tell(
	struct mj_value *patch)
{
	struct mj_value *tell;
	int order;

	tell = mj_get(patch, "tell");
	if (tell == NULL || tell->text == NULL)
		return 0;
	order = strcmp(tell->text, "0");

	/* Succeeded: anything but 0 is yes. */
	return order != 0;
}
