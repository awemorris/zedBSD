/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The smooth shadings of libpdf's reader: the axial (type 2) and
 * radial (type 3) shadings that sh paints and that a shading pattern
 * fills with.
 *
 * A shading is drawn as an image item: the colour of each pixel of a
 * region of the page is found from the shading's parameter there,
 * through a table of the shading's function sampled across its
 * domain.  The display list keeps drawing only fills, images and
 * clips; the region is clipped by whatever clip is in force (and a
 * pattern fill by its path).  The functions read are the exponential
 * (type 2), stitching (type 3), sampled (type 0) and PostScript
 * calculator (type 4) ones.  The shading's colour space is read and its
 * colours made RGB by space.c: the device spaces and those built on
 * them, Lab, and Separation and DeviceN, of no more components than a
 * function here gives.  Other shadings, spaces and functions report
 * ENOTSUP.  The functions of colour spaces are evaluated here too.
 */

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* How many pixels a shading's image has per page point, and the longest side of one. */
#define SHADING_PIXELS_PER_POINT 2.0
#define SHADING_SIDE_MAX 1024

/* How many colours the function is sampled at across its domain. */
#define SHADING_SAMPLES 1024

/* The most output components a function may have, and how deep stitching functions may nest. */
#define SHADING_COMPONENTS_MAX 4
#define SHADING_FUNCTION_DEPTH 8

/*
 * One smooth shading being drawn: its type, colour space, geometry and
 * the colours sampled along its parameter.
 *
 * coords are x0 y0 x1 y1 (axial) or x0 y0 r0 x1 y1 r1 (radial) in shading
 * space; domain is t0 t1; extend says whether each end is continued past
 * the geometry.  colors holds SHADING_SAMPLES RGB colours from t0 to t1.
 */
struct shading {
	int type;
	struct pdf_color_space space;
	double coords[6];
	double domain[2];
	int extend[2];
	double colors[SHADING_SAMPLES][3];
};

static int read_shading(struct pdf_document *document, struct pdf_object *object, struct shading *shading, unsigned *flags);
static int sample_colors(struct pdf_document *document, struct pdf_object *function, struct shading *shading, unsigned *flags);
static int evaluate(struct pdf_document *document, struct pdf_object *function, const double *inputs, int input_count, double *output, int outputs, int depth);
static int evaluate_program(struct pdf_document *document, struct pdf_object *function, const double *inputs, int input_count, double *output, int outputs);
static int evaluate_exponential(struct pdf_document *document, struct pdf_object *function, double input, double *output, int outputs);
static int evaluate_stitching(struct pdf_document *document, struct pdf_object *function, double input, double *output, int outputs, int depth);
static int parameter(const struct shading *shading, double x, double y, double *t);
static int invert(const double matrix[6], double inverse[6]);

/*
 * Draws a shading into an image over a region of the page.
 *
 * matrix maps the shading's space to the page's shown space; bounds is
 * the region (left, top, right, bottom) in the page's shown space.  The
 * image (RGBA, malloc'd, transparent where the shading does not reach)
 * and its placement, the matrix from the unit square to the page, are
 * returned for a display list's image item.  flags gets
 * PDF_DISPLAY_SKIPPED when a colour is only approximated.
 */
int
pdf_shading_image(
	struct pdf_document *document,
	struct pdf_object *object,
	const double matrix[6],
	const double bounds[4],
	unsigned char **pixels,
	size_t *width,
	size_t *height,
	double placement[6],
	unsigned *flags)
{
	struct shading *shading;
	unsigned char *image;
	unsigned char *pixel;
	double inverse[6];
	double page_x;
	double page_y;
	double shading_x;
	double shading_y;
	double t;
	double scale_x;
	double scale_y;
	size_t columns;
	size_t rows;
	size_t column;
	size_t row;
	long sample;
	int inside;
	int error;

	/* Refuses a region of no size, and a matrix that squashes the shading to nothing. */
	if (!(bounds[2] > bounds[0] && bounds[3] > bounds[1]))
		return EINVAL;
	error = invert(matrix, inverse);
	if (error != 0)
		return error;

	/* Reads the shading and samples its colours. */
	shading = malloc(sizeof(*shading));
	if (shading == NULL)
		return ENOMEM;
	error = read_shading(document, object, shading, flags);
	if (error != 0) {
		free(shading);
		return error;
	}

	/* Sizes the image: two pixels a point, up to the longest side. */
	scale_x = (bounds[2] - bounds[0]) * SHADING_PIXELS_PER_POINT;
	scale_y = (bounds[3] - bounds[1]) * SHADING_PIXELS_PER_POINT;
	if (scale_x > SHADING_SIDE_MAX)
		scale_x = SHADING_SIDE_MAX;
	if (scale_y > SHADING_SIDE_MAX)
		scale_y = SHADING_SIDE_MAX;
	columns = (size_t)ceil(scale_x);
	rows = (size_t)ceil(scale_y);
	if (columns == 0)
		columns = 1;
	if (rows == 0)
		rows = 1;
	image = malloc(columns * rows * 4);
	if (image == NULL) {
		free(shading);
		return ENOMEM;
	}

	/* Colours each pixel by the shading's parameter at its centre. */
	for (row = 0; row < rows; row++) {
		for (column = 0; column < columns; column++) {
			/* The pixel's centre on the page, and in the shading's space. */
			page_x = bounds[0] + ((double)column + 0.5) * (bounds[2] - bounds[0]) / (double)columns;
			page_y = bounds[1] + ((double)row + 0.5) * (bounds[3] - bounds[1]) / (double)rows;
			shading_x = inverse[0] * page_x + inverse[2] * page_y + inverse[4];
			shading_y = inverse[1] * page_x + inverse[3] * page_y + inverse[5];

			/* The parameter there; a point the shading does not reach is transparent. */
			pixel = image + (row * columns + column) * 4;
			inside = parameter(shading, shading_x, shading_y, &t);
			if (!inside) {
				memset(pixel, 0, 4);
				continue;
			}

			/* The sampled colour at the parameter. */
			sample = (long)floor((t - shading->domain[0]) / (shading->domain[1] - shading->domain[0]) * (SHADING_SAMPLES - 1) + 0.5);
			if (sample < 0)
				sample = 0;
			if (sample > SHADING_SAMPLES - 1)
				sample = SHADING_SAMPLES - 1;
			pixel[0] = (unsigned char)(shading->colors[sample][0] * 255.0 + 0.5);
			pixel[1] = (unsigned char)(shading->colors[sample][1] * 255.0 + 0.5);
			pixel[2] = (unsigned char)(shading->colors[sample][2] * 255.0 + 0.5);
			pixel[3] = 255;
		}
	}

	/* The shading's description goes; the pixels are the caller's. */
	free(shading);

	/* Places the image on the region: the unit square's corners on the region's. */
	placement[0] = bounds[2] - bounds[0];
	placement[1] = 0.0;
	placement[2] = 0.0;
	placement[3] = bounds[3] - bounds[1];
	placement[4] = bounds[0];
	placement[5] = bounds[1];

	/* Succeeded: the caller owns the image. */
	*pixels = image;
	*width = columns;
	*height = rows;
	return 0;
}

/*
 * Evaluates a function at its inputs, as a colour space's tint function
 * is: outputs values, each one a number a colour may have.
 *
 * Reports ENOTSUP once the page's computing is spent.
 */
int
pdf_function_evaluate(
	struct pdf_document *document,
	struct pdf_object *function,
	const double *inputs,
	int input_count,
	double *output,
	int outputs)
{
	int index;
	int error;

	/* A function here has at least one output and at most as many as a colour's. */
	if (outputs < 1 || outputs > SHADING_COMPONENTS_MAX)
		return EINVAL;

	/* Counts the evaluation; nothing is read once the page's computing is spent. */
	error = pdf_function_spend(document, 1);
	if (error != 0)
		return error;

	/* Evaluates it from the top of its nesting. */
	error = evaluate(document, function, inputs, input_count, output, outputs, 0);
	if (error != 0)
		return error;

	/* Refuses values no colour has: NaN, the infinities and the enormous. */
	for (index = 0; index < outputs; index++) {
		if (!(output[index] > -1e9 && output[index] < 1e9))
			return PDF_EFORMAT;
	}

	/* Succeeded: output holds the values. */
	return 0;
}

/*
 * Reads count finite numbers from an array, for the shadings and the
 * functions.  Reports PDF_EFORMAT for anything but an array that holds them.
 */
int
pdf_function_numbers(
	struct pdf_document *document,
	struct pdf_object *array,
	double *numbers,
	size_t count)
{
	struct pdf_object *element;
	size_t index;
	int error;

	/* The array must hold at least count elements. */
	if (array->type != PDF_OBJECT_ARRAY || array->count < count)
		return PDF_EFORMAT;

	/* Each element, which must be a finite number. */
	for (index = 0; index < count; index++) {
		error = pdf_reader_resolve(document, array->values[index], &element);
		if (error != 0)
			return error;
		error = pdf_object_number(element, &numbers[index]);
		if (error != 0)
			return error;
		if (!(numbers[index] > -1e9 && numbers[index] < 1e9))
			return PDF_EFORMAT;
	}

	/* Succeeded: numbers holds the elements. */
	return 0;
}

/*
 * Reads an axial or radial shading dictionary (or stream) and samples its
 * function's colours across its domain.
 */
static int
read_shading(
	struct pdf_document *document,
	struct pdf_object *object,
	struct shading *shading,
	unsigned *flags)
{
	struct pdf_object *type;
	struct pdf_object *space;
	struct pdf_object *coords;
	struct pdf_object *domain;
	struct pdf_object *extend;
	struct pdf_object *function;
	int error;

	/* Only a dictionary or a stream is a shading. */
	if (object->type != PDF_OBJECT_DICTIONARY && object->type != PDF_OBJECT_STREAM)
		return PDF_EFORMAT;
	memset(shading, 0, sizeof(*shading));

	/* The type: axial and radial are read, the others are left for later stages. */
	error = pdf_reader_resolve_key(document, object, "ShadingType", &type);
	if (error != 0)
		return error;
	if (type->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;
	if (type->integer != 2 && type->integer != 3)
		return ENOTSUP;
	shading->type = (int)type->integer;

	/* The colour space. */
	error = pdf_reader_resolve_key(document, object, "ColorSpace", &space);
	if (error != 0)
		return error;
	error = pdf_space_read(document, space, &shading->space);
	if (error != 0)
		return error;

	/* A function here gives no more values than this for a colour. */
	if (shading->space.components > SHADING_COMPONENTS_MAX)
		return ENOTSUP;

	/* The geometry: four numbers for an axial shading, six for a radial one. */
	error = pdf_reader_resolve_key(document, object, "Coords", &coords);
	if (error != 0)
		return error;
	if (shading->type == 2) {
		error = pdf_function_numbers(document, coords, shading->coords, 4);
	} else {
		error = pdf_function_numbers(document, coords, shading->coords, 6);
	}

	/* Refuses coordinates that are not numbers. */
	if (error != 0)
		return error;

	/* The domain, 0 to 1 by default. */
	shading->domain[0] = 0.0;
	shading->domain[1] = 1.0;
	error = pdf_reader_resolve_key(document, object, "Domain", &domain);
	if (error != 0)
		return error;
	if (domain->type == PDF_OBJECT_ARRAY) {
		error = pdf_function_numbers(document, domain, shading->domain, 2);
		if (error != 0)
			return error;
	}

	/* An empty domain (or one that is not a number) has no colours. */
	if (!(shading->domain[1] != shading->domain[0]))
		return PDF_EFORMAT;

	/* Whether each end is extended, neither by default. */
	error = pdf_reader_resolve_key(document, object, "Extend", &extend);
	if (error != 0)
		return error;
	if (extend->type == PDF_OBJECT_ARRAY && extend->count == 2) {
		error = pdf_reader_resolve(document, extend->values[0], &type);
		if (error == 0 && type->type == PDF_OBJECT_BOOLEAN)
			shading->extend[0] = type->boolean;
		error = pdf_reader_resolve(document, extend->values[1], &type);
		if (error == 0 && type->type == PDF_OBJECT_BOOLEAN)
			shading->extend[1] = type->boolean;
	}

	/* Samples the function's colours across the domain. */
	error = pdf_reader_resolve_key(document, object, "Function", &function);
	if (error != 0)
		return error;
	error = sample_colors(document, function, shading, flags);
	if (error != 0)
		return error;

	/* Succeeded: the shading can be drawn. */
	return 0;
}

/*
 * Samples the shading's function (one function of all components, or an
 * array of one function per component) across the domain into colours.
 */
static int
sample_colors(
	struct pdf_document *document,
	struct pdf_object *function,
	struct shading *shading,
	unsigned *flags)
{
	struct pdf_object *component;
	double values[SHADING_COMPONENTS_MAX];
	double t;
	size_t sample;
	int index;
	int error;

	/* An array must have one function per component. */
	if (function->type == PDF_OBJECT_ARRAY && function->count != (size_t)shading->space.components)
		return PDF_EFORMAT;

	/* Evaluates the function at each sample of the domain. */
	for (sample = 0; sample < SHADING_SAMPLES; sample++) {
		t = shading->domain[0] + (shading->domain[1] - shading->domain[0]) * (double)sample / (SHADING_SAMPLES - 1);
		if (function->type == PDF_OBJECT_ARRAY) {
			/* One output from each component's function. */
			for (index = 0; index < shading->space.components; index++) {
				error = pdf_reader_resolve(document, function->values[index], &component);
				if (error != 0)
					return error;
				error = evaluate(document, component, &t, 1, &values[index], 1, 0);
				if (error != 0)
					return error;
			}
		} else {
			/* Every output from the one function. */
			error = evaluate(document, function, &t, 1, values, shading->space.components, 0);
			if (error != 0)
				return error;
		}

		/* The sample's colour in RGB; one only approximated marks the list. */
		error = pdf_space_rgb(document, &shading->space, values, shading->colors[sample]);
		if (error != 0)
			*flags |= PDF_DISPLAY_SKIPPED;
	}

	/* Succeeded: the colours are sampled. */
	return 0;
}

/* Evaluates a function at its inputs, into outputs outputs. */
static int
evaluate(
	struct pdf_document *document,
	struct pdf_object *function,
	const double *inputs,
	int input_count,
	double *output,
	int outputs,
	int depth)
{
	struct pdf_object *type;
	struct pdf_object *domain;
	double clipped[PDF_SPACE_COMPONENTS_MAX];
	double bounds[2 * PDF_SPACE_COMPONENTS_MAX];
	int domain_error;
	int index;
	int error;

	/* Refuses functions nested past the limit. */
	if (depth > SHADING_FUNCTION_DEPTH)
		return PDF_EFORMAT;

	/* Refuses a count of inputs no colour has. */
	if (input_count < 1 || input_count > PDF_SPACE_COMPONENTS_MAX)
		return EINVAL;

	/* Reads the function's domain, two numbers for each input. */
	error = pdf_reader_resolve_key(document, function, "Domain", &domain);
	if (error != 0)
		return error;
	domain_error = pdf_function_numbers(document, domain, bounds, (size_t)input_count * 2);

	/* Reads the function's type. */
	error = pdf_reader_resolve_key(document, function, "FunctionType", &type);
	if (error != 0)
		return error;
	if (type->type != PDF_OBJECT_INTEGER)
		return PDF_EFORMAT;

	/* Only one input of a function other than a program may go without a domain. */
	if (domain_error != 0) {
		if (input_count > 1 || type->integer == 4)
			return PDF_EFORMAT;
	}

	/* The inputs are clipped to the function's domain, where it was read. */
	for (index = 0; index < input_count; index++) {
		clipped[index] = inputs[index];
		if (domain_error != 0)
			continue;
		if (clipped[index] < bounds[2 * index])
			clipped[index] = bounds[2 * index];
		if (clipped[index] > bounds[2 * index + 1])
			clipped[index] = bounds[2 * index + 1];
	}

	/* Evaluates the function by its type; only a table or a program takes several inputs. */
	switch (type->integer) {
	case 0:
		error = pdf_function_samples(document, function, clipped, input_count, output, outputs);
		break;
	case 2:
		/* An interpolation has one input. */
		if (input_count != 1)
			return PDF_EFORMAT;
		error = evaluate_exponential(document, function, clipped[0], output, outputs);
		break;
	case 3:
		/* A stitching function has one input. */
		if (input_count != 1)
			return PDF_EFORMAT;
		error = evaluate_stitching(document, function, clipped[0], output, outputs, depth);
		break;
	case 4:
		error = evaluate_program(document, function, clipped, input_count, output, outputs);
		break;
	default:
		error = ENOTSUP;
		break;
	}

	/* Reports a function that could not be evaluated. */
	if (error != 0)
		return error;

	/* Succeeded: output holds the values. */
	return 0;
}

/* Evaluates a PostScript calculator function: its program's outputs, kept inside its range. */
static int
evaluate_program(
	struct pdf_document *document,
	struct pdf_object *function,
	const double *inputs,
	int input_count,
	double *output,
	int outputs)
{
	struct pdf_object *range_object;
	double range[2 * SHADING_COMPONENTS_MAX];
	int index;
	int error;

	/* A program's function states the range of each output. */
	error = pdf_reader_resolve_key(document, function, "Range", &range_object);
	if (error != 0)
		return error;
	error = pdf_function_numbers(document, range_object, range, (size_t)outputs * 2);
	if (error != 0)
		return error;

	/* Runs the program at the inputs. */
	error = pdf_function_program(document, function, inputs, input_count, output, outputs);
	if (error != 0)
		return error;

	/* Brings each output inside its range. */
	for (index = 0; index < outputs; index++) {
		if (output[index] < range[2 * index])
			output[index] = range[2 * index];
		if (output[index] > range[2 * index + 1])
			output[index] = range[2 * index + 1];
	}

	/* Succeeded: output holds the values. */
	return 0;
}

/* Evaluates an exponential interpolation function: C0 + x^N (C1 - C0). */
static int
evaluate_exponential(
	struct pdf_document *document,
	struct pdf_object *function,
	double input,
	double *output,
	int outputs)
{
	struct pdf_object *first_object;
	struct pdf_object *last_object;
	struct pdf_object *exponent_object;
	double first[SHADING_COMPONENTS_MAX];
	double last[SHADING_COMPONENTS_MAX];
	double exponent;
	double whole;
	double factor;
	int index;
	int error;

	/* C0 and C1, 0 and 1 by default. */
	for (index = 0; index < outputs; index++) {
		first[index] = 0.0;
		last[index] = 1.0;
	}

	/* The function's own C0. */
	error = pdf_reader_resolve_key(document, function, "C0", &first_object);
	if (error != 0)
		return error;
	if (first_object->type == PDF_OBJECT_ARRAY) {
		error = pdf_function_numbers(document, first_object, first, (size_t)outputs);
		if (error != 0)
			return error;
	}

	/* The function's own C1. */
	error = pdf_reader_resolve_key(document, function, "C1", &last_object);
	if (error != 0)
		return error;
	if (last_object->type == PDF_OBJECT_ARRAY) {
		error = pdf_function_numbers(document, last_object, last, (size_t)outputs);
		if (error != 0)
			return error;
	}

	/* The exponent. */
	error = pdf_reader_resolve_key(document, function, "N", &exponent_object);
	if (error != 0)
		return error;
	error = pdf_object_number(exponent_object, &exponent);
	if (error != 0)
		return error;

	/* The interpolation; a negative input to a fractional power is 0. */
	factor = 0.0;
	whole = floor(exponent);
	if (input > 0.0 || exponent == whole)
		factor = pow(input, exponent);
	if (!(factor > -1e9 && factor < 1e9))
		factor = 0.0;
	for (index = 0; index < outputs; index++)
		output[index] = first[index] + factor * (last[index] - first[index]);

	/* Succeeded: output holds the values. */
	return 0;
}

/*
 * Evaluates a stitching function: the subfunction whose part of the domain
 * holds the input, with the input mapped through its /Encode pair.
 */
static int
evaluate_stitching(
	struct pdf_document *document,
	struct pdf_object *function,
	double input,
	double *output,
	int outputs,
	int depth)
{
	struct pdf_object *functions;
	struct pdf_object *bounds_object;
	struct pdf_object *encode_object;
	struct pdf_object *domain_object;
	struct pdf_object *chosen;
	double domain[2];
	double low;
	double high;
	double bound;
	double encode[2];
	double mapped;
	size_t count;
	size_t index;
	int error;

	/* The subfunctions, the bounds between them, and the domain. */
	error = pdf_reader_resolve_key(document, function, "Functions", &functions);
	if (error != 0)
		return error;
	if (functions->type != PDF_OBJECT_ARRAY || functions->count == 0)
		return PDF_EFORMAT;
	count = functions->count;
	error = pdf_reader_resolve_key(document, function, "Bounds", &bounds_object);
	if (error != 0)
		return error;
	if (bounds_object->type != PDF_OBJECT_ARRAY || bounds_object->count != count - 1)
		return PDF_EFORMAT;
	error = pdf_reader_resolve_key(document, function, "Domain", &domain_object);
	if (error != 0)
		return error;
	error = pdf_function_numbers(document, domain_object, domain, 2);
	if (error != 0)
		return error;

	/* Finds the part that holds the input: [low, high). */
	low = domain[0];
	high = domain[1];
	for (index = 0; index < count; index++) {
		high = domain[1];
		if (index < count - 1) {
			error = pdf_reader_resolve(document, bounds_object->values[index], &chosen);
			if (error != 0)
				return error;
			error = pdf_object_number(chosen, &bound);
			if (error != 0)
				return error;
			high = bound;
		}

		/* The input falls in this function's part, or this is the last part. */
		if (input < high || index == count - 1)
			break;
		low = high;
	}

	/* Maps the input through the part's /Encode pair (the part itself by default). */
	encode[0] = low;
	encode[1] = high;
	error = pdf_reader_resolve_key(document, function, "Encode", &encode_object);
	if (error != 0)
		return error;
	if (encode_object->type == PDF_OBJECT_ARRAY && encode_object->count >= 2 * count) {
		error = pdf_reader_resolve(document, encode_object->values[2 * index], &chosen);
		if (error == 0)
			error = pdf_object_number(chosen, &encode[0]);
		if (error != 0)
			return error;
		error = pdf_reader_resolve(document, encode_object->values[2 * index + 1], &chosen);
		if (error == 0)
			error = pdf_object_number(chosen, &encode[1]);
		if (error != 0)
			return error;
	}

	/* The input mapped from the part onto the function's encoded domain. */
	mapped = encode[0];
	if (high != low)
		mapped = encode[0] + (input - low) * (encode[1] - encode[0]) / (high - low);

	/* Evaluates the part's function. */
	error = pdf_reader_resolve(document, functions->values[index], &chosen);
	if (error != 0)
		return error;
	error = evaluate(document, chosen, &mapped, 1, output, outputs, depth + 1);
	if (error != 0)
		return error;

	/* Succeeded: output holds the values. */
	return 0;
}

/*
 * Finds the shading's parameter at a point of its space.  Reports whether
 * the shading paints the point: a point before the start or past the end
 * is painted only when that end is extended.
 */
static int
parameter(
	const struct shading *shading,
	double x,
	double y,
	double *t)
{
	const double *c;
	double dx;
	double dy;
	double dr;
	double px;
	double py;
	double a;
	double b;
	double k;
	double discriminant;
	double root;
	double s;
	double s1;
	double s2;
	double length;
	double magnitude;
	int beyond;

	/* The parameter s by the kind of shading. */
	c = shading->coords;
	if (shading->type == 2) {
		/* Axial: the projection of the point on the axis, in units of its length. */
		dx = c[2] - c[0];
		dy = c[3] - c[1];
		length = dx * dx + dy * dy;
		s = 0.0;
		if (length > 0.0)
			s = ((x - c[0]) * dx + (y - c[1]) * dy) / length;
	} else {
		/*
		 * Radial: the largest s for which the point is on the circle of
		 * centre c0 + s (c1 - c0) and radius r0 + s (r1 - r0), that radius
		 * not negative.
		 */
		dx = c[3] - c[0];
		dy = c[4] - c[1];
		dr = c[5] - c[2];
		px = x - c[0];
		py = y - c[1];
		a = dx * dx + dy * dy - dr * dr;
		b = px * dx + py * dy + c[2] * dr;
		k = px * px + py * py - c[2] * c[2];
		magnitude = fabs(a);
		if (magnitude < 1e-12) {
			/* One root: the circles grow as fast as their centres move. */
			magnitude = fabs(b);
			if (magnitude < 1e-12)
				return 0;
			s = k / (2.0 * b);
			if (c[2] + s * dr < 0.0)
				return 0;
		} else {
			/* Two roots; the larger one whose radius is not negative, within the extension. */
			discriminant = b * b - a * k;
			if (discriminant < 0.0)
				return 0;
			root = sqrt(discriminant);
			s1 = (b + root) / a;
			s2 = (b - root) / a;
			if (s2 > s1) {
				s = s1;
				s1 = s2;
				s2 = s;
			}

			/* The larger root, unless its radius is negative or it lies past an end that is not extended. */
			s = s1;
			beyond = 0;
			if (c[2] + s * dr < 0.0) {
				beyond = 1;
			} else if (s > 1.0 && !shading->extend[1]) {
				beyond = 1;
			} else if (s < 0.0 && !shading->extend[0]) {
				beyond = 1;
			}

			/* Then the smaller one. */
			if (beyond)
				s = s2;

			/* Neither root has a radius that is not negative. */
			if (c[2] + s * dr < 0.0)
				return 0;
		}
	}

	/* Past either end, the end's colour when extended, else nothing. */
	if (s < 0.0) {
		if (!shading->extend[0])
			return 0;
		s = 0.0;
	}

	/* Past the far end likewise. */
	if (s > 1.0) {
		if (!shading->extend[1])
			return 0;
		s = 1.0;
	}

	/* The parameter within the domain. */
	*t = shading->domain[0] + s * (shading->domain[1] - shading->domain[0]);
	return 1;
}

/* Inverts an affine matrix; one that squashes the plane is refused. */
static int
invert(
	const double matrix[6],
	double inverse[6])
{
	double determinant;
	double magnitude;

	/* The linear part's determinant. */
	determinant = matrix[0] * matrix[3] - matrix[1] * matrix[2];
	magnitude = fabs(determinant);
	if (!(magnitude > 1e-12))
		return EINVAL;

	/* The inverse. */
	inverse[0] = matrix[3] / determinant;
	inverse[1] = -matrix[1] / determinant;
	inverse[2] = -matrix[2] / determinant;
	inverse[3] = matrix[0] / determinant;
	inverse[4] = -(inverse[0] * matrix[4] + inverse[2] * matrix[5]);
	inverse[5] = -(inverse[1] * matrix[4] + inverse[3] * matrix[5]);

	/* Succeeded: inverse undoes matrix. */
	return 0;
}
