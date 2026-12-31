/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The GLSL compiler's packing of variables into vectors: whether the
 * variables of one kind a shader uses fit into a table of rows of four
 * components, packed as the OpenGL ES Shading Language 1.00
 * specification's Appendix A, section 7, packs them.  A link of a web
 * page's program holds the uniforms of each stage and the varyings to the
 * numbers of vectors OpenGL ES reports with it.  Only whether they fit is
 * reported: nothing is placed where this packing puts it.
 */

#include "internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The columns of a row of the table, and the bit of each row that says which are taken. */
#define PACK_COLUMNS	4U

/* The kinds of variables, in the order they are placed (a bool or an int as the float of its size). */
#define PACK_MAT4	0U
#define PACK_MAT2	1U
#define PACK_VEC4	2U
#define PACK_MAT3	3U
#define PACK_VEC3	4U
#define PACK_VEC2	5U
#define PACK_FLOAT	6U

/*
 * One variable of the table: its kind, how many columns it takes, and the
 * rows it takes (an array's elements together).
 */
struct pack_item {
	unsigned kind;
	unsigned width;
	unsigned rows;
};

/*
 * The variables of a table: the items collected, the rows the table has,
 * and whether a variable has already made them too much to fit.
 */
struct pack_list {
	struct pack_item *items;
	unsigned count;
	unsigned capacity;
	unsigned rows;
	int over;
};

static void pack_type(struct pack_list *list, const struct glsl_type *type);
static void pack_basic(struct pack_list *list, const struct glsl_type *type, unsigned length);
static int pack_compare(const void *first, const void *second);
static int pack_place(const struct pack_list *list, unsigned char *table);
static int pack_column(unsigned char *table, unsigned rows, unsigned count);
static void pack_mark(unsigned char *table, unsigned first, unsigned count, unsigned mask);

/*
 * Reports in *fits whether the variables of one kind (GLSL_VAR_UNIFORM,
 * GLSL_VAR_INPUT or GLSL_VAR_OUTPUT) a shader uses fit into rows of four
 * components.  The built-ins and the compiler's own uniforms are not
 * counted.  Returns 0, or ENOMEM.
 */
int
glsl_pack_fits(
	const struct glsl_shader *shader,
	unsigned where,
	unsigned rows,
	int *fits)
{
	const struct glsl_symbol *symbol;
	struct pack_list list;
	unsigned char *table;
	int differs;

	/* Room for as many variables as the table has components, and a byte a row. */
	list.count = 0U;
	list.capacity = rows * PACK_COLUMNS;
	list.rows = rows;
	list.over = 0;
	list.items = malloc((size_t)list.capacity * sizeof(*list.items));
	table = calloc((size_t)rows, sizeof(*table));
	if (list.items == NULL || table == NULL) {
		free(list.items);
		free(table);
		return ENOMEM;
	}

	/* Every variable of the kind the shader uses, the built-ins aside. */
	for (symbol = shader->globals; symbol != NULL; symbol = symbol->next_global) {
		if (!symbol->used || symbol->where != where || symbol->builtin != GLSL_BUILTIN_NONE)
			continue;
		differs = strncmp(symbol->name, "gl_", 3U);
		if (differs == 0)
			continue;
		pack_type(&list, symbol->type);
	}

	/* What is already too much does not fit; the rest is placed, the largest first. */
	*fits = 0;
	if (!list.over) {
		qsort(list.items, list.count, sizeof(*list.items), pack_compare);
		*fits = pack_place(&list, table);
	}

	/* Succeeded: the answer is in *fits. */
	free(list.items);
	free(table);
	return 0;
}

/* Adds the variables a type is to the list: a struct's members, an array of structs' elements' members, else the variable itself. */
static void
pack_type(
	struct pack_list *list,
	const struct glsl_type *type)
{
	const struct glsl_type *element;
	unsigned length;
	unsigned index;
	unsigned field;

	/* An array's element and length. */
	element = type;
	length = 1U;
	if (type->kind == GLSL_KIND_ARRAY) {
		element = type->element;
		length = type->length;
	}

	/* Anything but a struct is one variable of the table. */
	if (element->kind != GLSL_KIND_STRUCT) {
		pack_basic(list, element, length);
		return;
	}

	/* A struct's members, element by element, until the table is full. */
	for (index = 0U; index < length && !list->over; index++) {
		for (field = 0U; field < element->field_count; field++)
			pack_type(list, element->fields[field].type);
	}
}

/* Adds one variable of a scalar, vector, matrix or sampler type, or an array of them. */
static void
pack_basic(
	struct pack_list *list,
	const struct glsl_type *type,
	unsigned length)
{
	struct pack_item *item;
	uint64_t total;
	unsigned kind;
	unsigned width;
	unsigned height;

	/* A scalar or a sampler is one component. */
	kind = PACK_FLOAT;
	width = 1U;
	height = 1U;

	/* A vector's components; a matrix of 2 by 2 takes four columns of two rows. */
	if (type->kind == GLSL_KIND_VECTOR) {
		width = type->components;
		if (width == 2U)
			kind = PACK_VEC2;
		if (width == 3U)
			kind = PACK_VEC3;
		if (width == 4U)
			kind = PACK_VEC4;
	} else if (type->kind == GLSL_KIND_MATRIX) {
		height = type->columns;
		width = type->components;
		kind = PACK_MAT4;
		if (width == 3U)
			kind = PACK_MAT3;
		if (width == 2U) {
			width = 4U;
			kind = PACK_MAT2;
		}
	}

	/* An array takes its rows one after another; more than the table holds, or more variables than it has components, do not fit. */
	total = (uint64_t)height * length;
	if (total > list->rows || list->count == list->capacity) {
		list->over = 1;
		return;
	}

	/* The variable is in. */
	item = &list->items[list->count];
	item->kind = kind;
	item->width = width;
	item->rows = (unsigned)total;
	list->count++;
}

/* Orders two items by their kind, then the one of more rows first. */
static int
pack_compare(
	const void *first,
	const void *second)
{
	const struct pack_item *left;
	const struct pack_item *right;

	/* The kinds, in the order they are placed. */
	left = first;
	right = second;
	if (left->kind < right->kind)
		return -1;
	if (left->kind > right->kind)
		return 1;

	/* The larger first. */
	if (left->rows > right->rows)
		return -1;
	if (left->rows < right->rows)
		return 1;

	/* Succeeded: alike. */
	return 0;
}

/* Places the sorted items in the table; returns whether every one found room. */
static int
pack_place(
	const struct pack_list *list,
	unsigned char *table)
{
	const struct pack_item *item;
	unsigned index;
	unsigned top;
	unsigned low;
	unsigned high;
	int placed;

	/* The variables of three and four columns take rows from the top. */
	top = 0U;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];
		if (item->width < 3U)
			continue;
		if (item->rows > list->rows - top)
			return 0;
		pack_mark(table, top, item->rows, (1U << item->width) - 1U);
		top += item->rows;
	}

	/* Those of two take columns 0 and 1 from the top, then columns 2 and 3 from the bottom. */
	low = top;
	high = list->rows;
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];
		if (item->width != 2U)
			continue;
		if (item->rows <= list->rows - low) {
			pack_mark(table, low, item->rows, 0x3U);
			low += item->rows;
		} else if (item->rows <= high - top) {
			high -= item->rows;
			pack_mark(table, high, item->rows, 0xcU);
		} else {
			return 0;
		}
	}

	/* Those of one fill what is left, a column at a time. */
	for (index = 0U; index < list->count; index++) {
		item = &list->items[index];
		if (item->width != 1U)
			continue;
		placed = pack_column(table, list->rows, item->rows);
		if (!placed)
			return 0;
	}

	/* Succeeded: every variable has its place. */
	return 1;
}

/*
 * Places a variable of one column in the free run of rows that fits it
 * with the least left over; returns 0 when no column has one.
 */
static int
pack_column(
	unsigned char *table,
	unsigned rows,
	unsigned count)
{
	unsigned column;
	unsigned row;
	unsigned run;
	unsigned best_run;
	unsigned best_column;
	unsigned best_first;
	int taken;

	/* Every maximal run of free rows of every column; a run ends at a taken row or the table's end. */
	best_run = rows + 1U;
	best_column = 0U;
	best_first = 0U;
	for (column = 0U; column < PACK_COLUMNS; column++) {
		run = 0U;
		for (row = 0U; row <= rows; row++) {
			taken = row == rows || (table[row] & (1U << column)) != 0U;
			if (!taken) {
				run++;
				continue;
			}

			/* A run that fits and is the smallest yet. */
			if (run >= count && run < best_run) {
				best_run = run;
				best_column = column;
				best_first = row - run;
			}

			run = 0U;
		}
	}

	/* No run is long enough. */
	if (best_run > rows)
		return 0;

	/* Succeeded: the variable takes the start of the run. */
	pack_mark(table, best_first, count, 1U << best_column);
	return 1;
}

/* Marks the columns of a mask taken in a run of rows. */
static void
pack_mark(
	unsigned char *table,
	unsigned first,
	unsigned count,
	unsigned mask)
{
	unsigned row;

	/* Each row of the run. */
	for (row = first; row < first + count; row++)
		table[row] |= (unsigned char)mask;
}
