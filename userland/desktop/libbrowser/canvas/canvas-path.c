/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's transform and path: the matrix the drawing is mapped by,
 * the path a script builds (moveTo, lineTo, curves, arcs, rectangles), and
 * what is done with it (fill, clip, isPointInPath).
 *
 * The functions that build a path take it and the matrix its points are
 * mapped by.  The context's current path is mapped by the transform at the
 * moment each point is added and kept in canvas pixels, so that a
 * transform changed afterwards does not move what was already drawn into
 * the path (the way the specification has it).  A Path2D is built with the
 * identity, keeps its points in the user's space, and is mapped by the
 * transform at the moment it is used (canvas_path_place).  An arc or an
 * ellipse is cut into curves of at most a quarter turn, in the user's
 * space, and mapped point by point; an arcTo needs the current point back
 * in the user's space, which the inverse of the matrix gives.
 *
 * A point is held within the range of a coordinate (VEC_COORD_MAX) after
 * its matrix maps it.  A Path2D's matrix is the identity, so its points are
 * held in the user's space, before the transform maps them: a coordinate
 * beyond the range under a small scale is cut short in a Path2D, though the
 * current path keeps it.
 *
 * A path is filled by flattening it into polylines, rasterizing their
 * coverage under the fill rule over the canvas, and compositing that
 * coverage (canvas-draw.c).  A clip is such a coverage kept in the state,
 * met with the one the state had; a clip that is a rectangle of whole pixels
 * is only its box, which the drawing cuts by (as is every meeting of two
 * such), until another shape meets it.
 */

#include "canvas/canvas.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The ratio of a circle's circumference to its diameter. */
#define CANVAS_PI 3.14159265358979323846

/* How far from a whole pixel an edge of a clip's rectangle may be and still be taken for it. */
#define CANVAS_PIXEL_SLACK (1.0 / 1024.0)

static struct vec_point canvas_map(const struct vec_matrix *matrix, double x, double y);
static double canvas_clamp_coordinate(double value);
static void canvas_ensure_subpath(struct vec_path *path, const struct vec_matrix *matrix, double x, double y);
static void canvas_arc_segments(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double radius_x, double radius_y, double rotation, double start, double sweep);
static void canvas_arc_point(double x, double y, double radius_x, double radius_y, double sine, double cosine, double angle, double *out_x, double *out_y);
static int canvas_flatten(struct canvas_surface *surface, const struct vec_path *path, double half_width);
static double canvas_stroke_half_width(const struct canvas_state *state);
static void canvas_round_rect_clockwise(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double width, double height, const double r[8]);
static void canvas_round_rect_counterclockwise(struct vec_path *path, const struct vec_matrix *matrix, double x, double y, double width, double height, const double r[8]);
static int canvas_rasterize(struct canvas_surface *surface, enum vec_fill_rule rule);
static int canvas_rasterize_lines(struct canvas_surface *surface, const struct vec_lines *lines, enum vec_fill_rule rule);
static int canvas_lines_contain(const struct vec_lines *lines, double x, double y, enum vec_fill_rule rule);
static int canvas_stroke_outline(struct canvas_surface *surface);
static void canvas_localize_lines(struct vec_lines *lines, const struct canvas_inverse *inverse, double scale);
static void canvas_stroke_paint(struct canvas_surface *surface, int *note);
static void canvas_composite_paint(struct canvas_surface *surface, enum canvas_operation operation, const struct canvas_paint *paint, int *note);
static void canvas_prune_lines(struct vec_lines *lines);
static void canvas_path_fill_shape(struct canvas_surface *surface, const struct vec_path *path, enum vec_fill_rule rule, int *note);
static void canvas_path_stroke_shape(struct canvas_surface *surface, const struct vec_path *path, int *note);
static int canvas_path_has_length(const struct vec_path *path);
static void canvas_push_rect(struct canvas_surface *surface, const double rect[4]);
static int canvas_path_pixel_rect(const struct vec_path *path, double rect[4]);
static int canvas_point_near(const struct vec_point *point, const struct vec_point *other);
static int canvas_value_whole(double value);
static void canvas_clip_plain(struct canvas_surface *surface, const double rect[4]);

/*
 * Multiplies the transform by another one (transform, scale, rotate,
 * translate): the new one maps by the given matrix first and then by the
 * old.  A result that is not a number the matrix can hold leaves the
 * transform as it was.
 */
void
canvas_transform_multiply(
	struct canvas_surface *surface,
	double a,
	double b,
	double c,
	double d,
	double e,
	double f)
{
	const struct vec_matrix *old;
	double product[6];
	size_t index;

	/* The product, in double precision. */
	old = &surface->state.matrix;
	product[0] = (double)old->a * a + (double)old->c * b;
	product[1] = (double)old->b * a + (double)old->d * b;
	product[2] = (double)old->a * c + (double)old->c * d;
	product[3] = (double)old->b * c + (double)old->d * d;
	product[4] = (double)old->a * e + (double)old->c * f + (double)old->e;
	product[5] = (double)old->b * e + (double)old->d * f + (double)old->f;
	for (index = 0; index < 6U; index++) {
		if (!isfinite(product[index]) || fabs(product[index]) > 1.0e30)
			return;
	}

	/* Kept as the matrix the vector code reads. */
	surface->state.matrix.a = (float)product[0];
	surface->state.matrix.b = (float)product[1];
	surface->state.matrix.c = (float)product[2];
	surface->state.matrix.d = (float)product[3];
	surface->state.matrix.e = (float)product[4];
	surface->state.matrix.f = (float)product[5];
}

/* Makes the transform the given matrix (setTransform, resetTransform). */
void
canvas_transform_set(
	struct canvas_surface *surface,
	double a,
	double b,
	double c,
	double d,
	double e,
	double f)
{
	struct vec_matrix matrix;

	/* Numbers a matrix can hold. */
	if (fabs(a) > 1.0e30 || fabs(b) > 1.0e30 || fabs(c) > 1.0e30 || fabs(d) > 1.0e30 || fabs(e) > 1.0e30 || fabs(f) > 1.0e30)
		return;
	matrix.a = (float)a;
	matrix.b = (float)b;
	matrix.c = (float)c;
	matrix.d = (float)d;
	matrix.e = (float)e;
	matrix.f = (float)f;
	surface->state.matrix = matrix;
}

/*
 * Inverts a transform in double precision.  A transform that flattens the
 * plane (a determinant of 0), or one with a value that is not a finite
 * number, has no inverse: EINVAL.
 */
int
canvas_matrix_invert(
	struct canvas_inverse *inverse,
	const struct vec_matrix *matrix)
{
	double determinant;

	/* Refuses a transform that flattens the plane or holds a value that is not a number. */
	determinant = (double)matrix->a * (double)matrix->d - (double)matrix->b * (double)matrix->c;
	if (determinant == 0.0 || !isfinite(determinant))
		return EINVAL;
	if (!isfinite(matrix->e) || !isfinite(matrix->f))
		return EINVAL;

	/* Inverts the linear part (the adjugate over the determinant) and takes the move back through it. */
	inverse->a = (double)matrix->d / determinant;
	inverse->b = -(double)matrix->b / determinant;
	inverse->c = -(double)matrix->c / determinant;
	inverse->d = (double)matrix->a / determinant;
	inverse->e = ((double)matrix->c * (double)matrix->f - (double)matrix->d * (double)matrix->e) / determinant;
	inverse->f = ((double)matrix->b * (double)matrix->e - (double)matrix->a * (double)matrix->f) / determinant;

	/* Succeeded: the inverse. */
	return 0;
}

/*
 * Gives a transform's inverse, its every value multiplied by scale, in
 * single precision for what samples colors pixel by pixel.  EINVAL as
 * canvas_matrix_invert gives, or when a value does not fit.
 */
int
canvas_matrix_invert_single(
	struct vec_matrix *single,
	const struct vec_matrix *matrix,
	double scale)
{
	struct canvas_inverse inverse;
	double values[6];
	size_t index;
	int error;

	/* Inverts in double precision. */
	error = canvas_matrix_invert(&inverse, matrix);
	if (error != 0)
		return error;

	/* Refuses a value single precision cannot hold. */
	values[0] = inverse.a * scale;
	values[1] = inverse.b * scale;
	values[2] = inverse.c * scale;
	values[3] = inverse.d * scale;
	values[4] = inverse.e * scale;
	values[5] = inverse.f * scale;
	for (index = 0; index < 6U; index++) {
		if (!(fabs(values[index]) <= (double)FLT_MAX))
			return EINVAL;
	}

	/* Keeps the values. */
	single->a = (float)values[0];
	single->b = (float)values[1];
	single->c = (float)values[2];
	single->d = (float)values[3];
	single->e = (float)values[4];
	single->f = (float)values[5];

	/* Succeeded: the scaled inverse. */
	return 0;
}

/*
 * Gives the length a unit of the user's space has on the canvas, averaged
 * over the directions (the square root of the area a unit square takes).
 * Measuring the user's space in that length keeps its numbers the size of
 * the canvas's, however small the units are.
 */
double
canvas_matrix_scale(
	const struct vec_matrix *matrix)
{
	double determinant;

	/* The area of the unit square the transform makes. */
	determinant = (double)matrix->a * (double)matrix->d - (double)matrix->b * (double)matrix->c;

	/* Reports its side. */
	return sqrt(fabs(determinant));
}

/* Empties the path (beginPath). */
void
canvas_path_begin(
	struct vec_path *path)
{
	vec_path_reset(path);
}

/* Closes the last subpath of the path (closePath); a path with none stays as it is. */
void
canvas_path_close(
	struct vec_path *path)
{
	if (path->has_current)
		vec_path_close(path);
}

/* Starts a subpath at a point of the user's space (moveTo). */
void
canvas_path_move_to(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y)
{
	struct vec_point point;

	point = canvas_map(matrix, x, y);
	vec_path_move_to(path, point.x, point.y);
}

/* Adds a straight line to a point (lineTo); a path with no subpath starts one there. */
void
canvas_path_line_to(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y)
{
	struct vec_point point;

	point = canvas_map(matrix, x, y);
	if (!path->has_current)
		vec_path_move_to(path, point.x, point.y);
	else
		vec_path_line_to(path, point.x, point.y);
}

/* Adds a quadratic curve (quadraticCurveTo); a path with no subpath starts one at the control point. */
void
canvas_path_quad_to(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double cx,
	double cy,
	double x,
	double y)
{
	struct vec_point control;
	struct vec_point point;

	canvas_ensure_subpath(path, matrix, cx, cy);
	control = canvas_map(matrix, cx, cy);
	point = canvas_map(matrix, x, y);
	vec_path_quad_to(path, control.x, control.y, point.x, point.y);
}

/* Adds a cubic curve (bezierCurveTo); a path with no subpath starts one at the first control point. */
void
canvas_path_bezier_to(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double c1x,
	double c1y,
	double c2x,
	double c2y,
	double x,
	double y)
{
	struct vec_point first;
	struct vec_point second;
	struct vec_point point;

	canvas_ensure_subpath(path, matrix, c1x, c1y);
	first = canvas_map(matrix, c1x, c1y);
	second = canvas_map(matrix, c2x, c2y);
	point = canvas_map(matrix, x, y);
	vec_path_cubic_to(path, first.x, first.y, second.x, second.y, point.x, point.y);
}

/*
 * Adds an arc of the circle of a radius that touches the line from the
 * current point to (x1, y1) and the line from there to (x2, y2) (arcTo),
 * with the line to its first tangent point.  Points on one line, or a
 * radius of 0, give only the line to (x1, y1).
 */
void
canvas_path_arc_to(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x1,
	double y1,
	double x2,
	double y2,
	double radius)
{
	struct canvas_inverse inverse;
	struct vec_point corner;
	double current_x;
	double current_y;
	double x0;
	double y0;
	double v1x;
	double v1y;
	double v2x;
	double v2y;
	double length1;
	double length2;
	double cross;
	double dot;
	double half;
	double distance;
	double bisector_x;
	double bisector_y;
	double bisector_length;
	double center_x;
	double center_y;
	double start;
	double end;
	double sweep;
	int error;

	/* A path with no subpath starts at the first point, which makes the arc a line to it. */
	canvas_ensure_subpath(path, matrix, x1, y1);

	/* Compares the mapped corner against the stored current point to avoid inverse-rounding drift. */
	corner = canvas_map(matrix, x1, y1);
	if (corner.x == path->current.x && corner.y == path->current.y) {
		canvas_path_line_to(path, matrix, x1, y1);
		return;
	}

	/* The current point in the user's space; a transform that does not invert has none. */
	error = canvas_matrix_invert(&inverse, matrix);
	if (error != 0)
		return;
	current_x = (double)path->current.x;
	current_y = (double)path->current.y;
	x0 = inverse.a * current_x + inverse.c * current_y + inverse.e;
	y0 = inverse.b * current_x + inverse.d * current_y + inverse.f;

	/* The two sides from the corner. */
	v1x = x0 - x1;
	v1y = y0 - y1;
	v2x = x2 - x1;
	v2y = y2 - y1;
	length1 = sqrt(v1x * v1x + v1y * v1y);
	length2 = sqrt(v2x * v2x + v2y * v2y);
	if (length1 == 0.0 || length2 == 0.0 || radius == 0.0) {
		canvas_path_line_to(path, matrix, x1, y1);
		return;
	}
	v1x /= length1;
	v1y /= length1;
	v2x /= length2;
	v2y /= length2;

	/* The sides on one line: no corner to round. */
	cross = v1x * v2y - v1y * v2x;
	dot = v1x * v2x + v1y * v2y;
	if (fabs(cross) < 1.0e-12) {
		canvas_path_line_to(path, matrix, x1, y1);
		return;
	}

	/* The circle's center is on the bisector of the corner, the tangent points at the same distance from it. */
	if (dot > 1.0)
		dot = 1.0;
	if (dot < -1.0)
		dot = -1.0;
	half = acos(dot) / 2.0;
	distance = radius / tan(half);
	bisector_x = v1x + v2x;
	bisector_y = v1y + v2y;
	bisector_length = sqrt(bisector_x * bisector_x + bisector_y * bisector_y);
	if (bisector_length == 0.0) {
		canvas_path_line_to(path, matrix, x1, y1);
		return;
	}
	center_x = x1 + bisector_x / bisector_length * (radius / sin(half));
	center_y = y1 + bisector_y / bisector_length * (radius / sin(half));

	/* The line to the first tangent point, then the short way round to the second. */
	canvas_path_line_to(path, matrix, x1 + v1x * distance, y1 + v1y * distance);
	start = atan2(y1 + v1y * distance - center_y, x1 + v1x * distance - center_x);
	end = atan2(y1 + v2y * distance - center_y, x1 + v2x * distance - center_x);
	sweep = end - start;
	while (sweep > CANVAS_PI)
		sweep -= 2.0 * CANVAS_PI;
	while (sweep <= -CANVAS_PI)
		sweep += 2.0 * CANVAS_PI;
	canvas_arc_segments(path, matrix, center_x, center_y, radius, radius, 0.0, start, sweep);
}

/*
 * Adds an arc of an ellipse (arc is the case of equal radii and no
 * rotation): a line from the current point to the arc's start, then the
 * arc to its end, clockwise on the screen unless anticlockwise.  A sweep
 * of a whole turn or more is the whole ellipse.
 */
void
canvas_path_ellipse(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double radius_x,
	double radius_y,
	double rotation,
	double start,
	double end,
	int anticlockwise)
{
	double sweep;
	double first_x;
	double first_y;
	double turn;

	/* How far round the arc goes, from its start; distinct multiples of a full turn sweep once around. */
	turn = 2.0 * CANVAS_PI;
	if (!anticlockwise) {
		if (end - start >= turn) {
			sweep = turn;
		} else {
			sweep = fmod(end - start, turn);
			if (sweep < 0.0)
				sweep += turn;
			if (sweep == 0.0 && start > end)
				sweep = turn;
		}
	} else {
		if (start - end >= turn) {
			sweep = -turn;
		} else {
			sweep = fmod(end - start, turn);
			if (sweep > 0.0)
				sweep -= turn;
			if (sweep == 0.0 && end > start)
				sweep = -turn;
		}
	}

	/* The line to where the arc starts. */
	canvas_arc_point(x, y, radius_x, radius_y, sin(rotation), cos(rotation), start, &first_x, &first_y);
	canvas_path_line_to(path, matrix, first_x, first_y);

	/* The arc. */
	canvas_arc_segments(path, matrix, x, y, radius_x, radius_y, rotation, start, sweep);
}

/* Adds a closed rectangle as a subpath of its own, and starts a new subpath at its corner (rect). */
void
canvas_path_rect(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double width,
	double height)
{
	canvas_path_move_to(path, matrix, x, y);
	canvas_path_line_to(path, matrix, x + width, y);
	canvas_path_line_to(path, matrix, x + width, y + height);
	canvas_path_line_to(path, matrix, x, y + height);
	canvas_path_close(path);
	canvas_path_move_to(path, matrix, x, y);
}

/*
 * Adds a closed rectangle with rounded corners and starts a new subpath at
 * its corner (roundRect).  The radii are the horizontal and vertical radius
 * of the upper left, upper right, lower right and lower left corners; a
 * rectangle with a negative side is the same one the other way round, its
 * corners keeping their places on the screen.  Radii too large for a side
 * are all reduced by the same factor.
 */
void
canvas_path_round_rect(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double width,
	double height,
	const double radii[8])
{
	double r[8];
	double start_x;
	double start_y;
	double scale;
	double ratio;
	double swap;
	int reversed;
	size_t index;

	/* Remembers the original corner for the trailing subpath and whether opposite signs reverse the winding. */
	start_x = x;
	start_y = y;
	reversed = (width < 0.0) != (height < 0.0);

	/* A negative side moves the origin and turns the corners round with it. */
	memcpy(r, radii, sizeof(r));
	if (width < 0.0) {
		x += width;
		width = -width;
		for (index = 0; index < 2U; index++) {
			swap = r[index];
			r[index] = r[2U + index];
			r[2U + index] = swap;
			swap = r[6U + index];
			r[6U + index] = r[4U + index];
			r[4U + index] = swap;
		}
	}
	if (height < 0.0) {
		y += height;
		height = -height;
		for (index = 0; index < 2U; index++) {
			swap = r[index];
			r[index] = r[6U + index];
			r[6U + index] = swap;
			swap = r[2U + index];
			r[2U + index] = r[4U + index];
			r[4U + index] = swap;
		}
	}

	/* The radii along a side may take the whole of it and no more. */
	scale = 1.0;
	if (r[0] + r[2] > 0.0) {
		ratio = width / (r[0] + r[2]);
		if (ratio < scale)
			scale = ratio;
	}
	if (r[6] + r[4] > 0.0) {
		ratio = width / (r[6] + r[4]);
		if (ratio < scale)
			scale = ratio;
	}
	if (r[1] + r[7] > 0.0) {
		ratio = height / (r[1] + r[7]);
		if (ratio < scale)
			scale = ratio;
	}
	if (r[3] + r[5] > 0.0) {
		ratio = height / (r[3] + r[5]);
		if (ratio < scale)
			scale = ratio;
	}
	if (scale < 1.0) {
		for (index = 0; index < 8U; index++)
			r[index] *= scale;
	}

	/* Draws the closed rounded rectangle in its required winding, then opens a subpath at the original corner. */
	if (reversed)
		canvas_round_rect_counterclockwise(path, matrix, x, y, width, height, r);
	else
		canvas_round_rect_clockwise(path, matrix, x, y, width, height, r);
	canvas_path_move_to(path, matrix, start_x, start_y);
}

/* Draws a normalized rounded rectangle clockwise from its upper-left top edge. */
static void
canvas_round_rect_clockwise(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double width,
	double height,
	const double r[8])
{
	/* Clockwise from the top side: the side, the corner, the next side. */
	canvas_path_move_to(path, matrix, x + r[0], y);
	canvas_path_line_to(path, matrix, x + width - r[2], y);
	if (r[2] > 0.0 && r[3] > 0.0)
		canvas_arc_segments(path, matrix, x + width - r[2], y + r[3], r[2], r[3], 0.0, -CANVAS_PI / 2.0, CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x + width, y + height - r[5]);
	if (r[4] > 0.0 && r[5] > 0.0)
		canvas_arc_segments(path, matrix, x + width - r[4], y + height - r[5], r[4], r[5], 0.0, 0.0, CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x + r[6], y + height);
	if (r[6] > 0.0 && r[7] > 0.0)
		canvas_arc_segments(path, matrix, x + r[6], y + height - r[7], r[6], r[7], 0.0, CANVAS_PI / 2.0, CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x, y + r[1]);
	if (r[0] > 0.0 && r[1] > 0.0)
		canvas_arc_segments(path, matrix, x + r[0], y + r[1], r[0], r[1], 0.0, CANVAS_PI, CANVAS_PI / 2.0);
	canvas_path_close(path);
}

/* Draws a normalized rounded rectangle counterclockwise from its upper-left top edge. */
static void
canvas_round_rect_counterclockwise(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double width,
	double height,
	const double r[8])
{
	/* Counterclockwise around the same four corners and four edges. */
	canvas_path_move_to(path, matrix, x + r[0], y);
	if (r[0] > 0.0 && r[1] > 0.0)
		canvas_arc_segments(path, matrix, x + r[0], y + r[1], r[0], r[1], 0.0, -CANVAS_PI / 2.0, -CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x, y + height - r[7]);
	if (r[6] > 0.0 && r[7] > 0.0)
		canvas_arc_segments(path, matrix, x + r[6], y + height - r[7], r[6], r[7], 0.0, CANVAS_PI, -CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x + width - r[4], y + height);
	if (r[4] > 0.0 && r[5] > 0.0)
		canvas_arc_segments(path, matrix, x + width - r[4], y + height - r[5], r[4], r[5], 0.0, CANVAS_PI / 2.0, -CANVAS_PI / 2.0);
	canvas_path_line_to(path, matrix, x + width, y + r[3]);
	if (r[2] > 0.0 && r[3] > 0.0)
		canvas_arc_segments(path, matrix, x + width - r[2], y + r[3], r[2], r[3], 0.0, 0.0, -CANVAS_PI / 2.0);
	canvas_path_close(path);
}

/*
 * Appends the commands of one path to another, each point mapped by the
 * matrix (addPath, and a Path2D brought to the canvas).  A path with an
 * error, or with no command, adds nothing.  The two may be the same path.
 * The next command goes on from the last point added.
 */
void
canvas_path_add(
	struct vec_path *path,
	const struct vec_path *from,
	const struct vec_matrix *matrix)
{
	struct vec_point points[3];
	size_t verbs;
	size_t index;
	size_t next;
	size_t count;
	size_t point;
	int verb;

	/* A path that failed adds nothing. */
	if (from->error != 0)
		return;

	/* An addition past the most a path holds adds nothing, and the path stays as it was rather than failing for good. */
	if (from->verb_count > VEC_PATH_VERBS_MAX - path->verb_count)
		return;
	if (from->point_count > VEC_PATH_POINTS_MAX - path->point_count)
		return;

	/*
	 * Each command in turn, the number of them read first as appending to the
	 * same path adds to it.  The command and its points are read by their
	 * numbers as appending may move the arrays.
	 */
	verbs = from->verb_count;
	next = 0;
	for (index = 0; index < verbs; index++) {
		verb = (int)from->verbs[index];

		/* How many points the command takes. */
		count = 0;
		if (verb == VEC_VERB_MOVE || verb == VEC_VERB_LINE)
			count = 1;
		else if (verb == VEC_VERB_QUAD)
			count = 2;
		else if (verb == VEC_VERB_CUBIC)
			count = 3;

		/* The points, mapped, before the path is touched. */
		for (point = 0; point < count; point++)
			points[point] = canvas_map(matrix, (double)from->points[next + point].x, (double)from->points[next + point].y);
		next += count;

		/* The command itself. */
		switch (verb) {
		case VEC_VERB_MOVE:
			vec_path_move_to(path, points[0].x, points[0].y);
			break;
		case VEC_VERB_LINE:
			vec_path_line_to(path, points[0].x, points[0].y);
			break;
		case VEC_VERB_QUAD:
			vec_path_quad_to(path, points[0].x, points[0].y, points[1].x, points[1].y);
			break;
		case VEC_VERB_CUBIC:
			vec_path_cubic_to(path, points[0].x, points[0].y, points[1].x, points[1].y, points[2].x, points[2].y);
			break;
		case VEC_VERB_CLOSE:
			vec_path_close(path);
			break;
		default:
			break;
		}
	}
}

/*
 * Maps a Path2D by the transform into the surface's placed path, which the
 * next call reuses, and gives it.  A transform without an inverse gives
 * NULL: nothing is drawn or clipped by such a path.
 */
const struct vec_path *
canvas_path_place(
	struct canvas_surface *surface,
	const struct vec_path *from)
{
	struct canvas_inverse inverse;
	int error;

	/* Refuses a transform that flattens the canvas. */
	error = canvas_matrix_invert(&inverse, &surface->state.matrix);
	if (error != 0)
		return NULL;

	/* Copies the path mapped by the transform into the memory kept for it. */
	vec_path_reset(&surface->placed);
	canvas_path_add(&surface->placed, from, &surface->state.matrix);

	/* Succeeded: the path in canvas pixels. */
	return &surface->placed;
}

/*
 * Fills the path with the fill color (fill) by the compositing.  A path of
 * two points at most (none, or one line) is no drawing; another without
 * area is a drawing of nothing.
 */
void
canvas_path_fill(
	struct canvas_surface *surface,
	const struct vec_path *path,
	enum vec_fill_rule rule,
	int *note)
{
	struct canvas_apart apart;
	int drawn;

	/* A path that cannot be a drawing. */
	*note = CANVAS_NOTE_NONE;
	if (surface->state.composite != CANVAS_COMPOSITE_SOURCE_OVER && (path->error != 0 || path->point_count <= 2U))
		return;

	/* The shape, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, &surface->state.fill);
	if (!drawn)
		return;
	path = canvas_apart_path(&apart, path);
	canvas_path_fill_shape(surface, path, rule, note);
	canvas_apart_end(surface, &apart, note);
}

/* Fills the path: its coverage under the rule, composited. */
static void
canvas_path_fill_shape(
	struct canvas_surface *surface,
	const struct vec_path *path,
	enum vec_fill_rule rule,
	int *note)
{
	int usable;

	/* A path with no area, or one that cannot be drawn, paints nothing. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_flatten(surface, path, 0.0);
	if (!usable)
		return;
	usable = canvas_rasterize(surface, rule);
	if (!usable)
		return;

	/* The paint. */
	canvas_composite_paint(surface, CANVAS_OPERATION_PAINT, &surface->state.fill, note);
}

/*
 * Strokes the path with the stroke color and the line's style (stroke) by the
 * compositing.  A path that is empty or all one point is no drawing.
 */
void
canvas_path_stroke(
	struct canvas_surface *surface,
	const struct vec_path *path,
	int *note)
{
	struct canvas_apart apart;
	int has_length;
	int drawn;

	/* A path that cannot be a drawing. */
	*note = CANVAS_NOTE_NONE;
	if (surface->state.composite != CANVAS_COMPOSITE_SOURCE_OVER) {
		has_length = canvas_path_has_length(path);
		if (!has_length)
			return;
	}

	/* The stroke, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, &surface->state.stroke);
	if (!drawn)
		return;
	path = canvas_apart_path(&apart, path);
	canvas_path_stroke_shape(surface, path, note);
	canvas_apart_end(surface, &apart, note);
}

/* Tells whether a path has two points that differ. */
static int
canvas_path_has_length(
	const struct vec_path *path)
{
	size_t index;

	/* A path that failed has none. */
	if (path->error != 0)
		return 0;

	/* Succeeded: whether a point differs from the first. */
	for (index = 1; index < path->point_count; index++) {
		if (path->points[index].x != path->points[0].x || path->points[index].y != path->points[0].y)
			return 1;
	}
	return 0;
}

/*
 * Strokes the path: the outline of the stroke, composited under the nonzero
 * rule.  Lines along the canvas's axes are drawn as the rectangles they are
 * where that gives the same.
 */
static void
canvas_path_stroke_shape(
	struct canvas_surface *surface,
	const struct vec_path *path,
	int *note)
{
	int drawn;
	int usable;

	/* Straight lines along the canvas's axes, as rectangles. */
	*note = CANVAS_NOTE_NONE;
	drawn = canvas_stroke_segments(surface, path, note);
	if (drawn)
		return;

	/* A path with no length, or one that cannot be drawn, paints nothing. */
	usable = canvas_flatten(surface, path, canvas_stroke_half_width(&surface->state));
	if (!usable)
		return;
	canvas_stroke_paint(surface, note);
}

/*
 * Strokes the outline of the rectangle at (x, y) with the line's style
 * (strokeRect): from the corner (x, y) clockwise (when the width and
 * height are positive), a closed rectangle.  A rectangle with one side of
 * no length is the line between its corners as a closed outline that goes
 * there and back, so that the ends are the line's joins (a round join
 * makes them round, the caps do not apply); both of no length draws
 * nothing.  The current path is not touched.
 */
void
canvas_stroke_rect_shape(
	struct canvas_surface *surface,
	double x,
	double y,
	double width,
	double height,
	int *note)
{
	struct vec_point point;

	/* The corners of the rectangle, mapped by the transform, as the polylines. */
	*note = CANVAS_NOTE_NONE;
	if (width == 0.0 && height == 0.0)
		return;
	vec_lines_reset(&surface->lines);
	point = canvas_map(&surface->state.matrix, x, y);
	vec_lines_begin(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
	if (width == 0.0 || height == 0.0) {
		point = canvas_map(&surface->state.matrix, x + width, y + height);
		vec_lines_add(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
		vec_lines_close(&surface->lines);
	} else {
		point = canvas_map(&surface->state.matrix, x + width, y);
		vec_lines_add(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
		point = canvas_map(&surface->state.matrix, x + width, y + height);
		vec_lines_add(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
		point = canvas_map(&surface->state.matrix, x, y + height);
		vec_lines_add(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
		vec_lines_close(&surface->lines);
	}
	canvas_stroke_paint(surface, note);
}

/*
 * Tells whether the line's style leaves a rectangle's outline as the plain
 * one of mitered corners and no dashes (a right angle is mitered while the
 * limit is at least the square root of two), which is a rectangle less a
 * smaller one.
 */
int
canvas_stroke_is_plain(
	const struct canvas_state *state)
{
	return state->line_join == VEC_JOIN_MITER && state->miter_limit >= 1.5f && state->dash_count == 0U;
}

/*
 * Strokes the polylines in the surface's lines (in canvas pixels): the
 * outline of the stroke is composited with the stroke color.
 */
static void
canvas_stroke_paint(
	struct canvas_surface *surface,
	int *note)
{
	int usable;

	usable = canvas_stroke_outline(surface);
	if (!usable)
		return;
	usable = canvas_rasterize_lines(surface, &surface->outline, VEC_FILL_NONZERO);
	if (!usable)
		return;
	canvas_composite_paint(surface, CANVAS_OPERATION_PAINT, &surface->state.stroke, note);
}

/*
 * Takes out of polylines the contours whose points are all one point: a
 * subpath of no length draws nothing, not even the dot a round or a square
 * cap would make.
 */
static void
canvas_prune_lines(
	struct vec_lines *lines)
{
	const struct vec_vertex *vertices;
	size_t kept;
	size_t index;
	size_t step;
	int whole;

	kept = 0;
	for (index = 0; index < lines->contour_count; index++) {
		vertices = lines->vertices + lines->contours[index].first;
		whole = 0;
		for (step = 1; step < lines->contours[index].count; step++) {
			if (vertices[step].x != vertices[0].x || vertices[step].y != vertices[0].y) {
				whole = 1;
				break;
			}
		}
		if (whole) {
			lines->contours[kept] = lines->contours[index];
			kept++;
		}
	}
	lines->contour_count = kept;
}

/*
 * Makes the outline of the stroke of the polylines in the surface's lines
 * (in canvas pixels), in canvas pixels.  The width and the dashes are
 * measured in the user's space, so the lines are taken back into it: by the
 * inverse of the transform's linear part, in units of the length a user's
 * unit has on the canvas (canvas_matrix_scale).  The transform's move
 * changes no stroke and is left out, so that the numbers stay the size of
 * the canvas's.  The outline is mapped out again by the linear part.  A
 * transform that cannot be inverted draws nothing.  Returns 0 when there is
 * no outline.  The lines are left in that space.
 */
static int
canvas_stroke_outline(
	struct canvas_surface *surface)
{
	const struct canvas_state *state;
	struct canvas_inverse inverse;
	struct vec_matrix to_device;
	struct vec_stroke_style style;
	float dashes[VEC_DASHES_MAX];
	double scale;
	size_t index;
	int error;

	/* The polylines without the subpaths of no length (none is drawn), and a width to draw them by. */
	state = &surface->state;
	canvas_prune_lines(&surface->lines);
	if (!(state->line_width > 0.0f))
		return 0;

	/* Takes the lines back into the user's space, in units of its length on the canvas. */
	error = canvas_matrix_invert(&inverse, &state->matrix);
	if (error != 0)
		return 0;
	scale = canvas_matrix_scale(&state->matrix);
	canvas_localize_lines(&surface->lines, &inverse, scale);

	/* The map back to the canvas: the linear part in the same units. */
	to_device.a = (float)((double)state->matrix.a / scale);
	to_device.b = (float)((double)state->matrix.b / scale);
	to_device.c = (float)((double)state->matrix.c / scale);
	to_device.d = (float)((double)state->matrix.d / scale);
	to_device.e = 0.0f;
	to_device.f = 0.0f;

	/* The style, its lengths in the same units. */
	for (index = 0; index < state->dash_count; index++)
		dashes[index] = (float)canvas_clamp_coordinate((double)state->dashes[index] * scale);
	style.width = (float)canvas_clamp_coordinate((double)state->line_width * scale);
	style.cap = state->line_cap;
	style.join = state->line_join;
	style.miter_limit = state->miter_limit < 1.0f ? 1.0f : state->miter_limit;
	style.dashes = state->dash_count != 0U ? dashes : NULL;
	style.dash_count = state->dash_count;
	style.dash_offset = (float)canvas_clamp_coordinate((double)state->dash_offset * scale);
	style.dash_scale = 1.0f;
	style.tolerance = VEC_TOLERANCE_DEFAULT;

	/* The outline, mapped to the canvas. */
	vec_lines_reset(&surface->outline);
	error = vec_stroke(&surface->lines, &style, &to_device, &surface->outline);
	if (error != 0)
		return 0;

	/* Reports whether there is anything to fill. */
	return surface->outline.contour_count != 0U;
}

/* Takes polylines in canvas pixels back into the user's space less its move, by the inverse times scale. */
static void
canvas_localize_lines(
	struct vec_lines *lines,
	const struct canvas_inverse *inverse,
	double scale)
{
	double x;
	double y;
	size_t index;

	/* Each vertex, held within the range of a coordinate. */
	for (index = 0; index < lines->vertex_count; index++) {
		x = (double)lines->vertices[index].x;
		y = (double)lines->vertices[index].y;
		lines->vertices[index].x = (float)canvas_clamp_coordinate((inverse->a * x + inverse->c * y) * scale);
		lines->vertices[index].y = (float)canvas_clamp_coordinate((inverse->b * x + inverse->d * y) * scale);
	}
}

/*
 * Cuts the clip down to the path (clip): the region the path covers under
 * the rule, met with the clip the state had.  An empty path clips away
 * everything.
 */
void
canvas_path_clip(
	struct canvas_surface *surface,
	const struct vec_path *path,
	enum vec_fill_rule rule)
{
	struct canvas_clip *clip;
	struct vec_coverage *region;
	double rect[4];
	int usable;
	int plain;
	int error;

	/* A rectangle of whole pixels met with no clip, or with another such, is only its box. */
	plain = canvas_path_pixel_rect(path, rect);
	if (plain && (surface->state.clip == NULL || surface->state.clip->plain)) {
		canvas_clip_plain(surface, rect);
		return;
	}

	/* The region the path covers; none when the path has no area. */
	vec_coverage_reset(&surface->cover);
	if (path->verb_count != 0U && path->error == 0) {
		usable = canvas_flatten(surface, path, 0.0);
		if (usable) {
			usable = canvas_rasterize(surface, rule);
			if (!usable)
				return;
		}
	}
	region = &surface->cover;

	/* Met with the clip there was, whose coverage a box of pixels has not made yet. */
	if (surface->state.clip != NULL) {
		error = canvas_clip_cover(surface->state.clip);
		if (error != 0)
			return;
		error = vec_coverage_intersect(&surface->scratch, region, &surface->state.clip->cover);
		if (error != 0)
			return;
		region = &surface->scratch;
	}

	/* The new clip takes the region's memory. */
	clip = calloc(1, sizeof(*clip));
	if (clip == NULL)
		return;
	clip->refs = 1U;
	clip->cover = *region;
	vec_coverage_init(region);
	canvas_clip_release(surface->state.clip);
	surface->state.clip = clip;
}

/*
 * Makes the coverage of a clip that is only a box of pixels, so that it can
 * be met with another shape; a clip that has it already is left as it is.
 * Returns 0, or ENOMEM (the clip has no coverage then).
 */
int
canvas_clip_cover(
	struct canvas_clip *clip)
{
	struct vec_lines lines;
	float left;
	float top;
	float right;
	float bottom;
	int error;

	/* A clip of another shape, one whose box holds nothing, or one that was asked before, needs nothing. */
	if (!clip->plain || clip->box[2] <= clip->box[0] || clip->box[3] <= clip->box[1])
		return 0;
	if (clip->cover.tile_count != 0U || clip->cover.run_count != 0U)
		return 0;

	/* The box as one contour. */
	left = (float)clip->box[0];
	top = (float)clip->box[1];
	right = (float)clip->box[2];
	bottom = (float)clip->box[3];
	vec_lines_init(&lines);
	error = vec_lines_begin(&lines, left, top, VEC_VERTEX_CORNER);
	if (error == 0)
		error = vec_lines_add(&lines, right, top, VEC_VERTEX_CORNER);
	if (error == 0)
		error = vec_lines_add(&lines, right, bottom, VEC_VERTEX_CORNER);
	if (error == 0)
		error = vec_lines_add(&lines, left, bottom, VEC_VERTEX_CORNER);
	if (error == 0)
		vec_lines_close(&lines);

	/* Its coverage, which is every pixel of the box. */
	if (error == 0)
		error = vec_rasterize(&lines, VEC_FILL_NONZERO, 0.0f, 0.0f, NULL, &clip->cover);
	vec_lines_release(&lines);
	if (error != 0)
		return ENOMEM;

	/* Succeeded: the clip has its coverage. */
	return 0;
}

/*
 * Tells whether a path of canvas pixels is one rectangle with its sides on
 * the axes and its corners on whole pixels, and gives its left, top, right
 * and bottom.  Lone moves around it (a rect() ends with one, which covers
 * nothing) are passed over.
 */
static int
canvas_path_pixel_rect(
	const struct vec_path *path,
	double rect[4])
{
	const struct vec_point *corner;
	size_t verb;
	size_t point;
	size_t first;
	size_t index;
	int across;
	int down;

	/* A path that failed clips by what it has, which the long way takes. */
	if (path->error != 0)
		return 0;

	/* The moves that start a subpath of one point, before the rectangle's. */
	verb = 0;
	point = 0;
	while (verb + 1U < path->verb_count && path->verbs[verb] == VEC_VERB_MOVE && path->verbs[verb + 1U] == VEC_VERB_MOVE) {
		verb++;
		point++;
	}

	/* The rectangle: a move and three lines (a fourth may go back to the start), then a close or none. */
	if (path->verb_count < verb + 4U || path->verbs[verb] != VEC_VERB_MOVE)
		return 0;
	for (index = 1U; index < 4U; index++) {
		if (path->verbs[verb + index] != VEC_VERB_LINE)
			return 0;
	}
	verb += 4U;
	first = point;
	point += 4U;
	if (verb < path->verb_count && path->verbs[verb] == VEC_VERB_LINE) {
		if (!canvas_point_near(&path->points[point], &path->points[first]))
			return 0;
		verb++;
		point++;
	}
	if (verb < path->verb_count && path->verbs[verb] == VEC_VERB_CLOSE)
		verb++;

	/* Nothing after it but moves, which cover nothing. */
	for (; verb < path->verb_count; verb++) {
		if (path->verbs[verb] != VEC_VERB_MOVE)
			return 0;
	}

	/* The sides run along the axes, across first or down first. */
	corner = &path->points[first];
	across = fabs((double)corner[0].y - (double)corner[1].y) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[1].x - (double)corner[2].x) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[2].y - (double)corner[3].y) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[3].x - (double)corner[0].x) <= CANVAS_PIXEL_SLACK;
	down = fabs((double)corner[0].x - (double)corner[1].x) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[1].y - (double)corner[2].y) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[2].x - (double)corner[3].x) <= CANVAS_PIXEL_SLACK &&
	    fabs((double)corner[3].y - (double)corner[0].y) <= CANVAS_PIXEL_SLACK;
	if (!across && !down)
		return 0;

	/* The corners on whole pixels. */
	for (index = 0; index < 4U; index++) {
		if (!canvas_value_whole((double)corner[index].x) || !canvas_value_whole((double)corner[index].y))
			return 0;
	}

	/* The opposite corners give the box. */
	rect[0] = floor(fmin((double)corner[0].x, (double)corner[2].x) + 0.5);
	rect[1] = floor(fmin((double)corner[0].y, (double)corner[2].y) + 0.5);
	rect[2] = floor(fmax((double)corner[0].x, (double)corner[2].x) + 0.5);
	rect[3] = floor(fmax((double)corner[0].y, (double)corner[2].y) + 0.5);
	return 1;
}

/* Tells whether two points are the same pixel corner within the slack. */
static int
canvas_point_near(
	const struct vec_point *point,
	const struct vec_point *other)
{
	if (fabs((double)point->x - (double)other->x) > CANVAS_PIXEL_SLACK)
		return 0;
	if (fabs((double)point->y - (double)other->y) > CANVAS_PIXEL_SLACK)
		return 0;
	return 1;
}

/* Tells whether a coordinate is a whole pixel within the slack. */
static int
canvas_value_whole(
	double value)
{
	return fabs(value - floor(value + 0.5)) <= CANVAS_PIXEL_SLACK;
}

/*
 * Puts a clip that is the box of a rectangle of whole pixels (left, top,
 * right, bottom) on the state, met with the box the state had and cut to the
 * canvas; one that holds nothing is the box of all zeros.
 */
static void
canvas_clip_plain(
	struct canvas_surface *surface,
	const double rect[4])
{
	const struct canvas_clip *before;
	struct canvas_clip *clip;
	double left;
	double top;
	double right;
	double bottom;

	/* The rectangle, inside the canvas. */
	left = fmax(rect[0], 0.0);
	top = fmax(rect[1], 0.0);
	right = fmin(rect[2], (double)surface->width);
	bottom = fmin(rect[3], (double)surface->height);

	/* Met with the box there was. */
	before = surface->state.clip;
	if (before != NULL) {
		left = fmax(left, (double)before->box[0]);
		top = fmax(top, (double)before->box[1]);
		right = fmin(right, (double)before->box[2]);
		bottom = fmin(bottom, (double)before->box[3]);
	}

	/* The new clip, its box all zeros when nothing is left. */
	clip = calloc(1, sizeof(*clip));
	if (clip == NULL)
		return;
	clip->refs = 1U;
	clip->plain = 1;
	if (right > left && bottom > top) {
		clip->box[0] = (int)left;
		clip->box[1] = (int)top;
		clip->box[2] = (int)right;
		clip->box[3] = (int)bottom;
	}
	canvas_clip_release(surface->state.clip);
	surface->state.clip = clip;
}

/*
 * Tells whether a point of the canvas (not mapped by the transform) is
 * inside the path under the rule (isPointInPath); a point on the edge is.
 */
int
canvas_path_contains(
	struct canvas_surface *surface,
	const struct vec_path *path,
	double x,
	double y,
	enum vec_fill_rule rule)
{
	int usable;

	/* A path with no area contains nothing. */
	usable = canvas_flatten(surface, path, 0.0);
	if (!usable)
		return 0;
	return canvas_lines_contain(&surface->lines, x, y, rule);
}

/*
 * Tells whether a point of the canvas (not mapped by the transform) is
 * inside the stroke of the path, drawn with the line's style
 * (isPointInStroke); a point on the edge is.
 */
int
canvas_path_stroke_contains(
	struct canvas_surface *surface,
	const struct vec_path *path,
	double x,
	double y)
{
	int usable;

	/* A path with no stroke contains nothing. */
	usable = canvas_flatten(surface, path, canvas_stroke_half_width(&surface->state));
	if (!usable)
		return 0;
	usable = canvas_stroke_outline(surface);
	if (!usable)
		return 0;
	return canvas_lines_contain(&surface->outline, x, y, VEC_FILL_NONZERO);
}

/*
 * Tells whether a point is inside the contours of polylines, each taken as
 * closed, under the rule; a point on a side is.
 */
static int
canvas_lines_contain(
	const struct vec_lines *lines,
	double x,
	double y,
	enum vec_fill_rule rule)
{
	const struct vec_contour *contour;
	const struct vec_vertex *vertices;
	double ax;
	double ay;
	double bx;
	double by;
	double dx;
	double dy;
	double along;
	double across;
	double length_squared;
	int winding;
	size_t index;
	size_t step;

	/* Each contour, taken as closed: a point on a side is inside, otherwise the sides it is level with are counted. */
	winding = 0;
	for (index = 0; index < lines->contour_count; index++) {
		contour = &lines->contours[index];
		vertices = lines->vertices + contour->first;
		for (step = 0; step < contour->count; step++) {
			ax = (double)vertices[step].x;
			ay = (double)vertices[step].y;
			bx = (double)vertices[(step + 1U) % contour->count].x;
			by = (double)vertices[(step + 1U) % contour->count].y;
			dx = bx - ax;
			dy = by - ay;
			length_squared = dx * dx + dy * dy;
			if (length_squared > 0.0) {
				along = ((x - ax) * dx + (y - ay) * dy) / length_squared;
				across = (x - ax) * dy - (y - ay) * dx;
				if (along >= 0.0 && along <= 1.0 && across * across <= 1.0e-12 * length_squared)
					return 1;
			} else if (x == ax && y == ay) {
				return 1;
			}
			if (ay <= y) {
				if (by > y && (bx - ax) * (y - ay) - (x - ax) * (by - ay) > 0.0)
					winding++;
			} else {
				if (by <= y && (bx - ax) * (y - ay) - (x - ax) * (by - ay) < 0.0)
					winding--;
			}
		}
	}

	/* Inside by the rule. */
	if (rule == VEC_FILL_EVENODD)
		return (winding & 1) != 0;
	return winding != 0;
}

/*
 * Makes the coverage of the rectangle outer (left, top, right, bottom in
 * the user's space) less the rectangle inner (NULL for none), mapped by
 * the transform, into the surface's coverage.  Returns 0 when there is
 * nothing to draw.
 */
int
canvas_rects_coverage(
	struct canvas_surface *surface,
	const double outer[4],
	const double inner[4])
{
	/* The two as polygons, the inner one a hole by the even-odd rule. */
	vec_lines_reset(&surface->lines);
	canvas_push_rect(surface, outer);
	if (inner != NULL)
		canvas_push_rect(surface, inner);
	return canvas_rasterize(surface, VEC_FILL_EVENODD);
}

/*
 * Paints the rectangle outer less the rectangle inner (NULL for none),
 * mapped by the transform: a rectangle fill, a clear, or a rectangle's
 * outline.  Its coverage is composited, cut by the clip.
 */
void
canvas_paint_rects(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	const struct canvas_paint *paint,
	const double outer[4],
	const double inner[4],
	int *note)
{
	int usable;

	/* The shape; none, nothing to paint. */
	*note = CANVAS_NOTE_NONE;
	usable = canvas_rects_coverage(surface, outer, inner);
	if (!usable)
		return;

	/* The paint or the clear. */
	canvas_composite_paint(surface, operation, paint, note);
}

/*
 * Composites the surface's cover with a paint (NULL: a clear, which has
 * none): a color, or the colors of a gradient or a pattern.  A source that
 * cannot paint leaves the surface as it is.
 */
static void
canvas_composite_paint(
	struct canvas_surface *surface,
	enum canvas_operation operation,
	const struct canvas_paint *paint,
	int *note)
{
	struct canvas_shading shading;
	canvas_shader shader;
	int error;

	/* A color, or a clear. */
	*note = CANVAS_NOTE_NONE;
	if (paint == NULL) {
		canvas_composite_coverage(surface, operation, 0, NULL, NULL, &surface->cover, NULL, note);
		return;
	}
	canvas_shading_init(&shading);
	error = canvas_paint_shader(surface, paint, &shading, &shader);
	if (error == 0)
		canvas_composite_coverage(surface, operation, paint->color, shader, &shading, &surface->cover, NULL, note);
	canvas_shading_release(&shading);
}

/* Adds the rectangle left, top, right, bottom of the user's space, mapped by the transform, as a contour of the lines. */
static void
canvas_push_rect(
	struct canvas_surface *surface,
	const double rect[4])
{
	struct vec_point point;
	unsigned corner;

	/* The corners, clockwise. */
	for (corner = 0; corner < 4U; corner++) {
		point = canvas_map(&surface->state.matrix, rect[(corner == 1U || corner == 2U) ? 2 : 0], rect[(corner >= 2U) ? 3 : 1]);
		if (corner == 0U)
			vec_lines_begin(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
		else
			vec_lines_add(&surface->lines, point.x, point.y, VEC_VERTEX_CORNER);
	}
	vec_lines_close(&surface->lines);
}

/* Maps a point of the user's space to the canvas; a value too large for the vector code is held at its limit. */
static struct vec_point
canvas_map(
	const struct vec_matrix *matrix,
	double x,
	double y)
{
	struct vec_point point;

	point.x = (float)canvas_clamp_coordinate((double)matrix->a * x + (double)matrix->c * y + (double)matrix->e);
	point.y = (float)canvas_clamp_coordinate((double)matrix->b * x + (double)matrix->d * y + (double)matrix->f);
	return point;
}

/* Holds a coordinate within what a path takes; one that is not a number is 0. */
static double
canvas_clamp_coordinate(
	double value)
{
	if (value != value)
		return 0.0;
	if (value > (double)VEC_COORD_MAX)
		return (double)VEC_COORD_MAX;
	if (value < -(double)VEC_COORD_MAX)
		return -(double)VEC_COORD_MAX;
	return value;
}

/* Starts a subpath at a point of the user's space when the path has none. */
static void
canvas_ensure_subpath(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y)
{
	if (!path->has_current)
		canvas_path_move_to(path, matrix, x, y);
}

/*
 * Gives the point of an ellipse at an angle: its center, radii, the
 * rotation's sine and cosine.
 */
static void
canvas_arc_point(
	double x,
	double y,
	double radius_x,
	double radius_y,
	double sine,
	double cosine,
	double angle,
	double *out_x,
	double *out_y)
{
	double px;
	double py;

	px = radius_x * cos(angle);
	py = radius_y * sin(angle);
	*out_x = x + px * cosine - py * sine;
	*out_y = y + px * sine + py * cosine;
}

/*
 * Adds the curves of an arc of an ellipse from the angle start through
 * sweep (negative for anticlockwise), each curve of at most a quarter
 * turn, to the current point's subpath.  The arc starts where the path is.
 */
static void
canvas_arc_segments(
	struct vec_path *path,
	const struct vec_matrix *matrix,
	double x,
	double y,
	double radius_x,
	double radius_y,
	double rotation,
	double start,
	double sweep)
{
	double sine;
	double cosine;
	double step;
	double handle;
	double from;
	double to;
	double p0x;
	double p0y;
	double p3x;
	double p3y;
	double c1x;
	double c1y;
	double c2x;
	double c2y;
	unsigned count;
	unsigned index;

	/* No sweep: no curve. */
	if (sweep == 0.0)
		return;

	/* The pieces of a quarter turn at most, each by the same angle. */
	count = (unsigned)ceil(fabs(sweep) / (CANVAS_PI / 2.0) - 1.0e-9);
	if (count < 1U)
		count = 1U;
	step = sweep / (double)count;
	handle = 4.0 / 3.0 * tan(step / 4.0);
	sine = sin(rotation);
	cosine = cos(rotation);

	/* Each piece is a cubic curve whose handles lie along the tangents at its ends. */
	for (index = 0; index < count; index++) {
		from = start + step * (double)index;
		to = start + step * (double)(index + 1U);
		canvas_arc_point(x, y, radius_x, radius_y, sine, cosine, from, &p0x, &p0y);
		canvas_arc_point(x, y, radius_x, radius_y, sine, cosine, to, &p3x, &p3y);
		canvas_arc_point(x, y, radius_x, radius_y, sine, cosine, from + CANVAS_PI / 2.0, &c1x, &c1y);
		canvas_arc_point(x, y, radius_x, radius_y, sine, cosine, to + CANVAS_PI / 2.0, &c2x, &c2y);
		c1x = p0x + (c1x - x) * handle;
		c1y = p0y + (c1y - y) * handle;
		c2x = p3x - (c2x - x) * handle;
		c2y = p3y - (c2y - y) * handle;
		canvas_path_bezier_to(path, matrix, c1x, c1y, c2x, c2y, p3x, p3y);
	}
}

/* Computes the stroke's half-width in canvas pixels, clamped to valid coordinates. */
static double
canvas_stroke_half_width(
	const struct canvas_state *state)
{
	double half_width;

	/* Scales half the line width by the transform's maximum stretch. */
	half_width = canvas_clamp_coordinate((double)state->line_width * 0.5 * (double)vec_matrix_scale_max(&state->matrix));
	if (half_width < 0.0)
		half_width = 0.0;
	return half_width;
}

/*
 * Flattens a path of canvas pixels into the surface's polylines.  Returns 0
 * for a path with nothing to draw (no commands, an error, no contour).
 */
static int
canvas_flatten(
	struct canvas_surface *surface,
	const struct vec_path *path,
	double half_width)
{
	struct vec_path_view view;
	int error;

	/* A path with no commands, or one that failed, is nothing. */
	if (path->verb_count == 0U || path->error != 0)
		return 0;
	vec_path_view_of(path, &view);
	vec_lines_reset(&surface->lines);
	if (half_width > 0.0)
		error = vec_flatten_wide(&view, NULL, VEC_TOLERANCE_DEFAULT, (float)half_width, &surface->lines);
	else
		error = vec_flatten(&view, NULL, VEC_TOLERANCE_DEFAULT, &surface->lines);
	if (error != 0)
		return 0;
	return surface->lines.contour_count != 0U;
}

/*
 * Rasterizes the surface's polylines over the canvas into its coverage.
 * Returns 0 when the canvas has no pixels to draw on, or the shape could
 * not be rasterized.
 */
static int
canvas_rasterize(
	struct canvas_surface *surface,
	enum vec_fill_rule rule)
{
	return canvas_rasterize_lines(surface, &surface->lines, rule);
}

/* Rasterizes given polylines the same way. */
static int
canvas_rasterize_lines(
	struct canvas_surface *surface,
	const struct vec_lines *lines,
	enum vec_fill_rule rule)
{
	struct vec_irect area;
	int error;

	/* The canvas, when it has an area the rasterizer takes. */
	if (surface->width <= 0 || surface->height <= 0 || surface->width > CANVAS_SIDE_MAX || surface->height > CANVAS_SIDE_MAX)
		return 0;
	area.left = 0;
	area.top = 0;
	area.right = surface->width;
	area.bottom = surface->height;
	error = vec_rasterize(lines, rule, 0.0f, 0.0f, &area, &surface->cover);
	return error == 0;
}
