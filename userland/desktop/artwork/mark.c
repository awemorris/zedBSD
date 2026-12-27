/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The mark, as in zedbsd-boot-splash.png: a Baikamo flower (Ranunculus
 * nipponicus var. submersus, the water crowfoot of clear spring streams)
 * of frosted glass.  Five petals, each a fan with a notched tip, stand
 * round a yellow heart, the first one straight up; they turn a little as
 * they reach out, as the flower does in the current, and pale blue veins
 * run from the heart through the gaps between them.
 *
 * Each layer is a square of coverage (0..255) sampled sixteen times a
 * pixel; the programs tint them (kl_mark_colour).  The petals are white
 * glass: a sky blue shade gathers towards the heart and along the outline,
 * a soft band of light runs just inside the outline, and a sheen falls
 * over the upper part of the flower.
 *
 * The flower is measured in units of its reach (the tip of a petal is
 * about 1 from the middle), centred in the square.  A petal is described
 * in its own frame: how far along its axis from the middle and how far
 * across it, either side.
 */

#include "mark.h"

#include <math.h>

/* How many petals the flower has, and half a turn in radians. */
#define MARK_PETALS		5
#define MARK_HALF_TURN		3.14159265f

/* How much of the square's side one unit of the flower takes. */
#define MARK_SCALE		0.47f

/*
 * How far a point turns as it reaches out (radians): by the square of its
 * distance from the middle at first, the turn growing ever more slowly
 * until it stops at MARK_SWIRL_REACH (squared), so that the petals' round
 * ends keep their shape while their bases and the veins curve a little,
 * the same way round.
 */
#define MARK_SWIRL		0.80f
#define MARK_SWIRL_REACH	0.50f

/*
 * A petal's round end: a circle on its axis, its place along the axis and
 * its radius (its far side is the petal's tip, at 1).
 */
#define MARK_ROUND_ALONG	0.64f
#define MARK_ROUND_RADIUS	0.36f

/*
 * The notch in the tip: a circle on the axis just past the tip, cut out of
 * the petal; its place along the axis and its radius.
 */
#define MARK_NOTCH_ALONG	1.08f
#define MARK_NOTCH_RADIUS	0.18f

/*
 * How far from the notch's corners they are rounded: where the depths
 * under the round end and outside the notch differ by less than this,
 * the outline is eased from one to the other.
 */
#define MARK_NOTCH_EASE		0.08f

/*
 * The petal's base, a fan from near the middle out to the round end: where
 * it starts, how wide it is there either side of the axis, how fast it
 * widens, where it ends, and the cosine of its sides' slant (the distance
 * to a side is the width left times it).  Its sides are tangent to the
 * round end's circle and end where they touch it, so the petal's sides
 * run on without a corner.
 */
#define MARK_FAN_FROM		0.13f
#define MARK_FAN_WIDTH		0.07f
#define MARK_FAN_SLOPE		0.7415f
#define MARK_FAN_TO		0.4256f
#define MARK_FAN_COSINE		0.8033f

/* The heart's radius. */
#define MARK_HEART_RADIUS	0.25f

/* Where a vein starts and ends along its gap, and its half width at the start (it thins to nothing). */
#define MARK_VEIN_FROM		0.07f
#define MARK_VEIN_TO		0.66f
#define MARK_VEIN_WIDTH		0.019f

/* The smallest mark, in pixels a side, whose veins are drawn. */
#define MARK_VEIN_PIXELS	64U

/*
 * How far in from a petal's outline the depths are measured truly; deeper
 * than this only being inside matters.  It holds the outline's shade and
 * the rim's light.
 */
#define MARK_EDGE_BAND		0.14f

/*
 * How far in from the outline its shade reaches, at least: in a small
 * mark it reaches a pixel in (but no farther than the band), so that the
 * flower's outline still reads.
 */
#define MARK_OUTLINE_WIDTH	0.03f

/* How far along a petal its shade from the heart reaches. */
#define MARK_SHADE_REACH	0.85f

/* Where the light inside the outline is strongest, and how far either side of that it fades out. */
#define MARK_RIM_AT		0.045f
#define MARK_RIM_WIDTH		0.03f

/* Where the sheen starts at the top of the flower and how far down it fades out. */
#define MARK_SHEEN_TOP		-1.02f
#define MARK_SHEEN_DEPTH	1.15f

/* The square of the distance from the middle past which nothing of the flower lies. */
#define MARK_REACH_SQUARED	1.1f

/* How many samples a pixel has along each side. */
#define MARK_SAMPLES		4

/*
 * What the flower is drawn with, worked out once a raster: the axis of
 * each petal and of each gap between two petals, as unit vectors (x
 * right, y down), and how far in from the outline its shade reaches at
 * this size.
 */
struct mark_frame {
	float petal[MARK_PETALS][2];
	float gap[MARK_PETALS][2];
	float outline;
};

/*
 * A sample point measured once for every layer: whether it is within the
 * flower's reach (nothing else is set when it is not), its height and
 * the square of its distance from the middle, the point turned back by the
 * swirl, how far along the nearest petal and how deep in it that is, and
 * whether the point is in the heart.
 */
struct mark_point {
	int reached;
	float y;
	float squared;
	float turned_x;
	float turned_y;
	float along;
	float depth;
	int in_heart;
};

static void mark_frame_init(struct mark_frame *frame, float unit);
static void mark_unswirl(float x, float y, float *out_x, float *out_y);
static void mark_nearest(const float axes[MARK_PETALS][2], float x, float y, float *along, float *across);
static float mark_circle_depth(float dx, float dy, float radius);
static float mark_circle_clearance(float dx, float dy, float radius);
static float mark_petal_depth(float along, float across);
static float mark_vein(const struct mark_frame *frame, float x, float y);
static float mark_shade(const struct mark_frame *frame, float along, float depth);
static float mark_rim(float depth);
static void mark_measure(const struct mark_frame *frame, float x, float y, struct mark_point *point);
static float mark_weigh(const struct mark_frame *frame, unsigned layer, const struct mark_point *point);

/*
 * Renders one layer of the mark into a square of coverage pixels a side
 * (rows stride bytes apart).
 */
void
kl_mark_raster(
	unsigned layer,
	unsigned pixels,
	uint8_t *coverage,
	size_t stride)
{
	struct mark_frame frame;
	struct mark_point point;
	float unit;
	float middle;
	float x;
	float y;
	float sum;
	unsigned column;
	unsigned row;
	unsigned sx;
	unsigned sy;

	/* A small mark has no veins: they would only blur it. */
	if (layer == KL_MARK_VEIN && pixels < MARK_VEIN_PIXELS) {
		for (row = 0; row < pixels; row++) {
			for (column = 0; column < pixels; column++)
				coverage[(size_t)row * stride + column] = 0U;
		}
		return;
	}

	/* The flower's unit in pixels, the middle of the square and the frame at this size. */
	unit = (float)pixels * MARK_SCALE;
	middle = (float)pixels / 2.0f;
	mark_frame_init(&frame, unit);

	/* Each pixel: the layer's weight summed over its samples. */
	for (row = 0; row < pixels; row++) {
		for (column = 0; column < pixels; column++) {
			sum = 0.0f;
			for (sy = 0; sy < MARK_SAMPLES; sy++) {
				for (sx = 0; sx < MARK_SAMPLES; sx++) {
					x = ((float)column + ((float)sx + 0.5f) / MARK_SAMPLES - middle) / unit;
					y = ((float)row + ((float)sy + 0.5f) / MARK_SAMPLES - middle) / unit;
					mark_measure(&frame, x, y, &point);
					sum += mark_weigh(&frame, layer, &point);
				}
			}

			/* The pixel's coverage. */
			coverage[(size_t)row * stride + column] = (uint8_t)(sum * 255.0f / (MARK_SAMPLES * MARK_SAMPLES) + 0.5f);
		}
	}
}

/*
 * Renders every layer of the mark at a size, one square of coverage each
 * (rows stride bytes apart), exactly as kl_mark_raster renders them one at
 * a time.  The layers share the measuring of each sample, which is nearly
 * all of the work.
 */
void
kl_mark_raster_layers(
	unsigned pixels,
	uint8_t *const coverage[KL_MARK_LAYERS],
	size_t stride)
{
	struct mark_frame frame;
	struct mark_point point;
	float sums[KL_MARK_LAYERS];
	float unit;
	float middle;
	float x;
	float y;
	unsigned column;
	unsigned layer;
	unsigned row;
	unsigned sx;
	unsigned sy;

	/* The flower's unit in pixels, the middle of the square and the frame at this size. */
	unit = (float)pixels * MARK_SCALE;
	middle = (float)pixels / 2.0f;
	mark_frame_init(&frame, unit);

	/* Each pixel: every layer's weight summed over its samples. */
	for (row = 0; row < pixels; row++) {
		for (column = 0; column < pixels; column++) {
			/* Nothing summed yet. */
			for (layer = 0; layer < KL_MARK_LAYERS; layer++)
				sums[layer] = 0.0f;

			/* Every sample, measured once for all of them. */
			for (sy = 0; sy < MARK_SAMPLES; sy++) {
				for (sx = 0; sx < MARK_SAMPLES; sx++) {
					x = ((float)column + ((float)sx + 0.5f) / MARK_SAMPLES - middle) / unit;
					y = ((float)row + ((float)sy + 0.5f) / MARK_SAMPLES - middle) / unit;
					mark_measure(&frame, x, y, &point);
					if (!point.reached)
						continue;

					/* The sample's weight in each layer; a small mark has no veins. */
					for (layer = 0; layer < KL_MARK_LAYERS; layer++) {
						if (layer == KL_MARK_VEIN && pixels < MARK_VEIN_PIXELS)
							continue;
						sums[layer] += mark_weigh(&frame, layer, &point);
					}
				}
			}

			/* The pixel's coverage in each layer. */
			for (layer = 0; layer < KL_MARK_LAYERS; layer++)
				coverage[layer][(size_t)row * stride + column] = (uint8_t)(sums[layer] * 255.0f / (MARK_SAMPLES * MARK_SAMPLES) + 0.5f);
		}
	}
}

/* Works out the axes of the petals and of the gaps between them, and the outline's width at a unit in pixels. */
static void
mark_frame_init(
	struct mark_frame *frame,
	float unit)
{
	float angle;
	unsigned petal;

	/* The first petal points straight up; the others follow round, a fifth of a turn apart, each gap half way. */
	for (petal = 0; petal < MARK_PETALS; petal++) {
		angle = 2.0f * MARK_HALF_TURN * (float)petal / MARK_PETALS;
		frame->petal[petal][0] = sinf(angle);
		frame->petal[petal][1] = -cosf(angle);
		angle += MARK_HALF_TURN / MARK_PETALS;
		frame->gap[petal][0] = sinf(angle);
		frame->gap[petal][1] = -cosf(angle);
	}

	/* The outline's shade: its width, or a pixel where that is wider, within the band. */
	frame->outline = MARK_OUTLINE_WIDTH;
	if (1.0f / unit > frame->outline)
		frame->outline = 1.0f / unit;
	if (frame->outline > MARK_EDGE_BAND)
		frame->outline = MARK_EDGE_BAND;
}

/*
 * Turns a point back by the swirl at its distance, so that the straight
 * petals and veins measured from it come out curved.  The turn is small
 * (at most a fifth of a radian), so a few terms of the series give its
 * sine and cosine; the C library's are slow for the mark's many samples.
 */
static void
mark_unswirl(
	float x,
	float y,
	float *out_x,
	float *out_y)
{
	float reach;
	float turn;
	float square;
	float sine;
	float cosine;

	/* The turn at the point's distance, which stops growing at the swirl's reach. */
	reach = x * x + y * y;
	if (reach > MARK_SWIRL_REACH)
		reach = MARK_SWIRL_REACH;
	turn = MARK_SWIRL * (reach - reach * reach / (2.0f * MARK_SWIRL_REACH));

	/* Its sine and cosine. */
	square = turn * turn;
	sine = turn - turn * square / 6.0f;
	cosine = 1.0f - square / 2.0f + square * square / 24.0f;

	/* The point turned back. */
	*out_x = x * cosine + y * sine;
	*out_y = y * cosine - x * sine;
}

/*
 * Measures a point in the frame of the nearest of five axes (a petal's or
 * a gap's): how far along it and how far across it, either side.
 */
static void
mark_nearest(
	const float axes[MARK_PETALS][2],
	float x,
	float y,
	float *along,
	float *across)
{
	float best;
	float projection;
	unsigned nearest;
	unsigned axis;

	/* Finds the axis the point lies furthest along, which is the nearest one. */
	nearest = 0;
	best = x * axes[0][0] + y * axes[0][1];
	for (axis = 1; axis < MARK_PETALS; axis++) {
		projection = x * axes[axis][0] + y * axes[axis][1];
		if (projection > best) {
			best = projection;
			nearest = axis;
		}
	}

	/* The point in that axis's frame; across is the same either side. */
	*along = best;
	*across = fabsf(x * axes[nearest][1] - y * axes[nearest][0]);
}

/*
 * Reports how far a point at an offset from a circle's centre is inside
 * the circle, negative outside, as far as the layers need it.
 *
 * The layers read a depth only for its sign and, within MARK_EDGE_BAND of
 * the edge, for the outline's shade and the rim's light.  Outside the
 * circle the depth reported is -1, and deeper in than the band it is the
 * radius (at least the true depth); only a point in the band takes the
 * square root, which is slow in the C library for the mark's many samples.
 */
static float
mark_circle_depth(
	float dx,
	float dy,
	float radius)
{
	float squared;
	float inner;
	float distance;

	/* Outside the circle only the sign matters. */
	squared = dx * dx + dy * dy;
	if (squared >= radius * radius)
		return -1.0f;

	/* Deeper than the band only that matters. */
	inner = radius - MARK_EDGE_BAND;
	if (inner > 0.0f && squared < inner * inner)
		return radius;

	/* In the band, the true depth. */
	distance = sqrtf(squared);

	/* Reports the depth under the edge. */
	return radius - distance;
}

/*
 * Reports how far a point at an offset from a circle's centre is outside
 * the circle, negative inside, as far as the layers need it: farther out
 * than MARK_EDGE_BAND it is the band (at most the true distance), so that
 * only a point near the circle takes the square root.
 */
static float
mark_circle_clearance(
	float dx,
	float dy,
	float radius)
{
	float squared;
	float outer;
	float distance;

	/* Inside the circle only the sign matters. */
	squared = dx * dx + dy * dy;
	if (squared <= radius * radius)
		return -1.0f;

	/* Farther out than the band only that matters. */
	outer = radius + MARK_EDGE_BAND;
	if (squared > outer * outer)
		return MARK_EDGE_BAND;

	/* In the band, the true distance. */
	distance = sqrtf(squared);

	/* Reports the distance out from the edge. */
	return distance - radius;
}

/*
 * Reports how far a point in a petal's frame is inside the petal, negative
 * outside: the deeper it is in the round end or the fan, but no deeper
 * than it is outside the notch, which is the depth under the petal's
 * outline.
 */
static float
mark_petal_depth(
	float along,
	float across)
{
	float depth;
	float part;
	float width;
	float ease;

	/* The round end. */
	depth = mark_circle_depth(along - MARK_ROUND_ALONG, across, MARK_ROUND_RADIUS);

	/* The fan, between its start and the round end: the nearer of its side and its start. */
	if (along >= MARK_FAN_FROM && along <= MARK_FAN_TO) {
		width = MARK_FAN_WIDTH + (along - MARK_FAN_FROM) * MARK_FAN_SLOPE;
		part = (width - across) * MARK_FAN_COSINE;
		if (along - MARK_FAN_FROM < part)
			part = along - MARK_FAN_FROM;
		if (part > depth)
			depth = part;
	}

	/*
	 * The notch cut out of the tip: the lesser of the two depths, eased
	 * where they are close, so that the notch's corners are round.
	 */
	part = mark_circle_clearance(along - MARK_NOTCH_ALONG, across, MARK_NOTCH_RADIUS);
	ease = MARK_NOTCH_EASE - fabsf(depth - part);
	if (part < depth)
		depth = part;

	/* Where the two are close the corner is eased round. */
	if (ease > 0.0f)
		depth -= ease * ease / (4.0f * MARK_NOTCH_EASE);

	/* Reports the depth under the outline. */
	return depth;
}

/*
 * Reports how much of a vein covers a point, turned back by the swirl:
 * full within the vein's width of the nearest gap's axis, which thins to
 * nothing towards the vein's outer end.
 */
static float
mark_vein(
	const struct mark_frame *frame,
	float x,
	float y)
{
	float along;
	float across;
	float share;
	float width;

	/* The point in the frame of the nearest gap. */
	mark_nearest(frame->gap, x, y, &along, &across);

	/* Before the vein starts or past its end there is none. */
	if (along < MARK_VEIN_FROM || along > MARK_VEIN_TO)
		return 0.0f;

	/* The width at this point: even at first, thinning fast near the end. */
	share = (along - MARK_VEIN_FROM) / (MARK_VEIN_TO - MARK_VEIN_FROM);
	width = MARK_VEIN_WIDTH * (1.0f - share * share * share);

	/* Within the width the vein covers the point. */
	if (across < width)
		return 1.0f;

	/* Outside it the point is clear. */
	return 0.0f;
}

/*
 * Reports the petals' shade at a point, from how far along its petal and
 * how deep in it the point is: gathering towards the heart, and dark along
 * the outline so that the flower reads on a light ground.
 */
static float
mark_shade(
	const struct mark_frame *frame,
	float along,
	float depth)
{
	float weight;
	float outline;

	/* Outside the petals there is none. */
	if (depth < 0.0f)
		return 0.0f;

	/* Towards the heart, deepening the nearer it is. */
	weight = 1.0f - along / MARK_SHADE_REACH;
	if (weight < 0.0f)
		weight = 0.0f;
	weight = weight * weight;

	/* Along the outline, strongest at the edge. */
	outline = 0.0f;
	if (depth < frame->outline)
		outline = 1.0f - depth / frame->outline;

	/* The outline's shade where it is the stronger. */
	if (outline > weight)
		weight = outline;

	/* Reports the shade. */
	return weight;
}

/*
 * Reports how strong the light inside a petal's outline is at a depth: a
 * soft band a little inside the outline, so that the outline's shade
 * still shows at the very edge.
 */
static float
mark_rim(
	float depth)
{
	float distance;
	float fade;

	/* Outside the petal there is none. */
	if (depth < 0.0f)
		return 0.0f;

	/* How far the depth is from where the light is strongest. */
	distance = depth - MARK_RIM_AT;
	if (distance < 0.0f)
		distance = -distance;

	/* Past the band's width there is none. */
	if (distance > MARK_RIM_WIDTH)
		return 0.0f;

	/* The light falls off softly either side. */
	fade = 1.0f - distance / MARK_RIM_WIDTH;

	/* Reports the strength. */
	return fade * fade;
}

/* Measures a sample point for the layers: where it is in the nearest petal and in the heart. */
static void
mark_measure(
	const struct mark_frame *frame,
	float x,
	float y,
	struct mark_point *point)
{
	float across;

	/* Beyond the flower's reach nothing is drawn. */
	point->reached = 0;
	point->squared = x * x + y * y;
	if (point->squared > MARK_REACH_SQUARED)
		return;

	/* The point is within reach. */
	point->reached = 1;
	point->y = y;

	/* The point turned back by the swirl, and how deep it is in the nearest petal. */
	mark_unswirl(x, y, &point->turned_x, &point->turned_y);
	mark_nearest(frame->petal, point->turned_x, point->turned_y, &point->along, &across);
	point->depth = mark_petal_depth(point->along, across);

	/* Whether the point is in the heart. */
	point->in_heart = 0;
	if (point->squared < MARK_HEART_RADIUS * MARK_HEART_RADIUS)
		point->in_heart = 1;
}

/* Reports how much a layer weighs at a measured sample point (0 outside its shape). */
static float
mark_weigh(
	const struct mark_frame *frame,
	unsigned layer,
	const struct mark_point *point)
{
	float weight;

	/* Beyond the flower's reach nothing is drawn. */
	if (!point->reached)
		return 0.0f;

	/* Weighs the point by the layer it is sampled for. */
	switch (layer) {
	case KL_MARK_PETAL:
		/* The petals are even. */
		if (point->depth < 0.0f)
			return 0.0f;
		return 1.0f;
	case KL_MARK_PETAL_SHADE:
		/* The shade towards the heart and along the outline. */
		weight = mark_shade(frame, point->along, point->depth);
		return weight;
	case KL_MARK_HEART:
		/* The heart is even. */
		if (!point->in_heart)
			return 0.0f;
		return 1.0f;
	case KL_MARK_HEART_SHADE:
		/* The heart's shade is faint in the middle and warm at its edge. */
		if (!point->in_heart)
			return 0.0f;
		return 0.1f + 0.9f * point->squared / (MARK_HEART_RADIUS * MARK_HEART_RADIUS);
	case KL_MARK_VEIN:
		/* The veins through the gaps, from inside the heart. */
		weight = mark_vein(frame, point->turned_x, point->turned_y);
		return weight;
	case KL_MARK_RIM:
		/* The light just inside the petals' outline, not over the heart. */
		if (point->in_heart)
			return 0.0f;
		weight = mark_rim(point->depth);
		return weight;
	case KL_MARK_SHEEN:
		/* The light over the upper part of the flower, fading downwards. */
		if (point->depth < 0.0f && !point->in_heart)
			return 0.0f;
		weight = 1.0f - (point->y - MARK_SHEEN_TOP) / MARK_SHEEN_DEPTH;
		if (weight < 0.0f)
			return 0.0f;
		return weight * weight;
	default:
		break;
	}

	/* A layer the mark does not have weighs nothing. */
	return 0.0f;
}
