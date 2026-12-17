/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the ls* commands: columns, rows, the choice of columns and
 * the four forms of output (lstable.h is the specification).
 *
 * A table keeps its rows in the order they were added, each with its depth
 * and parent, so the tree of the aligned form is drawn from the order alone:
 * a row has a later sibling when the next row at its depth or above, before
 * the tree ends, is at its depth.  A cell is a small tagged value; the text
 * of a number or a size is made when the table is printed, because the
 * choice of LSTABLE_BYTES is made then.
 */

#include "userland/base/common/lstable.h"

#include <ctype.h>
#include <errno.h>
#include <langinfo.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* How many rows the row array holds when the first row is added. */
#define LSTABLE_ROW_CAPACITY_FIRST	16U

/* The flags lstable_set_format accepts. */
#define LSTABLE_FLAGS_ALL	(LSTABLE_NO_HEADINGS | LSTABLE_ASCII | LSTABLE_BYTES)

/* The most columns a command's array may hold. */
#define LSTABLE_COLUMN_MAX	255U

/*
 * What a cell holds, and so how it is shown and what it is in JSON.
 *
 * UNSET is zero so that a cleared array of cells is a row nothing was set in.
 */
enum lstable_cell_kind {
	LSTABLE_CELL_UNSET = 0,
	LSTABLE_CELL_TEXT,
	LSTABLE_CELL_NUMBER,
	LSTABLE_CELL_SIGNED,
	LSTABLE_CELL_BOOL,
	LSTABLE_CELL_SIZE
};

/*
 * One cell of a row: what was set and its value.
 *
 * A text cell owns a copy of its text.  The other kinds keep their value in
 * number (a signed number is stored as its two's complement bit pattern),
 * and are turned into text only when the table is printed.
 */
struct lstable_cell {
	enum lstable_cell_kind kind;
	char *text;
	uint64_t number;
};

/*
 * One row of a table.
 *
 * A row is allocated by lstable_add_row and lives until its table is
 * destroyed.  index is its place in the table's row array; depth is 0 for a
 * row at the top; cells holds one cell for each of the command's columns.
 */
struct lstable_row {
	struct lstable *table;
	struct lstable_row *parent;
	size_t index;
	size_t depth;
	struct lstable_cell *cells;
};

/*
 * A table: the command's columns, the choice of them, the form of output
 * and the rows.
 *
 * columns is the command's own array and is only read.  selected holds
 * indexes into it, in the order they are shown.  json_root is a copy.
 */
struct lstable {
	const struct lstable_column *columns;
	size_t column_count;
	char *json_root;
	size_t selected[LSTABLE_SELECTED_MAX];
	size_t selected_count;
	unsigned int format;
	unsigned int flags;
	struct lstable_row **rows;
	size_t row_count;
	size_t row_capacity;
};

/* The pieces of the tree in the box-drawing form, as UTF-8. */
static const char lstable_tree_vertical[] = "\xe2\x94\x82 ";
static const char lstable_tree_branch[] = "\xe2\x94\x9c\xe2\x94\x80";
static const char lstable_tree_last[] = "\xe2\x94\x94\xe2\x94\x80";

/* The pieces of the tree in the ASCII form. */
static const char lstable_tree_vertical_ascii[] = "| ";
static const char lstable_tree_branch_ascii[] = "|-";
static const char lstable_tree_last_ascii[] = "`-";

/* The letters of the units lstable_format_size writes, by power of 1024. */
static const char lstable_unit_letters[] = "BKMGTPE";

static char *lstable_copy_string(const char *text, size_t length);
static size_t lstable_find_column(const struct lstable *table, const char *name, size_t length);
static void lstable_report_unknown(char *unknown, size_t unknown_size, const char *name, size_t length);
static size_t lstable_text_width(const char *text);
static const char *lstable_cell_text(const struct lstable *table, const struct lstable_cell *cell, char *buffer, size_t size);
static void lstable_clear_cell(struct lstable_cell *cell);
static struct lstable_cell *lstable_cell_for_set(struct lstable_row *row, size_t column);
static int lstable_set_scalar(struct lstable_row *row, size_t column, enum lstable_cell_kind kind, uint64_t number);
static int lstable_has_later_sibling(const struct lstable *table, const struct lstable_row *row);
static void lstable_write_tree_prefix(FILE *out, const struct lstable *table, const struct lstable_row *row);
static void lstable_put_spaces(FILE *out, size_t count);
static void lstable_write_raw(FILE *out, const char *text);
static void lstable_write_pairs_value(FILE *out, const char *text);
static void lstable_write_json_string(FILE *out, const char *text);
static void lstable_pairs_key(const char *name, char *key);
static void lstable_lower_key(const char *name, char *key);
static void lstable_write_json_cell(FILE *out, const struct lstable *table, const struct lstable_cell *cell);
static void lstable_print_aligned_line(FILE *out, const struct lstable *table, const struct lstable_row *row, const size_t *widths);
static void lstable_print_aligned(const struct lstable *table, FILE *out);
static void lstable_print_raw(const struct lstable *table, FILE *out);
static void lstable_print_pairs(const struct lstable *table, FILE *out);
static void lstable_print_json(const struct lstable *table, FILE *out);
static int lstable_finish_stream(FILE *out);

/*
 * Creates an empty table of the given columns.
 */
struct lstable *
lstable_create(
	const struct lstable_column *columns,
	size_t column_count,
	const char *json_root)
{
	struct lstable *table;
	size_t i;
	size_t name_length;
	int tree_columns;

	/* Refuses a column array or a root name that is missing. */
	if (columns == NULL || json_root == NULL)
		return NULL;

	/* Refuses a number of columns the commands never have. */
	if (column_count == 0 || column_count > LSTABLE_COLUMN_MAX)
		return NULL;

	/* Checks every column's name and counts the columns with a tree. */
	tree_columns = 0;
	for (i = 0; i < column_count; i++) {
		if (columns[i].name == NULL)
			return NULL;

		name_length = strlen(columns[i].name);
		if (name_length == 0)
			return NULL;
		if (name_length >= LSTABLE_NAME_MAX)
			return NULL;

		if ((columns[i].flags & LSTABLE_COLUMN_TREE) != 0)
			tree_columns++;
	}

	/* A table draws the tree in one column only. */
	if (tree_columns > 1)
		return NULL;

	/* Allocates the table. */
	table = malloc(sizeof(*table));
	if (table == NULL)
		return NULL;

	/* Starts the table empty, in the aligned form. */
	memset(table, 0, sizeof(*table));
	table->columns = columns;
	table->column_count = column_count;
	table->format = LSTABLE_FORMAT_ALIGNED;

	/* Keeps a copy of the name of the JSON array. */
	table->json_root = lstable_copy_string(json_root, strlen(json_root));
	if (table->json_root == NULL) {
		free(table);
		return NULL;
	}

	/* Shows the DEFAULT columns, in the order of the array. */
	for (i = 0; i < column_count; i++) {
		if (i >= LSTABLE_SELECTED_MAX)
			break;
		if ((columns[i].flags & LSTABLE_COLUMN_DEFAULT) != 0) {
			table->selected[table->selected_count] = i;
			table->selected_count++;
		}
	}

	/* Succeeded: the caller owns the table. */
	return table;
}

/*
 * Frees a table, its rows and every string it copied.
 */
void
lstable_destroy(
	struct lstable *table)
{
	size_t i;
	size_t j;
	struct lstable_row *row;

	/* Accepts NULL, as free does. */
	if (table == NULL)
		return;

	/* Frees each row with the text its cells own. */
	for (i = 0; i < table->row_count; i++) {
		row = table->rows[i];
		for (j = 0; j < table->column_count; j++)
			free(row->cells[j].text);
		free(row->cells);
		free(row);
	}

	/* Frees what the table itself owns. */
	free(table->rows);
	free(table->json_root);
	free(table);
}

/*
 * Chooses the columns shown from the argument of -o.
 */
int
lstable_select(
	struct lstable *table,
	const char *list,
	char *unknown,
	size_t unknown_size)
{
	size_t chosen[LSTABLE_SELECTED_MAX];
	size_t chosen_count;
	const char *start;
	const char *end;
	size_t length;
	size_t column;

	/* Starts the report of an unknown name as "", for every way out. */
	if (unknown != NULL && unknown_size >= 1)
		unknown[0] = '\0';

	/* Refuses a table or a list that is missing. */
	if (table == NULL || list == NULL)
		return EINVAL;

	/* Starts from nothing, or from the columns already chosen after a '+'. */
	chosen_count = 0;
	start = list;
	if (*start == '+') {
		start++;
		for (chosen_count = 0; chosen_count < table->selected_count; chosen_count++)
			chosen[chosen_count] = table->selected[chosen_count];
	}

	/* Looks up each element of the list, up to the comma that ends it. */
	for (;;) {
		end = start;
		while (*end != ',' && *end != '\0')
			end++;
		length = (size_t)(end - start);

		/* Refuses an element that names no column, an empty one included. */
		column = lstable_find_column(table, start, length);
		if (column >= table->column_count) {
			lstable_report_unknown(unknown, unknown_size, start, length);
			return EINVAL;
		}

		/* Refuses a choice larger than a table may show. */
		if (chosen_count >= LSTABLE_SELECTED_MAX)
			return EINVAL;

		/* Adds the column to the choice. */
		chosen[chosen_count] = column;
		chosen_count++;

		/* Ends at the end of the list. */
		if (*end == '\0')
			break;
		start = end + 1;
	}

	/* Replaces the table's choice with the new one. */
	memcpy(table->selected, chosen, chosen_count * sizeof(chosen[0]));
	table->selected_count = chosen_count;

	/* Succeeded: the columns are chosen. */
	return 0;
}

/*
 * Chooses every column, in the order of the command's array.
 */
int
lstable_select_all(
	struct lstable *table)
{
	size_t i;

	/* Refuses a missing table. */
	if (table == NULL)
		return EINVAL;

	/* Refuses a command with more columns than a choice may hold. */
	if (table->column_count > LSTABLE_SELECTED_MAX)
		return EINVAL;

	/* Chooses every column in order. */
	for (i = 0; i < table->column_count; i++)
		table->selected[i] = i;
	table->selected_count = table->column_count;

	/* Succeeded: every column is chosen. */
	return 0;
}

/*
 * Tells whether a column is among those chosen.
 */
int
lstable_column_shown(
	const struct lstable *table,
	size_t column)
{
	size_t i;

	/* A missing table shows nothing. */
	if (table == NULL)
		return 0;

	/* A column the command does not have is not shown. */
	if (column >= table->column_count)
		return 0;

	/* Looks for the column in the choice. */
	for (i = 0; i < table->selected_count; i++) {
		if (table->selected[i] == column)
			return 1;
	}

	/* The column is not chosen. */
	return 0;
}

/*
 * Sets the form of output and its options.
 */
int
lstable_set_format(
	struct lstable *table,
	unsigned int format,
	unsigned int flags)
{
	/* Refuses a missing table. */
	if (table == NULL)
		return EINVAL;

	/* Refuses a form that is not one of the four. */
	if (format > LSTABLE_FORMAT_JSON)
		return EINVAL;

	/* Refuses an option that does not exist. */
	if ((flags & ~LSTABLE_FLAGS_ALL) != 0)
		return EINVAL;

	/* Keeps the new form and options. */
	table->format = format;
	table->flags = flags;

	/* Succeeded: the form is set. */
	return 0;
}

/*
 * Adds a row after every row added so far.
 */
struct lstable_row *
lstable_add_row(
	struct lstable *table,
	struct lstable_row *parent)
{
	struct lstable_row *row;
	struct lstable_row *ancestor;
	struct lstable_row **rows;
	size_t capacity;

	/* Refuses a missing table. */
	if (table == NULL) {
		errno = EINVAL;
		return NULL;
	}

	/* Refuses a parent that belongs to another table. */
	if (parent != NULL && parent->table != table) {
		errno = EINVAL;
		return NULL;
	}

	/*
	 * A parent must be the last row or one of its ancestors, so that the
	 * rows stay in the order of a depth-first walk of the tree.
	 */
	if (parent != NULL) {
		ancestor = NULL;
		if (table->row_count > 0)
			ancestor = table->rows[table->row_count - 1];
		while (ancestor != NULL && ancestor != parent)
			ancestor = ancestor->parent;
		if (ancestor == NULL) {
			errno = EINVAL;
			return NULL;
		}
	}

	/* Makes room in the row array when it is full. */
	if (table->row_count >= table->row_capacity) {
		capacity = LSTABLE_ROW_CAPACITY_FIRST;
		if (table->row_capacity != 0) {
			if (table->row_capacity > SIZE_MAX / 2 / sizeof(rows[0])) {
				errno = ENOMEM;
				return NULL;
			}
			capacity = table->row_capacity * 2;
		}

		rows = realloc(table->rows, capacity * sizeof(rows[0]));
		if (rows == NULL) {
			errno = ENOMEM;
			return NULL;
		}
		table->rows = rows;
		table->row_capacity = capacity;
	}

	/* Allocates the row. */
	row = malloc(sizeof(*row));
	if (row == NULL) {
		errno = ENOMEM;
		return NULL;
	}

	/* Allocates its cells, all unset. */
	row->cells = calloc(table->column_count, sizeof(row->cells[0]));
	if (row->cells == NULL) {
		free(row);
		errno = ENOMEM;
		return NULL;
	}

	/* Places the row last in the tree. */
	row->table = table;
	row->parent = parent;
	row->index = table->row_count;
	row->depth = 0;
	if (parent != NULL)
		row->depth = parent->depth + 1;
	table->rows[table->row_count] = row;
	table->row_count++;

	/* Succeeded: the caller may fill the new row. */
	return row;
}

/*
 * Sets a cell to a text.
 */
int
lstable_set_text(
	struct lstable_row *row,
	size_t column,
	const char *text)
{
	struct lstable_cell *cell;
	char *copy;

	/* Refuses a row, column or text that is not usable. */
	cell = lstable_cell_for_set(row, column);
	if (cell == NULL)
		return EINVAL;
	if (text == NULL)
		return EINVAL;

	/* Copies the text before the cell lets go of its old value. */
	copy = lstable_copy_string(text, strlen(text));
	if (copy == NULL)
		return ENOMEM;

	/* Replaces the old value of the cell. */
	lstable_clear_cell(cell);
	cell->kind = LSTABLE_CELL_TEXT;
	cell->text = copy;

	/* Succeeded: the cell shows the text. */
	return 0;
}

/*
 * Sets a cell to an unsigned number.
 */
int
lstable_set_number(
	struct lstable_row *row,
	size_t column,
	uint64_t number)
{
	int error;

	/* Stores the number as an unsigned value. */
	error = lstable_set_scalar(row, column, LSTABLE_CELL_NUMBER, number);
	if (error != 0)
		return error;

	/* Succeeded: the cell shows the number. */
	return 0;
}

/*
 * Sets a cell to a signed number.
 */
int
lstable_set_signed(
	struct lstable_row *row,
	size_t column,
	int64_t number)
{
	int error;

	/* Stores the bit pattern of the number, read back as signed. */
	error = lstable_set_scalar(row, column, LSTABLE_CELL_SIGNED, (uint64_t)number);
	if (error != 0)
		return error;

	/* Succeeded: the cell shows the number. */
	return 0;
}

/*
 * Sets a cell to a truth value.
 */
int
lstable_set_bool(
	struct lstable_row *row,
	size_t column,
	int value)
{
	uint64_t truth;
	int error;

	/* Any nonzero value is true. */
	truth = 0;
	if (value != 0)
		truth = 1;

	/* Stores the truth value. */
	error = lstable_set_scalar(row, column, LSTABLE_CELL_BOOL, truth);
	if (error != 0)
		return error;

	/* Succeeded: the cell shows the truth value. */
	return 0;
}

/*
 * Sets a cell to a size in bytes.
 */
int
lstable_set_size(
	struct lstable_row *row,
	size_t column,
	uint64_t bytes)
{
	int error;

	/* Stores the size; how it is shown is decided when printing. */
	error = lstable_set_scalar(row, column, LSTABLE_CELL_SIZE, bytes);
	if (error != 0)
		return error;

	/* Succeeded: the cell shows the size. */
	return 0;
}

/*
 * Prints the table in the chosen form.
 */
int
lstable_print(
	struct lstable *table,
	FILE *out)
{
	int error;

	/* Refuses a missing table or stream. */
	if (table == NULL || out == NULL)
		return EINVAL;

	/* Writes the table in the chosen form. */
	if (table->format == LSTABLE_FORMAT_RAW) {
		lstable_print_raw(table, out);
	} else if (table->format == LSTABLE_FORMAT_PAIRS) {
		lstable_print_pairs(table, out);
	} else if (table->format == LSTABLE_FORMAT_JSON) {
		lstable_print_json(table, out);
	} else {
		lstable_print_aligned(table, out);
	}

	/* Reports whether the stream took everything. */
	error = lstable_finish_stream(out);
	if (error != 0)
		return error;

	/* Succeeded: the table is written. */
	return 0;
}

/*
 * Prints every column of the command with its help text.
 */
int
lstable_list_columns(
	const struct lstable *table,
	FILE *out)
{
	size_t i;
	size_t widest;
	size_t width;
	const char *help;
	int error;

	/* Refuses a missing table or stream. */
	if (table == NULL || out == NULL)
		return EINVAL;

	/* Finds the widest name, which sets where the help text starts. */
	widest = 0;
	for (i = 0; i < table->column_count; i++) {
		width = lstable_text_width(table->columns[i].name);
		if (width > widest)
			widest = width;
	}

	/* Writes one line for each column. */
	for (i = 0; i < table->column_count; i++) {
		fputs(table->columns[i].name, out);

		help = table->columns[i].help;
		if (help != NULL && help[0] != '\0') {
			width = lstable_text_width(table->columns[i].name);
			lstable_put_spaces(out, widest - width + 2);
			fputs(help, out);
		}

		fputc('\n', out);
	}

	/* Reports whether the stream took everything. */
	error = lstable_finish_stream(out);
	if (error != 0)
		return error;

	/* Succeeded: the columns are listed. */
	return 0;
}

/*
 * Writes a size in bytes in the short form with a binary unit.
 */
int
lstable_format_size(
	uint64_t bytes,
	char *text,
	size_t size)
{
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	unsigned int unit;
	uint64_t whole;
	uint64_t remainder;
	uint64_t divisor;
	uint64_t tenth;
	size_t length;

	/* Refuses a missing buffer or one with no room for the NUL. */
	if (text == NULL || size == 0)
		return EINVAL;

	/* Below 1024 the size is the plain number of bytes. */
	if (bytes < 1024) {
		snprintf(buffer, sizeof(buffer), "%lluB", (unsigned long long)bytes);
	} else {
		/* Finds the largest unit not larger than the size. */
		unit = 1;
		while (unit < 6 && (bytes >> (10 * (unit + 1))) != 0)
			unit++;

		/* Splits the size into whole units and the remainder. */
		divisor = (uint64_t)1 << (10 * unit);
		whole = bytes >> (10 * unit);
		remainder = bytes & (divisor - 1);

		/*
		 * Rounds the remainder half up to a tenth of the unit.  The
		 * remainder is below 2^60, so ten times it fits in 64 bits.
		 */
		tenth = (remainder * 10 + divisor / 2) / divisor;

		/* A tenth of 10 carries into the whole part. */
		if (tenth == 10) {
			whole++;
			tenth = 0;
		}

		/* A whole part of 1024 is one of the next unit, if there is one. */
		if (whole == 1024 && unit < 6) {
			whole = 1;
			tenth = 0;
			unit++;
		}

		/*
		 * Writes the number and its unit, leaving out a ".0".  The whole
		 * part is at most 1024 and the tenth one digit, so both fit the
		 * narrower types used here.
		 */
		if (tenth == 0) {
			snprintf(buffer, sizeof(buffer), "%u%c", (unsigned int)whole, lstable_unit_letters[unit]);
		} else {
			snprintf(buffer, sizeof(buffer), "%u.%c%c",
				 (unsigned int)whole,
				 (int)('0' + tenth),
				 lstable_unit_letters[unit]);
		}
	}

	/* Refuses a buffer too small for the text and the NUL. */
	length = strlen(buffer);
	if (length + 1 > size) {
		text[0] = '\0';
		return ENOBUFS;
	}

	/* Hands the text to the caller. */
	memcpy(text, buffer, length + 1);

	/* Succeeded: the text is written. */
	return 0;
}

/*
 * Tells whether the current locale's codeset is UTF-8.
 */
int
lstable_utf8_locale(
	void)
{
	const char *codeset;
	int difference;

	/* Asks the locale for the name of its codeset. */
	codeset = nl_langinfo(CODESET);
	if (codeset == NULL)
		return 0;

	/* Accepts the two usual spellings of UTF-8. */
	difference = strcasecmp(codeset, "UTF-8");
	if (difference == 0)
		return 1;
	difference = strcasecmp(codeset, "utf8");
	if (difference == 0)
		return 1;

	/* Any other codeset cannot show the box-drawing characters. */
	return 0;
}

/*
 * Makes a copy of the first length bytes of a string, with a NUL.
 */
static char *
lstable_copy_string(
	const char *text,
	size_t length)
{
	char *copy;

	/* Allocates room for the bytes and the NUL. */
	copy = malloc(length + 1);
	if (copy == NULL)
		return NULL;

	/* Copies the bytes and ends the string. */
	memcpy(copy, text, length);
	copy[length] = '\0';

	/* Succeeded: the caller owns the copy. */
	return copy;
}

/*
 * Finds the column whose name is the given bytes, without regard to case.
 *
 * Gives the column count when no column has that name.
 */
static size_t
lstable_find_column(
	const struct lstable *table,
	const char *name,
	size_t length)
{
	size_t i;
	size_t name_length;
	int difference;

	/* An empty name is no column's name. */
	if (length == 0)
		return table->column_count;

	/* Compares the name with each column's name. */
	for (i = 0; i < table->column_count; i++) {
		name_length = strlen(table->columns[i].name);
		if (name_length != length)
			continue;

		difference = strncasecmp(table->columns[i].name, name, length);
		if (difference == 0)
			return i;
	}

	/* Reports that no column has the name. */
	return table->column_count;
}

/*
 * Writes the name of an unknown column into the caller's buffer, cut to fit.
 */
static void
lstable_report_unknown(
	char *unknown,
	size_t unknown_size,
	const char *name,
	size_t length)
{
	/* The caller may not want the name. */
	if (unknown == NULL || unknown_size == 0)
		return;

	/* Cuts the name to the room there is, keeping the NUL. */
	if (length > unknown_size - 1)
		length = unknown_size - 1;

	/* Writes the name. */
	memcpy(unknown, name, length);
	unknown[length] = '\0';
}

/*
 * Counts the columns a UTF-8 text takes: the bytes that are not continuation
 * bytes.
 */
static size_t
lstable_text_width(
	const char *text)
{
	size_t width;
	const unsigned char *byte;

	/* Counts each byte that starts a character. */
	width = 0;
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if ((*byte & 0xC0U) != 0x80U)
			width++;
	}

	/* Reports the width. */
	return width;
}

/*
 * Gives the text a cell shows, made in the buffer when the cell is a number.
 *
 * An unset cell is "".  The buffer must be LSTABLE_SIZE_TEXT_MAX bytes.
 */
static const char *
lstable_cell_text(
	const struct lstable *table,
	const struct lstable_cell *cell,
	char *buffer,
	size_t size)
{
	/* Shows each kind of cell in its own way. */
	switch (cell->kind) {
	case LSTABLE_CELL_TEXT:
		return cell->text;
	case LSTABLE_CELL_NUMBER:
		snprintf(buffer, size, "%llu", (unsigned long long)cell->number);
		return buffer;
	case LSTABLE_CELL_SIGNED:
		snprintf(buffer, size, "%lld", (long long)(int64_t)cell->number);
		return buffer;
	case LSTABLE_CELL_BOOL:
		if (cell->number != 0)
			return "1";
		return "0";
	case LSTABLE_CELL_SIZE:
		if ((table->flags & LSTABLE_BYTES) != 0) {
			snprintf(buffer, size, "%llu", (unsigned long long)cell->number);
		} else {
			lstable_format_size(cell->number, buffer, size);
		}
		return buffer;
	default:
		break;
	}

	/* An unset cell shows nothing. */
	return "";
}

/*
 * Lets go of what a cell holds and makes it unset.
 */
static void
lstable_clear_cell(
	struct lstable_cell *cell)
{
	/* Frees the text a text cell owns. */
	free(cell->text);
	cell->text = NULL;
	cell->kind = LSTABLE_CELL_UNSET;
	cell->number = 0;
}

/*
 * Finds the cell a setter is to change, or NULL when row or column is out of
 * range.
 */
static struct lstable_cell *
lstable_cell_for_set(
	struct lstable_row *row,
	size_t column)
{
	/* A missing row has no cells. */
	if (row == NULL)
		return NULL;

	/* A column the command does not have has no cell. */
	if (column >= row->table->column_count)
		return NULL;

	/* Succeeded: the cell is in the row's array. */
	return &row->cells[column];
}

/*
 * Sets a cell to a kind that keeps its value in a number.
 */
static int
lstable_set_scalar(
	struct lstable_row *row,
	size_t column,
	enum lstable_cell_kind kind,
	uint64_t number)
{
	struct lstable_cell *cell;

	/* Refuses a row or column that is not usable. */
	cell = lstable_cell_for_set(row, column);
	if (cell == NULL)
		return EINVAL;

	/* Replaces the old value of the cell. */
	lstable_clear_cell(cell);
	cell->kind = kind;
	cell->number = number;

	/* Succeeded: the cell holds the value. */
	return 0;
}

/*
 * Tells whether a later row is a child of the same parent as this row.
 *
 * Rows are in depth-first order, so the first later row that is not deeper
 * than this one ends its subtree: it is a sibling when it is as deep.
 */
static int
lstable_has_later_sibling(
	const struct lstable *table,
	const struct lstable_row *row)
{
	size_t i;
	const struct lstable_row *later;

	/* Looks for the row that ends this row's subtree. */
	for (i = row->index + 1; i < table->row_count; i++) {
		later = table->rows[i];
		if (later->depth > row->depth)
			continue;

		/* A row as deep as this one, under the same parent, is a sibling. */
		if (later->depth == row->depth && later->parent == row->parent)
			return 1;

		/* A shallower row ends the parent's children. */
		return 0;
	}

	/* The tree ended without a later sibling. */
	return 0;
}

/*
 * Writes the tree's lines before the text of a row's cell.
 */
static void
lstable_write_tree_prefix(
	FILE *out,
	const struct lstable *table,
	const struct lstable_row *row)
{
	const char *vertical;
	const char *branch;
	const char *last;
	const struct lstable_row *ancestor;
	size_t level;
	size_t steps;
	size_t i;
	int later;

	/* A row at the top has no prefix. */
	if (row->depth == 0)
		return;

	/* Chooses the characters the lines are drawn with. */
	vertical = lstable_tree_vertical;
	branch = lstable_tree_branch;
	last = lstable_tree_last;
	if ((table->flags & LSTABLE_ASCII) != 0) {
		vertical = lstable_tree_vertical_ascii;
		branch = lstable_tree_branch_ascii;
		last = lstable_tree_last_ascii;
	}

	/*
	 * Draws a line for each ancestor level below the top, outermost
	 * first: a line goes on while that ancestor has later siblings.
	 */
	for (level = 1; level < row->depth; level++) {
		ancestor = row;
		steps = row->depth - level;
		for (i = 0; i < steps; i++)
			ancestor = ancestor->parent;

		later = lstable_has_later_sibling(table, ancestor);
		if (later != 0) {
			fputs(vertical, out);
		} else {
			fputs("  ", out);
		}
	}

	/* Draws the branch to the row itself. */
	later = lstable_has_later_sibling(table, row);
	if (later != 0) {
		fputs(branch, out);
	} else {
		fputs(last, out);
	}
}

/*
 * Writes a number of spaces.
 */
static void
lstable_put_spaces(
	FILE *out,
	size_t count)
{
	size_t i;

	/* Writes the spaces one by one. */
	for (i = 0; i < count; i++)
		fputc(' ', out);
}

/*
 * Writes a text for the RAW form: spaces, control characters and backslashes
 * as \x and two hexadecimal digits.
 */
static void
lstable_write_raw(
	FILE *out,
	const char *text)
{
	const unsigned char *byte;

	/* Writes each byte, escaped when it would break the line apart. */
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (*byte <= 0x20U || *byte == 0x7fU || *byte == '\\') {
			fprintf(out, "\\x%02x", (unsigned int)*byte);
		} else {
			fputc((int)*byte, out);
		}
	}
}

/*
 * Writes a value for the PAIRS form: quotes, backslashes, backquotes, dollar
 * signs and control characters as \x and two hexadecimal digits.
 */
static void
lstable_write_pairs_value(
	FILE *out,
	const char *text)
{
	const unsigned char *byte;

	/* Writes each byte, escaped when a shell would read it as syntax. */
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (*byte < 0x20U ||
		    *byte == 0x7fU ||
		    *byte == '"' ||
		    *byte == '\\' ||
		    *byte == '`' ||
		    *byte == '$') {
			fprintf(out, "\\x%02x", (unsigned int)*byte);
		} else {
			fputc((int)*byte, out);
		}
	}
}

/*
 * Writes a JSON string with its quotes.
 */
static void
lstable_write_json_string(
	FILE *out,
	const char *text)
{
	const unsigned char *byte;

	/* Opens the string. */
	fputc('"', out);

	/* Writes each byte, escaping what JSON does not allow as it is. */
	for (byte = (const unsigned char *)text; *byte != '\0'; byte++) {
		if (*byte == '"') {
			fputs("\\\"", out);
		} else if (*byte == '\\') {
			fputs("\\\\", out);
		} else if (*byte < 0x20U) {
			fprintf(out, "\\u%04x", (unsigned int)*byte);
		} else {
			fputc((int)*byte, out);
		}
	}

	/* Closes the string. */
	fputc('"', out);
}

/*
 * Makes the KEY of the PAIRS form from a column's name: every character that
 * is not a letter, a digit or '_' becomes '_'.
 */
static void
lstable_pairs_key(
	const char *name,
	char *key)
{
	size_t i;
	unsigned char byte;
	int alphanumeric;

	/* Replaces each unsafe character. */
	for (i = 0; name[i] != '\0'; i++) {
		byte = (unsigned char)name[i];
		alphanumeric = isalnum(byte);
		if (alphanumeric != 0 || byte == '_') {
			key[i] = (char)byte;
		} else {
			key[i] = '_';
		}
	}
	key[i] = '\0';
}

/*
 * Makes the key of the JSON form from a column's name: the name in lower
 * case.
 */
static void
lstable_lower_key(
	const char *name,
	char *key)
{
	size_t i;

	/* Lowers each letter. */
	for (i = 0; name[i] != '\0'; i++)
		key[i] = (char)tolower((unsigned char)name[i]);
	key[i] = '\0';
}

/*
 * Writes the value of a cell in the JSON form.
 */
static void
lstable_write_json_cell(
	FILE *out,
	const struct lstable *table,
	const struct lstable_cell *cell)
{
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	const char *text;

	/* Writes each kind of cell as the JSON value it stands for. */
	switch (cell->kind) {
	case LSTABLE_CELL_TEXT:
		lstable_write_json_string(out, cell->text);
		break;
	case LSTABLE_CELL_NUMBER:
	case LSTABLE_CELL_SIGNED:
		text = lstable_cell_text(table, cell, buffer, sizeof(buffer));
		fputs(text, out);
		break;
	case LSTABLE_CELL_BOOL:
		if (cell->number != 0) {
			fputs("true", out);
		} else {
			fputs("false", out);
		}
		break;
	case LSTABLE_CELL_SIZE:
		text = lstable_cell_text(table, cell, buffer, sizeof(buffer));
		if ((table->flags & LSTABLE_BYTES) != 0) {
			fputs(text, out);
		} else {
			lstable_write_json_string(out, text);
		}
		break;
	default:
		fputs("null", out);
		break;
	}
}

/*
 * Writes one line of the aligned form: the headings when row is NULL.
 *
 * Padding is held back until something follows it on the line, so a line
 * has no trailing spaces.
 */
static void
lstable_print_aligned_line(
	FILE *out,
	const struct lstable *table,
	const struct lstable_row *row,
	const size_t *widths)
{
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	const struct lstable_column *column;
	const char *text;
	size_t pending;
	size_t width;
	size_t i;
	int right;
	int tree;

	/* Writes each chosen column's cell. */
	pending = 0;
	for (i = 0; i < table->selected_count; i++) {
		column = &table->columns[table->selected[i]];

		/* Takes the text, and notes the tree prefix if this cell has one. */
		tree = 0;
		if (row == NULL) {
			text = column->name;
		} else {
			text = lstable_cell_text(table, &row->cells[table->selected[i]], buffer, sizeof(buffer));
			if ((column->flags & LSTABLE_COLUMN_TREE) != 0)
				tree = 1;
		}
		width = lstable_text_width(text);
		if (tree != 0)
			width += row->depth * 2;

		/* Separates the cell from the one before it. */
		if (i > 0)
			pending++;

		/* A right-aligned cell is padded before its text. */
		right = 0;
		if ((column->flags & LSTABLE_COLUMN_RIGHT) != 0)
			right = 1;
		if (right != 0)
			pending += widths[i] - width;

		/* Writes the cell, after the padding that was held back. */
		if (width > 0) {
			lstable_put_spaces(out, pending);
			pending = 0;
			if (tree != 0)
				lstable_write_tree_prefix(out, table, row);
			fputs(text, out);
		}

		/* A left-aligned cell is padded after its text. */
		if (right == 0)
			pending += widths[i] - width;
	}

	/* Ends the line. */
	fputc('\n', out);
}

/*
 * Prints the table in the aligned form.
 */
static void
lstable_print_aligned(
	const struct lstable *table,
	FILE *out)
{
	size_t widths[LSTABLE_SELECTED_MAX];
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	const struct lstable_column *column;
	const struct lstable_row *row;
	const char *text;
	size_t width;
	size_t i;
	size_t j;

	/* Starts each column as wide as its heading. */
	for (i = 0; i < table->selected_count; i++) {
		column = &table->columns[table->selected[i]];
		widths[i] = lstable_text_width(column->name);
	}

	/* Widens each column to its widest cell, tree lines included. */
	for (j = 0; j < table->row_count; j++) {
		row = table->rows[j];
		for (i = 0; i < table->selected_count; i++) {
			column = &table->columns[table->selected[i]];
			text = lstable_cell_text(table, &row->cells[table->selected[i]], buffer, sizeof(buffer));
			width = lstable_text_width(text);
			if ((column->flags & LSTABLE_COLUMN_TREE) != 0)
				width += row->depth * 2;
			if (width > widths[i])
				widths[i] = width;
		}
	}

	/* Writes the headings unless they are turned off. */
	if ((table->flags & LSTABLE_NO_HEADINGS) == 0)
		lstable_print_aligned_line(out, table, NULL, widths);

	/* Writes each row. */
	for (j = 0; j < table->row_count; j++)
		lstable_print_aligned_line(out, table, table->rows[j], widths);
}

/*
 * Prints the table in the RAW form.
 */
static void
lstable_print_raw(
	const struct lstable *table,
	FILE *out)
{
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	const char *text;
	size_t i;
	size_t j;

	/* Writes the headings unless they are turned off. */
	if ((table->flags & LSTABLE_NO_HEADINGS) == 0) {
		for (i = 0; i < table->selected_count; i++) {
			if (i > 0)
				fputc(' ', out);
			lstable_write_raw(out, table->columns[table->selected[i]].name);
		}
		fputc('\n', out);
	}

	/* Writes each row, a cell at a time. */
	for (j = 0; j < table->row_count; j++) {
		for (i = 0; i < table->selected_count; i++) {
			if (i > 0)
				fputc(' ', out);
			text = lstable_cell_text(table, &table->rows[j]->cells[table->selected[i]], buffer, sizeof(buffer));
			lstable_write_raw(out, text);
		}
		fputc('\n', out);
	}
}

/*
 * Prints the table in the PAIRS form.
 */
static void
lstable_print_pairs(
	const struct lstable *table,
	FILE *out)
{
	char buffer[LSTABLE_SIZE_TEXT_MAX];
	char key[LSTABLE_NAME_MAX];
	const char *text;
	size_t i;
	size_t j;

	/* Writes each row as KEY="value" pairs. */
	for (j = 0; j < table->row_count; j++) {
		for (i = 0; i < table->selected_count; i++) {
			if (i > 0)
				fputc(' ', out);

			lstable_pairs_key(table->columns[table->selected[i]].name, key);
			fputs(key, out);
			fputs("=\"", out);

			text = lstable_cell_text(table, &table->rows[j]->cells[table->selected[i]], buffer, sizeof(buffer));
			lstable_write_pairs_value(out, text);
			fputc('"', out);
		}
		fputc('\n', out);
	}
}

/*
 * Prints the table in the JSON form.
 */
static void
lstable_print_json(
	const struct lstable *table,
	FILE *out)
{
	char key[LSTABLE_NAME_MAX];
	size_t i;
	size_t j;

	/* Opens the object and the array of rows. */
	fputs("{\n   ", out);
	lstable_write_json_string(out, table->json_root);
	fputs(": [\n", out);

	/* Writes each row as one flat object. */
	for (j = 0; j < table->row_count; j++) {
		fputs("      {", out);
		for (i = 0; i < table->selected_count; i++) {
			if (i > 0)
				fputs(", ", out);

			lstable_lower_key(table->columns[table->selected[i]].name, key);
			lstable_write_json_string(out, key);
			fputs(": ", out);
			lstable_write_json_cell(out, table, &table->rows[j]->cells[table->selected[i]]);
		}
		fputc('}', out);

		/* Rows are separated by commas, the last has none. */
		if (j + 1 < table->row_count)
			fputc(',', out);
		fputc('\n', out);
	}

	/* Closes the array and the object. */
	fputs("   ]\n}\n", out);
}

/*
 * Flushes a stream and reports whether it took everything written to it.
 *
 * The printing functions do not check each write: stdio keeps the error of
 * any of them in the stream, and the flush adds the one it finds itself.
 */
static int
lstable_finish_stream(
	FILE *out)
{
	int flushed;
	int failed;

	/* Pushes out what stdio holds. */
	flushed = fflush(out);

	/* Asks whether any earlier write failed. */
	failed = ferror(out);

	/* Reports a failed flush or an earlier failed write. */
	if (flushed != 0)
		return EIO;
	if (failed != 0)
		return EIO;

	/* Succeeded: everything reached the stream. */
	return 0;
}
