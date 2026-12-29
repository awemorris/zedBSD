/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The pixel operations of a filtered SVG element (svg-filter.h).  The blur's
 * widths are the ones the CPU and GPU renderers of HTML boxes use
 * (layer_box_blur), so both draw a filter alike.
 */

#include "svg/svg-filter.h"

#include "paint/layer-filter.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The largest radius of the short kernel a small deviation is blurred with. */
#define SVG_FILTER_RADIUS	3

/* The lines blurred side by side (a cache line of a row's pixels), and the channels of a pixel of each. */
#define SVG_FILTER_LINES	4
#define SVG_FILTER_LANES	(SVG_FILTER_LINES * 4)

/* The entries of the table a picture's colors are moved between sRGB and linearRGB with (and one past the end). */
#define SVG_FILTER_CURVE	1024

/* How the lines along one axis are blurred: three boxes, a short kernel, or not at all. */
struct svg_filter_kernel {
	int boxed;
	int boxes[3][2];
	int radius;
	float weights[2 * SVG_FILTER_RADIUS + 1];
};

static void svg_filter_kernel_of(float sigma, struct svg_filter_kernel *kernel);
static int svg_filter_kernel_blurs(const struct svg_filter_kernel *kernel);
static int svg_filter_kernel_reach(const struct svg_filter_kernel *kernel);
static void svg_filter_axis(struct svg_filter_image *image, const struct svg_filter_kernel *kernel, int pad, int down, float *line, float *spare);
static void svg_filter_line(float *line, float *spare, int count, const struct svg_filter_kernel *kernel);
static void svg_filter_box_line(const float *restrict in, float *restrict out, int count, int left, int right);
static void svg_filter_convolve_line(const float *restrict in, float *restrict out, int count, const float *weights, int radius);
static float svg_filter_clamp(float value);
static void svg_filter_recolor(struct svg_filter_image *image, const float *curve);
static float svg_filter_transfer_value(const struct svg_filter_transfer *function, float value);
static float svg_filter_blend_channel(enum svg_filter_blend_kind mode, float source, float under, float source_alpha, float under_alpha);

/* Makes a transparent picture of width by height pixels. */
int
svg_filter_image_make(
	struct svg_filter_image *image,
	int width,
	int height)
{
	/* Zeroed pixels, transparent black. */
	image->width = width;
	image->height = height;
	image->pixels = calloc((size_t)width * (size_t)height * 4U, sizeof(float));
	if (image->pixels == NULL)
		return ENOMEM;

	/* Succeeded: the picture. */
	return 0;
}

/* Gives back a picture's pixels. */
void
svg_filter_image_free(
	struct svg_filter_image *image)
{
	free(image->pixels);
	image->pixels = NULL;
}

/* Blurs a picture by a Gaussian of a standard deviation of each axis. */
int
svg_filter_blur(
	struct svg_filter_image *image,
	float sigma_x,
	float sigma_y)
{
	struct svg_filter_kernel across;
	struct svg_filter_kernel down;
	float *line;
	float *spare;
	size_t longest;
	int pad_across;
	int pad_down;
	int blurs_across;
	int blurs_down;

	/* How each axis is blurred, and whether either is. */
	svg_filter_kernel_of(sigma_x, &across);
	svg_filter_kernel_of(sigma_y, &down);
	blurs_across = svg_filter_kernel_blurs(&across);
	blurs_down = svg_filter_kernel_blurs(&down);
	if (!blurs_across && !blurs_down)
		return 0;

	/*
	 * The lines to work in and their spare, each with the kernel's reach of
	 * transparent pixels past both ends: what one pass spreads past the
	 * picture comes back in by the next.
	 */
	pad_across = svg_filter_kernel_reach(&across);
	pad_down = svg_filter_kernel_reach(&down);
	longest = (size_t)image->width + 2U * (size_t)pad_across;
	if ((size_t)image->height + 2U * (size_t)pad_down > longest)
		longest = (size_t)image->height + 2U * (size_t)pad_down;

	/* As many side by side as are blurred at once. */
	line = malloc(longest * SVG_FILTER_LANES * sizeof(float));
	spare = malloc(longest * SVG_FILTER_LANES * sizeof(float));
	if (line == NULL || spare == NULL) {
		free(line);
		free(spare);
		return ENOMEM;
	}

	/* The rows, then the columns. */
	if (blurs_across)
		svg_filter_axis(image, &across, pad_across, 0, line, spare);
	if (blurs_down)
		svg_filter_axis(image, &down, pad_down, 1, line, spare);

	/* The working lines go. */
	free(line);
	free(spare);

	/* Succeeded: the blurred picture. */
	return 0;
}

/* The kernel svg_filter_blur puts along an axis, as one pass's weights. */
int
svg_filter_kernel_weights(
	float sigma,
	float *weights,
	int capacity,
	int *first)
{
	struct svg_filter_kernel kernel;
	int blurs;
	int taps;
	int index;

	/* A deviation that keeps the line has no kernel. */
	*first = 0;
	svg_filter_kernel_of(sigma, &kernel);
	blurs = svg_filter_kernel_blurs(&kernel);
	if (!blurs)
		return 0;

	/* The three boxes are the renderers' one kernel of them. */
	if (kernel.boxed) {
		taps = layer_blur_kernel(layer_sigma(sigma), weights, capacity, first);
		return taps;
	}

	/* The short kernel, out to its radius either way. */
	taps = 2 * kernel.radius + 1;
	*first = -kernel.radius;
	if (taps > capacity)
		return taps;
	for (index = 0; index < taps; index++)
		weights[index] = kernel.weights[index];

	/* Succeeded: the weights. */
	return taps;
}

/* Moves a picture by dx and dy pixels into another of the same size. */
void
svg_filter_offset(
	const struct svg_filter_image *in,
	float dx,
	float dy,
	struct svg_filter_image *out)
{
	const float *source;
	float *pixel;
	float from_x;
	float from_y;
	float share_x;
	float share_y;
	float weight;
	int near;
	int first_x;
	int first_y;
	int channel;
	int step_x;
	int step_y;
	int sample_x;
	int sample_y;
	int x;
	int y;

	/* Past the picture in either axis (or not a number) nothing of it is left. */
	memset(out->pixels, 0, (size_t)out->width * (size_t)out->height * 4U * sizeof(float));
	near = 0;
	if (fabsf(dx) < (float)in->width + 1.0f && fabsf(dy) < (float)in->height + 1.0f)
		near = 1;

	/* Nothing is left of a picture moved past itself. */
	if (!near)
		return;

	/* Each pixel takes the four around the point it moved from, those outside transparent. */
	for (y = 0; y < out->height; y++) {
		from_y = (float)y - dy;
		first_y = (int)floorf(from_y);
		share_y = from_y - (float)first_y;
		for (x = 0; x < out->width; x++) {
			from_x = (float)x - dx;
			first_x = (int)floorf(from_x);
			share_x = from_x - (float)first_x;
			pixel = &out->pixels[((size_t)y * (size_t)out->width + (size_t)x) * 4U];

			/* The four neighbors, weighted by how near the point is to each. */
			for (step_y = 0; step_y < 2; step_y++) {
				sample_y = first_y + step_y;
				if (sample_y < 0 || sample_y >= in->height)
					continue;

				/* Each of the two columns beside the point. */
				for (step_x = 0; step_x < 2; step_x++) {
					sample_x = first_x + step_x;
					if (sample_x < 0 || sample_x >= in->width)
						continue;

					/* The share of the neighbor. */
					weight = (step_x != 0 ? share_x : 1.0f - share_x) * (step_y != 0 ? share_y : 1.0f - share_y);
					if (weight <= 0.0f)
						continue;

					/* The neighbor's premultiplied color, by its share. */
					source = &in->pixels[((size_t)sample_y * (size_t)in->width + (size_t)sample_x) * 4U];
					for (channel = 0; channel < 4; channel++)
						pixel[channel] += source[channel] * weight;
				}
			}
		}
	}
}

/* Multiplies every pixel's color and alpha by a matrix. */
void
svg_filter_matrix(
	struct svg_filter_image *image,
	const float rows[4][5])
{
	float color[4];
	float made[4];
	float *pixel;
	size_t count;
	size_t index;
	int row;
	int channel;

	/* Each pixel: its color without its alpha, the rows, then the alpha put back. */
	count = (size_t)image->width * (size_t)image->height;
	for (index = 0; index < count; index++) {
		pixel = &image->pixels[index * 4U];
		color[3] = pixel[3];
		for (channel = 0; channel < 3; channel++) {
			color[channel] = 0.0f;
			if (pixel[3] > 0.0f)
				color[channel] = svg_filter_clamp(pixel[channel] / pixel[3]);
		}

		/* Each row of the matrix, one channel. */
		for (row = 0; row < 4; row++)
			made[row] = svg_filter_clamp(rows[row][0] * color[0] + rows[row][1] * color[1] + rows[row][2] * color[2] + rows[row][3] * color[3] + rows[row][4]);

		/* The color premultiplied again by the new alpha. */
		for (channel = 0; channel < 3; channel++)
			pixel[channel] = made[channel] * made[3];

		/* The new alpha. */
		pixel[3] = made[3];
	}
}

/* Applies a CSS color function, as the matrix the renderers of boxes use. */
void
svg_filter_function(
	struct svg_filter_image *image,
	const struct css_filter *function)
{
	float values[LAYER_FUNCTION_FLOATS];
	float rows[4][5];
	int row;
	int column;

	/* The three rows of red, green and blue with their offsets, and the alpha's factor. */
	layer_filter_function(function, values);
	memset(rows, 0, sizeof(rows));
	for (row = 0; row < 3; row++) {
		for (column = 0; column < 3; column++)
			rows[row][column] = values[4 * row + column];

		/* Its offset. */
		rows[row][4] = values[4 * row + 3];
	}

	/* The alpha is scaled alone. */
	rows[3][3] = values[12];
	svg_filter_matrix(image, rows);
}

/* Puts a picture of the same size over another. */
void
svg_filter_over(
	struct svg_filter_image *under,
	const struct svg_filter_image *over)
{
	const float *source;
	float *pixel;
	size_t count;
	size_t index;
	float keep;
	int channel;

	/* The premultiplied "over" of each pixel. */
	count = (size_t)under->width * (size_t)under->height;
	for (index = 0; index < count; index++) {
		source = &over->pixels[index * 4U];
		pixel = &under->pixels[index * 4U];
		keep = 1.0f - source[3];
		for (channel = 0; channel < 4; channel++)
			pixel[channel] = source[channel] + pixel[channel] * keep;
	}
}

/* Fills the pixels of a box with a color. */
void
svg_filter_flood(
	struct svg_filter_image *out,
	const float color[4],
	const int box[4])
{
	float *pixel;
	int left;
	int top;
	int right;
	int bottom;
	int x;
	int y;

	/* The box within the picture, and the rest transparent. */
	memset(out->pixels, 0, (size_t)out->width * (size_t)out->height * 4U * sizeof(float));
	left = box[0] < 0 ? 0 : box[0];
	top = box[1] < 0 ? 0 : box[1];
	right = box[2] > out->width ? out->width : box[2];
	bottom = box[3] > out->height ? out->height : box[3];
	for (y = top; y < bottom; y++) {
		for (x = left; x < right; x++) {
			pixel = &out->pixels[((size_t)y * (size_t)out->width + (size_t)x) * 4U];
			pixel[0] = color[0] * color[3];
			pixel[1] = color[1] * color[3];
			pixel[2] = color[2] * color[3];
			pixel[3] = color[3];
		}
	}
}

/* Clears every pixel outside a box. */
void
svg_filter_crop(
	struct svg_filter_image *image,
	const int box[4])
{
	int inside;
	int x;
	int y;

	/* Each pixel outside goes transparent. */
	for (y = 0; y < image->height; y++) {
		for (x = 0; x < image->width; x++) {
			inside = 0;
			if (x >= box[0] && x < box[2] && y >= box[1] && y < box[3])
				inside = 1;

			/* A pixel outside is cleared. */
			if (!inside)
				memset(&image->pixels[((size_t)y * (size_t)image->width + (size_t)x) * 4U], 0, 4U * sizeof(float));
		}
	}
}

/* Puts two pictures together by an operator. */
void
svg_filter_composite(
	const struct svg_filter_image *in,
	const struct svg_filter_image *in2,
	enum svg_filter_composite_kind operation,
	const float k[4],
	struct svg_filter_image *out)
{
	const float *a;
	const float *b;
	float *pixel;
	size_t count;
	size_t index;
	float share_a;
	float share_b;
	int channel;

	/* Each pixel of the two. */
	count = (size_t)out->width * (size_t)out->height;
	for (index = 0; index < count; index++) {
		a = &in->pixels[index * 4U];
		b = &in2->pixels[index * 4U];
		pixel = &out->pixels[index * 4U];

		/* The arithmetic one is worked out per channel, the colors kept within the alpha. */
		if (operation == SVG_FILTER_ARITHMETIC) {
			for (channel = 0; channel < 4; channel++)
				pixel[channel] = svg_filter_clamp(k[0] * a[channel] * b[channel] + k[1] * a[channel] + k[2] * b[channel] + k[3]);

			/* A color cannot exceed its alpha. */
			for (channel = 0; channel < 3; channel++) {
				if (pixel[channel] > pixel[3])
					pixel[channel] = pixel[3];
			}

			/* The next pixel. */
			continue;
		}

		/* The others are two shares of the pictures (Porter and Duff). */
		share_a = 1.0f;
		share_b = 1.0f - a[3];
		if (operation == SVG_FILTER_IN) {
			share_a = b[3];
			share_b = 0.0f;
		} else if (operation == SVG_FILTER_OUT) {
			share_a = 1.0f - b[3];
			share_b = 0.0f;
		} else if (operation == SVG_FILTER_ATOP) {
			share_a = b[3];
		} else if (operation == SVG_FILTER_XOR) {
			share_a = 1.0f - b[3];
		} else if (operation == SVG_FILTER_LIGHTER) {
			share_b = 1.0f;
		}

		/* The two by their shares. */
		for (channel = 0; channel < 4; channel++)
			pixel[channel] = svg_filter_clamp(a[channel] * share_a + b[channel] * share_b);
	}
}

/* Blends one picture over another. */
void
svg_filter_blend(
	const struct svg_filter_image *in,
	const struct svg_filter_image *in2,
	enum svg_filter_blend_kind mode,
	struct svg_filter_image *out)
{
	const float *a;
	const float *b;
	float *pixel;
	size_t count;
	size_t index;
	int channel;

	/* Each color channel blended, the alphas united. */
	count = (size_t)out->width * (size_t)out->height;
	for (index = 0; index < count; index++) {
		a = &in->pixels[index * 4U];
		b = &in2->pixels[index * 4U];
		pixel = &out->pixels[index * 4U];
		for (channel = 0; channel < 3; channel++)
			pixel[channel] = svg_filter_clamp(svg_filter_blend_channel(mode, a[channel], b[channel], a[3], b[3]));

		/* The alphas united. */
		pixel[3] = svg_filter_clamp(a[3] + b[3] - a[3] * b[3]);
	}
}

/* Passes every pixel's channels through their functions. */
void
svg_filter_transfer_channels(
	struct svg_filter_image *image,
	const struct svg_filter_transfer functions[4])
{
	float *pixel;
	float color[4];
	float made[4];
	size_t count;
	size_t index;
	int channel;

	/* Each pixel: its color without its alpha, each channel's function, then the alpha put back. */
	count = (size_t)image->width * (size_t)image->height;
	for (index = 0; index < count; index++) {
		pixel = &image->pixels[index * 4U];
		color[3] = pixel[3];
		for (channel = 0; channel < 3; channel++) {
			color[channel] = 0.0f;
			if (pixel[3] > 0.0f)
				color[channel] = svg_filter_clamp(pixel[channel] / pixel[3]);
		}

		/* Each channel through its function. */
		for (channel = 0; channel < 4; channel++)
			made[channel] = svg_filter_transfer_value(&functions[channel], color[channel]);

		/* The color premultiplied again by the new alpha. */
		for (channel = 0; channel < 3; channel++)
			pixel[channel] = made[channel] * made[3];

		/* The new alpha. */
		pixel[3] = made[3];
	}
}

/* Lays a drop shadow under a picture. */
int
svg_filter_shadow(
	struct svg_filter_image *image,
	const float color[4],
	float sigma_x,
	float sigma_y,
	float dx,
	float dy)
{
	struct svg_filter_image shade;
	struct svg_filter_image moved;
	float alpha;
	size_t count;
	size_t index;
	int channel;
	int error;

	/* The shadow's color, premultiplied by its alpha and by each pixel's. */
	error = svg_filter_image_make(&shade, image->width, image->height);
	if (error != 0)
		return error;

	/* Every pixel casts its coverage. */
	count = (size_t)image->width * (size_t)image->height;
	for (index = 0; index < count; index++) {
		alpha = image->pixels[index * 4U + 3U] * color[3];
		for (channel = 0; channel < 3; channel++)
			shade.pixels[index * 4U + (size_t)channel] = color[channel] * alpha;

		/* The shadow's alpha. */
		shade.pixels[index * 4U + 3U] = alpha;
	}

	/* Blurred, then moved. */
	error = svg_filter_blur(&shade, sigma_x, sigma_y);
	if (error != 0) {
		svg_filter_image_free(&shade);
		return error;
	}

	/* A picture to move it onto. */
	error = svg_filter_image_make(&moved, image->width, image->height);
	if (error != 0) {
		svg_filter_image_free(&shade);
		return error;
	}

	/* Moved by the offset. */
	svg_filter_offset(&shade, dx, dy, &moved);
	svg_filter_image_free(&shade);

	/* The picture over its shadow. */
	svg_filter_over(&moved, image);
	free(image->pixels);
	image->pixels = moved.pixels;

	/* Succeeded: the shadow lies under the picture. */
	return 0;
}

/* One sRGB channel's value in linearRGB. */
float
svg_filter_linear_of(
	float value)
{
	/* The straight part near black (IEC 61966-2-1). */
	if (value <= 0.04045f)
		return value / 12.92f;

	/* Succeeded: the value off the straight part. */
	return (float)pow(((double)value + 0.055) / 1.055, 2.4);
}

/* Turns a picture's colors from sRGB into linearRGB. */
void
svg_filter_to_linear(
	struct svg_filter_image *image)
{
	float curve[SVG_FILTER_CURVE + 2];
	int index;

	/* The curve at even steps, the last repeated for the interpolation's far side. */
	for (index = 0; index <= SVG_FILTER_CURVE; index++)
		curve[index] = svg_filter_linear_of((float)index / (float)SVG_FILTER_CURVE);

	/* The last entry again. */
	curve[SVG_FILTER_CURVE + 1] = curve[SVG_FILTER_CURVE];
	svg_filter_recolor(image, curve);
}

/* Turns a picture's colors from linearRGB into sRGB. */
void
svg_filter_to_srgb(
	struct svg_filter_image *image)
{
	float curve[SVG_FILTER_CURVE + 2];
	float value;
	int index;

	/* The curve at even steps, as above. */
	for (index = 0; index <= SVG_FILTER_CURVE; index++) {
		value = (float)index / (float)SVG_FILTER_CURVE;
		if (value <= 0.0031308f)
			curve[index] = value * 12.92f;
		else
			curve[index] = (float)(1.055 * pow((double)value, 1.0 / 2.4) - 0.055);
	}

	/* The last entry again. */
	curve[SVG_FILTER_CURVE + 1] = curve[SVG_FILTER_CURVE];
	svg_filter_recolor(image, curve);
}

/* Passes every pixel's color, without its alpha, through a curve. */
static void
svg_filter_recolor(
	struct svg_filter_image *image,
	const float *curve)
{
	float last[4];
	float made[4];
	float *pixel;
	float at;
	float share;
	float value;
	size_t count;
	size_t index;
	int repeated;
	int kept;
	int entry;
	int channel;

	/* Each pixel with something in it, looked up between the curve's two entries. */
	kept = 0;
	count = (size_t)image->width * (size_t)image->height;
	for (index = 0; index < count; index++) {
		pixel = &image->pixels[index * 4U];
		if (!(pixel[3] > 0.0f))
			continue;

		/* A pixel of the same bytes as the last one looked up is made as that one was (flat areas repeat). */
		repeated = 0;
		if (kept)
			repeated = memcmp(pixel, last, sizeof(last)) == 0;
		if (repeated) {
			memcpy(pixel, made, sizeof(made));
			continue;
		}
		memcpy(last, pixel, sizeof(last));

		/* Each color channel through the curve. */
		for (channel = 0; channel < 3; channel++) {
			at = svg_filter_clamp(pixel[channel] / pixel[3]) * (float)SVG_FILTER_CURVE;
			entry = (int)at;
			share = at - (float)entry;
			value = curve[entry] + (curve[entry + 1] - curve[entry]) * share;
			pixel[channel] = value * pixel[3];
		}

		/* What it became, for the pixels like it. */
		memcpy(made, pixel, sizeof(made));
		kept = 1;
	}
}

/* What a channel's transfer function makes of a value in 0..1. */
static float
svg_filter_transfer_value(
	const struct svg_filter_transfer *function,
	float value)
{
	float at;
	float share;
	float made;
	int entry;

	made = value;

	/* The function by its kind; the identity and an empty table keep the value. */
	if (function->kind == SVG_FILTER_TABLE && function->count > 0) {
		/* The values are at even steps of the input, a line between each two. */
		at = value * (float)(function->count - 1);
		entry = (int)at;
		if (entry >= function->count - 1) {
			made = function->values[function->count - 1];
		} else {
			share = at - (float)entry;
			made = function->values[entry] + (function->values[entry + 1] - function->values[entry]) * share;
		}
	} else if (function->kind == SVG_FILTER_DISCRETE && function->count > 0) {
		/* Each value is a step of an even part of the input. */
		entry = (int)(value * (float)function->count);
		if (entry >= function->count)
			entry = function->count - 1;

		/* The step's value. */
		made = function->values[entry];
	} else if (function->kind == SVG_FILTER_LINEAR) {
		made = function->slope * value + function->intercept;
	} else if (function->kind == SVG_FILTER_GAMMA) {
		made = function->amplitude * (float)pow((double)value, (double)function->exponent) + function->offset;
	}

	/* Succeeded: within 0..1. */
	return svg_filter_clamp(made);
}

/* One channel of a blend of premultiplied colors (the compositing module's). */
static float
svg_filter_blend_channel(
	enum svg_filter_blend_kind mode,
	float source,
	float under,
	float source_alpha,
	float under_alpha)
{
	float lower;
	float higher;

	/* The colors alone where the other is not, and what the mode makes where both are. */
	if (mode == SVG_FILTER_MULTIPLY)
		return source * (1.0f - under_alpha) + under * (1.0f - source_alpha) + source * under;

	/* screen lightens by both. */
	if (mode == SVG_FILTER_SCREEN)
		return source + under - source * under;

	/* darken and lighten keep the darker or the lighter where both are. */
	if (mode == SVG_FILTER_DARKEN) {
		lower = source * under_alpha < under * source_alpha ? source * under_alpha : under * source_alpha;
		return source * (1.0f - under_alpha) + under * (1.0f - source_alpha) + lower;
	}

	/* lighten keeps the lighter where both are. */
	if (mode == SVG_FILTER_LIGHTEN) {
		higher = source * under_alpha > under * source_alpha ? source * under_alpha : under * source_alpha;
		return source * (1.0f - under_alpha) + under * (1.0f - source_alpha) + higher;
	}

	/* Succeeded: "normal", the source over what is under it. */
	return source + under * (1.0f - source_alpha);
}

/* Tells how the lines along an axis are blurred by a standard deviation in pixels. */
static void
svg_filter_kernel_of(
	float sigma,
	struct svg_filter_kernel *kernel)
{
	double raw[2 * SVG_FILTER_RADIUS + 1];
	double total;
	double ratio;
	int size;
	int radius;
	int offset;

	/* A deviation of nothing blurs nothing. */
	memset(kernel, 0, sizeof(*kernel));
	sigma = layer_sigma(sigma);
	if (sigma <= 0.0f)
		return;

	/* Three boxes of a running sum, where they are two pixels wide or more. */
	size = layer_box_blur(sigma, kernel->boxes);
	if (size >= 2) {
		kernel->boxed = 1;
		return;
	}

	/* A smaller one is a short Gaussian kernel, out to three deviations or the most kept. */
	radius = (int)ceilf(3.0f * sigma);
	if (radius > SVG_FILTER_RADIUS)
		radius = SVG_FILTER_RADIUS;

	/* The Gaussian's weights, made to sum to one. */
	total = 0.0;
	for (offset = -radius; offset <= radius; offset++) {
		ratio = (double)offset / (double)sigma;
		raw[offset + radius] = exp(-0.5 * ratio * ratio);
		total += raw[offset + radius];
	}

	/* Each divided by their sum. */
	for (offset = 0; offset < 2 * radius + 1; offset++)
		kernel->weights[offset] = (float)(raw[offset] / total);

	/* One whose other weights came to nothing keeps the picture as it is. */
	if (kernel->weights[radius] < 1.0f)
		kernel->radius = radius;
}

/* Tells whether a kernel changes a line. */
static int
svg_filter_kernel_blurs(
	const struct svg_filter_kernel *kernel)
{
	/* The boxes, or a short kernel that reaches past a pixel. */
	if (kernel->boxed)
		return 1;

	/* A short kernel does too. */
	if (kernel->radius > 0)
		return 1;

	/* Succeeded: it keeps the line. */
	return 0;
}

/* How many pixels a kernel reaches past a pixel. */
static int
svg_filter_kernel_reach(
	const struct svg_filter_kernel *kernel)
{
	int reach;
	int box;

	/* The short kernel reaches its radius. */
	if (!kernel->boxed)
		return kernel->radius;

	/* The boxes one after another reach the sum of their wider sides. */
	reach = 0;
	for (box = 0; box < 3; box++)
		reach += kernel->boxes[box][0] > kernel->boxes[box][1] ? kernel->boxes[box][0] : kernel->boxes[box][1];

	/* Succeeded: the reach of the three boxes. */
	return reach;
}

/*
 * Blurs the rows of a picture (its columns when down is nonzero), a few at a
 * time side by side, each with pad transparent pixels past both ends.
 */
static void
svg_filter_axis(
	struct svg_filter_image *image,
	const struct svg_filter_kernel *kernel,
	int pad,
	int down,
	float *line,
	float *spare)
{
	float *pixels;
	size_t along;
	size_t across;
	int length;
	int lines;
	int first;
	int beside;
	int at;

	/* The pixels of a line and the lines, and how far apart in the picture. */
	length = down ? image->height : image->width;
	lines = down ? image->width : image->height;
	along = down ? (size_t)image->width * 4U : 4U;
	across = down ? 4U : (size_t)image->width * 4U;

	/* Each few gathered into the working lines (those past the picture stay transparent), blurred and put back. */
	for (first = 0; first < lines; first += SVG_FILTER_LINES) {
		memset(line, 0, ((size_t)length + 2U * (size_t)pad) * SVG_FILTER_LANES * sizeof(float));
		pixels = &image->pixels[(size_t)first * across];
		for (at = 0; at < length; at++) {
			for (beside = 0; beside < SVG_FILTER_LINES && first + beside < lines; beside++)
				memcpy(&line[(size_t)(at + pad) * SVG_FILTER_LANES + (size_t)beside * 4U],
				    &pixels[(size_t)at * along + (size_t)beside * across], 4U * sizeof(float));
		}

		/* The spare has the result. */
		svg_filter_line(line, spare, length + 2 * pad, kernel);
		for (at = 0; at < length; at++) {
			for (beside = 0; beside < SVG_FILTER_LINES && first + beside < lines; beside++)
				memcpy(&pixels[(size_t)at * along + (size_t)beside * across],
				    &spare[(size_t)(at + pad) * SVG_FILTER_LANES + (size_t)beside * 4U], 4U * sizeof(float));
		}
	}
}

/* Blurs the working lines of count pixels into the spare ones (the lines are written over). */
static void
svg_filter_line(
	float *line,
	float *spare,
	int count,
	const struct svg_filter_kernel *kernel)
{
	/* The short kernel, once. */
	if (!kernel->boxed) {
		svg_filter_convolve_line(line, spare, count, kernel->weights, kernel->radius);
		return;
	}

	/* Three boxes, each from the last one's result. */
	svg_filter_box_line(line, spare, count, kernel->boxes[0][0], kernel->boxes[0][1]);
	svg_filter_box_line(spare, line, count, kernel->boxes[1][0], kernel->boxes[1][1]);
	svg_filter_box_line(line, spare, count, kernel->boxes[2][0], kernel->boxes[2][1]);
}

/* Averages each pixel of the working lines over a box reaching left and right of it, by running sums (nothing past the ends). */
static void
svg_filter_box_line(
	const float *restrict in,
	float *restrict out,
	int count,
	int left,
	int right)
{
	static const float nothing[SVG_FILTER_LANES];
	double sums[SVG_FILTER_LANES];
	double sum;
	double scale;
	const float *enters;
	const float *leaves;
	float *pixel;
	int lane;
	int at;

	/* The box of the first pixel. */
	scale = 1.0 / (double)(left + right + 1);
	for (lane = 0; lane < SVG_FILTER_LANES; lane++)
		sums[lane] = 0.0;

	/* Its pixels summed. */
	for (at = 0; at <= right && at < count; at++) {
		for (lane = 0; lane < SVG_FILTER_LANES; lane++)
			sums[lane] += (double)in[at * SVG_FILTER_LANES + lane];
	}

	/* Each pixel, the box moved on by one: a pixel enters it and one leaves. */
	for (at = 0; at < count; at++) {
		enters = nothing;
		if (at + right + 1 < count)
			enters = &in[(at + right + 1) * SVG_FILTER_LANES];
		leaves = nothing;
		if (at - left >= 0)
			leaves = &in[(at - left) * SVG_FILTER_LANES];

		/* Every line and channel in one go, which compilers make vector code of. */
		pixel = &out[at * SVG_FILTER_LANES];
		for (lane = 0; lane < SVG_FILTER_LANES; lane++) {
			sum = sums[lane];
			pixel[lane] = (float)(sum * scale);
			sums[lane] = sum + (double)enters[lane] - (double)leaves[lane];
		}
	}
}

/* Sums each pixel of the working lines with its neighbors by the weights of a kernel (nothing past the ends). */
static void
svg_filter_convolve_line(
	const float *restrict in,
	float *restrict out,
	int count,
	const float *weights,
	int radius)
{
	float sums[SVG_FILTER_LANES];
	int lane;
	int offset;
	int at;

	/* Each pixel, of every line and channel. */
	for (at = 0; at < count; at++) {
		memset(sums, 0, sizeof(sums));
		for (offset = -radius; offset <= radius; offset++) {
			if (at + offset < 0 || at + offset >= count)
				continue;

			/* The neighbor by its weight. */
			for (lane = 0; lane < SVG_FILTER_LANES; lane++)
				sums[lane] += weights[offset + radius] * in[(at + offset) * SVG_FILTER_LANES + lane];
		}

		/* The weighted sums. */
		memcpy(&out[at * SVG_FILTER_LANES], sums, sizeof(sums));
	}
}

/* Cuts a value to 0..1 (one that is not a number is 0). */
static float
svg_filter_clamp(
	float value)
{
	/* Below the range, and above it. */
	if (!(value > 0.0f))
		return 0.0f;

	/* Above it. */
	if (value > 1.0f)
		return 1.0f;

	/* Succeeded: within the range. */
	return value;
}
