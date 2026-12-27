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

/* How the lines along one axis are blurred: three boxes, a short kernel, or not at all. */
struct svg_filter_kernel {
	int boxed;
	int boxes[3][2];
	int radius;
	float weights[2 * SVG_FILTER_RADIUS + 1];
};

static void svg_filter_kernel_of(float sigma, struct svg_filter_kernel *kernel);
static int svg_filter_kernel_blurs(const struct svg_filter_kernel *kernel);
static void svg_filter_line(float *line, float *spare, int count, const struct svg_filter_kernel *kernel);
static void svg_filter_box_line(const float *in, float *out, int count, int left, int right);
static void svg_filter_convolve_line(const float *in, float *out, int count, const float *weights, int radius);
static float svg_filter_clamp(float value);

/* Makes a transparent picture of width by height pixels. */
int
svg_filter_image_make(
	struct svg_filter_image *image,
	int width,
	int height)
{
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
	float *column;
	size_t longest;
	int blurs_across;
	int blurs_down;
	int x;
	int y;

	/* How each axis is blurred, and whether either is. */
	svg_filter_kernel_of(sigma_x, &across);
	svg_filter_kernel_of(sigma_y, &down);
	blurs_across = svg_filter_kernel_blurs(&across);
	blurs_down = svg_filter_kernel_blurs(&down);
	if (!blurs_across && !blurs_down)
		return 0;

	/* A line to work in, its spare and a column gathered into one. */
	longest = (size_t)(image->width > image->height ? image->width : image->height);
	line = malloc(longest * 4U * sizeof(float));
	spare = malloc(longest * 4U * sizeof(float));
	column = malloc(longest * 4U * sizeof(float));
	if (line == NULL || spare == NULL || column == NULL) {
		free(line);
		free(spare);
		free(column);
		return ENOMEM;
	}

	/* The rows, which are where they stand. */
	if (blurs_across) {
		for (y = 0; y < image->height; y++)
			svg_filter_line(&image->pixels[(size_t)y * (size_t)image->width * 4U], spare, image->width, &across);
	}

	/* The columns, each gathered, blurred and put back. */
	if (blurs_down) {
		for (x = 0; x < image->width; x++) {
			for (y = 0; y < image->height; y++)
				memcpy(&column[(size_t)y * 4U], &image->pixels[((size_t)y * (size_t)image->width + (size_t)x) * 4U], 4U * sizeof(float));
			svg_filter_line(column, spare, image->height, &down);
			for (y = 0; y < image->height; y++)
				memcpy(&image->pixels[((size_t)y * (size_t)image->width + (size_t)x) * 4U], &column[(size_t)y * 4U], 4U * sizeof(float));
		}
	}
	free(line);
	free(spare);
	free(column);

	/* Succeeded: the blurred picture. */
	return 0;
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
			for (step_y = 0; step_y < 2; step_y++) {
				sample_y = first_y + step_y;
				if (sample_y < 0 || sample_y >= in->height)
					continue;
				for (step_x = 0; step_x < 2; step_x++) {
					sample_x = first_x + step_x;
					if (sample_x < 0 || sample_x >= in->width)
						continue;
					weight = (step_x != 0 ? share_x : 1.0f - share_x) * (step_y != 0 ? share_y : 1.0f - share_y);
					if (weight <= 0.0f)
						continue;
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
		for (row = 0; row < 4; row++)
			made[row] = svg_filter_clamp(rows[row][0] * color[0] + rows[row][1] * color[1] + rows[row][2] * color[2] + rows[row][3] * color[3] + rows[row][4]);
		for (channel = 0; channel < 3; channel++)
			pixel[channel] = made[channel] * made[3];
		pixel[3] = made[3];
	}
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
	total = 0.0;
	for (offset = -radius; offset <= radius; offset++) {
		ratio = (double)offset / (double)sigma;
		raw[offset + radius] = exp(-0.5 * ratio * ratio);
		total += raw[offset + radius];
	}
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
	if (kernel->boxed)
		return 1;
	if (kernel->radius > 0)
		return 1;

	/* Succeeded: it keeps the line. */
	return 0;
}

/* Blurs a line of count pixels in place, with a spare line as long. */
static void
svg_filter_line(
	float *line,
	float *spare,
	int count,
	const struct svg_filter_kernel *kernel)
{
	size_t bytes;

	/* Three boxes, each from the last one's result. */
	bytes = (size_t)count * 4U * sizeof(float);
	if (kernel->boxed) {
		svg_filter_box_line(line, spare, count, kernel->boxes[0][0], kernel->boxes[0][1]);
		svg_filter_box_line(spare, line, count, kernel->boxes[1][0], kernel->boxes[1][1]);
		svg_filter_box_line(line, spare, count, kernel->boxes[2][0], kernel->boxes[2][1]);
		memcpy(line, spare, bytes);
		return;
	}

	/* The short kernel, once. */
	svg_filter_convolve_line(line, spare, count, kernel->weights, kernel->radius);
	memcpy(line, spare, bytes);
}

/* Averages each pixel of a line over a box reaching left and right of it, by a running sum (nothing past the ends). */
static void
svg_filter_box_line(
	const float *in,
	float *out,
	int count,
	int left,
	int right)
{
	double sums[4];
	double scale;
	int channel;
	int at;

	/* The box of the first pixel. */
	scale = 1.0 / (double)(left + right + 1);
	for (channel = 0; channel < 4; channel++)
		sums[channel] = 0.0;
	for (at = 0; at <= right && at < count; at++) {
		for (channel = 0; channel < 4; channel++)
			sums[channel] += (double)in[at * 4 + channel];
	}

	/* Each pixel, the box moved on by one. */
	for (at = 0; at < count; at++) {
		for (channel = 0; channel < 4; channel++)
			out[at * 4 + channel] = (float)(sums[channel] * scale);
		if (at + right + 1 < count) {
			for (channel = 0; channel < 4; channel++)
				sums[channel] += (double)in[(at + right + 1) * 4 + channel];
		}
		if (at - left >= 0) {
			for (channel = 0; channel < 4; channel++)
				sums[channel] -= (double)in[(at - left) * 4 + channel];
		}
	}
}

/* Sums each pixel of a line with its neighbors by the weights of a kernel (nothing past the ends). */
static void
svg_filter_convolve_line(
	const float *in,
	float *out,
	int count,
	const float *weights,
	int radius)
{
	float sum;
	int channel;
	int offset;
	int at;

	/* Each pixel and channel. */
	for (at = 0; at < count; at++) {
		for (channel = 0; channel < 4; channel++) {
			sum = 0.0f;
			for (offset = -radius; offset <= radius; offset++) {
				if (at + offset < 0 || at + offset >= count)
					continue;
				sum += weights[offset + radius] * in[(at + offset) * 4 + channel];
			}
			out[at * 4 + channel] = sum;
		}
	}
}

/* Cuts a value to 0..1 (one that is not a number is 0). */
static float
svg_filter_clamp(
	float value)
{
	if (!(value > 0.0f))
		return 0.0f;
	if (value > 1.0f)
		return 1.0f;

	/* Succeeded: within the range. */
	return value;
}
