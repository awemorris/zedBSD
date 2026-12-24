/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The CFF outlines of an OpenType font ("OTTO"): the 'CFF ' table, read as
 * the OpenType specification, Adobe Technical Note #5176 (the Compact Font
 * Format) and #5177 (Type 2 charstrings) describe.
 *
 * truetype_cff_open() reads the table's structure once: the header, the
 * INDEXes, the Top DICT, the CharStrings, and either the one private DICT
 * or, for a CID-keyed font, the FDArray and FDSelect that give each glyph
 * its private DICT and matrix.  truetype_cff_points() runs one glyph's
 * charstring and gives its contours in the face's design units.
 *
 * A charstring draws cubic curves, and the rest of this library works with
 * the quadratic curves TrueType has, so each cubic is split into pieces
 * close enough to it that each is one quadratic curve.
 *
 * Widths come from hmtx, so the charstring's width is read and dropped.
 * Glyph names, the charset and the encoding are not read: cmap gives glyph
 * numbers directly.  Hints are counted only to step over hintmask's bytes.
 *
 * The table is not trusted: every offset and count is checked against its
 * size, and the stack, the depth of subroutine calls, the operators and
 * numbers of one glyph, and the points are bounded.
 */

#include "internal.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most operands a DICT operator takes, and the most characters of a real number there. */
#define CFF_OPERANDS_MAX	48U

/*
 * The longest DICT read.  A DICT is a short list of values, and each of the
 * font DICTs may name the same Private DICT, so its length is bounded to keep
 * opening a font quick.
 */
#define CFF_DICT_BYTES_MAX	65536U
#define CFF_REAL_MAX		64U

/* The largest exponent of a DICT's real number that is kept. */
#define CFF_EXPONENT_MAX	40

/* The most font DICTs an FDArray may have. */
#define CFF_FONTS_MAX		256U

/* The argument stack and the transient array of a charstring. */
#define CFF_STACK_MAX		48U
#define CFF_TRANSIENT_MAX	32

/* How deep subroutines may call each other. */
#define CFF_CALL_DEPTH_MAX	10U

/* The most operators and numbers one glyph may run, its subroutines' included. */
#define CFF_WORK_MAX		65536U

/* The most stem hints a glyph may declare. */
#define CFF_STEMS_MAX		96U

/* The largest coordinate, in design units, a point may have. */
#define CFF_COORDINATE_MAX	1e6

/* The smallest determinant a FontMatrix may have, and its largest number. */
#define CFF_DETERMINANT_MIN	1e-12
#define CFF_MATRIX_MAX		1e12

/* The most quadratic pieces one cubic curve is split into. */
#define CFF_PIECES_MAX		16U

/*
 * What the reader takes from a Top DICT, a font DICT or a private DICT:
 * each kind has its own operators, and has_ says which of them it gave.
 */
struct cff_dict {
	double charstrings;
	double private_size;
	double private_offset;
	double subrs;
	double fd_array;
	double fd_select;
	double charstring_type;
	double matrix[6];
	unsigned has_charstrings;
	unsigned has_private;
	unsigned has_subrs;
	unsigned has_fd_array;
	unsigned has_fd_select;
	unsigned has_matrix;
	unsigned has_ros;
};

/*
 * One glyph's charstring while it runs: the argument stack, the transient
 * array, the pen (in the charstring's units), and the contour being drawn.
 * It lives on the stack of truetype_cff_points() for one glyph.
 *
 * What the contour's end depends on (its first and last point, and where it
 * began) is kept here and not read back from the caller's arrays, so that a
 * run with arrays too small counts the same points as one with room.
 */
struct cff_run {
	const struct truetype_cff *cff;
	const struct truetype_cff_private *private;
	struct truetype_glyph_outline *outline;
	double stack[CFF_STACK_MAX];
	double transient[CFF_TRANSIENT_MAX];
	unsigned count;
	double x;
	double y;
	unsigned stems;
	uint32_t work;
	unsigned width_seen;
	unsigned ended;
	unsigned open;
	uint32_t contour_start;
	float first_x;
	float first_y;
	float last_x;
	float last_y;
};

static int cff_parse(struct truetype_cff *cff, uint32_t header, unsigned units_per_em);
static int cff_fonts_read(struct truetype_cff *cff, const struct cff_dict *top, unsigned units_per_em);
static int cff_select_read(struct truetype_cff *cff, uint32_t offset);
static unsigned cff_select(const struct truetype_cff *cff, unsigned glyph);
static int cff_index_read(const uint8_t *data, uint32_t size, uint32_t *place, struct truetype_cff_index *index);
static int cff_index_get(const struct truetype_cff_index *index, uint32_t item, const uint8_t **bytes, uint32_t *length);
static uint32_t cff_index_offset(const uint8_t *offsets, uint32_t offset_size, uint32_t item);
static int cff_dict_read(const uint8_t *bytes, uint32_t length, struct cff_dict *dict);
static int cff_dict_operand(const uint8_t *bytes, uint32_t length, uint32_t *position, unsigned first, double *value);
static int cff_dict_operator(struct cff_dict *dict, unsigned operator, const double *operands, unsigned count);
static int cff_real_read(const uint8_t *bytes, uint32_t length, uint32_t *position, double *value);
static int cff_whole(double value, double minimum, double maximum, long *result);
static int cff_offset(const struct truetype_cff *cff, double value, uint32_t *offset);
static int cff_length(const struct truetype_cff *cff, double value, uint32_t *length);
static int cff_font_matrix(const struct cff_dict *top, const struct cff_dict *font, unsigned units_per_em, double *matrix);
static int cff_matrix_check(const double *matrix);
static int cff_private_read(const struct truetype_cff *cff, const struct cff_dict *dict, const double *matrix, struct truetype_cff_private *private);
static int cff_run_bytes(struct cff_run *run, const uint8_t *bytes, uint32_t length, unsigned depth);
static int cff_number(const uint8_t *bytes, uint32_t length, uint32_t *position, unsigned first, double *value);
static int cff_hintmask(struct cff_run *run, uint32_t length, uint32_t *position);
static int cff_operator(struct cff_run *run, unsigned operator);
static int cff_path_operator(struct cff_run *run, unsigned operator);
static int cff_move_operator(struct cff_run *run, unsigned operator);
static int cff_curves(struct cff_run *run, unsigned operator);
static int cff_tangent_curves(struct cff_run *run, unsigned operator);
static int cff_alternating_curves(struct cff_run *run, unsigned operator);
static int cff_escape(struct cff_run *run, unsigned operator);
static int cff_flex(struct cff_run *run, unsigned operator);
static int cff_arithmetic(struct cff_run *run, unsigned operator);
static int cff_stack_operator(struct cff_run *run, unsigned operator);
static int cff_roll(struct cff_run *run);
static int cff_push(struct cff_run *run, double value);
static void cff_width(struct cff_run *run, int extra);
static int cff_stems(struct cff_run *run);
static int cff_call(struct cff_run *run, int global, unsigned depth);
static void cff_transform(const struct cff_run *run, double x, double y, double *across, double *up);
static int cff_point(struct cff_run *run, double x, double y, unsigned on_curve);
static int cff_move(struct cff_run *run, double dx, double dy);
static int cff_begin(struct cff_run *run);
static int cff_line(struct cff_run *run, double dx, double dy);
static int cff_curve(struct cff_run *run, double dx1, double dy1, double dx2, double dy2, double dx3, double dy3);
static unsigned cff_pieces(const struct cff_run *run, const double *x, const double *y);
static int cff_close(struct cff_run *run);

/*
 * Reads and checks a face's CFF table, which the face keeps its pointers
 * into.
 *
 * Returns 0, EINVAL for a damaged table, ENOTSUP for a version or a kind of
 * charstring this reader does not read, or ENOMEM.
 */
int
truetype_cff_open(
	const uint8_t *data,
	uint32_t size,
	unsigned units_per_em,
	struct truetype_cff **result)
{
	struct truetype_cff *cff;
	uint32_t header;
	int error;

	/* Refuses missing arguments and an em of no units. */
	if (data == NULL || result == NULL || units_per_em == 0)
		return EINVAL;

	/* Nothing is given out until the table is read. */
	*result = NULL;

	/* Refuses a table too short for its header. */
	if (size < 4U)
		return EINVAL;

	/* Only version 1 is read; CFF2 is a table of its own, with another major number. */
	if (data[0] != 1U)
		return ENOTSUP;

	/* Refuses a header size the table does not hold. */
	header = data[2];
	if (header < 4U || header > size)
		return EINVAL;

	/* Makes the reader's record of the table. */
	cff = calloc(1, sizeof(*cff));
	if (cff == NULL)
		return ENOMEM;

	/* Remembers the table and how close the quadratic pieces must be to its curves. */
	cff->data = data;
	cff->size = size;
	cff->tolerance = (double)units_per_em / 2000.0;

	/* Reads the table's structure; a failure releases what was made. */
	error = cff_parse(cff, header, units_per_em);
	if (error != 0) {
		truetype_cff_close(cff);
		return error;
	}

	/* Succeeded: the face reads its glyphs through the record. */
	*result = cff;
	return 0;
}

/*
 * Releases what truetype_cff_open() made; NULL is nothing to release.
 */
void
truetype_cff_close(
	struct truetype_cff *cff)
{
	/* Nothing to close. */
	if (cff == NULL)
		return;

	/* The private DICTs' records, then the record itself; the data is the face's. */
	free(cff->privates);
	free(cff);
}

/*
 * Reads one glyph's contours, in the face's design units, into the caller's
 * arrays.
 *
 * The contract is truetype_contour_points()'s: 0, ENOSPC when the arrays
 * are too small (the counts then say what is needed), or the errno value the
 * glyph's charstring was refused with.  A refused glyph gives no points.
 */
int
truetype_cff_points(
	const struct truetype_cff *cff,
	unsigned glyph,
	struct truetype_glyph_outline *outline)
{
	struct cff_run run;
	const uint8_t *bytes;
	uint32_t length;
	int error;

	/* Starts the arrays empty. */
	outline->point_count = 0;
	outline->contour_count = 0;

	/* Finds the glyph's charstring, which also refuses a glyph the font lacks. */
	error = cff_index_get(&cff->charstrings, glyph, &bytes, &length);
	if (error != 0)
		return error;

	/* A run with an empty stack, a pen at the origin and the glyph's font DICT. */
	memset(&run, 0, sizeof(run));
	run.cff = cff;
	run.private = &cff->privates[cff_select(cff, glyph)];
	run.outline = outline;

	/* Draws the glyph, and closes the contour it ends on. */
	error = cff_run_bytes(&run, bytes, length, 0);
	if (error == 0)
		error = cff_close(&run);

	/* A refused glyph gives no part of its shape. */
	if (error != 0) {
		outline->point_count = 0;
		outline->contour_count = 0;
		return error;
	}

	/* Reports arrays too small, with the counts saying what is needed. */
	if (outline->point_count > outline->point_capacity || outline->contour_count > outline->contour_capacity)
		return ENOSPC;

	/* Succeeded: the arrays hold every contour of the glyph. */
	return 0;
}

/* Reads the INDEXes, the Top DICT, the CharStrings and the private DICTs of a table whose header is header bytes. */
static int
cff_parse(
	struct truetype_cff *cff,
	uint32_t header,
	unsigned units_per_em)
{
	struct truetype_cff_index names;
	struct truetype_cff_index tops;
	struct truetype_cff_index strings;
	struct cff_dict top;
	const uint8_t *bytes;
	double matrix[6];
	uint32_t length;
	uint32_t place;
	long type;
	int error;

	/* The INDEXes follow the header, one after another: the names first. */
	place = header;
	error = cff_index_read(cff->data, cff->size, &place, &names);
	if (error != 0)
		return error;

	/* Then the Top DICTs. */
	error = cff_index_read(cff->data, cff->size, &place, &tops);
	if (error != 0)
		return error;

	/* Then the strings, which this reader does not need. */
	error = cff_index_read(cff->data, cff->size, &place, &strings);
	if (error != 0)
		return error;

	/* Then the global subroutines. */
	error = cff_index_read(cff->data, cff->size, &place, &cff->globals);
	if (error != 0)
		return error;

	/* The first font's Top DICT, which a table of an OpenType font has alone. */
	error = cff_index_get(&tops, 0, &bytes, &length);
	if (error != 0)
		return error;

	/* Reads it. */
	error = cff_dict_read(bytes, length, &top);
	if (error != 0)
		return error;

	/* Only Type 2 charstrings are read. */
	error = cff_whole(top.charstring_type, 2.0, 2.0, &type);
	if (error != 0)
		return ENOTSUP;

	/* A font has its CharStrings. */
	if (!top.has_charstrings)
		return EINVAL;

	/* Their offset is inside the table. */
	error = cff_offset(cff, top.charstrings, &place);
	if (error != 0)
		return error;

	/* The CharStrings INDEX. */
	error = cff_index_read(cff->data, cff->size, &place, &cff->charstrings);
	if (error != 0)
		return error;

	/* A font with no glyphs has not even the missing glyph. */
	if (cff->charstrings.count == 0)
		return EINVAL;

	/* A CID-keyed font names its private DICTs through its FDArray. */
	if (top.has_ros) {
		error = cff_fonts_read(cff, &top, units_per_em);
		if (error != 0)
			return error;
		return 0;
	}

	/* Any other font has the one private DICT of its Top DICT. */
	cff->privates = calloc(1, sizeof(*cff->privates));
	if (cff->privates == NULL)
		return ENOMEM;
	cff->private_count = 1;

	/* Its glyphs are drawn with the Top DICT's matrix. */
	error = cff_font_matrix(&top, NULL, units_per_em, matrix);
	if (error != 0)
		return error;

	/* The private DICT and its subroutines. */
	error = cff_private_read(cff, &top, matrix, &cff->privates[0]);
	if (error != 0)
		return error;

	/* Succeeded: every part a glyph needs is checked. */
	return 0;
}

/* Reads a CID-keyed font's FDArray (its font DICTs, each with a private DICT and perhaps a matrix) and its FDSelect. */
static int
cff_fonts_read(
	struct truetype_cff *cff,
	const struct cff_dict *top,
	unsigned units_per_em)
{
	struct truetype_cff_index fonts;
	struct cff_dict font;
	const uint8_t *bytes;
	double matrix[6];
	uint32_t length;
	uint32_t place;
	uint32_t index;
	int error;

	/* A CID-keyed font has both. */
	if (!top->has_fd_array || !top->has_fd_select)
		return EINVAL;

	/* Where the FDArray is. */
	error = cff_offset(cff, top->fd_array, &place);
	if (error != 0)
		return error;

	/* The INDEX of the font DICTs. */
	error = cff_index_read(cff->data, cff->size, &place, &fonts);
	if (error != 0)
		return error;

	/* Refuses an FDArray of none or of too many. */
	if (fonts.count == 0 || fonts.count > CFF_FONTS_MAX)
		return EINVAL;

	/* One record for each font DICT. */
	cff->privates = calloc(fonts.count, sizeof(*cff->privates));
	if (cff->privates == NULL)
		return ENOMEM;
	cff->private_count = fonts.count;

	/* Each font DICT's matrix and private DICT. */
	for (index = 0; index < fonts.count; index++) {
		error = cff_index_get(&fonts, index, &bytes, &length);
		if (error != 0)
			return error;

		/* Reads the font DICT. */
		error = cff_dict_read(bytes, length, &font);
		if (error != 0)
			return error;

		/* Its matrix, applied before the Top DICT's. */
		error = cff_font_matrix(top, &font, units_per_em, matrix);
		if (error != 0)
			return error;

		/* Its private DICT and subroutines. */
		error = cff_private_read(cff, &font, matrix, &cff->privates[index]);
		if (error != 0)
			return error;
	}

	/* Which font DICT each glyph uses. */
	error = cff_offset(cff, top->fd_select, &place);
	if (error != 0)
		return error;

	/* Checks the FDSelect. */
	error = cff_select_read(cff, place);
	if (error != 0)
		return error;

	/* Succeeded: every glyph has its font DICT. */
	return 0;
}

/*
 * Checks an FDSelect of format 0 or 3 at an offset inside the table: every
 * font DICT it names exists, and a format 3's ranges are in order and reach
 * past the last glyph.
 */
static int
cff_select_read(
	struct truetype_cff *cff,
	uint32_t offset)
{
	const uint8_t *select;
	const uint8_t *range;
	uint32_t rest;
	uint32_t ranges;
	uint32_t index;
	uint32_t first;
	uint32_t previous;
	uint32_t sentinel;
	uint32_t glyphs;

	/* The format byte, and the bytes after it. */
	cff->select_format = cff->data[offset];
	select = cff->data + offset + 1U;
	rest = cff->size - offset - 1U;
	glyphs = cff->charstrings.count;

	/* Format 0: a font DICT for each glyph. */
	if (cff->select_format == 0) {
		/* Refuses a list shorter than the glyphs. */
		if (glyphs > rest)
			return EINVAL;

		/* Every entry names a font DICT that exists. */
		for (index = 0; index < glyphs; index++) {
			/* Refuses a font DICT past the FDArray. */
			if (select[index] >= cff->private_count)
				return EINVAL;
		}

		/* Succeeded: every glyph is covered. */
		cff->select = select;
		return 0;
	}

	/* Format 4 is CFF2's alone, and no other is defined. */
	if (cff->select_format != 3)
		return EINVAL;

	/* The count of ranges. */
	if (rest < 2U)
		return EINVAL;
	ranges = truetype_u16(select);

	/* Refuses no ranges, and ranges and a sentinel the table does not hold. */
	if (ranges == 0 || ranges * 3U + 2U > rest - 2U)
		return EINVAL;

	/* Each range starts after the one before it, the first at glyph 0, and names a font DICT that exists. */
	previous = 0;
	for (index = 0; index < ranges; index++) {
		range = select + 2U + (size_t)index * 3U;
		first = truetype_u16(range);

		/* Refuses a first range that leaves glyphs before it, and ranges out of order. */
		if (index == 0 && first != 0)
			return EINVAL;
		if (index != 0 && first <= previous)
			return EINVAL;

		/* Refuses a font DICT past the FDArray. */
		if (range[2] >= cff->private_count)
			return EINVAL;
		previous = first;
	}

	/* The sentinel ends the last range at or past the last glyph. */
	sentinel = truetype_u16(select + 2U + (size_t)ranges * 3U);
	if (sentinel < glyphs)
		return EINVAL;

	/* Succeeded: the ranges are remembered. */
	cff->select = select;
	cff->select_ranges = ranges;
	return 0;
}

/* Finds the font DICT of a glyph the CharStrings have, by the FDSelect checked when the table was opened. */
static unsigned
cff_select(
	const struct truetype_cff *cff,
	unsigned glyph)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t first;

	/* A font without an FDSelect has one private DICT. */
	if (cff->select == NULL)
		return 0;

	/* Format 0 names it directly. */
	if (cff->select_format == 0)
		return cff->select[glyph];

	/* Format 3: the last range that starts at or before the glyph. */
	low = 0;
	high = cff->select_ranges;
	while (high - low > 1U) {
		middle = low + (high - low) / 2U;
		first = truetype_u16(cff->select + 2U + (size_t)middle * 3U);
		if (first <= glyph) {
			low = middle;
		} else {
			high = middle;
		}
	}

	/* The range's font DICT. */
	return cff->select[2U + (size_t)low * 3U + 2U];
}

/* Reads an INDEX at a place of the table and moves the place past it. */
static int
cff_index_read(
	const uint8_t *data,
	uint32_t size,
	uint32_t *place,
	struct truetype_cff_index *index)
{
	uint32_t array;
	uint32_t last;

	/* An INDEX of no objects is its two count bytes alone. */
	memset(index, 0, sizeof(*index));
	if (*place > size || size - *place < 2U)
		return EINVAL;
	index->count = truetype_u16(data + *place);
	*place += 2U;
	if (index->count == 0)
		return 0;

	/* The size of each offset. */
	if (size - *place < 1U)
		return EINVAL;
	index->offset_size = data[*place];
	*place += 1U;
	if (index->offset_size < 1U || index->offset_size > 4U)
		return EINVAL;

	/* The offsets, one more than the objects. */
	array = (index->count + 1U) * index->offset_size;
	if (array > size - *place)
		return EINVAL;
	index->offsets = data + *place;
	*place += array;

	/* The last offset gives the data's size. */
	last = cff_index_offset(index->offsets, index->offset_size, index->count);
	if (last < 1U || last - 1U > size - *place)
		return EINVAL;
	index->base = data + *place;
	index->data_size = last - 1U;
	*place += index->data_size;

	/* Succeeded: each object's offsets are checked when it is read. */
	return 0;
}

/* Finds one object of an INDEX. */
static int
cff_index_get(
	const struct truetype_cff_index *index,
	uint32_t item,
	const uint8_t **bytes,
	uint32_t *length)
{
	uint32_t start;
	uint32_t end;

	/* Refuses an object the INDEX does not have. */
	if (item >= index->count)
		return EINVAL;

	/* Its offset and the next one. */
	start = cff_index_offset(index->offsets, index->offset_size, item);
	end = cff_index_offset(index->offsets, index->offset_size, item + 1U);

	/* Refuses offsets out of order or past the data. */
	if (start < 1U || end < start || end - 1U > index->data_size)
		return EINVAL;

	/* Succeeded: the object's bytes. */
	*bytes = index->base + (start - 1U);
	*length = end - start;
	return 0;
}

/* Reads one big-endian offset of an INDEX's offset array. */
static uint32_t
cff_index_offset(
	const uint8_t *offsets,
	uint32_t offset_size,
	uint32_t item)
{
	const uint8_t *entry;
	uint32_t value;
	uint32_t byte;

	/* The bytes of the offset, the highest first. */
	entry = offsets + (size_t)item * offset_size;
	value = 0;
	for (byte = 0; byte < offset_size; byte++)
		value = (value << 8) | entry[byte];

	/* The offset. */
	return value;
}

/* Reads a DICT's operators, each with the operands before it. */
static int
cff_dict_read(
	const uint8_t *bytes,
	uint32_t length,
	struct cff_dict *dict)
{
	double operands[CFF_OPERANDS_MAX];
	uint32_t position;
	unsigned count;
	unsigned byte;
	unsigned operator;
	int error;

	/* Refuses a DICT far longer than any font needs. */
	if (length > CFF_DICT_BYTES_MAX)
		return EINVAL;

	/* Nothing is given yet; charstrings are of Type 2 unless the DICT says otherwise. */
	memset(dict, 0, sizeof(*dict));
	dict->charstring_type = 2.0;

	/* Reads each operand and operator. */
	position = 0;
	count = 0;
	while (position < length) {
		byte = bytes[position];
		position++;

		/* A byte up to 21 is an operator, which takes the operands before it. */
		if (byte <= 21U) {
			operator = byte;
			if (byte == 12U) {
				/* Refuses an escaped operator without its second byte. */
				if (position >= length)
					return EINVAL;
				operator = 1200U + bytes[position];
				position++;
			}

			/* Keeps what the reader needs of it; the operands are used up. */
			error = cff_dict_operator(dict, operator, operands, count);
			if (error != 0)
				return error;
			count = 0;
			continue;
		}

		/* Refuses more operands than an operator takes. */
		if (count >= CFF_OPERANDS_MAX)
			return EINVAL;

		/* A number of one of the forms. */
		error = cff_dict_operand(bytes, length, &position, byte, &operands[count]);
		if (error != 0)
			return error;
		count++;
	}

	/* Succeeded: the DICT is read. */
	return 0;
}

/* Reads one DICT operand whose first byte, already read, is first. */
static int
cff_dict_operand(
	const uint8_t *bytes,
	uint32_t length,
	uint32_t *position,
	unsigned first,
	double *value)
{
	uint32_t whole;
	uint32_t rest;
	int error;

	/* The bytes left after the first one. */
	rest = length - *position;

	/* By the form the first byte names. */
	if (first == 28U) {
		if (rest < 2U)
			return EINVAL;
		*value = (double)truetype_s16(bytes + *position);
		*position += 2U;
	} else if (first == 29U) {
		if (rest < 4U)
			return EINVAL;
		whole = truetype_u32(bytes + *position);
		*value = (double)whole;
		if (whole >= 0x80000000U)
			*value -= 4294967296.0;
		*position += 4U;
	} else if (first == 30U) {
		error = cff_real_read(bytes, length, position, value);
		if (error != 0)
			return error;
	} else if (first >= 32U && first <= 246U) {
		*value = (double)((int)first - 139);
	} else if (first >= 247U && first <= 250U) {
		if (rest < 1U)
			return EINVAL;
		*value = (double)(((int)first - 247) * 256 + (int)bytes[*position] + 108);
		*position += 1U;
	} else if (first >= 251U && first <= 254U) {
		if (rest < 1U)
			return EINVAL;
		*value = (double)(-((int)first - 251) * 256 - (int)bytes[*position] - 108);
		*position += 1U;
	} else {
		/* Bytes 22 to 27, 31 and 255 are reserved. */
		return EINVAL;
	}

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * Keeps one DICT operator's operands (an escaped operator is 1200 plus its
 * second byte); an operator this reader does not need is passed over.
 */
static int
cff_dict_operator(
	struct cff_dict *dict,
	unsigned operator,
	const double *operands,
	unsigned count)
{
	unsigned index;

	/* By the operator; a repeated one keeps the later. */
	switch (operator) {
	case 17:
		/* CharStrings: the offset. */
		if (count < 1U)
			return EINVAL;
		dict->charstrings = operands[count - 1U];
		dict->has_charstrings = 1;
		break;
	case 18:
		/* Private: the size, then the offset. */
		if (count < 2U)
			return EINVAL;
		dict->private_size = operands[count - 2U];
		dict->private_offset = operands[count - 1U];
		dict->has_private = 1;
		break;
	case 19:
		/* Subrs: the offset from the private DICT's start. */
		if (count < 1U)
			return EINVAL;
		dict->subrs = operands[count - 1U];
		dict->has_subrs = 1;
		break;
	case 1206:
		/* CharstringType. */
		if (count < 1U)
			return EINVAL;
		dict->charstring_type = operands[count - 1U];
		break;
	case 1207:
		/* FontMatrix: six numbers. */
		if (count < 6U)
			return EINVAL;
		for (index = 0; index < 6U; index++)
			dict->matrix[index] = operands[count - 6U + index];
		dict->has_matrix = 1;
		break;
	case 1230:
		/* ROS: the font is CID-keyed. */
		dict->has_ros = 1;
		break;
	case 1236:
		/* FDArray: the offset. */
		if (count < 1U)
			return EINVAL;
		dict->fd_array = operands[count - 1U];
		dict->has_fd_array = 1;
		break;
	case 1237:
		/* FDSelect: the offset. */
		if (count < 1U)
			return EINVAL;
		dict->fd_select = operands[count - 1U];
		dict->has_fd_select = 1;
		break;
	default:
		break;
	}

	/* Succeeded: the operator is dealt with. */
	return 0;
}

/*
 * Reads a DICT's real number: nibbles of digits, the point, the exponent and
 * the sign, up to the nibble 0xf.  It is put together here because the C
 * library's conversions follow the locale.
 */
static int
cff_real_read(
	const uint8_t *bytes,
	uint32_t length,
	uint32_t *position,
	double *value)
{
	uint64_t mantissa;
	unsigned characters;
	unsigned byte;
	unsigned half;
	unsigned nibble;
	unsigned done;
	unsigned negative;
	unsigned fraction;
	unsigned power;
	int scale;
	int exponent;
	int exponent_sign;
	int total;
	int step;
	double result;

	/* The parts of the number, gathered from the nibbles. */
	mantissa = 0;
	characters = 0;
	done = 0;
	negative = 0;
	fraction = 0;
	power = 0;
	scale = 0;
	exponent = 0;
	exponent_sign = 1;

	/* Reads nibbles until the end one, the high one of a byte first. */
	while (!done) {
		/* Refuses a number the DICT ends inside. */
		if (*position >= length)
			return EINVAL;
		byte = bytes[*position];
		(*position)++;

		/* Each half of the byte. */
		for (half = 0; half < 2U && !done; half++) {
			nibble = byte >> 4;
			if (half == 1U)
				nibble = byte & 0x0fU;

			/* 0xf ends the number. */
			if (nibble == 0x0fU) {
				done = 1;
				continue;
			}

			/* Refuses a number longer than any real one. */
			characters++;
			if (characters > CFF_REAL_MAX)
				return EINVAL;

			/* By what the nibble writes. */
			if (nibble <= 9U) {
				if (power) {
					/* A digit of the exponent, held where it no longer matters. */
					if (exponent < 1000)
						exponent = exponent * 10 + (int)nibble;
				} else if (mantissa < UINT64_C(100000000000000000)) {
					mantissa = mantissa * 10U + nibble;
					if (fraction)
						scale--;
				} else if (!fraction) {
					/* A digit past the precision still counts in the size. */
					scale++;
				}
			} else if (nibble == 0x0aU) {
				/* The point, once and before the exponent. */
				if (fraction || power)
					return EINVAL;
				fraction = 1;
			} else if (nibble == 0x0bU || nibble == 0x0cU) {
				/* The exponent, with its sign for 0xc, once. */
				if (power)
					return EINVAL;
				power = 1;
				if (nibble == 0x0cU)
					exponent_sign = -1;
			} else if (nibble == 0x0eU) {
				/* The sign, first. */
				if (characters != 1U)
					return EINVAL;
				negative = 1;
			} else {
				/* 0xd is reserved. */
				return EINVAL;
			}
		}
	}

	/* The exponent is cut to a size a double takes. */
	if (exponent > CFF_EXPONENT_MAX)
		exponent = CFF_EXPONENT_MAX;
	total = scale + exponent_sign * exponent;

	/* Scales the digits by the power of ten. */
	result = (double)mantissa;
	for (step = 0; step < total; step++)
		result *= 10.0;
	for (step = 0; step > total; step--)
		result /= 10.0;

	/* The sign. */
	if (negative)
		result = -result;

	/* Succeeded: the number. */
	*value = result;
	return 0;
}

/* Gives a number as a whole one inside the bounds, which must fit a long of 32 bits; EINVAL for any other. */
static int
cff_whole(
	double value,
	double minimum,
	double maximum,
	long *result)
{
	long whole;

	/* Refuses a number outside the bounds, and one that is not a number, before converting it. */
	if (!(value >= minimum && value <= maximum))
		return EINVAL;

	/* Refuses a fraction. */
	whole = (long)value;
	if ((double)whole != value)
		return EINVAL;

	/* Succeeded: the whole number. */
	*result = whole;
	return 0;
}

/* Gives a DICT's number as an offset inside the table. */
static int
cff_offset(
	const struct truetype_cff *cff,
	double value,
	uint32_t *offset)
{
	double whole;

	/* Refuses a number outside the table, before converting it. */
	if (!(value >= 0.0 && value < (double)cff->size))
		return EINVAL;

	/* Refuses a fraction. */
	whole = floor(value);
	if (whole != value)
		return EINVAL;

	/* Succeeded: the offset. */
	*offset = (uint32_t)value;
	return 0;
}

/* Gives a DICT's number as a length inside the table, which may reach the table's size. */
static int
cff_length(
	const struct truetype_cff *cff,
	double value,
	uint32_t *length)
{
	double whole;

	/* Refuses a number past the table, before converting it. */
	if (!(value >= 0.0 && value <= (double)cff->size))
		return EINVAL;

	/* Refuses a fraction. */
	whole = floor(value);
	if (whole != value)
		return EINVAL;

	/* Succeeded: the length. */
	*length = (uint32_t)value;
	return 0;
}

/*
 * Gives the matrix from a glyph's charstring units to the face's design
 * units.  FontMatrix maps into the em of one unit, so what a DICT gives is
 * scaled by the em; a font DICT's matrix applies before the Top DICT's.
 * With neither, the charstrings are in the design units already.
 */
static int
cff_font_matrix(
	const struct cff_dict *top,
	const struct cff_dict *font,
	unsigned units_per_em,
	double *matrix)
{
	const double *first;
	const double *second;
	unsigned index;
	int error;

	/* The matrices given: the font DICT's first, the Top DICT's after it. */
	first = NULL;
	second = NULL;
	if (font != NULL && font->has_matrix)
		first = font->matrix;
	if (top->has_matrix) {
		if (first == NULL) {
			first = top->matrix;
		} else {
			second = top->matrix;
		}
	}

	/* Neither: the identity. */
	memset(matrix, 0, 6U * sizeof(*matrix));
	matrix[0] = 1.0;
	matrix[3] = 1.0;
	if (first == NULL)
		return 0;

	/* Refuses a first matrix that is not a sound one. */
	error = cff_matrix_check(first);
	if (error != 0)
		return error;
	memcpy(matrix, first, 6U * sizeof(*matrix));

	/* Applies the second after it: the linear part, then the translation. */
	if (second != NULL) {
		error = cff_matrix_check(second);
		if (error != 0)
			return error;
		matrix[0] = first[0] * second[0] + first[1] * second[2];
		matrix[1] = first[0] * second[1] + first[1] * second[3];
		matrix[2] = first[2] * second[0] + first[3] * second[2];
		matrix[3] = first[2] * second[1] + first[3] * second[3];
		matrix[4] = first[4] * second[0] + first[5] * second[2] + second[4];
		matrix[5] = first[4] * second[1] + first[5] * second[3] + second[5];
	}

	/* From the em of one unit to the design units. */
	for (index = 0; index < 6U; index++)
		matrix[index] *= (double)units_per_em;

	/* Succeeded: the matrix. */
	return 0;
}

/* Refuses a FontMatrix with a number that is not finite or with a determinant too close to nothing. */
static int
cff_matrix_check(
	const double *matrix)
{
	double magnitude;
	unsigned index;

	/* Every number is finite and of a sane size. */
	for (index = 0; index < 6U; index++) {
		magnitude = fabs(matrix[index]);
		if (!(magnitude <= CFF_MATRIX_MAX))
			return EINVAL;
	}

	/* The linear part does not flatten the glyphs into a line. */
	magnitude = fabs(matrix[0] * matrix[3] - matrix[1] * matrix[2]);
	if (!(magnitude >= CFF_DETERMINANT_MIN))
		return EINVAL;

	/* Succeeded: the matrix is sound. */
	return 0;
}

/*
 * Reads the private DICT a Top DICT or a font DICT names, with its local
 * subroutines, whose offset counts from the private DICT's start.
 */
static int
cff_private_read(
	const struct truetype_cff *cff,
	const struct cff_dict *dict,
	const double *matrix,
	struct truetype_cff_private *private)
{
	struct cff_dict inner;
	uint32_t offset;
	uint32_t place;
	uint32_t length;
	uint32_t relative;
	int error;

	/* The matrix the glyphs of this private DICT are drawn with; no subroutines yet. */
	memcpy(private->matrix, matrix, sizeof(private->matrix));
	memset(&private->subrs, 0, sizeof(private->subrs));

	/* A font without a private DICT has no subroutines. */
	if (!dict->has_private)
		return 0;

	/* The private DICT's length is a whole number within the table. */
	error = cff_length(cff, dict->private_size, &length);
	if (error != 0)
		return error;

	/* An empty one says nothing, wherever it is said to be (some fonts put it at the table's end). */
	if (length == 0)
		return 0;

	/* Where it is, with all of it inside the table. */
	error = cff_offset(cff, dict->private_offset, &offset);
	if (error != 0)
		return error;
	if (length > cff->size - offset)
		return EINVAL;

	/* Reads it. */
	error = cff_dict_read(cff->data + offset, length, &inner);
	if (error != 0)
		return error;

	/* No subroutines without an offset. */
	if (!inner.has_subrs)
		return 0;

	/* The offset from the private DICT's start stays inside the table. */
	error = cff_length(cff, inner.subrs, &relative);
	if (error != 0)
		return error;
	if (relative >= cff->size - offset)
		return EINVAL;

	/* The INDEX of the local subroutines. */
	place = offset + relative;
	error = cff_index_read(cff->data, cff->size, &place, &private->subrs);
	if (error != 0)
		return error;

	/* Succeeded: the private DICT is read. */
	return 0;
}

/*
 * Runs a charstring or a subroutine: numbers go on the stack, operators take
 * them.  depth is how many subroutine calls deep it is.  It ends at the end
 * of the bytes, at return, or at endchar (which run->ended then records).
 */
static int
cff_run_bytes(
	struct cff_run *run,
	const uint8_t *bytes,
	uint32_t length,
	unsigned depth)
{
	double value;
	uint32_t position;
	unsigned byte;
	int global;
	int error;

	/* Reads each number or operator. */
	position = 0;
	while (position < length && !run->ended) {
		/* Bounds the work one glyph may take, its subroutines' included. */
		run->work++;
		if (run->work > CFF_WORK_MAX)
			return EINVAL;
		byte = bytes[position];
		position++;

		/* A number goes on the stack. */
		if (byte == 28U || byte >= 32U) {
			error = cff_number(bytes, length, &position, byte, &value);
			if (error != 0)
				return error;
			error = cff_push(run, value);
			if (error != 0)
				return error;
			continue;
		}

		/* return ends a subroutine; a glyph's own bytes have nothing to return to. */
		if (byte == 11U) {
			if (depth == 0)
				return EINVAL;
			return 0;
		}

		/* The calls, the hint mask, the escaped operators and the rest. */
		if (byte == 10U || byte == 29U) {
			global = 0;
			if (byte == 29U)
				global = 1;
			error = cff_call(run, global, depth);
		} else if (byte == 19U || byte == 20U) {
			error = cff_hintmask(run, length, &position);
		} else if (byte == 12U) {
			/* Refuses an escaped operator without its second byte. */
			if (position >= length)
				return EINVAL;
			error = cff_escape(run, bytes[position]);
			position++;
		} else {
			error = cff_operator(run, byte);
		}

		/* Reports why the glyph was refused. */
		if (error != 0)
			return error;
	}

	/* Succeeded: the bytes have run. */
	return 0;
}

/* Reads one number of a charstring whose first byte, already read, is first. */
static int
cff_number(
	const uint8_t *bytes,
	uint32_t length,
	uint32_t *position,
	unsigned first,
	double *value)
{
	uint32_t whole;
	uint32_t rest;

	/* The bytes left after the first one. */
	rest = length - *position;

	/* By the form the first byte names. */
	if (first == 28U) {
		if (rest < 2U)
			return EINVAL;
		*value = (double)truetype_s16(bytes + *position);
		*position += 2U;
	} else if (first <= 246U) {
		*value = (double)((int)first - 139);
	} else if (first <= 250U) {
		if (rest < 1U)
			return EINVAL;
		*value = (double)(((int)first - 247) * 256 + (int)bytes[*position] + 108);
		*position += 1U;
	} else if (first <= 254U) {
		if (rest < 1U)
			return EINVAL;
		*value = (double)(-((int)first - 251) * 256 - (int)bytes[*position] - 108);
		*position += 1U;
	} else {
		/* 255: a 16.16 fixed-point number. */
		if (rest < 4U)
			return EINVAL;
		whole = truetype_u32(bytes + *position);
		*value = (double)whole;
		if (whole >= 0x80000000U)
			*value -= 4294967296.0;
		*value /= 65536.0;
		*position += 4U;
	}

	/* Succeeded: the number is read. */
	return 0;
}

/*
 * hintmask and cntrmask: the numbers still on the stack are vertical stems,
 * and the mask's bytes, one bit per stem, are stepped over.
 */
static int
cff_hintmask(
	struct cff_run *run,
	uint32_t length,
	uint32_t *position)
{
	uint32_t mask;
	int error;

	/* The stems left on the stack. */
	error = cff_stems(run);
	if (error != 0)
		return error;

	/* Refuses a mask the charstring does not hold. */
	mask = (run->stems + 7U) / 8U;
	if (mask > length - *position)
		return EINVAL;
	*position += mask;

	/* Succeeded: the hints are not applied. */
	return 0;
}

/* Runs a one-byte operator that takes its arguments from the stack and empties it. */
static int
cff_operator(
	struct cff_run *run,
	unsigned operator)
{
	int extra;
	int error;

	/* By the operator. */
	switch (operator) {
	case 1:
	case 3:
	case 18:
	case 23:
		/* The stem hints: at least one pair, counted for hintmask. */
		extra = 0;
		if ((run->count % 2U) == 1U)
			extra = 1;
		cff_width(run, extra);
		if (run->count < 2U)
			return EINVAL;
		error = cff_stems(run);
		break;
	case 4:
	case 21:
	case 22:
		/* The moves. */
		error = cff_move_operator(run, operator);
		break;
	case 5:
	case 6:
	case 7:
	case 8:
	case 24:
	case 25:
	case 26:
	case 27:
	case 30:
	case 31:
		/* The lines and curves. */
		error = cff_path_operator(run, operator);
		break;
	case 14:
		/* endchar: a width may stand before it; four arguments draw an accent in the old way, which is not read. */
		extra = 0;
		if (run->count == 1U)
			extra = 1;
		if (run->count == 5U)
			extra = 1;
		cff_width(run, extra);
		if (run->count != 0)
			return EINVAL;
		error = cff_close(run);
		run->ended = 1;
		break;
	default:
		/* An operator Type 2 does not have. */
		return EINVAL;
	}

	/* Reports why the operator was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the operator took the stack. */
	run->count = 0;
	return 0;
}

/* Runs hlineto, vlineto and the other line and curve operators, which need a whole number of arguments. */
static int
cff_path_operator(
	struct cff_run *run,
	unsigned operator)
{
	unsigned index;
	unsigned across;
	int error;

	/* A glyph that draws before its width can no longer have one. */
	cff_width(run, 0);

	/* By the operator. */
	switch (operator) {
	case 5:
		/* rlineto: pairs. */
		if (run->count < 2U || (run->count % 2U) != 0)
			return EINVAL;
		for (index = 0; index < run->count; index += 2U) {
			error = cff_line(run, run->stack[index], run->stack[index + 1U]);
			if (error != 0)
				return error;
		}

		break;
	case 6:
	case 7:
		/* hlineto and vlineto: one number a line, across and up in turn. */
		if (run->count < 1U)
			return EINVAL;
		across = 0;
		if (operator == 6U)
			across = 1;
		for (index = 0; index < run->count; index++) {
			if (across) {
				error = cff_line(run, run->stack[index], 0.0);
			} else {
				error = cff_line(run, 0.0, run->stack[index]);
			}

			/* Reports why the line was refused, then turns. */
			if (error != 0)
				return error;
			across = !across;
		}

		break;
	case 8:
	case 24:
	case 25:
		/* The curves of six arguments, and their mixes with lines. */
		error = cff_curves(run, operator);
		if (error != 0)
			return error;
		break;
	case 26:
	case 27:
		/* The curves whose ends are flat. */
		error = cff_tangent_curves(run, operator);
		if (error != 0)
			return error;
		break;
	default:
		/* The alternating curves. */
		error = cff_alternating_curves(run, operator);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the path is drawn. */
	return 0;
}

/* Runs rmoveto, hmoveto or vmoveto, before which the width may stand. */
static int
cff_move_operator(
	struct cff_run *run,
	unsigned operator)
{
	double dx;
	double dy;
	unsigned wanted;
	int extra;
	int error;

	/* rmoveto takes two numbers, the others one. */
	wanted = 1;
	if (operator == 21U)
		wanted = 2;

	/* A number more than it takes is the width. */
	extra = 0;
	if (run->count == wanted + 1U)
		extra = 1;
	cff_width(run, extra);
	if (run->count != wanted)
		return EINVAL;

	/* The displacement by the operator. */
	dx = 0.0;
	dy = 0.0;
	if (operator == 21U) {
		dx = run->stack[0];
		dy = run->stack[1];
	} else if (operator == 22U) {
		dx = run->stack[0];
	} else {
		dy = run->stack[0];
	}

	/* Starts a contour there. */
	error = cff_move(run, dx, dy);
	if (error != 0)
		return error;

	/* Succeeded: the pen has moved. */
	return 0;
}

/* Runs rrcurveto, rcurveline and rlinecurve: curves of six arguments, with a line after or before them. */
static int
cff_curves(
	struct cff_run *run,
	unsigned operator)
{
	const double *s;
	unsigned curves_start;
	unsigned curves_end;
	unsigned lines;
	unsigned index;
	int error;

	/* Which arguments are curves and which the lines. */
	curves_start = 0;
	curves_end = run->count;
	lines = 0;
	if (operator == 8U) {
		/* rrcurveto: groups of six. */
		if (run->count < 6U || (run->count % 6U) != 0)
			return EINVAL;
	} else if (operator == 24U) {
		/* rcurveline: curves, then one line. */
		if (run->count < 8U || ((run->count - 2U) % 6U) != 0)
			return EINVAL;
		curves_end = run->count - 2U;
		lines = curves_end;
	} else {
		/* rlinecurve: lines, then one curve. */
		if (run->count < 8U || (run->count % 2U) != 0)
			return EINVAL;
		curves_start = run->count - 6U;

		/* The lines before the curve. */
		for (index = 0; index < curves_start; index += 2U) {
			error = cff_line(run, run->stack[index], run->stack[index + 1U]);
			if (error != 0)
				return error;
		}
	}

	/* The curves. */
	for (index = curves_start; index < curves_end; index += 6U) {
		s = run->stack + index;
		error = cff_curve(run, s[0], s[1], s[2], s[3], s[4], s[5]);
		if (error != 0)
			return error;
	}

	/* rcurveline's last line. */
	if (operator == 24U) {
		error = cff_line(run, run->stack[lines], run->stack[lines + 1U]);
		if (error != 0)
			return error;
	}

	/* Succeeded: the curves are drawn. */
	return 0;
}

/*
 * Runs vvcurveto and hhcurveto: groups of four that start and end vertical
 * (or horizontal), with an optional first number across (or up) for the
 * first curve.
 */
static int
cff_tangent_curves(
	struct cff_run *run,
	unsigned operator)
{
	const double *s;
	double first;
	unsigned index;
	int error;

	/* Four numbers a curve, with one more at the front at most. */
	if (run->count < 4U || (run->count % 4U) > 1U)
		return EINVAL;

	/* The optional number at the front. */
	index = 0;
	first = 0.0;
	if ((run->count % 4U) == 1U) {
		first = run->stack[0];
		index = 1;
	}

	/* The groups of four; only the first curve takes the number at the front. */
	for (; index + 3U < run->count; index += 4U) {
		s = run->stack + index;
		if (operator == 26U) {
			error = cff_curve(run, first, s[0], s[1], s[2], 0.0, s[3]);
		} else {
			error = cff_curve(run, s[0], first, s[1], s[2], s[3], 0.0);
		}

		/* Reports why the curve was refused. */
		if (error != 0)
			return error;
		first = 0.0;
	}

	/* Succeeded: the curves are drawn. */
	return 0;
}

/*
 * Runs vhcurveto and hvcurveto: curves that start vertical (or horizontal)
 * and end the other way, in turn; the last may have a fifth number for its
 * end's other coordinate.
 */
static int
cff_alternating_curves(
	struct cff_run *run,
	unsigned operator)
{
	const double *s;
	double last;
	unsigned across;
	unsigned index;
	int error;

	/* Four numbers a curve, with one more at the end at most. */
	if (run->count < 4U || (run->count % 4U) > 1U)
		return EINVAL;

	/* hvcurveto starts across, vhcurveto up. */
	across = 0;
	if (operator == 31U)
		across = 1;

	/* Each group of four, with the fifth on the last. */
	for (index = 0; index + 3U < run->count; index += 4U) {
		s = run->stack + index;
		last = 0.0;
		if (index + 5U == run->count)
			last = s[4];
		if (across) {
			error = cff_curve(run, s[0], 0.0, s[1], s[2], last, s[3]);
		} else {
			error = cff_curve(run, 0.0, s[0], s[1], s[2], s[3], last);
		}

		/* Reports why the curve was refused; the next curve starts the other way. */
		if (error != 0)
			return error;
		across = !across;
	}

	/* Succeeded: the curves are drawn. */
	return 0;
}

/* Runs an escaped operator: the flexes, and the arithmetic that leaves its result on the stack. */
static int
cff_escape(
	struct cff_run *run,
	unsigned operator)
{
	int error;

	/* By the operator. */
	switch (operator) {
	case 34:
	case 35:
	case 36:
	case 37:
		/* The flexes draw their two curves and empty the stack. */
		error = cff_flex(run, operator);
		if (error != 0)
			return error;
		run->count = 0;
		break;
	case 3:
	case 4:
	case 5:
	case 9:
	case 10:
	case 11:
	case 12:
	case 14:
	case 15:
	case 24:
	case 26:
		/* The arithmetic. */
		error = cff_arithmetic(run, operator);
		if (error != 0)
			return error;
		break;
	case 18:
	case 20:
	case 21:
	case 22:
	case 23:
	case 27:
	case 28:
	case 29:
	case 30:
		/* The operators that move the stack and the transient array. */
		error = cff_stack_operator(run, operator);
		if (error != 0)
			return error;
		break;
	default:
		/* An escaped operator Type 2 does not have. */
		return EINVAL;
	}

	/* Succeeded: the operator has run. */
	return 0;
}

/* Draws the two curves of flex, hflex, hflex1 or flex1 (flex's depth is not used: they are always curves). */
static int
cff_flex(
	struct cff_run *run,
	unsigned operator)
{
	const double *s;
	double dx;
	double dy;
	double across;
	double up;
	unsigned index;
	unsigned wanted;
	int error;

	/* The number of arguments of each: hflex, flex, hflex1, flex1. */
	wanted = 7;
	if (operator == 35U)
		wanted = 13;
	if (operator == 36U)
		wanted = 9;
	if (operator == 37U)
		wanted = 11;

	/* A flex is a path operator: no width may follow. */
	cff_width(run, 0);
	if (run->count != wanted)
		return EINVAL;
	s = run->stack;

	/* By the operator. */
	if (operator == 35U) {
		/* flex: six displacements for each curve. */
		error = cff_curve(run, s[0], s[1], s[2], s[3], s[4], s[5]);
		if (error != 0)
			return error;
		error = cff_curve(run, s[6], s[7], s[8], s[9], s[10], s[11]);
	} else if (operator == 34U) {
		/* hflex: level ends, the middle raised by the third number. */
		error = cff_curve(run, s[0], 0.0, s[1], s[2], s[3], 0.0);
		if (error != 0)
			return error;
		error = cff_curve(run, s[4], 0.0, s[5], -s[2], s[6], 0.0);
	} else if (operator == 36U) {
		/* hflex1: back to the start's height. */
		error = cff_curve(run, s[0], s[1], s[2], s[3], s[4], 0.0);
		if (error != 0)
			return error;
		error = cff_curve(run, s[5], 0.0, s[6], s[7], s[8], -(s[1] + s[3] + s[7]));
	} else {
		/* flex1: the last point's coordinate along the longer way, the other back to the start. */
		dx = 0.0;
		dy = 0.0;
		for (index = 0; index < 10U; index += 2U) {
			dx += s[index];
			dy += s[index + 1U];
		}

		/* The first curve, then the second along the longer way. */
		error = cff_curve(run, s[0], s[1], s[2], s[3], s[4], s[5]);
		if (error != 0)
			return error;
		across = fabs(dx);
		up = fabs(dy);
		if (across > up) {
			error = cff_curve(run, s[6], s[7], s[8], s[9], s[10], -dy);
		} else {
			error = cff_curve(run, s[6], s[7], s[8], s[9], -dx, s[10]);
		}
	}

	/* Reports why the second curve was refused. */
	if (error != 0)
		return error;

	/* Succeeded: the two curves are drawn. */
	return 0;
}

/* Runs an arithmetic operator on the top of the stack. */
static int
cff_arithmetic(
	struct cff_run *run,
	unsigned operator)
{
	double a;
	double b;
	double result;

	/* not, abs, neg and sqrt take one number and leave one. */
	if (operator == 5U || operator == 9U || operator == 14U || operator == 26U) {
		if (run->count < 1U)
			return EINVAL;
		a = run->stack[run->count - 1U];
		result = 0.0;
		if (operator == 5U) {
			if (a == 0.0)
				result = 1.0;
		} else if (operator == 9U) {
			result = fabs(a);
		} else if (operator == 14U) {
			result = -a;
		} else {
			/* Refuses the root of a negative number. */
			if (!(a >= 0.0))
				return EINVAL;
			result = sqrt(a);
		}

		/* The number becomes the result. */
		run->stack[run->count - 1U] = result;
		return 0;
	}

	/* The others take two. */
	if (run->count < 2U)
		return EINVAL;
	a = run->stack[run->count - 2U];
	b = run->stack[run->count - 1U];
	result = 0.0;

	/* By the operator. */
	switch (operator) {
	case 3:
		if (a != 0.0 && b != 0.0)
			result = 1.0;
		break;
	case 4:
		if (a != 0.0 || b != 0.0)
			result = 1.0;
		break;
	case 10:
		result = a + b;
		break;
	case 11:
		result = a - b;
		break;
	case 12:
		/* Refuses a division by zero. */
		if (b == 0.0)
			return EINVAL;
		result = a / b;
		break;
	case 15:
		if (a == b)
			result = 1.0;
		break;
	default:
		result = a * b;
		break;
	}

	/* The two numbers become the result; one that is not finite is refused where it is used. */
	run->count--;
	run->stack[run->count - 1U] = result;
	return 0;
}

/* Runs drop, put, get, ifelse, random, dup, exch, index or roll. */
static int
cff_stack_operator(
	struct cff_run *run,
	unsigned operator)
{
	double a;
	double b;
	long place;
	int error;

	/* By the operator. */
	switch (operator) {
	case 18:
		/* drop. */
		if (run->count < 1U)
			return EINVAL;
		run->count--;
		break;
	case 20:
		/* put: a number into the transient array, at an index checked before it is converted. */
		if (run->count < 2U)
			return EINVAL;
		error = cff_whole(run->stack[run->count - 1U], 0.0, (double)(CFF_TRANSIENT_MAX - 1), &place);
		if (error != 0)
			return error;
		run->transient[place] = run->stack[run->count - 2U];
		run->count -= 2U;
		break;
	case 21:
		/* get: a number from the transient array. */
		if (run->count < 1U)
			return EINVAL;
		error = cff_whole(run->stack[run->count - 1U], 0.0, (double)(CFF_TRANSIENT_MAX - 1), &place);
		if (error != 0)
			return error;
		run->stack[run->count - 1U] = run->transient[place];
		break;
	case 22:
		/* ifelse: s1 s2 v1 v2 leaves s1 when v1 <= v2, else s2. */
		if (run->count < 4U)
			return EINVAL;
		if (run->stack[run->count - 2U] > run->stack[run->count - 1U])
			run->stack[run->count - 4U] = run->stack[run->count - 3U];
		run->count -= 3U;
		break;
	case 23:
		/* random: a fixed number in (0, 1], so that a glyph draws the same each time. */
		error = cff_push(run, 0.5);
		if (error != 0)
			return error;
		break;
	case 27:
		/* dup. */
		if (run->count < 1U)
			return EINVAL;
		error = cff_push(run, run->stack[run->count - 1U]);
		if (error != 0)
			return error;
		break;
	case 28:
		/* exch. */
		if (run->count < 2U)
			return EINVAL;
		a = run->stack[run->count - 1U];
		b = run->stack[run->count - 2U];
		run->stack[run->count - 1U] = b;
		run->stack[run->count - 2U] = a;
		break;
	case 29:
		/* index: a copy of the i-th number under i, the top one for a negative i. */
		if (run->count < 2U)
			return EINVAL;
		error = cff_whole(run->stack[run->count - 1U], -1e6, (double)run->count - 2.0, &place);
		if (error != 0)
			return error;
		if (place < 0)
			place = 0;
		run->stack[run->count - 1U] = run->stack[run->count - 2U - (unsigned)place];
		break;
	default:
		/* roll. */
		error = cff_roll(run);
		if (error != 0)
			return error;
		break;
	}

	/* Succeeded: the operator has run. */
	return 0;
}

/*
 * roll: N J turns the top N numbers up by J places (down for a negative J),
 * in one pass through a copy of them.
 */
static int
cff_roll(
	struct cff_run *run)
{
	double turned[CFF_STACK_MAX];
	double *low;
	long size;
	long shift;
	int error;

	/* Refuses a stack without N and J. */
	if (run->count < 2U)
		return EINVAL;

	/* J and N come off the stack; N is how many of the numbers left are turned. */
	error = cff_whole(run->stack[run->count - 1U], -1e9, 1e9, &shift);
	if (error != 0)
		return error;
	error = cff_whole(run->stack[run->count - 2U], 0.0, (double)(run->count - 2U), &size);
	if (error != 0)
		return error;
	run->count -= 2U;

	/* Turning none changes nothing. */
	if (size == 0)
		return 0;

	/* The places each number moves up, within N. */
	shift %= size;
	if (shift < 0)
		shift += size;

	/* Moves the lower part of the top N up and the upper part to the bottom, then copies them back. */
	low = run->stack + run->count - (unsigned)size;
	memcpy(turned + shift, low, (size_t)(size - shift) * sizeof(*low));
	memcpy(turned, low + (size - shift), (size_t)shift * sizeof(*low));
	memcpy(low, turned, (size_t)size * sizeof(*low));

	/* Succeeded: the numbers are turned. */
	return 0;
}

/* Pushes a number, refusing one past the stack's limit. */
static int
cff_push(
	struct cff_run *run,
	double value)
{
	/* Refuses a full stack. */
	if (run->count >= CFF_STACK_MAX)
		return EINVAL;
	run->stack[run->count] = value;
	run->count++;

	/* Succeeded: the number is on top. */
	return 0;
}

/*
 * At the first operator that empties the stack, drops the width from the
 * bottom when extra says there is one number more than the operator takes.
 * The widths come from hmtx, so it is not kept.
 */
static void
cff_width(
	struct cff_run *run,
	int extra)
{
	unsigned index;

	/* Only the first such operator may carry it. */
	if (run->width_seen)
		return;
	run->width_seen = 1;

	/* No width given. */
	if (!extra || run->count == 0)
		return;

	/* Takes the bottom number off. */
	for (index = 1; index < run->count; index++)
		run->stack[index - 1U] = run->stack[index];
	run->count--;
}

/* Counts the stems the pairs on the stack declare, for a stem hint or hintmask's implied vertical stems. */
static int
cff_stems(
	struct cff_run *run)
{
	int extra;

	/* A width may stand before the first pairs. */
	extra = 0;
	if ((run->count % 2U) == 1U)
		extra = 1;
	cff_width(run, extra);

	/* Stems are pairs. */
	if ((run->count % 2U) != 0)
		return EINVAL;

	/* Refuses more stems than a glyph may have. */
	run->stems += run->count / 2U;
	if (run->stems > CFF_STEMS_MAX)
		return EINVAL;
	run->count = 0;

	/* Succeeded: the stems are counted. */
	return 0;
}

/* Calls a local or global subroutine by the number on the top of the stack, plus the bias. */
static int
cff_call(
	struct cff_run *run,
	int global,
	unsigned depth)
{
	const struct truetype_cff_index *subroutines;
	const uint8_t *bytes;
	uint32_t length;
	long number;
	long bias;
	int error;

	/* The subroutines called. */
	subroutines = &run->private->subrs;
	if (global)
		subroutines = &run->cff->globals;

	/* The number comes off the stack; one far from any INDEX is refused before it is converted. */
	if (run->count < 1U)
		return EINVAL;
	error = cff_whole(run->stack[run->count - 1U], -70000.0, 70000.0, &number);
	if (error != 0)
		return error;
	run->count--;

	/* The bias, by how many subroutines there are. */
	bias = 107;
	if (subroutines->count >= 1240U)
		bias = 1131;
	if (subroutines->count >= 33900U)
		bias = 32768;
	number += bias;

	/* Refuses a subroutine the font does not have. */
	if (number < 0 || (uint32_t)number >= subroutines->count)
		return EINVAL;

	/* Refuses calls nested too deep, which subroutines that call each other would. */
	if (depth >= CFF_CALL_DEPTH_MAX)
		return EINVAL;

	/* The subroutine's bytes. */
	error = cff_index_get(subroutines, (uint32_t)number, &bytes, &length);
	if (error != 0)
		return error;

	/* Runs it, one level deeper. */
	error = cff_run_bytes(run, bytes, length, depth + 1U);
	if (error != 0)
		return error;

	/* Succeeded: the subroutine has run. */
	return 0;
}

/* Gives a point of the charstring's units in the face's design units. */
static void
cff_transform(
	const struct cff_run *run,
	double x,
	double y,
	double *across,
	double *up)
{
	const double *matrix;

	/* x' = a x + c y + e, y' = b x + d y + f. */
	matrix = run->private->matrix;
	*across = matrix[0] * x + matrix[2] * y + matrix[4];
	*up = matrix[1] * x + matrix[3] * y + matrix[5];
}

/*
 * Appends one point, in design units, to the contour being drawn, writing it
 * only where the caller's array has room.
 */
static int
cff_point(
	struct cff_run *run,
	double x,
	double y,
	unsigned on_curve)
{
	struct truetype_glyph_outline *outline;
	struct truetype_outline_point *point;
	double across;
	double up;

	/* Refuses a coordinate out of any glyph's reach, which also refuses one that is not a number. */
	across = fabs(x);
	up = fabs(y);
	if (!(across <= CFF_COORDINATE_MAX) || !(up <= CFF_COORDINATE_MAX))
		return EINVAL;

	/* Refuses more points than any outline is read with. */
	outline = run->outline;
	if (outline->point_count >= CONTOUR_POINTS_MAX)
		return ENOTSUP;

	/* Writes it where there is room. */
	if (outline->point_count < outline->point_capacity) {
		point = &outline->points[outline->point_count];
		point->x = (float)x;
		point->y = (float)y;
		point->on_curve = on_curve;
	}

	/* Remembers it as the contour's end so far. */
	run->last_x = (float)x;
	run->last_y = (float)y;
	outline->point_count++;

	/* Succeeded: the point is counted. */
	return 0;
}

/* Ends the contour being drawn and starts another at a displacement from the pen. */
static int
cff_move(
	struct cff_run *run,
	double dx,
	double dy)
{
	int error;

	/* The contour before it is finished. */
	error = cff_close(run);
	if (error != 0)
		return error;

	/* Moves the pen. */
	run->x += dx;
	run->y += dy;

	/* Starts the next one there. */
	error = cff_begin(run);
	if (error != 0)
		return error;

	/* Succeeded: a contour is open. */
	return 0;
}

/* Starts a contour at the pen, with its first point. */
static int
cff_begin(
	struct cff_run *run)
{
	double x;
	double y;
	int error;

	/* The contour's points start here. */
	run->contour_start = run->outline->point_count;
	run->open = 1;

	/* The first point. */
	cff_transform(run, run->x, run->y, &x, &y);
	error = cff_point(run, x, y, 1U);
	if (error != 0)
		return error;

	/* Remembers where it is, to close the contour. */
	run->first_x = run->last_x;
	run->first_y = run->last_y;

	/* Succeeded: the contour is open. */
	return 0;
}

/* Draws a line by a displacement. */
static int
cff_line(
	struct cff_run *run,
	double dx,
	double dy)
{
	double x;
	double y;
	int error;

	/* A line without a move starts its contour where the pen is. */
	if (!run->open) {
		error = cff_begin(run);
		if (error != 0)
			return error;
	}

	/* The line to the new point. */
	run->x += dx;
	run->y += dy;
	cff_transform(run, run->x, run->y, &x, &y);
	error = cff_point(run, x, y, 1U);
	if (error != 0)
		return error;

	/* Succeeded: the line is drawn. */
	return 0;
}

/*
 * Draws a cubic curve by three displacements, each from the point before,
 * as quadratic curves: the curve is split into equal parts of its parameter,
 * as many as keep each part's quadratic within the tolerance.
 */
static int
cff_curve(
	struct cff_run *run,
	double dx1,
	double dy1,
	double dx2,
	double dy2,
	double dx3,
	double dy3)
{
	double px[4];
	double py[4];
	double user_x[4];
	double user_y[4];
	double cx;
	double cy;
	double bx;
	double by;
	double ax;
	double ay;
	double start;
	double end;
	double span;
	double q0x;
	double q0y;
	double q1x;
	double q1y;
	double q2x;
	double q2y;
	double q3x;
	double q3y;
	unsigned pieces;
	unsigned piece;
	unsigned index;
	int error;

	/* A curve without a move starts its contour where the pen is. */
	if (!run->open) {
		error = cff_begin(run);
		if (error != 0)
			return error;
	}

	/* The four points of the curve in the charstring's units. */
	user_x[0] = run->x;
	user_y[0] = run->y;
	user_x[1] = user_x[0] + dx1;
	user_y[1] = user_y[0] + dy1;
	user_x[2] = user_x[1] + dx2;
	user_y[2] = user_y[1] + dy2;
	user_x[3] = user_x[2] + dx3;
	user_y[3] = user_y[2] + dy3;
	run->x = user_x[3];
	run->y = user_y[3];

	/* The same in design units, where the closeness is measured. */
	for (index = 0; index < 4U; index++) {
		cff_transform(run, user_x[index], user_y[index], &px[index], &py[index]);

		/* Refuses a control point out of reach before anything is computed with it. */
		start = fabs(px[index]);
		end = fabs(py[index]);
		if (!(start <= CFF_COORDINATE_MAX) || !(end <= CFF_COORDINATE_MAX))
			return EINVAL;
	}

	/* The curve as a polynomial: B(t) = P0 + t (c + t (b + t a)). */
	cx = 3.0 * (px[1] - px[0]);
	cy = 3.0 * (py[1] - py[0]);
	bx = 3.0 * (px[2] - 2.0 * px[1] + px[0]);
	by = 3.0 * (py[2] - 2.0 * py[1] + py[0]);
	ax = px[3] - 3.0 * px[2] + 3.0 * px[1] - px[0];
	ay = py[3] - 3.0 * py[2] + 3.0 * py[1] - py[0];
	pieces = cff_pieces(run, px, py);
	span = 1.0 / (double)pieces;

	/* Each part: its ends and its end tangents, then the one quadratic control point closest to them. */
	q0x = px[0];
	q0y = py[0];
	for (piece = 0; piece < pieces; piece++) {
		start = (double)piece * span;
		end = (double)(piece + 1U) * span;

		/* The part's end; the last one is the curve's own, not a rounded one. */
		q3x = px[0] + end * (cx + end * (bx + end * ax));
		q3y = py[0] + end * (cy + end * (by + end * ay));
		if (piece + 1U == pieces) {
			q3x = px[3];
			q3y = py[3];
		}

		/* The cubic control points of the part, from the tangents at its ends. */
		q1x = q0x + (cx + start * (2.0 * bx + start * 3.0 * ax)) * span / 3.0;
		q1y = q0y + (cy + start * (2.0 * by + start * 3.0 * ay)) * span / 3.0;
		q2x = q3x - (cx + end * (2.0 * bx + end * 3.0 * ax)) * span / 3.0;
		q2y = q3y - (cy + end * (2.0 * by + end * 3.0 * ay)) * span / 3.0;

		/* The quadratic's control point, then the part's end on the curve. */
		error = cff_point(run, (3.0 * q1x + 3.0 * q2x - q0x - q3x) / 4.0, (3.0 * q1y + 3.0 * q2y - q0y - q3y) / 4.0, 0);
		if (error != 0)
			return error;
		error = cff_point(run, q3x, q3y, 1U);
		if (error != 0)
			return error;
		q0x = q3x;
		q0y = q3y;
	}

	/* Succeeded: the curve is drawn. */
	return 0;
}

/*
 * Tells how many quadratic pieces a cubic (its points in design units) is
 * split into.  The furthest a quadratic strays from the cubic it stands for
 * is sqrt(3) / 36 of the cubic's third difference, which falls by the cube
 * of the number of pieces.
 */
static unsigned
cff_pieces(
	const struct cff_run *run,
	const double *x,
	const double *y)
{
	double third_x;
	double third_y;
	double length;
	double wanted;

	/* The third difference of the four points. */
	third_x = x[3] - 3.0 * x[2] + 3.0 * x[1] - x[0];
	third_y = y[3] - 3.0 * y[2] + 3.0 * y[1] - y[0];
	length = sqrt(third_x * third_x + third_y * third_y);

	/* The pieces that keep the error within the tolerance. */
	wanted = cbrt(length * sqrt(3.0) / 36.0 / run->cff->tolerance);
	if (!(wanted > 1.0))
		return 1;
	if (wanted >= (double)CFF_PIECES_MAX)
		return CFF_PIECES_MAX;

	/* The next whole number up. */
	wanted = ceil(wanted);
	return (unsigned)wanted;
}

/*
 * Ends the contour being drawn: a last point on its first is dropped, as a
 * contour closes itself, and one of fewer than three points is not a
 * contour at all.
 */
static int
cff_close(
	struct cff_run *run)
{
	struct truetype_glyph_outline *outline;
	uint32_t points;

	/* Nothing is open. */
	if (!run->open)
		return 0;
	run->open = 0;
	outline = run->outline;

	/* Drops a last point that repeats the first. */
	points = outline->point_count - run->contour_start;
	if (points >= 2U && run->last_x == run->first_x && run->last_y == run->first_y) {
		outline->point_count--;
		points--;
	}

	/* A contour of fewer than three points draws nothing. */
	if (points < 3U) {
		outline->point_count = run->contour_start;
		return 0;
	}

	/* Refuses more contours than any outline is read with. */
	if (outline->contour_count >= CONTOUR_POINTS_MAX)
		return ENOTSUP;

	/* Records where the contour ends. */
	if (outline->contour_count < outline->contour_capacity)
		outline->contour_ends[outline->contour_count] = outline->point_count - 1U;
	outline->contour_count++;

	/* Succeeded: the contour is closed. */
	return 0;
}
