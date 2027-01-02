/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The image XObjects of libpdf's reader: an image stream decoded into
 * RGBA pixels for the display list.  Samples are in the colour spaces of
 * space.c, or index a palette of colours in one of them.
 */

#include <errno.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>

#include <pdf.h>

#include "internal.h"

/* The most pixels an image is enlarged to for a mask finer than itself (a 400 dpi A4 page's). */
#define PDF_IMAGE_MASKED_MAX ((size_t)16 * 1024 * 1024)

/* The converted colours kept for one image; a power of two, so that a hash's low bits name a slot. */
#define PDF_IMAGE_COLOR_SLOTS 4096

/*
 * The colour space of an image's samples.
 *
 * components is how many values a sample has.  An indexed space has one, an
 * index into its palette of RGB colours (palette_count entries), and space
 * is then the space the entries were given in; otherwise space is the
 * samples' own.
 */
struct pdf_image_space {
	struct pdf_color_space space;
	int components;
	int indexed;
	unsigned char palette[256 * 3];
	size_t palette_count;
};

/*
 * The colours an image has already converted from a tint or a Lab space,
 * found by their samples, one byte a component.  A slot holds the last
 * colour whose samples fell into it.
 */
struct image_colors {
	unsigned char used[PDF_IMAGE_COLOR_SLOTS];
	unsigned char keys[PDF_IMAGE_COLOR_SLOTS][PDF_SPACE_COMPONENTS_MAX];
	unsigned char rgb[PDF_IMAGE_COLOR_SLOTS][3];
};

/*
 * What turns one image's rows of samples into pixels: its space, the bits
 * of a sample, the decode ranges, and the colours already converted (NULL
 * when the samples need no conversion of their own).  When keyed, a pixel
 * whose samples as read all lie from key_low to key_high is left clear.
 * flags gets PDF_DISPLAY_SKIPPED when a colour is only approximated or a
 * range of samples cannot be left out.
 */
struct image_converter {
	struct pdf_document *document;
	struct pdf_image_space space;
	int bits;
	double minimum[PDF_SPACE_COMPONENTS_MAX];
	double maximum[PDF_SPACE_COMPONENTS_MAX];
	struct image_colors *colors;
	int keyed;
	unsigned char key_low[PDF_SPACE_COMPONENTS_MAX];
	unsigned char key_high[PDF_SPACE_COMPONENTS_MAX];
	unsigned *flags;
};

/*
 * The error manager of a JPEG decoding: libjpeg's, whose exit jumps back to
 * the decoder instead of ending the program.
 */
struct pdf_jpeg_error {
	struct jpeg_error_mgr manager;
	jmp_buf back;
};

static int decode_image(struct pdf_document *document, const struct pdf_object *stream, const double fill[3], int with_mask, unsigned char **pixels, size_t *width, size_t *height, int *interpolate, unsigned *flags);
static int read_size(struct pdf_document *document, const struct pdf_object *stream, size_t *width, size_t *height);
static int read_space(struct pdf_document *document, struct pdf_object *object, struct pdf_image_space *result, unsigned *flags);
static int read_base(struct pdf_document *document, struct pdf_object *object, struct pdf_color_space *space);
static int read_indexed(struct pdf_document *document, const struct pdf_object *array, struct pdf_image_space *result, unsigned *flags);
static int read_palette(struct pdf_document *document, const struct pdf_object *lookup, struct pdf_image_space *result, unsigned *flags);
static int decode_samples(struct pdf_document *document, const struct pdf_object *stream, const unsigned char *data, size_t size, size_t width, size_t height, unsigned char *pixels, unsigned *flags);
static int open_converter(struct pdf_document *document, const struct pdf_object *stream, int bits, unsigned *flags, struct image_converter *converter);
static int read_key(const struct pdf_object *stream, struct image_converter *converter);
static int find_key(struct pdf_document *document, const struct pdf_object *stream, struct pdf_object **key);
static void convert_row(struct image_converter *converter, const unsigned char *data, size_t size, size_t bit, size_t width, unsigned char *pixels);
static void close_converter(struct image_converter *converter);
static void decode_values(const struct image_converter *converter, const unsigned char *samples, double *values);
static void store_converted(struct image_converter *converter, const unsigned char *samples, unsigned char *pixel);
static int decode_stencil(struct pdf_document *document, const struct pdf_object *stream, const unsigned char *data, size_t size, size_t width, size_t height, const double fill[3], unsigned char *pixels);
static int decode_dct(struct pdf_document *document, const struct pdf_object *stream, const unsigned char *data, size_t size, size_t width, size_t height, unsigned char *pixels, unsigned *flags);
static int decode_jpeg(const unsigned char *data, size_t size, size_t width, size_t height, unsigned char *pixels, struct image_converter *converter, unsigned *flags);
static void jpeg_exit(j_common_ptr cinfo);
static void jpeg_message(j_common_ptr cinfo);
static void store_color(const struct pdf_image_space *space, const double *values, unsigned char *pixel);
static unsigned read_sample(const unsigned char *data, size_t size, size_t bit_offset, int bits);
static void default_range(const struct pdf_color_space *space, int component, double *minimum, double *maximum);
static int read_decode(struct pdf_document *document, const struct pdf_object *stream, const struct pdf_image_space *space, int bits, double *minimum, double *maximum);
static int apply_mask(struct pdf_document *document, const struct pdf_object *stream, size_t *width, size_t *height, unsigned char **pixels);
static void grow_pixels(size_t *width, size_t *height, size_t mask_width, size_t mask_height, unsigned char **pixels);
static int read_boolean(struct pdf_document *document, const struct pdf_object *stream, const char *key, int *value);
static unsigned char to_byte(double value);

/*
 * Decodes an image XObject into RGBA pixels (malloc'd, the caller frees).
 *
 * fill is the fill colour a stencil mask paints in.  flags gets
 * PDF_DISPLAY_SKIPPED when a part of the image (a colour-key mask that cannot
 * be applied, a mask that cannot be read) is left out while the image itself
 * is drawn, or when a colour is only approximated.  width and height are the
 * pixels' size, which a mask finer than the image enlarges.
 */
int
pdf_image_decode(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const double fill[3],
	unsigned char **pixels,
	size_t *width,
	size_t *height,
	int *interpolate,
	unsigned *flags)
{
	int error;

	/* Decodes the image with its soft mask. */
	error = decode_image(document, stream, fill, 1, pixels, width, height, interpolate, flags);
	if (error != 0)
		return error;

	/* Succeeded: the image's pixels. */
	return 0;
}

/*
 * Decodes an image, with its mask when asked to (a mask's own mask is
 * never read, so a mask that names itself ends).
 */
static int
decode_image(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const double fill[3],
	int with_mask,
	unsigned char **pixels,
	size_t *width,
	size_t *height,
	int *interpolate,
	unsigned *flags)
{
	const unsigned char *data;
	unsigned char *owned;
	unsigned char *created;
	size_t size;
	int stencil;
	int dct;
	int error;

	/* Reads the size, which bounds everything else. */
	error = read_size(document, stream, width, height);
	if (error != 0)
		return error;

	/* Reads whether to smooth the image when it is scaled. */
	error = read_boolean(document, stream, "Interpolate", interpolate);
	if (error != 0)
		return error;

	/* Allocates the pixels; the size check keeps the product within the limit. */
	created = malloc(*width * *height * 4);
	if (created == NULL)
		return ENOMEM;

	/* Decodes the stream's filters, leaving a JPEG for libjpeg. */
	error = pdf_filter_decode(document, stream, 1, &data, &size, &owned, &dct);
	if (error != 0) {
		free(created);
		return error;
	}

	/* Reads whether the image is a stencil mask. */
	error = read_boolean(document, stream, "ImageMask", &stencil);
	if (error != 0) {
		free(owned);
		free(created);
		return error;
	}

	/* Decodes the samples: a JPEG, a stencil or ordinary samples. */
	if (dct) {
		error = decode_dct(document, stream, data, size, *width, *height, created, flags);
	} else if (stencil) {
		error = decode_stencil(document, stream, data, size, *width, *height, fill, created);
	} else {
		error = decode_samples(document, stream, data, size, *width, *height, created, flags);
	}

	/* The decoded bytes are not needed any more; a failed decode frees its pixels. */
	free(owned);
	if (error != 0) {
		free(created);
		return error;
	}

	/* Applies the mask, whose failure leaves the image opaque. */
	if (with_mask) {
		error = apply_mask(document, stream, width, height, &created);
		if (error != 0)
			*flags |= PDF_DISPLAY_SKIPPED;
	}

	/* Succeeded: the image's pixels. */
	*pixels = created;
	return 0;
}

/* Reads an image's width and height, which must be positive and within the limits. */
static int
read_size(
	struct pdf_document *document,
	const struct pdf_object *stream,
	size_t *width,
	size_t *height)
{
	struct pdf_object *value;
	int error;

	/* Reads the width. */
	error = pdf_reader_resolve_key(document, stream, "Width", &value);
	if (error != 0)
		return error;
	if (value->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	if (value->integer < 1 || value->integer > PDF_IMAGE_SIDE_MAX)
		return PDF_EFORMAT;
	*width = (size_t)value->integer;

	/* Reads the height. */
	error = pdf_reader_resolve_key(document, stream, "Height", &value);
	if (error != 0)
		return error;
	if (value->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	if (value->integer < 1 || value->integer > PDF_IMAGE_SIDE_MAX)
		return PDF_EFORMAT;
	*height = (size_t)value->integer;

	/* Refuses an image with more pixels than one display list holds. */
	if (*width * *height > PDF_DISPLAY_PIXELS_MAX)
		return ENOMEM;

	/* Succeeded: the size is usable. */
	return 0;
}

/*
 * Reads an image's colour space: an indexed space with its palette, or a
 * space the samples are the values of.
 */
static int
read_space(
	struct pdf_document *document,
	struct pdf_object *object,
	struct pdf_image_space *result,
	unsigned *flags)
{
	struct pdf_object *family;
	int indexed;
	int error;

	/* Nothing is read yet. */
	memset(result, 0, sizeof(*result));

	/* An array whose family is Indexed, or I, is an indexed space. */
	indexed = 0;
	if (object->type == PDF_OBJECT_ARRAY && object->count != 0) {
		error = pdf_reader_resolve(document, object->values[0], &family);
		if (error != 0)
			return error;
		indexed = pdf_object_is_name(family, "Indexed");
		if (indexed == 0)
			indexed = pdf_object_is_name(family, "I");
	}

	/* Reads the indexed space with its palette, or the samples' own space. */
	if (indexed) {
		error = read_indexed(document, object, result, flags);
	} else {
		error = read_base(document, object, &result->space);
		result->components = result->space.components;
	}

	/* Reports why the space cannot be read. */
	if (error != 0)
		return error;

	/* Succeeded: result is the samples' space. */
	return 0;
}

/* Reads a space that is not indexed, with the inline images' abbreviations of the device spaces' names. */
static int
read_base(
	struct pdf_document *document,
	struct pdf_object *object,
	struct pdf_color_space *space)
{
	int components;
	int is_name;
	int error;

	/* An abbreviation names a device space by its components. */
	components = 0;
	is_name = pdf_object_is_name(object, "G");
	if (is_name)
		components = 1;
	is_name = pdf_object_is_name(object, "RGB");
	if (is_name)
		components = 3;
	is_name = pdf_object_is_name(object, "CMYK");
	if (is_name)
		components = 4;

	/* Makes that device space, or reads any other space as the content's colours are. */
	if (components != 0) {
		pdf_space_device(components, space);
	} else {
		error = pdf_space_read(document, object, space);
		if (error != 0)
			return error;
	}

	/* Succeeded: space is the space. */
	return 0;
}

/*
 * Reads an indexed space: its base space, its highest index and its palette.
 * A base that is itself indexed is not a space read_base reads, so spaces are
 * never nested.
 */
static int
read_indexed(
	struct pdf_document *document,
	const struct pdf_object *array,
	struct pdf_image_space *result,
	unsigned *flags)
{
	struct pdf_object *base;
	struct pdf_object *highest;
	struct pdf_object *lookup;
	int error;

	/* The family, the base space, the highest index and the palette. */
	if (array->count < 4)
		return PDF_EFORMAT;

	/* Reads the base space the entries are given in. */
	error = pdf_reader_resolve(document, array->values[1], &base);
	if (error != 0)
		return error;
	error = read_base(document, base, &result->space);
	if (error != 0)
		return error;

	/* The highest index. */
	error = pdf_reader_resolve(document, array->values[2], &highest);
	if (error != 0)
		return error;
	if (highest->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	if (highest->integer < 0 || highest->integer > 255)
		return PDF_EFORMAT;

	/* A sample is one value, which chooses an entry. */
	result->components = 1;
	result->indexed = 1;
	result->palette_count = (size_t)highest->integer + 1;

	/* Reads the entries' colours. */
	error = pdf_reader_resolve(document, array->values[3], &lookup);
	if (error != 0)
		return error;
	error = read_palette(document, lookup, result, flags);
	if (error != 0)
		return error;

	/* Succeeded: result is the indexed space. */
	return 0;
}

/*
 * Reads an indexed space's palette from a string or a stream, a byte for
 * each component of the base space in each entry, and converts each entry to
 * RGB.  A byte the palette is short of is 0.
 */
static int
read_palette(
	struct pdf_document *document,
	const struct pdf_object *lookup,
	struct pdf_image_space *result,
	unsigned *flags)
{
	const unsigned char *data;
	unsigned char *owned;
	double values[PDF_SPACE_COMPONENTS_MAX];
	double rgb[3];
	double minimum;
	double maximum;
	size_t components;
	size_t component;
	size_t offset;
	size_t entry;
	size_t size;
	unsigned byte;
	int dct;
	int error;

	/* The palette's bytes: a string's, or a stream's decoded ones. */
	owned = NULL;
	if (lookup->type == PDF_OBJECT_STRING) {
		data = lookup->bytes;
		size = lookup->length;
	} else if (lookup->type == PDF_OBJECT_STREAM) {
		error = pdf_filter_decode(document, lookup, 0, &data, &size, &owned, &dct);
		if (error != 0)
			return error;
	} else {
		return PDF_EFORMAT;
	}

	/* Converts each entry once, so that a pixel only looks its colour up. */
	components = (size_t)result->space.components;
	for (entry = 0; entry < result->palette_count; entry++) {
		/* The entry's bytes, spread over the base space's ranges. */
		for (component = 0; component < components; component++) {
			offset = entry * components + component;
			byte = 0;
			if (offset < size)
				byte = data[offset];
			default_range(&result->space, (int)component, &minimum, &maximum);
			values[component] = minimum + (double)byte * (maximum - minimum) / 255.0;
		}

		/* The entry's colour, which may be only an approximation. */
		error = pdf_space_rgb(document, &result->space, values, rgb);
		if (error != 0)
			*flags |= PDF_DISPLAY_SKIPPED;
		result->palette[entry * 3] = to_byte(rgb[0]);
		result->palette[entry * 3 + 1] = to_byte(rgb[1]);
		result->palette[entry * 3 + 2] = to_byte(rgb[2]);
	}

	/* Succeeded: the palette holds the entries' colours. */
	free(owned);
	return 0;
}

/* Decodes an image's ordinary samples into opaque RGBA pixels. */
static int
decode_samples(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const unsigned char *data,
	size_t size,
	size_t width,
	size_t height,
	unsigned char *pixels,
	unsigned *flags)
{
	struct image_converter converter;
	struct pdf_object *bits_object;
	size_t row_bits;
	size_t y;
	int bits;
	int error;

	/* Reads the bits a sample takes. */
	error = pdf_reader_resolve_key(document, stream, "BitsPerComponent", &bits_object);
	if (error != 0)
		return error;

	/* Refuses a sample size that is not a whole bit count PDF allows. */
	bits = 0;
	if (bits_object->type == PDF_OBJECT_INTEGER && bits_object->integer <= 16)
		bits = (int)bits_object->integer;
	if (bits != 1 &&
	    bits != 2 &&
	    bits != 4 &&
	    bits != 8 &&
	    bits != 16)
		return PDF_EFORMAT;

	/* Reads how the samples become colours. */
	error = open_converter(document, stream, bits, flags, &converter);
	if (error != 0)
		return error;

	/* Converts each row of samples, which starts on a byte. */
	row_bits = ((width * (size_t)converter.space.components * (size_t)bits + 7) / 8) * 8;
	for (y = 0; y < height; y++)
		convert_row(&converter, data, size, y * row_bits, width, pixels + y * width * 4);

	/* Succeeded: the pixels are the image's. */
	close_converter(&converter);
	return 0;
}

/*
 * Reads what turns an image's samples of some bits into pixels: its
 * /ColorSpace, its /Decode and the range of samples its /Mask leaves out.
 * The caller closes the converter when this succeeds.
 */
static int
open_converter(
	struct pdf_document *document,
	const struct pdf_object *stream,
	int bits,
	unsigned *flags,
	struct image_converter *converter)
{
	struct pdf_object *space_object;
	int converted;
	int error;

	/* Starts with no colour converted. */
	memset(converter, 0, sizeof(*converter));
	converter->document = document;
	converter->bits = bits;
	converter->flags = flags;

	/* Reads the colour space. */
	error = pdf_reader_resolve_key(document, stream, "ColorSpace", &space_object);
	if (error != 0)
		return error;
	error = read_space(document, space_object, &converter->space, flags);
	if (error != 0)
		return error;

	/* Reads the decode ranges. */
	error = read_decode(document, stream, &converter->space, bits, converter->minimum, converter->maximum);
	if (error != 0)
		return error;

	/* Reads the range of samples the mask leaves out. */
	error = read_key(stream, converter);
	if (error != 0)
		return error;

	/* Only a tint's or a Lab's samples are converted as they come; a palette's entries were converted with it. */
	converted = 0;
	if (converter->space.space.kind == PDF_SPACE_TINT)
		converted = 1;
	if (converter->space.space.kind == PDF_SPACE_LAB)
		converted = 1;
	if (converter->space.indexed)
		converted = 0;

	/* Makes the room to keep the converted colours. */
	if (converted) {
		converter->colors = calloc(1, sizeof(*converter->colors));
		if (converter->colors == NULL)
			return ENOMEM;
	}

	/* Succeeded: the converter can convert rows. */
	return 0;
}

/*
 * Reads the range of samples a /Mask array leaves out, a least and a greatest
 * number for each component, compared with the samples as they are read.  An
 * array that is not such numbers keys nothing, and the page says so.
 */
static int
read_key(
	const struct pdf_object *stream,
	struct image_converter *converter)
{
	struct pdf_object *key;
	struct pdf_object *element;
	long numbers[PDF_SPACE_COMPONENTS_MAX * 2];
	long low;
	long high;
	size_t count;
	size_t index;
	int component;
	int sound;
	int error;

	/* Finds the array, when the image's mask is one. */
	error = find_key(converter->document, stream, &key);
	if (error != 0)
		return error;
	if (key == NULL)
		return 0;

	/* Two numbers a component, and a space never has more components than the arrays hold. */
	count = (size_t)converter->space.components * 2;
	sound = 0;
	if (key->count == count)
		sound = 1;

	/* Reads the numbers; each is an integer a sample of 16 bits can be. */
	for (index = 0;
	     sound && index < count;
	     index++) {
		error = pdf_reader_resolve(converter->document, key->values[index], &element);
		if (error != 0)
			return error;

		/* Refuses what is not such an integer. */
		if (element->type != PDF_OBJECT_INTEGER) {
			sound = 0;
		} else if (element->integer < 0 || element->integer > 65535) {
			sound = 0;
		} else {
			numbers[index] = element->integer;
		}
	}

	/* Each pair is the least and then the greatest. */
	for (index = 0;
	     sound && index < count;
	     index += 2) {
		if (numbers[index] > numbers[index + 1])
			sound = 0;
	}

	/* An array that is not sound leaves the whole image painted. */
	if (!sound) {
		*converter->flags |= PDF_DISPLAY_SKIPPED;
		return 0;
	}

	/* Keeps each range in the bytes the samples are read as. */
	for (component = 0; component < converter->space.components; component++) {
		low = numbers[component * 2];
		high = numbers[component * 2 + 1];

		/* A 16-bit sample is read as its high byte. */
		if (converter->bits == 16) {
			low >>= 8;
			high >>= 8;
		}

		/* A range that starts past the highest byte holds no sample; one that ends past it stops there. */
		if (low > 255) {
			low = 255;
			high = 0;
		} else if (high > 255) {
			high = 255;
		}
		converter->key_low[component] = (unsigned char)low;
		converter->key_high[component] = (unsigned char)high;
	}

	/* Succeeded: the samples in these ranges are left out. */
	converter->keyed = 1;
	return 0;
}

/*
 * Gives the array of ranges an image's /Mask is, when it is the mask in
 * force: NULL with a soft mask stream, or without such an array.
 */
static int
find_key(
	struct pdf_document *document,
	const struct pdf_object *stream,
	struct pdf_object **key)
{
	struct pdf_object *mask;
	int error;

	/* No array until one is found. */
	*key = NULL;

	/* A soft mask takes the place of /Mask. */
	error = pdf_reader_resolve_key(document, stream, "SMask", &mask);
	if (error != 0)
		return error;
	if (mask->type == PDF_OBJECT_STREAM)
		return 0;

	/* Reads /Mask, which is a range of samples only as an array. */
	error = pdf_reader_resolve_key(document, stream, "Mask", &mask);
	if (error != 0)
		return error;
	if (mask->type == PDF_OBJECT_ARRAY)
		*key = mask;

	/* Succeeded: key is the array, or NULL. */
	return 0;
}

/* Converts one row of samples, starting at a bit of the data, into RGBA pixels, clear where the samples are keyed. */
static void
convert_row(
	struct image_converter *converter,
	const unsigned char *data,
	size_t size,
	size_t bit,
	size_t width,
	unsigned char *pixels)
{
	unsigned char samples[PDF_SPACE_COMPONENTS_MAX];
	double values[PDF_SPACE_COMPONENTS_MAX];
	unsigned char *pixel;
	size_t x;
	int component;
	int inside;

	/* Takes each pixel's samples in turn; a sample is at most 8 bits as read. */
	for (x = 0; x < width; x++) {
		for (component = 0; component < converter->space.components; component++) {
			samples[component] = (unsigned char)read_sample(data, size, bit, converter->bits);
			bit += (size_t)converter->bits;
		}

		/* Tells whether every sample lies in the ranges left out. */
		inside = converter->keyed;
		for (component = 0;
		     inside && component < converter->space.components;
		     component++) {
			if (samples[component] < converter->key_low[component])
				inside = 0;
			if (samples[component] > converter->key_high[component])
				inside = 0;
		}

		/* A pixel left out is clear, and its colour is not computed. */
		pixel = pixels + x * 4;
		if (inside) {
			memset(pixel, 0, 4);
			continue;
		}

		/* The pixel in RGB, by the kept colours or from the decoded values. */
		if (converter->colors != NULL) {
			store_converted(converter, samples, pixel);
		} else {
			decode_values(converter, samples, values);
			store_color(&converter->space, values, pixel);
		}

		/* A painted pixel is opaque. */
		pixel[3] = 255;
	}
}

/* Frees what a converter holds. */
static void
close_converter(
	struct image_converter *converter)
{
	/* The converted colours. */
	free(converter->colors);
	converter->colors = NULL;
}

/* Maps a pixel's samples through the decode ranges into the space's values. */
static void
decode_values(
	const struct image_converter *converter,
	const unsigned char *samples,
	double *values)
{
	double top;
	int component;

	/* The highest sample as read: a 16-bit one keeps its high byte. */
	top = (double)((1UL << converter->bits) - 1);
	if (converter->bits == 16)
		top = 255.0;

	/* Spreads each sample over its range. */
	for (component = 0; component < converter->space.components; component++)
		values[component] = converter->minimum[component] + (double)samples[component] * (converter->maximum[component] - converter->minimum[component]) / top;
}

/*
 * Stores the colour of a pixel's samples in a tint or a Lab space as RGB
 * bytes.  An image repeats the same samples, and computing a space's
 * function for each pixel is costly, so each colour converted is kept and
 * copied when its samples come again.
 */
static void
store_converted(
	struct image_converter *converter,
	const unsigned char *samples,
	unsigned char *pixel)
{
	struct image_colors *colors;
	double values[PDF_SPACE_COMPONENTS_MAX];
	double rgb[3];
	size_t components;
	size_t component;
	unsigned hash;
	unsigned slot;
	int differs;
	int error;

	/* The slot the samples fall into; one component's samples each have their own. */
	colors = converter->colors;
	components = (size_t)converter->space.components;
	hash = 0;
	for (component = 0; component < components; component++)
		hash = hash * 31U + samples[component];
	slot = hash & (PDF_IMAGE_COLOR_SLOTS - 1U);

	/* Tells whether the slot holds these samples' colour. */
	differs = 1;
	if (colors->used[slot])
		differs = memcmp(colors->keys[slot], samples, components);

	/* A colour not kept is converted, possibly approximated, and takes the slot. */
	if (differs != 0) {
		decode_values(converter, samples, values);
		error = pdf_space_rgb(converter->document, &converter->space.space, values, rgb);
		if (error != 0)
			*converter->flags |= PDF_DISPLAY_SKIPPED;
		memcpy(colors->keys[slot], samples, components);
		colors->rgb[slot][0] = to_byte(rgb[0]);
		colors->rgb[slot][1] = to_byte(rgb[1]);
		colors->rgb[slot][2] = to_byte(rgb[2]);
		colors->used[slot] = 1;
	}

	/* The kept colour is the pixel's. */
	pixel[0] = colors->rgb[slot][0];
	pixel[1] = colors->rgb[slot][1];
	pixel[2] = colors->rgb[slot][2];
}

/* Decodes a stencil mask: painted samples in the fill colour, the others clear. */
static int
decode_stencil(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const unsigned char *data,
	size_t size,
	size_t width,
	size_t height,
	const double fill[3],
	unsigned char *pixels)
{
	struct pdf_object *decode;
	struct pdf_object *first;
	unsigned painted_value;
	unsigned sample;
	size_t row_bits;
	size_t x;
	size_t y;
	unsigned char *pixel;
	int error;

	/* A sample of 0 paints, unless the decode array is [1 0]. */
	painted_value = 0;
	error = pdf_reader_resolve_key(document, stream, "Decode", &decode);
	if (error != 0)
		return error;
	if (decode->type == PDF_OBJECT_ARRAY && decode->count >= 1) {
		error = pdf_reader_resolve(document, decode->values[0], &first);
		if (error != 0)
			return error;
		if (first->type == PDF_OBJECT_INTEGER && first->integer == 1)
			painted_value = 1;
	}

	/* Paints each sample, one bit each, rows starting on a byte. */
	row_bits = ((width + 7) / 8) * 8;
	for (y = 0; y < height; y++) {
		for (x = 0; x < width; x++) {
			sample = read_sample(data, size, y * row_bits + x, 1);
			pixel = pixels + (y * width + x) * 4;
			pixel[0] = to_byte(fill[0]);
			pixel[1] = to_byte(fill[1]);
			pixel[2] = to_byte(fill[2]);
			pixel[3] = 0;
			if (sample == painted_value)
				pixel[3] = 255;
		}
	}

	/* Succeeded: the mask is drawn in the fill colour. */
	return 0;
}

/*
 * Decodes a JPEG image.  Its samples go through the image's colour space
 * when that space is a palette, inks or Lab, or is gray or RGB with a range
 * of samples left out; any other space, and one that cannot be read, leaves
 * the colours to the JPEG's own components.
 */
static int
decode_dct(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const unsigned char *data,
	size_t size,
	size_t width,
	size_t height,
	unsigned char *pixels,
	unsigned *flags)
{
	struct image_converter converter;
	struct image_converter *through;
	struct pdf_object *key;
	unsigned converter_flags;
	int opened;
	int error;

	/* Reads the image's space; what reading it approximates counts only when the space is used. */
	converter_flags = 0;
	opened = open_converter(document, stream, 8, &converter_flags, &converter);
	if (opened == ENOMEM)
		return ENOMEM;

	/*
	 * Only a palette, inks and Lab change what a JPEG's samples mean; a gray
	 * or RGB space is used when a range of samples is left out.
	 */
	through = NULL;
	if (opened == 0) {
		if (converter.space.indexed ||
		    converter.space.space.kind == PDF_SPACE_TINT ||
		    converter.space.space.kind == PDF_SPACE_LAB) {
			through = &converter;
		} else if (converter.keyed &&
			   (converter.space.space.kind == PDF_SPACE_GRAY ||
			    converter.space.space.kind == PDF_SPACE_RGB)) {
			through = &converter;
		}
	}

	/* A range of samples that cannot be compared is painted, and the page says so. */
	if (through == NULL) {
		error = find_key(document, stream, &key);
		if (error != 0 || key != NULL)
			*flags |= PDF_DISPLAY_SKIPPED;
	}

	/* Decodes the JPEG; its error exit returns from there, so the space is still freed here. */
	error = decode_jpeg(data, size, width, height, pixels, through, flags);

	/* Frees what the space holds. */
	if (opened == 0)
		close_converter(&converter);

	/* Reports why the JPEG could not be decoded. */
	if (error != 0)
		return error;

	/* Succeeded: the pixels are the image's. */
	return 0;
}

/*
 * Decodes a JPEG into opaque RGBA pixels of the image's size.
 *
 * A JPEG of another size than the image's dictionary says is malformed.
 * With a converter, each row of samples goes through the image's space; one
 * with another count of components than the JPEG is not used, and flags gets
 * PDF_DISPLAY_SKIPPED.  Without one, CMYK is made RGB as Adobe's files store
 * it (inverted) or plainly.
 */
static int
decode_jpeg(
	const unsigned char *data,
	size_t size,
	size_t width,
	size_t height,
	unsigned char *pixels,
	struct image_converter *converter,
	unsigned *flags)
{
	struct jpeg_decompress_struct cinfo;
	struct pdf_jpeg_error error;
	JSAMPLE *volatile row;
	JSAMPROW rows[1];
	const JSAMPLE *sample;
	unsigned char *pixel;
	unsigned cyan;
	unsigned magenta;
	unsigned yellow;
	unsigned black;
	size_t line;
	size_t x;
	int converted;
	int jumped;

	/* Sets up the error manager, whose exit comes back here with everything freed. */
	row = NULL;
	memset(&cinfo, 0, sizeof(cinfo));
	cinfo.err = jpeg_std_error(&error.manager);
	error.manager.error_exit = jpeg_exit;
	error.manager.output_message = jpeg_message;
	jumped = setjmp(error.back);
	if (jumped != 0) {
		jpeg_destroy_decompress(&cinfo);
		free(row);
		return PDF_EFORMAT;
	}

	/* Reads the header from the bytes. */
	jpeg_create_decompress(&cinfo);
	jpeg_mem_src(&cinfo, data, (unsigned long)size);
	jpeg_read_header(&cinfo, TRUE);

	/* Refuses a size other than the image's, before anything is decoded. */
	if ((size_t)cinfo.image_width != width || (size_t)cinfo.image_height != height) {
		jpeg_destroy_decompress(&cinfo);
		return PDF_EFORMAT;
	}

	/* Asks for gray, RGB or CMYK as the file has it. */
	if (cinfo.jpeg_color_space == JCS_CMYK || cinfo.jpeg_color_space == JCS_YCCK) {
		cinfo.out_color_space = JCS_CMYK;
	} else if (cinfo.num_components == 1) {
		cinfo.out_color_space = JCS_GRAYSCALE;
	} else {
		cinfo.out_color_space = JCS_RGB;
	}

	/* Starts decoding, at the header's size. */
	jpeg_start_decompress(&cinfo);

	/*
	 * The samples go through the image's space when it takes as many values
	 * as the JPEG has components; otherwise the JPEG's own colours are
	 * drawn, and the page says they are approximated.
	 */
	converted = 0;
	if (converter != NULL) {
		if (converter->space.components == cinfo.output_components) {
			converted = 1;
		} else {
			*flags |= PDF_DISPLAY_SKIPPED;
		}
	}

	/* Allocates one row of samples. */
	row = malloc(width * (size_t)cinfo.output_components);
	if (row == NULL) {
		jpeg_destroy_decompress(&cinfo);
		return ENOMEM;
	}

	/* Converts each row into pixels. */
	for (line = 0; line < height; line++) {
		rows[0] = row;
		jpeg_read_scanlines(&cinfo, rows, 1);

		/*
		 * A row in the image's space takes the samples as they come: only
		 * /Decode says which way an ink runs, so four components are not
		 * turned around, Adobe's marker or not.
		 */
		if (converted) {
			convert_row(converter, row, width * (size_t)cinfo.output_components, 0, width, pixels + line * width * 4);
			continue;
		}

		/* Otherwise each pixel's colour is made from the JPEG's components. */
		for (x = 0; x < width; x++) {
			sample = row + x * (size_t)cinfo.output_components;
			pixel = pixels + (line * width + x) * 4;
			if (cinfo.out_color_space == JCS_GRAYSCALE) {
				/* Gray. */
				pixel[0] = sample[0];
				pixel[1] = sample[0];
				pixel[2] = sample[0];
			} else if (cinfo.out_color_space == JCS_RGB) {
				/* RGB. */
				pixel[0] = sample[0];
				pixel[1] = sample[1];
				pixel[2] = sample[2];
			} else {
				/* CMYK: Adobe's files store the channels inverted. */
				cyan = sample[0];
				magenta = sample[1];
				yellow = sample[2];
				black = sample[3];
				if (!cinfo.saw_Adobe_marker) {
					cyan = 255U - cyan;
					magenta = 255U - magenta;
					yellow = 255U - yellow;
					black = 255U - black;
				}

				/* The ink subtracted from white: each colour times the black's lightness. */
				pixel[0] = (unsigned char)(cyan * black / 255U);
				pixel[1] = (unsigned char)(magenta * black / 255U);
				pixel[2] = (unsigned char)(yellow * black / 255U);
			}

			/* A JPEG is opaque. */
			pixel[3] = 255;
		}
	}

	/* Ends the decoding. */
	jpeg_finish_decompress(&cinfo);
	jpeg_destroy_decompress(&cinfo);
	free(row);

	/* Adds what the image's space only approximated. */
	if (converted)
		*flags |= *converter->flags;

	/* Succeeded: the pixels are the JPEG's. */
	return 0;
}

/* libjpeg's error exit: back into the decoder. */
static void
jpeg_exit(
	j_common_ptr cinfo)
{
	struct pdf_jpeg_error *error;

	/* Jumps back without printing the message. */
	error = (struct pdf_jpeg_error *)cinfo->err;
	longjmp(error->back, 1);
}

/* libjpeg's warnings are not printed. */
static void
jpeg_message(
	j_common_ptr cinfo)
{
	/* A damaged JPEG still shows what could be decoded. */
	(void)cinfo;
}

/* Stores a palette index's or a device space's values as the RGB bytes of a pixel. */
static void
store_color(
	const struct pdf_image_space *space,
	const double *values,
	unsigned char *pixel)
{
	const unsigned char *entry;
	double position;
	double cyan;
	double magenta;
	double yellow;
	double black;
	size_t index;

	/* An index chooses the nearest entry, no further than the palette's ends. */
	if (space->indexed) {
		position = values[0] + 0.5;
		index = 0;
		if (position >= (double)space->palette_count) {
			index = space->palette_count - 1;
		} else if (position > 0.0) {
			index = (size_t)position;
		}

		/* The entry's colour is the pixel's. */
		entry = space->palette + index * 3;
		pixel[0] = entry[0];
		pixel[1] = entry[1];
		pixel[2] = entry[2];
		return;
	}

	/* Gray and RGB as they are; CMYK by the naive subtraction. */
	if (space->components == 1) {
		pixel[0] = to_byte(values[0]);
		pixel[1] = pixel[0];
		pixel[2] = pixel[0];
	} else if (space->components == 3) {
		pixel[0] = to_byte(values[0]);
		pixel[1] = to_byte(values[1]);
		pixel[2] = to_byte(values[2]);
	} else {
		cyan = values[0];
		magenta = values[1];
		yellow = values[2];
		black = values[3];
		pixel[0] = to_byte((1.0 - cyan) * (1.0 - black));
		pixel[1] = to_byte((1.0 - magenta) * (1.0 - black));
		pixel[2] = to_byte((1.0 - yellow) * (1.0 - black));
	}
}

/* Reads a sample of some bits at a bit offset; a sample past the data is 0; 16 bits give the high byte's 8. */
static unsigned
read_sample(
	const unsigned char *data,
	size_t size,
	size_t bit_offset,
	int bits)
{
	size_t byte;
	unsigned shift;
	unsigned value;

	/* A whole byte, or the high byte of two. */
	byte = bit_offset / 8;
	if (byte >= size)
		return 0;
	if (bits == 8)
		return data[byte];
	if (bits == 16)
		return data[byte];

	/* A part of a byte, from its high bits down. */
	shift = (unsigned)(8 - (int)(bit_offset % 8) - bits);
	value = ((unsigned)data[byte] >> shift) & ((1U << bits) - 1U);

	/* Reports the sample. */
	return value;
}

/*
 * Reads an image's decode ranges, one pair a component, with the defaults
 * of its space (default_range, or [0 2^bits-1] for an index).
 *
 * The maxima are in the space's range; a 16-bit sample is read as 8 bits,
 * so the top of its range is 255 as for 8 bits.
 */
static int
read_decode(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const struct pdf_image_space *space,
	int bits,
	double *minimum,
	double *maximum)
{
	struct pdf_object *decode;
	double number;
	int component;
	int error;

	/* The defaults: an index goes over its samples' values, any other sample over its space's range. */
	for (component = 0; component < space->components; component++) {
		if (space->indexed) {
			minimum[component] = 0.0;
			maximum[component] = (double)((1UL << bits) - 1);
			if (bits == 16)
				maximum[component] = 255.0;
		} else {
			default_range(&space->space, component, &minimum[component], &maximum[component]);
		}
	}

	/* The stream's own ranges, when it has a complete array of numbers. */
	error = pdf_reader_resolve_key(document, stream, "Decode", &decode);
	if (error != 0)
		return error;
	if (decode->type != PDF_OBJECT_ARRAY)
		return 0;
	if (decode->count < (size_t)space->components * 2)
		return 0;

	/* Reads each pair; a pair that is not numbers keeps the default. */
	for (component = 0; component < space->components; component++) {
		error = pdf_object_number(decode->values[component * 2], &number);
		if (error != 0)
			continue;
		minimum[component] = number;
		error = pdf_object_number(decode->values[component * 2 + 1], &number);
		if (error != 0)
			continue;
		maximum[component] = number;
	}

	/* Succeeded: the ranges are known. */
	return 0;
}

/* Gives the range a component of a space goes over when nothing says otherwise. */
static void
default_range(
	const struct pdf_color_space *space,
	int component,
	double *minimum,
	double *maximum)
{
	/* From 0 to 1, in any space but Lab. */
	*minimum = 0.0;
	*maximum = 1.0;
	if (space->kind != PDF_SPACE_LAB)
		return;

	/* A Lab space's lightness goes to 100, and its a and b over their own ranges. */
	if (component == 0) {
		*maximum = 100.0;
	} else if (component == 1) {
		*minimum = space->lab_range[0];
		*maximum = space->lab_range[1];
	} else {
		*minimum = space->lab_range[2];
		*maximum = space->lab_range[3];
	}
}

/*
 * Replaces the pixels' alpha with an image's mask: its soft mask (/SMask), a
 * gray image, or without one the stencil /Mask names, whose painted samples
 * show the image.  A mask finer than the image enlarges the pixels first, so
 * that its shape is kept.
 */
static int
apply_mask(
	struct pdf_document *document,
	const struct pdf_object *stream,
	size_t *width,
	size_t *height,
	unsigned char **pixels)
{
	struct pdf_object *mask;
	unsigned char *mask_pixels;
	size_t mask_width;
	size_t mask_height;
	size_t x;
	size_t y;
	size_t mask_x;
	size_t mask_y;
	size_t channel;
	int mask_interpolate;
	unsigned mask_flags;
	double black[3];
	int error;

	/* The soft mask, whose gray lands in the red channel. */
	channel = 0;
	error = pdf_reader_resolve_key(document, stream, "SMask", &mask);
	if (error != 0)
		return error;

	/* Without one, the stencil mask, whose painted samples are in the alpha channel. */
	if (mask->type != PDF_OBJECT_STREAM) {
		channel = 3;
		error = pdf_reader_resolve_key(document, stream, "Mask", &mask);
		if (error != 0)
			return error;
	}

	/* A range of samples was applied as they were converted; without a mask stream the alpha stays. */
	if (mask->type != PDF_OBJECT_STREAM)
		return 0;

	/* Decodes the mask as an image of its own. */
	black[0] = 0.0;
	black[1] = 0.0;
	black[2] = 0.0;
	mask_flags = 0;
	error = decode_image(document, mask, black, 0, &mask_pixels, &mask_width, &mask_height, &mask_interpolate, &mask_flags);
	if (error != 0)
		return error;

	/* Enlarges the image to a finer mask. */
	grow_pixels(width, height, mask_width, mask_height, pixels);

	/* Takes each pixel's alpha from the nearest mask sample. */
	for (y = 0; y < *height; y++) {
		mask_y = y * mask_height / *height;
		for (x = 0; x < *width; x++) {
			mask_x = x * mask_width / *width;
			(*pixels)[(y * *width + x) * 4 + 3] = mask_pixels[(mask_y * mask_width + mask_x) * 4 + channel];
		}
	}

	/* The mask's own pixels are not needed any more. */
	free(mask_pixels);

	/* Succeeded: the alpha is the mask's. */
	return 0;
}

/*
 * Enlarges an image's pixels to the size of a finer mask, each new pixel the
 * nearest old one.  A mask too large for PDF_IMAGE_MASKED_MAX is halved
 * until it fits; an image that is no coarser than that, or that there is no
 * memory to enlarge, stays as it is.
 */
static void
grow_pixels(
	size_t *width,
	size_t *height,
	size_t mask_width,
	size_t mask_height,
	unsigned char **pixels)
{
	unsigned char *grown;
	size_t from;
	size_t x;
	size_t y;

	/* Halves a mask past the limit; its sides are within PDF_IMAGE_SIDE_MAX. */
	while (mask_width * mask_height > PDF_IMAGE_MASKED_MAX) {
		mask_width = (mask_width + 1) / 2;
		mask_height = (mask_height + 1) / 2;
	}

	/* Only a mask finer both ways enlarges the image. */
	if (mask_width < *width || mask_height < *height)
		return;
	if (mask_width == *width && mask_height == *height)
		return;

	/* Allocates the larger pixels. */
	grown = malloc(mask_width * mask_height * 4);
	if (grown == NULL)
		return;

	/* Copies the nearest pixel to each. */
	for (y = 0; y < mask_height; y++) {
		for (x = 0; x < mask_width; x++) {
			from = y * *height / mask_height * *width + x * *width / mask_width;
			memcpy(grown + (y * mask_width + x) * 4, *pixels + from * 4, 4);
		}
	}

	/* The larger pixels are the image's. */
	free(*pixels);
	*pixels = grown;
	*width = mask_width;
	*height = mask_height;
}

/* Reads a boolean key of a stream, false when absent. */
static int
read_boolean(
	struct pdf_document *document,
	const struct pdf_object *stream,
	const char *key,
	int *value)
{
	struct pdf_object *found;
	int error;

	/* Finds the key's value. */
	*value = 0;
	error = pdf_reader_resolve_key(document, stream, key, &found);
	if (error != 0)
		return error;

	/* Only a boolean says yes. */
	if (found->type == PDF_OBJECT_BOOLEAN)
		*value = found->boolean;

	/* Succeeded: value is the key's. */
	return 0;
}

/* Converts a colour value from 0..1 to a byte, clamped and rounded. */
static unsigned char
to_byte(
	double value)
{
	/* Clamps outside the range, NaN included. */
	if (!(value > 0.0))
		return 0;
	if (value >= 1.0)
		return 255;

	/* Rounds to the nearest step. */
	return (unsigned char)(value * 255.0 + 0.5);
}
