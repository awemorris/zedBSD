/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The rows of the boot loader's command line.
 *
 * Output is folded into rows of the grid's width as it arrives, and the last
 * ZBL_OK_KEPT_MAX rows are kept in a ring.  After the rows but one have been
 * begun since the last key, the output waits before it begins the next one,
 * which leaves the bottom row for the question.  Under the output a foot, a
 * head and the line being typed, is seen; the screen shows the last rows of
 * the two together.
 *
 * This part is free of the C library, of global data and of the firmware.
 */

#include "bootloader/common/ok-screen.h"

/* The narrowest and the lowest grid. */
#define SCREEN_COLUMNS_MIN 20U
#define SCREEN_ROWS_MIN 5U

static unsigned size_bound(unsigned size, unsigned minimum, unsigned maximum);
static size_t head_length(const char *head);
static char foot_byte(const char *head, size_t length_of_head, const struct zbl_ok_line *line, size_t position);
static const struct zbl_ok_row *row_at(const struct zbl_ok_screen *screen, unsigned index);
static struct zbl_ok_row *row_last(struct zbl_ok_screen *screen);
static struct zbl_ok_row *row_new(struct zbl_ok_screen *screen);
static int row_begin(struct zbl_ok_screen *screen);
static void row_append(struct zbl_ok_row *row, char character);
static void view_empty(struct zbl_ok_view *view);

/*
 * Empties the output and takes the size of the grid.
 */
void
zbl_ok_screen_init(
	struct zbl_ok_screen *screen,
	unsigned columns,
	unsigned rows)
{
	/* Refuses a call without its screen. */
	if (screen == 0)
		return;

	/* Moves the size into the range the rows are kept for. */
	screen->columns = size_bound(columns, SCREEN_COLUMNS_MIN, ZBL_OK_COLUMNS_MAX);
	screen->rows = size_bound(rows, SCREEN_ROWS_MIN, ZBL_OK_ROWS_MAX);

	/* Forgets the rows and begins a page. */
	screen->first = 0;
	screen->count = 0;
	screen->open = 0;
	screen->shown = 0;
	screen->paused = 0;
}

/*
 * Adds a whole row with a row of the logo.
 *
 * The row is cut to the width, is not counted in a page and ends a row that
 * is not ended.
 */
void
zbl_ok_screen_row_add(
	struct zbl_ok_screen *screen,
	const char *text,
	int mark)
{
	struct zbl_ok_row *row;
	size_t index;

	/* Refuses a call without its screen or its text. */
	if (screen == 0 || text == 0)
		return;

	/* Takes a new row and keeps the logo's mark with it. */
	row = row_new(screen);
	row->mark = mark;

	/* Copies the text up to the width. */
	for (index = 0; text[index] != '\0' && row->length < screen->columns; index++)
		row_append(row, text[index]);

	screen->open = 0;
}

/*
 * Adds output and returns how many bytes were taken.
 *
 * Fewer than all are taken when a page is full; the output then waits until
 * a page or a row more is asked for, and takes nothing while it waits.
 */
size_t
zbl_ok_screen_write(
	struct zbl_ok_screen *screen,
	const char *bytes,
	size_t length)
{
	struct zbl_ok_row *row;
	size_t index;
	char character;
	int begun;
	int needed;

	/* Refuses a call without its screen or bytes. */
	if (screen == 0 || bytes == 0)
		return 0;

	/* Nothing is taken while the output waits. */
	if (screen->paused)
		return 0;

	/* Puts one byte after another into the rows. */
	for (index = 0; index < length; index++) {
		character = bytes[index];

		/* A newline ends the open row, or makes an empty row of its own. */
		if (character == '\n') {
			/* With no open row, the newline begins the row it ends. */
			if (!screen->open) {
				begun = row_begin(screen);
				if (!begun)
					return index;
			}

			screen->open = 0;
			continue;
		}

		/* A new row is needed when none is open or the open one is full. */
		needed = 0;
		if (!screen->open) {
			needed = 1;
		} else {
			/* A full open row is folded. */
			row = row_last(screen);
			if (row->length >= screen->columns)
				needed = 1;
		}

		/* Begins the new row, and waits instead when the page is full. */
		if (needed) {
			begun = row_begin(screen);
			if (!begun)
				return index;

			/* The bytes that follow go on in it. */
			screen->open = 1;
		}

		/* Adds the byte to the open row. */
		row = row_last(screen);
		row_append(row, character);
	}

	/* Succeeded: every byte was taken. */
	return length;
}

/*
 * Ends a row that is not ended.
 */
void
zbl_ok_screen_fresh(
	struct zbl_ok_screen *screen)
{
	/* Refuses a call without its screen. */
	if (screen == 0)
		return;

	screen->open = 0;
}

/*
 * Tells whether the output waits for a key.
 */
int
zbl_ok_screen_paused(
	const struct zbl_ok_screen *screen)
{
	/* Refuses a call without its screen. */
	if (screen == 0)
		return 0;

	/* Succeeded: says whether a page is full. */
	return screen->paused;
}

/*
 * Lets the output go on by another page.
 */
void
zbl_ok_screen_page(
	struct zbl_ok_screen *screen)
{
	/* Refuses a call without its screen. */
	if (screen == 0)
		return;

	/* Counts the rows of the page from the start again. */
	screen->shown = 0;
	screen->paused = 0;
}

/*
 * Lets the output go on by one row.
 */
void
zbl_ok_screen_row_more(
	struct zbl_ok_screen *screen)
{
	/* Refuses a call without its screen. */
	if (screen == 0)
		return;

	/* Leaves room for one more row in the page. */
	screen->shown = screen->rows - 2U;
	screen->paused = 0;
}

/*
 * Makes the foot a part of the output, ends its row and starts a new page.
 *
 * A row that is not ended is ended first.  An empty head with an empty line
 * makes one empty row.
 */
void
zbl_ok_screen_keep(
	struct zbl_ok_screen *screen,
	const char *head,
	const struct zbl_ok_line *line)
{
	struct zbl_ok_row *row;
	size_t length_of_head;
	size_t total;
	size_t position;
	char character;

	/* Refuses a call without its screen. */
	if (screen == 0)
		return;

	/* The foot starts on a row of its own. */
	screen->open = 0;

	/* Copies the head and the line into new rows. */
	if (head != 0) {
		length_of_head = head_length(head);
		total = length_of_head;

		/* A line is a part of the foot when there is one. */
		if (line != 0)
			total += line->length;

		row = row_new(screen);
		for (position = 0; position < total; position++) {
			/* A row that is full is followed by another. */
			if (row->length >= screen->columns)
				row = row_new(screen);

			character = foot_byte(head, length_of_head, line, position);
			row_append(row, character);
		}
	}

	/* Begins a page. */
	screen->shown = 0;
	screen->paused = 0;
}

/*
 * Gives one of the seen rows, from 0 at the top.
 *
 * The output is followed by the foot, the head and the line, or by the
 * cursor alone when head is NULL; the last rows of the whole are seen.
 */
void
zbl_ok_screen_view(
	const struct zbl_ok_screen *screen,
	const char *head,
	const struct zbl_ok_line *line,
	unsigned index,
	struct zbl_ok_view *view)
{
	const struct zbl_ok_row *row;
	size_t length_of_head;
	size_t foot_length;
	size_t cursor_position;
	size_t position;
	size_t start;
	size_t total;
	size_t cursor_row;
	size_t skipped;
	size_t seen;
	unsigned cursor_column;
	unsigned copied;
	char character;

	/* Refuses a call without its view. */
	if (view == 0)
		return;

	/* Starts with an empty row. */
	view_empty(view);

	/* Refuses a call without its screen or a row outside the grid. */
	if (screen == 0 || index >= screen->rows)
		return;

	/* Works out how long the foot is, where its cursor is and how many rows there are in all. */
	length_of_head = 0;
	foot_length = 0;
	if (head != 0) {
		length_of_head = head_length(head);
		foot_length = length_of_head;
		cursor_position = length_of_head;

		/* The cursor is in the line when there is one, else after the head. */
		if (line != 0) {
			foot_length += line->length;
			cursor_position += line->cursor;
		}

		total = screen->count + foot_length / screen->columns + 1U;
		cursor_row = screen->count + cursor_position / screen->columns;
		cursor_column = (unsigned)(cursor_position % screen->columns);
	} else {
		/* With no foot the cursor is at the end of an open row that has room, else on a row of its own. */
		cursor_row = screen->count;
		cursor_column = 0;

		/* An open row holds the cursor after its last byte while it has room. */
		if (screen->open) {
			row = row_at(screen, screen->count - 1U);
			if (row->length < screen->columns) {
				cursor_row = screen->count - 1U;
				cursor_column = row->length;
			}
		}

		total = cursor_row + 1U;
	}

	/* Skips the rows above the screen. */
	skipped = 0;
	if (total > screen->rows)
		skipped = total - screen->rows;

	/* A row below the whole is empty. */
	seen = skipped + index;
	if (seen >= total)
		return;

	/* Copies a kept row, or the part of the foot that falls on this row. */
	if (seen < screen->count) {
		row = row_at(screen, (unsigned)seen);
		for (copied = 0; copied < row->length; copied++)
			view->text[copied] = row->text[copied];

		view->text[copied] = '\0';
		view->length = copied;
		view->mark = row->mark;
	} else if (head != 0) {
		start = (seen - screen->count) * screen->columns;
		copied = 0;
		for (position = start; position < start + screen->columns && position < foot_length; position++) {
			character = foot_byte(head, length_of_head, line, position);
			view->text[copied] = character;
			copied++;
		}

		view->text[copied] = '\0';
		view->length = copied;
	}

	/* Shows the cursor when it is on this row. */
	if (seen == cursor_row)
		view->cursor = (int)cursor_column;
}

/* Moves a size into its range. */
static unsigned
size_bound(
	unsigned size,
	unsigned minimum,
	unsigned maximum)
{
	/* Refuses a size below the range. */
	if (size < minimum)
		return minimum;

	/* Refuses a size above the range. */
	if (size > maximum)
		return maximum;

	/* Succeeded: the size is in the range. */
	return size;
}

/* Counts the bytes of a head. */
static size_t
head_length(
	const char *head)
{
	size_t length;

	/* Walks to the NUL. */
	for (length = 0; head[length] != '\0'; length++) {
	}

	/* Succeeded: the length without the NUL. */
	return length;
}

/* Gives one byte of the foot, which is the head followed by the line. */
static char
foot_byte(
	const char *head,
	size_t length_of_head,
	const struct zbl_ok_line *line,
	size_t position)
{
	/* The first bytes are the head's. */
	if (position < length_of_head)
		return head[position];

	/* Succeeded: the rest are the line's. */
	return line->text[position - length_of_head];
}

/* Finds a kept row, counted from the oldest. */
static const struct zbl_ok_row *
row_at(
	const struct zbl_ok_screen *screen,
	unsigned index)
{
	const struct zbl_ok_row *row;

	/* The ring starts at first. */
	row = &screen->kept[(screen->first + index) % ZBL_OK_KEPT_MAX];

	/* Succeeded: the row. */
	return row;
}

/* Finds the newest row, which is the open one when a row is open. */
static struct zbl_ok_row *
row_last(
	struct zbl_ok_screen *screen)
{
	struct zbl_ok_row *row;

	/* The newest row is the last of the count. */
	row = &screen->kept[(screen->first + screen->count - 1U) % ZBL_OK_KEPT_MAX];

	/* Succeeded: the row. */
	return row;
}

/* Adds an empty row at the end, dropping the oldest when the ring is full. */
static struct zbl_ok_row *
row_new(
	struct zbl_ok_screen *screen)
{
	struct zbl_ok_row *row;

	/* Makes the oldest row's place free when every place is taken. */
	if (screen->count == ZBL_OK_KEPT_MAX) {
		screen->first = (screen->first + 1U) % ZBL_OK_KEPT_MAX;
		screen->count--;
	}

	/* Empties the row after the newest. */
	screen->count++;
	row = row_last(screen);
	row->text[0] = '\0';
	row->length = 0;
	row->mark = ZBL_OK_NO_MARK;

	/* Succeeded: the new row. */
	return row;
}

/* Begins a row of output, unless the page is full and the output must wait; returns 0 then. */
static int
row_begin(
	struct zbl_ok_screen *screen)
{
	/* The bottom row of the grid is left for the question. */
	if (screen->shown >= screen->rows - 1U) {
		screen->paused = 1;
		return 0;
	}

	(void)row_new(screen);
	screen->shown++;

	/* Succeeded: a row was begun. */
	return 1;
}

/* Adds a byte to a row that has room for it. */
static void
row_append(
	struct zbl_ok_row *row,
	char character)
{
	row->text[row->length] = character;
	row->length++;
	row->text[row->length] = '\0';
}

/* Makes a view an empty row with no cursor and no mark. */
static void
view_empty(
	struct zbl_ok_view *view)
{
	view->text[0] = '\0';
	view->length = 0;
	view->cursor = -1;
	view->mark = ZBL_OK_NO_MARK;
}
