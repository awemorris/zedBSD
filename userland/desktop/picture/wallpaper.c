/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoding of a wallpaper (see wallpaper.h).
 *
 * The format is told by the file's first bytes, never by its name.  A PNG
 * is decoded whole into RGB with libpng's simplified reading, its
 * transparency composited over black.  A JPEG is read a row at a time with
 * libjpeg, grey turned into RGB; CMYK, rare for a picture of a desktop, is
 * refused, and the picture is turned as its EXIF orientation says.  Every
 * picture must lie within KL_WALLPAPER_SIDE_MAX on a side and
 * KL_WALLPAPER_PIXELS_MAX in all, since the decoding keeps the whole
 * picture (and libpng a second copy of the same size meanwhile); a larger
 * JPEG is read at 1/2, 1/4 or 1/8 of its size, the first of them that lies
 * within, and a larger PNG is refused.
 *
 * The bytes are another program's file: every length read from them is
 * checked against what is left before it is added to.
 */

#include "wallpaper.h"

#include <jpeglib.h>
#include <png/png.h>
#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Marks a parameter a callback has but does not use. */
#define UNUSED_PARAMETER(name) ((void)(name))

/* The first bytes of a PNG and of a JPEG (its SOI and the next marker's FF). */
#define WALLPAPER_PNG_MAGIC_SIZE	8U
#define WALLPAPER_JPEG_MAGIC_SIZE	3U

/* The longest side of a JPEG libjpeg takes. */
#define WALLPAPER_JPEG_SIDE_MAX		65500U

/* The smallest scale a large JPEG is read at: 1 / this. */
#define WALLPAPER_SCALE_MAX		8U

/* The marker an EXIF block is in, its header, and the TIFF tag and type of the orientation. */
#define WALLPAPER_EXIF_MARKER		(JPEG_APP0 + 1)
#define WALLPAPER_EXIF_HEADER_SIZE	6U
#define WALLPAPER_TIFF_HEADER_SIZE	8U
#define WALLPAPER_TIFF_ENTRY_SIZE	12U
#define WALLPAPER_TIFF_ORIENTATION	0x0112U
#define WALLPAPER_TIFF_SHORT		3U

/*
 * The error manager of one JPEG decoding: libjpeg's own, and where its
 * fatal errors jump back to.  It lives on the decoder's stack.
 */
struct wallpaper_jpeg_error {
	struct jpeg_error_mgr manager;
	jmp_buf back;
};

/* The PNG signature. */
static const unsigned char wallpaper_png_magic[WALLPAPER_PNG_MAGIC_SIZE] = {
	0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU
};

/* A JPEG's start of image and the next marker's first byte. */
static const unsigned char wallpaper_jpeg_magic[WALLPAPER_JPEG_MAGIC_SIZE] = {
	0xffU, 0xd8U, 0xffU
};

static int wallpaper_png(const unsigned char *data, size_t size, struct kl_wallpaper_image *image);
static int wallpaper_jpeg(const unsigned char *data, size_t size, struct kl_wallpaper_image *image);
static int wallpaper_size_allowed(unsigned long width, unsigned long height);
static void wallpaper_jpeg_exit(j_common_ptr info);
static void wallpaper_jpeg_quiet(j_common_ptr info, int level);
static int wallpaper_jpeg_scale(struct jpeg_decompress_struct *info);
static int wallpaper_markers_orientation(const struct jpeg_decompress_struct *info);
static int wallpaper_exif_orientation(const unsigned char *data, size_t size);
static uint32_t wallpaper_read(const unsigned char *bytes, unsigned count, int big_endian);
static int wallpaper_orient(struct kl_wallpaper_image *image, int orientation);

/*
 * Decodes a wallpaper file's bytes into RGB pixels.
 *
 * It reports 0 with the image filled (the caller frees image->rgb),
 * EINVAL for bytes that are no picture this decodes or a damaged one,
 * EFBIG for a picture beyond the sizes, and ENOMEM.  The bytes stay the
 * caller's.
 */
int
kl_wallpaper_decode(
	const unsigned char *data,
	size_t size,
	struct kl_wallpaper_image *image)
{
	int compared;
	int error;

	/* Nothing decoded yet. */
	memset(image, 0, sizeof(*image));

	/* A PNG. */
	compared = 1;
	if (size >= WALLPAPER_PNG_MAGIC_SIZE)
		compared = memcmp(data, wallpaper_png_magic, WALLPAPER_PNG_MAGIC_SIZE);
	if (compared == 0) {
		/* Decodes the PNG. */
		error = wallpaper_png(data, size, image);
		if (error != 0)
			return error;

		/* Succeeded: the PNG is decoded. */
		return 0;
	}

	/* A JPEG. */
	compared = 1;
	if (size >= WALLPAPER_JPEG_MAGIC_SIZE)
		compared = memcmp(data, wallpaper_jpeg_magic, WALLPAPER_JPEG_MAGIC_SIZE);
	if (compared != 0)
		return EINVAL;

	/* Decodes the JPEG. */
	error = wallpaper_jpeg(data, size, image);
	if (error != 0)
		return error;

	/* Succeeded: the JPEG is decoded. */
	return 0;
}

/* Decodes a PNG whole into RGB, its transparency over black. */
static int
wallpaper_png(
	const unsigned char *data,
	size_t size,
	struct kl_wallpaper_image *image)
{
	png_image png;
	png_color black;
	unsigned char *rgb;
	int allowed;
	int ok;

	/* Reads the header. */
	memset(&png, 0, sizeof(png));
	png.version = PNG_IMAGE_VERSION;
	ok = png_image_begin_read_from_memory(&png, data, size);
	if (!ok)
		return EINVAL;

	/* Refuses a picture beyond the sizes. */
	allowed = wallpaper_size_allowed(png.width, png.height);
	if (!allowed) {
		png_image_free(&png);
		return EFBIG;
	}

	/* Room for the RGB pixels. */
	png.format = PNG_FORMAT_RGB;
	rgb = malloc(PNG_IMAGE_SIZE(png));
	if (rgb == NULL) {
		png_image_free(&png);
		return ENOMEM;
	}

	/* Decodes it over black; the finish frees the reader whether or not it succeeds. */
	memset(&black, 0, sizeof(black));
	ok = png_image_finish_read(&png, &black, rgb, 0, NULL);
	if (!ok) {
		free(rgb);
		return EINVAL;
	}

	/* Succeeded: the image holds the pixels. */
	image->rgb = rgb;
	image->width = png.width;
	image->height = png.height;
	return 0;
}

/* Decodes a JPEG into RGB a row at a time, scaled down when too large, and turns it upright. */
static int
wallpaper_jpeg(
	const unsigned char *data,
	size_t size,
	struct kl_wallpaper_image *image)
{
	struct jpeg_decompress_struct info;
	struct wallpaper_jpeg_error failure;
	unsigned char *volatile rgb;
	JSAMPROW rows[1];
	size_t stride;
	int orientation;
	int fits;
	int error;

	/* A decompressor whose errors come back here. */
	memset(&info, 0, sizeof(info));
	info.err = jpeg_std_error(&failure.manager);
	failure.manager.error_exit = wallpaper_jpeg_exit;
	failure.manager.emit_message = wallpaper_jpeg_quiet;
	rgb = NULL;

	/*
	 * An error in libjpeg comes back here (setjmp must stand in the
	 * condition itself); rgb is volatile so that it survives the jump.
	 */
	if (setjmp(failure.back) != 0) {
		jpeg_destroy_decompress(&info);
		free(rgb);
		return EINVAL;
	}

	/* The decompressor, reading the memory, and the header with EXIF's marker kept. */
	jpeg_create_decompress(&info);
	jpeg_mem_src(&info, data, (unsigned long)size);
	jpeg_save_markers(&info, WALLPAPER_EXIF_MARKER, 0xffffU);
	(void)jpeg_read_header(&info, TRUE);
	orientation = wallpaper_markers_orientation(&info);

	/* Refuses CMYK, which RGB cannot be asked for. */
	if (info.jpeg_color_space == JCS_CMYK || info.jpeg_color_space == JCS_YCCK) {
		jpeg_destroy_decompress(&info);
		return EINVAL;
	}

	/* RGB out, grey turned into it, at a size within the limits, chosen before anything is decoded. */
	info.out_color_space = JCS_RGB;
	fits = wallpaper_jpeg_scale(&info);
	if (!fits) {
		jpeg_destroy_decompress(&info);
		return EFBIG;
	}
	(void)jpeg_start_decompress(&info);

	/* RGB gives three samples a pixel; anything else is not read. */
	if (info.output_components != 3) {
		jpeg_destroy_decompress(&info);
		return EINVAL;
	}

	/* Room for the RGB pixels. */
	stride = (size_t)info.output_width * 3U;
	rgb = malloc(stride * (size_t)info.output_height);
	if (rgb == NULL) {
		jpeg_destroy_decompress(&info);
		return ENOMEM;
	}

	/* Each row straight into its place. */
	while (info.output_scanline < info.output_height) {
		rows[0] = rgb + (size_t)info.output_scanline * stride;
		(void)jpeg_read_scanlines(&info, rows, 1U);
	}

	/* The size decoded, taken before the decompressor goes. */
	image->width = info.output_width;
	image->height = info.output_height;

	/* The decoding ends. */
	(void)jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	image->rgb = rgb;

	/* Turned upright, the pixels copied only now that the decompressor is gone. */
	error = wallpaper_orient(image, orientation);
	if (error != 0) {
		free(image->rgb);
		memset(image, 0, sizeof(*image));
		return error;
	}

	/* Succeeded: the image holds the pixels. */
	return 0;
}

/*
 * Chooses the size a JPEG is decoded at: the header's, else 1/2, 1/4 or 1/8
 * of it, the first that lies within the limits.  Returns 1 when one does.
 */
static int
wallpaper_jpeg_scale(
	struct jpeg_decompress_struct *info)
{
	unsigned denominator;
	int allowed;

	/* A side libjpeg cannot take. */
	if (info->image_width > WALLPAPER_JPEG_SIDE_MAX || info->image_height > WALLPAPER_JPEG_SIDE_MAX)
		return 0;

	/* Each scale in turn, the header's size first. */
	for (denominator = 1U; denominator <= WALLPAPER_SCALE_MAX; denominator *= 2U) {
		info->scale_num = 1U;
		info->scale_denom = denominator;
		jpeg_calc_output_dimensions(info);
		allowed = wallpaper_size_allowed(info->output_width, info->output_height);
		if (allowed)
			return 1;
	}

	/* None fits. */
	return 0;
}

/* Gives the orientation (1 to 8) of the first EXIF block among the markers the header kept; 1 without one. */
static int
wallpaper_markers_orientation(
	const struct jpeg_decompress_struct *info)
{
	jpeg_saved_marker_ptr marker;
	int orientation;
	int match;

	/* Each marker kept. */
	for (marker = info->marker_list; marker != NULL; marker = marker->next) {
		if (marker->marker != WALLPAPER_EXIF_MARKER || marker->data_length < WALLPAPER_EXIF_HEADER_SIZE)
			continue;
		match = memcmp(marker->data, "Exif\0\0", WALLPAPER_EXIF_HEADER_SIZE);
		if (match != 0)
			continue;
		orientation = wallpaper_exif_orientation(marker->data, marker->data_length);
		return orientation;
	}

	/* None. */
	return 1;
}

/*
 * Reads the orientation from an EXIF block (its "Exif" header first): the
 * SHORT of count 1 that tag 0x0112 of the first TIFF directory holds.
 * Returns 1 (as stored) when it has none or cannot be read; a TIFF header
 * too short has none.
 */
static int
wallpaper_exif_orientation(
	const unsigned char *data,
	size_t size)
{
	const unsigned char *tiff;
	const unsigned char *entry;
	size_t tiff_size;
	size_t directory;
	size_t offset;
	uint32_t value;
	uint32_t count;
	uint32_t index;
	int big_endian;

	/* The TIFF header after "Exif" and two zeros. */
	if (size < WALLPAPER_EXIF_HEADER_SIZE + WALLPAPER_TIFF_HEADER_SIZE)
		return 1;
	tiff = data + WALLPAPER_EXIF_HEADER_SIZE;
	tiff_size = size - WALLPAPER_EXIF_HEADER_SIZE;

	/* The byte order, and 42. */
	if (tiff[0] == 'I' && tiff[1] == 'I')
		big_endian = 0;
	else if (tiff[0] == 'M' && tiff[1] == 'M')
		big_endian = 1;
	else
		return 1;
	value = wallpaper_read(tiff + 2, 2U, big_endian);
	if (value != 42U)
		return 1;

	/* The first directory, whose count lies within the block. */
	directory = wallpaper_read(tiff + 4, 4U, big_endian);
	if (directory > tiff_size - 2U)
		return 1;
	count = wallpaper_read(tiff + directory, 2U, big_endian);

	/* Its entries, as long as each lies within the block. */
	offset = directory + 2U;
	for (index = 0; index < count; index++) {
		if (offset > tiff_size || tiff_size - offset < WALLPAPER_TIFF_ENTRY_SIZE)
			return 1;
		entry = tiff + offset;
		offset += WALLPAPER_TIFF_ENTRY_SIZE;
		value = wallpaper_read(entry, 2U, big_endian);
		if (value != WALLPAPER_TIFF_ORIENTATION)
			continue;

		/* A SHORT, one of them, at the start of the value's field. */
		value = wallpaper_read(entry + 2, 2U, big_endian);
		if (value != WALLPAPER_TIFF_SHORT)
			return 1;
		value = wallpaper_read(entry + 4, 4U, big_endian);
		if (value != 1U)
			return 1;
		value = wallpaper_read(entry + 8, 2U, big_endian);
		if (value < 1U || value > 8U)
			return 1;
		return (int)value;
	}

	/* No orientation: the picture as stored. */
	return 1;
}

/* Reads a number of count bytes (2 or 4) in the TIFF block's byte order. */
static uint32_t
wallpaper_read(
	const unsigned char *bytes,
	unsigned count,
	int big_endian)
{
	uint32_t value;
	unsigned index;

	/* The most significant byte first when big-endian, last when little-endian. */
	value = 0U;
	for (index = 0; index < count; index++) {
		if (big_endian)
			value = (value << 8) | bytes[index];
		else
			value = (value << 8) | bytes[count - 1U - index];
	}

	/* Succeeded: the number. */
	return value;
}

/*
 * Turns the image as an EXIF orientation says (2 to 8: mirrored, turned or
 * both; 1 leaves it), into new pixels.  Returns 0, or ENOMEM with the image
 * as it was.
 */
static int
wallpaper_orient(
	struct kl_wallpaper_image *image,
	int orientation)
{
	unsigned char *turned;
	const unsigned char *source;
	size_t stored_width;
	size_t stored_height;
	size_t width;
	size_t height;
	size_t source_x;
	size_t source_y;
	size_t x;
	size_t y;

	/* Upright already. */
	if (orientation <= 1 || orientation > 8)
		return 0;

	/* The turned picture's size: 5 to 8 swap the sides. */
	stored_width = image->width;
	stored_height = image->height;
	width = stored_width;
	height = stored_height;
	if (orientation >= 5) {
		width = stored_height;
		height = stored_width;
	}

	/* Room for it. */
	turned = malloc(width * height * 3U);
	if (turned == NULL)
		return ENOMEM;

	/* Each pixel of the turned picture, from where the orientation says it was. */
	for (y = 0; y < height; y++) {
		/* Along the turned row. */
		for (x = 0; x < width; x++) {
			/* The stored pixel of this orientation. */
			switch (orientation) {
			case 2:
				source_x = stored_width - 1U - x;
				source_y = y;
				break;
			case 3:
				source_x = stored_width - 1U - x;
				source_y = stored_height - 1U - y;
				break;
			case 4:
				source_x = x;
				source_y = stored_height - 1U - y;
				break;
			case 5:
				source_x = y;
				source_y = x;
				break;
			case 6:
				source_x = y;
				source_y = stored_height - 1U - x;
				break;
			case 7:
				source_x = stored_width - 1U - y;
				source_y = stored_height - 1U - x;
				break;
			default:
				source_x = stored_width - 1U - y;
				source_y = x;
				break;
			}

			/* The pixel into its turned place. */
			source = image->rgb + (source_y * stored_width + source_x) * 3U;
			memcpy(turned + (y * width + x) * 3U, source, 3U);
		}
	}

	/* The turned picture replaces the stored one. */
	free(image->rgb);
	image->rgb = turned;
	image->width = (uint32_t)width;
	image->height = (uint32_t)height;

	/* Succeeded: the picture is upright. */
	return 0;
}

/* Tells whether a picture's size lies within the side and the pixels allowed. */
static int
wallpaper_size_allowed(
	unsigned long width,
	unsigned long height)
{
	/* An empty picture is none. */
	if (width == 0UL || height == 0UL)
		return 0;

	/* A side too long. */
	if (width > KL_WALLPAPER_SIDE_MAX || height > KL_WALLPAPER_SIDE_MAX)
		return 0;

	/* Too many pixels (both sides are at most KL_WALLPAPER_SIDE_MAX here, so the product fits an unsigned long). */
	if (width * height > KL_WALLPAPER_PIXELS_MAX)
		return 0;

	/* The size is allowed. */
	return 1;
}

/* Jumps back to the decoder on a fatal libjpeg error. */
static void
wallpaper_jpeg_exit(
	j_common_ptr info)
{
	struct wallpaper_jpeg_error *failure;

	/* The manager is the first member of the error record. */
	failure = (struct wallpaper_jpeg_error *)info->err;

	/* Returns to the setjmp in wallpaper_jpeg, which frees what was made and reports EINVAL. */
	longjmp(failure->back, 1);
}

/* Keeps libjpeg's warnings and traces off the terminal. */
static void
wallpaper_jpeg_quiet(
	j_common_ptr info,
	int level)
{
	UNUSED_PARAMETER(info);
	UNUSED_PARAMETER(level);
}
