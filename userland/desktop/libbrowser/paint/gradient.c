/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Draws a linear, radial or conic gradient (https://drafts.csswg.org/css-images-3/ and
 * css-images-4) into a bitmap the size of its tile: each pixel takes the color at its
 * centre's place along the gradient (the line, the distance from the center, or the
 * angle around it), mixed between the two stops around it with premultiplied alpha.
 *
 * A large tile is not drawn: its colors are sampled into a ramp (struct img_ramp) with
 * the geometry that gives each pixel its place in it, and the renderers color only the
 * pixels they draw (paint_gradient_ramp_render).
 *
 * A cross-fade of two gradients is drawn as the two bitmaps of its size mixed pixel by
 * pixel, each at its share; it is never a ramp.
 */

#include "paint/paint.h"
#include "base/stats.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The ratio of the half turn's radians to degrees. */
#define GRADIENT_RADIANS_PER_DEGREE 0.017453292519943295f

/* The ratio of degrees to the half turn's radians. */
#define GRADIENT_DEGREES_PER_RADIAN 57.29577951308232f

/* A radial ending shape with a radius under this many pixels has no size. */
#define GRADIENT_RADIUS_MIN 0.001f

/* The farthest a stop's place is held at either way, in lengths of the gradient line. */
#define GRADIENT_PLACE_MAX 1.0e30f

/* The intervals of one row of a ramp: its last texel is the next row's first. */
#define GRADIENT_RAMP_ROW (IMG_RAMP_WIDTH - 1)

/* A ramp whose stops span fewer pixels than this is a step at their one place: nothing between them can be seen. */
#define GRADIENT_RAMP_SPAN_MIN (1.0f / 256.0f)

/* The farthest a ramp's geometry is held at either way, so that the renderers' products stay numbers. */
#define GRADIENT_RAMP_REACH 1.0e9f

/* The radians in a turn, for a conic ramp's length around its center. */
#define GRADIENT_RADIANS_PER_TURN 6.283185307179586f

static int gradient_render_fade(struct wb_arena *arena, const struct css_gradient *gradient, int width, int height, struct img_bitmap *bitmap);
static uint32_t gradient_mix(uint32_t from, uint32_t to, float share);
static uint64_t gradient_serial(const uint32_t *pixels, int width, int height);
static void gradient_fill_linear(const struct css_gradient *gradient, const uint32_t *ramp, int width, int height, struct img_bitmap *bitmap);
static void gradient_fill_radial(const struct css_gradient *gradient, const uint32_t *ramp, int width, int height, struct img_bitmap *bitmap);
static void gradient_fill_conic(const struct css_gradient *gradient, const uint32_t *ramp, int width, int height, struct img_bitmap *bitmap);
static void gradient_center(const struct css_gradient *gradient, int width, int height, float *center_x, float *center_y);
static void gradient_radial_radii(const struct css_gradient *gradient, int width, int height, float center_x, float center_y, float *radius_x, float *radius_y);
static void gradient_positions(const struct css_gradient *gradient, float line, float *at);
static uint32_t gradient_ramp_color(const uint32_t *ramp, float share);
static uint32_t gradient_color(const struct css_gradient *gradient, const uint32_t *ramp, const float *at, float t);
static void gradient_line(const struct css_gradient *gradient, int width, int height, float *direction_x, float *direction_y, float *line);
static int gradient_radii_sized(float radius_x, float radius_y);
static int gradient_ramp_geometry(const struct css_gradient *gradient, int width, int height, struct img_ramp *place, float *at, float *unit, float *offset);
static float gradient_ramp_held(float value);
static uint64_t gradient_ramp_serial(uint64_t serial, const struct img_ramp *place);

/*
 * Fills a bitmap of width by height pixels (its pixels in the arena) with the gradient.
 */
int
paint_gradient_render(
	struct wb_arena *arena,
	const struct css_gradient *gradient,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	struct css_gradient plain;
	const uint32_t *ramp;
	size_t count;
	int error;

	/* A cross-fade is its two gradients drawn and mixed. */
	if (gradient->kind == CSS_GRADIENT_CROSS_FADE) {
		error = gradient_render_fade(arena, gradient, width, height, bitmap);
		return error;
	}

	/* Only the three kinds are drawn here; the transition hints are not honored: the color stops alone. */
	if (gradient->kind != CSS_GRADIENT_LINEAR && gradient->kind != CSS_GRADIENT_RADIAL && gradient->kind != CSS_GRADIENT_CONIC)
		return EINVAL;
	css_gradient_color_stops(gradient, &plain);
	gradient = &plain;
	if (gradient->count == 0)
		return EINVAL;

	/* The pixels. */
	if (width <= 0 || height <= 0)
		return EINVAL;
	count = (size_t)width * (size_t)height;
	if (count > IMG_PIXELS_MAX)
		return EINVAL;
	bitmap->pixels = wb_arena_alloc(arena, count * sizeof(uint32_t));
	if (bitmap->pixels == NULL)
		return ENOMEM;
	bitmap->width = width;
	bitmap->height = height;

	/* The colors between the stops when they are mixed in a space other than sRGB. */
	error = css_gradient_ramp(gradient, arena, &ramp);
	if (error != 0)
		return error;

	/* Each kind finds a pixel's place along its gradient its own way. */
	if (gradient->kind == CSS_GRADIENT_LINEAR)
		gradient_fill_linear(gradient, ramp, width, height, bitmap);
	else if (gradient->kind == CSS_GRADIENT_RADIAL)
		gradient_fill_radial(gradient, ramp, width, height, bitmap);
	else
		gradient_fill_conic(gradient, ramp, width, height, bitmap);

	/* The serial is made of the picture itself: the same gradient painted again is the same picture to whoever keeps it. */
	bitmap->serial = gradient_serial(bitmap->pixels, width, height);

	/* The pixels drawn are counted. */
	wb_stats_add(WB_STAT_PAINT_GRADIENT_PIXELS, (int64_t)count);

	/* Succeeded: the bitmap is drawn. */
	return 0;
}

/*
 * Fills a bitmap with the color ramp of a gradient painted on a tile of width by height pixels, and the geometry
 * that reads it (bitmap->ramp): IMG_RAMP_WIDTH texels by as many rows (up to IMG_RAMP_ROWS_MAX) as give each pixel
 * between the first and the last stop a texel, its pixels in the arena.  Every field of the bitmap but its size,
 * pixels, serial and ramp is left as it is (the caller zeroes it).  Returns 0, EINVAL for a gradient or a size that
 * is not painted so, or ENOMEM.
 */
int
paint_gradient_ramp_render(
	struct wb_arena *arena,
	const struct css_gradient *gradient,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	struct css_gradient plain;
	struct css_gradient single;
	struct img_ramp *place;
	const uint32_t *mixed;
	float at[CSS_GRADIENT_STOPS];
	float unit;
	float offset;
	float from;
	float to;
	float range;
	float span;
	float t;
	uint32_t color;
	size_t count;
	int intervals;
	int sized;
	int step;
	int rows;
	int row;
	int index;
	int x;
	int error;

	/* Only the three kinds are ramps; the transition hints are not honored: the color stops alone. */
	if (gradient->kind != CSS_GRADIENT_LINEAR && gradient->kind != CSS_GRADIENT_RADIAL && gradient->kind != CSS_GRADIENT_CONIC)
		return EINVAL;
	css_gradient_color_stops(gradient, &plain);
	gradient = &plain;
	if (gradient->count == 0)
		return EINVAL;
	if (width <= 0 || height <= 0)
		return EINVAL;

	/* The colors between the stops when they are mixed in a space other than sRGB. */
	error = css_gradient_ramp(gradient, arena, &mixed);
	if (error != 0)
		return error;

	/* How a pixel's place becomes a t, where the stops are, and what a unit of t is in pixels. */
	place = &bitmap->ramp;
	sized = gradient_ramp_geometry(gradient, width, height, place, at, &unit, &offset);

	/* A radial gradient without a size is its last color everywhere: one row of it, read at any place. */
	from = 0.0f;
	to = 1.0f;
	step = 0;
	rows = 1;
	place->repeating = 0;
	place->factor = 0.0f;
	place->bias = 1.0f;
	if (sized) {
		from = at[0];
		to = at[gradient->count - 1U];
		range = to - from;
		span = range * unit;
		place->repeating = gradient->repeating != 0;

		/*
		 * Stops at one place are a step a pixel wide at it, the first color before and the last after (a
		 * repeating one is no other); else there are rows enough for a texel to each pixel of the span.
		 */
		if (!(span >= GRADIENT_RAMP_SPAN_MIN)) {
			step = 1;
			from -= 0.5f / unit;
			range = 1.0f / unit;
			place->repeating = 0;
		} else if (span >= (float)(GRADIENT_RAMP_ROW * IMG_RAMP_ROWS_MAX)) {
			rows = IMG_RAMP_ROWS_MAX;
		} else {
			rows = (int)ceilf(span / (float)GRADIENT_RAMP_ROW);
			if (rows < 1)
				rows = 1;
		}
		place->factor = 1.0f / range;
		place->bias = fminf(fmaxf((offset - from) * place->factor, -GRADIENT_PLACE_MAX), GRADIENT_PLACE_MAX);
	}
	place->rows = rows;

	/* The pixels. */
	count = (size_t)IMG_RAMP_WIDTH * (size_t)rows;
	bitmap->pixels = wb_arena_alloc(arena, count * sizeof(uint32_t));
	if (bitmap->pixels == NULL)
		return ENOMEM;
	bitmap->width = IMG_RAMP_WIDTH;
	bitmap->height = rows;

	/* A color of the span does not fold over, a repeating gradient's neither: the renderer folds the place. */
	single = *gradient;
	single.repeating = 0;
	intervals = rows * GRADIENT_RAMP_ROW;
	for (row = 0; row < rows; row++) {
		for (x = 0; x < IMG_RAMP_WIDTH; x++) {
			index = row * GRADIENT_RAMP_ROW + x;
			if (!sized) {
				color = gradient->stops[gradient->count - 1U].color;
			} else if (step) {
				color = gradient->stops[0].color;
				if (index > intervals / 2)
					color = gradient->stops[gradient->count - 1U].color;
			} else {
				t = to;
				if (index != intervals)
					t = from + (to - from) * (float)index / (float)intervals;
				color = gradient_color(&single, mixed, at, t);
			}
			bitmap->pixels[(size_t)row * IMG_RAMP_WIDTH + (size_t)x] = color;
		}
	}

	/* The serial names the ramp's colors and the geometry that reads them. */
	bitmap->serial = gradient_ramp_serial(gradient_serial(bitmap->pixels, IMG_RAMP_WIDTH, rows), place);

	/* The pixels drawn are counted. */
	wb_stats_add(WB_STAT_PAINT_GRADIENT_PIXELS, (int64_t)count);

	/* Succeeded: the ramp is made. */
	return 0;
}

/*
 * Fills a bitmap of width by height pixels with a cross-fade: its two gradients, their lengths scaled as the
 * cross-fade's are, drawn at that size and mixed.
 */
static int
gradient_render_fade(
	struct wb_arena *arena,
	const struct css_gradient *gradient,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	struct css_gradient part;
	struct img_bitmap other;
	float factor;
	size_t count;
	size_t index;
	int error;

	/* The scale the cross-fade was given for a smaller bitmap, which its two gradients take. */
	factor = 1.0f;
	if (gradient->scale > 0.0f)
		factor = gradient->scale;

	/* The first one, into the bitmap. */
	paint_gradient_scale(gradient->fade_from, factor, &part);
	error = paint_gradient_render(arena, &part, width, height, bitmap);
	if (error != 0)
		return error;

	/* The second one, into one of its own. */
	memset(&other, 0, sizeof(other));
	paint_gradient_scale(gradient->fade_to, factor, &part);
	error = paint_gradient_render(arena, &part, width, height, &other);
	if (error != 0)
		return error;

	/* Each pixel of the two, mixed by the second's share. */
	count = (size_t)width * (size_t)height;
	for (index = 0; index < count; index++)
		bitmap->pixels[index] = gradient_mix(bitmap->pixels[index], other.pixels[index], gradient->fade_share);

	/* The serial is the mixed picture's. */
	bitmap->serial = gradient_serial(bitmap->pixels, width, height);

	/* Succeeded: the bitmap is drawn. */
	return 0;
}

/*
 * Mixes two pixels (0xAARRGGBB, not premultiplied), the second at share and the first at the rest, their colors
 * weighed by their alphas.
 */
static uint32_t
gradient_mix(
	uint32_t from,
	uint32_t to,
	float share)
{
	float from_alpha;
	float to_alpha;
	float alpha;
	float channel;
	uint32_t mixed;
	unsigned shift;

	/* The alphas at their shares; nothing is left of two clear ones. */
	from_alpha = (float)(from >> 24) * (1.0f - share);
	to_alpha = (float)(to >> 24) * share;
	alpha = from_alpha + to_alpha;
	if (!(alpha > 0.0f))
		return 0;

	/* Each color channel weighed by the alphas, then the alpha itself, all rounded. */
	mixed = (uint32_t)(alpha + 0.5f) << 24;
	for (shift = 0; shift <= 16U; shift += 8U) {
		channel = (float)((from >> shift) & 0xffU) * from_alpha + (float)((to >> shift) & 0xffU) * to_alpha;
		mixed |= (uint32_t)(channel / alpha + 0.5f) << shift;
	}

	/* Succeeded: the mixed pixel. */
	return mixed;
}

/*
 * Gives a ramp's geometry from a gradient on a tile of width by height pixels: its kind, origin, scale and turn (the
 * rest is cleared), where the stops are (at), how many pixels a unit of t is (unit), and what is added to t before
 * its place along the stops is taken (offset).  Returns 0 for a radial gradient whose ending shape has no size (the
 * stops' places are then not found).
 */
static int
gradient_ramp_geometry(
	const struct css_gradient *gradient,
	int width,
	int height,
	struct img_ramp *place,
	float *at,
	float *unit,
	float *offset)
{
	float direction_x;
	float direction_y;
	float line;
	float center_x;
	float center_y;
	float radius_x;
	float radius_y;
	float far_x;
	float far_y;
	float angle;
	int sized;

	/* Nothing but what the kind sets. */
	memset(place, 0, sizeof(*place));
	*offset = 0.0f;
	*unit = 1.0f;

	if (gradient->kind == CSS_GRADIENT_LINEAR) {
		/* A linear gradient: the distance along the line from the box's middle, half the line added. */
		gradient_line(gradient, width, height, &direction_x, &direction_y, &line);
		gradient_positions(gradient, line, at);
		place->kind = IMG_RAMP_LINEAR;
		place->origin[0] = 0.5f;
		place->origin[1] = 0.5f;
		place->scale[0] = direction_x * (float)width / line;
		place->scale[1] = direction_y * (float)height / line;
		*offset = 0.5f;
		*unit = line;
	} else if (gradient->kind == CSS_GRADIENT_RADIAL) {
		/* A radial one: the distance from the center, in the ending shape's radii. */
		gradient_center(gradient, width, height, &center_x, &center_y);
		gradient_radial_radii(gradient, width, height, center_x, center_y, &radius_x, &radius_y);
		sized = gradient_radii_sized(radius_x, radius_y);
		place->kind = IMG_RAMP_RADIAL;
		if (!sized)
			return 0;
		gradient_positions(gradient, radius_x, at);
		place->origin[0] = gradient_ramp_held(center_x / (float)width);
		place->origin[1] = gradient_ramp_held(center_y / (float)height);
		place->scale[0] = gradient_ramp_held((float)width / radius_x);
		place->scale[1] = gradient_ramp_held((float)height / radius_y);
		*unit = fmaxf(radius_x, radius_y);
	} else {
		/* A conic one: the turns around the center, clockwise from the top. */
		gradient_center(gradient, width, height, &center_x, &center_y);
		gradient_positions(gradient, 1.0f, at);
		place->kind = IMG_RAMP_CONIC;
		place->origin[0] = gradient_ramp_held(center_x / (float)width);
		place->origin[1] = gradient_ramp_held(center_y / (float)height);
		place->scale[0] = (float)width;
		place->scale[1] = (float)height;
		angle = fmodf(gradient->angle, 360.0f);
		if (isfinite(angle))
			place->turn = angle / 360.0f;

		/* A turn is longest at the farthest corner. */
		far_x = fmaxf(fabsf(center_x), fabsf((float)width - center_x));
		far_y = fmaxf(fabsf(center_y), fabsf((float)height - center_y));
		*unit = GRADIENT_RADIANS_PER_TURN * sqrtf(far_x * far_x + far_y * far_y);
	}

	/* The length of a unit, held to a number of pixels (a span of more takes the most rows in any case). */
	if (!(*unit >= 1.0f))
		*unit = 1.0f;
	if (!(*unit <= GRADIENT_RAMP_REACH))
		*unit = GRADIENT_RAMP_REACH;

	/* Succeeded: the geometry is found. */
	return 1;
}

/* Holds a value of a ramp's geometry within GRADIENT_RAMP_REACH either way (not a number: the near end). */
static float
gradient_ramp_held(
	float value)
{
	return fminf(fmaxf(value, -GRADIENT_RAMP_REACH), GRADIENT_RAMP_REACH);
}

/* Mixes a ramp's geometry into the serial of its colors: the same colors read another way are another picture. */
static uint64_t
gradient_ramp_serial(
	uint64_t serial,
	const struct img_ramp *place)
{
	float values[9];
	uint32_t word;
	size_t index;

	/* The geometry's words. */
	values[0] = (float)place->kind;
	values[1] = (float)place->repeating;
	values[2] = place->origin[0];
	values[3] = place->origin[1];
	values[4] = place->scale[0];
	values[5] = place->scale[1];
	values[6] = place->factor;
	values[7] = place->bias;
	values[8] = place->turn;
	for (index = 0; index < sizeof(values) / sizeof(values[0]); index++) {
		memcpy(&word, &values[index], sizeof(word));
		serial ^= word;
		serial *= 0x100000001b3ULL;
	}

	/* Succeeded: the serial, with its highest bit as the colors' serial has. */
	return serial | 1ULL << 63;
}

/*
 * Names a gradient's bitmap by its size and pixels (64-bit FNV-1a over them as words): the highest bit is set, which
 * the serials counted for other bitmaps never reach.
 */
static uint64_t
gradient_serial(
	const uint32_t *pixels,
	int width,
	int height)
{
	uint64_t hash;
	size_t count;
	size_t index;

	/* The size first, so that the same pixels in another shape are another picture. */
	hash = 0xcbf29ce484222325ULL;
	hash ^= (uint64_t)(uint32_t)width << 32 | (uint64_t)(uint32_t)height;
	hash *= 0x100000001b3ULL;

	/* Each pixel. */
	count = (size_t)width * (size_t)height;
	for (index = 0; index < count; index++) {
		hash ^= pixels[index];
		hash *= 0x100000001b3ULL;
	}

	/* Succeeded: the serial. */
	return hash | 1ULL << 63;
}

/*
 * Tells the one axis a gradient's color changes along: a linear one to a side, or at a whole number of
 * quarter turns (its line runs along the axis, so every pixel across it takes the same color), or 0.
 */
int
paint_gradient_axis(
	const struct css_gradient *gradient)
{
	float turn;
	int from_axis;
	int to_axis;

	/* A cross-fade keeps its color across a line when both of its gradients do, across the same one. */
	if (gradient->kind == CSS_GRADIENT_CROSS_FADE) {
		from_axis = paint_gradient_axis(gradient->fade_from);
		to_axis = paint_gradient_axis(gradient->fade_to);
		if (from_axis != to_axis)
			return 0;
		return from_axis;
	}

	/* Only a linear gradient keeps its color across its line. */
	if (gradient->kind != CSS_GRADIENT_LINEAR)
		return 0;

	/* To a side: along the axis of that side; to a corner, along both. */
	if (gradient->corner != 0) {
		if ((gradient->corner & (CSS_GRADIENT_TOP | CSS_GRADIENT_BOTTOM)) == 0)
			return PAINT_GRADIENT_ALONG_X;
		if ((gradient->corner & (CSS_GRADIENT_LEFT | CSS_GRADIENT_RIGHT)) == 0)
			return PAINT_GRADIENT_ALONG_Y;
		return 0;
	}

	/* At an angle: up or down along the vertical axis, right or left along the horizontal one. */
	turn = fmodf(gradient->angle, 180.0f);
	if (turn == 0.0f)
		return PAINT_GRADIENT_ALONG_Y;
	if (turn == 90.0f || turn == -90.0f)
		return PAINT_GRADIENT_ALONG_X;
	return 0;
}

/*
 * Copies a gradient with its lengths in pixels scaled by a factor, for a
 * bitmap smaller than the area it covers by that factor.  A cross-fade's two
 * gradients are scaled when it is drawn.
 */
void
paint_gradient_scale(
	const struct css_gradient *gradient,
	float factor,
	struct css_gradient *scaled)
{
	unsigned index;

	/* The stops (and hints) given in pixels, the radii and the center's pixels; the computed lengths are scaled when read. */
	*scaled = *gradient;
	scaled->scale = factor;
	if (gradient->scale > 0.0f)
		scaled->scale = gradient->scale * factor;
	for (index = 0; index < scaled->count && index < CSS_GRADIENT_STOPS; index++) {
		if (scaled->stops[index].unit == CSS_GRADIENT_AT_PX)
			scaled->stops[index].position *= factor;
	}
	for (index = 0; index < 2U; index++) {
		scaled->radius[index].pixels *= factor;
		scaled->at[index].pixels *= factor;
	}
}

/* Fills the bitmap with a linear gradient: a pixel's place is its distance along the gradient line. */
static void
gradient_fill_linear(
	const struct css_gradient *gradient,
	const uint32_t *ramp,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	float at[CSS_GRADIENT_STOPS];
	float direction_x;
	float direction_y;
	float line;
	float t;
	int x;
	int y;

	/* The line, and the stops along it. */
	gradient_line(gradient, width, height, &direction_x, &direction_y, &line);
	gradient_positions(gradient, line, at);

	/* Each pixel's centre. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			t = (((float)x + 0.5f - (float)width / 2.0f) * direction_x + ((float)y + 0.5f - (float)height / 2.0f) * direction_y) / line + 0.5f;
			bitmap->pixels[(size_t)y * (size_t)width + (size_t)x] = gradient_color(gradient, ramp, at, t);
		}
	}
}

/* Gives the direction of a linear gradient's line on a box of width by height pixels, and the line's length. */
static void
gradient_line(
	const struct css_gradient *gradient,
	int width,
	int height,
	float *direction_x,
	float *direction_y,
	float *line)
{
	float norm;
	float radians;

	/* The direction of the gradient line, pointing where the color goes to 100%. */
	if (gradient->corner == 0) {
		radians = gradient->angle * GRADIENT_RADIANS_PER_DEGREE;
		*direction_x = sinf(radians);
		*direction_y = -cosf(radians);
	} else if ((gradient->corner & (CSS_GRADIENT_TOP | CSS_GRADIENT_BOTTOM)) == 0) {
		*direction_x = (gradient->corner & CSS_GRADIENT_RIGHT) != 0 ? 1.0f : -1.0f;
		*direction_y = 0.0f;
	} else if ((gradient->corner & (CSS_GRADIENT_LEFT | CSS_GRADIENT_RIGHT)) == 0) {
		*direction_x = 0.0f;
		*direction_y = (gradient->corner & CSS_GRADIENT_BOTTOM) != 0 ? 1.0f : -1.0f;
	} else if (gradient->legacy) {
		/* A -webkit- one's corner: the line runs from the corner across the box to it. */
		norm = sqrtf((float)width * (float)width + (float)height * (float)height);
		*direction_x = ((gradient->corner & CSS_GRADIENT_RIGHT) != 0 ? 1.0f : -1.0f) * (float)width / norm;
		*direction_y = ((gradient->corner & CSS_GRADIENT_BOTTOM) != 0 ? 1.0f : -1.0f) * (float)height / norm;
	} else {
		/* A corner: the 50% line passes through the other two corners. */
		norm = sqrtf((float)width * (float)width + (float)height * (float)height);
		*direction_x = ((gradient->corner & CSS_GRADIENT_RIGHT) != 0 ? 1.0f : -1.0f) * (float)height / norm;
		*direction_y = ((gradient->corner & CSS_GRADIENT_BOTTOM) != 0 ? 1.0f : -1.0f) * (float)width / norm;
	}

	/* The line's length: the extent of the box along it. */
	*line = fabsf((float)width * *direction_x) + fabsf((float)height * *direction_y);
	if (*line <= 0.0f)
		*line = 1.0f;
}

/* Fills the bitmap with a radial gradient: a pixel's place is its distance from the center, as a share of the ending shape's radius. */
static void
gradient_fill_radial(
	const struct css_gradient *gradient,
	const uint32_t *ramp,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	float at[CSS_GRADIENT_STOPS];
	float center_x;
	float center_y;
	float radius_x;
	float radius_y;
	float delta_x;
	float delta_y;
	float t;
	int sized;
	int x;
	int y;

	/* The center and the ending shape's radii. */
	gradient_center(gradient, width, height, &center_x, &center_y);
	gradient_radial_radii(gradient, width, height, center_x, center_y, &radius_x, &radius_y);

	/* An ending shape with no size, or with one that cannot be measured against, is all its last color. */
	sized = gradient_radii_sized(radius_x, radius_y);
	if (!sized) {
		for (y = 0; y < height; y++) {
			for (x = 0; x < width; x++)
				bitmap->pixels[(size_t)y * (size_t)width + (size_t)x] = gradient->stops[gradient->count - 1U].color;
		}
		return;
	}

	/* A stop in pixels is a length along a ray, which is the horizontal radius. */
	gradient_positions(gradient, radius_x, at);

	/* Each pixel's centre. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			delta_x = ((float)x + 0.5f - center_x) / radius_x;
			delta_y = ((float)y + 0.5f - center_y) / radius_y;
			t = sqrtf(delta_x * delta_x + delta_y * delta_y);
			bitmap->pixels[(size_t)y * (size_t)width + (size_t)x] = gradient_color(gradient, ramp, at, t);
		}
	}
}

/* Tells whether a radial gradient's ending shape has a size its distances can be measured against. */
static int
gradient_radii_sized(
	float radius_x,
	float radius_y)
{
	/* Both radii long enough, and numbers. */
	if (!(radius_x >= GRADIENT_RADIUS_MIN && radius_y >= GRADIENT_RADIUS_MIN) || !isfinite(radius_x) || !isfinite(radius_y))
		return 0;

	/* Succeeded: it has a size. */
	return 1;
}

/* Fills the bitmap with a conic gradient: a pixel's place is its angle around the center, clockwise from the top. */
static void
gradient_fill_conic(
	const struct css_gradient *gradient,
	const uint32_t *ramp,
	int width,
	int height,
	struct img_bitmap *bitmap)
{
	float at[CSS_GRADIENT_STOPS];
	float center_x;
	float center_y;
	float delta_x;
	float delta_y;
	float degrees;
	float t;
	int x;
	int y;

	/* The center. */
	gradient_center(gradient, width, height, &center_x, &center_y);

	/* A conic gradient has no stop in pixels. */
	gradient_positions(gradient, 1.0f, at);

	/* Each pixel's centre. */
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			delta_x = (float)x + 0.5f - center_x;
			delta_y = (float)y + 0.5f - center_y;
			degrees = 0.0f;
			if (delta_x != 0.0f || delta_y != 0.0f)
				degrees = atan2f(delta_x, -delta_y) * GRADIENT_DEGREES_PER_RADIAN;
			degrees = degrees - gradient->angle;
			degrees = degrees - 360.0f * floorf(degrees / 360.0f);
			t = degrees / 360.0f;
			bitmap->pixels[(size_t)y * (size_t)width + (size_t)x] = gradient_color(gradient, ramp, at, t);
		}
	}
}

/* Works out the center of a radial or conic gradient in pixels from the box's top left. */
static void
gradient_center(
	const struct css_gradient *gradient,
	int width,
	int height,
	float *center_x,
	float *center_y)
{
	/* A length or a percentage of the box, on each axis. */
	*center_x = css_gradient_length_at(gradient, &gradient->at[0], (float)width);
	*center_y = css_gradient_length_at(gradient, &gradient->at[1], (float)height);
}

/* Works out the radii of a radial gradient's ending shape; both are 0 or less when the shape has no size. */
static void
gradient_radial_radii(
	const struct css_gradient *gradient,
	int width,
	int height,
	float center_x,
	float center_y,
	float *radius_x,
	float *radius_y)
{
	float side_x;
	float side_y;
	float corner_x;
	float corner_y;
	float near_x;
	float near_y;
	float far_x;
	float far_y;
	float ratio;
	int closest;
	int corner;

	/* Explicit radii: a percentage is of the box's width for the horizontal one and of its height for the vertical one. */
	if (gradient->extent[0] == CSS_GRADIENT_EXTENT_NONE) {
		*radius_x = css_gradient_length_at(gradient, &gradient->radius[0], (float)width);
		*radius_y = css_gradient_length_at(gradient, &gradient->radius[1], (float)height);
		if (gradient->circle != 0)
			*radius_y = *radius_x;
		return;
	}

	/* The distances from the center to the nearest and to the farthest side on each axis. */
	near_x = fminf(fabsf(center_x), fabsf((float)width - center_x));
	near_y = fminf(fabsf(center_y), fabsf((float)height - center_y));
	far_x = fmaxf(center_x, (float)width - center_x);
	far_y = fmaxf(center_y, (float)height - center_y);

	/* Which side or corner the shape reaches. */
	closest = gradient->extent[0] == CSS_GRADIENT_CLOSEST_SIDE || gradient->extent[0] == CSS_GRADIENT_CLOSEST_CORNER;
	corner = gradient->extent[0] == CSS_GRADIENT_CLOSEST_CORNER || gradient->extent[0] == CSS_GRADIENT_FARTHEST_CORNER;
	side_x = closest != 0 ? near_x : far_x;
	side_y = closest != 0 ? near_y : far_y;
	corner_x = side_x;
	corner_y = side_y;

	/* A circle reaches the nearest or farthest side, or the corner. */
	if (gradient->circle != 0) {
		if (corner != 0)
			*radius_x = sqrtf(corner_x * corner_x + corner_y * corner_y);
		else if (closest != 0)
			*radius_x = fminf(side_x, side_y);
		else
			*radius_x = fmaxf(side_x, side_y);
		*radius_y = *radius_x;
		return;
	}

	/* An ellipse reaching a side has the distances as its radii. */
	if (corner == 0) {
		*radius_x = side_x;
		*radius_y = side_y;
		return;
	}

	/* An ellipse reaching a corner keeps the proportions it would have reaching the sides. */
	if (side_x <= 0.0f || side_y <= 0.0f) {
		*radius_x = 0.0f;
		*radius_y = 0.0f;
		return;
	}
	ratio = side_x / side_y;
	*radius_x = sqrtf(corner_x * corner_x + corner_y * corner_y * ratio * ratio);
	*radius_y = *radius_x / ratio;
}

/* Works out where each stop is along the line (0 to 1): the ones not given spread evenly, and none goes back. */
static void
gradient_positions(
	const struct css_gradient *gradient,
	float line,
	float *at)
{
	unsigned index;
	unsigned from;
	unsigned to;
	unsigned between;
	float highest;

	/* The positions given, as fractions of the line. */
	for (index = 0; index < gradient->count; index++) {
		at[index] = -1.0f;
		if (gradient->stops[index].unit == CSS_GRADIENT_AT_PX)
			at[index] = gradient->stops[index].position / line;
		if (gradient->stops[index].unit == CSS_GRADIENT_AT_PERCENT)
			at[index] = gradient->stops[index].position / 100.0f;
		if (gradient->stops[index].unit == CSS_GRADIENT_AT_LENGTH)
			at[index] = css_gradient_stop_at(gradient, &gradient->stops[index], line) / line;
		if (gradient->stops[index].unit == CSS_GRADIENT_AT_DEGREES)
			at[index] = gradient->stops[index].position / 360.0f;

		/* A position far longer than the line divides to more than a float holds: the places stay finite. */
		if (isnan(at[index]))
			at[index] = 0.0f;
		at[index] = fminf(fmaxf(at[index], -GRADIENT_PLACE_MAX), GRADIENT_PLACE_MAX);
	}

	/* The first and the last default to the ends. */
	if (gradient->stops[0].unit == CSS_GRADIENT_AT_AUTO)
		at[0] = 0.0f;
	if (gradient->stops[gradient->count - 1U].unit == CSS_GRADIENT_AT_AUTO)
		at[gradient->count - 1U] = 1.0f;

	/* No stop is before the one before it. */
	highest = at[0];
	for (index = 1; index < gradient->count; index++) {
		if (gradient->stops[index].unit == CSS_GRADIENT_AT_AUTO)
			continue;
		if (at[index] < highest)
			at[index] = highest;
		highest = at[index];
	}

	/* A run of stops without positions is spread evenly between the ones around it. */
	from = 0;
	while (from + 1U < gradient->count) {
		to = from + 1U;
		while (to < gradient->count && gradient->stops[to].unit == CSS_GRADIENT_AT_AUTO && to != gradient->count - 1U)
			to++;
		for (between = from + 1U; between < to; between++)
			at[between] = at[from] + (at[to] - at[from]) * (float)(between - from) / (float)(to - from);
		from = to;
	}
}

/* The color of a ramp between two stops at a share of the way (0 to 1): the two colors around it mixed channel by channel. */
static uint32_t
gradient_ramp_color(
	const uint32_t *ramp,
	float share)
{
	uint32_t low;
	uint32_t high;
	uint32_t out;
	unsigned shift;
	float place;
	float part;
	float a;
	float b;
	size_t step;

	/* The two colors of the ramp around the place; a share that is not a number is the start. */
	if (!(share >= 0.0f))
		share = 0.0f;
	if (share > 1.0f)
		share = 1.0f;
	place = share * (float)(CSS_GRADIENT_RAMP - 1U);
	step = (size_t)place;
	if (step >= CSS_GRADIENT_RAMP - 1U)
		return ramp[CSS_GRADIENT_RAMP - 1U];
	part = place - (float)step;
	low = ramp[step];
	high = ramp[step + 1U];

	/* Each channel and the alpha between them. */
	out = 0;
	for (shift = 0; shift < 32U; shift += 8U) {
		a = (float)((low >> shift) & 0xffU);
		b = (float)((high >> shift) & 0xffU);
		out |= (uint32_t)(a + (b - a) * part + 0.5f) << shift;
	}
	return out;
}

/* The color at a place along the line. */
static uint32_t
gradient_color(
	const struct css_gradient *gradient,
	const uint32_t *ramp,
	const float *at,
	float t)
{
	const struct css_gradient_stop *low;
	const struct css_gradient_stop *high;
	float low_alpha;
	float high_alpha;
	float share;
	float alpha;
	float channel[3];
	unsigned index;
	unsigned shift;
	unsigned out;
	float a;
	float b;

	/* A repeating gradient starts over after its last stop. */
	if (gradient->repeating != 0 && at[gradient->count - 1U] > at[0]) {
		t = (t - at[0]) / (at[gradient->count - 1U] - at[0]);
		t = t - floorf(t);
		t = at[0] + t * (at[gradient->count - 1U] - at[0]);
	}

	/*
	 * Before the first and after the last stop, their colors.  A place that is not a number takes the last one, so
	 * that only a place under the last stop's goes on to look for the two stops around it.
	 */
	if (t <= at[0])
		return gradient->stops[0].color;
	if (!(t < at[gradient->count - 1U]))
		return gradient->stops[gradient->count - 1U].color;

	/* The two stops around it. */
	for (index = 1; index < gradient->count; index++) {
		if (t < at[index])
			break;
	}
	low = &gradient->stops[index - 1U];
	high = &gradient->stops[index];
	share = 0.0f;
	if (at[index] > at[index - 1U])
		share = (t - at[index - 1U]) / (at[index] - at[index - 1U]);

	/* Mixed in another space: between the two of the ramp's colors around the place. */
	if (ramp != NULL)
		return gradient_ramp_color(ramp + (size_t)(index - 1U) * CSS_GRADIENT_RAMP, share);

	/* Mixed with premultiplied alpha. */
	low_alpha = (float)(low->color >> 24) / 255.0f;
	high_alpha = (float)(high->color >> 24) / 255.0f;
	alpha = low_alpha + (high_alpha - low_alpha) * share;
	out = 0;
	for (shift = 0; shift < 3U; shift++) {
		a = (float)((low->color >> (shift * 8U)) & 0xffU) * low_alpha;
		b = (float)((high->color >> (shift * 8U)) & 0xffU) * high_alpha;
		channel[shift] = a + (b - a) * share;
		if (alpha > 0.0f)
			channel[shift] /= alpha;
		if (channel[shift] > 255.0f)
			channel[shift] = 255.0f;
		out |= (unsigned)(channel[shift] + 0.5f) << (shift * 8U);
	}
	return ((uint32_t)(alpha * 255.0f + 0.5f) << 24) | out;
}
