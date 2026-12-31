/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mixing two basic shapes (clip-path, shape-outside and the shape of an
 * offset-path): what an @keyframes animation and a transition show between
 * them.  Two shapes mix when they are of one kind and reference box, and
 * their parts pair up: the vertices of polygon(), the commands of shape()
 * and of two path(), the radii that are lengths.
 */

#include "css/internal.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int shape_mix_path_pair(const struct css_shape *a, const struct css_shape *b);
static int shape_mix_as_shapes(const struct css_shape *a, const struct css_shape *b, float zoom, struct css_shape *shapes, struct css_shape_command **commands);
static int shape_mix_as_shape(const struct css_shape *shape, float zoom, struct css_shape *out, struct css_shape_command **commands);
static int shape_mix_flag(int a, int b, float share);
static struct css_length shape_mix_zero(void);
static int shape_mix_length(struct css_calc_holder *holder, const struct css_length *a, const struct css_length *b, float share, int add, int nonnegative, struct css_length *out);
static int shape_mix_command(struct css_calc_holder *holder, const struct css_shape_command *ca, const struct css_shape_command *cb, float share, int add, struct css_shape_command *out);
static int shape_mix_round(struct css_calc_holder *holder, const struct css_shape *a, const struct css_shape *b, float share, int add, struct css_shape *out);
static int shape_mix_center(struct css_calc_holder *holder, const struct css_shape *a, const struct css_shape *b, float share, int add, struct css_shape *out);

/*
 * Tells whether two shapes mix (with add, the first is added under the second instead, which two path() never do): of one kind
 * and reference box, and with parts that pair up.  A radius keyword (closest-side) does not mix.
 */
int
css_shape_mixable(
	const struct css_shape *a,
	const struct css_shape *b,
	int add)
{
	const struct css_shape_command *ca;
	const struct css_shape_command *cb;
	struct css_shape shapes[2];
	struct css_shape_command *commands[2];
	unsigned index;
	unsigned ctrl;
	int compatible;
	int axis;
	int pair;
	int error;

	/* A path() mixes with shape() as the shape() of its commands (with no memory, not at all); it never adds. */
	pair = shape_mix_path_pair(a, b);
	if (pair && !add) {
		error = shape_mix_as_shapes(a, b, 1.0f, shapes, commands);
		if (error != 0)
			return 0;
		compatible = css_shape_mixable(&shapes[0], &shapes[1], 0);
		free(commands[0]);
		free(commands[1]);
		return compatible;
	}

	/* Neither none, and of one kind and box. */
	if (a == NULL || b == NULL || a->kind != b->kind || a->box != b->box)
		return 0;

	/* The parts that must pair up. */
	switch (a->kind) {
	case CSS_SHAPE_CIRCLE:
	case CSS_SHAPE_ELLIPSE:
		for (axis = 0; axis < (a->kind == CSS_SHAPE_CIRCLE ? 1 : 2); axis++) {
			if (a->radius_keyword[axis] != 0 || b->radius_keyword[axis] != 0)
				return 0;
		}
		return 1;
	case CSS_SHAPE_INSET:
		return 1;
	case CSS_SHAPE_POLYGON:
		if (a->point_count == 0 || a->point_count != b->point_count || a->evenodd != b->evenodd)
			return 0;

		/* A polygon of the rectangle around a path(): the other is a path() of the same commands, and no add. */
		if (a->path_data == NULL && b->path_data == NULL)
			return 1;
		if (a->path_data == NULL || b->path_data == NULL || add)
			return 0;
		compatible = css_offset_path_data_compatible(a->path_data, b->path_data);
		return compatible;
	case CSS_SHAPE_PATH:
		if (a->path_data != NULL || b->path_data != NULL || a->evenodd != b->evenodd || a->command_count != b->command_count)
			return 0;
		for (index = 0; index < a->command_count; index++) {
			ca = &a->commands[index];
			cb = &b->commands[index];
			if (ca->kind != cb->kind || ca->by != cb->by)
				return 0;
			if ((ca->kind == CSS_SHAPE_CURVE || ca->kind == CSS_SHAPE_SMOOTH) && ca->controls != cb->controls)
				return 0;
			for (ctrl = 0; (ca->kind == CSS_SHAPE_CURVE || ca->kind == CSS_SHAPE_SMOOTH) && ctrl < ca->controls; ctrl++) {
				if (ca->anchor[ctrl] != cb->anchor[ctrl])
					return 0;
			}
		}
		return 1;
	default:
		return 0;
	}
}

/*
 * Mixes two shapes at a share into out, or with add adds the first (the one under) to the second: each length of circle(),
 * ellipse(), inset(), polygon() or shape() mixed, the center from the start sides, a corner that is not rounded zero.  The
 * points, the commands and the path() text out points at are the room's, which the caller frees (css_shape_room_free).
 * Returns 0; EINVAL for a pair that does not mix; ENOMEM.
 */
int
css_shape_mix(
	struct css_calc_holder *holder,
	const struct css_shape *a,
	const struct css_shape *b,
	float share,
	int add,
	struct css_shape *out,
	struct css_shape_room *room)
{
	struct css_shape shapes[2];
	struct css_shape_command *commands[2];
	struct css_length zero;
	size_t length;
	unsigned index;
	int mixable;
	int ok;
	int axis;
	int pair;
	int error;

	/* A path() and a shape() mix as two shape()s, into a shape(). */
	pair = shape_mix_path_pair(a, b);
	if (pair && !add) {
		error = shape_mix_as_shapes(a, b, room->zoom > 0.0f ? room->zoom : 1.0f, shapes, commands);
		if (error != 0)
			return error;
		error = css_shape_mix(holder, &shapes[0], &shapes[1], share, 0, out, room);
		free(commands[0]);
		free(commands[1]);
		return error;
	}

	/* Only a pair that mixes. */
	mixable = css_shape_mixable(a, b, add);
	if (!mixable)
		return EINVAL;

	/* The first shape's bytes (its padding zero too, for the comparison of kept copies), its lengths then mixed. */
	memcpy(out, a, sizeof(*out));
	ok = 1;
	switch (a->kind) {
	case CSS_SHAPE_CIRCLE:
	case CSS_SHAPE_ELLIPSE:
		for (axis = 0; axis < (a->kind == CSS_SHAPE_CIRCLE ? 1 : 2) && ok; axis++)
			ok = shape_mix_length(holder, &a->radius[axis], &b->radius[axis], share, add, 1, &out->radius[axis]);
		if (ok)
			ok = shape_mix_center(holder, a, b, share, add, out);

		/* The center is written when either shape wrote one. */
		out->at_given = a->at_given || b->at_given;
		break;
	case CSS_SHAPE_INSET:
		ok = shape_mix_round(holder, a, b, share, add, out);
		break;
	case CSS_SHAPE_POLYGON:
		/* Two path()s of the same commands mix their data (kept as a polygon of the rectangle around it). */
		if (a->path_data != NULL) {
			error = css_offset_path_data_mix(a->path_data, b->path_data, share, &room->path_data, &length);
			if (error != 0)
				return error;
			out->path_data = room->path_data;
		}
		room->points = calloc(a->point_count, sizeof(*room->points));
		if (room->points == NULL)
			return ENOMEM;
		for (index = 0; index < a->point_count && ok; index++) {
			for (axis = 0; axis < 2 && ok; axis++)
				ok = shape_mix_length(holder, &a->points[index][axis], &b->points[index][axis], share, add, 0, &room->points[index][axis]);
		}
		out->points = (const struct css_length (*)[2])room->points;

		/* The radius its corners are rounded by: zero where a polygon has none. */
		if (ok && (a->rounded || b->rounded)) {
			zero = shape_mix_zero();
			ok = shape_mix_length(holder, a->rounded ? &a->round[0][0] : &zero, b->rounded ? &b->round[0][0] : &zero, share, add, 1,
			    &out->round[0][0]);
			out->rounded = out->round[0][0].value != 0.0f || out->round[0][0].offset != 0.0f;
			if (!out->rounded)
				memset(out->round, 0, sizeof(out->round));
		}
		break;
	case CSS_SHAPE_PATH:
		for (axis = 0; axis < 2 && ok; axis++)
			ok = shape_mix_length(holder, &a->from[axis], &b->from[axis], share, add, 0, &out->from[axis]);
		if (!ok || a->command_count == 0U)
			break;
		room->commands = calloc(a->command_count, sizeof(*room->commands));
		if (room->commands == NULL)
			return ENOMEM;
		for (index = 0; index < a->command_count && ok; index++)
			ok = shape_mix_command(holder, &a->commands[index], &b->commands[index], share, add, &room->commands[index]);
		out->commands = room->commands;
		break;
	default:
		return EINVAL;
	}

	/* A length that does not mix (of another unit). */
	if (!ok)
		return EINVAL;

	/* Succeeded: out holds the mixed shape. */
	return 0;
}

/* Frees what a mixed shape borrowed from its room. */
void
css_shape_room_free(
	struct css_shape_room *room)
{
	float zoom;

	zoom = room->zoom;
	free(room->points);
	free(room->commands);
	free(room->path_data);
	memset(room, 0, sizeof(*room));
	room->zoom = zoom;
}

/*
 * Tells whether two shapes are the same: what is written, the points, the commands and the path() text (the shapes' and the
 * commands' padding bytes are zero, as the cascade made them).
 */
int
css_shape_same(
	const struct css_shape *a,
	const struct css_shape *b)
{
	struct css_shape left;
	struct css_shape right;
	int differ;

	/* none is only the same as none. */
	if (a == NULL || b == NULL)
		return a == b;

	/* The shapes but for where their parts are. */
	memcpy(&left, a, sizeof(left));
	memcpy(&right, b, sizeof(right));
	left.points = NULL;
	right.points = NULL;
	left.commands = NULL;
	right.commands = NULL;
	left.path_data = NULL;
	right.path_data = NULL;
	differ = memcmp(&left, &right, sizeof(left));
	if (differ != 0)
		return 0;

	/* The parts. */
	if (a->point_count != 0U && memcmp(a->points, b->points, (size_t)a->point_count * sizeof(*a->points)) != 0)
		return 0;
	if (a->command_count != 0U && memcmp(a->commands, b->commands, (size_t)a->command_count * sizeof(*a->commands)) != 0)
		return 0;
	if (a->path_data == NULL || b->path_data == NULL)
		return a->path_data == b->path_data;
	differ = strcmp(a->path_data, b->path_data);
	return differ == 0;
}

/* Whether one of two shapes is a path() (kept as a polygon of the rectangle around it) and the other a shape(). */
static int
shape_mix_path_pair(
	const struct css_shape *a,
	const struct css_shape *b)
{
	if (a == NULL || b == NULL)
		return 0;
	if (a->kind == CSS_SHAPE_POLYGON && a->path_data != NULL)
		return b->kind == CSS_SHAPE_PATH;
	if (b->kind == CSS_SHAPE_POLYGON && b->path_data != NULL)
		return a->kind == CSS_SHAPE_PATH;
	return 0;
}

/* Gives both shapes of such a pair as shape()s; the commands made are the caller's to free.  EINVAL or ENOMEM. */
static int
shape_mix_as_shapes(
	const struct css_shape *a,
	const struct css_shape *b,
	float zoom,
	struct css_shape *shapes,
	struct css_shape_command **commands)
{
	int error;

	commands[1] = NULL;
	error = shape_mix_as_shape(a, zoom, &shapes[0], &commands[0]);
	if (error != 0)
		return error;
	error = shape_mix_as_shape(b, zoom, &shapes[1], &commands[1]);
	if (error != 0) {
		free(commands[0]);
		commands[0] = NULL;
		return error;
	}

	/* Succeeded: two shape()s. */
	return 0;
}

/* Gives a shape as it is, or a path() as the shape() of its commands (its fill rule and box kept). */
static int
shape_mix_as_shape(
	const struct css_shape *shape,
	float zoom,
	struct css_shape *out,
	struct css_shape_command **commands)
{
	int error;

	*commands = NULL;
	memcpy(out, shape, sizeof(*out));
	if (shape->kind != CSS_SHAPE_POLYGON)
		return 0;

	/* The rectangle around the path() and its radius are left out. */
	out->kind = CSS_SHAPE_PATH;
	out->path_data = NULL;
	out->points = NULL;
	out->point_count = 0U;
	out->rounded = 0;
	memset(out->round, 0, sizeof(out->round));
	error = css_offset_path_commands(shape->path_data, zoom, out->from, commands, &out->command_count);
	if (error != 0)
		return error;
	out->commands = *commands;

	/* Succeeded: the path() is a shape(). */
	return 0;
}

/* A flag of an arc (large, or clockwise): the ends' own at the ends and past them, set if either is set between them. */
static int
shape_mix_flag(
	int a,
	int b,
	float share)
{
	if (share <= 0.0f)
		return a;
	if (share >= 1.0f)
		return b;
	return a != 0 || b != 0;
}

/* The length of zero pixels. */
static struct css_length
shape_mix_zero(void)
{
	struct css_length length;

	length.value = 0;
	length.unit = CSS_UNIT_PX;
	length.offset = 0;
	return length;
}

/* Mixes two lengths of a basic shape at a share, or with add adds the first (the one under) to the second.  Returns 0 for others. */
static int
shape_mix_length(
	struct css_calc_holder *holder,
	const struct css_length *a,
	const struct css_length *b,
	float share,
	int add,
	int nonnegative,
	struct css_length *out)
{
	int mixed;

	if (!add) {
		mixed = css_length_mix_plain(holder, a, b, share, nonnegative, out);
		return mixed;
	}
	*out = *b;
	mixed = css_length_add_plain(holder, a, out);
	return mixed;
}

/* Mixes the center of two circle() or ellipse() (an offset from the end side is 100% less it).  Returns 0 for lengths that do not mix. */
static int
shape_mix_center(
	struct css_calc_holder *holder,
	const struct css_shape *a,
	const struct css_shape *b,
	float share,
	int add,
	struct css_shape *out)
{
	const struct css_shape *shape;
	struct css_length center[2];
	int axis;
	int side;
	int ok;

	ok = 1;
	for (axis = 0; axis < 2 && ok; axis++) {
		for (side = 0; side < 2; side++) {
			shape = side == 0 ? a : b;
			center[side] = shape->at[axis];
			if (!shape->at_end[axis] || (center[side].unit != CSS_UNIT_PX && center[side].unit != CSS_UNIT_PERCENT))
				continue;
			center[side].offset = center[side].unit == CSS_UNIT_PX ? -center[side].value : -center[side].offset;
			center[side].value = center[side].unit == CSS_UNIT_PX ? 100.0f : 100.0f - center[side].value;
			center[side].unit = CSS_UNIT_PERCENT;
		}
		ok = shape_mix_length(holder, &center[0], &center[1], share, add, 0, &out->at[axis]);
		out->at_end[axis] = 0;
	}
	return ok;
}

/* Mixes the sides of two inset() and their corners' radii.  Returns 0 for lengths that do not mix. */
static int
shape_mix_round(
	struct css_calc_holder *holder,
	const struct css_shape *a,
	const struct css_shape *b,
	float share,
	int add,
	struct css_shape *out)
{
	const struct css_length *from;
	const struct css_length *to;
	struct css_length zero;
	int side;
	int axis;
	int ok;

	zero = shape_mix_zero();
	out->rounded = a->rounded || b->rounded;
	ok = 1;
	for (side = 0; side < 4 && ok; side++) {
		ok = shape_mix_length(holder, &a->inset[side], &b->inset[side], share, add, 0, &out->inset[side]);
		for (axis = 0; axis < 2 && ok && out->rounded; axis++) {
			from = a->rounded ? &a->round[side][axis] : &zero;
			to = b->rounded ? &b->round[side][axis] : &zero;
			ok = shape_mix_length(holder, from, to, share, add, 1, &out->round[side][axis]);
		}
	}
	return ok;
}

/* Mixes one command of a shape() at a share (or adds ca onto cb when add is set).  Returns 0 when incompatible. */
static int
shape_mix_command(
	struct css_calc_holder *holder,
	const struct css_shape_command *ca,
	const struct css_shape_command *cb,
	float share,
	int add,
	struct css_shape_command *out)
{
	const struct css_length *ra;
	const struct css_length *rb;
	unsigned ctrl;
	int axis;
	int ok;

	/* Copies the baseline fields, then mixes the command's numeric parameters. */
	*out = *ca;
	ok = 1;
	switch (ca->kind) {
	case CSS_SHAPE_CLOSE:
		break;
	case CSS_SHAPE_HLINE:
	case CSS_SHAPE_VLINE:
		ok = shape_mix_length(holder, &ca->point[0], &cb->point[0], share, add, 0, &out->point[0]);
		break;
	case CSS_SHAPE_MOVE:
	case CSS_SHAPE_LINE:
		for (axis = 0; axis < 2 && ok; axis++)
			ok = shape_mix_length(holder, &ca->point[axis], &cb->point[axis], share, add, 0, &out->point[axis]);
		break;
	case CSS_SHAPE_CURVE:
	case CSS_SHAPE_SMOOTH:
		for (axis = 0; axis < 2 && ok; axis++)
			ok = shape_mix_length(holder, &ca->point[axis], &cb->point[axis], share, add, 0, &out->point[axis]);
		for (ctrl = 0; ctrl < ca->controls && ok; ctrl++) {
			for (axis = 0; axis < 2 && ok; axis++)
				ok = shape_mix_length(holder, &ca->control[ctrl][axis], &cb->control[ctrl][axis], share, add, 0, &out->control[ctrl][axis]);
		}
		break;
	case CSS_SHAPE_ARC:
		for (axis = 0; axis < 2 && ok; axis++)
			ok = shape_mix_length(holder, &ca->point[axis], &cb->point[axis], share, add, 0, &out->point[axis]);
		out->radii = (ca->radii == 2U || cb->radii == 2U) ? 2U : 1U;
		for (axis = 0; axis < (int)out->radii && ok; axis++) {
			ra = axis < (int)ca->radii ? &ca->radius[axis] : &ca->radius[0];
			rb = axis < (int)cb->radii ? &cb->radius[axis] : &cb->radius[0];
			ok = shape_mix_length(holder, ra, rb, share, add, 0, &out->radius[axis]);
		}
		out->sweep = shape_mix_flag(ca->sweep, cb->sweep, share);
		out->large = shape_mix_flag(ca->large, cb->large, share);
		out->rotate = add ? ca->rotate + cb->rotate : ca->rotate + (cb->rotate - ca->rotate) * share;
		break;
	default:
		return 0;
	}

	/* Reports whether every component mixed cleanly. */
	return ok;
}
