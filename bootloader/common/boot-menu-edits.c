/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The lines the boot menu changes by hand: the options ticked and the lines
 * typed.
 *
 * They are kept as records in the menu, each ending in a NUL: "name=value"
 * sets a line and "-name" takes a name's lines out.  A name has one record at
 * most, so what was done last wins, and a record that would leave the base as
 * it is is not kept, so that taking a change back gives the base byte for
 * byte.  The records are written over the choices every time the
 * configuration is made.
 */

#include "bootloader/common/boot-menu-internal.h"

/* The room of a line of the file and its NUL. */
#define TOKEN_SIZE (ZBL_KERN_CONFIG_LINE_MAX + 1U)

/* The refusals of a line changed by hand. */
#define TEXT_FORM "Write each option as name=value."
#define TEXT_UNWRITABLE "This option cannot be written: "
#define TEXT_ROOM "There is no room for more options."
#define TEXT_IMAGE "Choose an image with System and Data."
#define TEXT_KERNEL "Choose the kernel of an image with Kernel."

static int record_at(const struct zbl_menu *menu, size_t at, const char **name, size_t *name_length, size_t *length);
static int record_find(const struct zbl_menu *menu, const char *name, size_t name_length, size_t *at, size_t *length);
static void record_remove(struct zbl_menu *menu, const char *name, size_t name_length);
static int record_put(struct zbl_menu *menu, const char *name, size_t name_length, const char *bytes, size_t length, int taken_away);
static int bytes_same(const char *first, const char *second, size_t length);
static size_t text_length(const char *string);
static int base_keeps(struct zbl_menu *menu, const char *name, const char *value);
static void refuse_unwritable(struct zbl_menu *menu, enum zbl_config_result result);

/*
 * Records that a line is set to "name=value"; returns 0, saying why, when it
 * cannot be.
 */
int
menu_edit_set(
	struct zbl_menu *menu,
	const char *token,
	size_t length)
{
	char text[TOKEN_SIZE];
	struct menu_system system;
	enum zbl_config_result result;
	const char *value;
	size_t equal;
	size_t index;
	int overlay;
	int kernel;
	int kept;
	int put;

	/* A line is a name, '=' and a value. */
	equal = 0U;
	while (equal < length && token[equal] != '=')
		equal++;

	/* A line without a name, a '=' or a value is not one. */
	if (equal == 0U || equal == length || equal + 1U == length) {
		zbl_menu_refuse(menu, TEXT_FORM);
		return 0;
	}

	/* A longer line than the file holds cannot be written. */
	if (length > ZBL_KERN_CONFIG_LINE_MAX) {
		refuse_unwritable(menu, ZBL_CONFIG_LINE_TOO_LONG);
		return 0;
	}

	/* Splits a copy into the name and the value; a NUL inside is not a value. */
	for (index = 0U; index < length; index++) {
		if (token[index] == '\0') {
			refuse_unwritable(menu, ZBL_CONFIG_BAD_VALUE);
			return 0;
		}

		text[index] = token[index];
	}

	/* Ends the name and the value. */
	text[equal] = '\0';
	text[length] = '\0';
	value = text + equal + 1U;

	/* The editor says whether the name and the value can be written at all. */
	menu->scratch.size = 0U;
	result = zbl_config_set(&menu->scratch, text, value);
	if (result != ZBL_CONFIG_OK) {
		refuse_unwritable(menu, result);
		return 0;
	}

	/* The two images are chosen with their own screens. */
	overlay = menu_name_is(text, equal, "overlay-root");
	if (!overlay)
		overlay = menu_name_is(text, equal, "overlay-data");

	/* So they are refused here. */
	if (overlay) {
		zbl_menu_refuse(menu, TEXT_IMAGE);
		return 0;
	}

	/* An image boots a kernel of the boot volume, chosen with its own screen. */
	kernel = menu_name_is(text, equal, "kernel");
	if (!kernel)
		kernel = menu_name_is(text, equal, "rootpart");

	/* A kernel or partition is typed only when the system is not an image. */
	if (kernel) {
		menu_system_effective(menu, &system);
		if (system.kind == ZBL_MENU_SYSTEM_IMAGE) {
			zbl_menu_refuse(menu, TEXT_KERNEL);
			return 0;
		}
	}

	/* A line the base has already is no change. */
	kept = base_keeps(menu, text, value);
	if (kept) {
		record_remove(menu, token, equal);
		return 1;
	}

	/* Keeps the record. */
	put = record_put(menu, token, equal, token, length, 0);
	if (!put) {
		zbl_menu_refuse(menu, TEXT_ROOM);
		return 0;
	}

	/* Succeeded: the line is recorded. */
	return 1;
}

/*
 * Records that a name's lines are taken out; returns 0, saying why, when
 * there is no room.
 */
int
menu_edit_unset(
	struct zbl_menu *menu,
	const char *name,
	size_t length)
{
	char text[TOKEN_SIZE];
	size_t index;
	int kept;
	int put;

	/* A name longer than a line is no line's. */
	if (length > ZBL_KERN_CONFIG_LINE_MAX) {
		record_remove(menu, name, length);
		return 1;
	}

	/* Takes a terminated copy of the name. */
	for (index = 0U; index < length; index++)
		text[index] = name[index];

	/* Ends it. */
	text[length] = '\0';

	/* A base without the name has nothing to take out. */
	kept = base_keeps(menu, text, NULL);
	if (kept) {
		record_remove(menu, name, length);
		return 1;
	}

	/* Keeps the record. */
	put = record_put(menu, name, length, name, length, 1);
	if (!put) {
		zbl_menu_refuse(menu, TEXT_ROOM);
		return 0;
	}

	/* Succeeded: the name is recorded. */
	return 1;
}

/*
 * Forgets the record of a name, leaving the base's lines.
 */
void
menu_edit_forget(
	struct zbl_menu *menu,
	const char *name)
{
	size_t length;

	/* Removes the record the name has, if any. */
	length = text_length(name);
	record_remove(menu, name, length);
}

/*
 * Gives the index-th record: for a set line its "name=value", for a name taken
 * out the name.  Returns 0 past the last one.
 */
int
menu_edit_at(
	const struct zbl_menu *menu,
	unsigned index,
	const char **token,
	size_t *length,
	int *taken_away)
{
	const char *name;
	size_t name_length;
	size_t record_length;
	size_t at;
	unsigned seen;
	int more;

	/* Walks the records until the index-th. */
	at = 0U;
	seen = 0U;
	for (;;) {
		/* Past the last record there is none. */
		more = record_at(menu, at, &name, &name_length, &record_length);
		if (!more)
			break;

		if (seen == index)
			break;

		/* Goes on to the next record. */
		seen++;
		at += record_length + 1U;
	}

	/* The index is beyond the records. */
	if (!more)
		return 0;

	/* A record that starts with '-' and has no '=' takes a name out. */
	*taken_away = 0;
	*token = menu->edits + at;
	*length = record_length;
	if (name != menu->edits + at) {
		*taken_away = 1;
		*token = name;
		*length = name_length;
	}

	/* Succeeded: the record is given. */
	return 1;
}

/*
 * Gives the value a name has now: its record's, or the base's first line when
 * it has no record.  Returns its length, or 0 when it has none.
 */
size_t
menu_edit_value(
	const struct zbl_menu *menu,
	const char *name,
	size_t name_length,
	const char **value)
{
	char text[TOKEN_SIZE];
	size_t at;
	size_t length;
	size_t index;
	int found;

	/* The record of the name says what it is now. */
	found = record_find(menu, name, name_length, &at, &length);
	if (found) {
		/* A name taken out has no value. */
		if (menu->edits[at] == '-' && length == name_length + 1U)
			return 0U;

		*value = menu->edits + at + name_length + 1U;
		return length - name_length - 1U;
	}

	/* A name longer than a line is none of the base's. */
	if (name_length > ZBL_KERN_CONFIG_LINE_MAX)
		return 0U;

	/* Takes a terminated copy of the name for the editor. */
	for (index = 0U; index < name_length; index++)
		text[index] = name[index];

	/* Ends it. */
	text[name_length] = '\0';

	/* Reads the base's first line of the name. */
	length = zbl_config_get(&menu->base, text, 0U, value);

	/* Reports the length, or 0. */
	return length;
}

/*
 * Writes the records into the made text, in the order they were recorded;
 * reports the first the editor refuses.
 */
enum zbl_config_result
menu_edits_apply(
	struct zbl_menu *menu)
{
	char text[TOKEN_SIZE];
	const char *token;
	enum zbl_config_result result;
	size_t length;
	size_t equal;
	size_t index;
	unsigned record;
	int taken_away;
	int more;

	/* Takes each record in turn. */
	for (record = 0U;; record++) {
		more = menu_edit_at(menu, record, &token, &length, &taken_away);
		if (!more)
			break;

		/* The record fits a line, since nothing longer is kept. */
		for (index = 0U; index < length; index++)
			text[index] = token[index];

		/* Ends it. */
		text[length] = '\0';

		/* A name taken out loses its lines. */
		if (taken_away) {
			zbl_config_unset(&menu->made, text);
			continue;
		}

		/* A line set is split at its '='. */
		equal = 0U;
		while (equal < length && text[equal] != '=')
			equal++;

		/* Ends the name and writes the line. */
		text[equal] = '\0';
		result = zbl_config_set(&menu->made, text, text + equal + 1U);
		if (result != ZBL_CONFIG_OK)
			return result;
	}

	/* Succeeded: every record is written. */
	return ZBL_CONFIG_OK;
}

/*
 * Reads the record that starts at an offset: its name, and the length of the
 * record without its NUL.  Returns 0 at the end of the records.  name points
 * past the '-' of a name taken out.
 */
static int
record_at(
	const struct zbl_menu *menu,
	size_t at,
	const char **name,
	size_t *name_length,
	size_t *length)
{
	const char *record;
	size_t size;
	size_t equal;

	/* Past the last record there is none. */
	if (at >= menu->edits_length)
		return 0;

	/* Measures the record. */
	record = menu->edits + at;
	size = 0U;
	while (record[size] != '\0')
		size++;

	/* Finds the '=' that ends a name. */
	equal = 0U;
	while (equal < size && record[equal] != '=')
		equal++;

	/* A record without '=' takes a name out and starts with '-'. */
	*length = size;
	*name = record;
	*name_length = equal;
	if (equal == size) {
		*name = record + 1;
		*name_length = size - 1U;
	}

	/* Succeeded: there is a record. */
	return 1;
}

/* Finds the record of a name; gives its offset and its length. */
static int
record_find(
	const struct zbl_menu *menu,
	const char *name,
	size_t name_length,
	size_t *at,
	size_t *length)
{
	const char *record_name;
	size_t record_name_length;
	size_t record_length;
	size_t offset;
	int more;
	int same;

	/* Walks the records comparing their names. */
	offset = 0U;
	for (;;) {
		/* Past the last record the name has none. */
		more = record_at(menu, offset, &record_name, &record_name_length, &record_length);
		if (!more)
			break;

		/* The names are compared whole, the case mattering. */
		same = 0;
		if (record_name_length == name_length)
			same = bytes_same(record_name, name, name_length);

		/* Gives the record found. */
		if (same) {
			*at = offset;
			*length = record_length;
			return 1;
		}

		offset += record_length + 1U;
	}

	/* The name has no record. */
	return 0;
}

/* Removes the record of a name, closing the gap. */
static void
record_remove(
	struct zbl_menu *menu,
	const char *name,
	size_t name_length)
{
	size_t at;
	size_t length;
	size_t index;
	int found;

	/* A name without a record has nothing to remove. */
	found = record_find(menu, name, name_length, &at, &length);
	if (!found)
		return;

	/* Moves the later records down over it and its NUL. */
	for (index = at + length + 1U; index < menu->edits_length; index++)
		menu->edits[index - length - 1U] = menu->edits[index];

	/* Shortens the records. */
	menu->edits_length -= length + 1U;
}

/*
 * Makes a name's record the given one, as the last: "name=value" of bytes, or
 * "-" and the name when taken_away.  Returns 0, changing nothing, when there
 * is no room.
 */
static int
record_put(
	struct zbl_menu *menu,
	const char *name,
	size_t name_length,
	const char *bytes,
	size_t length,
	int taken_away)
{
	size_t at;
	size_t old_length;
	size_t freed;
	size_t needed;
	size_t index;
	int found;

	/* The old record's room comes back. */
	freed = 0U;
	found = record_find(menu, name, name_length, &at, &old_length);
	if (found)
		freed = old_length + 1U;

	/* The new one takes its bytes, the '-' of a name taken out and the NUL. */
	needed = length + 1U;
	if (taken_away)
		needed++;

	/* Refuses a record beyond the room. */
	if (menu->edits_length - freed + needed > sizeof(menu->edits))
		return 0;

	/* Removes the old record. */
	record_remove(menu, name, name_length);

	/* Writes the new one at the end. */
	if (taken_away) {
		menu->edits[menu->edits_length] = '-';
		menu->edits_length++;
	}

	/* Copies its bytes and ends it. */
	for (index = 0U; index < length; index++)
		menu->edits[menu->edits_length + index] = bytes[index];

	/* Ends it with its NUL. */
	menu->edits[menu->edits_length + length] = '\0';
	menu->edits_length += length + 1U;

	/* Succeeded: the record is the last. */
	return 1;
}

/* Reports whether two runs of bytes are the same. */
static int
bytes_same(
	const char *first,
	const char *second,
	size_t length)
{
	size_t index;

	/* Compares every byte. */
	for (index = 0U; index < length; index++) {
		if (first[index] != second[index])
			return 0;
	}

	/* Reports the same bytes. */
	return 1;
}

/* Measures a string. */
static size_t
text_length(
	const char *string)
{
	size_t length;

	/* Counts the bytes before the NUL. */
	length = 0U;
	while (string[length] != '\0')
		length++;

	/* Reports the length. */
	return length;
}

/*
 * Reports whether writing name=value into a copy of the base, or taking the
 * name out when value is NULL, leaves it byte for byte.
 */
static int
base_keeps(
	struct zbl_menu *menu,
	const char *name,
	const char *value)
{
	enum zbl_config_result result;
	size_t index;
	int same;

	/* Takes a copy of the base. */
	for (index = 0U; index < menu->base.size; index++)
		menu->scratch.text[index] = menu->base.text[index];

	/* Then its size. */
	menu->scratch.size = menu->base.size;

	/* Makes the change on the copy. */
	if (value == NULL) {
		zbl_config_unset(&menu->scratch, name);
	} else {
		result = zbl_config_set(&menu->scratch, name, value);
		if (result != ZBL_CONFIG_OK)
			return 0;
	}

	/* Compares the copy with the base. */
	if (menu->scratch.size != menu->base.size)
		return 0;

	/* Byte for byte. */
	same = bytes_same((const char *)menu->scratch.text, (const char *)menu->base.text, menu->base.size);

	/* Reports whether nothing changed. */
	return same;
}

/* Says why a line cannot be written. */
static void
refuse_unwritable(
	struct zbl_menu *menu,
	enum zbl_config_result result)
{
	char sentence[ZBL_MENU_TEXT_SIZE];
	struct menu_text text;
	const char *reason;

	/* Words the editor's answer. */
	reason = zbl_config_result_name(result);
	menu_text_start(&text, sentence, sizeof(sentence));
	menu_text(&text, TEXT_UNWRITABLE);
	menu_text(&text, reason);
	menu_text(&text, ".");

	/* Shows it until the next key. */
	zbl_menu_refuse(menu, sentence);
}
