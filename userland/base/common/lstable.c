/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The table of the ls* commands: columns, rows, the choice of columns and
 * the four forms of output (lstable.h is the specification).
 */

#include "userland/base/common/lstable.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Marks an argument the unimplemented body does not read yet. */
#define UNUSED_PARAMETER(parameter) ((void)(parameter))

/*
 * Creates an empty table of the given columns.
 */
struct lstable *
lstable_create(
	const struct lstable_column *columns,
	size_t column_count,
	const char *json_root)
{
	UNUSED_PARAMETER(columns);
	UNUSED_PARAMETER(column_count);
	UNUSED_PARAMETER(json_root);

	/* Not implemented yet: no table can be made. */
	return NULL;
}

/*
 * Frees a table, its rows and every string it copied.
 */
void
lstable_destroy(
	struct lstable *table)
{
	UNUSED_PARAMETER(table);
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
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(list);
	UNUSED_PARAMETER(unknown);
	UNUSED_PARAMETER(unknown_size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Chooses every column, in the order of the command's array.
 */
int
lstable_select_all(
	struct lstable *table)
{
	UNUSED_PARAMETER(table);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells whether a column is among those chosen.
 */
int
lstable_column_shown(
	const struct lstable *table,
	size_t column)
{
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(column);

	/* Not implemented yet: no column is shown. */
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
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(format);
	UNUSED_PARAMETER(flags);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Adds a row after every row added so far.
 */
struct lstable_row *
lstable_add_row(
	struct lstable *table,
	struct lstable_row *parent)
{
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(parent);

	/* Not implemented yet. */
	errno = ENOSYS;
	return NULL;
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
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(text);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(number);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(number);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(value);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(row);
	UNUSED_PARAMETER(column);
	UNUSED_PARAMETER(bytes);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Prints the table in the chosen form.
 */
int
lstable_print(
	struct lstable *table,
	FILE *out)
{
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Prints every column of the command with its help text.
 */
int
lstable_list_columns(
	const struct lstable *table,
	FILE *out)
{
	UNUSED_PARAMETER(table);
	UNUSED_PARAMETER(out);

	/* Not implemented yet. */
	return ENOSYS;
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
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(text);
	UNUSED_PARAMETER(size);

	/* Not implemented yet. */
	return ENOSYS;
}

/*
 * Tells whether the current locale's codeset is UTF-8.
 */
int
lstable_utf8_locale(
	void)
{
	/* Not implemented yet: the ASCII tree is always safe. */
	return 0;
}
