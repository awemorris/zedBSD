/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * JPEG through libjpeg: the whole file from memory.  A colour or gray
 * file is decoded straight into the bitmap's rows, in the byte order of
 * its pixels (libjpeg-turbo's JCS_EXT_* spaces, opaque); a CMYK one goes
 * through a row of samples packed into the bitmap.  CMYK is made RGB as browsers make
 * it: an Adobe file stores its channels inverted, so red is C * K / 255 of
 * the stored values; a file without the Adobe marker stores them plain.
 * A file cut short gives what libjpeg gives (gray past the data).  The
 * picture is then turned by the orientation its EXIF data gives, as browsers
 * show it (image-orientation: from-image).
 */

#include "image/image.h"

#include <jpeglib.h>

#include <errno.h>
#include <setjmp.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

/*
 * The error manager: libjpeg's, whose exit jumps back into the decoding,
 * and which prints nothing.
 */
struct jpeg_image_error {
	struct jpeg_error_mgr pub;
	jmp_buf back;
};

static void jpeg_image_exit(j_common_ptr cinfo);
static void jpeg_image_message(j_common_ptr cinfo);
static void jpeg_image_row(const struct jpeg_decompress_struct *cinfo, const JSAMPLE *row, uint32_t *out);
static uint32_t jpeg_image_pixel(unsigned red, unsigned green, unsigned blue);
static J_COLOR_SPACE jpeg_image_order(void);
static int jpeg_image_exif(const unsigned char *data, size_t length);
static uint32_t jpeg_image_read(const unsigned char *bytes, size_t count, int big);
static int jpeg_image_orient(struct img_bitmap *bitmap, int orientation);

/*
 * Decodes a JPEG file into a bitmap; EINVAL when libjpeg refuses
 * it.
 */
int
img_decode_jpeg(
	const unsigned char *bytes,
	size_t length,
	struct img_bitmap *bitmap)
{
	struct jpeg_decompress_struct cinfo;
	struct jpeg_image_error error;
	JSAMPLE *volatile row;
	JSAMPROW rows[1];
	size_t stride;
	int orientation;
	int jumped;
	int status;

	/* The orientation the picture is turned by once decoded. */
	orientation = img_jpeg_orientation(bytes, length);

	/* The error manager, whose exit comes back here with everything freed. */
	row = NULL;
	memset(bitmap, 0, sizeof(*bitmap));
	cinfo.err = jpeg_std_error(&error.pub);
	error.pub.error_exit = jpeg_image_exit;
	error.pub.output_message = jpeg_image_message;
	jumped = setjmp(error.back);
	if (jumped != 0) {
		jpeg_destroy_decompress(&cinfo);
		free(row);
		img_bitmap_release(bitmap);
		return EINVAL;
	}

	/* The object, the bytes and the header. */
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, bytes, (unsigned long)length);
	jpeg_read_header(&cinfo, TRUE);

	/* The bitmap's own pixels from colour and gray files, CMYK as it is (made RGB here). */
	if (cinfo.jpeg_color_space == JCS_CMYK || cinfo.jpeg_color_space == JCS_YCCK) {
		cinfo.out_color_space = JCS_CMYK;
	} else {
		cinfo.out_color_space = jpeg_image_order();
	}

	/* The decoding, and a bitmap of the output's size. */
	jpeg_start_decompress(&cinfo);
	status = img_bitmap_create(bitmap, (int)cinfo.output_width, (int)cinfo.output_height);
	if (status != 0) {
		jpeg_destroy_decompress(&cinfo);
		return status;
	}

	/* Each row straight into the bitmap, unless it is CMYK. */
	if (cinfo.out_color_space != JCS_CMYK) {
		while (cinfo.output_scanline < cinfo.output_height) {
			rows[0] = (JSAMPROW)(bitmap->pixels + (size_t)cinfo.output_scanline * (size_t)bitmap->width);
			jpeg_read_scanlines(&cinfo, rows, 1);
		}
		jpeg_finish_decompress(&cinfo);
		jpeg_destroy_decompress(&cinfo);
		status = jpeg_image_orient(bitmap, orientation);
		return status;
	}

	/* One row of CMYK samples at a time. */
	stride = (size_t)cinfo.output_width * (size_t)cinfo.output_components;
	row = malloc(stride);
	if (row == NULL) {
		jpeg_destroy_decompress(&cinfo);
		img_bitmap_release(bitmap);
		return ENOMEM;
	}

	/* Each row, packed into the bitmap. */
	while (cinfo.output_scanline < cinfo.output_height) {
		rows[0] = row;
		jpeg_read_scanlines(&cinfo, rows, 1);
		jpeg_image_row(&cinfo, row, bitmap->pixels + (size_t)(cinfo.output_scanline - 1U) * (size_t)bitmap->width);
	}

	/* The end of the image. */
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	free(row);

	/* Succeeded once turned: the bitmap holds the image. */
	status = jpeg_image_orient(bitmap, orientation);
	return status;
}

/*
 * The orientation a JPEG's EXIF data gives, 1 to 8 as TIFF's Orientation tag
 * numbers them; 1 (the rows as stored) for a file without one.  The markers
 * are walked to the first scan, and the first APP1 segment whose EXIF data
 * holds the tag in its first directory decides.
 */
int
img_jpeg_orientation(
	const unsigned char *bytes,
	size_t length)
{
	size_t position;
	size_t segment;
	unsigned marker;
	int orientation;

	/* Each marker past the start of image, as the size is read (decode.c). */
	position = 2;
	for (;;) {
		/* A marker's 0xFF, which may be repeated as fill. */
		while (position < length && bytes[position] != 0xffU)
			position++;
		while (position < length && bytes[position] == 0xffU)
			position++;
		if (position >= length)
			return 1;
		marker = bytes[position];
		position++;

		/* Markers with no segment after them; a scan or the end of the image ends the search. */
		if (marker == 0x00U || marker == 0x01U || (marker >= 0xd0U && marker <= 0xd8U))
			continue;
		if (marker == 0xd9U || marker == 0xdaU)
			return 1;

		/* The segment's length covers its own two bytes. */
		if (length - position < 2U)
			return 1;
		segment = (size_t)jpeg_image_read(bytes + position, 2, 1);
		if (segment < 2U || segment > length - position)
			return 1;

		/* An APP1 segment that may hold the EXIF data. */
		if (marker == 0xe1U) {
			orientation = jpeg_image_exif(bytes + position + 2U, segment - 2U);
			if (orientation != 0)
				return orientation;
		}
		position += segment;
	}
}

/*
 * The orientation in an APP1 segment's data: "Exif", two bytes, and a TIFF
 * header whose first directory has the Orientation tag (0x112, one SHORT).
 * 0 for data without it; 1 for a value out of range.
 */
static int
jpeg_image_exif(
	const unsigned char *data,
	size_t length)
{
	const unsigned char *tiff;
	size_t size;
	size_t entry;
	unsigned count;
	unsigned index;
	uint32_t offset;
	uint32_t tag;
	uint32_t type;
	uint32_t number;
	uint32_t value;
	int big;
	int differs;

	/* The EXIF signature and room for the TIFF header. */
	if (length < 14U)
		return 0;
	differs = memcmp(data, "Exif\0", 5);
	if (differs != 0)
		return 0;
	tiff = data + 6;
	size = length - 6U;

	/* The TIFF header: the byte order, 42 and the first directory's offset. */
	if (tiff[0] == 'I' && tiff[1] == 'I') {
		big = 0;
	} else if (tiff[0] == 'M' && tiff[1] == 'M') {
		big = 1;
	} else {
		return 0;
	}
	if (jpeg_image_read(tiff + 2, 2, big) != 42U)
		return 0;
	offset = jpeg_image_read(tiff + 4, 4, big);
	if (offset > size - 2U)
		return 0;

	/* Each 12-byte entry of the directory: tag, type, count and the value. */
	count = (unsigned)jpeg_image_read(tiff + offset, 2, big);
	entry = (size_t)offset + 2U;
	for (index = 0; index < count && size - entry >= 12U; index++) {
		tag = jpeg_image_read(tiff + entry, 2, big);
		type = jpeg_image_read(tiff + entry + 2U, 2, big);
		number = jpeg_image_read(tiff + entry + 4U, 4, big);
		if (tag == 0x112U && type == 3U && number == 1U) {
			/* The orientation; a value out of range is the rows as stored. */
			value = jpeg_image_read(tiff + entry + 8U, 2, big);
			if (value < 1U || value > 8U)
				return 1;
			return (int)value;
		}
		entry += 12U;
	}

	/* No orientation. */
	return 0;
}

/* Reads a 2- or 4-byte number in either byte order. */
static uint32_t
jpeg_image_read(
	const unsigned char *bytes,
	size_t count,
	int big)
{
	uint32_t value;
	size_t index;

	/* Each byte, the most significant first. */
	value = 0;
	for (index = 0; index < count; index++) {
		if (big)
			value = (value << 8) | (uint32_t)bytes[index];
		else
			value = (value << 8) | (uint32_t)bytes[count - 1U - index];
	}
	return value;
}

/*
 * Turns a decoded bitmap by an EXIF orientation: 2 mirrors it across, 3 turns
 * it half round, 4 mirrors it down, 5 swaps rows and columns, 6 turns it a
 * quarter clockwise, 7 swaps them and turns it half round, 8 turns it a quarter
 * anticlockwise.  The bitmap is released on a failure.
 */
static int
jpeg_image_orient(
	struct img_bitmap *bitmap,
	int orientation)
{
	struct img_bitmap turned;
	const uint32_t *source;
	uint32_t *out;
	ptrdiff_t across;
	ptrdiff_t down;
	ptrdiff_t step_x;
	ptrdiff_t step_y;
	ptrdiff_t start;
	int width;
	int height;
	int x;
	int y;
	int status;

	/* The rows as stored. */
	if (orientation <= 1 || orientation > 8)
		return 0;

	/* The stored pixel each way: mirrored across for 2, 3, 7 and 8, down for 3, 4, 6 and 7. */
	across = 1;
	down = (ptrdiff_t)bitmap->width;
	start = 0;
	if (orientation == 2 || orientation == 3 || orientation == 7 || orientation == 8) {
		start += (ptrdiff_t)bitmap->width - 1;
		across = -1;
	}
	if (orientation == 3 || orientation == 4 || orientation == 6 || orientation == 7) {
		start += ((ptrdiff_t)bitmap->height - 1) * (ptrdiff_t)bitmap->width;
		down = -down;
	}

	/* The turned size and steps: for 5 to 8 the sides change places, and a turned row is a stored column. */
	width = bitmap->width;
	height = bitmap->height;
	step_x = across;
	step_y = down;
	if (orientation >= 5) {
		width = bitmap->height;
		height = bitmap->width;
		step_x = down;
		step_y = across;
	}
	status = img_bitmap_create(&turned, width, height);
	if (status != 0) {
		img_bitmap_release(bitmap);
		return status;
	}

	/* Each turned row from the stored pixels it walks. */
	for (y = 0; y < height; y++) {
		source = bitmap->pixels + start + (ptrdiff_t)y * step_y;
		out = turned.pixels + (size_t)y * (size_t)width;
		for (x = 0; x < width; x++) {
			out[x] = *source;
			source += step_x;
		}
	}

	/* Succeeded: the turned bitmap stands in for the stored one. */
	img_bitmap_release(bitmap);
	*bitmap = turned;
	return 0;
}

/* libjpeg's error exit: back into the decoding. */
static void
jpeg_image_exit(
	j_common_ptr cinfo)
{
	struct jpeg_image_error *error;

	/* The jump; the message is not printed. */
	error = (struct jpeg_image_error *)cinfo->err;
	longjmp(error->back, 1);
}

/* libjpeg's warnings are not printed. */
static void
jpeg_image_message(
	j_common_ptr cinfo)
{
	/* A damaged file still shows what could be decoded. */
	(void)cinfo;
}

/* Packs one row of CMYK samples into opaque pixels. */
static void
jpeg_image_row(
	const struct jpeg_decompress_struct *cinfo,
	const JSAMPLE *row,
	uint32_t *out)
{
	const JSAMPLE *sample;
	unsigned cyan;
	unsigned magenta;
	unsigned yellow;
	unsigned black;
	JDIMENSION x;

	/* Each pixel by the file's convention. */
	for (x = 0; x < cinfo->output_width; x++) {
		sample = row + (size_t)x * (size_t)cinfo->output_components;
		if (cinfo->saw_Adobe_marker) {
			/* Adobe's inverted CMYK. */
			cyan = sample[0];
			magenta = sample[1];
			yellow = sample[2];
			black = sample[3];
			out[x] = jpeg_image_pixel(cyan * black / 255U, magenta * black / 255U, yellow * black / 255U);
		} else {
			/* Plain CMYK. */
			cyan = 255U - sample[0];
			magenta = 255U - sample[1];
			yellow = 255U - sample[2];
			black = 255U - sample[3];
			out[x] = jpeg_image_pixel(cyan * black / 255U, magenta * black / 255U, yellow * black / 255U);
		}
	}
}

/* Makes an opaque pixel. */
static uint32_t
jpeg_image_pixel(
	unsigned red,
	unsigned green,
	unsigned blue)
{
	uint32_t pixel;

	/* Alpha, red, green, blue from the top byte down. */
	pixel = 0xff000000U | ((uint32_t)red << 16) | ((uint32_t)green << 8) | (uint32_t)blue;
	return pixel;
}

/* The libjpeg space whose bytes are the bitmap's pixels (alpha, red, green, blue from the top byte down) in memory. */
static J_COLOR_SPACE
jpeg_image_order(void)
{
	uint32_t probe;
	unsigned char first;

	/* The first byte in memory of an opaque black pixel: alpha first on a big-endian machine. */
	probe = jpeg_image_pixel(0, 0, 0);
	memcpy(&first, &probe, 1);
	if (first == 0xffU)
		return JCS_EXT_ARGB;
	return JCS_EXT_BGRA;
}
