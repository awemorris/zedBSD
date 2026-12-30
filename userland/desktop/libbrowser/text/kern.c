/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The kerning of a font file: how far two glyphs that follow one another are
 * moved together or apart, such as the A and the V of "AV".
 *
 * It is read from the pair adjustments (lookup type 2, also when an
 * extension lookup, type 9, holds them) of the 'kern' feature of the file's
 * GPOS table, and from the pairs of its 'kern' table (version 0, format 0)
 * when GPOS has no such feature.  The feature is the one of the language
 * system whose ligatures are formed (text_table_lang_sys).  Each lookup adds
 * the advance its first subtable with the pair gives the first glyph; the
 * other adjustments of a pair (the placements, and those of the second
 * glyph), the lookups of other types, the flags of a lookup and the changes a
 * variable font makes to the values are not followed.
 *
 * The single adjustments (type 1) of the 'palt' and 'halt' features, which
 * draw full-width glyphs in the room their ink needs and punctuation in half
 * of it, are read with it, and those of 'vpal' and 'vhal', which do the same
 * along a vertical line, for the text that asks for them.
 *
 * What a pair was found to take is kept in a small table with the file's
 * bytes: the layout, the painting and the caret ask for the same pairs over
 * and over.  Any thread may read and write an entry, which is one word that
 * names its pair.
 */

#include "text/text.h"
#include "userland/desktop/portable.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* The most lookups of the feature and subtables of them that are read. */
#define KERN_LOOKUPS	64U
#define KERN_TABLES	128U

/* The entries of the table of pairs (a power of two), and the bit of one that holds a pair. */
#define KERN_PAIRS	1024U
#define KERN_PAIR_SET	((uint64_t)1 << 48)

/* The type of a lookup that adjusts one glyph, and of one that adjusts a pair. */
#define KERN_SINGLE	1U
#define KERN_PAIR	2U

/* The subtables of a feature in the order they apply, each with the number of its lookup. */
struct kern_list {
	unsigned count;
	uint32_t tables[KERN_TABLES];
	uint16_t lookups[KERN_TABLES];
};

/* The kerning of a font file (its subtables, or the pairs of the older table), and the alternates of its glyphs' places and advances. */
struct text_kern {
	unsigned units_per_em;
	struct kern_list kern;
	struct kern_list palt;
	struct kern_list halt;
	struct kern_list vpal;
	struct kern_list vhal;
	uint32_t old_pairs;
	unsigned old_count;
	/* The pairs asked for: the glyphs (bits 32 to 47 and 16 to 31), the units they take (0 to 15) and KERN_PAIR_SET. */
	uint64_t pairs[KERN_PAIRS];
};

static size_t kern_table(const struct wb_buffer *data, const char *tag, size_t least);
static void kern_read_positions(const struct wb_buffer *data, size_t gpos, const char *tag, unsigned type, struct kern_list *found);
static void kern_add_lookup(const struct wb_buffer *data, size_t lookups, unsigned lookup, unsigned wanted, struct kern_list *found);
static void kern_read_old(const struct wb_buffer *data, size_t table, struct text_kern *kern);
static int kern_find(const struct wb_buffer *data, const struct text_kern *kern, unsigned first, unsigned second);
static void kern_apply_single(const struct wb_buffer *data, const struct kern_list *list, unsigned glyph, int vertical, int *place, int *advance);
static int kern_single(const struct wb_buffer *data, size_t table, unsigned glyph, int vertical, int *place, int *advance);
static int kern_pair(const struct wb_buffer *data, size_t table, unsigned first, unsigned second, int *units);
static int kern_pair_listed(const struct wb_buffer *data, size_t set, size_t record, size_t advance, unsigned second, int *units);
static unsigned kern_class(const struct wb_buffer *data, size_t table, unsigned glyph);
static int kern_find_old(const struct wb_buffer *data, const struct text_kern *kern, unsigned first, unsigned second);
static unsigned kern_value_words(unsigned format);
static int kern_signed(unsigned value);

/*
 * Reads the kerning of a font file, once: bytes->kern is made when it has
 * any.  The caller lets no other thread read or ask for it meanwhile.
 */
void
text_kern_read(
	struct text_bytes *bytes)
{
	const struct wb_buffer *data;
	struct text_kern *kern;
	size_t head;
	size_t gpos;
	size_t old;

	/* Only the first face opened on the file reads it. */
	if (bytes->kern_read)
		return;
	bytes->kern_read = 1;
	data = &bytes->data;

	/* A file with neither table, or without the size of its em, has none. */
	head = kern_table(data, "head", 54U);
	gpos = kern_table(data, "GPOS", 10U);
	old = kern_table(data, "kern", 4U);
	if (head == 0 || (gpos == 0 && old == 0))
		return;

	/* Without memory the text is set without kerning. */
	kern = calloc(1, sizeof(*kern));
	if (kern == NULL)
		return;
	if (!text_table_u16(data, head + 18U, &kern->units_per_em) || kern->units_per_em == 0) {
		free(kern);
		return;
	}

	/* The feature's pairs, else the older table's. */
	if (gpos != 0) {
		kern_read_positions(data, gpos, "kern", KERN_PAIR, &kern->kern);
		kern_read_positions(data, gpos, "palt", KERN_SINGLE, &kern->palt);
		kern_read_positions(data, gpos, "halt", KERN_SINGLE, &kern->halt);
		kern_read_positions(data, gpos, "vpal", KERN_SINGLE, &kern->vpal);
		kern_read_positions(data, gpos, "vhal", KERN_SINGLE, &kern->vhal);
	}
	if (kern->kern.count == 0 && old != 0)
		kern_read_old(data, old, kern);
	if (kern->kern.count == 0 && kern->old_count == 0 && kern->palt.count == 0 &&
	    kern->halt.count == 0 && kern->vpal.count == 0 && kern->vhal.count == 0) {
		free(kern);
		return;
	}
	bytes->kern = kern;
}

/*
 * Reports how much wider (narrower when negative) the advance of a glyph is
 * when another follows it, both of the font file, in 1/64 pixels at a size
 * in pixels; 0 when the file does not move them.
 */
int32_t
text_kern_units(
	const struct text_bytes *bytes,
	unsigned first,
	unsigned second,
	float size)
{
	struct text_kern *kern;
	uint64_t *entry;
	uint64_t pair;
	uint64_t kept;
	int units;

	/* A glyph's number has 16 bits in the tables. */
	kern = bytes->kern;
	if (kern == NULL || first == 0 || second == 0 || first > UINT16_MAX || second > UINT16_MAX)
		return 0;

	/* What was found for the pair before, else what the tables say of it. */
	pair = KERN_PAIR_SET | ((uint64_t)first << 32) | ((uint64_t)second << 16);
	entry = &kern->pairs[(first * 31U + second) & (KERN_PAIRS - 1U)];
	kept = portable_atomic_load(entry, PORTABLE_RELAXED);
	if ((kept & ~(uint64_t)UINT16_MAX) == pair) {
		units = kern_signed((unsigned)(kept & UINT16_MAX));
	} else {
		units = kern_find(&bytes->data, kern, first, second);
		portable_atomic_store(entry, pair | (uint64_t)(uint16_t)units, PORTABLE_RELAXED);
	}

	/* Most pairs take nothing. */
	if (units == 0)
		return 0;
	return (int32_t)lroundf((float)units * size * 64.0f / (float)kern->units_per_em);
}

/*
 * Reports what the alternates asked for (TEXT_ALTERNATE_* bits) of a glyph of the font file change, in 1/64 pixels at a
 * size in pixels: how far along the line past the pen it is drawn (*place) and how much longer its advance is; both 0
 * for a glyph they do not change.  'palt' and 'halt' change them across a line, 'vpal' and 'vhal' down a vertical one;
 * what the features give adds up.
 */
void
text_alternate_units(
	const struct text_bytes *bytes,
	unsigned glyph,
	unsigned alternates,
	float size,
	int32_t *place,
	int32_t *advance)
{
	const struct text_kern *kern;
	float scale;
	int moved;
	int wider;

	/* Only a file with positioning. */
	*place = 0;
	*advance = 0;
	kern = bytes->kern;
	if (kern == NULL || glyph == 0 || glyph > UINT16_MAX)
		return;

	/* Each feature asked for adds what it changes. */
	moved = 0;
	wider = 0;
	if ((alternates & TEXT_ALTERNATE_PALT) != 0)
		kern_apply_single(&bytes->data, &kern->palt, glyph, 0, &moved, &wider);
	if ((alternates & TEXT_ALTERNATE_HALT) != 0)
		kern_apply_single(&bytes->data, &kern->halt, glyph, 0, &moved, &wider);
	if ((alternates & TEXT_ALTERNATE_VPAL) != 0)
		kern_apply_single(&bytes->data, &kern->vpal, glyph, 1, &moved, &wider);
	if ((alternates & TEXT_ALTERNATE_VHAL) != 0)
		kern_apply_single(&bytes->data, &kern->vhal, glyph, 1, &moved, &wider);

	/* From the font's units. */
	scale = size * 64.0f / (float)kern->units_per_em;
	*place = (int32_t)lroundf((float)moved * scale);
	*advance = (int32_t)lroundf((float)wider * scale);

	/* What a vertical alternate changes of an advance down a line is taken in whole pixels. */
	if ((alternates & (TEXT_ALTERNATE_VPAL | TEXT_ALTERNATE_VHAL)) != 0)
		*advance = (int32_t)lroundf((float)wider * scale / 64.0f) * 64;
}

/* Adds what one feature's lookups change for a glyph: the first subtable of each lookup with the glyph adjusts it. */
static void
kern_apply_single(
	const struct wb_buffer *data,
	const struct kern_list *list,
	unsigned glyph,
	int vertical,
	int *place,
	int *advance)
{
	unsigned index;
	int found;

	/* Each lookup in turn. */
	found = 0;
	for (index = 0; index < list->count; index++) {
		if (index > 0 && list->lookups[index] != list->lookups[index - 1U])
			found = 0;
		if (!found)
			found = kern_single(data, list->tables[index], glyph, vertical, place, advance);
	}
}

/* Finds a table of at least some length in the font's directory (a collection has none read here); 0 when it is not there. */
static size_t
kern_table(
	const struct wb_buffer *data,
	const char *tag,
	size_t least)
{
	uint32_t offset;
	uint32_t length;
	unsigned count;
	unsigned index;
	size_t record;

	/* The directory of one font. */
	if (data->length < 12U || memcmp(data->data, "ttcf", 4U) == 0)
		return 0;
	if (!text_table_u16(data, 4U, &count))
		return 0;

	/* The record with the tag, when the table lies inside the file. */
	for (index = 0; index < count; index++) {
		record = 12U + (size_t)index * 16U;
		if (record + 16U > data->length)
			return 0;
		if (memcmp((const unsigned char *)data->data + record, tag, 4U) != 0)
			continue;
		if (!text_table_u32(data, record + 8U, &offset) || !text_table_u32(data, record + 12U, &length))
			return 0;
		if (offset > data->length || data->length - offset < length || length < least)
			return 0;
		return offset;
	}

	/* No record has it. */
	return 0;
}

/* Reads the adjustments of one type that a feature of a GPOS table makes, in the order of its lookup list. */
static void
kern_read_positions(
	const struct wb_buffer *data,
	size_t gpos,
	const char *tag,
	unsigned type,
	struct kern_list *found)
{
	unsigned lookups[KERN_LOOKUPS];
	unsigned lookup_count;
	unsigned major;
	unsigned scripts;
	unsigned features;
	unsigned list;
	unsigned count;
	unsigned named;
	unsigned feature;
	unsigned offset;
	unsigned value;
	unsigned inside;
	unsigned index;
	unsigned at;
	unsigned place;
	size_t lang_sys;
	size_t record;

	/* Version 1, and its script, feature and lookup lists. */
	if (!text_table_u16(data, gpos, &major) || major != 1U)
		return;
	if (!text_table_u16(data, gpos + 4U, &scripts) || scripts == 0)
		return;
	if (!text_table_u16(data, gpos + 6U, &features) || features == 0)
		return;
	if (!text_table_u16(data, gpos + 8U, &list) || list == 0)
		return;
	lang_sys = text_table_lang_sys(data, gpos + scripts);
	if (lang_sys == 0)
		return;
	if (!text_table_u16(data, lang_sys + 4U, &named) || !text_table_u16(data, gpos + features, &count))
		return;

	/* The lookups of the language system's features of the tag, kept sorted and each once. */
	lookup_count = 0;
	for (index = 0; index < named; index++) {
		if (!text_table_u16(data, lang_sys + 6U + (size_t)index * 2U, &feature) || feature >= count)
			break;
		record = gpos + features + 2U + (size_t)feature * 6U;
		if (!text_table_u16(data, record + 4U, &offset))
			break;
		if (memcmp((const unsigned char *)data->data + record, tag, 4U) != 0)
			continue;
		if (!text_table_u16(data, gpos + features + offset + 2U, &inside))
			break;
		for (at = 0; at < inside && lookup_count < KERN_LOOKUPS; at++) {
			if (!text_table_u16(data, gpos + features + offset + 4U + (size_t)at * 2U, &value))
				break;
			for (place = lookup_count; place > 0 && lookups[place - 1U] > value; place--)
				lookups[place] = lookups[place - 1U];
			if (place > 0 && lookups[place - 1U] == value) {
				/* A lookup two features name applies once: what was moved for it goes back. */
				for (; place < lookup_count; place++)
					lookups[place] = lookups[place + 1U];
				continue;
			}
			lookups[place] = value;
			lookup_count++;
		}
	}

	/* Their subtables. */
	for (index = 0; index < lookup_count; index++)
		kern_add_lookup(data, gpos + list, lookups[index], type, found);
}

/* Adds the subtables of one lookup of the wanted type, or those an extension lookup holds. */
static void
kern_add_lookup(
	const struct wb_buffer *data,
	size_t lookups,
	unsigned lookup,
	unsigned wanted,
	struct kern_list *found)
{
	uint32_t extension;
	unsigned count;
	unsigned offset;
	unsigned type;
	unsigned kind;
	unsigned subtables;
	unsigned index;
	size_t table;
	size_t subtable;

	/* The lookup, when it is in the list and may be of the type. */
	if (!text_table_u16(data, lookups, &count) || lookup >= count)
		return;
	if (!text_table_u16(data, lookups + 2U + (size_t)lookup * 2U, &offset))
		return;
	table = lookups + offset;
	if (!text_table_u16(data, table, &type) || !text_table_u16(data, table + 4U, &subtables))
		return;
	if (type != wanted && type != 9U)
		return;

	/* Each subtable (an extension's points to the subtable it holds, of the type it names). */
	for (index = 0; index < subtables && found->count < KERN_TABLES; index++) {
		if (!text_table_u16(data, table + 6U + (size_t)index * 2U, &offset))
			return;
		subtable = table + offset;
		if (type == 9U) {
			if (!text_table_u16(data, subtable + 2U, &kind) || kind != wanted)
				continue;
			if (!text_table_u32(data, subtable + 4U, &extension) || extension > data->length - subtable)
				continue;
			subtable += extension;
		}
		if (subtable >= data->length || subtable > UINT32_MAX)
			continue;
		found->lookups[found->count] = (uint16_t)lookup;
		found->tables[found->count++] = (uint32_t)subtable;
	}
}

/* Finds the pairs of the older 'kern' table: those of its first subtable for horizontal text in sorted pairs. */
static void
kern_read_old(
	const struct wb_buffer *data,
	size_t table,
	struct text_kern *kern)
{
	unsigned version;
	unsigned count;
	unsigned index;
	unsigned length;
	unsigned coverage;
	unsigned pairs;
	size_t at;

	/* The version other than Apple's. */
	if (!text_table_u16(data, table, &version) || version != 0 || !text_table_u16(data, table + 2U, &count))
		return;

	/* The first subtable of format 0 whose values are horizontal kerning (not minimums, nor across the line). */
	at = table + 4U;
	for (index = 0; index < count; index++) {
		if (!text_table_u16(data, at + 2U, &length) || !text_table_u16(data, at + 4U, &coverage) || length < 6U)
			return;
		if ((coverage & 0xff07U) == 1U) {
			/* A long list says less than its length: the file's end bounds it. */
			if (!text_table_u16(data, at + 6U, &pairs) || at + 14U > data->length)
				return;
			if (pairs > (data->length - at - 14U) / 6U)
				pairs = (unsigned)((data->length - at - 14U) / 6U);
			kern->old_pairs = (uint32_t)(at + 14U);
			kern->old_count = pairs;
			return;
		}
		at += length;
	}
}

/* Finds what a pair of glyphs takes in the file's tables, in design units: each lookup adds what the first of its subtables with the pair gives. */
static int
kern_find(
	const struct wb_buffer *data,
	const struct text_kern *kern,
	unsigned first,
	unsigned second)
{
	unsigned index;
	int total;
	int units;
	int found;

	/* The older table has one value for a pair. */
	if (kern->kern.count == 0)
		return kern_find_old(data, kern, first, second);

	/* The subtables of a lookup that found the pair already are passed over. */
	total = 0;
	found = 0;
	for (index = 0; index < kern->kern.count; index++) {
		if (index > 0 && kern->kern.lookups[index] != kern->kern.lookups[index - 1U])
			found = 0;
		if (found)
			continue;
		units = 0;
		found = kern_pair(data, kern->kern.tables[index], first, second, &units);
		total += units;
	}

	/* Kept in 16 bits. */
	if (total > INT16_MAX)
		total = INT16_MAX;
	if (total < INT16_MIN)
		total = INT16_MIN;
	return total;
}

/*
 * Looks a glyph up in one single adjustment subtable: one value for all it covers (format 1), or one for each (format
 * 2).  Reports 1, with the placement and the advance added to *place and *advance, when it has the glyph.
 */
static int
kern_single(
	const struct wb_buffer *data,
	size_t table,
	unsigned glyph,
	int vertical,
	int *place,
	int *advance)
{
	unsigned format;
	unsigned coverage;
	unsigned values;
	unsigned count;
	unsigned index;
	unsigned value;
	size_t at;
	int covered;

	/* Only a glyph it covers. */
	if (!text_table_u16(data, table, &format) || !text_table_u16(data, table + 2U, &coverage) || !text_table_u16(data, table + 4U, &values))
		return 0;
	covered = text_table_coverage(data, table + coverage, glyph, &index);
	if (!covered)
		return 0;

	/* Where its value is. */
	at = table + 6U;
	if (format == 2U) {
		if (!text_table_u16(data, table + 6U, &count) || index >= count)
			return 0;
		at = table + 8U + (size_t)index * 2U * (size_t)kern_value_words(values);
	} else if (format != 1U) {
		return 0;
	}

	/*
	 * A value's words are the placement across and up, then the advance across and up, each there when its bit is set.
	 * Down a vertical line, a placement up is one back along it, and the advance up is that along it as the file
	 * counts it (less room is negative).
	 */
	if (vertical) {
		if ((values & 2U) != 0 && text_table_u16(data, at + 2U * (size_t)kern_value_words(values & 1U), &value))
			*place -= kern_signed(value);
		if ((values & 8U) != 0 && text_table_u16(data, at + 2U * (size_t)kern_value_words(values & 7U), &value))
			*advance += kern_signed(value);
		return 1;
	}
	if ((values & 1U) != 0 && text_table_u16(data, at, &value))
		*place += kern_signed(value);
	if ((values & 4U) != 0 && text_table_u16(data, at + 2U * (size_t)kern_value_words(values & 3U), &value))
		*advance += kern_signed(value);
	return 1;
}

/*
 * Looks a pair up in one pair adjustment subtable: the pairs listed for the
 * first glyph (format 1), or the classes of the two (format 2).  Reports 1
 * with the units added to the first glyph's advance when it has the pair.
 */
static int
kern_pair(
	const struct wb_buffer *data,
	size_t table,
	unsigned first,
	unsigned second,
	int *units)
{
	unsigned format;
	unsigned coverage;
	unsigned value_first;
	unsigned value_second;
	unsigned index;
	unsigned count;
	unsigned offset;
	unsigned classes;
	unsigned class_first;
	unsigned class_second;
	unsigned value;
	size_t record;
	size_t advance;
	int covered;

	/* Only a pair whose first glyph it covers. */
	if (!text_table_u16(data, table, &format) || !text_table_u16(data, table + 2U, &coverage))
		return 0;
	if (!text_table_u16(data, table + 4U, &value_first) || !text_table_u16(data, table + 6U, &value_second))
		return 0;
	covered = text_table_coverage(data, table + coverage, first, &index);
	if (!covered)
		return 0;

	/* The bytes of a pair's two values, and where in the first the advance is (past the placements it has). */
	record = 2U * (size_t)(kern_value_words(value_first) + kern_value_words(value_second));
	advance = 2U * (size_t)kern_value_words(value_first & 3U);

	/* The pairs of the glyph, each with the second glyph before its values. */
	if (format == 1U) {
		if (!text_table_u16(data, table + 8U, &count) || index >= count)
			return 0;
		if (!text_table_u16(data, table + 10U + (size_t)index * 2U, &offset))
			return 0;
		if ((value_first & 4U) == 0)
			advance = SIZE_MAX;
		return kern_pair_listed(data, table + offset, record + 2U, advance, second, units);
	}
	if (format != 2U)
		return 0;

	/* The classes of the two: every glyph has one, so the subtable has the pair. */
	if (!text_table_u16(data, table + 8U, &offset))
		return 0;
	class_first = kern_class(data, table + offset, first);
	if (!text_table_u16(data, table + 10U, &offset))
		return 0;
	class_second = kern_class(data, table + offset, second);
	if (!text_table_u16(data, table + 12U, &count) || !text_table_u16(data, table + 14U, &classes))
		return 0;
	if (class_first >= count || class_second >= classes)
		return 0;
	if ((value_first & 4U) == 0)
		return 1;
	record *= (size_t)class_first * classes + class_second;
	if (!text_table_u16(data, table + 16U + record + advance, &value))
		return 0;

	/* Succeeded: the units of the classes. */
	*units = kern_signed(value);
	return 1;
}

/* Looks the second glyph up in the sorted pairs of a first one; advance is where a pair's advance is past its glyph (SIZE_MAX: it has none). */
static int
kern_pair_listed(
	const struct wb_buffer *data,
	size_t set,
	size_t record,
	size_t advance,
	unsigned second,
	int *units)
{
	unsigned low;
	unsigned high;
	unsigned middle;
	unsigned glyph;
	unsigned value;
	size_t at;

	/* Halves the pairs until the glyph is found. */
	low = 0;
	if (!text_table_u16(data, set, &high))
		return 0;
	while (low < high) {
		middle = low + (high - low) / 2U;
		at = set + 2U + (size_t)middle * record;
		if (!text_table_u16(data, at, &glyph))
			return 0;
		if (second < glyph) {
			high = middle;
		} else if (second > glyph) {
			low = middle + 1U;
		} else {
			if (advance != SIZE_MAX && text_table_u16(data, at + 2U + advance, &value))
				*units = kern_signed(value);
			return 1;
		}
	}

	/* The pair is not listed. */
	return 0;
}

/* Finds a glyph's class in a class definition table (format 1, a run of glyphs, or 2, sorted ranges); 0 for one it does not name. */
static unsigned
kern_class(
	const struct wb_buffer *data,
	size_t table,
	unsigned glyph)
{
	unsigned format;
	unsigned start;
	unsigned count;
	unsigned value;
	unsigned low;
	unsigned middle;
	unsigned first;
	unsigned last;
	size_t at;

	/* A class for each glyph from the first. */
	if (!text_table_u16(data, table, &format) || !text_table_u16(data, table + 2U, &start))
		return 0;
	if (format == 1U) {
		if (!text_table_u16(data, table + 4U, &count) || glyph < start || glyph - start >= count)
			return 0;
		if (!text_table_u16(data, table + 6U + (size_t)(glyph - start) * 2U, &value))
			return 0;
		return value;
	}
	if (format != 2U)
		return 0;

	/* Halves the ranges (whose count is where the other format has its first glyph). */
	low = 0;
	count = start;
	while (low < count) {
		middle = low + (count - low) / 2U;
		at = table + 4U + (size_t)middle * 6U;
		if (!text_table_u16(data, at, &first) || !text_table_u16(data, at + 2U, &last) || !text_table_u16(data, at + 4U, &value))
			return 0;
		if (glyph < first)
			count = middle;
		else if (glyph > last)
			low = middle + 1U;
		else
			return value;
	}

	/* No range has it. */
	return 0;
}

/* Finds a pair in the older table's sorted pairs; 0 when it is not there. */
static int
kern_find_old(
	const struct wb_buffer *data,
	const struct text_kern *kern,
	unsigned first,
	unsigned second)
{
	uint32_t wanted;
	uint32_t pair;
	unsigned low;
	unsigned high;
	unsigned middle;
	unsigned value;
	size_t at;

	/* Halves the pairs, ordered by both glyphs as one number. */
	wanted = ((uint32_t)first << 16) | (uint32_t)second;
	low = 0;
	high = kern->old_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		at = (size_t)kern->old_pairs + (size_t)middle * 6U;
		if (!text_table_u32(data, at, &pair) || !text_table_u16(data, at + 4U, &value))
			return 0;
		if (wanted < pair)
			high = middle;
		else if (wanted > pair)
			low = middle + 1U;
		else
			return kern_signed(value);
	}

	/* The pair is not listed. */
	return 0;
}

/* Counts the 16-bit words a value of a format has: one for each of its bits. */
static unsigned
kern_value_words(
	unsigned format)
{
	unsigned words;

	/* Eight bits have a meaning. */
	words = 0;
	for (format &= 0xffU; format != 0; format >>= 1)
		words += format & 1U;
	return words;
}

/* Reads 16 bits as a signed number. */
static int
kern_signed(
	unsigned value)
{
	if (value >= 0x8000U)
		return (int)value - 0x10000;
	return (int)value;
}
