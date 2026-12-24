/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A colour glyph decoded and scaled (ws102-p019; color-glyph.h): the PNG
 * libtruetype finds is read with libpng into premultiplied pixels,
 * then made the size asked for.  Made smaller, each pixel is the average of
 * the source pixels it covers (the emoji fonts store large images, which
 * text shows small); made larger, it is blended from the four source pixels
 * about its centre.
 */

#include "color-glyph.h"

#include <png/png.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The largest source image read, a side (Noto Color Emoji's are 136 by 128). */
#define COLOR_SOURCE_MAX	512U

static int color_decode(const struct truetype_color_glyph *glyph, uint32_t **pixels, unsigned *width, unsigned *height);
static int color_size(const struct truetype_color_glyph *glyph, unsigned *width, unsigned *height);
static void color_geometry(const struct truetype_color_glyph *found, unsigned source_width, unsigned source_height, unsigned pixels, struct kl_color_image *out);
static void color_scale(const uint32_t *source, unsigned source_width, unsigned source_height, uint32_t *target, int width, int height);
static void color_scale_up(const uint32_t *source, unsigned source_width, unsigned source_height, uint32_t *target, int width, int height);
static void color_sample(unsigned target, unsigned source_size, unsigned target_size, unsigned *first, unsigned *second, uint32_t *weight);
static int color_round(float value);

/*
 * Draws a face's colour glyph at a size in pixels per em.  Returns 0 with
 * the image in out (its pixels the caller's to free), ENOENT when the glyph
 * has no colour image, or another errno value.
 */
int
kl_color_glyph(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	struct truetype_color_glyph found;
	uint32_t *source;
	unsigned source_width;
	unsigned source_height;
	int error;

	/* The image at the strike nearest the size. */
	memset(out, 0, sizeof(*out));
	error = truetype_set_pixel_size(face, pixels);
	if (error != 0)
		return error;
	error = truetype_color_glyph(face, glyph, &found);
	if (error != 0)
		return error;

	/* Its pixels. */
	error = color_decode(&found, &source, &source_width, &source_height);
	if (error != 0)
		return error;

	/* The size asked for over the strike's. */
	color_geometry(&found, source_width, source_height, pixels, out);

	/* The scaled pixels. */
	out->pixels = malloc((size_t)out->width * (size_t)out->height * sizeof(uint32_t));
	if (out->pixels == NULL) {
		free(source);
		return ENOMEM;
	}

	/* Each target pixel from the source pixels under it. */
	color_scale(source, source_width, source_height, out->pixels, out->width, out->height);
	free(source);

	/* Succeeded: the glyph at the size. */
	return 0;
}

/*
 * Measures a face's colour glyph at a size in pixels per em without
 * decoding it: the box, the place and the advance kl_color_glyph gives,
 * from the PNG's header alone (out's pixels stay NULL).  Returns 0, ENOENT
 * when the glyph has no colour image, or another errno value.
 */
int
kl_color_glyph_metrics(
	struct truetype_face *face,
	unsigned glyph,
	unsigned pixels,
	struct kl_color_image *out)
{
	struct truetype_color_glyph found;
	unsigned source_width;
	unsigned source_height;
	int error;

	/* The image at the strike nearest the size. */
	memset(out, 0, sizeof(*out));
	error = truetype_set_pixel_size(face, pixels);
	if (error != 0)
		return error;
	error = truetype_color_glyph(face, glyph, &found);
	if (error != 0)
		return error;

	/* Its size, from the PNG's header. */
	error = color_size(&found, &source_width, &source_height);
	if (error != 0)
		return error;

	/* Succeeded: the box at the size asked for over the strike's. */
	color_geometry(&found, source_width, source_height, pixels, out);
	return 0;
}

/* Reads a colour glyph's PNG header for its size (as color_decode bounds it); 0 or EINVAL. */
static int
color_size(
	const struct truetype_color_glyph *glyph,
	unsigned *width,
	unsigned *height)
{
	png_image png;
	int ok;

	/* The header, of a size worth reading. */
	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	ok = png_image_begin_read_from_memory(&png, glyph->png, glyph->png_size);
	if (!ok)
		return EINVAL;
	*width = png.width;
	*height = png.height;
	png_image_free(&png);
	if (*width == 0U || *height == 0U || *width > COLOR_SOURCE_MAX || *height > COLOR_SOURCE_MAX)
		return EINVAL;

	/* Succeeded: the source's size. */
	return 0;
}

/* Gives the box, the place and the advance of a colour glyph's image of a size at the size asked for. */
static void
color_geometry(
	const struct truetype_color_glyph *found,
	unsigned source_width,
	unsigned source_height,
	unsigned pixels,
	struct kl_color_image *out)
{
	float scale;

	/* The size asked for over the strike's; a box is at least one pixel a side. */
	scale = (float)pixels / (float)found->ppem;
	out->width = color_round((float)source_width * scale);
	out->height = color_round((float)source_height * scale);
	if (out->width < 1)
		out->width = 1;
	if (out->height < 1)
		out->height = 1;
	out->left = color_round((float)found->left * scale);
	out->top = color_round((float)found->top * scale);
	out->advance = color_round((float)found->advance * scale);
}

/* Decodes a colour glyph's PNG into premultiplied 0xAARRGGBB pixels. */
static int
color_decode(
	const struct truetype_color_glyph *glyph,
	uint32_t **pixels,
	unsigned *width,
	unsigned *height)
{
	png_image png;
	uint8_t *bytes;
	uint32_t alpha;
	size_t count;
	size_t index;
	int ok;

	/* The header, of a size worth reading. */
	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	ok = png_image_begin_read_from_memory(&png, glyph->png, glyph->png_size);
	if (!ok)
		return EINVAL;
	if (png.width == 0U || png.height == 0U || png.width > COLOR_SOURCE_MAX || png.height > COLOR_SOURCE_MAX) {
		png_image_free(&png);
		return EINVAL;
	}

	/* The pixels as B, G, R, A bytes: one 0xAARRGGBB word each on a little-endian machine. */
	png.format = PNG_FORMAT_BGRA;
	count = (size_t)png.width * (size_t)png.height;
	bytes = malloc(count * 4U);
	if (bytes == NULL) {
		png_image_free(&png);
		return ENOMEM;
	}

	/* The decoding. */
	ok = png_image_finish_read(&png, NULL, bytes, 0, NULL);
	if (!ok) {
		free(bytes);
		return EINVAL;
	}

	/* Each colour multiplied by its alpha. */
	for (index = 0; index < count; index++) {
		alpha = bytes[index * 4U + 3U];
		bytes[index * 4U] = (uint8_t)((bytes[index * 4U] * alpha + 127U) / 255U);
		bytes[index * 4U + 1U] = (uint8_t)((bytes[index * 4U + 1U] * alpha + 127U) / 255U);
		bytes[index * 4U + 2U] = (uint8_t)((bytes[index * 4U + 2U] * alpha + 127U) / 255U);
	}

	/* Succeeded: the pixels (their bytes are the words). */
	*pixels = (uint32_t *)(void *)bytes;
	*width = png.width;
	*height = png.height;
	return 0;
}

/* Makes a picture another size: smaller, each target pixel the average of the source area it covers. */
static void
color_scale(
	const uint32_t *source,
	unsigned source_width,
	unsigned source_height,
	uint32_t *target,
	int width,
	int height)
{
	uint32_t sum[4];
	uint32_t pixel;
	unsigned x0;
	unsigned x1;
	unsigned y0;
	unsigned y1;
	unsigned sx;
	unsigned sy;
	unsigned count;
	unsigned channel;
	int x;
	int y;

	/* An average over a larger picture would repeat each source pixel: blocks show, so it is blended. */
	if ((unsigned)width > source_width || (unsigned)height > source_height) {
		color_scale_up(source, source_width, source_height, target, width, height);
		return;
	}

	/* Each target pixel. */
	for (y = 0; y < height; y++) {
		y0 = (unsigned)y * source_height / (unsigned)height;
		y1 = ((unsigned)y + 1U) * source_height / (unsigned)height;
		if (y1 <= y0)
			y1 = y0 + 1U;
		for (x = 0; x < width; x++) {
			x0 = (unsigned)x * source_width / (unsigned)width;
			x1 = ((unsigned)x + 1U) * source_width / (unsigned)width;
			if (x1 <= x0)
				x1 = x0 + 1U;

			/* The source pixels under it, summed by channel. */
			memset(sum, 0, sizeof(sum));
			count = 0;
			for (sy = y0; sy < y1 && sy < source_height; sy++) {
				for (sx = x0; sx < x1 && sx < source_width; sx++) {
					pixel = source[(size_t)sy * source_width + sx];
					for (channel = 0; channel < 4U; channel++)
						sum[channel] += (pixel >> (channel * 8U)) & 0xffU;
					count++;
				}
			}

			/* Their average. */
			pixel = 0;
			for (channel = 0; count != 0U && channel < 4U; channel++)
				pixel |= ((sum[channel] + count / 2U) / count) << (channel * 8U);
			target[(size_t)y * (size_t)width + (size_t)x] = pixel;
		}
	}
}

/* Makes a picture larger: each target pixel the four source pixels about its centre, weighted by how near each is. */
static void
color_scale_up(
	const uint32_t *source,
	unsigned source_width,
	unsigned source_height,
	uint32_t *target,
	int width,
	int height)
{
	uint32_t corner[4];
	uint32_t pixel;
	uint32_t across;
	uint32_t down;
	uint32_t top;
	uint32_t bottom;
	unsigned x0;
	unsigned x1;
	unsigned y0;
	unsigned y1;
	unsigned shift;
	int x;
	int y;

	/* Each target pixel between two rows and two columns of the source. */
	for (y = 0; y < height; y++) {
		color_sample((unsigned)y, source_height, (unsigned)height, &y0, &y1, &down);
		for (x = 0; x < width; x++) {
			color_sample((unsigned)x, source_width, (unsigned)width, &x0, &x1, &across);
			corner[0] = source[(size_t)y0 * source_width + x0];
			corner[1] = source[(size_t)y0 * source_width + x1];
			corner[2] = source[(size_t)y1 * source_width + x0];
			corner[3] = source[(size_t)y1 * source_width + x1];

			/* Each channel blended across, then down (the colours are premultiplied, so they blend as they are). */
			pixel = 0;
			for (shift = 0; shift < 32U; shift += 8U) {
				top = ((corner[0] >> shift) & 0xffU) * (256U - across) + ((corner[1] >> shift) & 0xffU) * across;
				bottom = ((corner[2] >> shift) & 0xffU) * (256U - across) + ((corner[3] >> shift) & 0xffU) * across;
				pixel |= ((top * (256U - down) + bottom * down + 32768U) >> 16) << shift;
			}
			target[(size_t)y * (size_t)width + (size_t)x] = pixel;
		}
	}
}

/*
 * Finds the two source rows or columns a target one lies between when a
 * picture is made larger (the centre of the target pixel among the centres of
 * the source ones, clamped to the picture), and the weight of the second in
 * 1/256.
 */
static void
color_sample(
	unsigned target,
	unsigned source_size,
	unsigned target_size,
	unsigned *first,
	unsigned *second,
	uint32_t *weight)
{
	uint64_t at;

	/* The centre of the target pixel in the source's pixel centres, in 1/256, not before the first one. */
	at = (uint64_t)(2U * target + 1U) * source_size * 128U / target_size;
	if (at > 128U)
		at -= 128U;
	else
		at = 0;

	/* The pixel before it and the one after, the last one twice at the end. */
	*first = (unsigned)(at >> 8);
	*weight = (uint32_t)(at & 255U);
	if (*first + 1U >= source_size) {
		*first = source_size - 1U;
		*second = *first;
		*weight = 0;
		return;
	}
	*second = *first + 1U;
}

/* Rounds to the nearest whole number, halves away from zero. */
static int
color_round(
	float value)
{
	/* Down for a negative value, up for a positive one. */
	if (value < 0.0f)
		return (int)(value - 0.5f);
	return (int)(value + 0.5f);
}
