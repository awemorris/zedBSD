/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The shape numbers of bind group layouts.  Layouts with the same entries and
 * the same owner (a pipeline, or none) get the same number, so that asking
 * whether two layouts are group-equivalent is comparing two numbers.
 *
 * The session keeps one record for each shape in use, in an array ordered by
 * the number of entries, the owner and the bytes of the entries, and looks a
 * shape up by halving the array.  No hash of the page's values is used, so a
 * page cannot make the lookup slow.
 */

#include "webgpu/layout-object.h"

#include "webgpu/session.h"

#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/*
 * One shape in use.  It owns a copy of the entries, since the layouts that
 * share it may go in any order, and it lives while uses is not 0.
 */
struct webgpu_layout_shape {
	struct webgpu_layout_entry *entries;	/* NULL for none */
	uint64_t exclusive;
	uint64_t id;
	uint32_t count;
	uint32_t uses;
};

static int webgpu_layout_shape_search(const struct webgpu_session *session, const struct webgpu_group_layout *layout, size_t *place);
static int webgpu_layout_shape_order(const struct webgpu_layout_shape *shape, const struct webgpu_group_layout *layout);

/*
 * Prepares the empty table of a session.
 */
void
webgpu_layout_shapes_init(
	struct webgpu_session *session)
{
	/* No shape is in use. */
	wb_vector_init(&session->shapes, sizeof(struct webgpu_layout_shape));
}

/*
 * Frees the table of a session.  The layouts have been released before, so it
 * is empty unless one of them was not.
 */
void
webgpu_layout_shapes_release(
	struct webgpu_session *session)
{
	struct webgpu_layout_shape *shape;
	size_t index;

	/* The copies of what is still in use. */
	for (index = 0; index < session->shapes.count; index++) {
		shape = wb_vector_at(&session->shapes, index);
		free(shape->entries);
	}

	wb_vector_release(&session->shapes);
}

/*
 * Gives a layout the number of its shape, making the record of a shape seen for
 * the first time.  0, or ENOMEM with the layout left without a number.
 */
int
webgpu_layout_shape_take(
	struct webgpu_session *session,
	struct webgpu_group_layout *layout)
{
	struct webgpu_layout_shape made;
	struct webgpu_layout_shape *shapes;
	struct webgpu_layout_shape *shape;
	size_t place;
	int found;
	int error;

	/* A shape already in use has its number. */
	found = webgpu_layout_shape_search(session, layout, &place);
	if (found != 0) {
		shape = wb_vector_at(&session->shapes, place);
		shape->uses++;
		layout->shape_id = shape->id;
		return 0;
	}

	/* Makes room for the record before anything is copied for it. */
	error = wb_vector_reserve(&session->shapes, 1U);
	if (error != 0)
		return error;

	/* The record's own copy of the entries. */
	memset(&made, 0, sizeof(made));
	if (layout->count != 0) {
		made.entries = malloc((size_t)layout->count * sizeof(*made.entries));
		if (made.entries == NULL)
			return ENOMEM;

		memcpy(made.entries, layout->entries, (size_t)layout->count * sizeof(*made.entries));
	}

	/* A number no shape of the session has had. */
	session->next_shape++;
	made.count = layout->count;
	made.exclusive = layout->exclusive;
	made.id = session->next_shape;
	made.uses = 1;

	/* Puts the record where the order has it. */
	shapes = session->shapes.items;
	memmove(&shapes[place + 1U], &shapes[place], (session->shapes.count - place) * sizeof(*shapes));
	shapes[place] = made;
	session->shapes.count++;
	layout->shape_id = made.id;

	/* Succeeded: the layout has its number. */
	return 0;
}

/*
 * Gives back the number of a layout, forgetting the shape when no layout has it
 * any more.
 */
void
webgpu_layout_shape_give(
	struct webgpu_session *session,
	struct webgpu_group_layout *layout)
{
	struct webgpu_layout_shape *shapes;
	struct webgpu_layout_shape *shape;
	size_t place;
	int found;

	/* The layout was given its number from a record, which its entries find. */
	found = webgpu_layout_shape_search(session, layout, &place);
	assert(found != 0);
	if (found == 0)
		return;

	layout->shape_id = 0;

	/* Others still have the shape. */
	shape = wb_vector_at(&session->shapes, place);
	shape->uses--;
	if (shape->uses != 0)
		return;

	/* The last use: the record goes and the gap closes. */
	free(shape->entries);
	shapes = session->shapes.items;
	memmove(&shapes[place], &shapes[place + 1U], (session->shapes.count - place - 1U) * sizeof(*shapes));
	session->shapes.count--;
}

/* Looks a layout's shape up; 1 with its place, or 0 with the place where it would go. */
static int
webgpu_layout_shape_search(
	const struct webgpu_session *session,
	const struct webgpu_group_layout *layout,
	size_t *place)
{
	const struct webgpu_layout_shape *shape;
	size_t low;
	size_t high;
	size_t middle;
	int order;

	/* Halves the ordered array until the shape is met or the range is empty. */
	low = 0;
	high = session->shapes.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		shape = wb_vector_at(&session->shapes, middle);
		order = webgpu_layout_shape_order(shape, layout);
		if (order == 0) {
			*place = middle;
			return 1;
		}

		if (order < 0) {
			low = middle + 1U;
		} else {
			high = middle;
		}
	}

	/* The shape is not in use. */
	*place = low;
	return 0;
}

/* Orders a record against a layout: by the number of entries, then the owner, then the entries. */
static int
webgpu_layout_shape_order(
	const struct webgpu_layout_shape *shape,
	const struct webgpu_group_layout *layout)
{
	int order;

	/* Fewer entries first. */
	if (shape->count < layout->count)
		return -1;
	else if (shape->count > layout->count)
		return 1;

	/* Then the pipeline that owns it, 0 for none. */
	if (shape->exclusive < layout->exclusive)
		return -1;
	else if (shape->exclusive > layout->exclusive)
		return 1;

	/* Two shapes with no entry are the same. */
	if (shape->count == 0)
		return 0;

	/* Then the bytes of the entries, which were zeroed before their members were set. */
	order = memcmp(shape->entries, layout->entries, (size_t)shape->count * sizeof(*shape->entries));
	return order;
}
