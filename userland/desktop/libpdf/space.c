/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The colour spaces of libpdf's reader the content's colours are read
 * in: the device spaces, the calibrated and ICC-based spaces read as the
 * device space of their component count, the Lab space, converted to RGB,
 * and the Separation and DeviceN spaces, whose inks go through a tint
 * function into one of those.
 *
 * A Separation space, and a DeviceN space of one ink, is shown by its
 * function (shading.c).  Where the function is not evaluated (a
 * PostScript calculator function, several inks, a broken function) the
 * inks are approximated by a gray.  Any other space is not read.
 */

#include <errno.h>
#include <math.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

static int read_device(const struct pdf_object *name, struct pdf_color_space *space);
static int read_profile(struct pdf_document *document, const struct pdf_object *array, struct pdf_color_space *space);
static int read_lab(struct pdf_document *document, const struct pdf_object *array, struct pdf_color_space *space);
static int read_tint(struct pdf_document *document, const struct pdf_object *array, int separation, struct pdf_color_space *space);
static int evaluate_tint(struct pdf_document *document, const struct pdf_color_space *space, const double *values, double rgb[3]);
static void approximate_rgb(const double *values, int components, double rgb[3]);
static void to_rgb(enum pdf_space_kind kind, const double lab_range[4], const double *values, double rgb[3]);
static void lab_to_rgb(const double lab_range[4], const double *values, double rgb[3]);
static double lab_cube(double value);
static double encode_srgb(double value);
static double clamp_range(double value, double low, double high);
static double clamp_unit(double value);

/*
 * Reads a colour space: a device space's name, or an array whose first
 * element names its family.
 *
 * Reports ENOTSUP for a space that is not read.  On any failure the
 * space is left PDF_SPACE_NONE.
 */
int
pdf_space_read(
	struct pdf_document *document,
	struct pdf_object *object,
	struct pdf_color_space *space)
{
	struct pdf_object *family;
	int is_name;
	int error;

	/* Until it is read, the space is one that cannot be. */
	memset(space, 0, sizeof(*space));

	/* A space given by its name alone is a device space. */
	if (object->type == PDF_OBJECT_NAME) {
		error = read_device(object, space);
		if (error != 0)
			return error;

		/* Succeeded: the device space. */
		return 0;
	}

	/* Any other space is an array whose first element names its family. */
	if (object->type != PDF_OBJECT_ARRAY)
		return PDF_EFORMAT;
	if (object->count == 0)
		return PDF_EFORMAT;
	error = pdf_reader_resolve(document, object->values[0], &family);
	if (error != 0)
		return error;

	/* The calibrated gray space is read as the device's. */
	is_name = pdf_object_is_name(family, "CalGray");
	if (is_name) {
		pdf_space_device(1, space);
		return 0;
	}

	/* The calibrated RGB space likewise. */
	is_name = pdf_object_is_name(family, "CalRGB");
	if (is_name) {
		pdf_space_device(3, space);
		return 0;
	}

	/* An ICC-based space is read by its profile's component count. */
	is_name = pdf_object_is_name(family, "ICCBased");
	if (is_name) {
		error = read_profile(document, object, space);
		if (error != 0)
			return error;

		/* Succeeded: the device space of the profile's count. */
		return 0;
	}

	/* The Lab space has its own conversion. */
	is_name = pdf_object_is_name(family, "Lab");
	if (is_name) {
		error = read_lab(document, object, space);
		if (error != 0)
			return error;

		/* Succeeded: the Lab space. */
		return 0;
	}

	/* A Separation space has one ink. */
	is_name = pdf_object_is_name(family, "Separation");
	if (is_name) {
		error = read_tint(document, object, 1, space);
		if (error != 0)
			return error;

		/* Succeeded: the tint space. */
		return 0;
	}

	/* A DeviceN space has as many inks as it names. */
	is_name = pdf_object_is_name(family, "DeviceN");
	if (is_name) {
		error = read_tint(document, object, 0, space);
		if (error != 0)
			return error;

		/* Succeeded: the tint space. */
		return 0;
	}

	/* What is left is a device space's name alone in an array. */
	if (object->count != 1)
		return ENOTSUP;
	error = read_device(family, space);
	if (error != 0)
		return error;

	/* Succeeded: the device space. */
	return 0;
}

/* Makes the device space of 1 (gray), 3 (RGB) or 4 (CMYK) components; another count is no space. */
void
pdf_space_device(
	int components,
	struct pdf_color_space *space)
{
	/* No space until the count is one a device space has. */
	memset(space, 0, sizeof(*space));

	/* The kind by the count. */
	if (components == 1) {
		space->kind = PDF_SPACE_GRAY;
		space->components = components;
	} else if (components == 3) {
		space->kind = PDF_SPACE_RGB;
		space->components = components;
	} else if (components == 4) {
		space->kind = PDF_SPACE_CMYK;
		space->components = components;
	}
}

/*
 * Gives a space's initial colour: black in the gray and RGB spaces and in
 * CMYK, every ink at full strength in a tint space, and in a Lab space
 * lightness 0 with a and b 0, or the end of their range nearest to 0.
 * values holds at least as many numbers as the space has components.
 */
void
pdf_space_initial(
	const struct pdf_color_space *space,
	double *values)
{
	double level;
	int index;

	/* Every component starts at 0, or at full ink. */
	level = 0.0;
	if (space->kind == PDF_SPACE_TINT)
		level = 1.0;
	for (index = 0; index < space->components; index++)
		values[index] = level;

	/* CMYK is black by its black ink alone. */
	if (space->kind == PDF_SPACE_CMYK)
		values[3] = 1.0;

	/* A Lab space's a and b start inside their range. */
	if (space->kind == PDF_SPACE_LAB) {
		values[1] = clamp_range(values[1], space->lab_range[0], space->lab_range[1]);
		values[2] = clamp_range(values[2], space->lab_range[2], space->lab_range[3]);
	}
}

/*
 * Converts a colour of a space to RGB from 0 to 1.
 *
 * Reports ENOTSUP when the colour is only an approximation, a gray for
 * inks whose function is not evaluated, or when the space is not read
 * (rgb is then black).
 */
int
pdf_space_rgb(
	struct pdf_document *document,
	const struct pdf_color_space *space,
	const double *values,
	double rgb[3])
{
	int error;

	/* A space that cannot be read has no colour. */
	if (space->kind == PDF_SPACE_NONE) {
		rgb[0] = 0.0;
		rgb[1] = 0.0;
		rgb[2] = 0.0;
		return ENOTSUP;
	}

	/* A tint space's inks go through its function, and are gray where that fails. */
	if (space->kind == PDF_SPACE_TINT) {
		error = evaluate_tint(document, space, values, rgb);
		if (error != 0) {
			approximate_rgb(values, space->components, rgb);
			return ENOTSUP;
		}

		/* Succeeded: rgb is the inks' colour. */
		return 0;
	}

	/* A device space's values are the colour, and a Lab space's are converted. */
	to_rgb(space->kind, space->lab_range, values, rgb);

	/* Succeeded: rgb is the colour. */
	return 0;
}

/* Reads a device space by its name; another name is not a space that is read. */
static int
read_device(
	const struct pdf_object *name,
	struct pdf_color_space *space)
{
	int is_name;

	/* DeviceGray. */
	is_name = pdf_object_is_name(name, "DeviceGray");
	if (is_name) {
		pdf_space_device(1, space);
		return 0;
	}

	/* DeviceRGB. */
	is_name = pdf_object_is_name(name, "DeviceRGB");
	if (is_name) {
		pdf_space_device(3, space);
		return 0;
	}

	/* DeviceCMYK. */
	is_name = pdf_object_is_name(name, "DeviceCMYK");
	if (is_name) {
		pdf_space_device(4, space);
		return 0;
	}

	/* Another name. */
	return ENOTSUP;
}

/* Reads an ICC-based space as the device space of its profile's component count. */
static int
read_profile(
	struct pdf_document *document,
	const struct pdf_object *array,
	struct pdf_color_space *space)
{
	struct pdf_object *profile;
	struct pdf_object *count;
	int error;

	/* The profile is the second element, a stream. */
	if (array->count < 2)
		return ENOTSUP;
	error = pdf_reader_resolve(document, array->values[1], &profile);
	if (error != 0)
		return error;
	if (profile->type != PDF_OBJECT_STREAM)
		return PDF_EFORMAT;

	/* Its /N is the component count, one a device space has. */
	error = pdf_reader_resolve_key(document, profile, "N", &count);
	if (error != 0)
		return error;
	if (count->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	if (count->integer != 1 &&
	    count->integer != 3 &&
	    count->integer != 4)
		return ENOTSUP;
	pdf_space_device((int)count->integer, space);

	/* Succeeded: space is the profile's device space. */
	return 0;
}

/*
 * Reads a Lab space: the ranges of a and b from its dictionary's /Range,
 * -100 to 100 each when that is absent or not four ordered numbers.
 */
static int
read_lab(
	struct pdf_document *document,
	const struct pdf_object *array,
	struct pdf_color_space *space)
{
	struct pdf_object *dictionary;
	struct pdf_object *range;
	struct pdf_object *element;
	double numbers[4];
	double number;
	int usable;
	int index;
	int error;

	/* The second element is the space's dictionary. */
	if (array->count < 2)
		return PDF_EFORMAT;
	error = pdf_reader_resolve(document, array->values[1], &dictionary);
	if (error != 0)
		return error;
	if (dictionary->type != PDF_OBJECT_DICTIONARY)
		return PDF_EFORMAT;

	/*
	 * /WhitePoint is not read: the conversion takes the space's white to
	 * the screen's white, whatever the white point is.
	 */
	error = pdf_reader_resolve_key(document, dictionary, "Range", &range);
	if (error != 0)
		return error;

	/* Only an array of four can be the ranges. */
	usable = 0;
	if (range->type == PDF_OBJECT_ARRAY && range->count == 4)
		usable = 1;

	/* Reads the four numbers; one that is not sound leaves the array unused. */
	for (index = 0;
	     usable && index < 4;
	     index++) {
		error = pdf_reader_resolve(document, range->values[index], &element);
		if (error != 0)
			return error;

		/* Refuses what is not a number, NaN and the enormous. */
		error = pdf_object_number(element, &number);
		if (error != 0 || !(number > -1e9 && number < 1e9)) {
			usable = 0;
		} else {
			numbers[index] = number;
		}
	}

	/* Each pair is the least and then the greatest. */
	if (usable && (numbers[0] > numbers[1] || numbers[2] > numbers[3]))
		usable = 0;

	/* Publishes the space, with the default ranges first. */
	space->kind = PDF_SPACE_LAB;
	space->components = 3;
	space->lab_range[0] = -100.0;
	space->lab_range[1] = 100.0;
	space->lab_range[2] = -100.0;
	space->lab_range[3] = 100.0;

	/* The space's own ranges replace them. */
	if (usable)
		memcpy(space->lab_range, numbers, sizeof(space->lab_range));

	/* Succeeded: space is the Lab space. */
	return 0;
}

/*
 * Reads a Separation or DeviceN space: its inks, the alternate space they
 * are shown in, and the tint function from the one to the other.
 */
static int
read_tint(
	struct pdf_document *document,
	const struct pdf_object *array,
	int separation,
	struct pdf_color_space *space)
{
	struct pdf_color_space alternate;
	struct pdf_object *names;
	struct pdf_object *other;
	struct pdf_object *family;
	struct pdf_object *tint;
	int components;
	int is_name;
	int error;

	/* The family, the inks, the alternate space and the function. */
	if (array->count < 4)
		return PDF_EFORMAT;

	/* A Separation space has one ink; a DeviceN space names its inks, no more than a colour may have. */
	components = 1;
	if (!separation) {
		error = pdf_reader_resolve(document, array->values[1], &names);
		if (error != 0)
			return error;
		if (names->type != PDF_OBJECT_ARRAY)
			return ENOTSUP;
		if (names->count == 0 || names->count > PDF_SPACE_COMPONENTS_MAX)
			return ENOTSUP;
		components = (int)names->count;
	}

	/* Finds the alternate space. */
	error = pdf_reader_resolve(document, array->values[2], &other);
	if (error != 0)
		return error;

	/*
	 * A tint space as the alternate is refused by its family before it is
	 * read, so that a space naming itself is not followed for ever.
	 */
	if (other->type == PDF_OBJECT_ARRAY && other->count > 0) {
		error = pdf_reader_resolve(document, other->values[0], &family);
		if (error != 0)
			return error;
		is_name = pdf_object_is_name(family, "Separation");
		if (is_name)
			return ENOTSUP;
		is_name = pdf_object_is_name(family, "DeviceN");
		if (is_name)
			return ENOTSUP;
	}

	/* Reads it: only a device space, one read as such, or a Lab space shows the inks. */
	error = pdf_space_read(document, other, &alternate);
	if (error != 0)
		return error;
	if (alternate.kind == PDF_SPACE_TINT || alternate.kind == PDF_SPACE_NONE)
		return ENOTSUP;

	/* The function from the inks to the alternate space's values. */
	error = pdf_reader_resolve(document, array->values[3], &tint);
	if (error != 0)
		return error;

	/* Publishes the space. */
	space->kind = PDF_SPACE_TINT;
	space->components = components;
	space->alternate = alternate.kind;
	space->tint = tint;
	memcpy(space->lab_range, alternate.lab_range, sizeof(space->lab_range));

	/* Succeeded: space is the tint space. */
	return 0;
}

/* Converts a tint space's inks to RGB through its function. */
static int
evaluate_tint(
	struct pdf_document *document,
	const struct pdf_color_space *space,
	const double *values,
	double rgb[3])
{
	double output[4];
	double inks[PDF_SPACE_COMPONENTS_MAX];
	int outputs;
	int index;
	int error;

	/* The function's outputs are the alternate space's components, three in an RGB or a Lab space. */
	outputs = 3;
	if (space->alternate == PDF_SPACE_GRAY)
		outputs = 1;
	if (space->alternate == PDF_SPACE_CMYK)
		outputs = 4;

	/* Takes each ink from none to full. */
	for (index = 0; index < space->components; index++)
		inks[index] = clamp_unit(values[index]);

	/* Evaluates the function at the inks. */
	error = pdf_function_evaluate(document, space->tint, inks, space->components, output, outputs);
	if (error != 0)
		return error;
	to_rgb(space->alternate, space->lab_range, output, rgb);

	/* Succeeded: rgb is the inks' colour. */
	return 0;
}

/* Approximates inks by a gray: each ink takes its share of the light left. */
static void
approximate_rgb(
	const double *values,
	int components,
	double rgb[3])
{
	double gray;
	int index;

	/* Multiplies what each ink lets through. */
	gray = 1.0;
	for (index = 0; index < components; index++)
		gray *= 1.0 - clamp_unit(values[index]);

	/* The gray is the colour. */
	rgb[0] = gray;
	rgb[1] = gray;
	rgb[2] = gray;
}

/* Converts the values of a gray, RGB, CMYK or Lab space to RGB. */
static void
to_rgb(
	enum pdf_space_kind kind,
	const double lab_range[4],
	const double *values,
	double rgb[3])
{
	/* By the kind of the space. */
	if (kind == PDF_SPACE_GRAY) {
		rgb[0] = clamp_unit(values[0]);
		rgb[1] = rgb[0];
		rgb[2] = rgb[0];
	} else if (kind == PDF_SPACE_RGB) {
		rgb[0] = clamp_unit(values[0]);
		rgb[1] = clamp_unit(values[1]);
		rgb[2] = clamp_unit(values[2]);
	} else if (kind == PDF_SPACE_LAB) {
		lab_to_rgb(lab_range, values, rgb);
	} else {
		rgb[0] = (1.0 - clamp_unit(values[0])) * (1.0 - clamp_unit(values[3]));
		rgb[1] = (1.0 - clamp_unit(values[1])) * (1.0 - clamp_unit(values[3]));
		rgb[2] = (1.0 - clamp_unit(values[2])) * (1.0 - clamp_unit(values[3]));
	}
}

/*
 * Converts a Lab colour to sRGB.  The Lab values go to XYZ as ISO 32000-1
 * section 8.6.5.4 gives, with the D50 white point, and XYZ to linear RGB by
 * the IEC 61966-2-1 sRGB matrix adapted to D50 by the Bradford method.
 */
static void
lab_to_rgb(
	const double lab_range[4],
	const double *values,
	double rgb[3])
{
	double lightness;
	double green_red;
	double blue_yellow;
	double middle;
	double x;
	double y;
	double z;
	double red;
	double green;
	double blue;

	/* The values are kept within the space's ranges. */
	lightness = clamp_range(values[0], 0.0, 100.0);
	green_red = clamp_range(values[1], lab_range[0], lab_range[1]);
	blue_yellow = clamp_range(values[2], lab_range[2], lab_range[3]);

	/* XYZ relative to the D50 white (ISO 32000-1 section 8.6.5.4). */
	middle = (lightness + 16.0) / 116.0;
	x = 0.9642 * lab_cube(middle + green_red / 500.0);
	y = lab_cube(middle);
	z = 0.8249 * lab_cube(middle - blue_yellow / 200.0);

	/* Linear sRGB (IEC 61966-2-1, adapted to D50 by Bradford). */
	red = 3.1338561 * x - 1.6168667 * y - 0.4906146 * z;
	green = -0.9787684 * x + 1.9161415 * y + 0.0334540 * z;
	blue = 0.0719453 * x - 0.2289914 * y + 1.4052427 * z;

	/* The screen's values are encoded by the sRGB curve. */
	rgb[0] = encode_srgb(red);
	rgb[1] = encode_srgb(green);
	rgb[2] = encode_srgb(blue);
}

/* The inverse of the Lab curve: the cube, and a straight line near 0 (ISO 32000-1 section 8.6.5.4). */
static double
lab_cube(
	double value)
{
	/* The cube from 6/29 up. */
	if (value >= 6.0 / 29.0)
		return value * value * value;

	/* The straight line below it. */
	return 108.0 / 841.0 * (value - 4.0 / 29.0);
}

/* Encodes a linear light value, clamped to 0..1, by the sRGB curve (IEC 61966-2-1). */
static double
encode_srgb(
	double value)
{
	double light;
	double curve;

	/* Brings the light within the screen's range. */
	light = clamp_unit(value);

	/* The straight part near black. */
	if (light <= 0.0031308)
		return 12.92 * light;

	/* Raises the light to the curve's power. */
	curve = pow(light, 1.0 / 2.4);

	/* The power part above it. */
	return 1.055 * curve - 0.055;
}

/* Clamps a value to low..high, NaN to low. */
static double
clamp_range(
	double value,
	double low,
	double high)
{
	/* Below the range, NaN included. */
	if (!(value > low))
		return low;

	/* Above the range. */
	if (value > high)
		return high;

	/* Within the range. */
	return value;
}

/* Clamps a colour value to 0..1, NaN to 0. */
static double
clamp_unit(
	double value)
{
	/* Below the range, NaN included. */
	if (!(value > 0.0))
		return 0.0;

	/* Above the range. */
	if (value > 1.0)
		return 1.0;

	/* Within the range. */
	return value;
}
