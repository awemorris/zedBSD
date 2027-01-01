/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading one glyph's outline out of glyf, and its advance out of hmtx.
 *
 * A glyph is a set of closed contours of points.  A point is either on the
 * curve or a control point of a quadratic curve; two control points in a row
 * imply an on-curve point halfway between them, which is how the format
 * saves space.  The curves are turned into line segments here, because the
 * rasterizer works on segments and the difference is invisible at the sizes
 * a screen uses.
 *
 * A composite glyph is built from other glyphs placed at offsets, which is
 * how accented letters are made.  It is flattened by the same walk as the
 * vector outlines (contour.c), which bounds the nesting so that a font
 * cannot ask this to recurse forever.  A CFF face's glyphs (cff.c) come
 * through the same walk, already as quadratic curves, and so do a varied
 * face's glyphs (variation.c), whose points the walk moves.
 */

#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>

/* The flags a simple glyph's points carry. */
#define ON_CURVE	0x01U
#define X_SHORT		0x02U
#define Y_SHORT		0x04U
#define REPEAT		0x08U
#define X_SAME		0x10U
#define Y_SAME		0x20U

/*
 * Makes a glyph outline bold.
 *
 * The pen is an ellipse with radii of half the horizontal and half the vertical
 * strength.  The bold shape approximates the Minkowski sum of the filled region
 * and that pen without adding points: every edge moves outward by the reach of
 * the pen across it, and every corner goes where the two moved edges meet.  At
 * the end the whole outline shifts right and up by the pen radii, so that the
 * left and bottom sides of upright and level edges stay where they were.
 *
 * Procedure referenced: W. Tiller and E. G. Hanson, "Offsets of
 * Two-Dimensional Profiles", IEEE Computer Graphics and Applications 4(9),
 * 1984 (offsetting a profile by intersecting the lines of its moved edges).
 *
 * Procedure referenced: M. de Berg, O. Cheong, M. van Kreveld and M. Overmars,
 * "Computational Geometry: Algorithms and Applications", 3rd ed., Springer,
 * 2008, chapter 13 (Minkowski sums).
 */

/* How far a corner may travel, in multiples of the larger move of its two edges. */
#define CORNER_REACH	2.0

/* Two edges whose directions differ by a smaller sine than this count as parallel. */
#define PARALLEL_SINE	1.0e-4

/* At how many places along a contour, about, its fill side is asked. */
#define SIDE_PLACES	8U

/*
 * The elliptical pen the outline is thickened with, held as its two radii.
 */
struct bold_pen {
	double radius_x;
	double radius_y;
};

/*
 * One corner of the contour being worked on, with the edge that leaves it.
 *
 * A corner stands for a run of neighboring points that share one place, so
 * that no edge between corners has zero length and all points of the run move
 * together.
 */
struct bold_corner {
	/* The run, counted from the point where the walk of the contour began. */
	unsigned first;
	unsigned length;

	/* The place before and after the move. */
	double x;
	double y;
	double moved_x;
	double moved_y;

	/* The leaving edge: its unit direction, outward normal and distance to move. */
	double along_x;
	double along_y;
	double out_x;
	double out_y;
	double offset;

	/* Nonzero when the leaving edge points backwards after the move. */
	int turned;
};

static int load_simple(struct truetype_face *face, const uint8_t *glyf, uint32_t length, struct truetype_outline *outline);
static int read_flags(const uint8_t *glyf, uint32_t length, unsigned count, uint32_t *position, uint8_t *flags);
static int read_coordinates(const uint8_t *glyf, uint32_t length, unsigned count, const uint8_t *flags, uint8_t short_flag, uint8_t same_flag, uint32_t *position, float *values);
static int trace_contour(struct truetype_outline *outline, const struct truetype_point *raw, unsigned first, unsigned last);
static int load_composite(struct truetype_face *face, unsigned glyph, struct truetype_outline *outline, unsigned depth);
static void emit_quadratic(struct truetype_outline *outline, struct truetype_point start, struct truetype_point control, struct truetype_point end);
static int outline_fill_side(const struct truetype_outline *outline);
static double contour_twice_area(const struct truetype_point *points, unsigned count);
static int contour_fill_side(const struct truetype_outline *outline, unsigned contour, unsigned start, int side);
static int outline_winding(const struct truetype_outline *outline, unsigned passed_over, double x, double y);
static int same_place(const struct truetype_point *one, const struct truetype_point *other);
static int contour_has_three_places(const struct truetype_point *points, unsigned count);
static void embolden_contour(struct truetype_point *points, unsigned count, int side, const struct bold_pen *pen, struct bold_corner *corners);
static unsigned gather_corners(const struct truetype_point *points, unsigned count, struct bold_corner *corners, unsigned *origin);
static void measure_edges(struct bold_corner *corners, unsigned corner_count, int side, const struct bold_pen *pen);
static void move_corner(const struct bold_corner *arriving, struct bold_corner *corner);
static void close_turned_edges(struct bold_corner *corners, unsigned corner_count);
static void merge_corners(struct bold_corner *corners, unsigned corner_count, unsigned first, unsigned members);
static void shift_points(struct truetype_point *points, unsigned count, const struct bold_pen *pen);

/*
 * Reports the scale between font units and pixels.
 */
float
truetype_scale(
	const struct truetype_face *face)
{
	/* The pixels of an em over the units of an em. */
	return (float)face->pixels / (float)face->units_per_em;
}

/*
 * Scales a measurement in font units to whole pixels, rounding up.
 */
int
truetype_scale_up(
	const struct truetype_face *face,
	int value)
{
	float scale;
	float scaled;

	/* The measurement in pixels, and the whole pixel at or above it. */
	scale = truetype_scale(face);
	scaled = ceilf((float)value * scale);

	/* Reports the whole pixels. */
	return (int)scaled;
}

/*
 * Scales a measurement in font units to whole pixels, rounding down.
 */
int
truetype_scale_down(
	const struct truetype_face *face,
	int value)
{
	float scale;
	float scaled;

	/* The measurement in pixels, and the whole pixel at or below it. */
	scale = truetype_scale(face);
	scaled = floorf((float)value * scale);

	/* Reports the whole pixels. */
	return (int)scaled;
}

/*
 * Finds where one glyph lies in glyf, using the loca index.
 *
 * A zero-length entry is a glyph with no outline, which is what a space is.
 */
int
truetype_glyph_range(
	const struct truetype_face *face,
	unsigned glyph,
	uint32_t *offset,
	uint32_t *length)
{
	uint32_t start;
	uint32_t end;

	/* Refuses a glyph this font does not have. */
	if (glyph >= face->glyph_count)
		return EINVAL;

	/* Reads the glyph's start and the next glyph's, by the index's format. */
	if (face->long_loca) {
		/* Refuses a loca table too short for this glyph. */
		if ((uint32_t)(glyph + 1U) * 4U + 4U > face->loca_size)
			return EINVAL;

		/* The long format stores the offsets as they are. */
		start = truetype_u32(face->loca + (size_t)glyph * 4U);
		end = truetype_u32(face->loca + (size_t)(glyph + 1U) * 4U);
	} else {
		/* Refuses a loca table too short for this glyph. */
		if ((uint32_t)(glyph + 1U) * 2U + 2U > face->loca_size)
			return EINVAL;

		/* The short format stores half the offset. */
		start = (uint32_t)truetype_u16(face->loca + (size_t)glyph * 2U) * 2U;
		end = (uint32_t)truetype_u16(face->loca + (size_t)(glyph + 1U) * 2U) * 2U;
	}

	/* Refuses an entry that names a range outside glyf. */
	if (end < start || end > face->glyf_size)
		return EINVAL;

	/* Succeeded: the glyph's place and length in glyf. */
	*offset = start;
	*length = end - start;
	return 0;
}

/*
 * Reports a glyph's advance width in whole pixels.
 *
 * hmtx holds one entry per glyph up to hmetric_count, after which every
 * glyph keeps the last advance: a monospaced tail is stored once.
 */
int
truetype_advance(
	const struct truetype_face *face,
	unsigned glyph,
	int *advance)
{
	unsigned index;
	int units;
	int error;

	/* Refuses a font with no advance widths at all. */
	if (face->hmetric_count == 0)
		return EINVAL;

	/* The glyph's own entry, or the last one for a glyph of the tail. */
	index = glyph;
	if (glyph >= face->hmetric_count)
		index = (unsigned)(face->hmetric_count - 1U);

	/* Refuses an entry the table does not hold. */
	if ((uint32_t)index * 4U + 2U > face->hmtx_size)
		return EINVAL;

	/* The advance in font units, moved to the face's instance when it has one (variation.c). */
	units = (int)truetype_u16(face->hmtx + (size_t)index * 4U);
	error = truetype_vary_advance(face, glyph, &units);
	if (error != 0)
		return error;

	/* Succeeded: the advance, rounded up to pixels. */
	*advance = truetype_scale_up(face, units);
	return 0;
}

/*
 * Adds one glyph's outline, in pixels, to an outline: a simple glyph's
 * contours, or a composite glyph's components (depth counts the nesting).
 *
 * Returns 0 (a glyph without an outline adds nothing), EINVAL for a glyph
 * the font does not hold whole, ENOTSUP for more contours or points than
 * an outline holds, ENOSPC when the outline fills up, ELOOP for
 * components nested too deep, or ENOMEM when memory runs out.
 */
int
truetype_outline_load(
	struct truetype_face *face,
	unsigned glyph,
	struct truetype_outline *outline,
	unsigned depth)
{
	const uint8_t *entry;
	uint32_t offset;
	uint32_t length;
	int contours;
	int error;

	/* A CFF face's glyph, or a varied one, is read as points in design units, then traced as a composite's are. */
	if (face->cff != NULL || face->variation != NULL) {
		error = load_composite(face, glyph, outline, depth);
		if (error != 0)
			return error;
		return 0;
	}

	/* Finds the glyph in glyf. */
	error = truetype_glyph_range(face, glyph, &offset, &length);
	if (error != 0)
		return error;

	/* A glyph with no outline, which is what a space is, adds nothing. */
	if (length == 0)
		return 0;

	/* Refuses an entry too short to hold its own header. */
	if (length < 10U)
		return EINVAL;
	entry = face->glyf + offset;
	contours = truetype_s16(entry);

	/* A count of contours makes a simple glyph, a negative one a composite. */
	if (contours >= 0) {
		error = load_simple(face, entry, length, outline);
	} else {
		error = load_composite(face, glyph, outline, depth);
	}

	/* Reports why the glyph could not be added. */
	if (error != 0)
		return error;

	/* Succeeded: the glyph's outline is added. */
	return 0;
}

/*
 * Reports the box around an outline's points (all zero for an empty one).
 */
void
truetype_outline_bounds(
	const struct truetype_outline *outline,
	float *minimum_x,
	float *minimum_y,
	float *maximum_x,
	float *maximum_y)
{
	unsigned index;

	/* An outline with nothing in it has an empty box. */
	if (outline->point_count == 0) {
		*minimum_x = 0.0f;
		*minimum_y = 0.0f;
		*maximum_x = 0.0f;
		*maximum_y = 0.0f;
		return;
	}

	/* The box starts at the first point. */
	*minimum_x = outline->points[0].x;
	*maximum_x = outline->points[0].x;
	*minimum_y = outline->points[0].y;
	*maximum_y = outline->points[0].y;

	/* Widens the box to each other point. */
	for (index = 1; index < outline->point_count; index++) {
		/* A point further left than any before it. */
		if (outline->points[index].x < *minimum_x)
			*minimum_x = outline->points[index].x;

		/* A point further right than any before it. */
		if (outline->points[index].x > *maximum_x)
			*maximum_x = outline->points[index].x;

		/* A point lower than any before it. */
		if (outline->points[index].y < *minimum_y)
			*minimum_y = outline->points[index].y;

		/* A point higher than any before it. */
		if (outline->points[index].y > *maximum_y)
			*maximum_y = outline->points[index].y;
	}
}

/*
 * Thickens a glyph outline by the given horizontal and vertical strengths.
 *
 * The strengths are in pixels and not negative.  Only coordinates change: the
 * points, the contours and the on-curve marks stay as they are.  The outline is
 * read as straight edges, each contour closing back on its first point.
 *
 * Edges are moved and their lines intersected after Tiller and Hanson (1984);
 * the shape approximated is the Minkowski sum of the fill and an elliptical pen
 * (de Berg et al., chapter 13).
 *
 * Returns 0, or ENOMEM with the outline untouched.
 */
int
truetype_outline_embolden(
	struct truetype_outline *outline,
	float x_strength,
	float y_strength)
{
	struct bold_corner *corners;
	struct bold_pen pen;
	int sides[TRUETYPE_CONTOURS_MAX];
	unsigned contour;
	unsigned start;
	unsigned end;
	int side;
	int three_places;

	/* A pen without size leaves every coordinate as it is. */
	if (x_strength == 0.0f && y_strength == 0.0f)
		return 0;

	/* An outline without points has nothing to move. */
	if (outline->point_count == 0)
		return 0;

	/* Takes the working space before any point moves, so a failure changes nothing. */
	corners = malloc(outline->point_count * sizeof(*corners));
	if (corners == NULL)
		return ENOMEM;

	/* Sets up the pen from the two strengths. */
	pen.radius_x = (double)x_strength * 0.5;
	pen.radius_y = (double)y_strength * 0.5;

	/* Decides on which side of each contour's edges the fill lies, before any contour moves. */
	side = outline_fill_side(outline);
	start = 0;
	for (contour = 0; contour < outline->contour_count; contour++) {
		sides[contour] = contour_fill_side(outline, contour, start, side);
		start = outline->ends[contour];
	}

	/* Thickens each contour in turn. */
	start = 0;
	for (contour = 0; contour < outline->contour_count; contour++) {
		end = outline->ends[contour];
		side = sides[contour];

		/* Finds out whether the contour spans enough places to have corners. */
		three_places = contour_has_three_places(outline->points + start, end - start);

		/* A contour with no inside, or no known fill side, is only shifted. */
		if (side != 0 && three_places) {
			embolden_contour(outline->points + start, end - start, side, &pen, corners);
		} else {
			shift_points(outline->points + start, end - start, &pen);
		}

		/* The next contour begins where this one stopped. */
		start = end;
	}

	/* Shifts any point past the last contour along with the rest. */
	shift_points(outline->points + start, outline->point_count - start, &pen);

	/* Releases the working space. */
	free(corners);

	/* Succeeded: the outline is now bold. */
	return 0;
}

/*
 * Moves every point of an outline right by slant times its height over the
 * baseline.
 */
void
truetype_outline_slant(
	struct truetype_outline *outline,
	float slant)
{
	unsigned index;

	/* Only x changes, so the lines and the curves stay lines and curves. */
	for (index = 0; index < outline->point_count; index++)
		outline->points[index].x += outline->points[index].y * slant;
}

/* Tells the fill side from the total signed area: 1 left of the edges, -1 right, 0 unknown. */
static int
outline_fill_side(
	const struct truetype_outline *outline)
{
	double twice_area;
	unsigned contour;
	unsigned start;
	unsigned end;

	/* Adds up the areas of every contour. */
	twice_area = 0.0;
	start = 0;
	for (contour = 0; contour < outline->contour_count; contour++) {
		end = outline->ends[contour];
		twice_area += contour_twice_area(outline->points + start, end - start);
		start = end;
	}

	/* A counterclockwise total means the fill is on the left of each edge. */
	if (twice_area > 0.0)
		return 1;

	/* A clockwise total means the fill is on the right. */
	if (twice_area < 0.0)
		return -1;

	/* Without any net area neither side can be called the fill. */
	return 0;
}

/* Twice the signed area of one contour: positive when it turns counterclockwise. */
static double
contour_twice_area(
	const struct truetype_point *points,
	unsigned count)
{
	const struct truetype_point *here;
	const struct truetype_point *next;
	double twice_area;
	double here_x;
	double here_y;
	double next_x;
	double next_y;
	unsigned index;

	/* Sums the shoelace terms, measured from the first point to keep them small. */
	twice_area = 0.0;
	for (index = 0; index < count; index++) {
		/* The last point's edge leads back to the first. */
		here = &points[index];
		next = &points[0];
		if (index + 1U < count)
			next = &points[index + 1U];

		/* Adds the term of the edge. */
		here_x = (double)here->x - (double)points[0].x;
		here_y = (double)here->y - (double)points[0].y;
		next_x = (double)next->x - (double)points[0].x;
		next_y = (double)next->y - (double)points[0].y;
		twice_area += here_x * next_y - next_x * here_y;
	}

	/* Reports twice the area. */
	return twice_area;
}

/*
 * Tells the fill side of one contour as outline_fill_side does for them all.
 *
 * A contour need not turn the way the rest of the glyph has it: one that lies
 * in a hole is filled whichever way it turns, because the fill is where the
 * winding is not zero.  The winding of the other contours at places along it
 * tells whether it holds ink or a hole; contours that cross can answer both
 * ways, and the answer most places give is taken.  side is the outline's, for
 * a contour that tells neither.
 */
static int
contour_fill_side(
	const struct truetype_outline *outline,
	unsigned contour,
	unsigned start,
	int side)
{
	const struct truetype_point *points;
	double twice_area;
	double middle_x;
	double middle_y;
	unsigned count;
	unsigned step;
	unsigned index;
	unsigned ink;
	unsigned hole;
	int turn;
	int around;

	/* The way the contour turns; one without an area has no inside. */
	points = outline->points + start;
	count = outline->ends[contour] - start;
	twice_area = contour_twice_area(points, count);
	if (twice_area == 0.0)
		return side;
	turn = 1;
	if (twice_area < 0.0)
		turn = -1;

	/* Asks the middles of a few edges, spread over the contour. */
	step = count / SIDE_PLACES + 1U;
	ink = 0;
	hole = 0;
	for (index = 0; index + 1U < count; index += step) {
		middle_x = ((double)points[index].x + (double)points[index + 1U].x) * 0.5;
		middle_y = ((double)points[index].y + (double)points[index + 1U].y) * 0.5;
		around = outline_winding(outline, contour, middle_x, middle_y);

		/* With no winding around it there, the contour holds ink. */
		if (around == 0)
			ink++;

		/* One that undoes the winding there holds a hole. */
		if (around + turn == 0)
			hole++;
	}

	/* The contour holds ink. */
	if (ink > hole)
		return turn;

	/* The contour holds a hole. */
	if (hole > ink)
		return -turn;

	/* Neither, as for a contour that lies in ink: it moves as the outline's do. */
	return side;
}

/* The winding number of an outline around a place, one contour passed over. */
static int
outline_winding(
	const struct truetype_outline *outline,
	unsigned passed_over,
	double x,
	double y)
{
	const struct truetype_point *here;
	const struct truetype_point *next;
	double crossing;
	unsigned contour;
	unsigned start;
	unsigned end;
	unsigned index;
	int winding;

	/* Counts the edges that cross the line going right from the place. */
	winding = 0;
	start = 0;
	for (contour = 0; contour < outline->contour_count; contour++) {
		end = outline->ends[contour];

		/* Passes over the contour that is asked about. */
		if (contour == passed_over) {
			start = end;
			continue;
		}

		/* Looks at each edge of another one. */
		for (index = start; index < end; index++) {
			/* The last point's edge leads back to the first. */
			here = &outline->points[index];
			next = &outline->points[start];
			if (index + 1U < end)
				next = &outline->points[index + 1U];

			/* Skips an edge that stays on one side of the line. */
			if (((double)here->y <= y && (double)next->y <= y) ||
			    ((double)here->y > y && (double)next->y > y))
				continue;

			/* Skips one that crosses it left of the place. */
			crossing = (double)next->x - (double)here->x;
			crossing *= (y - (double)here->y) / ((double)next->y - (double)here->y);
			crossing += (double)here->x;
			if (crossing <= x)
				continue;

			/* An edge going up turns counterclockwise around the place. */
			if (next->y > here->y) {
				winding++;
			} else {
				winding--;
			}
		}

		start = end;
	}

	/* Reports the winding. */
	return winding;
}

/* Tells whether two points have the same coordinates. */
static int
same_place(
	const struct truetype_point *one,
	const struct truetype_point *other)
{
	/* Both coordinates have to agree. */
	if (one->x == other->x && one->y == other->y)
		return 1;

	/* Reports two different places. */
	return 0;
}

/* Tells whether a contour visits at least three different places. */
static int
contour_has_three_places(
	const struct truetype_point *points,
	unsigned count)
{
	unsigned index;
	unsigned second;
	int have_second;
	int repeats_first;
	int repeats_second;

	/* Looks for a place unlike the first, then for one unlike both. */
	have_second = 0;
	second = 0;
	for (index = 1; index < count; index++) {
		/* Passes over returns to the first place. */
		repeats_first = same_place(&points[index], &points[0]);
		if (repeats_first)
			continue;

		/* Remembers the second place when it first appears. */
		if (!have_second) {
			second = index;
			have_second = 1;
			continue;
		}

		/* A place unlike both of them is the third. */
		repeats_second = same_place(&points[index], &points[second]);
		if (!repeats_second)
			return 1;
	}

	/* Reports a contour that is at most a segment. */
	return 0;
}

/* Moves the edges and corners of one contour of at least three places. */
static void
embolden_contour(
	struct truetype_point *points,
	unsigned count,
	int side,
	const struct bold_pen *pen,
	struct bold_corner *corners)
{
	struct truetype_point *point;
	unsigned corner_count;
	unsigned origin;
	unsigned index;
	unsigned previous;
	unsigned member;

	/* Folds repeated points into corners, so that every edge has a length. */
	corner_count = gather_corners(points, count, corners, &origin);

	/* Finds how far, and which way, each edge moves. */
	measure_edges(corners, corner_count, side, pen);

	/* Puts each corner where its two moved edges take it. */
	for (index = 0; index < corner_count; index++) {
		previous = (index + corner_count - 1) % corner_count;
		move_corner(&corners[previous], &corners[index]);
	}

	/* Closes up the places where nearby edges passed through each other. */
	close_turned_edges(corners, corner_count);

	/* Writes every corner back to all of its points, shifted right and up. */
	for (index = 0; index < corner_count; index++) {
		for (member = 0; member < corners[index].length; member++) {
			point = &points[(origin + corners[index].first + member) % count];
			point->x = (float)(corners[index].moved_x + pen->radius_x);
			point->y = (float)(corners[index].moved_y + pen->radius_y);
		}
	}
}

/* Lists the corners of a contour, starting where a run of equal points starts. */
static unsigned
gather_corners(
	const struct truetype_point *points,
	unsigned count,
	struct bold_corner *corners,
	unsigned *origin)
{
	const struct truetype_point *point;
	struct bold_corner *corner;
	unsigned corner_count;
	unsigned begin;
	unsigned previous;
	unsigned step;
	int repeated;

	/* Finds a point unlike the one before it, so that no run wraps around the walk. */
	for (begin = 0; begin < count; begin++) {
		previous = (begin + count - 1) % count;
		repeated = same_place(&points[begin], &points[previous]);
		if (!repeated)
			break;
	}

	/* Walks once around the contour, opening a corner at each new place. */
	corner = NULL;
	corner_count = 0;
	for (step = 0; step < count; step++) {
		point = &points[(begin + step) % count];

		/* A point at the current place only lengthens the run. */
		if (corner != NULL &&
		    corner->x == (double)point->x &&
		    corner->y == (double)point->y) {
			corner->length++;
			continue;
		}

		/* Opens the corner of the new place. */
		corner = &corners[corner_count];
		corner->first = step;
		corner->length = 1;
		corner->x = (double)point->x;
		corner->y = (double)point->y;
		corner_count++;
	}

	/* Succeeded: hands back where the walk began and how many corners it met. */
	*origin = begin;
	return corner_count;
}

/* Gives every edge its direction, outward normal and distance to move. */
static void
measure_edges(
	struct bold_corner *corners,
	unsigned corner_count,
	int side,
	const struct bold_pen *pen)
{
	struct bold_corner *corner;
	const struct bold_corner *next;
	double span_x;
	double span_y;
	double length;
	double reach_x;
	double reach_y;
	unsigned index;

	/* Measures the edge that leaves each corner. */
	for (index = 0; index < corner_count; index++) {
		corner = &corners[index];
		next = &corners[(index + 1) % corner_count];

		/* Takes the unit direction of the edge. */
		span_x = next->x - corner->x;
		span_y = next->y - corner->y;
		length = sqrt(span_x * span_x + span_y * span_y);
		corner->along_x = span_x / length;
		corner->along_y = span_y / length;

		/* Turns the direction a quarter turn away from the fill. */
		corner->out_x = (double)side * corner->along_y;
		corner->out_y = -(double)side * corner->along_x;

		/* The edge moves as far as the ellipse reaches along that normal. */
		reach_x = pen->radius_x * corner->out_x;
		reach_y = pen->radius_y * corner->out_y;
		corner->offset = sqrt(reach_x * reach_x + reach_y * reach_y);
	}
}

/* Moves one corner to suit the edge arriving at it and the edge leaving it. */
static void
move_corner(
	const struct bold_corner *arriving,
	struct bold_corner *corner)
{
	double sine;
	double cosine;
	double magnitude;
	double limit;
	double travel;
	double step_x;
	double step_y;

	/* Compares the two directions; their normals turn by the same angle. */
	sine = arriving->out_x * corner->out_y - arriving->out_y * corner->out_x;
	cosine = arriving->out_x * corner->out_x + arriving->out_y * corner->out_y;
	magnitude = fabs(sine);

	/* Takes the larger of the two edge moves. */
	limit = arriving->offset;
	if (corner->offset > limit)
		limit = corner->offset;

	/* The longest move this corner may make is a multiple of it. */
	limit *= CORNER_REACH;

	/* Picks the move by how the two edges lie to each other. */
	if (magnitude >= PARALLEL_SINE) {
		/* The moved lines cross: solve both line equations for the move. */
		step_x = (arriving->offset * corner->out_y - corner->offset * arriving->out_y) / sine;
		step_y = (corner->offset * arriving->out_x - arriving->offset * corner->out_x) / sine;

		/* A sharp corner is cut short, keeping its heading. */
		travel = sqrt(step_x * step_x + step_y * step_y);
		if (travel > limit) {
			step_x *= limit / travel;
			step_y *= limit / travel;
		}
	} else if (cosine > 0.0) {
		/* The edges run on together: move by the mean of their two moves. */
		step_x = (arriving->offset * arriving->out_x + corner->offset * corner->out_x) * 0.5;
		step_y = (arriving->offset * arriving->out_y + corner->offset * corner->out_y) * 0.5;
	} else {
		/* The outline doubles back: carry the tip onward as far as allowed. */
		step_x = arriving->along_x * limit;
		step_y = arriving->along_y * limit;
	}

	/* Records where the corner goes. */
	corner->moved_x = corner->x + step_x;
	corner->moved_y = corner->y + step_y;
}

/* Draws together the corners of each stretch of edges that now point backwards. */
static void
close_turned_edges(
	struct bold_corner *corners,
	unsigned corner_count)
{
	struct bold_corner *corner;
	const struct bold_corner *next;
	double progress;
	unsigned kept;
	unsigned index;
	unsigned step;
	unsigned run_start;
	unsigned run_edges;

	/* Marks each edge by whether it still heads the way it did. */
	kept = corner_count;
	for (index = 0; index < corner_count; index++) {
		corner = &corners[index];
		next = &corners[(index + 1) % corner_count];
		progress = (next->x - corner->x) * (next->moved_x - corner->moved_x) +
			   (next->y - corner->y) * (next->moved_y - corner->moved_y);

		/* A negative inner product means the edge now points backwards. */
		corner->turned = 0;
		if (progress < 0.0) {
			corner->turned = 1;
		} else {
			kept = index;
		}
	}

	/* A contour with every edge turned has closed up entirely. */
	if (kept == corner_count) {
		merge_corners(corners, corner_count, 0, corner_count);
		return;
	}

	/* Walks the edges from just after a kept one, ending on it, so each stretch is whole. */
	run_start = 0;
	run_edges = 0;
	for (step = 1; step <= corner_count; step++) {
		index = (kept + step) % corner_count;

		/* A turned edge opens or lengthens a stretch. */
		if (corners[index].turned) {
			/* The first turned edge says where the stretch starts. */
			if (run_edges == 0)
				run_start = index;

			run_edges++;
			continue;
		}

		/* A kept edge ends the stretch, which has one more corner than edges. */
		if (run_edges != 0) {
			merge_corners(corners, corner_count, run_start, run_edges + 1);
			run_edges = 0;
		}
	}
}

/* Puts a run of neighboring corners on the mean of their moved places. */
static void
merge_corners(
	struct bold_corner *corners,
	unsigned corner_count,
	unsigned first,
	unsigned members)
{
	double sum_x;
	double sum_y;
	unsigned member;
	unsigned index;

	/* Adds up the moved places of the run. */
	sum_x = 0.0;
	sum_y = 0.0;
	for (member = 0; member < members; member++) {
		index = (first + member) % corner_count;
		sum_x += corners[index].moved_x;
		sum_y += corners[index].moved_y;
	}

	/* Moves every corner of the run to the mean. */
	for (member = 0; member < members; member++) {
		index = (first + member) % corner_count;
		corners[index].moved_x = sum_x / (double)members;
		corners[index].moved_y = sum_y / (double)members;
	}
}

/* Shifts points right and up by the pen radii without reshaping them. */
static void
shift_points(
	struct truetype_point *points,
	unsigned count,
	const struct bold_pen *pen)
{
	unsigned index;

	/* Shifts each point of the range. */
	for (index = 0; index < count; index++) {
		points[index].x = (float)((double)points[index].x + pen->radius_x);
		points[index].y = (float)((double)points[index].y + pen->radius_y);
	}
}

/* Reads a simple glyph (its contours, flags and coordinates) into the outline, in pixels. */
static int
load_simple(
	struct truetype_face *face,
	const uint8_t *glyf,
	uint32_t length,
	struct truetype_outline *outline)
{
	struct truetype_point raw[TRUETYPE_POINTS_MAX];
	float values[TRUETYPE_POINTS_MAX];
	uint8_t flags[TRUETYPE_POINTS_MAX];
	uint32_t position;
	uint32_t instructions;
	unsigned contours;
	unsigned count;
	unsigned index;
	unsigned first;
	unsigned last;
	unsigned contour;
	float scale;
	int error;

	/* The number of contours. */
	contours = truetype_u16(glyf);

	/* A glyph of no contours draws nothing, and has no end points to read. */
	if (contours == 0U)
		return 0;

	/* Refuses a glyph with more contours than an outline holds. */
	if (contours > TRUETYPE_CONTOURS_MAX)
		return ENOTSUP;

	/* Refuses a header the entry does not hold. */
	if (length < 10U + (uint32_t)contours * 2U + 2U)
		return EINVAL;

	/* The number of points: one past the last contour's end point. */
	count = truetype_u16(glyf + 10U + (size_t)(contours - 1U) * 2U) + 1U;

	/* Refuses a glyph with more points than an outline holds. */
	if (count > TRUETYPE_POINTS_MAX)
		return ENOTSUP;

	/* The instructions after the end points, which are not followed. */
	position = 10U + (uint32_t)contours * 2U;
	instructions = truetype_u16(glyf + position);
	position += 2U;

	/* Refuses instructions the entry does not hold, and passes over them. */
	if (instructions > length - position)
		return EINVAL;
	position += instructions;

	/* Reads each point's flags. */
	error = read_flags(glyf, length, count, &position, flags);
	if (error != 0)
		return error;

	/* Reads the x coordinates. */
	error = read_coordinates(glyf, length, count, flags, X_SHORT, X_SAME, &position, values);
	if (error != 0)
		return error;

	/* The points' x, in pixels. */
	scale = truetype_scale(face);
	for (index = 0; index < count; index++)
		raw[index].x = values[index];

	/* Reads the y coordinates. */
	error = read_coordinates(glyf, length, count, flags, Y_SHORT, Y_SAME, &position, values);
	if (error != 0)
		return error;

	/* The points' y, and whether each is on the curve. */
	for (index = 0; index < count; index++) {
		raw[index].y = values[index];
		raw[index].on_curve = (flags[index] & ON_CURVE) != 0;
	}

	/* The outline is kept in pixels, with y growing upward as the font has it. */
	for (index = 0; index < count; index++) {
		raw[index].x *= scale;
		raw[index].y *= scale;
	}

	/* Traces each contour, turning its curves into segments. */
	first = 0;
	for (contour = 0; contour < contours; contour++) {
		/* The contour's last point. */
		last = truetype_u16(glyf + 10U + (size_t)contour * 2U);

		/* Refuses an end point outside the point list, or before the contour's first. */
		if (last >= count || last < first)
			return EINVAL;

		/* Adds the contour's segments. */
		error = trace_contour(outline, raw, first, last);
		if (error != 0)
			return error;

		/* The next contour starts after this one. */
		first = last + 1U;
	}

	/* Succeeded: the glyph's contours are added. */
	return 0;
}

/*
 * Reads a simple glyph's flags, one a point; a flag with REPEAT is followed
 * by how many more points have the same flag.
 */
static int
read_flags(
	const uint8_t *glyf,
	uint32_t length,
	unsigned count,
	uint32_t *position,
	uint8_t *flags)
{
	unsigned index;
	unsigned repeat;

	/* Reads each flag until every point has one. */
	index = 0;
	while (index < count) {
		/* Refuses a flag the entry does not hold. */
		if (*position >= length)
			return EINVAL;

		/* The point's flag. */
		flags[index] = glyf[*position];
		(*position)++;
		index++;

		/* A flag without REPEAT is the only one. */
		if ((flags[index - 1U] & REPEAT) == 0)
			continue;

		/* Refuses a repeat count the entry does not hold. */
		if (*position >= length)
			return EINVAL;

		/* The number of points that repeat it. */
		repeat = glyf[*position];
		(*position)++;

		/* Gives the following points the same flag, within the glyph's points. */
		while (repeat > 0 && index < count) {
			flags[index] = flags[index - 1U];
			index++;
			repeat--;
		}
	}

	/* Succeeded: every point has its flag. */
	return 0;
}

/*
 * Reads a simple glyph's x or y coordinates, which are stored as
 * differences: a short one is a byte whose sign is the same flag, a long
 * one two bytes, and a point with the same flag and no short one keeps the
 * coordinate before it.
 */
static int
read_coordinates(
	const uint8_t *glyf,
	uint32_t length,
	unsigned count,
	const uint8_t *flags,
	uint8_t short_flag,
	uint8_t same_flag,
	uint32_t *position,
	float *values)
{
	unsigned index;
	int value;

	/* Adds each difference to the coordinate before it, from zero. */
	value = 0;
	for (index = 0; index < count; index++) {
		if ((flags[index] & short_flag) != 0) {
			/* The short form: refuses a byte the entry does not hold. */
			if (*position >= length)
				return EINVAL;

			/* The byte, positive when the same flag is set. */
			if ((flags[index] & same_flag) != 0) {
				value += (int)glyf[*position];
			} else {
				value -= (int)glyf[*position];
			}

			/* Past the byte. */
			(*position)++;
		} else if ((flags[index] & same_flag) == 0) {
			/* The long form: refuses two bytes the entry does not hold. */
			if (*position + 2U > length)
				return EINVAL;

			/* The signed difference. */
			value += truetype_s16(glyf + *position);
			*position += 2U;
		}

		/* The point's coordinate. */
		values[index] = (float)value;
	}

	/* Succeeded: every point has its coordinate. */
	return 0;
}

/*
 * Adds one contour of a simple glyph to the outline: its points from first
 * to last, the curves between control points turned into segments, closed
 * back to where it started.
 */
static int
trace_contour(
	struct truetype_outline *outline,
	const struct truetype_point *raw,
	unsigned first,
	unsigned last)
{
	struct truetype_point start;
	struct truetype_point previous;
	struct truetype_point current;
	struct truetype_point implied;
	struct truetype_point control;
	unsigned index;
	unsigned started;
	unsigned have_control;
	float x;
	float y;

	/*
	 * A contour may begin on a control point, in which case the start is
	 * the midpoint between it and the last point, or the last point itself
	 * when that one is on the curve.
	 */
	if (raw[first].on_curve) {
		start = raw[first];
		index = first + 1U;
	} else if (raw[last].on_curve) {
		start = raw[last];
		index = first;
	} else {
		start.x = (raw[first].x + raw[last].x) * 0.5f;
		start.y = (raw[first].y + raw[last].y) * 0.5f;
		start.on_curve = 1U;
		index = first;
	}

	/* Stops rather than overrunning the point array. */
	if (outline->point_count >= TRUETYPE_POINTS_MAX)
		return ENOSPC;

	/* The contour starts at its start, with no control point waiting. */
	outline->points[outline->point_count] = start;
	outline->point_count++;
	previous = start;
	have_control = 0;
	started = 0;
	x = 0.0f;
	y = 0.0f;

	/* Follows each point of the contour, wrapping to its first. */
	while (started <= last - first) {
		/* The next point. */
		current = raw[first + (index - first) % (last - first + 1U)];
		index++;
		started++;

		/* An on-curve point ends the curve waiting for it, or is a line's end. */
		if (current.on_curve) {
			if (have_control) {
				/* The curve through the waiting control point. */
				implied.x = x;
				implied.y = y;
				implied.on_curve = 0U;
				emit_quadratic(outline, previous, implied, current);
				have_control = 0;
			} else {
				/* Stops rather than overrunning. */
				if (outline->point_count >= TRUETYPE_POINTS_MAX)
					return ENOSPC;

				/* The line's end. */
				outline->points[outline->point_count] = current;
				outline->point_count++;
			}

			/* The next curve or line starts here. */
			previous = current;
			continue;
		}

		/*
		 * Two control points in a row imply an on-curve point halfway
		 * between them, which ends the first curve.
		 */
		if (have_control) {
			implied.x = (x + current.x) * 0.5f;
			implied.y = (y + current.y) * 0.5f;
			implied.on_curve = 1U;
			current.on_curve = 0U;
			previous.on_curve = 1U;
			control.x = x;
			control.y = y;
			control.on_curve = 0U;
			emit_quadratic(outline, previous, control, implied);
			previous = implied;
		}

		/* The control point waits for the curve's end. */
		x = current.x;
		y = current.y;
		have_control = 1U;
	}

	/* Closes the contour back to where it started: by a curve, or by a line when there is room. */
	if (have_control) {
		control.x = x;
		control.y = y;
		control.on_curve = 0U;
		emit_quadratic(outline, previous, control, start);
	} else if (outline->point_count < TRUETYPE_POINTS_MAX) {
		outline->points[outline->point_count] = start;
		outline->point_count++;
	}

	/* Stops rather than overrunning the contour array. */
	if (outline->contour_count >= TRUETYPE_CONTOURS_MAX)
		return ENOSPC;

	/* Succeeded: the contour ends at the outline's last point. */
	outline->ends[outline->contour_count] = outline->point_count;
	outline->contour_count++;
	return 0;
}

/*
 * Reads a composite glyph (other glyphs placed by offsets or by matching
 * points, each with its scale or matrix), a CFF face's glyph or a varied
 * face's one.
 *
 * The components are flattened in design units the way truetype_glyph_outline()
 * flattens them (contour.c), so that the two paths agree, and the result is
 * scaled to pixels and traced like a simple glyph.  Offsets are not rounded
 * to the pixel grid: ROUND_XY_TO_GRID is for a rasterizer that hints, and
 * this one does not.
 */
static int
load_composite(
	struct truetype_face *face,
	unsigned glyph,
	struct truetype_outline *outline,
	unsigned depth)
{
	struct truetype_point raw[TRUETYPE_POINTS_MAX];
	unsigned ends[TRUETYPE_CONTOURS_MAX];
	struct truetype_glyph_outline flat;
	unsigned index;
	unsigned first;
	unsigned contour;
	float scale;
	int error;

	/* The flattened points, in design units, before they become pixels. */
	flat.points = malloc(TRUETYPE_POINTS_MAX * sizeof(*flat.points));
	if (flat.points == NULL)
		return ENOMEM;
	flat.point_capacity = TRUETYPE_POINTS_MAX;
	flat.contour_ends = ends;
	flat.contour_capacity = TRUETYPE_CONTOURS_MAX;

	/* Places every component; more than an outline holds is refused. */
	error = truetype_contour_points(face, glyph, depth, &flat);
	if (error == ENOSPC)
		error = ENOTSUP;
	if (error != 0) {
		free(flat.points);
		return error;
	}

	/* The points in pixels, with y growing upward as the font has it. */
	scale = truetype_scale(face);
	for (index = 0; index < flat.point_count; index++) {
		raw[index].x = flat.points[index].x * scale;
		raw[index].y = flat.points[index].y * scale;
		raw[index].on_curve = flat.points[index].on_curve;
	}
	free(flat.points);

	/* Traces each contour, turning its curves into segments. */
	first = 0;
	for (contour = 0; contour < flat.contour_count; contour++) {
		error = trace_contour(outline, raw, first, ends[contour]);
		if (error != 0)
			return error;
		first = ends[contour] + 1U;
	}

	/* Succeeded: every component is added. */
	return 0;
}

/*
 * Turns one quadratic curve into line segments.
 *
 * The number of segments follows how far the control point sits from the
 * chord: a nearly straight curve needs one, a tight one needs more.  At the
 * sizes a screen uses this is never many.
 */
static void
emit_quadratic(
	struct truetype_outline *outline,
	struct truetype_point start,
	struct truetype_point control,
	struct truetype_point end)
{
	float deviation;
	float x;
	float y;
	float t;
	float u;
	unsigned steps;
	unsigned step;

	/* How far the control point sits from the chord's middle, which decides the segments. */
	deviation = fabsf(control.x - (start.x + end.x) * 0.5f) + fabsf(control.y - (start.y + end.y) * 0.5f);

	/*
	 * A curve is never worth more than sixteen segments.  The distance is
	 * compared before it becomes an integer: a damaged font's scales can
	 * make one past what an unsigned holds.
	 */
	steps = 16U;
	if (deviation < 28.0f)
		steps = (unsigned)(deviation * 0.5f) + 2U;

	/* Adds the end of each segment along the curve. */
	for (step = 1; step <= steps; step++) {
		/* Stops rather than overrunning the point array. */
		if (outline->point_count >= TRUETYPE_POINTS_MAX)
			return;

		/* The curve's point at the step. */
		t = (float)step / (float)steps;
		u = 1.0f - t;
		x = u * u * start.x + 2.0f * u * t * control.x + t * t * end.x;
		y = u * u * start.y + 2.0f * u * t * control.y + t * t * end.y;

		/* Adds it, on the curve. */
		outline->points[outline->point_count].x = x;
		outline->points[outline->point_count].y = y;
		outline->points[outline->point_count].on_curve = 1U;
		outline->point_count++;
	}
}
