/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The matrices of CSS transforms: the plane's affine matrix of a style's
 * transform functions and individual transform properties, and the few
 * operations on them the layout, the painting and the hit test use.  The
 * functions that work in depth are flattened onto the plane (an orthographic
 * projection).
 */

#include "css/css.h"

#include <math.h>
#include <string.h>

/* The determinant below which a matrix is not invertible. */
#define TRANSFORM_SINGULAR 1e-6

/* How far from zero a matrix's shear may be for it to be a plain scale. */
#define TRANSFORM_SHEAR 1e-5

/* Pi, as the angles' degrees need it. */
#define TRANSFORM_PI 3.14159265358979323846

static void transform_own_parts(const struct css_transform_parts *parts, float width, float height, const struct css_matrix *offset, struct css_matrix *out);
static int transform_in_depth(const struct css_style *style);
static void transform_identity3d(double *out);
static void transform_multiply3d(const double *left, const double *right, double *out);
static void transform_rotation3d(double x, double y, double z, double degrees, double *out);

/* Sets a matrix to the identity. */
void
css_matrix_identity(
	struct css_matrix *out)
{
	out->a = 1.0f;
	out->b = 0.0f;
	out->c = 0.0f;
	out->d = 1.0f;
	out->e = 0.0f;
	out->f = 0.0f;
}

/* Sets out to the matrix that applies right to a point first and left to the result (out may be either of them). */
void
css_matrix_multiply(
	const struct css_matrix *left,
	const struct css_matrix *right,
	struct css_matrix *out)
{
	struct css_matrix product;

	product.a = left->a * right->a + left->c * right->b;
	product.b = left->b * right->a + left->d * right->b;
	product.c = left->a * right->c + left->c * right->d;
	product.d = left->b * right->c + left->d * right->d;
	product.e = left->a * right->e + left->c * right->f + left->e;
	product.f = left->b * right->e + left->d * right->f + left->f;
	*out = product;
}

/* Inverts a matrix; 0 when it has no inverse (out is not written then). */
int
css_matrix_invert(
	const struct css_matrix *matrix,
	struct css_matrix *out)
{
	struct css_matrix inverse;
	double determinant;

	determinant = (double)matrix->a * (double)matrix->d - (double)matrix->b * (double)matrix->c;
	if (fabs(determinant) < TRANSFORM_SINGULAR)
		return 0;
	inverse.a = (float)((double)matrix->d / determinant);
	inverse.b = (float)(-(double)matrix->b / determinant);
	inverse.c = (float)(-(double)matrix->c / determinant);
	inverse.d = (float)((double)matrix->a / determinant);
	inverse.e = (float)(((double)matrix->c * (double)matrix->f - (double)matrix->d * (double)matrix->e) / determinant);
	inverse.f = (float)(((double)matrix->b * (double)matrix->e - (double)matrix->a * (double)matrix->f) / determinant);
	*out = inverse;
	return 1;
}

/* Maps a point. */
void
css_matrix_point(
	const struct css_matrix *matrix,
	float x,
	float y,
	float *out_x,
	float *out_y)
{
	float mapped_x;
	float mapped_y;

	mapped_x = matrix->a * x + matrix->c * y + matrix->e;
	mapped_y = matrix->b * x + matrix->d * y + matrix->f;
	*out_x = mapped_x;
	*out_y = mapped_y;
}

/* Whether the matrix only scales along the axes (and moves). */
int
css_matrix_is_scale(
	const struct css_matrix *matrix)
{
	return fabsf(matrix->b) < (float)TRANSFORM_SHEAR && fabsf(matrix->c) < (float)TRANSFORM_SHEAR;
}

/* Gives the sine and cosine of an angle in degrees, exact for the quarter turns. */
static void
transform_sincos(
	double degrees,
	double *sine,
	double *cosine)
{
	double turn;
	double radians;

	turn = fmod(degrees, 360.0);
	if (turn < 0.0)
		turn += 360.0;
	if (turn == 0.0) {
		*sine = 0.0;
		*cosine = 1.0;
	} else if (turn == 90.0) {
		*sine = 1.0;
		*cosine = 0.0;
	} else if (turn == 180.0) {
		*sine = 0.0;
		*cosine = -1.0;
	} else if (turn == 270.0) {
		*sine = -1.0;
		*cosine = 0.0;
	} else {
		radians = turn * TRANSFORM_PI / 180.0;
		*sine = sin(radians);
		*cosine = cos(radians);
	}
}

/* Makes the plane's matrix of a rotation about an axis (flattened); a zero axis is no rotation. */
static void
transform_rotation(
	double x,
	double y,
	double z,
	double degrees,
	struct css_matrix *out)
{
	double length;
	double sine;
	double cosine;

	css_matrix_identity(out);
	length = sqrt(x * x + y * y + z * z);
	if (length == 0.0)
		return;
	x /= length;
	y /= length;
	z /= length;
	transform_sincos(degrees, &sine, &cosine);
	out->a = (float)(cosine + x * x * (1.0 - cosine));
	out->b = (float)(y * x * (1.0 - cosine) + z * sine);
	out->c = (float)(x * y * (1.0 - cosine) - z * sine);
	out->d = (float)(cosine + y * y * (1.0 - cosine));
}

/* Makes the matrix of one transform function. */
static void
transform_op_matrix(
	const struct css_transform_op *op,
	float width,
	float height,
	struct css_matrix *out)
{
	css_matrix_identity(out);
	switch (op->kind) {
	case CSS_TRANSFORM_TRANSLATE:
		out->e = css_length_at(&op->length[0], width);
		out->f = css_length_at(&op->length[1], height);
		break;
	case CSS_TRANSFORM_SCALE:
		out->a = op->number[0];
		out->d = op->number[1];
		break;
	case CSS_TRANSFORM_ROTATE:
		transform_rotation(0.0, 0.0, 1.0, (double)op->number[0], out);
		break;
	case CSS_TRANSFORM_ROTATE3D:
		transform_rotation((double)op->number[0], (double)op->number[1], (double)op->number[2], (double)op->number[3], out);
		break;
	case CSS_TRANSFORM_SKEW:
		out->c = (float)tan((double)op->number[0] * TRANSFORM_PI / 180.0);
		out->b = (float)tan((double)op->number[1] * TRANSFORM_PI / 180.0);
		break;
	case CSS_TRANSFORM_MATRIX:
		out->a = op->number[0];
		out->b = op->number[1];
		out->c = op->number[2];
		out->d = op->number[3];
		out->e = op->number[4];
		out->f = op->number[5];
		break;
	default:
		break;
	}
}

/* Gives the matrix of the transform functions in order: the product of theirs, the first applied last to a point. */
void
css_transform_list_matrix(
	const struct css_transform_op *ops,
	int count,
	float width,
	float height,
	struct css_matrix *out)
{
	struct css_matrix one;
	int index;

	css_matrix_identity(out);
	for (index = 0; ops != NULL && index < count; index++) {
		transform_op_matrix(&ops[index], width, height, &one);
		css_matrix_multiply(out, &one, out);
	}
}

/*
 * Gives the matrix of a style's own transform: the translate, rotate and scale properties, then the functions of transform
 * (each applied to a point after the ones that follow it).  The transform-origin is not in it.
 */
void
css_transform_own_matrix(
	const struct css_style *style,
	float width,
	float height,
	struct css_matrix *out)
{
	css_transform_own_matrix_moved(style, width, height, NULL, out);
}

/*
 * Gives the matrix of a style's own transform with an optional motion-path
 * offset matrix composed between scale and the transform functions.
 */
void
css_transform_own_matrix_moved(
	const struct css_style *style,
	float width,
	float height,
	const struct css_matrix *offset,
	struct css_matrix *out)
{
	struct css_transform_parts parts;
	double matrix[16];

	/* With a function that works in depth, the plane's part of the whole product: a later move or turn in depth shows through an earlier turn. */
	if (transform_in_depth(style)) {
		css_transform_own_matrix3d(style, width, height, offset, matrix);
		out->a = (float)matrix[0];
		out->b = (float)matrix[1];
		out->c = (float)matrix[4];
		out->d = (float)matrix[5];
		out->e = (float)matrix[12];
		out->f = (float)matrix[13];
		return;
	}

	/* The parts of the style, put together. */
	css_transform_parts_of(style, &parts);
	transform_own_parts(&parts, width, height, offset, out);
}

/* Tells whether a style's own transform turns or mixes the plane with the depth (moves and scales in depth alone do not show in the plane). */
static int
transform_in_depth(
	const struct css_style *style)
{
	const struct css_transform_op *op;
	int index;
	int number;

	/* The rotate property about another axis than z. */
	if ((style->transform_own & CSS_OWN_ROTATE) != 0 && (style->rotate_own[0] != 0.0f || style->rotate_own[1] != 0.0f))
		return 1;

	/* A turn of that kind among the functions, or a matrix3d() with more than the plane's numbers. */
	for (index = 0; style->transform_ops != NULL && index < style->transform_op_count; index++) {
		op = &style->transform_ops[index];
		if (op->kind == CSS_TRANSFORM_ROTATE3D && (op->number[0] != 0.0f || op->number[1] != 0.0f))
			return 1;
		if (op->kind != CSS_TRANSFORM_MATRIX)
			continue;
		for (number = 0; number < 10; number++) {
			if (op->depth[number] != 0.0f)
				return 1;
		}
	}

	/* The plane keeps to itself. */
	return 0;
}

/*
 * Gives the matrix in depth of a style's own transform: the translate, rotate and scale properties, the motion-path offset
 * (NULL: none), then the functions of transform, about the depth of the transform-origin.  The origin's place in the plane and the
 * parent's perspective are not in it.
 */
void
css_transform_own_matrix3d(
	const struct css_style *style,
	float width,
	float height,
	const struct css_matrix *offset,
	double *out)
{
	double one[16];
	double depth;
	int index;

	/* Nothing to put together is the identity. */
	transform_identity3d(out);

	/* The translate property. */
	if ((style->transform_own & CSS_OWN_TRANSLATE) != 0) {
		out[12] = (double)css_length_at(&style->translate_own[0], width);
		out[13] = (double)css_length_at(&style->translate_own[1], height);
		out[14] = (double)style->translate_own_z;
	}

	/* The rotate property. */
	if ((style->transform_own & CSS_OWN_ROTATE) != 0) {
		transform_rotation3d((double)style->rotate_own[0], (double)style->rotate_own[1], (double)style->rotate_own[2],
		    (double)style->rotate_own[3], one);
		transform_multiply3d(out, one, out);
	}

	/* The scale property. */
	if ((style->transform_own & CSS_OWN_SCALE) != 0) {
		transform_identity3d(one);
		one[0] = (double)style->scale_own[0];
		one[5] = (double)style->scale_own[1];
		one[10] = (double)style->scale_own[2];
		transform_multiply3d(out, one, out);
	}

	/* The motion-path offset, which is a matrix of the plane. */
	if (offset != NULL) {
		transform_identity3d(one);
		one[0] = (double)offset->a;
		one[1] = (double)offset->b;
		one[4] = (double)offset->c;
		one[5] = (double)offset->d;
		one[12] = (double)offset->e;
		one[13] = (double)offset->f;
		transform_multiply3d(out, one, out);
	}

	/* The functions of transform. */
	css_transform_list_matrix3d(style->transform_ops, style->transform_op_count, width, height, one);
	transform_multiply3d(out, one, out);

	/* About the origin's depth: there and back, before and after the whole. */
	depth = (double)style->transform_origin_z;
	if (depth != 0.0) {
		for (index = 0; index < 4; index++)
			out[12 + index] -= depth * out[8 + index];
		for (index = 0; index < 4; index++)
			out[index * 4 + 2] += depth * out[index * 4 + 3];
	}
}

/*
 * Tells whether the functions of a style's transform divide a point by its depth: a perspective() with a distance, or a
 * matrix3d() whose bottom row is not that of a move in the plane.
 */
int
css_transform_divides(
	const struct css_style *style)
{
	const struct css_transform_op *op;
	int index;

	/* Each function of transform. */
	for (index = 0; style->transform_ops != NULL && index < style->transform_op_count; index++) {
		op = &style->transform_ops[index];

		/* A perspective() of no distance changes nothing. */
		if (op->kind == CSS_TRANSFORM_PERSPECTIVE && op->number[0] > 0.0f)
			return 1;

		/* A matrix3d() whose m14, m24, m34 or m44 is not that of an affine one. */
		if (op->kind != CSS_TRANSFORM_MATRIX)
			continue;
		if (op->depth[1] != 0.0f || op->depth[3] != 0.0f || op->depth[7] != 0.0f || op->depth[9] != 0.0f)
			return 1;
	}

	/* Succeeded: no function divides. */
	return 0;
}

/*
 * Which way a style's own transform turns its front: 1 towards the viewer,
 * -1 away, and 0 when it leaves no area.  The front is turned away when the
 * determinant in the plane and the one in depth differ in sign: a turn about
 * x or y by a half flips the plane only, while a mirror (scaleX(-1)) flips
 * both.
 * https://drafts.csswg.org/css-transforms-2/#backface-visibility-property
 */
int
css_transform_facing(
	const struct css_style *style)
{
	struct css_matrix plane_matrix;
	double depth_matrix[16];
	double plane;
	double depth;

	/* No transform shows the front. */
	if (style->transform_op_count == 0 && style->transform_own == 0)
		return 1;

	/* The determinant of the matrix drawn, which is the plane's. */
	css_transform_own_matrix(style, 0.0f, 0.0f, &plane_matrix);
	plane = (double)plane_matrix.a * (double)plane_matrix.d - (double)plane_matrix.b * (double)plane_matrix.c;

	/* The determinant in depth: the functions', times the scale property's (the turns and moves have one). */
	css_transform_list_matrix3d(style->transform_ops, style->transform_op_count, 0.0f, 0.0f, depth_matrix);
	depth = depth_matrix[0] * (depth_matrix[5] * depth_matrix[10] - depth_matrix[9] * depth_matrix[6]) -
	    depth_matrix[4] * (depth_matrix[1] * depth_matrix[10] - depth_matrix[9] * depth_matrix[2]) +
	    depth_matrix[8] * (depth_matrix[1] * depth_matrix[6] - depth_matrix[5] * depth_matrix[2]);
	if ((style->transform_own & CSS_OWN_SCALE) != 0)
		depth *= (double)style->scale_own[0] * (double)style->scale_own[1] * (double)style->scale_own[2];

	/* A quarter turn shows its edge, and neither side. */
	if (fabs(plane) < TRANSFORM_SINGULAR || depth == 0.0)
		return 0;

	/* The signs alike are the front. */
	return (plane > 0.0) == (depth > 0.0) ? 1 : -1;
}

/* Takes a style's transform apart: the functions, the individual properties, the origin and the zoom (the list stays the style's). */
void
css_transform_parts_of(
	const struct css_style *style,
	struct css_transform_parts *parts)
{
	/* The functions of transform. */
	parts->ops = style->transform_ops;
	parts->op_count = style->transform_op_count;

	/* The individual properties, which apply around them, and what the whole turns about. */
	parts->own = style->transform_own;
	memcpy(parts->translate, style->translate_own, sizeof(parts->translate));
	memcpy(parts->rotate, style->rotate_own, sizeof(parts->rotate));
	memcpy(parts->scale, style->scale_own, sizeof(parts->scale));
	memcpy(parts->origin, style->transform_origin, sizeof(parts->origin));
	parts->zoom = style->zoom_eff;
}

/*
 * Gives the matrix of parts about their origin, for a reference box (x, y, width, height) without the zoom: the
 * engine's lengths are under the zoom, so they are resolved in the box under it and the matrix is brought back.
 * Gives 0 and writes nothing when there is no transform.
 */
int
css_transform_parts_matrix(
	const struct css_transform_parts *parts,
	const float box[4],
	struct css_matrix *out)
{
	struct css_matrix own;
	float zoom;
	float x;
	float y;

	/* No function and no individual property: no transform. */
	if (parts->op_count == 0 && parts->own == 0)
		return 0;

	/* The matrix and the origin, in the box under the zoom. */
	zoom = parts->zoom > 0.0f ? parts->zoom : 1.0f;
	transform_own_parts(parts, box[2] * zoom, box[3] * zoom, NULL, &own);
	x = box[0] + css_length_at(&parts->origin[0], box[2] * zoom) / zoom;
	y = box[1] + css_length_at(&parts->origin[1], box[3] * zoom) / zoom;

	/* The matrix acts about the origin: there, then it, then back. */
	out->a = own.a;
	out->b = own.b;
	out->c = own.c;
	out->d = own.d;
	out->e = own.e / zoom + x - (own.a * x + own.c * y);
	out->f = own.f / zoom + y - (own.b * x + own.d * y);

	/* Succeeded: there is a transform. */
	return 1;
}

/* Puts the parts of a transform together, but its origin: the individual properties, optional offset, then the functions. */
static void
transform_own_parts(
	const struct css_transform_parts *parts,
	float width,
	float height,
	const struct css_matrix *offset,
	struct css_matrix *out)
{
	struct css_matrix one;

	/* Nothing to put together is the identity. */
	css_matrix_identity(out);
	if (parts->op_count == 0 && parts->own == 0 && offset == NULL)
		return;

	/* translate, then rotate, then scale, then offset, then the functions of transform. */
	if ((parts->own & CSS_OWN_TRANSLATE) != 0) {
		out->e = css_length_at(&parts->translate[0], width);
		out->f = css_length_at(&parts->translate[1], height);
	}
	if ((parts->own & CSS_OWN_ROTATE) != 0) {
		transform_rotation((double)parts->rotate[0], (double)parts->rotate[1], (double)parts->rotate[2],
		    (double)parts->rotate[3], &one);
		css_matrix_multiply(out, &one, out);
	}
	if ((parts->own & CSS_OWN_SCALE) != 0) {
		css_matrix_identity(&one);
		one.a = parts->scale[0];
		one.d = parts->scale[1];
		css_matrix_multiply(out, &one, out);
	}
	if (offset != NULL)
		css_matrix_multiply(out, offset, out);
	css_transform_list_matrix(parts->ops, parts->op_count, width, height, &one);
	css_matrix_multiply(out, &one, out);
}

/* Sets sixteen numbers (column by column, as matrix3d() has them) to the identity. */
static void
transform_identity3d(
	double *out)
{
	int index;

	for (index = 0; index < 16; index++)
		out[index] = index % 5 == 0 ? 1.0 : 0.0;
}

/* Sets out to left x right in depth: right applies to a point first (out may be either of them). */
static void
transform_multiply3d(
	const double *left,
	const double *right,
	double *out)
{
	double product[16];
	int column;
	int row;

	for (column = 0; column < 4; column++) {
		for (row = 0; row < 4; row++) {
			product[column * 4 + row] = left[row] * right[column * 4] + left[4 + row] * right[column * 4 + 1] +
			    left[8 + row] * right[column * 4 + 2] + left[12 + row] * right[column * 4 + 3];
		}
	}
	memcpy(out, product, sizeof(product));
}

/*
 * Makes the matrix in depth of a rotation about an axis, its numbers as the plane's matrix has them (in single precision); a zero
 * axis is no rotation, and one about z alone keeps depth as it is.
 */
static void
transform_rotation3d(
	double x,
	double y,
	double z,
	double degrees,
	double *out)
{
	double length;
	double sine;
	double cosine;

	transform_identity3d(out);
	length = sqrt(x * x + y * y + z * z);
	if (length == 0.0)
		return;
	x /= length;
	y /= length;
	z /= length;
	transform_sincos(degrees, &sine, &cosine);
	out[0] = (float)(cosine + x * x * (1.0 - cosine));
	out[1] = (float)(y * x * (1.0 - cosine) + z * sine);
	out[4] = (float)(x * y * (1.0 - cosine) - z * sine);
	out[5] = (float)(cosine + y * y * (1.0 - cosine));
	if (x == 0.0 && y == 0.0)
		return;
	out[2] = (float)(x * z * (1.0 - cosine) - y * sine);
	out[6] = (float)(y * z * (1.0 - cosine) + x * sine);
	out[8] = (float)(x * z * (1.0 - cosine) + y * sine);
	out[9] = (float)(y * z * (1.0 - cosine) - x * sine);
	out[10] = (float)(cosine + z * z * (1.0 - cosine));
}

/* Makes the matrix in depth of one transform function. */
static void
transform_op_matrix3d(
	const struct css_transform_op *op,
	float width,
	float height,
	double *out)
{
	transform_identity3d(out);
	switch (op->kind) {
	case CSS_TRANSFORM_TRANSLATE:
		out[12] = (double)css_length_at(&op->length[0], width);
		out[13] = (double)css_length_at(&op->length[1], height);
		out[14] = (double)op->number[0];
		break;
	case CSS_TRANSFORM_SCALE:
		out[0] = (double)op->number[0];
		out[5] = (double)op->number[1];
		out[10] = (double)op->number[2];
		break;
	case CSS_TRANSFORM_ROTATE:
		transform_rotation3d(0.0, 0.0, 1.0, (double)op->number[0], out);
		break;
	case CSS_TRANSFORM_ROTATE3D:
		transform_rotation3d((double)op->number[0], (double)op->number[1], (double)op->number[2], (double)op->number[3], out);
		break;
	case CSS_TRANSFORM_SKEW:
		out[4] = (float)tan((double)op->number[0] * TRANSFORM_PI / 180.0);
		out[1] = (float)tan((double)op->number[1] * TRANSFORM_PI / 180.0);
		break;
	case CSS_TRANSFORM_MATRIX:
		out[0] = (double)op->number[0];
		out[1] = (double)op->number[1];
		out[2] = (double)op->depth[0];
		out[3] = (double)op->depth[1];
		out[4] = (double)op->number[2];
		out[5] = (double)op->number[3];
		out[6] = (double)op->depth[2];
		out[7] = (double)op->depth[3];
		out[8] = (double)op->depth[4];
		out[9] = (double)op->depth[5];
		out[10] = 1.0 + (double)op->depth[6];
		out[11] = (double)op->depth[7];
		out[12] = (double)op->number[4];
		out[13] = (double)op->number[5];
		out[14] = (double)op->depth[8];
		out[15] = 1.0 + (double)op->depth[9];
		break;
	case CSS_TRANSFORM_PERSPECTIVE:
		if (op->number[0] > 0.0f)
			out[11] = -1.0 / (double)op->number[0];
		break;
	default:
		break;
	}
}

/* Gives the matrix in depth of the transform functions in order (the first applied last to a point), with no projection. */
void
css_transform_list_matrix3d(
	const struct css_transform_op *ops,
	int count,
	float width,
	float height,
	double *out)
{
	double one[16];
	int index;

	transform_identity3d(out);
	for (index = 0; ops != NULL && index < count; index++) {
		transform_op_matrix3d(&ops[index], width, height, one);
		transform_multiply3d(out, one, out);
	}
}
