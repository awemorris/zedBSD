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

/* Resolves a length of a translation: pixels, or a percentage of the whole with the pixels a calculation adds. */
static float
transform_length(
	const struct css_length *length,
	float whole)
{
	if (length->unit == CSS_UNIT_PX)
		return length->value;
	if (length->unit == CSS_UNIT_PERCENT)
		return whole * length->value / 100.0f + length->offset;
	return 0.0f;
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
		out->e = transform_length(&op->length[0], width);
		out->f = transform_length(&op->length[1], height);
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
	struct css_matrix one;

	css_matrix_identity(out);
	if (style->transform_op_count == 0 && style->transform_own == 0)
		return;
	if ((style->transform_own & CSS_OWN_TRANSLATE) != 0) {
		out->e = transform_length(&style->translate_own[0], width);
		out->f = transform_length(&style->translate_own[1], height);
	}
	if ((style->transform_own & CSS_OWN_ROTATE) != 0) {
		transform_rotation((double)style->rotate_own[0], (double)style->rotate_own[1], (double)style->rotate_own[2],
		    (double)style->rotate_own[3], &one);
		css_matrix_multiply(out, &one, out);
	}
	if ((style->transform_own & CSS_OWN_SCALE) != 0) {
		css_matrix_identity(&one);
		one.a = style->scale_own[0];
		one.d = style->scale_own[1];
		css_matrix_multiply(out, &one, out);
	}
	css_transform_list_matrix(style->transform_ops, style->transform_op_count, width, height, &one);
	css_matrix_multiply(out, &one, out);
}
