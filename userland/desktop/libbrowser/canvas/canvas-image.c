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

/*
 * What a pixel of a transformed drawing needs to find its color in the
 * picture: the held sampling and the first pixel of its part, and, where the
 * area is averaged, the footprint of a pixel.
 */
struct canvas_image_shade {
	struct canvas_sampling sampling;
	const uint32_t *pixels;
	size_t stride;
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
static int canvas_image_places(const struct canvas_surface *surface, const struct img_bitmap *source, const struct canvas_placement *place);
static void canvas_image_put_area(struct canvas_surface *surface, const struct canvas_samples *samples, const struct canvas_placement *place, double low_x, double high_x, double low_y, double high_y);
static struct canvas_fill *canvas_image_fill(const struct canvas_surface *surface, const struct img_bitmap *source, const struct img_bitmap *active_source, const struct canvas_sampling *sampling);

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
	struct canvas_placement place;
	struct canvas_layer layer;
	struct img_bitmap mip_bitmap;
	struct img_bitmap picture;
	const struct img_bitmap *active_source;
	const struct img_mip *mip;
	const struct canvas_clip *clip;
	uint32_t *copy;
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
	struct canvas_image_shade shade;
	struct canvas_fill *fill;
	double outer[4];
	int first_row;
	int last_row;
	int first_column;
	int last_column;
	int general;
	int clearing;
	int partial;
	int mip_level;
	int eligible;
	int use_area;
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

	/*
	 * A move and a stretch of the drawing are made first, and leave a picture
	 * placed on the canvas's axes; a turn or a mirroring, or a clip of another
	 * shape than a box of pixels, is another way of drawing.
	 */
	clearing = surface->apart != NULL && surface->apart->composite == CANVAS_COMPOSITE_CLEAR;
	general = !canvas_is_axis_aligned(&surface->state) || !(surface->state.matrix.a > 0.0f) || !(surface->state.matrix.d > 0.0f) || clearing;
	if (!general) {
		dx = dx * (double)surface->state.matrix.a + (double)surface->state.matrix.e;
		dy = dy * (double)surface->state.matrix.d + (double)surface->state.matrix.f;
		dw *= (double)surface->state.matrix.a;
		dh *= (double)surface->state.matrix.d;
		if (!isfinite(dx) || !isfinite(dy) || !isfinite(dw) || !isfinite(dh) || dw == 0.0 || dh == 0.0)
			return;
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
		memset(&shade, 0, sizeof(shade));
		error = canvas_matrix_invert_single(&shade.sampling.inverse, &surface->state.matrix, 1.0);
		if (error != 0)
			return;
		error = canvas_samples_prepare(surface, active_source, source_low_x, source_high_x, source_low_y, source_high_y, &samples, &copy);
		if (error != 0)
			return;
		shade.sampling.part[0] = samples.left;
		shade.sampling.part[1] = samples.top;
		shade.sampling.part[2] = samples.right;
		shade.sampling.part[3] = samples.bottom;
		shade.sampling.repeat_x = 0;
		shade.sampling.repeat_y = 0;
		shade.sampling.smooth = samples.smooth;
		shade.sampling.held = 1;
		shade.sampling.limits[0] = left;
		shade.sampling.limits[1] = top;
		shade.sampling.limits[2] = right;
		shade.sampling.limits[3] = bottom;
		shade.sampling.sx = sx;
		shade.sampling.sy = sy;
		shade.sampling.dx = dx;
		shade.sampling.dy = dy;
		shade.sampling.scale_x = scale_x;
		shade.sampling.scale_y = scale_y;
		shade.pixels = samples.pixels;
		shade.stride = samples.stride;
		shade.foot_x = ratio_x;
		shade.foot_y = ratio_y;
		shade.use_area = use_area;
		outer[0] = left;
		outer[1] = top;
		outer[2] = right;
		outer[3] = bottom;
		/* Under clear the picture's place is what is taken, whatever its pixels. */
		if (canvas_rects_coverage(surface, outer, NULL)) {
			if (clearing) {
				canvas_composite_coverage(surface, CANVAS_OPERATION_PAINT, 0xff000000U, NULL, NULL, &surface->cover, NULL, note);
			} else {
				fill = NULL;
				if (use_area == 0)
					fill = canvas_image_fill(surface, source, active_source, &shade.sampling);
				canvas_composite_coverage(surface, CANVAS_OPERATION_PAINT, 0, canvas_image_shade_pixel, &shade, &surface->cover, fill, note);
				canvas_fill_release(fill);
			}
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

	/* The drawing as a placement, which canvas_placed_paint takes. */
	place.source[0] = samples.left;
	place.source[1] = samples.top;
	place.source[2] = samples.right;
	place.source[3] = samples.bottom;
	place.dest[0] = left;
	place.dest[1] = top;
	place.dest[2] = right;
	place.dest[3] = bottom;
	place.area[0] = first_column;
	place.area[1] = first_row;
	place.area[2] = last_column;
	place.area[3] = last_row;
	place.sx = sx;
	place.sy = sy;
	place.dx = dx;
	place.dy = dy;
	place.scale_x = scale_x;
	place.scale_y = scale_y;
	place.alpha = surface->state.global_alpha;
	place.smooth = surface->state.smoothing;

	/*
	 * A record that may point at the picture keeps it and its placement in
	 * place of pixels drawn here (its smaller copy by the same hold).
	 */
	if (use_area == 0 && canvas_image_places(surface, source, &place)) {
		picture = *source;
		picture.pixels = active_source->pixels;
		picture.width = active_source->width;
		picture.height = active_source->height;
		picture.record = NULL;
		picture.drawn = NULL;
		error = canvas_emit_placed(surface, source, &picture, &place);
		if (error == 0) {
			free(copy);
			return;
		}
	}

	/* Pixels drawn from the picture's own (the area averaging has a loop of its own, below). */
	if (use_area == 0) {
		error = canvas_layer_begin(surface, first_column, first_row, last_column, last_row, &layer);
		if (error != 0) {
			free(copy);
			return;
		}
		canvas_placed_paint(&surface->out, samples.pixels, samples.stride, &place);
		canvas_layer_end(surface, &layer);
		free(copy);
		return;
	}

	canvas_image_put_area(surface, &samples, &place, source_low_x, source_high_x, source_low_y, source_high_y);
	free(copy);
}

/*
 * Makes the fill a record keeps for a picture drawn turned, mirrored or in a
 * clip of another shape: its pixels (of its smaller copy, by the same hold)
 * and how the canvas's pixels find their colors in them.  NULL where the
 * record may not point at the picture, or memory runs out.
 */
static struct canvas_fill *
canvas_image_fill(
	const struct canvas_surface *surface,
	const struct img_bitmap *source,
	const struct img_bitmap *active_source,
	const struct canvas_sampling *sampling)
{
	struct canvas_fill *fill;
	struct img_bitmap picture;
	int fits;
	int near;

	/* Only where the page keeps fills, and not in a layer drawn apart. */
	if (surface->apart != NULL || surface->spares == NULL || !surface->spares->fills)
		return NULL;

	/* A part of the picture that the record may point at, read at points a GPU reaches. */
	fits = canvas_picture_fits(surface, source, sampling->part);
	if (!fits)
		return NULL;
	near = canvas_sampling_near(surface, sampling);
	if (!near)
		return NULL;

	/* Succeeded: the fill of the picture's pixels, or NULL (drawn then). */
	picture = *source;
	picture.pixels = active_source->pixels;
	picture.width = active_source->width;
	picture.height = active_source->height;
	fill = canvas_fill_create_picture(&picture, source->width, source->height, sampling, surface->state.global_alpha);
	return fill;
}

/*
 * Tells whether a record may point at a picture drawImage placed rather than
 * keep a copy of the pixels: a drawing not apart, and a part of the picture
 * it may point at (canvas_picture_fits).
 */
static int
canvas_image_places(
	const struct canvas_surface *surface,
	const struct img_bitmap *source,
	const struct canvas_placement *place)
{
	int fits;

	/* A record, with what the GPU draws from it allowed. */
	if (surface->log == NULL || surface->apart != NULL || surface->spares == NULL || !surface->spares->fills)
		return 0;

	/* A part of the picture that the record may point at. */
	fits = canvas_picture_fits(surface, source, place->source);
	return fits;
}

/*
 * Tells whether a record may point at a part (left, top, right, bottom) of a
 * picture: pixels a hold keeps as they are (every drawer of pixels another
 * holds draws into others), another picture than the canvas's, and a part no
 * larger than the GPU's store takes, nor than the canvas.
 */
int
canvas_picture_fits(
	const struct canvas_surface *surface,
	const struct img_bitmap *picture,
	const int part[4])
{
	size_t bytes;
	int width;
	int height;

	/* Pixels a hold keeps, which are another picture than the canvas's. */
	if (picture->hold == NULL || picture->serial == 0U || picture->pixels == surface->bitmap.pixels)
		return 0;

	/* A part no larger than the store takes, nor than the canvas. */
	width = part[2] - part[0];
	height = part[3] - part[1];
	if (width > CANVAS_PLACED_SIDE_MAX || height > CANVAS_PLACED_SIDE_MAX)
		return 0;
	bytes = (size_t)width * (size_t)height * sizeof(uint32_t);
	if (bytes > CANVAS_PLACED_BYTES_MAX || bytes > (size_t)surface->width * (size_t)surface->height * sizeof(uint32_t))
		return 0;

	/* Succeeded: the record may point at it. */
	return 1;
}

/*
 * Gives the point of the picture a held sampling reads for the pixel (x, y):
 * the pixel's centre in the user's space, kept on the drawing's rectangle.
 */
void
canvas_sampling_held_point(
	const struct canvas_sampling *sampling,
	int x,
	int y,
	double *u,
	double *v)
{
	struct vec_point center;
	struct vec_point point;
	double ux;
	double uy;

	/* The pixel's centre in the user's space, kept on the rectangle. */
	center.x = (float)x + 0.5f;
	center.y = (float)y + 0.5f;
	point = vec_matrix_apply(&sampling->inverse, center);
	ux = (double)point.x;
	uy = (double)point.y;
	if (ux < sampling->limits[0])
		ux = sampling->limits[0];
	if (ux > sampling->limits[2])
		ux = sampling->limits[2];
	if (uy < sampling->limits[1])
		uy = sampling->limits[1];
	if (uy > sampling->limits[3])
		uy = sampling->limits[3];

	/* The picture's point there. */
	*u = sampling->sx + (ux - sampling->dx) / sampling->scale_x;
	*v = sampling->sy + (uy - sampling->dy) / sampling->scale_y;
}

/*
 * Gives the color a held sampling paints the pixel (x, y) with (0xAARRGGBB,
 * straight alpha): the picture at its point, blended or the nearest pixel, the
 * part's edge pixels standing for what lies beyond.  pixels points at the
 * part's first pixel, its rows stride apart.
 */
uint32_t
canvas_sampling_held(
	const struct canvas_sampling *sampling,
	const uint32_t *pixels,
	size_t stride,
	int x,
	int y)
{
	struct canvas_samples samples;
	double u;
	double v;
	uint32_t color;

	/* The part as drawImage samples it. */
	samples.pixels = pixels;
	samples.stride = stride;
	samples.left = sampling->part[0];
	samples.top = sampling->part[1];
	samples.right = sampling->part[2];
	samples.bottom = sampling->part[3];
	samples.smooth = sampling->smooth;

	/* Succeeded: the color at the pixel's point. */
	canvas_sampling_held_point(sampling, x, y, &u, &v);
	color = canvas_sample(&samples, u, v);
	return color;
}

/*
 * Draws a picture placed on the canvas by sampling it at each pixel's center
 * (area averaging not being needed): pixels points at the picture's pixel
 * (source[0], source[1]), its rows stride apart, and the area of the
 * placement is cut to the output.
 */
void
canvas_placed_paint(
	struct canvas_output *out,
	const uint32_t *pixels,
	size_t stride,
	const struct canvas_placement *place)
{
	struct canvas_samples samples;
	struct canvas_image_column stack_columns[256];
	struct canvas_image_column *columns;
	struct canvas_image_column *column_place;
	const uint32_t *picture;
	const uint32_t *upper;
	const uint32_t *lower;
	uint32_t *line;
	uint32_t color;
	size_t first_line;
	size_t second_line;
	double cover_y;
	double span_low;
	double span_high;
	double center;
	double u;
	double v;
	double ty;
	unsigned level;
	int first_column;
	int first_row;
	int last_column;
	int last_row;
	int row;
	int column;
	int whole;

	/* The pixels of the placement the output takes. */
	first_column = place->area[0] > out->left ? place->area[0] : out->left;
	first_row = place->area[1] > out->top ? place->area[1] : out->top;
	last_column = place->area[2] < out->right ? place->area[2] : out->right;
	last_row = place->area[3] < out->bottom ? place->area[3] : out->bottom;
	if (last_column <= first_column || last_row <= first_row)
		return;
	samples.pixels = pixels;
	samples.stride = stride;
	samples.left = place->source[0];
	samples.top = place->source[1];
	samples.right = place->source[2];
	samples.bottom = place->source[3];
	samples.smooth = place->smooth;

	/*
	 * A picture drawn at its own size from whole pixels to whole pixels:
	 * each pixel of the destination is wholly covered and its center maps
	 * to the center of one pixel of the picture, which the sampling gives
	 * as it is (nothing when it is transparent).  The bounds keep the
	 * mapping exact in a double.
	 */
	whole = canvas_image_whole(place->sx, place->sy, place->dx, place->dy) && canvas_image_whole(place->dest[0], place->dest[1], place->dest[2], place->dest[3]);
	if (whole && place->scale_x == 1.0 && place->scale_y == 1.0 && place->alpha >= 1.0) {
		for (row = first_row; row < last_row; row++) {
			line = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
			picture = pixels + (size_t)((double)row - place->dest[1]) * stride + (size_t)((double)first_column - place->dest[0]);
			for (column = first_column; column < last_column; column++) {
				color = picture[column - first_column];
				if ((color >> 24) == 0U)
					continue;
				if ((color >> 24) == 0xffU)
					line[column - out->left] = color;
				else
					line[column - out->left] = canvas_composite_pixel(line[column - out->left], color, 255U);
			}
		}
		return;
	}

	/* Where each column reads the picture, found once for all the rows: the point its center (cut to the rectangle) maps back to. */
	columns = stack_columns;
	if (last_column - first_column > 256) {
		columns = malloc((size_t)(last_column - first_column) * sizeof(*columns));
		if (columns == NULL)
			return;
	}
	for (column = first_column; column < last_column; column++) {
		column_place = &columns[column - first_column];
		column_place->cover = canvas_overlap_span(place->dest[0], place->dest[2], column);
		if (column_place->cover <= 0.0)
			continue;
		span_low = place->dest[0] > (double)column ? place->dest[0] : (double)column;
		span_high = place->dest[2] < (double)column + 1.0 ? place->dest[2] : (double)column + 1.0;
		center = (span_low + span_high) / 2.0;
		u = place->sx + (center - place->dx) / place->scale_x;
		canvas_sample_axis(&samples, u, samples.left, samples.right, &column_place->first, &column_place->second, &column_place->far);
	}

	/* Each pixel of the destination the picture reaches, blended from the two rows its row reads. */
	for (row = first_row; row < last_row; row++) {
		cover_y = canvas_overlap_span(place->dest[1], place->dest[3], row);
		if (cover_y <= 0.0)
			continue;
		line = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		span_low = place->dest[1] > (double)row ? place->dest[1] : (double)row;
		span_high = place->dest[3] < (double)row + 1.0 ? place->dest[3] : (double)row + 1.0;
		center = (span_low + span_high) / 2.0;
		v = place->sy + (center - place->dy) / place->scale_y;
		canvas_sample_axis(&samples, v, samples.top, samples.bottom, &first_line, &second_line, &ty);
		upper = pixels + first_line * stride;
		lower = pixels + second_line * stride;
		for (column = first_column; column < last_column; column++) {
			column_place = &columns[column - first_column];
			if (column_place->cover <= 0.0)
				continue;
			level = (unsigned)(column_place->cover * cover_y * place->alpha * 255.0 + 0.5);
			if (level == 0U)
				continue;
			if (level > 255U)
				level = 255U;
			color = canvas_blend(upper[column_place->first], upper[column_place->second], lower[column_place->first], lower[column_place->second], column_place->far, ty);
			if ((color >> 24) == 0U)
				continue;

			/* An opaque color covering the pixel wholly replaces it, as the compositing would. */
			if (level == 255U && (color >> 24) == 0xffU)
				line[column - out->left] = color;
			else
				line[column - out->left] = canvas_composite_pixel(line[column - out->left], color, level);
		}
	}
	if (columns != stack_columns)
		free(columns);
}

/*
 * Draws a picture placed on the canvas whose destination pixels each average
 * the area of the source they cover (a strong downscale with no smaller copy
 * of the picture to read).  The source is cut to low_x..high_x,
 * low_y..high_y.
 */
static void
canvas_image_put_area(
	struct canvas_surface *surface,
	const struct canvas_samples *samples,
	const struct canvas_placement *place,
	double low_x,
	double high_x,
	double low_y,
	double high_y)
{
	struct canvas_layer layer;
	const struct canvas_output *out;
	double stack_cover[256];
	struct img_area_span stack_xspans[256];
	uint32_t stack_area_row[256];
	struct img_area_span *xspans;
	struct img_area_span yspan;
	double *cover;
	uint32_t *area_row;
	uint32_t *pixels;
	uint32_t *dst;
	uint32_t color;
	double cover_y;
	double u0;
	double u1;
	double v0;
	double v1;
	unsigned level;
	int first_column;
	int first_row;
	int last_column;
	int last_row;
	int col_count;
	int whole_row;
	int column;
	int row;
	int error;

	/* Each column's share and its span of the source, found once for all the rows. */
	first_column = place->area[0];
	first_row = place->area[1];
	last_column = place->area[2];
	last_row = place->area[3];
	col_count = last_column - first_column;
	cover = stack_cover;
	xspans = stack_xspans;
	area_row = stack_area_row;
	if (col_count > 256) {
		cover = malloc((size_t)col_count * sizeof(*cover));
		xspans = malloc((size_t)col_count * sizeof(*xspans));
		area_row = malloc((size_t)col_count * sizeof(*area_row));
		if (cover == NULL || xspans == NULL || area_row == NULL) {
			free(cover);
			free(xspans);
			free(area_row);
			return;
		}
	}
	for (column = first_column; column < last_column; column++) {
		cover[column - first_column] = canvas_overlap_span(place->dest[0], place->dest[2], column);
		if (cover[column - first_column] <= 0.0) {
			img_area_span_init(&xspans[column - first_column], 0, 0, 0.0, 0.0);
			continue;
		}
		u0 = place->sx + ((double)column - place->dx) / place->scale_x;
		u1 = place->sx + ((double)(column + 1) - place->dx) / place->scale_x;
		if (u0 < low_x)
			u0 = low_x;
		if (u1 > high_x)
			u1 = high_x;
		img_area_span_init(&xspans[column - first_column],
				   0,
				   samples->right - samples->left,
				   u0 - (double)samples->left,
				   u1 - (double)samples->left);
	}

	/* Where the pixels go: the canvas's, or a picture drawn apart. */
	error = canvas_layer_begin(surface, first_column, first_row, last_column, last_row, &layer);
	if (error != 0) {
		if (col_count > 256) {
			free(cover);
			free(xspans);
			free(area_row);
		}
		return;
	}
	out = &surface->out;

	/* Each pixel of the destination the picture reaches, averaged over its source footprint. */
	for (row = first_row; row < last_row; row++) {
		cover_y = canvas_overlap_span(place->dest[1], place->dest[3], row);
		if (cover_y <= 0.0)
			continue;
		pixels = out->pixels + (size_t)(row - out->top) * (size_t)out->stride;
		v0 = place->sy + ((double)row - place->dy) / place->scale_y;
		v1 = place->sy + ((double)(row + 1) - place->dy) / place->scale_y;
		if (v0 < low_y)
			v0 = low_y;
		if (v1 > high_y)
			v1 = high_y;
		img_area_span_init(&yspan,
				   0,
				   samples->bottom - samples->top,
				   v0 - (double)samples->top,
				   v1 - (double)samples->top);
		img_area_row(samples->pixels,
			     samples->stride,
			     xspans,
			     col_count,
			     &yspan,
			     area_row);
		whole_row = 0;
		if (cover_y >= 1.0 && place->alpha >= 1.0 && place->dest[0] <= (double)first_column && place->dest[2] >= (double)last_column)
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
			if (cover[column - first_column] <= 0.0)
				continue;
			level = (unsigned)(cover[column - first_column] * cover_y * place->alpha * 255.0 + 0.5);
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
	}
	canvas_layer_end(surface, &layer);
	if (col_count > 256) {
		free(cover);
		free(xspans);
		free(area_row);
	}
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
 * Gives the color of one device pixel of a transformed drawing: the pixel's
 * center taken back into the user's space, kept on the rectangle and read in
 * the picture; a smooth drawing keeps the picture's edge pixels on a pixel
 * the rectangle covers only in part.
 */
static uint32_t
canvas_image_shade_pixel(
	void *context,
	int x,
	int y)
{
	const struct canvas_image_shade *shade;
	const int *part;
	double sample_u;
	double sample_v;
	uint32_t color;

	/* Blended or nearest, at the pixel's point. */
	shade = context;
	if (shade->use_area == 0) {
		color = canvas_sampling_held(&shade->sampling, shade->pixels, shade->stride, x, y);
		return color;
	}

	/* Averaged over the footprint when area sampling is active. */
	canvas_sampling_held_point(&shade->sampling, x, y, &sample_u, &sample_v);
	part = shade->sampling.part;
	color = img_sample_area(shade->pixels,
				shade->stride,
				0,
				0,
				part[2] - part[0],
				part[3] - part[1],
				sample_u - shade->foot_x * 0.5 - (double)part[0],
				sample_u + shade->foot_x * 0.5 - (double)part[0],
				sample_v - shade->foot_y * 0.5 - (double)part[1],
				sample_v + shade->foot_y * 0.5 - (double)part[1]);
	return color;
}
