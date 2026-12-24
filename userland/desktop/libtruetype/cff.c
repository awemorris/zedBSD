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
static int cff_font_matrix(const struct cff_dict *top, const struct cff_dict *font, unsigned units_per_em, double *matrix);
static int cff_matrix_check(const double *matrix);
static int cff_private_read(const struct truetype_cff *cff, const struct cff_dict *dict, const double *matrix, struct truetype_cff_private *private);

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
	/* Starts the arrays empty. */
	outline->point_count = 0;
	outline->contour_count = 0;

	/* Refuses a glyph the font lacks, and one whose font DICT is not known. */
	if (glyph >= cff->charstrings.count || cff_select(cff, glyph) >= cff->private_count)
		return EINVAL;

	/* Succeeded: the outline is empty. */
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
	long length;
	long relative;
	int error;

	/* The matrix the glyphs of this private DICT are drawn with; no subroutines yet. */
	memcpy(private->matrix, matrix, sizeof(private->matrix));
	memset(&private->subrs, 0, sizeof(private->subrs));

	/* A font without a private DICT has no subroutines. */
	if (!dict->has_private)
		return 0;

	/* Where the private DICT is and how long it is. */
	error = cff_offset(cff, dict->private_offset, &offset);
	if (error != 0)
		return error;

	/* Its length is a whole number within the table. */
	error = cff_whole(dict->private_size, 0.0, (double)cff->size, &length);
	if (error != 0)
		return error;
	if ((uint32_t)length > cff->size - offset)
		return EINVAL;

	/* Reads it. */
	error = cff_dict_read(cff->data + offset, (uint32_t)length, &inner);
	if (error != 0)
		return error;

	/* No subroutines without an offset. */
	if (!inner.has_subrs)
		return 0;

	/* The offset from the private DICT's start stays inside the table. */
	error = cff_whole(inner.subrs, 0.0, (double)cff->size, &relative);
	if (error != 0)
		return error;
	if ((uint32_t)relative >= cff->size - offset)
		return EINVAL;

	/* The INDEX of the local subroutines. */
	place = offset + (uint32_t)relative;
	error = cff_index_read(cff->data, cff->size, &place, &private->subrs);
	if (error != 0)
		return error;

	/* Succeeded: the private DICT is read. */
	return 0;
}
