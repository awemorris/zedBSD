/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The canvas's drawImage: a rectangle of a picture (an image, a video's
 * frame or another canvas) drawn into a rectangle of the surface, scaled
 * and smoothed by bilinear sampling (the nearest pixel when
 * imageSmoothingEnabled is off).
 *
 * Each pixel of the destination rectangle takes the picture's color at the
 * point its center (cut to the rectangle) maps back to, the four nearest
 * pixels of the picture weighted by their alpha so that a transparent
 * pixel has no color to give.  The picture's pixels the source rectangle
 * does not reach are never read: the sampling is held inside it.  The
 * pixel is painted over the canvas's with the exact area of the
 * destination rectangle it covers, as a rectangle fill is.
 *
 * When the transform is more than a move, or a clip that is not a rectangle
 * of whole pixels cuts the drawing, the destination rectangle is a shape of
 * the path instead: its coverage is
 * composited and each pixel takes the color of the picture at the point
 * its center maps back to by the inverse transform.  The global alpha
 * scales the picture's colors in both.
 */

#include "canvas/canvas.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Where a source rectangle's pixels are: row by row from pixels, whose first is the picture's pixel (left, top). */
struct canvas_samples {
	const uint32_t *pixels;
	size_t stride;
	int left;
	int top;
	int right;
	int bottom;
	/* Whether the pixels are blended by the distances (imageSmoothingEnabled), or the nearest is taken. */
	int smooth;
};

/* What a pixel of a transformed drawing needs to find its color in the picture. */
struct canvas_image_shade {
	const struct canvas_samples *samples;
	struct vec_matrix inverse;
	double sx;
	double sy;
	double dx;
	double dy;
	double scale_x;
	double scale_y;
	double left;
	double top;
	double right;
	double bottom;
	double foot_x;
	double foot_y;
	int use_area;
};

/* Where a column of the destination reads the picture: the pixels to blend (from the samples' left), the far one's weight, and how much of the column the drawing covers. */
struct canvas_image_column {
	size_t first;
	size_t second;
	double far;
	double cover;
};

static int canvas_image_drawing(const struct img_bitmap *source, double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh);
static void canvas_image_put(struct canvas_surface *surface, const struct img_bitmap *source, double sx, double sy, double sw, double sh, double dx, double dy, double dw, double dh, int *note);
static int canvas_image_whole(double a, double b, double c, double d);
static int canvas_floor(double value);
static void canvas_sample_axis(const struct canvas_samples *samples, double point, int low, int high, size_t *first, size_t *second, double *far);
static uint32_t canvas_blend(uint32_t p0, uint32_t p1, uint32_t p2, uint32_t p3, double tx, double ty);
static uint32_t canvas_sample(const struct canvas_samples *samples, double x, double y);
static double canvas_overlap_span(double low, double high, int pixel);
static int canvas_samples_prepare(const struct canvas_surface *surface, const struct img_bitmap *source, double low_x, double high_x, double low_y, double high_y, struct canvas_samples *samples, uint32_t **copy);
static uint32_t canvas_image_shade_pixel(void *context, int x, int y);

/*
 * Draws the rectangle (sx, sy, sw, sh) of a picture into the rectangle
 * (dx, dy, dw, dh) of the surface.  A negative width or height names the
 * same rectangle as its positive one.  A rectangle with no area, or a
 * value that is not a number, draws nothing; the part of the source
 * outside the picture is cut away together with the proportional part of
 * the destination.
 */
void
canvas_draw_image(
	struct canvas_surface *surface,
	const struct img_bitmap *source,
	double sx,
	double sy,
	double sw,
	double sh,
	double dx,
	double dy,
	double dw,
	double dh,
	int *note)
{
	struct canvas_apart apart;
	int drawing;
	int drawn;

	/* A rectangle with no area or no number, or a source rectangle outside the picture, is no drawing. */
	*note = CANVAS_NOTE_NONE;
	drawing = canvas_image_drawing(source, sx, sy, sw, sh, dx, dy, dw, dh);
	if (!drawing)
		return;

	/* The picture, by the compositing. */
	drawn = canvas_apart_begin(surface, &apart, NULL);
	if (!drawn)
		return;
	canvas_image_put(surface, source, sx, sy, sw, sh, dx, dy, dw, dh, note);
	canvas_apart_end(surface, &apart, note);
}

/*
 * Tells whether the rectangles of drawImage make a drawing: all numbers, both
 * with area, and the source rectangle meeting the picture.
 */
static int
canvas_image_drawing(
	const struct img_bitmap *source,
	double sx,
	double sy,
	double sw,
	double sh,
	double dx,
	double dy,
	double dw,
	double dh)
{
	/* Numbers, and areas. */
	if (!isfinite(sx) || !isfinite(sy) || !isfinite(sw) || !isfinite(sh) || !isfinite(dx) || !isfinite(dy) || !isfinite(dw) || !isfinite(dh))
		return 0;
	if (sw == 0.0 || sh == 0.0 || dw == 0.0 || dh == 0.0)
		return 0;

	/* Succeeded: whether the source rectangle (either way round) meets the picture. */
	if ((sw < 0.0 ? sx : sx + sw) <= 0.0 || (sw < 0.0 ? sx + sw : sx) >= (double)source->width)
		return 0;
	if ((sh < 0.0 ? sy : sy + sh) <= 0.0 || (sh < 0.0 ? sy + sh : sy) >= (double)source->height)
		return 0;
	return 1;
}

/* Draws the picture of drawImage, as canvas_draw_image says. */
static void
canvas_image_put(
	struct canvas_surface *surface,
	const struct img_bitmap *source,
	double sx,
	double sy,
	double sw,
	double sh,
	double dx,
	double dy,
	double dw,
	double dh,
	int *note)
{
	struct canvas_samples samples;
	struct canvas_layer layer;
	struct img_bitmap mip_bitmap;
	const struct img_bitmap *active_source;
	const struct img_mip *mip;
	const struct canvas_clip *clip;
	const struct canvas_output *out;
	uint32_t *copy;
	uint32_t *pixels;
	const uint32_t *picture;
	double scale_x;
	double scale_y;
	double ratio_x;
	double ratio_y;
	double min_ratio;
	double mat_x;
	double mat_y;
	double factor_x;
	double factor_y;
	double source_low_x;
	double source_high_x;
	double source_low_y;
	double source_high_y;
	double left;
	double right;
	double top;
	double bottom;
	double cover_y;
	double ty;
	struct canvas_image_column stack_columns[256];
	struct img_area_span stack_xspans[256];
	uint32_t stack_area_row[256];
	struct canvas_image_column *columns;
	struct canvas_image_column *place;
	struct img_area_span *xspans;
	struct img_area_span yspan;
	uint32_t *area_row;
	uint32_t *dst;
	const uint32_t *upper;
	const uint32_t *lower;
	size_t first_line;
	size_t second_line;
	double center_x;
	double center_y;
	double u;
	double v;
	double u0;
	double u1;
	double v0;
	double v1;
	double span_low;
	double span_high;
	unsigned level;
	uint32_t color;
	struct canvas_image_shade shade;
	double outer[4];
	int first_row;
	int last_row;
	int first_column;
	int last_column;
	int col_count;
	int row;
	int column;
	int general;
	int clearing;
	int partial;
	int mip_level;
	int eligible;
	int use_area;
	int whole_row;
	int error;

	/* A rectangle with no area or no number, or a picture without pixels, draws nothing. */
	*note = CANVAS_NOTE_NONE;
	if (source->pixels == NULL || source->width <= 0 || source->height <= 0)
		return;
	if (!isfinite(sx) || !isfinite(sy) || !isfinite(sw) || !isfinite(sh) || !isfinite(dx) || !isfinite(dy) || !isfinite(dw) || !isfinite(dh))
		return;
	if (sw == 0.0 || sh == 0.0 || dw == 0.0 || dh == 0.0)
		return;

	/* A negative width or height is the same rectangle (the picture is not mirrored by it). */
	if (sw < 0.0) {
		sx += sw;
		sw = -sw;
	}
	if (sh < 0.0) {
		sy += sh;
		sh = -sh;
	}
	if (dw < 0.0) {
		dx += dw;
		dw = -dw;
	}
	if (dh < 0.0) {
		dy += dh;
		dh = -dh;
	}

	/* A move of the drawing is made first; a turn or a stretch, or a clip of another shape than a box of pixels, is another way of drawing. */
	clearing = surface->apart != NULL && surface->apart->composite == CANVAS_COMPOSITE_CLEAR;
	general = !canvas_is_axis_aligned(&surface->state) || surface->state.matrix.a != 1.0f || surface->state.matrix.d != 1.0f || clearing;
	if (!general) {
		dx += (double)surface->state.matrix.e;
		dy += (double)surface->state.matrix.f;
	}

	/* How a point of the source maps to the destination: d = origin + (s - source origin) * scale. */
	scale_x = dw / sw;
	scale_y = dh / sh;

	/* The source rectangle cut to the picture. */
	source_low_x = sx;
	source_high_x = sx + sw;
	source_low_y = sy;
	source_high_y = sy + sh;
	if (source_low_x < 0.0)
		source_low_x = 0.0;
	if (source_low_y < 0.0)
		source_low_y = 0.0;
	if (source_high_x > (double)source->width)
		source_high_x = (double)source->width;
	if (source_high_y > (double)source->height)
		source_high_y = (double)source->height;
	if (source_high_x <= source_low_x || source_high_y <= source_low_y)
		return;

	/* The destination of that part, as a rectangle. */
	left = dx + (source_low_x - sx) * scale_x;
	right = dx + (source_high_x - sx) * scale_x;
	top = dy + (source_low_y - sy) * scale_y;
	bottom = dy + (source_high_y - sy) * scale_y;

	/* Selects a cached mip level or local area averaging when downscaling smoothly. */
	if (general) {
		mat_x = hypot((double)surface->state.matrix.a, (double)surface->state.matrix.b);
		mat_y = hypot((double)surface->state.matrix.c, (double)surface->state.matrix.d);
		ratio_x = scale_x * mat_x > 0.0 ? 1.0 / (scale_x * mat_x) : 0.0;
		ratio_y = scale_y * mat_y > 0.0 ? 1.0 / (scale_y * mat_y) : 0.0;
	} else {
		ratio_x = scale_x > 0.0 ? 1.0 / scale_x : 0.0;
		ratio_y = scale_y > 0.0 ? 1.0 / scale_y : 0.0;
	}
	active_source = source;
	use_area = 0;
	if (surface->state.smoothing && (ratio_x >= 2.0 || ratio_y >= 2.0)) {
		if (source->pixels == surface->bitmap.pixels) {
			use_area = 1;
		} else {
			partial = 0;
			if (source_low_x > 0.0 || source_low_y > 0.0 || source_high_x < (double)source->width || source_high_y < (double)source->height)
				partial = 1;
			if (partial != 0) {
				use_area = 1;
			} else {
				min_ratio = ratio_x < ratio_y ? ratio_x : ratio_y;
				mip_level = img_mip_level(min_ratio);
				mip = NULL;
				if (mip_level > 0) {
					mip = img_bitmap_mip(source, mip_level);
					if (mip != NULL) {
						factor_x = (double)mip->width / (double)source->width;
						factor_y = (double)mip->height / (double)source->height;
						sx *= factor_x;
						sw *= factor_x;
						scale_x = dw / sw;
						sy *= factor_y;
						sh *= factor_y;
						scale_y = dh / sh;
						source_low_x = 0.0;
						source_high_x = (double)mip->width;
						source_low_y = 0.0;
						source_high_y = (double)mip->height;
						ratio_x *= factor_x;
						ratio_y *= factor_y;
						memset(&mip_bitmap, 0, sizeof(mip_bitmap));
						mip_bitmap.pixels = mip->pixels;
						mip_bitmap.width = mip->width;
						mip_bitmap.height = mip->height;
						active_source = &mip_bitmap;
					} else {
						eligible = img_bitmap_mip_eligible(source);
						if (eligible == 0)
							use_area = 1;
					}
				}
				if ((ratio_x >= 2.0 || ratio_y >= 2.0) && (mip_level == 0 || mip != NULL))
					use_area = 1;
			}
		}
	}

	/* A transformed or shape-clipped drawing: the destination is a shape, whose pixels find their colors by the inverse transform. */
	if (general) {
		error = canvas_matrix_invert_single(&shade.inverse, &surface->state.matrix, 1.0);
		if (error != 0)
			return;
		error = canvas_samples_prepare(surface, active_source, source_low_x, source_high_x, source_low_y, source_high_y, &samples, &copy);
		if (error != 0)
			return;
		shade.samples = &samples;
		shade.sx = sx;
		shade.sy = sy;
		shade.dx = dx;
		shade.dy = dy;
		shade.scale_x = scale_x;
		shade.scale_y = scale_y;
		shade.left = left;
		shade.top = top;
		shade.right = right;
		shade.bottom = bottom;
		shade.foot_x = ratio_x;
		shade.foot_y = ratio_y;
		shade.use_area = use_area;
		outer[0] = left;
		outer[1] = top;
		outer[2] = right;
		outer[3] = bottom;
		/* Under clear the picture's place is what is taken, whatever its pixels. */
		if (canvas_rects_coverage(surface, outer, NULL)) {
			if (clearing)
				canvas_composite_coverage(surface, CANVAS_OPERATION_PAINT, 0xff000000U, NULL, NULL, &surface->cover, note);
			else
				canvas_composite_coverage(surface, CANVAS_OPERATION_PAINT, 0, canvas_image_shade_pixel, &shade, &surface->cover, note);
		}
		free(copy);
		return;
	}

	/* Only what lies on the canvas is drawn. */
	if (left < 0.0)
		first_column = 0;
	else
		first_column = (int)floor(left);
	if (top < 0.0)
		first_row = 0;
	else
		first_row = (int)floor(top);
	if (right >= (double)surface->width)
		last_column = surface->width;
	else
		last_column = (int)ceil(right);
	if (bottom >= (double)surface->height)
		last_row = surface->height;
	else
		last_row = (int)ceil(bottom);

	/* A clip that is a box of pixels cuts the columns and rows (the picture is read at the same points). */
	clip = surface->state.clip;
	if (clip != NULL) {
		if (first_column < clip->box[0])
			first_column = clip->box[0];
		if (first_row < clip->box[1])
			first_row = clip->box[1];
		if (last_column > clip->box[2])
			last_column = clip->box[2];
		if (last_row > clip->box[3])
			last_row = clip->box[3];
	}
	if (last_column <= first_column || last_row <= first_row || right <= left || bottom <= top)
		return;
	if (right <= 0.0 || bottom <= 0.0 || left >= (double)surface->width || top >= (double)surface->height)
		return;

	/* The pixels the sampling may read, and a copy of them when they are the canvas's own (the drawing changes them, and a frame's hold may be swapped). */
	error = canvas_samples_prepare(surface, active_source, source_low_x, source_high_x, source_low_y, source_high_y, &samples, &copy);
	if (error != 0)
		return;

	/* The canvas ready. */
	error = canvas_begin(surface, first_column, first_row, last_column, last_row, 0, note);
	if (error != 0) {
		*note = CANVAS_NOTE_NONE;
		free(copy);
		return;
	}

	/*
	 * A picture drawn at its own size from whole pixels to whole pixels:
	 * each pixel of the destination is wholly covered and its center maps
	 * to the center of one pixel of the picture, which the sampling gives
	 * as it is (nothing when it is transparent).  The bounds keep the
	 * mapping exact in a double.
	 */
	if (scale_x == 1.0 && scale_y == 1.0 && surface->state.global_alpha >= 1.0 && canvas_image_whole(sx, sy, dx, dy) && canvas_image_whole(left, top, right, bottom)) {
		/* Where the pixels go: the canvas's, or a picture drawn apart. */
		error = canvas_layer_begin(surface, first_column, first_row, last_column, last_row, &layer);
		if (error != 0) {
			free(copy);
			return;
		}
		out = &surface->out;
		for (row = first_row; row < last_row; row++) {
			pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			picture = samples.pixels + (size_t)((double)row - top) * samples.stride + (size_t)((double)first_column - left);
			for (column = first_column; column < last_column; column++) {
				color = picture[column - first_column];
				if ((color >> 24) == 0U)
					continue;
				if ((color >> 24) == 0xffU)
					pixels[column - out->left] = color;
				else
					pixels[column - out->left] = canvas_composite_pixel(pixels[column - out->left], color, 255U);
			}
		}
		canvas_layer_end(surface, &layer);
		free(copy);
		return;
	}

	/* Where each column reads the picture, found once for all the rows: the point its center (cut to the rectangle) maps back to, or its precomputed area span. */
	col_count = last_column - first_column;
	columns = NULL;
	xspans = NULL;
	area_row = NULL;
	if (col_count <= 256)
		columns = stack_columns;
	else
		columns = malloc((size_t)col_count * sizeof(*columns));
	if (columns == NULL) {
		free(copy);
		return;
	}
	if (use_area != 0) {
		if (col_count <= 256) {
			xspans = stack_xspans;
			area_row = stack_area_row;
		} else {
			xspans = malloc((size_t)col_count * sizeof(*xspans));
			area_row = malloc((size_t)col_count * sizeof(*area_row));
		}
		if (xspans == NULL || area_row == NULL) {
			if (columns != stack_columns)
				free(columns);
			if (xspans != stack_xspans)
				free(xspans);
			if (area_row != stack_area_row)
				free(area_row);
			free(copy);
			return;
		}
	}
	for (column = first_column; column < last_column; column++) {
		place = &columns[column - first_column];
		place->cover = canvas_overlap_span(left, right, column);
		if (place->cover <= 0.0) {
			if (use_area != 0)
				img_area_span_init(&xspans[column - first_column], 0, 0, 0.0, 0.0);
			continue;
		}
		if (use_area != 0) {
			u0 = sx + ((double)column - dx) / scale_x;
			u1 = sx + ((double)(column + 1) - dx) / scale_x;
			if (u0 < source_low_x)
				u0 = source_low_x;
			if (u1 > source_high_x)
				u1 = source_high_x;
			img_area_span_init(&xspans[column - first_column],
					   0,
					   samples.right - samples.left,
					   u0 - (double)samples.left,
					   u1 - (double)samples.left);
			continue;
		}
		span_low = left > (double)column ? left : (double)column;
		span_high = right < (double)column + 1.0 ? right : (double)column + 1.0;
		center_x = (span_low + span_high) / 2.0;
		u = sx + (center_x - dx) / scale_x;
		canvas_sample_axis(&samples, u, samples.left, samples.right, &place->first, &place->second, &place->far);
	}

	/* Where the pixels go: the canvas's, or a picture drawn apart. */
	error = canvas_layer_begin(surface, first_column, first_row, last_column, last_row, &layer);
	if (error != 0) {
		if (columns != stack_columns)
			free(columns);
		if (xspans != stack_xspans)
			free(xspans);
		if (area_row != stack_area_row)
			free(area_row);
		free(copy);
		return;
	}
	out = &surface->out;

	/* Each pixel of the destination the picture reaches, blended from the two rows its row reads or averaged over its source footprint. */
	upper = NULL;
	lower = NULL;
	ty = 0.0;
	for (row = first_row; row < last_row; row++) {
		cover_y = canvas_overlap_span(top, bottom, row);
		if (cover_y <= 0.0)
			continue;
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		if (use_area != 0) {
			v0 = sy + ((double)row - dy) / scale_y;
			v1 = sy + ((double)(row + 1) - dy) / scale_y;
			if (v0 < source_low_y)
				v0 = source_low_y;
			if (v1 > source_high_y)
				v1 = source_high_y;
			img_area_span_init(&yspan,
					   0,
					   samples.bottom - samples.top,
					   v0 - (double)samples.top,
					   v1 - (double)samples.top);
			img_area_row(samples.pixels,
				     samples.stride,
				     xspans,
				     col_count,
				     &yspan,
				     area_row);
			whole_row = 0;
			if (cover_y >= 1.0 && surface->state.global_alpha >= 1.0 && left <= (double)first_column && right >= (double)last_column)
				whole_row = 1;
			if (whole_row != 0) {
				dst = pixels + (first_column - out->left);
				for (column = 0; column < col_count; column++) {
					color = area_row[column];
					if ((color >> 24) == 0U)
						continue;
					if ((color >> 24) == 0xffU)
						dst[column] = color;
					else
						dst[column] = canvas_composite_pixel(dst[column], color, 255U);
				}
				continue;
			}
			for (column = first_column; column < last_column; column++) {
				place = &columns[column - first_column];
				if (place->cover <= 0.0)
					continue;
				level = (unsigned)(place->cover * cover_y * surface->state.global_alpha * 255.0 + 0.5);
				if (level == 0U)
					continue;
				if (level > 255U)
					level = 255U;
				color = area_row[column - first_column];
				if ((color >> 24) == 0U)
					continue;
				if (level == 255U && (color >> 24) == 0xffU)
					pixels[column - out->left] = color;
				else
					pixels[column - out->left] = canvas_composite_pixel(pixels[column - out->left], color, level);
			}
			continue;
		}
		span_low = top > (double)row ? top : (double)row;
		span_high = bottom < (double)row + 1.0 ? bottom : (double)row + 1.0;
		center_y = (span_low + span_high) / 2.0;
		v = sy + (center_y - dy) / scale_y;
		canvas_sample_axis(&samples, v, samples.top, samples.bottom, &first_line, &second_line, &ty);
		upper = samples.pixels + first_line * samples.stride;
		lower = samples.pixels + second_line * samples.stride;
		for (column = first_column; column < last_column; column++) {
			place = &columns[column - first_column];
			if (place->cover <= 0.0)
				continue;
			level = (unsigned)(place->cover * cover_y * surface->state.global_alpha * 255.0 + 0.5);
			if (level == 0U)
				continue;
			if (level > 255U)
				level = 255U;
			color = canvas_blend(upper[place->first], upper[place->second], lower[place->first], lower[place->second], place->far, ty);
			if ((color >> 24) == 0U)
				continue;

			/* An opaque color covering the pixel wholly replaces it, as the compositing would. */
			if (level == 255U && (color >> 24) == 0xffU)
				pixels[column - out->left] = color;
			else
				pixels[column - out->left] = canvas_composite_pixel(pixels[column - out->left], color, level);
		}
	}
	canvas_layer_end(surface, &layer);
	if (columns != stack_columns)
		free(columns);
	if (xspans != stack_xspans)
		free(xspans);
	if (area_row != stack_area_row)
		free(area_row);
	free(copy);
}

/*
 * Reads the picture's color at a point (in the picture's pixels, the
 * pixel (i, j) covering i to i + 1 and j to j + 1): the four pixels around
 * it by the weights of the point's distances, each weighted again by its
 * alpha.  The pixels are those of the samples, the edge ones standing for
 * what lies beyond them.
 */
static uint32_t
canvas_sample(
	const struct canvas_samples *samples,
	double x,
	double y)
{
	double tx;
	double ty;
	size_t first_x;
	size_t second_x;
	size_t first_y;
	size_t second_y;

	/* The pixels around the point and its distances from the first, the rows and columns of the samples. */
	canvas_sample_axis(samples, x, samples->left, samples->right, &first_x, &second_x, &tx);
	canvas_sample_axis(samples, y, samples->top, samples->bottom, &first_y, &second_y, &ty);
	first_y *= samples->stride;
	second_y *= samples->stride;
	return canvas_blend(samples->pixels[first_y + first_x], samples->pixels[first_y + second_x], samples->pixels[second_y + first_x], samples->pixels[second_y + second_x], tx, ty);
}

/* Gives the largest whole number not above a value (in the range of an int), as floor does. */
static int
canvas_floor(
	double value)
{
	int whole;

	whole = (int)value;
	if ((double)whole > value)
		whole--;
	return whole;
}

/*
 * Finds along one axis the two pixels of the samples (counted from low)
 * a point is blended from and the distance from the first (the far one's
 * weight): the pixel centers are the half points, and the edge pixels
 * stand for what lies beyond.  Without smoothing it is the pixel the
 * point is in, twice, at the distance 0.
 */
static void
canvas_sample_axis(
	const struct canvas_samples *samples,
	double point,
	int low,
	int high,
	size_t *first,
	size_t *second,
	double *far)
{
	int pixel;
	int next;

	if (samples->smooth) {
		point -= 0.5;
		pixel = canvas_floor(point);
		*far = point - (double)pixel;
	} else {
		pixel = canvas_floor(point);
		*far = 0.0;
	}
	next = samples->smooth ? pixel + 1 : pixel;
	if (pixel < low)
		pixel = low;
	if (pixel >= high)
		pixel = high - 1;
	if (next < low)
		next = low;
	if (next >= high)
		next = high - 1;
	*first = (size_t)(pixel - low);
	*second = (size_t)(next - low);
}

/*
 * Blends four pixels (the first two a row, the next two the row below) by
 * the weights of the distances tx and ty, each weighted again by its
 * alpha so that a transparent pixel has no color to give.  Four same
 * pixels are that pixel (nothing when it is transparent).
 */
static uint32_t
canvas_blend(
	uint32_t p0,
	uint32_t p1,
	uint32_t p2,
	uint32_t p3,
	double tx,
	double ty)
{
	double weight;
	double alpha;
	double red;
	double green;
	double blue;
	double total;
	uint32_t pixel;
	int corner;

	/* The same pixel all round: the weights give its own color back. */
	if (p0 == p1 && p0 == p2 && p0 == p3)
		return (p0 >> 24) == 0U ? 0U : p0;

	/* A point on a pixel's center is that pixel's color. */
	total = 0.0;
	red = 0.0;
	green = 0.0;
	blue = 0.0;
	alpha = 0.0;
	for (corner = 0; corner < 4; corner++) {
		weight = ((corner & 1) != 0 ? tx : 1.0 - tx) * ((corner >> 1) != 0 ? ty : 1.0 - ty);
		if (weight <= 0.0)
			continue;
		pixel = corner == 0 ? p0 : corner == 1 ? p1 : corner == 2 ? p2 : p3;
		total += weight;
		alpha += weight * (double)(pixel >> 24);
		red += weight * (double)(pixel >> 24) * (double)((pixel >> 16) & 0xffU);
		green += weight * (double)(pixel >> 24) * (double)((pixel >> 8) & 0xffU);
		blue += weight * (double)(pixel >> 24) * (double)(pixel & 0xffU);
	}

	/* Nothing seen, or nothing opaque. */
	if (total <= 0.0 || alpha <= 0.0)
		return 0;
	red /= alpha;
	green /= alpha;
	blue /= alpha;
	alpha /= total;
	return ((uint32_t)(alpha + 0.5) << 24) | ((uint32_t)(red + 0.5) << 16) | ((uint32_t)(green + 0.5) << 8) | (uint32_t)(blue + 0.5);
}

/* Tells whether four numbers are whole and small enough (below 2^30) for sums of them and half pixels to be exact. */
static int
canvas_image_whole(
	double a,
	double b,
	double c,
	double d)
{
	double values[4];
	int index;

	values[0] = a;
	values[1] = b;
	values[2] = c;
	values[3] = d;
	for (index = 0; index < 4; index++) {
		if (values[index] != floor(values[index]) || fabs(values[index]) >= 1073741824.0)
			return 0;
	}
	return 1;
}

/* Measures how much of the pixel starting at pixel (one unit long) a span from low to high covers: 0 to 1. */
static double
canvas_overlap_span(
	double low,
	double high,
	int pixel)
{
	double start;
	double end;

	/* The span cut to the pixel. */
	start = low;
	if (start < (double)pixel)
		start = (double)pixel;
	end = high;
	if (end > (double)pixel + 1.0)
		end = (double)pixel + 1.0;
	if (end <= start)
		return 0.0;
	return end - start;
}

/*
 * Finds the pixels of the picture the sampling of a source rectangle may
 * read (those of the rectangle: a pixel it only touches is in it).  A
 * picture that is the canvas's own pixels is copied (*copy, to be freed),
 * for the drawing changes them.  Returns 0, or ENOMEM.
 */
static int
canvas_samples_prepare(
	const struct canvas_surface *surface,
	const struct img_bitmap *source,
	double low_x,
	double high_x,
	double low_y,
	double high_y,
	struct canvas_samples *samples,
	uint32_t **copy)
{
	int index;

	/* The rectangle of pixels. */
	*copy = NULL;
	samples->smooth = surface->state.smoothing;
	samples->left = (int)floor(low_x);
	samples->top = (int)floor(low_y);
	samples->right = (int)ceil(high_x);
	samples->bottom = (int)ceil(high_y);
	samples->stride = (size_t)source->width;
	if (source->pixels != surface->bitmap.pixels) {
		samples->pixels = source->pixels + (size_t)samples->top * (size_t)source->width + (size_t)samples->left;
		return 0;
	}

	/* The canvas's own, copied. */
	samples->stride = (size_t)(samples->right - samples->left);
	*copy = malloc(samples->stride * (size_t)(samples->bottom - samples->top) * sizeof(**copy));
	if (*copy == NULL)
		return ENOMEM;
	for (index = samples->top; index < samples->bottom; index++)
		memcpy(*copy + (size_t)(index - samples->top) * samples->stride, source->pixels + (size_t)index * (size_t)source->width + (size_t)samples->left, samples->stride * sizeof(**copy));
	samples->pixels = *copy;
	return 0;
}

/*
 * Gives the color of the picture for a pixel of the canvas: the point of
 * the pixel's center, held inside the destination rectangle, mapped back
 * through the inverse transform and the rectangle to the source.
 */
static uint32_t
canvas_image_shade_pixel(
	void *context,
	int x,
	int y)
{
	const struct canvas_image_shade *shade;
	struct vec_point point;
	struct vec_point center;
	double ux;
	double uy;
	double sample_u;
	double sample_v;

	/* The pixel's center in the user's space, kept on the rectangle. */
	shade = context;
	center.x = (float)x + 0.5f;
	center.y = (float)y + 0.5f;
	point = vec_matrix_apply(&shade->inverse, center);
	ux = (double)point.x;
	uy = (double)point.y;
	if (ux < shade->left)
		ux = shade->left;
	if (ux > shade->right)
		ux = shade->right;
	if (uy < shade->top)
		uy = shade->top;
	if (uy > shade->bottom)
		uy = shade->bottom;

	/* The picture's color there, averaged over the footprint when area sampling is active. */
	sample_u = shade->sx + (ux - shade->dx) / shade->scale_x;
	sample_v = shade->sy + (uy - shade->dy) / shade->scale_y;
	if (shade->use_area != 0) {
		return img_sample_area(shade->samples->pixels,
				       shade->samples->stride,
				       0,
				       0,
				       shade->samples->right - shade->samples->left,
				       shade->samples->bottom - shade->samples->top,
				       sample_u - shade->foot_x * 0.5 - (double)shade->samples->left,
				       sample_u + shade->foot_x * 0.5 - (double)shade->samples->left,
				       sample_v - shade->foot_y * 0.5 - (double)shade->samples->top,
				       sample_v + shade->foot_y * 0.5 - (double)shade->samples->top);
	}
	return canvas_sample(shade->samples, sample_u, sample_v);
}
