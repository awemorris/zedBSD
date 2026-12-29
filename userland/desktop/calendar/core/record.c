/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads and writes the records of accounts' calendars (record.h).
 *
 * The names used in the table's keys are digests, so that an id of any length
 * fits a key.  Every field of a record is checked while it is read, and what
 * could not be read back is not written.
 */

#include "userland/desktop/calendar/core/record.h"

#include <errno.h>
#include <sha2.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "userland/desktop/calendar/core/recur.h"
#include "userland/desktop/libonline/json.h"

/* The longest service id that stands in a key as it is, in bytes. */
#define CE_ITEM_ID_PLAIN_MAX	200U

/* The most lists without a calendar that are counted, and the last place. */
#define CE_CALENDAR_ABSENT_MAX	1000000
#define CE_CALENDAR_ORDER_MAX	1000000

static int ce_record_names_read(struct mj_value *root, struct ce_calendar *calendar);
static int ce_record_choices_read(struct mj_value *root, struct ce_calendar *calendar);
static int ce_record_state_read(struct mj_value *root, struct ce_calendar *calendar);
static int ce_record_color_read(struct mj_value *root, struct ce_calendar *calendar);
static int ce_record_day_read(struct mj_value *root, const char *key, char day[9]);
static int ce_record_month_read(struct mj_value *root, char month[7]);
static int ce_record_flag_read(struct mj_value *root, const char *key, int absent, int *flag);
static int ce_record_day_check(const char *day);
static int ce_record_month_check(const char *month);
static int ce_record_check(const struct ce_calendar *calendar);
static int ce_record_names_write(struct mj_value *root, const struct ce_calendar *calendar);
static int ce_record_choices_write(struct mj_value *root, const struct ce_calendar *calendar);
static int ce_record_state_write(struct mj_value *root, const struct ce_calendar *calendar);

/*
 * Gives the short name of a calendar used in the table's keys.
 *
 * It is the first 16 digits of the SHA-256 of the id.
 */
int
ce_stream_of(
	const char *calendar_id,
	char stream[CE_STREAM_ROOM])
{
	char digest[SHA256_DIGEST_STRING_LENGTH];
	size_t length;

	/* Refuses a missing output, and leaves it empty on failure. */
	if (stream == NULL)
		return EINVAL;
	stream[0] = '\0';

	/* Refuses a missing or empty id. */
	if (calendar_id == NULL)
		return EINVAL;
	length = strlen(calendar_id);
	if (length == 0)
		return EINVAL;

	/* Cuts the digest of the id to the length of a stream's name. */
	SHA256Data((const uint8_t *)calendar_id, length, digest);
	memcpy(stream, digest, CE_STREAM_ROOM - 1);
	stream[CE_STREAM_ROOM - 1] = '\0';

	/* Succeeded: the stream is named. */
	return 0;
}

/*
 * Gives the id under which an item stands in the table's keys.
 *
 * A short id stands as it is.  A long one, and one that starts with '#' and
 * so could be taken for a digest, is replaced by '#' and its SHA-256.
 */
int
ce_item_id(
	const char *service_id,
	char id[CE_ITEM_ID_ROOM])
{
	size_t length;

	/* Refuses a missing output, and leaves it empty on failure. */
	if (id == NULL)
		return EINVAL;
	id[0] = '\0';

	/* Refuses a missing or empty id. */
	if (service_id == NULL)
		return EINVAL;
	length = strlen(service_id);
	if (length == 0)
		return EINVAL;

	/* Keeps a short id that cannot look like a digest. */
	if (length <= CE_ITEM_ID_PLAIN_MAX && service_id[0] != '#') {
		memcpy(id, service_id, length + 1);
		return 0;
	}

	/* Writes the mark and then the digest after it. */
	id[0] = '#';
	SHA256Data((const uint8_t *)service_id, length, id + 1);

	/* Succeeded: the id is digested. */
	return 0;
}

/*
 * Reads a calendar from its record.
 *
 * The output is overwritten; it is left all zero when the record is refused.
 */
int
ce_calendar_read(
	const void *bytes,
	size_t length,
	struct ce_calendar *calendar)
{
	struct mj_value *root;
	struct ce_calendar parsed;
	int error;

	/* Refuses a missing output and empties it before anything else. */
	if (calendar == NULL)
		return EINVAL;
	memset(calendar, 0, sizeof(*calendar));

	/* Parses the record and checks its version. */
	error = ce_json_open(bytes, length, &root);
	if (error != 0)
		return error;

	/* Reads the fields into a calendar of its own. */
	memset(&parsed, 0, sizeof(parsed));
	error = ce_record_names_read(root, &parsed);
	if (error == 0)
		error = ce_record_choices_read(root, &parsed);
	if (error == 0)
		error = ce_record_state_read(root, &parsed);
	mj_free(root);

	/* Drops what was copied when any field was refused. */
	if (error != 0) {
		ce_calendar_clear(&parsed);
		return error;
	}

	/* Hands the finished calendar to the caller. */
	*calendar = parsed;

	/* Succeeded: the caller owns the calendar's texts. */
	return 0;
}

/*
 * Writes the record of a calendar.
 *
 * A name that is too long is cut at a letter's edge.  The caller frees the
 * text.
 */
int
ce_calendar_write(
	const struct ce_calendar *calendar,
	char **text,
	size_t *length)
{
	struct mj_value *root;
	int error;

	/* Clears the outputs and refuses missing arguments. */
	if (text != NULL)
		*text = NULL;
	if (length != NULL)
		*length = 0;
	if (calendar == NULL || text == NULL || length == NULL)
		return EINVAL;

	/* Refuses a record that could not be read back. */
	error = ce_record_check(calendar);
	if (error != 0)
		return error;

	/* Builds the object field by field. */
	root = mj_new(MJ_OBJECT);
	if (root == NULL)
		return ENOMEM;
	error = ol_json_set_integer(root, "v", CE_RECORD_VERSION);
	if (error == 0)
		error = ce_record_names_write(root, calendar);
	if (error == 0)
		error = ce_record_choices_write(root, calendar);
	if (error == 0)
		error = ce_record_state_write(root, calendar);

	/* Serializes the object. */
	if (error == 0)
		error = ol_json_write(root, text, length);
	mj_free(root);

	/* Reports why no text was made. */
	if (error != 0)
		return error;

	/* Succeeded: the caller owns the text. */
	return 0;
}

/*
 * Releases the texts of a calendar and sets it all to zero.
 */
void
ce_calendar_clear(
	struct ce_calendar *calendar)
{
	/* A missing calendar holds nothing. */
	if (calendar == NULL)
		return;

	/* Releases the texts and forgets every field. */
	free(calendar->id);
	free(calendar->name);
	free(calendar->zone);
	free(calendar->etag);
	memset(calendar, 0, sizeof(*calendar));
}

/*
 * Parses a record and checks that it is an object of a version known here.
 *
 * A newer version gives ENOTSUP, so that the caller keeps the record as it is.
 */
int
ce_json_open(
	const void *bytes,
	size_t length,
	struct mj_value **root)
{
	struct mj_value *parsed;
	int64_t version;
	int error;

	/* Refuses a missing output and empties it. */
	if (root == NULL)
		return EINVAL;
	*root = NULL;

	/* Parses the bytes into a tree. */
	error = ol_json_parse(bytes, length, &parsed);
	if (error != 0)
		return error;

	/* Refuses anything but an object. */
	if (parsed->type != MJ_OBJECT) {
		mj_free(parsed);
		return EINVAL;
	}

	/* Takes the version, which every record must tell. */
	error = ce_json_number(parsed, "v", 1, INT64_MAX, 0, &version);
	if (error == 0 && version == 0)
		error = EINVAL;
	if (error == 0 && version > CE_RECORD_VERSION)
		error = ENOTSUP;
	if (error != 0) {
		mj_free(parsed);
		return error;
	}

	/* Hands the tree to the caller. */
	*root = parsed;

	/* Succeeded: the caller owns the tree. */
	return 0;
}

/*
 * Copies a text field of at most a given length.
 *
 * A missing field gives NULL.  The caller frees the copy.
 */
int
ce_json_copy(
	struct mj_value *object,
	const char *key,
	size_t most,
	char **text)
{
	struct mj_value *node;
	char *copy;
	size_t length;

	/* Leaves no copy unless one is made. */
	*text = NULL;

	/* A missing field is not an error. */
	node = mj_get(object, key);
	if (node == NULL)
		return 0;

	/* Refuses another type and a text that is too long. */
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;
	length = strlen(node->text);
	if (length > most)
		return EINVAL;

	/* Copies the text out of the tree. */
	copy = strdup(node->text);
	if (copy == NULL)
		return ENOMEM;
	*text = copy;

	/* Succeeded: the caller owns the copy. */
	return 0;
}

/*
 * Adds a text field of at most a given length.
 *
 * A missing or empty text adds nothing.  A longer text gives EMSGSIZE when cut
 * is NULL; otherwise it is cut before the letter that would pass the limit and
 * *cut is set.  *cut is never cleared here.
 */
int
ce_json_put(
	struct mj_value *object,
	const char *key,
	const char *text,
	size_t most,
	int *cut)
{
	char *copy;
	size_t length;
	size_t end;
	int error;

	/* Nothing to add. */
	if (text == NULL)
		return 0;
	if (text[0] == '\0')
		return 0;

	/* Adds a text that fits as it is. */
	length = strlen(text);
	if (length <= most) {
		error = ol_json_set_text(object, key, text);
		if (error != 0)
			return error;

		/* Succeeded: the whole text is added. */
		return 0;
	}

	/* Refuses to cut what names something else. */
	if (cut == NULL)
		return EMSGSIZE;

	/* Steps back while the byte at the cut continues a letter. */
	end = most;
	while (end > 0 && ((unsigned char)text[end] & 0xc0) == 0x80)
		end--;

	/* Copies the part that stays. */
	copy = malloc(end + 1);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, text, end);
	copy[end] = '\0';

	/* Adds the part and tells that the text was cut. */
	error = ol_json_set_text(object, key, copy);
	free(copy);
	if (error != 0)
		return error;
	*cut = 1;

	/* Succeeded: the cut text is added. */
	return 0;
}

/*
 * Reads a whole number field within a range.
 *
 * A missing field gives the value for that, which need not lie in the range.
 * A number written as a text is refused.
 */
int
ce_json_number(
	struct mj_value *object,
	const char *key,
	int64_t least,
	int64_t most,
	int64_t absent,
	int64_t *number)
{
	struct mj_value *node;
	int64_t value;
	int error;

	/* Takes the value given for a missing field. */
	node = mj_get(object, key);
	if (node == NULL) {
		*number = absent;
		return 0;
	}

	/* Refuses another type, also a text of digits. */
	if (node->type != MJ_NUMBER)
		return EINVAL;

	/* Refuses a fraction, an overflow and a number outside the range. */
	error = ol_json_integer(object, key, &value);
	if (error != 0)
		return EINVAL;
	if (value < least || value > most)
		return EINVAL;
	*number = value;

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Reads a list of whole numbers within a range, of at most room numbers.
 *
 * A missing field gives no numbers.
 */
int
ce_json_numbers(
	struct mj_value *object,
	const char *key,
	int least,
	int most,
	int *list,
	unsigned room,
	unsigned *count)
{
	struct mj_value *node;
	struct mj_value *child;
	long long value;
	unsigned used;
	char *end;

	/* Leaves no numbers unless the whole list is good. */
	*count = 0;

	/* A missing field is an empty list. */
	node = mj_get(object, key);
	if (node == NULL)
		return 0;
	if (node->type != MJ_ARRAY)
		return EINVAL;

	/* Takes the numbers in order, checking each. */
	used = 0;
	for (child = node->child; child != NULL; child = child->next) {
		if (child->type != MJ_NUMBER || child->text == NULL)
			return EINVAL;
		if (used >= room)
			return EINVAL;

		/* Elements have no names, so the digits are read here. */
		errno = 0;
		value = strtoll(child->text, &end, 10);
		if (*end != '\0' || errno != 0)
			return EINVAL;
		if (value < least || value > most)
			return EINVAL;

		/* Keeps the number. */
		list[used] = (int)value;
		used++;
	}

	/* Tells how many were taken. */
	*count = used;

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Adds a list of whole numbers.  An empty list adds nothing.
 */
int
ce_json_put_numbers(
	struct mj_value *object,
	const char *key,
	const int *list,
	unsigned count)
{
	struct mj_value *array;
	struct mj_value *element;
	char digits[16];
	unsigned at;
	int error;

	/* Nothing to add. */
	if (count == 0)
		return 0;

	/* Makes the list itself. */
	array = mj_new(MJ_ARRAY);
	if (array == NULL)
		return ENOMEM;

	/* Builds one number element after another. */
	for (at = 0; at < count; at++) {
		element = mj_new(MJ_NUMBER);
		if (element == NULL) {
			mj_free(array);
			return ENOMEM;
		}

		/* Writes the number as the element's text. */
		snprintf(digits, sizeof(digits), "%d", list[at]);
		element->text = strdup(digits);
		if (element->text == NULL) {
			mj_free(element);
			mj_free(array);
			return ENOMEM;
		}

		/* The list owns the element from here. */
		mj_append(array, element);
	}

	/* Hands the list to the object, which then owns it. */
	error = mj_attach(object, key, array);
	if (error != 0) {
		mj_free(array);
		return error;
	}

	/* Succeeded: the object holds the list. */
	return 0;
}

/* Reads the id, which the stream is named from, the texts and the colour. */
static int
ce_record_names_read(
	struct mj_value *root,
	struct ce_calendar *calendar)
{
	int error;

	/* The id must be there and must not be empty. */
	error = ce_json_copy(root, "id", CE_CALENDAR_ID_MAX, &calendar->id);
	if (error != 0)
		return error;
	error = ce_stream_of(calendar->id, calendar->stream);
	if (error != 0)
		return error;

	/* The other texts may be missing. */
	error = ce_json_copy(root, "name", CE_CALENDAR_NAME_MAX, &calendar->name);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "zone", CE_CALENDAR_ZONE_MAX, &calendar->zone);
	if (error != 0)
		return error;
	error = ce_json_copy(root, "etag", CE_CALENDAR_ETAG_MAX, &calendar->etag);
	if (error != 0)
		return error;

	/* The colour has a shape of its own. */
	error = ce_record_color_read(root, calendar);
	if (error != 0)
		return error;

	/* Succeeded: the names of the calendar are read. */
	return 0;
}

/* Reads the flags, the way of telling changes and the place in the list. */
static int
ce_record_choices_read(
	struct mj_value *root,
	struct ce_calendar *calendar)
{
	struct mj_value *mode;
	int64_t order;
	int error;
	int same;

	/* A flag that is not told is off, but a calendar is shown. */
	error = ce_record_flag_read(root, "first", 0, &calendar->first);
	if (error != 0)
		return error;
	error = ce_record_flag_read(root, "can_write", 0, &calendar->can_write);
	if (error != 0)
		return error;
	error = ce_record_flag_read(root, "selected", 1, &calendar->selected);
	if (error != 0)
		return error;
	error = ce_record_flag_read(root, "one_alarm", 0, &calendar->one_alarm);
	if (error != 0)
		return error;

	/* A way not known here is taken as asking for all, which always works. */
	calendar->mode = CE_MODE_POLL;
	mode = mj_get(root, "mode");
	if (mode != NULL) {
		if (mode->type != MJ_STRING || mode->text == NULL)
			return EINVAL;
		same = strcmp(mode->text, "delta");
		if (same == 0)
			calendar->mode = CE_MODE_DELTA;
	}

	/* Takes the calendar's place in the list. */
	error = ce_json_number(root, "order", 0, CE_CALENDAR_ORDER_MAX, 0, &order);
	if (error != 0)
		return error;
	calendar->order = (int)order;

	/* Succeeded: the choices are read. */
	return 0;
}

/* Reads what the daemon keeps about the calendar's synchronization. */
static int
ce_record_state_read(
	struct mj_value *root,
	struct ce_calendar *calendar)
{
	int64_t absent;
	int error;

	/* The days held here. */
	error = ce_record_day_read(root, "from", calendar->from);
	if (error != 0)
		return error;
	error = ce_record_day_read(root, "to", calendar->to);
	if (error != 0)
		return error;

	/* The calendar's own alarms. */
	error = ce_json_numbers(root,
				"alarms",
				-CE_ALARM_FAR,
				CE_ALARM_FAR,
				calendar->alarms,
				CE_CALENDAR_ALARM_MAX,
				&calendar->alarm_count);
	if (error != 0)
		return error;

	/* How long the service's lists have been without it. */
	error = ce_json_number(root, "absent", 0, CE_CALENDAR_ABSENT_MAX, 0, &absent);
	if (error != 0)
		return error;
	calendar->absent = (unsigned)absent;
	error = ce_json_number(root, "absent_since", 0, INT64_MAX, 0, &calendar->absent_since);
	if (error != 0)
		return error;

	/* The month the turns were last spread for. */
	error = ce_record_month_read(root, calendar->month);
	if (error != 0)
		return error;

	/* Succeeded: the state is read. */
	return 0;
}

/* Reads the colour, written as '#' and six hexadecimal digits. */
static int
ce_record_color_read(
	struct mj_value *root,
	struct ce_calendar *calendar)
{
	struct mj_value *node;
	const char *text;
	size_t length;
	size_t at;
	uint32_t color;
	uint32_t digit;

	/* A calendar without a colour is given one by the application. */
	node = mj_get(root, "color");
	if (node == NULL)
		return 0;
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;
	text = node->text;
	length = strlen(text);
	if (length != 7 || text[0] != '#')
		return EINVAL;

	/* Adds up the six digits. */
	color = 0;
	for (at = 1; at < 7; at++) {
		if (text[at] >= '0' && text[at] <= '9')
			digit = (uint32_t)(text[at] - '0');
		else if (text[at] >= 'a' && text[at] <= 'f')
			digit = (uint32_t)(text[at] - 'a') + 10U;
		else if (text[at] >= 'A' && text[at] <= 'F')
			digit = (uint32_t)(text[at] - 'A') + 10U;
		else
			return EINVAL;
		color = color * 16U + digit;
	}

	/* The calendar has a colour of its own. */
	calendar->has_color = 1;
	calendar->color = color;

	/* Succeeded: the colour is read. */
	return 0;
}

/* Reads a day written as eight digits; a missing one leaves it empty. */
static int
ce_record_day_read(
	struct mj_value *root,
	const char *key,
	char day[9])
{
	struct mj_value *node;
	int error;

	/* A missing day sets no limit. */
	node = mj_get(root, key);
	if (node == NULL)
		return 0;
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;

	/* Takes only a day that exists. */
	error = ce_record_day_check(node->text);
	if (error != 0)
		return error;
	memcpy(day, node->text, 9);

	/* Succeeded: the day is read. */
	return 0;
}

/* Reads the month written as six digits; a missing one leaves it empty. */
static int
ce_record_month_read(
	struct mj_value *root,
	char month[7])
{
	struct mj_value *node;
	int error;

	/* A missing month means none was spread yet. */
	node = mj_get(root, "month");
	if (node == NULL)
		return 0;
	if (node->type != MJ_STRING || node->text == NULL)
		return EINVAL;

	/* Takes only a month that exists. */
	error = ce_record_month_check(node->text);
	if (error != 0)
		return error;
	memcpy(month, node->text, 7);

	/* Succeeded: the month is read. */
	return 0;
}

/* Reads a flag written as 0 or 1. */
static int
ce_record_flag_read(
	struct mj_value *root,
	const char *key,
	int absent,
	int *flag)
{
	int64_t number;
	int error;

	/* Takes only 0 and 1. */
	error = ce_json_number(root, key, 0, 1, absent, &number);
	if (error != 0)
		return error;
	*flag = (int)number;

	/* Succeeded: the flag is read. */
	return 0;
}

/* Tells whether a text is a day of eight digits that exists. */
static int
ce_record_day_check(
	const char *day)
{
	struct ce_time clock;
	size_t length;
	int all_day;
	int error;

	/* A name with a time is longer than a day. */
	length = strlen(day);
	if (length != 8)
		return EINVAL;

	/* Refuses a day the calendar does not have. */
	error = ce_name_read(day, &clock, &all_day);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the day exists. */
	return 0;
}

/* Tells whether a text is a year and a month of six digits. */
static int
ce_record_month_check(
	const char *month)
{
	size_t length;
	size_t at;
	int number;

	/* Refuses another length. */
	length = strlen(month);
	if (length != 6)
		return EINVAL;

	/* Refuses anything but digits. */
	for (at = 0; at < 6; at++) {
		if (month[at] < '0' || month[at] > '9')
			return EINVAL;
	}

	/* The last two digits are a month of the year. */
	number = (month[4] - '0') * 10 + (month[5] - '0');
	if (number < 1 || number > 12)
		return EINVAL;

	/* Succeeded: the month exists. */
	return 0;
}

/* Refuses a calendar whose record could not be read back. */
static int
ce_record_check(
	const struct ce_calendar *calendar)
{
	unsigned at;
	int error;

	/* A record names its calendar. */
	if (calendar->id == NULL || calendar->id[0] == '\0')
		return EINVAL;

	/* The numbers must lie where reading accepts them. */
	if (calendar->has_color != 0 && calendar->color > 0xffffffU)
		return EINVAL;
	if (calendar->absent > CE_CALENDAR_ABSENT_MAX || calendar->absent_since < 0)
		return EINVAL;
	if (calendar->order < 0 || calendar->order > CE_CALENDAR_ORDER_MAX)
		return EINVAL;

	/* The days and the month are checked as they are when read. */
	if (calendar->from[0] != '\0') {
		error = ce_record_day_check(calendar->from);
		if (error != 0)
			return error;
	}

	/* So is the last day. */
	if (calendar->to[0] != '\0') {
		error = ce_record_day_check(calendar->to);
		if (error != 0)
			return error;
	}

	/* So is the month. */
	if (calendar->month[0] != '\0') {
		error = ce_record_month_check(calendar->month);
		if (error != 0)
			return error;
	}

	/* So are the alarms. */
	if (calendar->alarm_count > CE_CALENDAR_ALARM_MAX)
		return EINVAL;
	for (at = 0; at < calendar->alarm_count; at++) {
		if (calendar->alarms[at] < -CE_ALARM_FAR || calendar->alarms[at] > CE_ALARM_FAR)
			return EINVAL;
	}

	/* Succeeded: the record can be read back. */
	return 0;
}

/* Writes the id, the texts and the colour. */
static int
ce_record_names_write(
	struct mj_value *root,
	const struct ce_calendar *calendar)
{
	char color[8];
	int cut;
	int error;

	/* What names another thing is never cut; only the name may be. */
	error = ce_json_put(root, "id", calendar->id, CE_CALENDAR_ID_MAX, NULL);
	if (error != 0)
		return error;
	cut = 0;
	error = ce_json_put(root, "name", calendar->name, CE_CALENDAR_NAME_MAX, &cut);
	if (error != 0)
		return error;
	error = ce_json_put(root, "zone", calendar->zone, CE_CALENDAR_ZONE_MAX, NULL);
	if (error != 0)
		return error;
	error = ce_json_put(root, "etag", calendar->etag, CE_CALENDAR_ETAG_MAX, NULL);
	if (error != 0)
		return error;

	/* Writes the colour only when the calendar has one. */
	if (calendar->has_color != 0) {
		snprintf(color, sizeof(color), "#%06x", (unsigned)calendar->color);
		error = ol_json_set_text(root, "color", color);
		if (error != 0)
			return error;
	}

	/* Succeeded: the names are written. */
	return 0;
}

/* Writes the flags and the way of telling changes. */
static int
ce_record_choices_write(
	struct mj_value *root,
	const struct ce_calendar *calendar)
{
	const char *mode;
	int selected;
	int error;

	/* A flag that is off is left out. */
	error = 0;
	if (calendar->first != 0)
		error = ol_json_set_integer(root, "first", 1);
	if (error == 0 && calendar->can_write != 0)
		error = ol_json_set_integer(root, "can_write", 1);
	if (error == 0 && calendar->one_alarm != 0)
		error = ol_json_set_integer(root, "one_alarm", 1);
	if (error != 0)
		return error;

	/* Showing is on when not told, so it is always written. */
	selected = 0;
	if (calendar->selected != 0)
		selected = 1;
	error = ol_json_set_integer(root, "selected", selected);
	if (error != 0)
		return error;

	/* Names the way of telling changes. */
	mode = "poll";
	if (calendar->mode == CE_MODE_DELTA)
		mode = "delta";
	error = ol_json_set_text(root, "mode", mode);
	if (error != 0)
		return error;

	/* Succeeded: the choices are written. */
	return 0;
}

/* Writes what the daemon keeps about synchronization, and the place. */
static int
ce_record_state_write(
	struct mj_value *root,
	const struct ce_calendar *calendar)
{
	int error;

	/* The days held here, when there is a limit. */
	error = ce_json_put(root, "from", calendar->from, 8, NULL);
	if (error != 0)
		return error;
	error = ce_json_put(root, "to", calendar->to, 8, NULL);
	if (error != 0)
		return error;

	/* The calendar's own alarms. */
	error = ce_json_put_numbers(root, "alarms", calendar->alarms, calendar->alarm_count);
	if (error != 0)
		return error;

	/* A calendar that was in the last list has nothing to count. */
	if (calendar->absent != 0) {
		error = ol_json_set_integer(root, "absent", (int64_t)calendar->absent);
		if (error != 0)
			return error;
	}

	/* Keeps when the first list without it was. */
	if (calendar->absent_since != 0) {
		error = ol_json_set_integer(root, "absent_since", calendar->absent_since);
		if (error != 0)
			return error;
	}

	/* The month and the place; the place is always told. */
	error = ce_json_put(root, "month", calendar->month, 6, NULL);
	if (error != 0)
		return error;
	error = ol_json_set_integer(root, "order", calendar->order);
	if (error != 0)
		return error;

	/* Succeeded: the state is written. */
	return 0;
}
