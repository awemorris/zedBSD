/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Mixing and accumulating two transforms (css-transforms-1 and css-transforms-2,
 * interpolation of transforms), which transitions, @keyframes and
 * element.animate show between two values of transform.
 *
 * The functions of the two lists pair from the start, a shorter list being
 * filled with functions that do nothing.  Each pair of functions of one kind is
 * mixed by itself.  From the first pair of two kinds on, the rest of each list
 * is one matrix; the two matrices are taken apart, the parts are mixed and put
 * together again, in the plane when neither has depth and in depth otherwise.
 * Rotations about two axes mix as quaternions.
 *
 * A matrix with no inverse has no parts, so a mix that meets one switches from
 * one whole list to the other at the half.
 *
 * https://drafts.csswg.org/css-transforms-1/#interpolation-of-transforms
 * https://drafts.csswg.org/css-transforms-2/#interpolation-of-transform-functions
 */

#include "css/internal.h"

#include <math.h>
#include <string.h>

/* The ratio of a circle's circumference to its diameter, for the angles in degrees. */
#define TRANSFORM_MIX_PI 3.14159265358979323846

/* A determinant smaller than this leaves a matrix without an inverse. */
#define TRANSFORM_MIX_SINGULAR 1e-12

/* The parts of a matrix of the plane: the translation, the scales, the shear along x and the angle in degrees. */
struct transform_mix_plane {
	double translate[2];
	double scale[2];
	double skew;
	double angle;
};

/* The parts of a matrix in depth: the translation, the scales, the three shears (xy, xz, yz), the perspective row and the rotation. */
struct transform_mix_depth {
	double translate[3];
	double scale[3];
	double skew[3];
	double perspective[4];
	double quaternion[4];
};

static int transform_mix_lists(const struct css_transform_op *a, int a_count, const struct css_transform_op *b, int b_count, float share, int accumulate, struct css_calc_holder *holder, struct css_transform_op *out);
static void transform_mix_identity(const struct css_transform_op *like, struct css_transform_op *out);
static int transform_mix_same_kind(const struct css_transform_op *a, const struct css_transform_op *b);
static int transform_mix_turns(int kind);
static int transform_mix_pair(const struct css_transform_op *a, const struct css_transform_op *b, float share, int accumulate, struct css_calc_holder *holder, struct css_transform_op *out);
static void transform_mix_turn(const struct css_transform_op *a, const struct css_transform_op *b, float share, int accumulate, struct css_transform_op *out);
static void transform_mix_turn_of(const struct css_transform_op *op, float *turn);
static void transform_mix_perspective(const struct css_transform_op *a, const struct css_transform_op *b, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_rest(const struct css_transform_op *a, int a_count, const struct css_transform_op *b, int b_count, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_switch(const struct css_transform_op *a, int a_count, const struct css_transform_op *b, int b_count, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_relative(const struct css_transform_op *ops, int count);
static double transform_mix_number(double a, double b, double share, int accumulate, double neutral);
static int transform_mix_matrices(const double *a, const double *b, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_in_depth(const double *matrix);
static int transform_mix_plane_parts(const double *matrix, struct transform_mix_plane *parts);
static void transform_mix_plane_op(const struct transform_mix_plane *a, const struct transform_mix_plane *b, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_depth_parts(const double *matrix, struct transform_mix_depth *parts);
static void transform_mix_columns_quaternion(double columns[3][3], double *quaternion);
static void transform_mix_depth_op(const struct transform_mix_depth *a, const struct transform_mix_depth *b, float share, int accumulate, struct css_transform_op *out);
static int transform_mix_axis(const float *turn, double *axis, double *angle);
static void transform_mix_quaternion(const double *axis, double angle, double *quaternion);
static void transform_mix_slerp(const double *from, const double *to, double share, double *mixed);
static void transform_mix_product(const double *left, const double *right, double *out);
static void transform_mix_turn_from(const double *quaternion, float *out);
static void transform_mix_upright(double *quaternion);

/*
 * Mixes two transform lists at share into out, which has room for CSS_TRANSFORMS functions.
 *
 * Returns how many functions it wrote.
 */
int
css_transform_list_mix(
	const struct css_transform_op *a,
	int a_count,
	const struct css_transform_op *b,
	int b_count,
	float share,
	struct css_calc_holder *holder,
	struct css_transform_op *out)
{
	int count;

	/* The pairs of the two lists, then one matrix for what does not pair. */
	count = transform_mix_lists(a, a_count, b, b_count, share, 0, holder, out);

	/* The functions of the mix. */
	return count;
}

/*
 * Accumulates a transform list onto the one under it into out, which has room for CSS_TRANSFORMS functions.
 *
 * The functions pair as for a mix; each pair adds what the two do.  Returns how many functions it wrote.
 */
int
css_transform_list_accumulate(
	const struct css_transform_op *under,
	int under_count,
	const struct css_transform_op *value,
	int value_count,
	struct css_calc_holder *holder,
	struct css_transform_op *out)
{
	int count;

	/* The same pairing as a mix, with sums in place of mixes (the share plays no part). */
	count = transform_mix_lists(under, under_count, value, value_count, 0.0f, 1, holder, out);

	/* The functions of the sum. */
	return count;
}

/*
 * Mixes two rotations at share, each an axis and an angle in degrees (four numbers).
 *
 * A rotation of no angle turns about the other's axis.  Rotations about one axis mix their angles, so that whole turns are
 * kept; others mix as quaternions along the shorter way round, and the angle of the result may be past a half turn.  At a
 * share of 0 or 1 the result is that end's angle about its axis, unless it is a whole number of turns (no rotation).  The
 * axis of the result has length one.
 */
void
css_rotation_mix(
	const float *a,
	const float *b,
	float share,
	float *out)
{
	double axis_a[3];
	double axis_b[3];
	double from[4];
	double to[4];
	double mixed[4];
	double angle_a;
	double angle_b;
	double dot;
	int turns_a;
	int turns_b;
	int index;

	/* The axis of each, of length one; a side of no angle takes the other's. */
	turns_a = transform_mix_axis(a, axis_a, &angle_a);
	turns_b = transform_mix_axis(b, axis_b, &angle_b);
	if (!turns_a)
		memcpy(axis_a, axis_b, sizeof(axis_a));
	if (!turns_b)
		memcpy(axis_b, axis_a, sizeof(axis_b));

	/* Neither turns: no rotation, written about z. */
	if (!turns_a && !turns_b) {
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 1.0f;
		out[3] = 0.0f;
		return;
	}

	/* One axis: the angles mix. */
	dot = axis_a[0] * axis_b[0] + axis_a[1] * axis_b[1] + axis_a[2] * axis_b[2];
	if (dot > 1.0 - 1e-9) {
		for (index = 0; index < 3; index++)
			out[index] = (float)axis_a[index];
		out[3] = (float)(angle_a + (angle_b - angle_a) * (double)share);
		return;
	}

	/*
	 * Two axes at an end: that end's turn as it is (a quaternion would turn an angle past a half turn round), but a whole
	 * number of turns is no rotation.
	 */
	if (share == 0.0f && fmod(angle_a, 360.0) != 0.0) {
		for (index = 0; index < 3; index++)
			out[index] = (float)axis_a[index];
		out[3] = (float)angle_a;
		return;
	}
	if (share == 1.0f && fmod(angle_b, 360.0) != 0.0) {
		for (index = 0; index < 3; index++)
			out[index] = (float)axis_b[index];
		out[3] = (float)angle_b;
		return;
	}

	/* Two axes: the quaternions of both, each with a w not below zero (a whole turn is no turn), along the shorter way round. */
	transform_mix_quaternion(axis_a, angle_a, from);
	transform_mix_quaternion(axis_b, angle_b, to);
	transform_mix_upright(from);
	transform_mix_upright(to);
	transform_mix_slerp(from, to, (double)share, mixed);
	transform_mix_turn_from(mixed, out);
}

/*
 * Puts one rotation on another, each an axis and an angle in degrees: the angles summed about one axis, the product of the
 * two (under then value) otherwise.
 */
void
css_rotation_add(
	const float *under,
	const float *value,
	float *out)
{
	double axis_a[3];
	double axis_b[3];
	double below[4];
	double above[4];
	double product[4];
	double angle_a;
	double angle_b;
	double dot;
	int turns_a;
	int turns_b;
	int index;

	/* The axis of each, of length one; a side of no angle takes the other's. */
	turns_a = transform_mix_axis(under, axis_a, &angle_a);
	turns_b = transform_mix_axis(value, axis_b, &angle_b);
	if (!turns_a)
		memcpy(axis_a, axis_b, sizeof(axis_a));
	if (!turns_b)
		memcpy(axis_b, axis_a, sizeof(axis_b));

	/* Neither turns: no rotation, written about z. */
	if (!turns_a && !turns_b) {
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 1.0f;
		out[3] = 0.0f;
		return;
	}

	/* One axis: the angles add. */
	dot = axis_a[0] * axis_b[0] + axis_a[1] * axis_b[1] + axis_a[2] * axis_b[2];
	if (dot > 1.0 - 1e-9) {
		for (index = 0; index < 3; index++)
			out[index] = (float)axis_a[index];
		out[3] = (float)(angle_a + angle_b);
		return;
	}

	/* Two axes: the product of the two turns. */
	transform_mix_quaternion(axis_a, angle_a, below);
	transform_mix_quaternion(axis_b, angle_b, above);
	transform_mix_product(below, above, product);
	transform_mix_upright(product);
	transform_mix_turn_from(product, out);
}

/*
 * Mixes (or accumulates) two lists: pair by pair from the start, then the rest of each as one matrix.  Where a matrix has no
 * inverse, a mix is one whole list or the other, and a sum takes the upper of what did not add.  Returns how many functions it
 * wrote.
 */
static int
transform_mix_lists(
	const struct css_transform_op *a,
	int a_count,
	const struct css_transform_op *b,
	int b_count,
	float share,
	int accumulate,
	struct css_calc_holder *holder,
	struct css_transform_op *out)
{
	struct css_transform_op nothing;
	const struct css_transform_op *left;
	const struct css_transform_op *right;
	int count;
	int same;
	int mixed;
	int rest;
	int index;

	count = a_count;
	if (b_count > count)
		count = b_count;

	/* Each pair of one kind, the shorter list's place filled with a function that does nothing, of the other's kind. */
	for (index = 0; index < count; index++) {
		if (index < a_count) {
			left = &a[index];
		} else {
			transform_mix_identity(&b[index], &nothing);
			left = &nothing;
		}
		if (index < b_count) {
			right = &b[index];
		} else {
			transform_mix_identity(&a[index], &nothing);
			right = &nothing;
		}
		same = transform_mix_same_kind(left, right);
		if (!same)
			break;
		mixed = transform_mix_pair(left, right, share, accumulate, holder, &out[index]);
		if (mixed)
			continue;

		/* A matrix with no inverse leaves nothing to move between: the whole list switches, or a sum takes the upper one. */
		if (!accumulate) {
			rest = transform_mix_switch(a, a_count, b, b_count, share, accumulate, out);
			return rest;
		}
		out[index] = *right;
	}

	/* Every pair was of one kind. */
	if (index == count)
		return count;

	/* A filled place always pairs, so both lists have functions from the first pair of two kinds on. */
	rest = transform_mix_rest(&a[index], a_count - index, &b[index], b_count - index, share, accumulate, &out[index]);
	if (rest < 0) {
		/* As above: the whole list switches, or a sum takes the upper rest. */
		if (!accumulate) {
			rest = transform_mix_switch(a, a_count, b, b_count, share, accumulate, out);
			return rest;
		}
		rest = transform_mix_switch(&a[index], a_count - index, &b[index], b_count - index, share, accumulate, &out[index]);
	}

	/* The pairs, then what the rest made. */
	return index + rest;
}

/* Sets a function to the one of the kind of another that does nothing (a translation in the units the other has). */
static void
transform_mix_identity(
	const struct css_transform_op *like,
	struct css_transform_op *out)
{
	int index;

	memset(out, 0, sizeof(*out));
	out->kind = like->kind;

	/* What does nothing, by the kind: zeros are left as they are. */
	switch (like->kind) {
	case CSS_TRANSFORM_TRANSLATE:
		/* A percentage stays a percentage; a kept calculation has no zero of its own, so it is pixels. */
		for (index = 0; index < 2; index++) {
			out->length[index].unit = CSS_UNIT_PX;
			if (like->length[index].unit == CSS_UNIT_PERCENT)
				out->length[index].unit = CSS_UNIT_PERCENT;
		}
		break;
	case CSS_TRANSFORM_SCALE:
		out->number[0] = 1.0f;
		out->number[1] = 1.0f;
		out->number[2] = 1.0f;
		break;
	case CSS_TRANSFORM_ROTATE3D:
		out->number[0] = like->number[0];
		out->number[1] = like->number[1];
		out->number[2] = like->number[2];
		break;
	case CSS_TRANSFORM_SKEW:
		out->number[2] = like->number[2];
		break;
	case CSS_TRANSFORM_MATRIX:
		out->number[0] = 1.0f;
		out->number[3] = 1.0f;
		break;
	default:
		break;
	}
}

/* Tells whether two functions mix by themselves: the translations, scales, rotations and each form of skew among their own. */
static int
transform_mix_same_kind(
	const struct css_transform_op *a,
	const struct css_transform_op *b)
{
	int turns_a;
	int turns_b;

	/* rotate(), rotateX(), rotate3d() and the rest are one family. */
	turns_a = transform_mix_turns(a->kind);
	turns_b = transform_mix_turns(b->kind);
	if (turns_a && turns_b)
		return 1;

	/* The others pair only with their own kind, and skew(), skewX() and skewY() are three kinds. */
	if (a->kind != b->kind)
		return 0;
	if (a->kind == CSS_TRANSFORM_SKEW && a->number[2] != b->number[2])
		return 0;

	/* One kind. */
	return 1;
}

/* Tells whether a kind of function is a rotation. */
static int
transform_mix_turns(
	int kind)
{
	if (kind == CSS_TRANSFORM_ROTATE)
		return 1;
	if (kind == CSS_TRANSFORM_ROTATE3D)
		return 1;

	/* Not a rotation. */
	return 0;
}

/* Mixes (or accumulates) two functions of one kind; 0 when a matrix of theirs has no inverse. */
static int
transform_mix_pair(
	const struct css_transform_op *a,
	const struct css_transform_op *b,
	float share,
	int accumulate,
	struct css_calc_holder *holder,
	struct css_transform_op *out)
{
	double first[16];
	double second[16];
	int mixed;
	int index;
	int turns;

	/* The rotations have their own rules, and may be of two kinds. */
	turns = transform_mix_turns(a->kind);
	if (turns) {
		transform_mix_turn(a, b, share, accumulate, out);
		return 1;
	}
	memset(out, 0, sizeof(*out));
	out->kind = a->kind;

	/* The numbers of each kind. */
	switch (a->kind) {
	case CSS_TRANSFORM_TRANSLATE:
		for (index = 0; index < 2; index++) {
			if (accumulate)
				out->length[index] = css_motion_length_add(&a->length[index], &b->length[index], holder);
			else
				out->length[index] = css_motion_length_mix(&a->length[index], &b->length[index], share, holder);
		}
		out->number[0] = (float)transform_mix_number(a->number[0], b->number[0], share, accumulate, 0.0);
		break;
	case CSS_TRANSFORM_SCALE:
		for (index = 0; index < 3; index++)
			out->number[index] = (float)transform_mix_number(a->number[index], b->number[index], share, accumulate, 1.0);
		break;
	case CSS_TRANSFORM_SKEW:
		for (index = 0; index < 2; index++)
			out->number[index] = (float)transform_mix_number(a->number[index], b->number[index], share, accumulate, 0.0);
		out->number[2] = a->number[2];
		break;
	case CSS_TRANSFORM_PERSPECTIVE:
		transform_mix_perspective(a, b, share, accumulate, out);
		break;
	case CSS_TRANSFORM_MATRIX:
		/* The two as matrices, mixed by their parts. */
		css_transform_list_matrix3d(a, 1, 0.0f, 0.0f, first);
		css_transform_list_matrix3d(b, 1, 0.0f, 0.0f, second);
		mixed = transform_mix_matrices(first, second, share, accumulate, out);
		return mixed;
	default:
		break;
	}

	/* The pair is written. */
	return 1;
}

/* Mixes (or accumulates) two rotations: two rotate() keep their kind, others give an axis and an angle. */
static void
transform_mix_turn(
	const struct css_transform_op *a,
	const struct css_transform_op *b,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	float first[4];
	float second[4];

	memset(out, 0, sizeof(*out));

	/* Two turns in the plane: the angles. */
	if (a->kind == CSS_TRANSFORM_ROTATE && b->kind == CSS_TRANSFORM_ROTATE) {
		out->kind = CSS_TRANSFORM_ROTATE;
		out->number[0] = (float)transform_mix_number(a->number[0], b->number[0], share, accumulate, 0.0);
		return;
	}

	/* Otherwise each as an axis and an angle. */
	out->kind = CSS_TRANSFORM_ROTATE3D;
	transform_mix_turn_of(a, first);
	transform_mix_turn_of(b, second);
	if (accumulate)
		css_rotation_add(first, second, out->number);
	else
		css_rotation_mix(first, second, share, out->number);
}

/* Gives a rotation function as an axis and an angle in degrees. */
static void
transform_mix_turn_of(
	const struct css_transform_op *op,
	float *turn)
{
	/* rotate3d() and its kin keep them. */
	if (op->kind == CSS_TRANSFORM_ROTATE3D) {
		memcpy(turn, op->number, 4 * sizeof(*turn));
		return;
	}

	/* rotate() turns about z. */
	turn[0] = 0.0f;
	turn[1] = 0.0f;
	turn[2] = 1.0f;
	turn[3] = op->number[0];
}

/* Mixes (or accumulates) two perspective() by the reciprocals of their distances; none is a reciprocal of zero. */
static void
transform_mix_perspective(
	const struct css_transform_op *a,
	const struct css_transform_op *b,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	double first;
	double second;
	double reciprocal;

	/* A distance below one pixel counts as one pixel. */
	first = 0.0;
	if (a->number[0] > 0.0f)
		first = 1.0 / fmax((double)a->number[0], 1.0);
	second = 0.0;
	if (b->number[0] > 0.0f)
		second = 1.0 / fmax((double)b->number[0], 1.0);
	reciprocal = transform_mix_number(first, second, share, accumulate, 0.0);

	/* No perspective is left at or below zero, and a distance is never under one pixel. */
	out->number[0] = 0.0f;
	if (reciprocal > 0.0)
		out->number[0] = (float)fmax(1.0, 1.0 / reciprocal);
}

/*
 * Mixes (or accumulates) the rest of each list as one matrix.  Where a list moves by a percentage, which a matrix cannot keep,
 * the rest is one list or the other.  Returns how many functions it wrote, or -1 when a matrix of theirs has no inverse.
 */
static int
transform_mix_rest(
	const struct css_transform_op *a,
	int a_count,
	const struct css_transform_op *b,
	int b_count,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	double first[16];
	double second[16];
	int relative_a;
	int relative_b;
	int mixed;
	int count;

	/* A percentage is not known before the layout. */
	relative_a = transform_mix_relative(a, a_count);
	relative_b = transform_mix_relative(b, b_count);
	if (relative_a || relative_b) {
		count = transform_mix_switch(a, a_count, b, b_count, share, accumulate, out);
		return count;
	}

	/* The matrix of each, mixed by its parts. */
	css_transform_list_matrix3d(a, a_count, 0.0f, 0.0f, first);
	css_transform_list_matrix3d(b, b_count, 0.0f, 0.0f, second);
	mixed = transform_mix_matrices(first, second, share, accumulate, out);
	if (!mixed)
		return -1;

	/* One matrix. */
	return 1;
}

/* Writes one of two lists as it is: the lower up to the half and the upper from it, or the upper for a sum.  Returns how many functions it wrote. */
static int
transform_mix_switch(
	const struct css_transform_op *a,
	int a_count,
	const struct css_transform_op *b,
	int b_count,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	const struct css_transform_op *chosen;
	int count;

	chosen = b;
	count = b_count;

	/* A mix takes the lower list below the half. */
	if (!accumulate && share < 0.5f) {
		chosen = a;
		count = a_count;
	}
	if (count > 0)
		memcpy(out, chosen, (size_t)count * sizeof(*out));

	/* The functions of the list taken. */
	return count;
}

/* Whether a function list translates by a percentage or a kept calculation. */
static int
transform_mix_relative(
	const struct css_transform_op *ops,
	int count)
{
	int relative;
	int index;
	int axis;

	/* Each translation, in both axes; the number of a kept calculation's entry is never zero. */
	for (index = 0; index < count; index++) {
		if (ops[index].kind != CSS_TRANSFORM_TRANSLATE)
			continue;
		for (axis = 0; axis < 2; axis++) {
			relative = css_length_relative(&ops[index].length[axis]);
			if (relative && ops[index].length[axis].value != 0.0f)
				return 1;
		}
	}

	/* Every move is in pixels. */
	return 0;
}

/* Mixes two numbers at share, or adds them about the value that does nothing (0 for a length or an angle, 1 for a scale). */
static double
transform_mix_number(
	double a,
	double b,
	double share,
	int accumulate,
	double neutral)
{
	/* A sum counts what each does beyond nothing. */
	if (accumulate)
		return a + b - neutral;

	/* The mix. */
	return a + (b - a) * share;
}

/*
 * Mixes (or accumulates) two matrices in depth (column by column) by their parts into one matrix function: in the plane when
 * neither has depth.  Returns 0, writing nothing, when one has no inverse.
 */
static int
transform_mix_matrices(
	const double *a,
	const double *b,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	struct transform_mix_plane plane_a;
	struct transform_mix_plane plane_b;
	struct transform_mix_depth depth_a;
	struct transform_mix_depth depth_b;
	int deep_a;
	int deep_b;
	int apart;

	/* Which of the two decompositions. */
	deep_a = transform_mix_in_depth(a);
	deep_b = transform_mix_in_depth(b);

	/* The plane's, when neither has depth. */
	if (!deep_a && !deep_b) {
		apart = transform_mix_plane_parts(a, &plane_a);
		if (!apart)
			return 0;
		apart = transform_mix_plane_parts(b, &plane_b);
		if (!apart)
			return 0;
		transform_mix_plane_op(&plane_a, &plane_b, share, accumulate, out);
		return 1;
	}

	/* The one in depth. */
	apart = transform_mix_depth_parts(a, &depth_a);
	if (!apart)
		return 0;
	apart = transform_mix_depth_parts(b, &depth_b);
	if (!apart)
		return 0;
	transform_mix_depth_op(&depth_a, &depth_b, share, accumulate, out);

	/* Succeeded: one matrix. */
	return 1;
}

/* Tells whether a matrix has numbers beyond those of one of the plane. */
static int
transform_mix_in_depth(
	const double *matrix)
{
	static const int zero[8] = { 2, 3, 6, 7, 8, 9, 11, 14 };
	int index;

	/* The entries that are zero in the plane. */
	for (index = 0; index < 8; index++) {
		if (matrix[zero[index]] != 0.0)
			return 1;
	}

	/* The two that are one in the plane. */
	if (matrix[10] != 1.0 || matrix[15] != 1.0)
		return 1;

	/* The plane keeps to itself. */
	return 0;
}

/* Takes the plane's part of a matrix apart; 0 when it has no inverse (it has no parts to move between). */
static int
transform_mix_plane_parts(
	const double *matrix,
	struct transform_mix_plane *parts)
{
	double a;
	double b;
	double c;
	double d;
	double ux;
	double uy;
	double vx;
	double vy;
	double scale_x;
	double scale_y;
	double skew;
	double area;

	a = matrix[0];
	b = matrix[1];
	c = matrix[4];
	d = matrix[5];

	/* A plane pressed flat has no inverse. */
	area = fabs(a * d - b * c);
	if (area < 1e-9)
		return 0;

	/* The first column gives the angle and the x scale; what the second has apart from it is the skew, and the rest the y scale. */
	scale_x = sqrt(a * a + b * b);
	ux = a / scale_x;
	uy = b / scale_x;
	skew = ux * c + uy * d;
	vx = c - skew * ux;
	vy = d - skew * uy;
	scale_y = sqrt(vx * vx + vy * vy);
	skew /= scale_y;

	/* A flip turns the first column around and negates its scale. */
	if (ux * vy - uy * vx < 0.0) {
		scale_x = -scale_x;
		ux = -ux;
		uy = -uy;
		skew = -skew;
	}
	parts->translate[0] = matrix[12];
	parts->translate[1] = matrix[13];
	parts->scale[0] = scale_x;
	parts->scale[1] = scale_y;
	parts->skew = skew;
	parts->angle = atan2(uy, ux) * 180.0 / TRANSFORM_MIX_PI;

	/* Succeeded: the parts are taken. */
	return 1;
}

/* Mixes (or accumulates) the parts of two matrices of the plane (the angle by the shorter way) and puts them together. */
static void
transform_mix_plane_op(
	const struct transform_mix_plane *a,
	const struct transform_mix_plane *b,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	double angle_a;
	double angle_b;
	double angle;
	double sine;
	double cosine;
	double scale_x;
	double scale_y;
	double skew;
	double apart;
	int index;

	/* The shorter way round; a sum keeps each angle as it is. */
	angle_a = a->angle;
	angle_b = b->angle;
	apart = fabs(angle_a - angle_b);
	if (!accumulate && apart > 180.0) {
		if (angle_a > angle_b)
			angle_a -= 360.0;
		else
			angle_a += 360.0;
	}
	angle = transform_mix_number(angle_a, angle_b, share, accumulate, 0.0) * TRANSFORM_MIX_PI / 180.0;
	scale_x = transform_mix_number(a->scale[0], b->scale[0], share, accumulate, 1.0);
	scale_y = transform_mix_number(a->scale[1], b->scale[1], share, accumulate, 1.0);
	skew = transform_mix_number(a->skew, b->skew, share, accumulate, 0.0);
	sine = sin(angle);
	cosine = cos(angle);

	/* Rotation, then the shear along x, then the scales: the first column is the rotated x axis, the second the shear's. */
	memset(out, 0, sizeof(*out));
	out->kind = CSS_TRANSFORM_MATRIX;
	out->number[0] = (float)(cosine * scale_x);
	out->number[1] = (float)(sine * scale_x);
	out->number[2] = (float)((cosine * skew - sine) * scale_y);
	out->number[3] = (float)((sine * skew + cosine) * scale_y);
	for (index = 0; index < 2; index++)
		out->number[4 + index] = (float)transform_mix_number(a->translate[index], b->translate[index], share, accumulate, 0.0);
}

/*
 * Takes a matrix in depth apart into perspective, translation, rotation, shears and scales (css-transforms-2, decomposing a
 * 3D matrix); 0 when it has no inverse.
 */
static int
transform_mix_depth_parts(
	const double *matrix,
	struct transform_mix_depth *parts)
{
	double m[16];
	double columns[3][3];
	double inverse[3][3];
	double determinant;
	double volume;
	double cross[3];
	double dot;
	double length;
	int index;
	int column;
	int row;

	/* The whole over m44, which a matrix with none cannot be divided by. */
	if (matrix[15] == 0.0)
		return 0;
	for (index = 0; index < 16; index++)
		m[index] = matrix[index] / matrix[15];
	for (column = 0; column < 3; column++) {
		for (row = 0; row < 3; row++)
			columns[column][row] = m[column * 4 + row];
	}

	/* The upper left three by three has the determinant of the affine part, the one the rest is measured by. */
	cross[0] = columns[1][1] * columns[2][2] - columns[1][2] * columns[2][1];
	cross[1] = columns[1][2] * columns[2][0] - columns[1][0] * columns[2][2];
	cross[2] = columns[1][0] * columns[2][1] - columns[1][1] * columns[2][0];
	determinant = columns[0][0] * cross[0] + columns[0][1] * cross[1] + columns[0][2] * cross[2];
	volume = fabs(determinant);
	if (volume < TRANSFORM_MIX_SINGULAR)
		return 0;

	/* Its inverse, by rows: the cross products of its other two columns over the determinant. */
	for (row = 0; row < 3; row++) {
		column = (row + 1) % 3;
		index = (row + 2) % 3;
		inverse[row][0] = (columns[column][1] * columns[index][2] - columns[column][2] * columns[index][1]) / determinant;
		inverse[row][1] = (columns[column][2] * columns[index][0] - columns[column][0] * columns[index][2]) / determinant;
		inverse[row][2] = (columns[column][0] * columns[index][1] - columns[column][1] * columns[index][0]) / determinant;
	}

	/* The perspective is the bottom row taken off the affine part. */
	for (column = 0; column < 3; column++)
		parts->perspective[column] = m[3] * inverse[0][column] + m[7] * inverse[1][column] + m[11] * inverse[2][column];
	parts->perspective[3] = m[15] - (parts->perspective[0] * m[12] + parts->perspective[1] * m[13] + parts->perspective[2] * m[14]);
	for (index = 0; index < 3; index++)
		parts->translate[index] = m[12 + index];

	/* The x scale and axis, then what of the y column is apart from it, then what of z is apart from both. */
	length = sqrt(columns[0][0] * columns[0][0] + columns[0][1] * columns[0][1] + columns[0][2] * columns[0][2]);
	parts->scale[0] = length;
	for (row = 0; row < 3; row++)
		columns[0][row] /= length;
	dot = columns[0][0] * columns[1][0] + columns[0][1] * columns[1][1] + columns[0][2] * columns[1][2];
	for (row = 0; row < 3; row++)
		columns[1][row] -= dot * columns[0][row];
	length = sqrt(columns[1][0] * columns[1][0] + columns[1][1] * columns[1][1] + columns[1][2] * columns[1][2]);
	parts->scale[1] = length;
	for (row = 0; row < 3; row++)
		columns[1][row] /= length;
	parts->skew[0] = dot / length;
	dot = columns[0][0] * columns[2][0] + columns[0][1] * columns[2][1] + columns[0][2] * columns[2][2];
	for (row = 0; row < 3; row++)
		columns[2][row] -= dot * columns[0][row];
	parts->skew[1] = dot;
	dot = columns[1][0] * columns[2][0] + columns[1][1] * columns[2][1] + columns[1][2] * columns[2][2];
	for (row = 0; row < 3; row++)
		columns[2][row] -= dot * columns[1][row];
	parts->skew[2] = dot;
	length = sqrt(columns[2][0] * columns[2][0] + columns[2][1] * columns[2][1] + columns[2][2] * columns[2][2]);
	parts->scale[2] = length;
	for (row = 0; row < 3; row++)
		columns[2][row] /= length;
	parts->skew[1] /= length;
	parts->skew[2] /= length;

	/* A flip negates the scales and axes, so that what is left is a rotation. */
	cross[0] = columns[1][1] * columns[2][2] - columns[1][2] * columns[2][1];
	cross[1] = columns[1][2] * columns[2][0] - columns[1][0] * columns[2][2];
	cross[2] = columns[1][0] * columns[2][1] - columns[1][1] * columns[2][0];
	if (columns[0][0] * cross[0] + columns[0][1] * cross[1] + columns[0][2] * cross[2] < 0.0) {
		for (column = 0; column < 3; column++) {
			parts->scale[column] = -parts->scale[column];
			for (row = 0; row < 3; row++)
				columns[column][row] = -columns[column][row];
		}
	}
	transform_mix_columns_quaternion(columns, parts->quaternion);

	/* Succeeded: the parts are taken. */
	return 1;
}

/* Gives the quaternion (x, y, z, w) of a rotation matrix given by its columns. */
static void
transform_mix_columns_quaternion(
	double columns[3][3],
	double *quaternion)
{
	double trace;
	double root;
	int largest;
	int next;
	int last;

	/* A trace above zero gives w by itself, which the other three are divided by. */
	trace = columns[0][0] + columns[1][1] + columns[2][2];
	if (trace > 0.0) {
		root = sqrt(trace + 1.0) * 2.0;
		quaternion[0] = (columns[1][2] - columns[2][1]) / root;
		quaternion[1] = (columns[2][0] - columns[0][2]) / root;
		quaternion[2] = (columns[0][1] - columns[1][0]) / root;
		quaternion[3] = root / 4.0;
		return;
	}

	/* Near a half turn, the largest of the diagonal gives its own axis first. */
	largest = 0;
	if (columns[1][1] > columns[0][0])
		largest = 1;
	if (columns[2][2] > columns[largest][largest])
		largest = 2;
	next = (largest + 1) % 3;
	last = (largest + 2) % 3;
	root = sqrt(columns[largest][largest] - columns[next][next] - columns[last][last] + 1.0) * 2.0;
	quaternion[largest] = root / 4.0;
	quaternion[next] = (columns[next][largest] + columns[largest][next]) / root;
	quaternion[last] = (columns[last][largest] + columns[largest][last]) / root;
	quaternion[3] = (columns[next][last] - columns[last][next]) / root;
}

/* Mixes (or accumulates) the parts of two matrices in depth and puts them together. */
static void
transform_mix_depth_op(
	const struct transform_mix_depth *a,
	const struct transform_mix_depth *b,
	float share,
	int accumulate,
	struct css_transform_op *out)
{
	double m[16];
	double rotated[16];
	double quaternion[4];
	double scale[3];
	double skew[3];
	double translate[3];
	double turn[3][3];
	double x;
	double y;
	double z;
	double w;
	int index;
	int column;
	int row;

	/* The parts: sums or mixes of the numbers, the product or the slerp of the rotations. */
	for (index = 0; index < 3; index++) {
		translate[index] = transform_mix_number(a->translate[index], b->translate[index], share, accumulate, 0.0);
		scale[index] = transform_mix_number(a->scale[index], b->scale[index], share, accumulate, 1.0);
		skew[index] = transform_mix_number(a->skew[index], b->skew[index], share, accumulate, 0.0);
	}
	if (accumulate)
		transform_mix_product(a->quaternion, b->quaternion, quaternion);
	else
		transform_mix_slerp(a->quaternion, b->quaternion, (double)share, quaternion);

	/* The perspective as the bottom row. */
	for (index = 0; index < 16; index++)
		m[index] = index % 5 == 0 ? 1.0 : 0.0;
	for (column = 0; column < 4; column++)
		m[column * 4 + 3] = transform_mix_number(a->perspective[column], b->perspective[column], share, accumulate, column == 3 ? 1.0 : 0.0);

	/* The translation. */
	for (row = 0; row < 4; row++)
		m[12 + row] += translate[0] * m[row] + translate[1] * m[4 + row] + translate[2] * m[8 + row];

	/* The rotation, from its quaternion. */
	x = quaternion[0];
	y = quaternion[1];
	z = quaternion[2];
	w = quaternion[3];
	turn[0][0] = 1.0 - 2.0 * (y * y + z * z);
	turn[0][1] = 2.0 * (x * y + z * w);
	turn[0][2] = 2.0 * (x * z - y * w);
	turn[1][0] = 2.0 * (x * y - z * w);
	turn[1][1] = 1.0 - 2.0 * (x * x + z * z);
	turn[1][2] = 2.0 * (y * z + x * w);
	turn[2][0] = 2.0 * (x * z + y * w);
	turn[2][1] = 2.0 * (y * z - x * w);
	turn[2][2] = 1.0 - 2.0 * (x * x + y * y);
	memcpy(rotated, m, sizeof(rotated));
	for (column = 0; column < 3; column++) {
		for (row = 0; row < 4; row++)
			rotated[column * 4 + row] = m[row] * turn[column][0] + m[4 + row] * turn[column][1] + m[8 + row] * turn[column][2];
	}
	memcpy(m, rotated, sizeof(m));

	/* The shears (yz, xz, then xy), then the scales. */
	for (row = 0; row < 4; row++)
		m[8 + row] += skew[2] * m[4 + row];
	for (row = 0; row < 4; row++)
		m[8 + row] += skew[1] * m[row];
	for (row = 0; row < 4; row++)
		m[4 + row] += skew[0] * m[row];
	for (column = 0; column < 3; column++) {
		for (row = 0; row < 4; row++)
			m[column * 4 + row] *= scale[column];
	}

	/* The matrix as a function, each number less the identity's where it is kept so. */
	memset(out, 0, sizeof(*out));
	out->kind = CSS_TRANSFORM_MATRIX;
	out->number[0] = (float)m[0];
	out->number[1] = (float)m[1];
	out->number[2] = (float)m[4];
	out->number[3] = (float)m[5];
	out->number[4] = (float)m[12];
	out->number[5] = (float)m[13];
	out->depth[0] = (float)m[2];
	out->depth[1] = (float)m[3];
	out->depth[2] = (float)m[6];
	out->depth[3] = (float)m[7];
	out->depth[4] = (float)m[8];
	out->depth[5] = (float)m[9];
	out->depth[6] = (float)(m[10] - 1.0);
	out->depth[7] = (float)m[11];
	out->depth[8] = (float)m[14];
	out->depth[9] = (float)(m[15] - 1.0);
}

/* Gives a rotation's axis of length one and its angle; 0 (with zeros) when it turns nothing. */
static int
transform_mix_axis(
	const float *turn,
	double *axis,
	double *angle)
{
	double length;
	int index;

	for (index = 0; index < 3; index++)
		axis[index] = 0.0;
	*angle = 0.0;
	if (turn[3] == 0.0f)
		return 0;
	length = sqrt((double)turn[0] * turn[0] + (double)turn[1] * turn[1] + (double)turn[2] * turn[2]);
	if (!(length > 0.0))
		return 0;
	for (index = 0; index < 3; index++)
		axis[index] = (double)turn[index] / length;
	*angle = (double)turn[3];

	/* It turns. */
	return 1;
}

/* Gives the quaternion of a rotation by angle degrees about an axis of length one. */
static void
transform_mix_quaternion(
	const double *axis,
	double angle,
	double *quaternion)
{
	double half;
	int index;

	half = angle * TRANSFORM_MIX_PI / 360.0;
	for (index = 0; index < 3; index++)
		quaternion[index] = axis[index] * sin(half);
	quaternion[3] = cos(half);
}

/* Mixes two quaternions at share along the shorter way round; the result has length one. */
static void
transform_mix_slerp(
	const double *from,
	const double *to,
	double share,
	double *mixed)
{
	double other[4];
	double dot;
	double theta;
	double length;
	double share_a;
	double share_b;
	int index;

	/* The one of the two signs of the second that is nearer. */
	memcpy(other, to, sizeof(other));
	dot = from[0] * other[0] + from[1] * other[1] + from[2] * other[2] + from[3] * other[3];
	if (dot < 0.0) {
		dot = -dot;
		for (index = 0; index < 4; index++)
			other[index] = -other[index];
	}

	/* Nearly the same ones mix as they are, apart ones along the arc between them. */
	share_a = 1.0 - share;
	share_b = share;
	if (dot < 0.9995) {
		theta = acos(dot);
		share_a = sin((1.0 - share) * theta) / sin(theta);
		share_b = sin(share * theta) / sin(theta);
	}
	for (index = 0; index < 4; index++)
		mixed[index] = share_a * from[index] + share_b * other[index];
	length = sqrt(mixed[0] * mixed[0] + mixed[1] * mixed[1] + mixed[2] * mixed[2] + mixed[3] * mixed[3]);
	for (index = 0; index < 4; index++)
		mixed[index] /= length;
}

/* Gives the product of two quaternions: the turn of the right, then that of the left. */
static void
transform_mix_product(
	const double *left,
	const double *right,
	double *out)
{
	out[0] = left[3] * right[0] + right[3] * left[0] + left[1] * right[2] - left[2] * right[1];
	out[1] = left[3] * right[1] + right[3] * left[1] + left[2] * right[0] - left[0] * right[2];
	out[2] = left[3] * right[2] + right[3] * left[2] + left[0] * right[1] - left[1] * right[0];
	out[3] = left[3] * right[3] - left[0] * right[0] - left[1] * right[1] - left[2] * right[2];
}

/* Gives a quaternion as an axis and an angle (past a half turn when w is below zero); z and no angle when it turns nothing. */
static void
transform_mix_turn_from(
	const double *quaternion,
	float *out)
{
	double unit[4];
	double length;
	double half;
	int index;

	/* Of length one. */
	length = sqrt(quaternion[0] * quaternion[0] + quaternion[1] * quaternion[1] + quaternion[2] * quaternion[2] + quaternion[3] * quaternion[3]);
	for (index = 0; index < 4; index++)
		unit[index] = quaternion[index] / length;

	/* No rotation is written about z. */
	half = sqrt(unit[0] * unit[0] + unit[1] * unit[1] + unit[2] * unit[2]);
	if (half < 1e-9) {
		out[0] = 0.0f;
		out[1] = 0.0f;
		out[2] = 1.0f;
		out[3] = 0.0f;
		return;
	}
	for (index = 0; index < 3; index++)
		out[index] = (float)(unit[index] / half);
	out[3] = (float)(2.0 * atan2(half, unit[3]) * 180.0 / TRANSFORM_MIX_PI);
}

/* Turns a quaternion round to the one of the two forms of its rotation whose w is not below zero. */
static void
transform_mix_upright(
	double *quaternion)
{
	int index;

	/* Both signs are one rotation. */
	if (quaternion[3] >= 0.0)
		return;
	for (index = 0; index < 4; index++)
		quaternion[index] = -quaternion[index];
}
