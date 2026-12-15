/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The named places of vi: the marks a to z and the previous context.
 *
 * A mark is a line and an offset in it.  Every change to the buffer moves
 * the marks with the text; a mark whose line was removed waits, marked as
 * deleted, for the change that removed it to be taken back, and then goes
 * back to its line.
 */

#include "userland/base/vi/vi.h"

#include <stdlib.h>
#include <string.h>

static struct vi_mark *mark_named(struct vi_editor *editor, int name);
static void line_undo_follow(struct vi_editor *editor, enum vi_change_kind kind, const struct vi_change *change);
static void adjust_one(struct vi_mark *mark, enum vi_change_kind kind, const struct vi_change *change, unsigned long serial, size_t index);
static void adjust_insert_lines(struct vi_mark *mark, const struct vi_change *change, unsigned long serial, size_t index);
static void adjust_delete_lines(struct vi_mark *mark, const struct vi_change *change, unsigned long serial, size_t index);
static void adjust_split_line(struct vi_mark *mark, const struct vi_change *change);
static void adjust_join_line(struct vi_mark *mark, const struct vi_change *change);

/*
 * Puts a mark at a place.
 *
 * The name is a letter from a to z, or a backquote or an apostrophe for
 * the previous context.  Any other name does nothing.
 */
void
vi_mark_set(
	struct vi_editor *editor,
	int name,
	struct vi_position at)
{
	struct vi_mark *mark;

	/* Finds the mark the name stands for. */
	mark = mark_named(editor, name);
	if (mark == NULL)
		return;

	/* Puts the mark at the place, as a live mark. */
	memset(mark, 0, sizeof(*mark));
	mark->at = at;
	mark->set = 1;
}

/*
 * Reads the place of a mark.
 *
 * Returns 0 with the place, or -1 when the mark was never set, was on a
 * line that is gone, or has a name that is no mark.
 */
int
vi_mark_get(
	struct vi_editor *editor,
	int name,
	struct vi_position *at)
{
	struct vi_mark *mark;

	/* Finds the mark the name stands for. */
	mark = mark_named(editor, name);
	if (mark == NULL)
		return -1;

	/* A mark that was never set has no place. */
	if (!mark->set)
		return -1;

	/* A mark on a removed line has no place either. */
	if (mark->deleted)
		return -1;

	/* Succeeded: the place. */
	*at = mark->at;
	return 0;
}

/*
 * Remembers the cursor as the previous context, the place the commands that
 * return to the previous context go back to.
 */
void
vi_context_save(
	struct vi_editor *editor)
{
	/* The cursor becomes the previous context. */
	vi_mark_set(editor, '\'', editor->cursor);
}

/*
 * Forgets every mark and the previous context, as when the lines they
 * were on have been replaced.
 */
void
vi_marks_clear(
	struct vi_editor *editor)
{
	/* No mark is set. */
	memset(editor->marks, 0, sizeof(editor->marks));
	memset(&editor->context, 0, sizeof(editor->context));

	/* The line U would put back is gone with the lines. */
	editor->line_undo.valid = 0;
}

/*
 * Moves every mark with a change that was made to the buffer, or that was
 * taken back when reverse is set.
 *
 * serial and index name the change: the group it belongs to and its place
 * in the group.  A mark on lines that the change removes keeps them, so
 * that taking the change back puts the mark on its line again.
 */
void
vi_marks_adjust(
	struct vi_editor *editor,
	const struct vi_change *change,
	int reverse,
	unsigned long serial,
	size_t index)
{
	enum vi_change_kind kind;
	size_t number;

	/* A change taken back moves the marks as its opposite does. */
	kind = change->kind;
	if (reverse) {
		switch (kind) {
		case VI_CHANGE_INSERT_TEXT:
			kind = VI_CHANGE_DELETE_TEXT;
			break;
		case VI_CHANGE_DELETE_TEXT:
			kind = VI_CHANGE_INSERT_TEXT;
			break;
		case VI_CHANGE_SPLIT_LINE:
			kind = VI_CHANGE_JOIN_LINE;
			break;
		case VI_CHANGE_JOIN_LINE:
			kind = VI_CHANGE_SPLIT_LINE;
			break;
		case VI_CHANGE_INSERT_LINE:
			kind = VI_CHANGE_DELETE_LINE;
			break;
		case VI_CHANGE_DELETE_LINE:
			kind = VI_CHANGE_INSERT_LINE;
			break;
		}
	}

	/* A change inside a line leaves the places of the marks as they are. */
	if (kind == VI_CHANGE_INSERT_TEXT || kind == VI_CHANGE_DELETE_TEXT)
		return;

	/* The line U puts back moves with the text as well. */
	line_undo_follow(editor, kind, change);

	/* Moves the named marks, then the previous context. */
	for (number = 0; number < 26; number++) {
		adjust_one(&editor->marks[number], kind, change, serial, index);
	}

	/* The previous context follows the text too. */
	adjust_one(&editor->context, kind, change, serial, index);
}

/* Finds the mark a name stands for, or NULL for a name that is no mark. */
static struct vi_mark *
mark_named(
	struct vi_editor *editor,
	int name)
{
	/* The letters a to z are the named marks. */
	if (name >= 'a' && name <= 'z')
		return &editor->marks[name - 'a'];

	/* The backquote and the apostrophe are the same previous context. */
	if (name == '`' || name == '\'')
		return &editor->context;

	/* Nothing else names a mark. */
	return NULL;
}

/* Moves one mark with a change of the given kind. */
static void
adjust_one(
	struct vi_mark *mark,
	enum vi_change_kind kind,
	const struct vi_change *change,
	unsigned long serial,
	size_t index)
{
	/* A mark that was never set stays unset. */
	if (!mark->set)
		return;

	/* Chooses by what the change did to the lines. */
	switch (kind) {
	case VI_CHANGE_INSERT_LINE:
		adjust_insert_lines(mark, change, serial, index);
		break;
	case VI_CHANGE_DELETE_LINE:
		adjust_delete_lines(mark, change, serial, index);
		break;
	case VI_CHANGE_SPLIT_LINE:
		adjust_split_line(mark, change);
		break;
	case VI_CHANGE_JOIN_LINE:
		adjust_join_line(mark, change);
		break;
	default:
		break;
	}
}

/* Moves one mark when lines are put into the buffer. */
static void
adjust_insert_lines(
	struct vi_mark *mark,
	const struct vi_change *change,
	unsigned long serial,
	size_t index)
{
	/* A mark that waits for these very lines goes back onto its line. */
	if (mark->deleted) {
		if (mark->deleted_serial == serial && mark->deleted_index == index) {
			mark->at.line = change->line + mark->deleted_relative;
			mark->deleted = 0;
		}

		/* Whether it came back or not, it is not moved like a mark of the buffer. */
		return;
	}

	/* A mark on or below the new lines moves down. */
	if (mark->at.line >= change->line) {
		mark->at.line += change->count;
	}
}

/* Moves one mark when lines are taken out of the buffer. */
static void
adjust_delete_lines(
	struct vi_mark *mark,
	const struct vi_change *change,
	unsigned long serial,
	size_t index)
{
	/* A mark that already waits for other lines keeps waiting. */
	if (mark->deleted) {
		return;
	}

	/* A mark above the lines is not touched. */
	if (mark->at.line < change->line) {
		return;
	}

	/* A mark on one of the lines waits for them to come back. */
	if (mark->at.line < change->line + change->count) {
		mark->deleted = 1;
		mark->deleted_serial = serial;
		mark->deleted_index = index;
		mark->deleted_relative = mark->at.line - change->line;
		return;
	}

	/* A mark below the lines moves up. */
	mark->at.line -= change->count;
}

/* Moves one mark when a line is split in two. */
static void
adjust_split_line(
	struct vi_mark *mark,
	const struct vi_change *change)
{
	/* A mark that waits for removed lines is not on a line of the buffer. */
	if (mark->deleted) {
		return;
	}

	/* A mark on the part cut off goes with it to the new line; a mark below moves down. */
	if (mark->at.line == change->line && mark->at.offset >= change->offset) {
		mark->at.line++;
		mark->at.offset -= change->offset;
	} else if (mark->at.line > change->line) {
		mark->at.line++;
	}
}

/* Moves one mark when a line is joined to the one before it. */
static void
adjust_join_line(
	struct vi_mark *mark,
	const struct vi_change *change)
{
	/* A mark that waits for removed lines is not on a line of the buffer. */
	if (mark->deleted) {
		return;
	}

	/* A mark on the line that was joined on goes to the end of the first line; a mark below moves up. */
	if (mark->at.line == change->line + 1) {
		mark->at.line = change->line;
		mark->at.offset += change->offset;
	} else if (mark->at.line > change->line + 1) {
		mark->at.line--;
	}
}

/*
 * Notes the text of the cursor's line for U, unless it is the line that is
 * already noted.
 *
 * Called before each command: U puts a line back as it was when the cursor
 * came to it, so the text is taken when the line changes, and not again
 * while the cursor stays on it.
 */
void
vi_line_undo_note(
	struct vi_editor *editor)
{
	const struct vi_line *line;
	struct vi_line_undo *noted;
	char *text;

	/* The line that is noted already stays. */
	noted = &editor->line_undo;
	if (noted->valid && noted->line == editor->cursor.line)
		return;

	/* The text of the cursor's line is copied, with a NUL after it. */
	line = &editor->buffer.lines[editor->cursor.line];
	text = malloc(line->length + 1);
	free(noted->text);
	noted->text = text;
	noted->valid = 0;
	if (text == NULL)
		return;

	/* Notes the copy as the one to put back. */
	memcpy(text, line->text, line->length);
	text[line->length] = '\0';
	noted->line = editor->cursor.line;
	noted->length = line->length;
	noted->valid = 1;
}

/* Releases the text that U keeps. */
void
vi_line_undo_free(
	struct vi_editor *editor)
{
	free(editor->line_undo.text);
	memset(&editor->line_undo, 0, sizeof(editor->line_undo));
}

/* Moves the noted line of U with a change of the given kind; a line that goes is forgotten. */
static void
line_undo_follow(
	struct vi_editor *editor,
	enum vi_change_kind kind,
	const struct vi_change *change)
{
	struct vi_line_undo *noted;

	/* Nothing noted, nothing to move. */
	noted = &editor->line_undo;
	if (!noted->valid)
		return;

	/* Chooses by what the change did to the lines. */
	switch (kind) {
	case VI_CHANGE_INSERT_LINE:
		if (noted->line >= change->line) {
			noted->line += change->count;
		}

		break;
	case VI_CHANGE_DELETE_LINE:
		if (noted->line >= change->line + change->count) {
			noted->line -= change->count;
		} else if (noted->line >= change->line) {
			noted->valid = 0;
		}

		break;
	case VI_CHANGE_SPLIT_LINE:
		if (noted->line > change->line) {
			noted->line++;
		}

		break;
	case VI_CHANGE_JOIN_LINE:
		if (noted->line == change->line + 1) {
			noted->valid = 0;
		} else if (noted->line > change->line + 1) {
			noted->line--;
		}

		break;
	default:
		break;
	}
}
