/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The line typed at the boot loader's command line.
 *
 * A key is first turned into what it asks for, so that a Control letter and
 * the key with the same meaning are done by the same code.  The text is
 * kept ended by a NUL at its length.  A part cut from the line replaces the
 * cut text only when it has at least one byte.  The lines typed before are
 * copied into the line when they are shown, so editing one does not change
 * what is kept.
 *
 * This part is free of the C library, of global data and of the firmware.
 */

#include "bootloader/common/ok-line.h"

#include "bootloader/common/boot-override.h"

/* What a key asks the line to do. */
enum line_action {
	LINE_NOTHING = 0,
	LINE_INSERT,
	LINE_ERASE_BEFORE,
	LINE_ERASE_AT,
	LINE_LEFT,
	LINE_RIGHT,
	LINE_START,
	LINE_END,
	LINE_CUT_ALL,
	LINE_CUT_TAIL,
	LINE_CUT_WORD,
	LINE_PUT,
	LINE_OLDER,
	LINE_NEWER,
	LINE_ENTER,
	LINE_ESCAPE
};

static enum line_action key_action(const struct zbl_menu_key *key);
static enum line_action character_action(const struct zbl_menu_key *key);
static enum line_action control_action(char character);
static int insert_bytes(struct zbl_ok_line *line, const char *bytes, size_t length);
static void erase_range(struct zbl_ok_line *line, size_t start, size_t end);
static int cut_range(struct zbl_ok_line *line, size_t start, size_t end);
static size_t word_start(const struct zbl_ok_line *line);
static size_t text_copy(char *destination, const char *source);
static void line_show(struct zbl_ok_line *line, const char *text);
static int line_older(struct zbl_ok_line *line);
static int line_newer(struct zbl_ok_line *line);
static int line_blank(const struct zbl_ok_line *line);
static int text_equal(const char *first, const char *second);
static void history_add(struct zbl_ok_line *line);

/*
 * Empties the line, the cut text and the history.
 */
void
zbl_ok_line_init(
	struct zbl_ok_line *line)
{
	/* Refuses a call without its line. */
	if (line == 0)
		return;

	/* Empties the line and the cut text. */
	line->text[0] = '\0';
	line->length = 0;
	line->cursor = 0;
	line->cut[0] = '\0';
	line->cut_length = 0;

	/* Forgets the lines typed before. */
	line->history_count = 0;
	line->back = 0;
	line->aside[0] = '\0';
}

/*
 * Takes one key.
 *
 * Says whether the line or its cursor changed, or that Return or Escape was
 * typed; the line is as it was for those two.
 */
enum zbl_ok_line_result
zbl_ok_line_key(
	struct zbl_ok_line *line,
	const struct zbl_menu_key *key)
{
	enum line_action action;
	size_t start;
	int changed;

	/* Refuses a call without its line or key. */
	if (line == 0 || key == 0)
		return ZBL_OK_LINE_SAME;

	/* Names what the key asks for. */
	action = key_action(key);

	/* Does it, and notes whether the line or the cursor changed. */
	changed = 0;
	switch (action) {
	case LINE_INSERT:
		changed = insert_bytes(line, &key->character, 1U);
		break;
	case LINE_ERASE_BEFORE:
		/* There is nothing before the cursor at the start. */
		if (line->cursor > 0U) {
			erase_range(line, line->cursor - 1U, line->cursor);
			changed = 1;
		}

		break;
	case LINE_ERASE_AT:
		/* There is nothing at the cursor at the end. */
		if (line->cursor < line->length) {
			erase_range(line, line->cursor, line->cursor + 1U);
			changed = 1;
		}

		break;
	case LINE_LEFT:
		/* The cursor stays at the start. */
		if (line->cursor > 0U) {
			line->cursor--;
			changed = 1;
		}

		break;
	case LINE_RIGHT:
		/* The cursor stays at the end. */
		if (line->cursor < line->length) {
			line->cursor++;
			changed = 1;
		}

		break;
	case LINE_START:
		/* Moves to the start when it is not there. */
		if (line->cursor != 0U) {
			line->cursor = 0;
			changed = 1;
		}

		break;
	case LINE_END:
		/* Moves to the end when it is not there. */
		if (line->cursor != line->length) {
			line->cursor = line->length;
			changed = 1;
		}

		break;
	case LINE_CUT_ALL:
		changed = cut_range(line, 0U, line->length);
		break;
	case LINE_CUT_TAIL:
		changed = cut_range(line, line->cursor, line->length);
		break;
	case LINE_CUT_WORD:
		/* Cuts from the start of the word to the cursor. */
		start = word_start(line);
		changed = cut_range(line, start, line->cursor);
		break;
	case LINE_PUT:
		changed = insert_bytes(line, line->cut, line->cut_length);
		break;
	case LINE_OLDER:
		changed = line_older(line);
		break;
	case LINE_NEWER:
		changed = line_newer(line);
		break;
	case LINE_ENTER:
		return ZBL_OK_LINE_ENTERED;
	case LINE_ESCAPE:
		return ZBL_OK_LINE_ESCAPED;
	case LINE_NOTHING:
		break;
	}

	/* A key that changed nothing needs no redraw. */
	if (!changed)
		return ZBL_OK_LINE_SAME;

	/* Succeeded: the line is to be drawn again. */
	return ZBL_OK_LINE_CHANGED;
}

/*
 * Puts the line into the history when remember is not 0, and empties it.
 *
 * A blank line and a repeat of the newest line are not kept.
 */
void
zbl_ok_line_done(
	struct zbl_ok_line *line,
	int remember)
{
	/* Refuses a call without its line. */
	if (line == 0)
		return;

	/* Keeps the line if asked to. */
	if (remember)
		history_add(line);

	/* Starts a new line, which is the person's own. */
	line->text[0] = '\0';
	line->length = 0;
	line->cursor = 0;
	line->back = 0;
}

/*
 * Makes a text the one that Control-Y puts in; it is cut to the room.
 */
void
zbl_ok_line_cut_set(
	struct zbl_ok_line *line,
	const char *bytes,
	size_t length)
{
	size_t index;

	/* Refuses a call without its line or its text. */
	if (line == 0 || bytes == 0)
		return;

	/* Copies the text up to the longest line or a NUL. */
	for (index = 0; index < length && index < ZBL_OK_LINE_MAX; index++) {
		/* A NUL ends the text. */
		if (bytes[index] == '\0')
			break;

		/* Keeps the byte. */
		line->cut[index] = bytes[index];
	}

	line->cut[index] = '\0';
	line->cut_length = index;
}

/* Names what a key asks the line to do. */
static enum line_action
key_action(
	const struct zbl_menu_key *key)
{
	enum line_action action;

	/* A key with a name asks for one thing; a character is told apart below. */
	switch (key->kind) {
	case ZBL_MENU_KEY_CHARACTER:
		action = character_action(key);
		return action;
	case ZBL_MENU_KEY_UP:
		return LINE_OLDER;
	case ZBL_MENU_KEY_DOWN:
		return LINE_NEWER;
	case ZBL_MENU_KEY_LEFT:
		return LINE_LEFT;
	case ZBL_MENU_KEY_RIGHT:
		return LINE_RIGHT;
	case ZBL_MENU_KEY_HOME:
		return LINE_START;
	case ZBL_MENU_KEY_END:
		return LINE_END;
	case ZBL_MENU_KEY_ENTER:
		return LINE_ENTER;
	case ZBL_MENU_KEY_ESCAPE:
		return LINE_ESCAPE;
	case ZBL_MENU_KEY_BACKSPACE:
		return LINE_ERASE_BEFORE;
	case ZBL_MENU_KEY_DELETE:
		return LINE_ERASE_AT;
	case ZBL_MENU_KEY_NONE:
	case ZBL_MENU_KEY_PAGE_UP:
	case ZBL_MENU_KEY_PAGE_DOWN:
	case ZBL_MENU_KEY_OTHER:
		break;
	}

	/* Every other key is ignored. */
	return LINE_NOTHING;
}

/* Names what a character key asks for: with Control, a command; with Alt, nothing. */
static enum line_action
character_action(
	const struct zbl_menu_key *key)
{
	enum line_action action;

	/* A character with Alt is ignored. */
	if ((key->modifiers & ZBL_BOOT_OVERRIDE_ALT) != 0U)
		return LINE_NOTHING;

	/* A character with Control is a command. */
	if ((key->modifiers & ZBL_BOOT_OVERRIDE_KMSG) != 0U) {
		action = control_action(key->character);
		return action;
	}

	/* Only space to tilde is typed. */
	if (key->character < 0x20 || key->character > 0x7e)
		return LINE_NOTHING;

	/* Succeeded: the character is typed. */
	return LINE_INSERT;
}

/* Names what a Control letter asks for, in either case. */
static enum line_action
control_action(
	char character)
{
	/* Each letter is a command of the line. */
	switch (character) {
	case 'h':
	case 'H':
		return LINE_ERASE_BEFORE;
	case 'd':
	case 'D':
		return LINE_ERASE_AT;
	case 'b':
	case 'B':
		return LINE_LEFT;
	case 'f':
	case 'F':
		return LINE_RIGHT;
	case 'a':
	case 'A':
		return LINE_START;
	case 'e':
	case 'E':
		return LINE_END;
	case 'u':
	case 'U':
		return LINE_CUT_ALL;
	case 'k':
	case 'K':
		return LINE_CUT_TAIL;
	case 'w':
	case 'W':
		return LINE_CUT_WORD;
	case 'y':
	case 'Y':
		return LINE_PUT;
	case 'p':
	case 'P':
		return LINE_OLDER;
	case 'n':
	case 'N':
		return LINE_NEWER;
	default:
		break;
	}

	/* Every other Control character is ignored. */
	return LINE_NOTHING;
}

/* Puts bytes in at the cursor, as many as fit; returns 0 when none did. */
static int
insert_bytes(
	struct zbl_ok_line *line,
	const char *bytes,
	size_t length)
{
	size_t room;
	size_t count;
	size_t index;

	/* Takes only as many bytes as the line has room for. */
	room = ZBL_OK_LINE_MAX - line->length;
	count = length;
	if (count > room)
		count = room;

	/* A full line, or nothing to put, changes nothing. */
	if (count == 0U)
		return 0;

	/* Moves the rest of the line, and its NUL, up to make the gap. */
	for (index = line->length + 1U; index > line->cursor; index--)
		line->text[index - 1U + count] = line->text[index - 1U];

	/* Fills the gap. */
	for (index = 0; index < count; index++)
		line->text[line->cursor + index] = bytes[index];

	line->length += count;
	line->cursor += count;

	/* Succeeded: the line grew. */
	return 1;
}

/* Removes the bytes from start up to end and leaves the cursor at start. */
static void
erase_range(
	struct zbl_ok_line *line,
	size_t start,
	size_t end)
{
	size_t index;
	size_t count;

	/* Moves the rest of the line, and its NUL, down over the gap. */
	count = end - start;
	for (index = end; index <= line->length; index++)
		line->text[index - count] = line->text[index];

	line->length -= count;
	line->cursor = start;
}

/* Cuts the bytes from start up to end; returns 0 when there are none. */
static int
cut_range(
	struct zbl_ok_line *line,
	size_t start,
	size_t end)
{
	size_t index;

	/* Keeps the text cut before when there is nothing to cut. */
	if (end <= start)
		return 0;

	/* Keeps the cut bytes for Control-Y. */
	for (index = start; index < end; index++)
		line->cut[index - start] = line->text[index];

	line->cut[end - start] = '\0';
	line->cut_length = end - start;

	/* Takes them out of the line. */
	erase_range(line, start, end);

	/* Succeeded: the line shrank. */
	return 1;
}

/* Finds the start of the blanks and the word before the cursor. */
static size_t
word_start(
	const struct zbl_ok_line *line)
{
	size_t position;

	/* Skips back over the blanks. */
	position = line->cursor;
	while (position > 0U && line->text[position - 1U] == ' ')
		position--;

	/* Skips back over the word. */
	while (position > 0U && line->text[position - 1U] != ' ')
		position--;

	/* Succeeded: the cut starts here. */
	return position;
}

/* Copies a text of the longest line or less with its NUL; returns its length. */
static size_t
text_copy(
	char *destination,
	const char *source)
{
	size_t index;

	/* Copies up to the NUL or the longest line. */
	for (index = 0; index < ZBL_OK_LINE_MAX; index++) {
		/* The NUL ends the text. */
		if (source[index] == '\0')
			break;

		/* Copies the byte. */
		destination[index] = source[index];
	}

	destination[index] = '\0';

	/* Succeeded: how many bytes were copied. */
	return index;
}

/* Shows a text as the line, with the cursor at its end. */
static void
line_show(
	struct zbl_ok_line *line,
	const char *text)
{
	line->length = text_copy(line->text, text);
	line->cursor = line->length;
}

/* Shows the line typed before the one shown; returns 0 at the oldest. */
static int
line_older(
	struct zbl_ok_line *line)
{
	/* There is nothing older than the oldest line. */
	if (line->back >= line->history_count)
		return 0;

	/* Keeps the person's own line before the first step back. */
	if (line->back == 0U)
		(void)text_copy(line->aside, line->text);

	/* Shows the older line. */
	line->back++;
	line_show(line, line->history[line->history_count - line->back]);

	/* Succeeded: another line is shown. */
	return 1;
}

/* Shows the line typed after the one shown, or the person's own; returns 0 when it is shown already. */
static int
line_newer(
	struct zbl_ok_line *line)
{
	/* The person's own line is the newest of all. */
	if (line->back == 0U)
		return 0;

	/* Shows the next newer line, at last the person's own. */
	line->back--;
	if (line->back == 0U) {
		line_show(line, line->aside);
	} else {
		line_show(line, line->history[line->history_count - line->back]);
	}

	/* Succeeded: another line is shown. */
	return 1;
}

/* Tells whether the line holds nothing but blanks. */
static int
line_blank(
	const struct zbl_ok_line *line)
{
	size_t index;

	/* Looks for a byte that is not a blank. */
	for (index = 0; index < line->length; index++) {
		/* Any other byte makes the line worth keeping. */
		if (line->text[index] != ' ')
			return 0;
	}

	/* Succeeded: only blanks, or nothing. */
	return 1;
}

/* Tells whether two texts ended by a NUL are the same. */
static int
text_equal(
	const char *first,
	const char *second)
{
	size_t index;

	/* Compares up to the end of the first text. */
	for (index = 0; first[index] != '\0'; index++) {
		/* A different byte makes the texts differ. */
		if (first[index] != second[index])
			return 0;
	}

	/* The second text ends there too. */
	if (second[index] != '\0')
		return 0;

	/* Succeeded: the texts are the same. */
	return 1;
}

/* Adds the line to the history, dropping the oldest when it is full. */
static void
history_add(
	struct zbl_ok_line *line)
{
	unsigned index;
	int blank;
	int same;

	/* A blank line is not worth keeping. */
	blank = line_blank(line);
	if (blank)
		return;

	/* A repeat of the newest line is not kept again. */
	if (line->history_count > 0U) {
		same = text_equal(line->text, line->history[line->history_count - 1U]);
		if (same)
			return;
	}

	/* Moves every line down one place to make room for the new one. */
	if (line->history_count == ZBL_OK_HISTORY_MAX) {
		for (index = 1U; index < ZBL_OK_HISTORY_MAX; index++)
			(void)text_copy(line->history[index - 1U], line->history[index]);

		line->history_count--;
	}

	/* Keeps the line as the newest. */
	(void)text_copy(line->history[line->history_count], line->text);
	line->history_count++;
}
