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
static void jpeg_image_flip(struct img_bitmap *bitmap, int orientation);
static void jpeg_image_reverse(uint32_t *pixels, size_t count);
static void jpeg_image_turn(struct img_bitmap *bitmap, const uint32_t *band, int width, int first, int count, int orientation);

/* The stored rows decoded at a time into a band before they are turned into a bitmap whose sides change places. */
#define JPEG_IMAGE_BAND		64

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
	uint32_t *volatile band;
	JSAMPROW rows[1];
	uint32_t *target;
	size_t stride;
	int orientation;
	int width;
	int height;
	int line;
	int jumped;
	int status;

	/* The orientation the picture is turned by as it is decoded. */
	orientation = img_jpeg_orientation(bytes, length);

	/* The error manager, whose exit comes back here with everything freed. */
	row = NULL;
	band = NULL;
	memset(bitmap, 0, sizeof(*bitmap));
	cinfo.err = jpeg_std_error(&error.pub);
	error.pub.error_exit = jpeg_image_exit;
	error.pub.output_message = jpeg_image_message;
	jumped = setjmp(error.back);
	if (jumped != 0) {
		jpeg_destroy_decompress(&cinfo);
		free(row);
		free(band);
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

	/*
	 * A bitmap of the picture's size (for 5 to 8 the sides change places),
	 * before the decoding: a size the browser does not take ends here, with
	 * nothing of the picture decoded.
	 */
	width = (int)cinfo.image_width;
	height = (int)cinfo.image_height;
	if (orientation >= 5 && orientation <= 8)
		status = img_bitmap_create(bitmap, height, width);
	else
		status = img_bitmap_create(bitmap, width, height);
	if (status != 0) {
		jpeg_destroy_decompress(&cinfo);
		return status;
	}

	/* The decoding, at the header's size. */
	jpeg_start_decompress(&cinfo);

	/* A band of stored rows when the sides change places, and a row of samples for CMYK. */
	if (orientation >= 5 && orientation <= 8)
		band = malloc((size_t)JPEG_IMAGE_BAND * (size_t)width * sizeof(uint32_t));
	if (cinfo.out_color_space == JCS_CMYK)
		row = malloc((size_t)width * (size_t)cinfo.output_components);
	if ((orientation >= 5 && orientation <= 8 && band == NULL) || (cinfo.out_color_space == JCS_CMYK && row == NULL)) {
		jpeg_destroy_decompress(&cinfo);
		free(row);
		free(band);
		img_bitmap_release(bitmap);
		return ENOMEM;
	}

	/* Each stored row into the bitmap, or into the band that is turned into it once full. */
	stride = (size_t)width;
	while (cinfo.output_scanline < cinfo.output_height) {
		line = (int)cinfo.output_scanline;
		if (band != NULL)
			target = band + (size_t)(line % JPEG_IMAGE_BAND) * stride;
		else
			target = bitmap->pixels + (size_t)line * stride;
		if (row == NULL) {
			rows[0] = (JSAMPROW)target;
			jpeg_read_scanlines(&cinfo, rows, 1);
		} else {
			rows[0] = row;
			jpeg_read_scanlines(&cinfo, rows, 1);
			jpeg_image_row(&cinfo, row, target);
		}
		if (band != NULL && (line % JPEG_IMAGE_BAND == JPEG_IMAGE_BAND - 1 || line + 1 == height))
			jpeg_image_turn(bitmap, band, width, line - line % JPEG_IMAGE_BAND, line % JPEG_IMAGE_BAND + 1, orientation);
	}

	/* The end of the image. */
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	free(row);
	free(band);

	/* Succeeded once mirrored or turned half round in place: the bitmap holds the image. */
	jpeg_image_flip(bitmap, orientation);
	return 0;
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
 * Mirrors a decoded bitmap in place by an EXIF orientation whose sides keep
 * their places: 2 mirrors it across, 3 turns it half round, 4 mirrors it down.
 * The others leave it as it is (5 to 8 are turned as they are decoded).
 */
static void
jpeg_image_flip(
	struct img_bitmap *bitmap,
	int orientation)
{
	uint32_t *top;
	uint32_t *bottom;
	uint32_t pixel;
	size_t width;
	size_t x;
	int y;

	/* Half round: every pixel in the reverse order. */
	width = (size_t)bitmap->width;
	if (orientation == 3) {
		jpeg_image_reverse(bitmap->pixels, width * (size_t)bitmap->height);
		return;
	}

	/* Across: each row reversed. */
	if (orientation == 2) {
		for (y = 0; y < bitmap->height; y++)
			jpeg_image_reverse(bitmap->pixels + (size_t)y * width, width);
		return;
	}

	/* Down: each row of the top half changes places with its row of the bottom half. */
	if (orientation == 4) {
		for (y = 0; y < bitmap->height / 2; y++) {
			top = bitmap->pixels + (size_t)y * width;
			bottom = bitmap->pixels + (size_t)(bitmap->height - 1 - y) * width;
			for (x = 0; x < width; x++) {
				pixel = top[x];
				top[x] = bottom[x];
				bottom[x] = pixel;
			}
		}
	}
}

/* Reverses the order of a run of pixels in place. */
static void
jpeg_image_reverse(
	uint32_t *pixels,
	size_t count)
{
	uint32_t pixel;
	size_t index;

	/* Each pixel of the first half with its mirror in the second. */
	for (index = 0; index < count / 2U; index++) {
		pixel = pixels[index];
		pixels[index] = pixels[count - 1U - index];
		pixels[count - 1U - index] = pixel;
	}
}

/*
 * Turns a band of count stored rows, the first of them stored row first, into
 * a bitmap whose sides change places by an EXIF orientation: 5 swaps rows and
 * columns, 6 turns them a quarter clockwise, 7 swaps them and turns them half
 * round, 8 turns them a quarter anticlockwise.  width is the stored width (the
 * bitmap's height).  A stored column of the band is a run of one turned row, so
 * the band's few rows are read across while each turned row is written along.
 */
static void
jpeg_image_turn(
	struct img_bitmap *bitmap,
	const uint32_t *band,
	int width,
	int first,
	int count,
	int orientation)
{
	uint32_t *out;
	ptrdiff_t start;
	ptrdiff_t step;
	int turned_y;
	int x;
	int index;

	/* Where a stored row lands in each turned row: from the left for 5 and 8, from the right for 6 and 7. */
	start = (ptrdiff_t)first;
	step = 1;
	if (orientation == 6 || orientation == 7) {
		start = (ptrdiff_t)bitmap->width - 1 - (ptrdiff_t)first;
		step = -1;
	}

	/* Each stored column into its turned row: top to bottom for 5 and 6, bottom to top for 7 and 8. */
	for (x = 0; x < width; x++) {
		turned_y = x;
		if (orientation == 7 || orientation == 8)
			turned_y = width - 1 - x;
		out = bitmap->pixels + (size_t)turned_y * (size_t)bitmap->width;
		for (index = 0; index < count; index++)
			out[start + (ptrdiff_t)index * step] = band[(size_t)index * (size_t)width + (size_t)x];
	}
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
