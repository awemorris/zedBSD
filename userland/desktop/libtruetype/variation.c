/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * OpenType font variations: the axes of a variable font (fvar, avar) and
 * how a chosen instance moves the points of its glyf glyphs (gvar) and
 * changes their advance widths (HVAR, or gvar's phantom points).
 *
 * The formats and the algorithms are those of the OpenType specification
 * (fvar, avar, gvar, HVAR and the common variation table formats).
 *
 * A face keeps no variation until truetype_set_axis() chooses an instance
 * other than the default one.  The tables are a font's, so every read is
 * checked against the table's length; a glyph whose variation data is
 * damaged keeps its default shape.
 */

#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most axes a variable font may have here; real fonts have a few dozen at most. */
#define VARIATION_AXES_MAX	64U

/* The most regions one HVAR delta set may name; a bound on the work of one advance. */
#define VARIATION_REGIONS_MAX	4096U

/* The most a point or an advance may be moved, in font units: the range a font's own coordinates have. */
#define VARIATION_DELTA_MAX	65535.0f

/* The work one glyph's variation data costs before any of it is read. */
#define VARIATION_GLYPH_WORK	64U

/* The number one in 16.16 fixed point, which fvar and avar are read in. */
#define VARIATION_ONE		65536

/* The number one in 2.14 fixed point, which normalized coordinates are kept in. */
#define VARIATION_UNIT		16384

/* The flags of a glyph's variation data header and of a tuple's index. */
#define GVAR_SHARED_POINTS	0x8000U
#define GVAR_TUPLE_COUNT	0x0fffU
#define GVAR_EMBEDDED_PEAK	0x8000U
#define GVAR_INTERMEDIATE	0x4000U
#define GVAR_PRIVATE_POINTS	0x2000U
#define GVAR_TUPLE_INDEX	0x0fffU

/* The flags of the control bytes of packed point numbers and packed deltas. */
#define PACKED_POINTS_WORDS	0x80U
#define PACKED_POINTS_COUNT	0x7fU
#define PACKED_DELTAS_ZERO	0x80U
#define PACKED_DELTAS_WORDS	0x40U
#define PACKED_DELTAS_COUNT	0x3fU

/* The flag of an HVAR delta set that says its first deltas are 32 bits and the rest 16. */
#define STORE_LONG_WORDS	0x8000U

/* The four points gvar numbers after a glyph's own: its two sides and its top and bottom. */
#define VARIATION_PHANTOMS	4U

/*
 * The instance a face was set to: each axis's chosen value and normalized
 * coordinate, and where the tables it is applied from lie.  It is one block
 * of memory, owned by the face and freed with it; after
 * truetype_set_axis() it is only read.
 */
struct truetype_variation {
	/* How many axes fvar declares. */
	unsigned axis_count;

	/* The chosen value of each axis in user units, 16.16, in fvar's order. */
	int32_t *values;

	/* The normalized coordinate of each axis, 2.14. */
	int16_t *coords;

	/* gvar, checked at its header (NULL: none, or damaged). */
	const uint8_t *gvar;
	uint32_t gvar_size;

	/* HVAR, checked at its header (NULL: none, or damaged). */
	const uint8_t *hvar;
	uint32_t hvar_size;
};

/* One axis as fvar declares it, in 16.16. */
struct variation_axis {
	uint32_t tag;
	int32_t minimum;
	int32_t normal;
	int32_t maximum;
};

/* A bounded cursor over a run of bytes of a font table. */
struct variation_reader {
	const uint8_t *data;
	uint32_t size;
	uint32_t position;
};

/* The packed point numbers of one tuple, or the shared ones of a glyph. */
struct variation_numbers {
	uint32_t *list;
	unsigned count;
	unsigned capacity;

	/* Nonzero: every point, with no list. */
	unsigned all;
};

/* A stream of packed deltas, run by run. */
struct variation_stream {
	struct variation_reader *reader;
	unsigned run;
	unsigned control;
};

/*
 * One glyph's variation data being applied.  It lives for one call; the
 * arrays are of total (point_count and the four phantom points) entries.
 */
struct variation_job {
	const struct truetype_variation *variation;

	/* The default points of a simple glyph (NULL for a composite or when only the phantoms matter). */
	const struct truetype_outline_point *points;
	unsigned point_count;
	unsigned total;

	/* Each contour's last point, counted from end_base. */
	const unsigned *ends;
	unsigned contour_count;
	unsigned end_base;

	/* The sum of the deltas, which the caller owns. */
	float *delta_x;
	float *delta_y;

	/* The deltas of the tuple in hand, and which points it names. */
	float *tuple_x;
	float *tuple_y;
	uint8_t *touched;

	struct variation_numbers shared;
	struct variation_numbers private_numbers;

	/* The work left (TRUETYPE_VARY_WORK_MAX at the start of a walk). */
	unsigned long *work;
};

static int variation_fvar(const struct truetype_face *face, const uint8_t **records, unsigned *count, unsigned *record_size);
static int variation_axis_read(const uint8_t *record, struct variation_axis *axis);
static int variation_axis_find(const struct truetype_face *face, uint32_t tag, unsigned *index, struct variation_axis *axis, unsigned *count);
static int variation_create(const struct truetype_face *face, unsigned count, struct truetype_variation **result);
static void variation_open_tables(const struct truetype_face *face, struct truetype_variation *variation);
static int variation_normalize(const struct truetype_face *face, struct truetype_variation *variation);
static int32_t variation_default_normalize(const struct variation_axis *axis, int32_t value);
static int32_t variation_avar_map(const struct truetype_face *face, unsigned index, unsigned axis_count, int32_t value);
static int32_t variation_avar_segments(const uint8_t *maps, unsigned count, int32_t value);
static int16_t variation_to_f2dot14(int32_t value);
static float variation_scalar(const struct truetype_variation *variation, const uint8_t *start, const uint8_t *peak, const uint8_t *end, uint32_t stride);
static int variation_apply(struct variation_job *job, const struct truetype_face *face, unsigned glyph);
static int variation_glyph_data(const struct truetype_variation *variation, unsigned glyph, const uint8_t **data, uint32_t *size);
static int variation_tuples(struct variation_job *job, const uint8_t *data, uint32_t size);
static int variation_spend(struct variation_job *job, unsigned long amount);
static int variation_read_numbers(struct variation_job *job, struct variation_reader *reader, struct variation_numbers *numbers);
static int variation_next_delta(struct variation_stream *stream, int *delta);
static int variation_add_tuple(struct variation_job *job, const struct variation_numbers *numbers, struct variation_reader *reader, float scalar);
static void variation_infer(struct variation_job *job);
static float variation_infer_value(float target, float low_coordinate, float high_coordinate, float low_delta, float high_delta);
static float variation_hvar_delta(const struct truetype_variation *variation, unsigned glyph);
static int variation_hvar_index(const struct truetype_variation *variation, unsigned glyph, uint32_t *outer, uint32_t *inner);
static float variation_store_delta(const struct truetype_variation *variation, uint32_t outer, uint32_t inner);

/*
 * Finds one variation axis of a face and reports its range.
 *
 * ENOENT says the face has no such axis, or no usable fvar table.
 */
int
truetype_find_axis(
	const struct truetype_face *face,
	uint32_t tag,
	struct truetype_axis *axis)
{
	struct variation_axis found;
	unsigned index;
	unsigned count;
	int error;

	/* Refuses missing arguments. */
	if (face == NULL || axis == NULL)
		return EINVAL;

	/* Looks the axis up in fvar. */
	error = variation_axis_find(face, tag, &index, &found, &count);
	if (error != 0)
		return error;

	/* Reports the range in user units. */
	axis->tag = found.tag;
	axis->minimum = (float)found.minimum / (float)VARIATION_ONE;
	axis->normal = (float)found.normal / (float)VARIATION_ONE;
	axis->maximum = (float)found.maximum / (float)VARIATION_ONE;

	/* Succeeded: the face has the axis. */
	return 0;
}

/*
 * Reports the normalized coordinate of the axis at a place of fvar, 2.14, at
 * the instance the face is at.
 *
 * ENOENT says the face has no axis there.
 */
int
truetype_axis_coordinate(
	const struct truetype_face *face,
	unsigned index,
	int *coordinate)
{
	const uint8_t *records;
	unsigned record_size;
	unsigned count;
	int error;

	/* Refuses missing arguments. */
	if (face == NULL || coordinate == NULL)
		return EINVAL;

	/* The axis must be one fvar declares. */
	error = variation_fvar(face, &records, &count, &record_size);
	if (error != 0)
		return error;
	if (index >= count)
		return ENOENT;

	/* The default instance is at zero on every axis. */
	*coordinate = 0;
	if (face->variation != NULL && index < face->variation->axis_count)
		*coordinate = face->variation->coords[index];

	/* Succeeded: the coordinate is reported. */
	return 0;
}

/*
 * Sets one variation axis of a face, clamped to the axis's range.
 *
 * Every later glyph is read at the instance so chosen.  When every axis is
 * at its default the face keeps no variation and reads as it was opened.
 */
int
truetype_set_axis(
	struct truetype_face *face,
	uint32_t tag,
	float value)
{
	struct truetype_variation *variation;
	struct variation_axis axis;
	double fixed;
	unsigned index;
	unsigned count;
	unsigned current;
	unsigned varied;
	int error;

	/* Refuses a missing face and a value that is not a number. */
	if (face == NULL)
		return EINVAL;
	if (value != value)
		return EINVAL;

	/* CFF outlines are not varied by this reader. */
	if (face->cff != NULL)
		return ENOTSUP;

	/* Looks the axis up in fvar. */
	error = variation_axis_find(face, tag, &index, &axis, &count);
	if (error != 0)
		return error;

	/* Starts from the default instance when nothing was chosen yet. */
	variation = face->variation;
	if (variation == NULL) {
		error = variation_create(face, count, &variation);
		if (error != 0)
			return error;
	}

	/* Keeps the value in 16.16, within the axis's range. */
	fixed = (double)value * (double)VARIATION_ONE;
	if (fixed < (double)axis.minimum)
		fixed = (double)axis.minimum;
	if (fixed > (double)axis.maximum)
		fixed = (double)axis.maximum;
	variation->values[index] = (int32_t)floor(fixed + 0.5);

	/* Normalizes every axis again. */
	error = variation_normalize(face, variation);
	if (error != 0) {
		if (variation != face->variation)
			free(variation);
		return error;
	}

	/* Finds whether any coordinate is away from the default. */
	varied = 0;
	for (current = 0; current < variation->axis_count; current++) {
		if (variation->coords[current] != 0)
			varied = 1U;
	}

	/* The default instance needs no variation: the face reads as opened. */
	if (!varied) {
		free(variation);
		face->variation = NULL;
		return 0;
	}

	face->variation = variation;

	/* Succeeded: the face is at the instance. */
	return 0;
}

/*
 * Computes how far a face's instance moves the points of one glyph.
 *
 * points are the default points of a simple glyph (point_count of them,
 * with each contour's last point in ends, counted from end_base); a
 * composite gives its number of components as point_count, with points
 * NULL and no contours.  delta_x and delta_y receive point_count + 4
 * values: the points (or components) and then the four phantom points.
 * work is the walk's budget, which starts at TRUETYPE_VARY_WORK_MAX.
 *
 * A glyph without variation data, with damaged data, or reached after the
 * budget ran out moves nowhere.  No value is moved further than
 * VARIATION_DELTA_MAX.
 * Returns 0, or ENOMEM when memory runs out.
 */
int
truetype_vary_points(
	const struct truetype_face *face,
	unsigned glyph,
	const struct truetype_outline_point *points,
	unsigned point_count,
	const unsigned *ends,
	unsigned contour_count,
	unsigned end_base,
	unsigned long *work,
	float *delta_x,
	float *delta_y)
{
	struct variation_job job;
	size_t total;
	size_t index;
	int error;

	total = (size_t)point_count + VARIATION_PHANTOMS;

	/* Starts with every point unmoved, which a face without gvar keeps. */
	memset(delta_x, 0, total * sizeof(*delta_x));
	memset(delta_y, 0, total * sizeof(*delta_y));
	if (face->variation == NULL || face->variation->gvar == NULL)
		return 0;

	/* Prepares the glyph's job and its working arrays. */
	memset(&job, 0, sizeof(job));
	job.variation = face->variation;
	job.points = points;
	job.point_count = point_count;
	job.total = (unsigned)total;
	job.ends = ends;
	job.contour_count = contour_count;
	job.end_base = end_base;
	job.delta_x = delta_x;
	job.delta_y = delta_y;
	job.work = work;

	/* Allocates the deltas of one tuple along x. */
	job.tuple_x = malloc(total * sizeof(*job.tuple_x));
	if (job.tuple_x == NULL)
		return ENOMEM;

	/* Allocates the deltas of one tuple along y. */
	job.tuple_y = malloc(total * sizeof(*job.tuple_y));
	if (job.tuple_y == NULL) {
		free(job.tuple_x);
		return ENOMEM;
	}

	/* Allocates the marks of the points a tuple names. */
	job.touched = malloc(total);
	if (job.touched == NULL) {
		free(job.tuple_y);
		free(job.tuple_x);
		return ENOMEM;
	}

	/* Applies the glyph's tuples. */
	error = variation_apply(&job, face, glyph);

	/* Releases the working arrays. */
	free(job.shared.list);
	free(job.private_numbers.list);
	free(job.touched);
	free(job.tuple_y);
	free(job.tuple_x);

	/* Damaged data leaves the glyph in its default shape. */
	if (error == EINVAL) {
		memset(delta_x, 0, total * sizeof(*delta_x));
		memset(delta_y, 0, total * sizeof(*delta_y));
		return 0;
	}

	/* Reports the memory running out. */
	if (error != 0)
		return error;

	/* A hostile font cannot move a point past the range a font has, however many deltas it stacks on one. */
	for (index = 0; index < total; index++) {
		delta_x[index] = fminf(fmaxf(delta_x[index], -VARIATION_DELTA_MAX), VARIATION_DELTA_MAX);
		delta_y[index] = fminf(fmaxf(delta_y[index], -VARIATION_DELTA_MAX), VARIATION_DELTA_MAX);
	}

	/* Succeeded: the deltas are summed. */
	return 0;
}

/*
 * Moves a glyph's advance width, in design units, to the face's instance.
 *
 * HVAR gives the difference when the font has it; otherwise the two side
 * phantom points of gvar do.  The advance never goes below zero.  Returns 0,
 * or ENOMEM.
 */
int
truetype_vary_advance(
	const struct truetype_face *face,
	unsigned glyph,
	int *units)
{
	const struct truetype_variation *variation;
	float *deltas;
	float delta;
	unsigned long work;
	unsigned count;
	long advance;
	size_t total;
	int error;

	/* The default instance keeps the advance. */
	variation = face->variation;
	if (variation == NULL)
		return 0;

	delta = 0.0f;
	if (variation->hvar != NULL) {
		/* HVAR names the glyph's delta set. */
		delta = variation_hvar_delta(variation, glyph);
	} else if (variation->gvar != NULL) {
		/* Without HVAR the phantom points after the glyph's points carry the advance. */
		error = truetype_contour_item_count(face, glyph, &count);
		if (error != 0)
			return 0;

		/* Allocates the deltas of the points and the phantoms. */
		total = (size_t)count + VARIATION_PHANTOMS;
		deltas = malloc(total * 2U * sizeof(*deltas));
		if (deltas == NULL)
			return ENOMEM;

		/* Computes them; the points' defaults do not move a phantom. */
		work = TRUETYPE_VARY_WORK_MAX;
		error = truetype_vary_points(face, glyph, NULL, count, NULL, 0, 0, &work, deltas, deltas + total);
		if (error != 0) {
			free(deltas);
			return error;
		}

		/* The right side's move less the left side's. */
		delta = deltas[count + 1U] - deltas[count];
		free(deltas);
	}

	/* A hostile font cannot move an advance past the range a font has. */
	if (delta > VARIATION_DELTA_MAX)
		delta = VARIATION_DELTA_MAX;
	if (delta < -VARIATION_DELTA_MAX)
		delta = -VARIATION_DELTA_MAX;

	/* Rounds the difference to a unit and keeps the advance from going negative. */
	advance = (long)*units + (long)floorf(delta + 0.5f);
	if (advance < 0)
		advance = 0;
	*units = (int)advance;

	/* Succeeded: the advance is the instance's. */
	return 0;
}

/* Finds fvar's axis records and checks that they lie in the table. */
static int
variation_fvar(
	const struct truetype_face *face,
	const uint8_t **records,
	unsigned *count,
	unsigned *record_size)
{
	const uint8_t *table;
	uint32_t size;
	uint32_t offset;
	unsigned axes;
	unsigned axis_size;
	unsigned major;
	int error;

	/* Finds the table. */
	error = truetype_find_table(face, TRUETYPE_TAG('f', 'v', 'a', 'r'), &table, &size);
	if (error != 0)
		return ENOENT;

	/* Refuses a header too short, or of another major version. */
	if (size < 16U)
		return ENOENT;
	major = truetype_u16(table);
	if (major != 1U)
		return ENOENT;

	/* Reads where the records are, how many, and how large each one is. */
	offset = truetype_u16(table + 4);
	axes = truetype_u16(table + 8);
	axis_size = truetype_u16(table + 10);

	/* A font without axes, or with more than this reads, is not variable. */
	if (axes == 0 || axes > VARIATION_AXES_MAX)
		return ENOENT;

	/* Refuses records that are too short, or lie outside the table. */
	if (axis_size < 20U)
		return ENOENT;
	if (offset > size)
		return ENOENT;
	if ((uint32_t)axes * axis_size > size - offset)
		return ENOENT;

	*records = table + offset;
	*count = axes;
	*record_size = axis_size;

	/* Succeeded: the records are in the table. */
	return 0;
}

/* Reads one axis record, refusing a range that does not hold its default. */
static int
variation_axis_read(
	const uint8_t *record,
	struct variation_axis *axis)
{
	/* The tag and the three values of the range. */
	axis->tag = truetype_u32(record);
	axis->minimum = (int32_t)truetype_u32(record + 4);
	axis->normal = (int32_t)truetype_u32(record + 8);
	axis->maximum = (int32_t)truetype_u32(record + 12);

	/* The default must lie within the range. */
	if (axis->minimum > axis->normal)
		return EINVAL;
	if (axis->normal > axis->maximum)
		return EINVAL;

	/* Succeeded: the axis is well formed. */
	return 0;
}

/* Finds the axis of a tag among fvar's records, checking every record. */
static int
variation_axis_find(
	const struct truetype_face *face,
	uint32_t tag,
	unsigned *index,
	struct variation_axis *axis,
	unsigned *count)
{
	const uint8_t *records;
	struct variation_axis candidate;
	unsigned record_size;
	unsigned current;
	unsigned found;
	int error;

	/* Finds the records. */
	error = variation_fvar(face, &records, count, &record_size);
	if (error != 0)
		return error;

	/* Reads each record; a damaged one makes the font not variable. */
	found = *count;
	for (current = 0; current < *count; current++) {
		error = variation_axis_read(records + (size_t)current * record_size, &candidate);
		if (error != 0)
			return ENOENT;

		/* The first record of the tag is the axis. */
		if (candidate.tag == tag && found == *count) {
			found = current;
			*axis = candidate;
		}
	}

	/* The face has no such axis. */
	if (found == *count)
		return ENOENT;

	*index = found;

	/* Succeeded: the axis and its place are filled. */
	return 0;
}

/* Makes a variation of a face with every axis at its default. */
static int
variation_create(
	const struct truetype_face *face,
	unsigned count,
	struct truetype_variation **result)
{
	struct truetype_variation *variation;
	const uint8_t *records;
	struct variation_axis axis;
	unsigned record_size;
	unsigned current;
	unsigned found;
	int error;

	/* Finds the records, which the caller has already read. */
	error = variation_fvar(face, &records, &found, &record_size);
	if (error != 0)
		return error;

	/* Allocates the variation, its values and its coordinates as one block. */
	variation = calloc(1, sizeof(*variation) + (size_t)count * (sizeof(variation->values[0]) + sizeof(variation->coords[0])));
	if (variation == NULL)
		return ENOMEM;

	variation->axis_count = count;
	variation->values = (int32_t *)(variation + 1);
	variation->coords = (int16_t *)(variation->values + count);

	/* Each axis starts at its default. */
	for (current = 0; current < count; current++) {
		error = variation_axis_read(records + (size_t)current * record_size, &axis);
		if (error != 0) {
			free(variation);
			return ENOENT;
		}

		variation->values[current] = axis.normal;
	}

	/* Finds gvar and HVAR. */
	variation_open_tables(face, variation);
	*result = variation;

	/* Succeeded: the caller owns the variation. */
	return 0;
}

/* Finds gvar and HVAR and checks their headers; a table that is damaged is left out. */
static void
variation_open_tables(
	const struct truetype_face *face,
	struct truetype_variation *variation)
{
	const uint8_t *table;
	uint32_t size;
	uint32_t shared_offset;
	uint32_t store_offset;
	uint64_t offsets_end;
	uint64_t shared_bytes;
	unsigned major;
	unsigned axes;
	unsigned glyphs;
	unsigned flags;
	unsigned shared_count;
	unsigned offset_width;
	int error;

	/* gvar: a header of this version, of the face's axes and glyphs. */
	error = truetype_find_table(face, TRUETYPE_TAG('g', 'v', 'a', 'r'), &table, &size);
	if (error == 0 && size >= 20U) {
		major = truetype_u16(table);
		axes = truetype_u16(table + 4);
		shared_count = truetype_u16(table + 6);
		shared_offset = truetype_u32(table + 8);
		glyphs = truetype_u16(table + 12);
		flags = truetype_u16(table + 14);
		offset_width = 2U;
		if ((flags & 1U) != 0)
			offset_width = 4U;

		/* The array of glyph offsets and the shared tuples must lie in the table. */
		offsets_end = 20U + ((uint64_t)face->glyph_count + 1U) * offset_width;
		shared_bytes = (uint64_t)shared_count * variation->axis_count * 2U;
		if (major == 1U &&
		    axes == variation->axis_count &&
		    glyphs == face->glyph_count &&
		    offsets_end <= size &&
		    shared_offset <= size &&
		    shared_bytes <= (uint64_t)(size - shared_offset)) {
			variation->gvar = table;
			variation->gvar_size = size;
		}
	}

	/* HVAR: a header of this version whose variation store lies in the table. */
	error = truetype_find_table(face, TRUETYPE_TAG('H', 'V', 'A', 'R'), &table, &size);
	if (error == 0 && size >= 20U) {
		major = truetype_u16(table);
		store_offset = truetype_u32(table + 4);
		if (major == 1U && store_offset != 0 && store_offset < size && size - store_offset >= 8U) {
			variation->hvar = table;
			variation->hvar_size = size;
		}
	}
}

/* Normalizes every axis's value: fvar's range to -1..1, then avar, then 2.14. */
static int
variation_normalize(
	const struct truetype_face *face,
	struct truetype_variation *variation)
{
	const uint8_t *records;
	struct variation_axis axis;
	unsigned record_size;
	unsigned count;
	unsigned current;
	int32_t normalized;
	int error;

	/* Finds the records. */
	error = variation_fvar(face, &records, &count, &record_size);
	if (error != 0)
		return error;

	/* Each axis on its own. */
	for (current = 0; current < variation->axis_count; current++) {
		error = variation_axis_read(records + (size_t)current * record_size, &axis);
		if (error != 0)
			return ENOENT;

		normalized = variation_default_normalize(&axis, variation->values[current]);
		normalized = variation_avar_map(face, current, variation->axis_count, normalized);
		variation->coords[current] = variation_to_f2dot14(normalized);
	}

	/* Succeeded: the coordinates are those of the values. */
	return 0;
}

/* Maps a value within an axis's range to -1..1 about its default, in 16.16. */
static int32_t
variation_default_normalize(
	const struct variation_axis *axis,
	int32_t value)
{
	int64_t distance;
	int64_t span;
	int64_t result;

	/* Below the default, the minimum is -1. */
	if (value < axis->normal) {
		distance = (int64_t)axis->normal - value;
		span = (int64_t)axis->normal - axis->minimum;
		result = -((distance * VARIATION_ONE + span / 2) / span);
		if (result < -VARIATION_ONE)
			result = -VARIATION_ONE;
		return (int32_t)result;
	}

	/* Above the default, the maximum is 1. */
	if (value > axis->normal) {
		distance = (int64_t)value - axis->normal;
		span = (int64_t)axis->maximum - axis->normal;
		result = (distance * VARIATION_ONE + span / 2) / span;
		if (result > VARIATION_ONE)
			result = VARIATION_ONE;
		return (int32_t)result;
	}

	/* The default itself is 0. */
	return 0;
}

/* Applies the axis's avar segment map to a normalized value, when avar has a usable one. */
static int32_t
variation_avar_map(
	const struct truetype_face *face,
	unsigned index,
	unsigned axis_count,
	int32_t value)
{
	const uint8_t *table;
	uint32_t size;
	uint32_t position;
	unsigned current;
	unsigned count;
	unsigned major;
	unsigned axes;
	int32_t mapped;
	int error;

	/* Finds avar; its version 2 keeps the version 1 segment maps first. */
	error = truetype_find_table(face, TRUETYPE_TAG('a', 'v', 'a', 'r'), &table, &size);
	if (error != 0 || size < 8U)
		return value;
	major = truetype_u16(table);
	if (major != 1U && major != 2U)
		return value;
	axes = truetype_u16(table + 6);
	if (axes != axis_count)
		return value;

	/* Walks to the map of the axis, one map after another. */
	position = 8U;
	for (current = 0; current <= index; current++) {
		if (size - position < 2U)
			return value;
		count = truetype_u16(table + position);
		position += 2U;
		if (size - position < (uint32_t)count * 4U)
			return value;

		/* The map of the axis asked for. */
		if (current == index) {
			mapped = variation_avar_segments(table + position, count, value);
			return mapped;
		}

		position += (uint32_t)count * 4U;
	}

	/* No map for the axis: the value stays. */
	return value;
}

/* Maps a value through one axis's segment map; a map without -1, 0 and 1 changes nothing. */
static int32_t
variation_avar_segments(
	const uint8_t *maps,
	unsigned count,
	int32_t value)
{
	unsigned current;
	unsigned required;
	int32_t from;
	int32_t to;
	int32_t previous_from;
	int32_t previous_to;
	int64_t mapped;

	/* The three mappings every map must have. */
	required = 0;
	for (current = 0; current < count; current++) {
		from = (int32_t)truetype_s16(maps + (size_t)current * 4U) * 4;
		to = (int32_t)truetype_s16(maps + (size_t)current * 4U + 2U) * 4;
		if (from == -VARIATION_ONE && to == -VARIATION_ONE)
			required |= 1U;
		if (from == 0 && to == 0)
			required |= 2U;
		if (from == VARIATION_ONE && to == VARIATION_ONE)
			required |= 4U;
	}

	/* A map that lacks one of them modifies nothing. */
	if (required != 7U)
		return value;

	/* Finds the first record at or above the value, skipping records out of order. */
	previous_from = 0;
	previous_to = 0;
	for (current = 0; current < count; current++) {
		from = (int32_t)truetype_s16(maps + (size_t)current * 4U) * 4;
		to = (int32_t)truetype_s16(maps + (size_t)current * 4U + 2U) * 4;
		if (current != 0 && (from <= previous_from || to < previous_to))
			continue;

		/* The value is at this record, or between the one before and it. */
		if (from >= value) {
			if (from == value)
				return to;
			if (current == 0)
				return value;
			mapped = (int64_t)previous_to + ((int64_t)value - previous_from) * ((int64_t)to - previous_to) / ((int64_t)from - previous_from);
			if (mapped < -VARIATION_ONE)
				mapped = -VARIATION_ONE;
			if (mapped > VARIATION_ONE)
				mapped = VARIATION_ONE;
			return (int32_t)mapped;
		}

		previous_from = from;
		previous_to = to;
	}

	/* A value past the last usable record stays. */
	return value;
}

/* Rounds a 16.16 coordinate to 2.14: adds 2 and shifts right by 2, keeping the sign. */
static int16_t
variation_to_f2dot14(
	int32_t value)
{
	int32_t biased;
	int32_t quarter;

	biased = value + 2;

	/* A negative value rounds toward minus infinity, as an arithmetic shift does. */
	if (biased < 0) {
		quarter = -((-biased + 3) / 4);
	} else {
		quarter = biased / 4;
	}

	/* The coordinate. */
	return (int16_t)quarter;
}

/*
 * Finds how much a region of the variation space applies to the instance:
 * the product of the per-axis scalars.  start and end NULL give the region
 * from the default to the peak.  stride is how far one axis's values are
 * from the next one's.
 */
static float
variation_scalar(
	const struct truetype_variation *variation,
	const uint8_t *start,
	const uint8_t *peak,
	const uint8_t *end,
	uint32_t stride)
{
	float scalar;
	unsigned current;
	int low;
	int top;
	int high;
	int coordinate;

	/* Each axis narrows the region; one with a peak of zero does not count. */
	scalar = 1.0f;
	for (current = 0; current < variation->axis_count; current++) {
		top = truetype_s16(peak + (size_t)current * stride);
		if (top == 0)
			continue;

		/* The region's two ends on this axis. */
		if (start != NULL) {
			low = truetype_s16(start + (size_t)current * stride);
			high = truetype_s16(end + (size_t)current * stride);

			/* A badly ordered region, or one across zero, is ignored on this axis. */
			if (low > top || top > high)
				continue;
			if (low < 0 && high > 0)
				continue;
		} else {
			low = 0;
			high = 0;
			if (top < 0)
				low = top;
			if (top > 0)
				high = top;
		}

		/* An instance outside the region takes nothing from it. */
		coordinate = variation->coords[current];
		if (coordinate < low || coordinate > high)
			return 0.0f;

		/* At the peak the axis counts fully; elsewhere in proportion. */
		if (coordinate == top)
			continue;
		if (coordinate < top) {
			scalar *= (float)(coordinate - low) / (float)(top - low);
		} else {
			scalar *= (float)(high - coordinate) / (float)(high - top);
		}
	}

	/* The share of the region's deltas. */
	return scalar;
}

/* Applies one glyph's variation data to the job's deltas; EINVAL for damaged data. */
static int
variation_apply(
	struct variation_job *job,
	const struct truetype_face *face,
	unsigned glyph)
{
	const uint8_t *data;
	uint32_t size;
	int error;

	/* A glyph the font lacks has no data. */
	if (glyph >= face->glyph_count)
		return EINVAL;

	/* Finds the glyph's variation data. */
	error = variation_glyph_data(job->variation, glyph, &data, &size);
	if (error != 0)
		return error;

	/* A glyph without data keeps its shape at every instance. */
	if (size == 0)
		return 0;

	/* Applies each tuple of the data. */
	error = variation_tuples(job, data, size);
	if (error != 0)
		return error;

	/* Succeeded: the deltas are summed. */
	return 0;
}

/* Finds where one glyph's variation data lies in gvar. */
static int
variation_glyph_data(
	const struct truetype_variation *variation,
	unsigned glyph,
	const uint8_t **data,
	uint32_t *size)
{
	const uint8_t *table;
	const uint8_t *offsets;
	uint32_t base;
	uint32_t start;
	uint32_t end;
	unsigned flags;

	table = variation->gvar;
	offsets = table + 20;

	/* Reads the glyph's start and the next one's, in the width the flags say. */
	flags = truetype_u16(table + 14);
	if ((flags & 1U) != 0) {
		start = truetype_u32(offsets + (size_t)glyph * 4U);
		end = truetype_u32(offsets + (size_t)glyph * 4U + 4U);
	} else {
		start = (uint32_t)truetype_u16(offsets + (size_t)glyph * 2U) * 2U;
		end = (uint32_t)truetype_u16(offsets + (size_t)glyph * 2U + 2U) * 2U;
	}

	/* Refuses a range outside the table. */
	base = truetype_u32(table + 16);
	if (end < start)
		return EINVAL;
	if (base > variation->gvar_size)
		return EINVAL;
	if (end > variation->gvar_size - base)
		return EINVAL;

	*data = table + base + start;
	*size = end - start;

	/* Succeeded: the data lies inside the table. */
	return 0;
}

/* Reads a glyph's tuple headers and adds the deltas of each tuple that applies. */
static int
variation_tuples(
	struct variation_job *job,
	const uint8_t *data,
	uint32_t size)
{
	const struct truetype_variation *variation;
	struct variation_reader serialized;
	struct variation_reader tuple;
	const struct variation_numbers *numbers;
	const uint8_t *peak;
	const uint8_t *start;
	const uint8_t *end;
	uint32_t header;
	uint32_t tuple_bytes;
	uint32_t data_size;
	uint32_t shared_offset;
	unsigned field;
	unsigned count;
	unsigned current;
	unsigned index;
	unsigned shared_index;
	unsigned shared_count;
	float scalar;
	int error;

	variation = job->variation;

	/* Every glyph costs something, so that a glyph named many times over is paid for each time. */
	error = variation_spend(job, VARIATION_GLYPH_WORK);
	if (error != 0)
		return error;

	/* Reads the number of tuples and where their serialized data starts. */
	if (size < 4U)
		return EINVAL;
	field = truetype_u16(data);
	count = field & GVAR_TUPLE_COUNT;
	serialized.data = data;
	serialized.size = size;
	serialized.position = truetype_u16(data + 2);
	if (serialized.position > size)
		return EINVAL;

	/* The point numbers every tuple without its own uses, first in the serialized data. */
	if ((field & GVAR_SHARED_POINTS) != 0) {
		error = variation_read_numbers(job, &serialized, &job->shared);
		if (error != 0)
			return error;
	}

	/* A tuple's coordinates take two bytes an axis. */
	tuple_bytes = variation->axis_count * 2U;
	shared_offset = truetype_u32(variation->gvar + 8);
	shared_count = truetype_u16(variation->gvar + 6);
	header = 4U;

	/* Walks the headers, each one followed in the serialized data by its deltas. */
	for (current = 0; current < count; current++) {
		if (size - header < 4U)
			return EINVAL;
		data_size = truetype_u16(data + header);
		index = truetype_u16(data + header + 2U);
		header += 4U;

		/* The peak is in the header, or one of the shared tuples. */
		if ((index & GVAR_EMBEDDED_PEAK) != 0) {
			if (size - header < tuple_bytes)
				return EINVAL;
			peak = data + header;
			header += tuple_bytes;
		} else {
			shared_index = index & GVAR_TUPLE_INDEX;
			if (shared_index >= shared_count)
				return EINVAL;
			peak = variation->gvar + shared_offset + (size_t)shared_index * tuple_bytes;
		}

		/* An intermediate region names its two ends too. */
		start = NULL;
		end = NULL;
		if ((index & GVAR_INTERMEDIATE) != 0) {
			if (size - header < tuple_bytes * 2U)
				return EINVAL;
			start = data + header;
			end = data + header + tuple_bytes;
			header += tuple_bytes * 2U;
		}

		/* The tuple's own serialized data. */
		if (data_size > size - serialized.position)
			return EINVAL;
		tuple.data = data + serialized.position;
		tuple.size = data_size;
		tuple.position = 0;
		serialized.position += data_size;

		error = variation_spend(job, variation->axis_count);
		if (error != 0)
			return error;

		/* A region the instance is outside of adds nothing. */
		scalar = variation_scalar(variation, start, peak, end, 2U);
		if (scalar == 0.0f)
			continue;

		/* The points the tuple names: its own, or the shared ones. */
		numbers = &job->shared;
		if ((index & GVAR_PRIVATE_POINTS) != 0) {
			error = variation_read_numbers(job, &tuple, &job->private_numbers);
			if (error != 0)
				return error;
			numbers = &job->private_numbers;
		} else if ((field & GVAR_SHARED_POINTS) == 0) {
			return EINVAL;
		}

		error = variation_spend(job, (unsigned long)job->total + numbers->count);
		if (error != 0)
			return error;

		/* Adds the tuple's deltas, scaled. */
		error = variation_add_tuple(job, numbers, &tuple, scalar);
		if (error != 0)
			return error;
	}

	/* Succeeded: every applicable tuple is added. */
	return 0;
}

/* Takes work from the walk's budget; EINVAL when it runs out. */
static int
variation_spend(
	struct variation_job *job,
	unsigned long amount)
{
	/*
	 * Past the bound the glyph in hand keeps its default shape, and so does
	 * every glyph the same walk has still to read (a composite's later
	 * components); what was read before stays moved.
	 */
	if (amount > *job->work) {
		*job->work = 0;
		return EINVAL;
	}

	*job->work -= amount;

	/* Succeeded: the work is paid for. */
	return 0;
}

/* Reads packed point numbers: a count, then runs of differences. */
static int
variation_read_numbers(
	struct variation_job *job,
	struct variation_reader *reader,
	struct variation_numbers *numbers)
{
	uint32_t *list;
	uint32_t point;
	unsigned first;
	unsigned count;
	unsigned done;
	unsigned control;
	unsigned run;
	unsigned width;
	unsigned step;
	int error;

	numbers->all = 0;
	numbers->count = 0;

	/* The count, in one byte or two; zero says every point. */
	if (reader->position >= reader->size)
		return EINVAL;
	first = reader->data[reader->position];
	reader->position++;
	if (first == 0) {
		numbers->all = 1U;
		return 0;
	}

	count = first;
	if ((first & 0x80U) != 0) {
		if (reader->position >= reader->size)
			return EINVAL;
		count = ((first & 0x7fU) << 8) | reader->data[reader->position];
		reader->position++;
	}

	/* Pays for the numbers before reading them, whether or not a tuple then uses them. */
	error = variation_spend(job, count);
	if (error != 0)
		return error;

	/* Makes room for the list. */
	if (count > numbers->capacity) {
		list = realloc(numbers->list, (size_t)count * sizeof(*list));
		if (list == NULL)
			return ENOMEM;
		numbers->list = list;
		numbers->capacity = count;
	}

	/* Adds up each run's differences; the sum carries from run to run. */
	point = 0;
	done = 0;
	while (done < count) {
		if (reader->position >= reader->size)
			return EINVAL;
		control = reader->data[reader->position];
		reader->position++;
		run = (control & PACKED_POINTS_COUNT) + 1U;
		width = 1U;
		if ((control & PACKED_POINTS_WORDS) != 0)
			width = 2U;

		/* Refuses a run past the count or past the data. */
		if (run > count - done)
			return EINVAL;
		if (run * width > reader->size - reader->position)
			return EINVAL;

		/* Each difference of the run. */
		for (step = 0; step < run; step++) {
			if (width == 2U) {
				point += truetype_u16(reader->data + reader->position);
			} else {
				point += reader->data[reader->position];
			}
			reader->position += width;
			numbers->list[done] = point;
			done++;
		}
	}

	numbers->count = count;

	/* Succeeded: the list holds the point numbers. */
	return 0;
}

/* Reads the next delta of a packed stream, starting a new run when one ends. */
static int
variation_next_delta(
	struct variation_stream *stream,
	int *delta)
{
	struct variation_reader *reader;

	reader = stream->reader;

	/* Starts a run from its control byte. */
	if (stream->run == 0) {
		if (reader->position >= reader->size)
			return EINVAL;
		stream->control = reader->data[reader->position];
		reader->position++;
		stream->run = (stream->control & PACKED_DELTAS_COUNT) + 1U;
	}

	stream->run--;

	/* A run of zeros stores nothing. */
	if ((stream->control & PACKED_DELTAS_ZERO) != 0) {
		*delta = 0;
		return 0;
	}

	/* A word or a signed byte. */
	if ((stream->control & PACKED_DELTAS_WORDS) != 0) {
		if (reader->size - reader->position < 2U)
			return EINVAL;
		*delta = truetype_s16(reader->data + reader->position);
		reader->position += 2U;
	} else {
		if (reader->position >= reader->size)
			return EINVAL;
		*delta = (int8_t)reader->data[reader->position];
		reader->position++;
	}

	/* Succeeded: the delta is read. */
	return 0;
}

/*
 * Reads one tuple's deltas (all the x, then all the y), infers those of the
 * points it leaves out, and adds them scaled to the glyph's sums.
 */
static int
variation_add_tuple(
	struct variation_job *job,
	const struct variation_numbers *numbers,
	struct variation_reader *reader,
	float scalar)
{
	struct variation_stream stream;
	float *deltas;
	uint32_t point;
	unsigned count;
	unsigned current;
	unsigned axis;
	int delta;
	int error;

	/* How many deltas the tuple has along each axis. */
	count = numbers->count;
	if (numbers->all)
		count = job->total;

	memset(job->tuple_x, 0, (size_t)job->total * sizeof(*job->tuple_x));
	memset(job->tuple_y, 0, (size_t)job->total * sizeof(*job->tuple_y));
	memset(job->touched, 0, job->total);
	stream.reader = reader;
	stream.run = 0;
	stream.control = 0;

	/* The x deltas first, then the y deltas, in one stream. */
	for (axis = 0; axis < 2U; axis++) {
		deltas = job->tuple_x;
		if (axis == 1U)
			deltas = job->tuple_y;

		/* A number past the glyph's points names nothing; a repeated one adds up. */
		for (current = 0; current < count; current++) {
			error = variation_next_delta(&stream, &delta);
			if (error != 0)
				return error;

			point = current;
			if (!numbers->all)
				point = numbers->list[current];
			if (point >= job->total)
				continue;
			deltas[point] += (float)delta;
			job->touched[point] = 1U;
		}
	}

	/* The points a partial tuple leaves out move with their neighbours. */
	if (!numbers->all)
		variation_infer(job);

	/* Adds the tuple's share. */
	for (current = 0; current < job->total; current++) {
		job->delta_x[current] += scalar * job->tuple_x[current];
		job->delta_y[current] += scalar * job->tuple_y[current];
	}

	/* Succeeded: the tuple is added. */
	return 0;
}

/*
 * Gives each point a tuple does not name the delta its contour's named
 * points imply, from the default coordinates.  The phantom points are not
 * inferred, nor are a composite's components.
 */
static void
variation_infer(
	struct variation_job *job)
{
	const struct truetype_outline_point *points;
	unsigned contour;
	unsigned first;
	unsigned last;
	unsigned origin;
	unsigned previous;
	unsigned next;
	unsigned point;

	points = job->points;
	if (points == NULL)
		return;

	/* Each contour on its own. */
	first = 0;
	for (contour = 0; contour < job->contour_count; contour++) {
		last = job->ends[contour] - job->end_base;
		if (last >= job->point_count || last < first)
			return;

		/* Finds a named point to start from; a contour without one stays. */
		origin = first;
		while (origin <= last && !job->touched[origin])
			origin++;

		if (origin > last) {
			first = last + 1U;
			continue;
		}

		/* Fills the points between each named point and the next, around the contour. */
		previous = origin;
		do {
			/* The next named point, wrapping from the last to the first. */
			next = previous;
			do {
				next++;
				if (next > last)
					next = first;
			} while (!job->touched[next]);

			/* The unnamed points between the two. */
			point = previous;
			for (;;) {
				point++;
				if (point > last)
					point = first;
				if (point == next)
					break;
				job->tuple_x[point] = variation_infer_value(points[point].x, points[previous].x, points[next].x, job->tuple_x[previous], job->tuple_x[next]);
				job->tuple_y[point] = variation_infer_value(points[point].y, points[previous].y, points[next].y, job->tuple_y[previous], job->tuple_y[next]);
			}

			previous = next;
		} while (previous != origin);

		first = last + 1U;
	}
}

/* Infers one coordinate's delta from the two named points around it. */
static float
variation_infer_value(
	float target,
	float low_coordinate,
	float high_coordinate,
	float low_delta,
	float high_delta)
{
	float swapped;
	float proportion;

	/* Two neighbours at the same coordinate share their delta, or give none. */
	if (low_coordinate == high_coordinate) {
		if (low_delta == high_delta)
			return low_delta;
		return 0.0f;
	}

	/* Orders the two by coordinate. */
	if (low_coordinate > high_coordinate) {
		swapped = low_coordinate;
		low_coordinate = high_coordinate;
		high_coordinate = swapped;
		swapped = low_delta;
		low_delta = high_delta;
		high_delta = swapped;
	}

	/* A point outside the two takes the nearer one's delta. */
	if (target <= low_coordinate)
		return low_delta;
	if (target >= high_coordinate)
		return high_delta;

	/* A point between them takes its share of each. */
	proportion = (target - low_coordinate) / (high_coordinate - low_coordinate);
	return low_delta + proportion * (high_delta - low_delta);
}

/* Reads the difference HVAR gives a glyph's advance (0 when it gives none or is damaged). */
static float
variation_hvar_delta(
	const struct truetype_variation *variation,
	unsigned glyph)
{
	uint32_t outer;
	uint32_t inner;
	float delta;
	int error;

	/* Finds the glyph's delta set. */
	error = variation_hvar_index(variation, glyph, &outer, &inner);
	if (error != 0)
		return 0.0f;

	/* This pair of indices says the item does not vary. */
	if (outer == 0xffffU && inner == 0xffffU)
		return 0.0f;

	/* Sums the set's deltas over the regions that apply. */
	delta = variation_store_delta(variation, outer, inner);
	return delta;
}

/* Finds a glyph's outer and inner delta-set indices, through HVAR's map when it has one. */
static int
variation_hvar_index(
	const struct truetype_variation *variation,
	unsigned glyph,
	uint32_t *outer,
	uint32_t *inner)
{
	const uint8_t *map;
	uint32_t offset;
	uint32_t room;
	uint32_t count;
	uint32_t index;
	uint32_t entry;
	uint32_t header;
	unsigned format;
	unsigned width;
	unsigned bits;
	unsigned byte;

	/* Without a map the glyph's number is the inner index of the first set. */
	offset = truetype_u32(variation->hvar + 8);
	if (offset == 0) {
		*outer = 0;
		*inner = glyph;
		return 0;
	}

	/* The map's header: its format, the entries' form and how many. */
	if (offset > variation->hvar_size)
		return EINVAL;
	room = variation->hvar_size - offset;
	map = variation->hvar + offset;
	if (room < 4U)
		return EINVAL;
	format = map[0];
	width = ((map[1] & 0x30U) >> 4) + 1U;
	bits = (map[1] & 0x0fU) + 1U;
	if (format == 0) {
		count = truetype_u16(map + 2);
		header = 4U;
	} else if (format == 1U) {
		if (room < 6U)
			return EINVAL;
		count = truetype_u32(map + 2);
		header = 6U;
	} else {
		return EINVAL;
	}

	/* A glyph past the map takes its last entry. */
	if (count == 0)
		return EINVAL;
	index = glyph;
	if (index >= count)
		index = count - 1U;

	/* Refuses an entry outside the table. */
	if (index >= (room - header) / width)
		return EINVAL;

	/* The entry, big-endian, split into the two indices. */
	entry = 0;
	for (byte = 0; byte < width; byte++)
		entry = (entry << 8) | map[header + index * width + byte];

	*outer = entry >> bits;
	*inner = entry & (((uint32_t)1 << bits) - 1U);

	/* Succeeded: the indices are read. */
	return 0;
}

/* Sums one delta set of HVAR's item variation store over its regions (0 when damaged). */
static float
variation_store_delta(
	const struct truetype_variation *variation,
	uint32_t outer,
	uint32_t inner)
{
	const uint8_t *store;
	const uint8_t *data;
	const uint8_t *row;
	const uint8_t *regions;
	const uint8_t *region;
	uint32_t store_size;
	uint32_t store_offset;
	uint32_t region_offset;
	uint32_t data_offset;
	uint32_t data_room;
	uint32_t row_size;
	uint32_t region_size;
	uint32_t region_total;
	uint32_t region_index;
	uint64_t row_start;
	unsigned words;
	unsigned used;
	unsigned current;
	unsigned format;
	unsigned subtables;
	unsigned items;
	unsigned axes;
	unsigned long_words;
	float scalar;
	float sum;
	int32_t value;

	/* The store's header: its format, the region list and the data subtables. */
	store_offset = truetype_u32(variation->hvar + 4);
	store = variation->hvar + store_offset;
	store_size = variation->hvar_size - store_offset;
	format = truetype_u16(store);
	if (format != 1U)
		return 0.0f;
	region_offset = truetype_u32(store + 2);
	subtables = truetype_u16(store + 6);
	if (outer >= subtables)
		return 0.0f;
	if (8U + (uint64_t)outer * 4U + 4U > store_size)
		return 0.0f;
	data_offset = truetype_u32(store + 8 + (size_t)outer * 4U);
	if (data_offset == 0)
		return 0.0f;

	/* The data subtable's header: how many sets, their widths and regions. */
	if (data_offset > store_size || store_size - data_offset < 6U)
		return 0.0f;
	data = store + data_offset;
	data_room = store_size - data_offset;
	items = truetype_u16(data);
	if (inner >= items)
		return 0.0f;
	words = truetype_u16(data + 2);
	long_words = 0;
	if ((words & STORE_LONG_WORDS) != 0)
		long_words = 1U;
	words &= 0x7fffU;
	used = truetype_u16(data + 4);
	if (used > VARIATION_REGIONS_MAX || words > used)
		return 0.0f;

	/* A row is the words (twice as wide) and then the rest. */
	row_size = (used + words) * (long_words + 1U);
	row_start = 6U + (uint64_t)used * 2U + (uint64_t)inner * row_size;
	if (row_start + row_size > data_room)
		return 0.0f;
	row = data + (size_t)row_start;

	/* The region list, of the face's axes. */
	if (region_offset > store_size || store_size - region_offset < 4U)
		return 0.0f;
	regions = store + region_offset;
	axes = truetype_u16(regions);
	if (axes != variation->axis_count)
		return 0.0f;
	region_total = truetype_u16(regions + 2);
	region_size = variation->axis_count * 6U;
	if ((uint64_t)region_total * region_size > store_size - region_offset - 4U)
		return 0.0f;

	/* Each delta scaled by its region. */
	sum = 0.0f;
	for (current = 0; current < used; current++) {
		if (current < words) {
			if (long_words) {
				value = (int32_t)truetype_u32(row);
				row += 4;
			} else {
				value = truetype_s16(row);
				row += 2;
			}
		} else if (long_words) {
			value = truetype_s16(row);
			row += 2;
		} else {
			value = (int8_t)row[0];
			row += 1;
		}

		region_index = truetype_u16(data + 6 + (size_t)current * 2U);
		if (region_index >= region_total)
			return 0.0f;
		region = regions + 4 + (size_t)region_index * region_size;
		scalar = variation_scalar(variation, region, region + 2, region + 4, 6U);
		sum += scalar * (float)value;
	}

	/* The advance's difference. */
	return sum;
}
