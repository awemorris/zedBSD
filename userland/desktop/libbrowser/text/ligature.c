/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A face's ligatures: the substitutions of its GSUB table that draw a run
 * of characters as one glyph (ligature substitution, lookup type 4, also
 * when an extension lookup, type 7, holds it), of the features a browser
 * applies by default: the standard ligatures ('liga'), the required ones
 * ('rlig') and the required contextual alternates ('rclt').  An icon font
 * names each icon this way: the letters of "close" become the glyph of a
 * cross.  The single substitutions (type 1) of the same features in later
 * lookups then change the ligature's glyph, as an icon font's style picks
 * its icons' forms.
 *
 * The features are taken from the Latin script's default language system
 * (else the default script's, else the first script's), and their
 * ligature lookups are tried at each character in the order the lookup
 * list gives them; the first ligature that matches the characters there is
 * the one drawn.  The colour emoji face also takes its composition
 * ('ccmp'), which makes one picture of an emoji sequence: there the emoji
 * presentation selector (U+FE0F), which the font's tables do not name, is
 * passed over.  The flags of a lookup (the marks it skips), the lookups
 * of other types, and a single substitution of a character that is no
 * ligature's (but for 'vert', 'pwid' and 'rvrn') are not followed.
 *
 * A variable font's feature variations (GSUB version 1.1) replace a
 * feature's lookups where the face's instance meets their conditions, and
 * the single substitutions of its 'rvrn' feature (the alternates an
 * instance requires) apply to every glyph, before the ligatures.
 */

#include "text/text.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <assert.h>
#include <string.h>
#include <truetype/truetype.h>

/* The most characters after the first that one ligature covers. */
#define LIGATURE_COMPONENTS	48U

/*
 * The most ligatures tried, and the most components compared, by one search
 * of a character: a face's ligature tables are not bounded by its size, and
 * a damaged one could make every character cost millions of comparisons.
 */
#define LIGATURE_CANDIDATES	1024U
#define LIGATURE_COMPARES	8192U

/* The most lookups of the feature that are read. */
#define LIGATURE_LOOKUPS	32U

/* Which of a face's tables a lookup's subtables go into: the ligatures' and their single substitutions, or a form's. */
#define LIGATURE_INTO_LIGATURES		0
#define LIGATURE_INTO_VERTICAL		1
#define LIGATURE_INTO_PROPORTIONAL	2
#define LIGATURE_INTO_REQUIRED		3

/* The most feature variation records, and conditions of one, that are tried. */
#define LIGATURE_VARIATIONS		1024U
#define LIGATURE_CONDITIONS		64U

/* Guards the reading of a face's tables (once for a face's file), which any thread of a shared text system may ask for first. */
static struct wb_static_mutex ligature_lock = WB_STATIC_MUTEX_INIT;

/*
 * The characters after the first, their glyphs in the face and where each
 * ends in the text, found as a ligature first asks for them.
 */
struct ligature_run {
	const struct text_face *face;
	const uint16_t *text;
	size_t length;
	size_t count;
	size_t candidates;
	size_t compares;
	int spent;
	int ended;
	/* Whether U+FE0F is passed over rather than matched (the emoji face's sequences). */
	int selectors;
	unsigned glyphs[LIGATURE_COMPONENTS];
	size_t ends[LIGATURE_COMPONENTS];
};

static void ligature_read(const struct text_system *system, struct text_face *face);
static void ligature_parse(const struct text_system *system, struct text_face *face);
static int ligature_search(struct text_face *face, const uint16_t *text, size_t length, size_t offset, size_t used, unsigned first, int selectors, int required_only, unsigned *glyph, size_t *units);
static void ligature_add_lookup(struct text_face *face, size_t lookups, unsigned lookup, int into, int optional);
static void ligature_forms_read(struct text_face *face, size_t feature_list, size_t lookup_list, size_t substitutions, const char *tag, int into);
static size_t ligature_substitutions(const struct text_face *face, size_t gsub, size_t length);
static int ligature_conditions_hold(const struct text_face *face, size_t set);
static size_t ligature_feature_table(const struct wb_buffer *data, size_t feature_list, size_t substitutions, unsigned feature);
static unsigned ligature_required(const struct text_face *face, unsigned glyph);
static unsigned ligature_form_index(const struct text_face *face, const uint32_t *singles, const uint16_t *lookups, unsigned count, unsigned index);
static void ligature_first_add(struct text_face *face, size_t table);
static int ligature_glyph_at(struct ligature_run *run, size_t component, unsigned *glyph);
static int ligature_match(const struct wb_buffer *data, size_t table, unsigned first, struct ligature_run *run, unsigned *glyph, size_t *end);
static unsigned ligature_single(const struct wb_buffer *data, size_t table, unsigned glyph);
static int ligature_single_find(const struct wb_buffer *data, size_t table, unsigned glyph, unsigned *substitute);

/*
 * Finds the ligature of the font's face that starts at offset in text
 * (UTF-16 units, length of them): the glyph it draws, as the code
 * point text_glyph takes (TEXT_GLYPH_NUMBERED + its index), and how many
 * units it covers.  A ligature covers no white space and does not reach
 * past length; with required_only the optional ones are passed over.
 * Reports 1 when one starts there, 0 otherwise.
 */
int
text_ligature(
	struct text_system *system,
	const struct text_font *font,
	const uint16_t *text,
	size_t length,
	size_t offset,
	int required_only,
	uint32_t *glyph,
	size_t *units)
{
	struct text_face *face;
	uint32_t code_point;
	unsigned first;
	unsigned found;
	size_t used;

	/* Only an open face with ligatures has any. */
	if (font->face < 0 || font->face >= TEXT_FACES || offset >= length)
		return 0;
	face = &system->faces[font->face];
	if (!text_face_open(system, font->face) || face->bytes == NULL)
		return 0;
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);
	if (face->ligature_count == 0)
		return 0;

	/* The first character's glyph in the face (white space starts none). */
	used = wb_utf16_decode(text + offset, length - offset, &code_point);
	if (text_is_space(code_point))
		return 0;
	first = text_glyph_cached(system, font, code_point);
	if (first == 0)
		first = ligature_required(face, truetype_glyph_index(face->face, code_point));
	if (first == 0 || first < face->ligature_first_least || first > face->ligature_first_most)
		return 0;

	/* A ligature of the characters from it. */
	if (!ligature_search(face, text, length, offset, used, first, 0, required_only, &found, units))
		return 0;

	/* Succeeded: a ligature starts there. */
	*glyph = TEXT_GLYPH_NUMBERED + found;
	return 1;
}

/*
 * Finds the glyph the colour emoji face composes from the emoji sequence that
 * starts at offset in text (UTF-16 units, length of them: the sequence's end,
 * which no component passes): the code point text_glyph takes for it
 * (TEXT_GLYPH_EMOJI + its index) and how many units it covers.  U+FE0F
 * between its characters is passed over.  Reports 1 when one starts there,
 * 0 otherwise (also when there is no emoji font).
 */
int
text_emoji_ligature(
	struct text_system *system,
	const uint16_t *text,
	size_t length,
	size_t offset,
	uint32_t *glyph,
	size_t *units)
{
	struct text_face *face;
	uint32_t code_point;
	unsigned first;
	unsigned found;
	size_t used;

	/* Only an open emoji face with ligatures has any. */
	if (offset >= length)
		return 0;
	face = &system->faces[TEXT_FACE_EMOJI];
	if (!text_face_open(system, TEXT_FACE_EMOJI) || face->bytes == NULL)
		return 0;
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);
	if (face->ligature_count == 0)
		return 0;

	/* The first character's glyph in the face. */
	used = wb_utf16_decode(text + offset, length - offset, &code_point);
	first = truetype_glyph_index(face->face, code_point);
	if (first == 0 || first < face->ligature_first_least || first > face->ligature_first_most)
		return 0;

	/* A ligature of the characters from it. */
	if (!ligature_search(face, text, length, offset, used, first, 1, 0, &found, units))
		return 0;

	/* Succeeded: a sequence's picture starts there. */
	*glyph = TEXT_GLYPH_EMOJI + found;
	return 1;
}

/*
 * Finds the first ligature of a face's subtables that starts with the glyph
 * first (of the character at offset, used units long), its glyph changed by
 * the single substitutions of the later lookups.  Gives the glyph and the
 * units from offset it covers.  Reports 1 when there is one.
 */
static int
ligature_search(
	struct text_face *face,
	const uint16_t *text,
	size_t length,
	size_t offset,
	size_t used,
	unsigned first,
	int selectors,
	int required_only,
	unsigned *glyph,
	size_t *units)
{
	struct ligature_run run;
	unsigned found;
	unsigned index;
	unsigned single;
	size_t end;

	/* The characters after it, found as a ligature asks for them (the arrays are filled as they are asked). */
	run.face = face;
	run.count = 0;
	run.spent = 0;
	run.ended = 0;
	run.selectors = selectors;
	run.text = text + offset + used;
	run.length = length - offset - used;
	run.candidates = LIGATURE_CANDIDATES;
	run.compares = LIGATURE_COMPARES;

	/* The first subtable with a ligature that matches, its glyph changed by the single substitutions in turn. */
	for (index = 0; index < face->ligature_count; index++) {
		/* An optional ligature is not tried where only the required ones are formed. */
		if (required_only && face->ligature_table_optional[index] != 0U)
			continue;
		if (!ligature_match(&face->bytes->data, face->ligature_tables[index], first, &run, &found, &end)) {
			/* A search that used up its tries finds no ligature. */
			if (run.spent)
				return 0;
			continue;
		}
		for (single = 0; single < face->ligature_single_count; single++) {
			if (face->ligature_single_lookups[single] <= face->ligature_table_lookups[index])
				continue;
			if (required_only && face->ligature_single_optional[single] != 0U)
				continue;
			found = ligature_single(&face->bytes->data, face->ligature_singles[single], found);
		}
		if (found == 0 || found >= face->ligature_glyphs)
			return 0;
		*glyph = found;
		*units = used + end;
		return 1;
	}

	/* No subtable has a ligature of these characters. */
	return 0;
}

/* Reads a big-endian 16-bit value inside the data; 0 when it is not inside. */
int
text_table_u16(
	const struct wb_buffer *data,
	size_t at,
	unsigned *value)
{
	const unsigned char *bytes;

	if (at > data->length || data->length - at < 2U)
		return 0;
	bytes = (const unsigned char *)data->data + at;
	*value = ((unsigned)bytes[0] << 8) | (unsigned)bytes[1];
	return 1;
}

/* Reads a big-endian 32-bit value inside the data; 0 when it is not inside. */
int
text_table_u32(
	const struct wb_buffer *data,
	size_t at,
	uint32_t *value)
{
	const unsigned char *bytes;

	if (at > data->length || data->length - at < 4U)
		return 0;
	bytes = (const unsigned char *)data->data + at;
	*value = ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
	return 1;
}

/*
 * Reads a face's tables once, under a lock: the thread that finds them read
 * (the bytes they were read from are the face's, published after them) uses
 * them as they are.  The lock cannot be had only before the program gave its
 * threads, or when it could not be made; a shared system made sure it could
 * be (text_ligature_lock_make), so then no other thread reads the face.
 */
static void
ligature_read(
	const struct text_system *system,
	struct text_face *face)
{
	int locked;

	/* One thread reads them; a thread that waited finds them read. */
	locked = 0;
	if (wb_static_mutex_lock(&ligature_lock) == 0)
		locked = 1;
	assert(locked || !system->shared);
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes) {
		ligature_parse(system, face);
		text_kern_read(face->bytes);
		portable_atomic_store(&face->ligature_bytes, face->bytes, PORTABLE_RELEASE);
	}
	if (locked)
		wb_static_mutex_unlock(&ligature_lock);
}

/* Reads the tables of an open face, unless they were read already. */
void
text_tables_read(
	const struct text_system *system,
	struct text_face *face)
{
	/* The bytes they were read from tell. */
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);
}

/*
 * Makes the lock that reads the faces' tables, before a text system is shared
 * (text_system_share): sharing fails when it cannot be made.  Returns 0, or
 * what making it reported.
 */
int
text_ligature_lock_make(void)
{
	int error;

	error = wb_static_mutex_lock(&ligature_lock);
	if (error != 0)
		return error;
	wb_static_mutex_unlock(&ligature_lock);
	return 0;
}

/*
 * Reads the ligature and single substitution subtables of the face's
 * 'liga', 'rlig' and 'rclt' features, and of 'ccmp' too for the colour emoji
 * face (none when the face has no GSUB table, or one it cannot read).
 */
static void
ligature_parse(
	const struct text_system *system,
	struct text_face *face)
{
	const struct wb_buffer *data;
	const unsigned char *tag;
	unsigned lookup_indices[LIGATURE_LOOKUPS];
	unsigned lookup_count;
	unsigned count;
	unsigned value;
	unsigned feature;
	unsigned features;
	unsigned lookups_in;
	unsigned index;
	unsigned at;
	unsigned swap;
	unsigned major;
	unsigned offset;
	size_t lang_sys;
	size_t feature_list;
	size_t lookup_list;
	size_t record;
	size_t substitutions;
	size_t table;
	size_t gsub;
	size_t gsub_length;
	size_t maxp;
	uint32_t table_offset;
	uint32_t table_count;
	int composes;
	int wanted;
	int optional;

	/* The emoji face's composition makes the pictures of the sequences; other faces' is left alone. */
	composes = 0;
	if (face == &system->faces[TEXT_FACE_EMOJI])
		composes = 1;

	face->ligature_glyphs = 0;
	face->ligature_first_least = UINT32_MAX;
	face->ligature_first_most = 0;
	face->ligature_count = 0;
	face->ligature_single_count = 0;
	face->vertical_single_count = 0;
	face->proportional_single_count = 0;
	face->required_single_count = 0;
	data = &face->bytes->data;

	/* The GSUB table in the font's directory (a collection has none read here). */
	if (data->length < 12U || memcmp(data->data, "ttcf", 4U) == 0)
		return;
	if (!text_table_u16(data, 4U, &count))
		return;
	gsub = 0;
	gsub_length = 0;
	maxp = 0;
	for (index = 0; index < count && (gsub == 0 || maxp == 0); index++) {
		record = 12U + (size_t)index * 16U;
		if (record + 16U > data->length)
			return;
		tag = (const unsigned char *)data->data + record;
		if (memcmp(tag, "GSUB", 4U) != 0 && memcmp(tag, "maxp", 4U) != 0)
			continue;
		if (!text_table_u32(data, record + 8U, &table_offset) || !text_table_u32(data, record + 12U, &table_count))
			return;
		if (table_offset > data->length || data->length - table_offset < table_count)
			return;
		if (memcmp(tag, "maxp", 4U) == 0) {
			if (table_count >= 6U)
				maxp = table_offset;
		} else if (table_count >= 10U) {
			gsub = table_offset;
			gsub_length = table_count;
		}
	}
	if (gsub == 0 || maxp == 0)
		return;

	/* The face's glyph count (the same as the cmap's glyphs are checked against). */
	if (!text_table_u16(data, maxp + 4U, &count) || count == 0)
		return;
	face->ligature_glyphs = count;

	/* Version 1, and its script, feature and lookup lists. */
	if (!text_table_u16(data, gsub, &major) || major != 1U)
		return;
	if (!text_table_u16(data, gsub + 6U, &offset) || offset == 0)
		return;
	feature_list = gsub + offset;
	if (!text_table_u16(data, gsub + 8U, &offset) || offset == 0)
		return;
	lookup_list = gsub + offset;

	/* The features the face's instance replaces. */
	substitutions = ligature_substitutions(face, gsub, gsub_length);

	/* The vertical and the proportional forms and the instance's required alternates, of every script's features. */
	ligature_forms_read(face, feature_list, lookup_list, substitutions, "vert", LIGATURE_INTO_VERTICAL);
	ligature_forms_read(face, feature_list, lookup_list, substitutions, "pwid", LIGATURE_INTO_PROPORTIONAL);
	ligature_forms_read(face, feature_list, lookup_list, substitutions, "rvrn", LIGATURE_INTO_REQUIRED);

	/* The ligatures, of the language system's. */
	if (!text_table_u16(data, gsub + 4U, &offset) || offset == 0)
		return;
	lang_sys = text_table_lang_sys(data, gsub + offset);
	if (lang_sys == 0)
		return;

	/* The lookups of the language system's features that apply. */
	lookup_count = 0;
	if (!text_table_u16(data, lang_sys + 4U, &features) || !text_table_u16(data, feature_list, &count))
		return;
	for (index = 0; index < features; index++) {
		if (!text_table_u16(data, lang_sys + 6U + (size_t)index * 2U, &feature) || feature >= count)
			return;
		record = feature_list + 2U + (size_t)feature * 6U;
		if (record + 6U > data->length)
			return;
		tag = (const unsigned char *)data->data + record;
		wanted = 0;
		optional = 0;
		if (memcmp(tag, "liga", 4U) == 0) {
			wanted = 1;
			optional = 1;
		} else if (memcmp(tag, "rlig", 4U) == 0 || memcmp(tag, "rclt", 4U) == 0)
			wanted = 1;
		else if (composes && memcmp(tag, "ccmp", 4U) == 0)
			wanted = 1;
		if (!wanted)
			continue;
		table = ligature_feature_table(data, feature_list, substitutions, feature);
		if (table == 0 || !text_table_u16(data, table + 2U, &lookups_in))
			return;
		for (at = 0; at < lookups_in && lookup_count < LIGATURE_LOOKUPS; at++) {
			if (!text_table_u16(data, table + 4U + (size_t)at * 2U, &value))
				return;
			lookup_indices[lookup_count++] = value * 2U + (unsigned)optional;
		}
	}

	/* They apply in the order of the lookup list, each once: one a required feature names too sorts first, so is required. */
	for (index = 1; index < lookup_count; index++) {
		for (at = index; at > 0 && lookup_indices[at - 1U] > lookup_indices[at]; at--) {
			swap = lookup_indices[at];
			lookup_indices[at] = lookup_indices[at - 1U];
			lookup_indices[at - 1U] = swap;
		}
	}
	for (index = 0; index < lookup_count; index++) {
		if (index > 0 && lookup_indices[index] / 2U == lookup_indices[index - 1U] / 2U)
			continue;
		ligature_add_lookup(face, lookup_list, lookup_indices[index] / 2U, LIGATURE_INTO_LIGATURES, (int)(lookup_indices[index] % 2U));
	}
}

/*
 * Reads the single substitution subtables of the face's features of a tag
 * ('vert', 'pwid' or 'rvrn'), of whichever scripts list them, in the order of
 * the lookup list.  A face without a 'vert' feature has its 'vrt2' features'
 * instead ('vrt2' takes the place of 'vert', and the two are not applied
 * together).
 */
static void
ligature_forms_read(
	struct text_face *face,
	size_t feature_list,
	size_t lookup_list,
	size_t substitutions,
	const char *tag,
	int into)
{
	const struct wb_buffer *data;
	const unsigned char *name;
	unsigned lookup_indices[LIGATURE_LOOKUPS];
	unsigned lookup_count;
	unsigned count;
	unsigned value;
	unsigned lookups_in;
	unsigned index;
	unsigned at;
	unsigned swap;
	size_t record;
	size_t table;
	const char *wanted;
	int vertical;

	/* The tag whose features apply: for 'vert', it when any feature record has it, else 'vrt2'. */
	data = &face->bytes->data;
	lookup_count = 0;
	if (!text_table_u16(data, feature_list, &count))
		return;
	wanted = tag;
	vertical = memcmp(tag, "vert", 4U);
	if (vertical == 0) {
		wanted = "vrt2";
		for (index = 0; index < count; index++) {
			record = feature_list + 2U + (size_t)index * 6U;
			if (record + 6U > data->length)
				return;
			if (memcmp((const unsigned char *)data->data + record, "vert", 4U) == 0) {
				wanted = "vert";
				break;
			}
		}
	}

	/* The lookups of each feature record with that tag. */
	for (index = 0; index < count; index++) {
		record = feature_list + 2U + (size_t)index * 6U;

		/* The list may name more records than the file holds. */
		if (record + 6U > data->length)
			return;
		name = (const unsigned char *)data->data + record;
		if (memcmp(name, wanted, 4U) != 0)
			continue;
		table = ligature_feature_table(data, feature_list, substitutions, index);
		if (table == 0 || !text_table_u16(data, table + 2U, &lookups_in))
			return;
		for (at = 0; at < lookups_in && lookup_count < LIGATURE_LOOKUPS; at++) {
			if (!text_table_u16(data, table + 4U + (size_t)at * 2U, &value))
				return;
			lookup_indices[lookup_count++] = value;
		}
	}

	/* They apply in the order of the lookup list, each once. */
	for (index = 1; index < lookup_count; index++) {
		for (at = index; at > 0 && lookup_indices[at - 1U] > lookup_indices[at]; at--) {
			swap = lookup_indices[at];
			lookup_indices[at] = lookup_indices[at - 1U];
			lookup_indices[at - 1U] = swap;
		}
	}
	for (index = 0; index < lookup_count; index++) {
		if (index > 0 && lookup_indices[index] == lookup_indices[index - 1U])
			continue;
		ligature_add_lookup(face, lookup_list, lookup_indices[index], into, 0);
	}
}

/*
 * Finds the feature table substitutions the face's instance takes, from the
 * feature variations of a GSUB table of version 1.1 (length bytes at gsub):
 * the first record whose conditions all hold.  0 when none does.
 */
static size_t
ligature_substitutions(
	const struct text_face *face,
	size_t gsub,
	size_t length)
{
	const struct wb_buffer *data;
	unsigned minor;
	unsigned major;
	uint32_t count;
	uint32_t offset;
	uint32_t set;
	uint32_t substitution;
	uint32_t index;
	size_t variations;
	size_t record;
	int holds;

	/* Version 1.1 has the offset of the variations after its lists. */
	data = &face->bytes->data;
	if (length < 14U || !text_table_u16(data, gsub + 2U, &minor) || minor < 1U)
		return 0;
	if (!text_table_u32(data, gsub + 10U, &offset) || offset == 0 || offset > data->length - gsub)
		return 0;
	variations = gsub + offset;
	if (!text_table_u16(data, variations, &major) || major != 1U || !text_table_u32(data, variations + 4U, &count))
		return 0;

	/* The records in order: the first whose conditions the instance meets is the one. */
	for (index = 0; index < count && index < LIGATURE_VARIATIONS; index++) {
		record = variations + 8U + (size_t)index * 8U;
		if (!text_table_u32(data, record, &set) || !text_table_u32(data, record + 4U, &substitution))
			return 0;
		if (set > data->length - variations)
			return 0;

		/* A record without a set has no condition. */
		holds = 1;
		if (set != 0)
			holds = ligature_conditions_hold(face, variations + set);
		if (!holds)
			continue;
		if (substitution == 0 || substitution > data->length - variations)
			return 0;
		return variations + substitution;
	}

	/* No record's conditions hold. */
	return 0;
}

/* Whether the face's instance meets every condition of a set (a condition of an unknown format is not met). */
static int
ligature_conditions_hold(
	const struct text_face *face,
	size_t set)
{
	const struct wb_buffer *data;
	unsigned count;
	unsigned format;
	unsigned axis;
	unsigned least;
	unsigned most;
	unsigned index;
	uint32_t offset;
	size_t condition;
	int coordinate;
	int error;

	/* The set's conditions. */
	data = &face->bytes->data;
	if (!text_table_u16(data, set, &count) || count > LIGATURE_CONDITIONS)
		return 0;
	for (index = 0; index < count; index++) {
		if (!text_table_u32(data, set + 2U + (size_t)index * 4U, &offset) || offset > data->length - set)
			return 0;
		condition = set + offset;

		/* Format 1: an axis's normalized coordinate within a range. */
		if (!text_table_u16(data, condition, &format) || format != 1U)
			return 0;
		if (!text_table_u16(data, condition + 2U, &axis) || !text_table_u16(data, condition + 4U, &least) ||
		    !text_table_u16(data, condition + 6U, &most))
			return 0;
		error = truetype_axis_coordinate(face->face, axis, &coordinate);
		if (error != 0 || coordinate < (int16_t)least || coordinate > (int16_t)most)
			return 0;
	}

	/* Every condition holds. */
	return 1;
}

/* The offset of a feature's table: the one the instance substitutes, else the feature list's own; 0 when it is not in the data. */
static size_t
ligature_feature_table(
	const struct wb_buffer *data,
	size_t feature_list,
	size_t substitutions,
	unsigned feature)
{
	unsigned count;
	unsigned replaced;
	unsigned offset;
	unsigned index;
	uint32_t alternate;
	size_t record;

	/* A substitution names the feature by its place in the list. */
	if (substitutions != 0 && text_table_u16(data, substitutions + 4U, &count)) {
		for (index = 0; index < count; index++) {
			record = substitutions + 6U + (size_t)index * 6U;
			if (!text_table_u16(data, record, &replaced))
				return 0;
			if (replaced != feature)
				continue;
			if (!text_table_u32(data, record + 2U, &alternate) || alternate == 0 || alternate > data->length - substitutions)
				return 0;
			return substitutions + alternate;
		}
	}

	/* The feature's own table. */
	record = feature_list + 2U + (size_t)feature * 6U;
	if (!text_table_u16(data, record + 4U, &offset))
		return 0;
	return feature_list + offset;
}

/*
 * The alternate a glyph of a variable font's face takes at its instance (its
 * 'rvrn' feature's), or the glyph itself.
 */
unsigned
text_required_index(
	struct text_system *system,
	int face_index,
	unsigned index)
{
	struct text_face *face;
	int open;

	/* Only a variable font's face has them. */
	if (face_index < 0 || face_index >= TEXT_FACES || index == 0)
		return index;
	face = &system->faces[face_index];
	open = text_face_open(system, face_index);
	if (!open || !face->varies || face->bytes == NULL)
		return index;
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);

	/* Succeeded: what its required alternates make of the glyph. */
	return ligature_required(face, index);
}

/* Changes a glyph by the face's required alternates, once they are read. */
static unsigned
ligature_required(
	const struct text_face *face,
	unsigned glyph)
{
	if (glyph == 0 || face->required_single_count == 0)
		return glyph;
	return ligature_form_index(face, face->required_singles, face->required_single_lookups, face->required_single_count, glyph);
}

/*
 * Finds the vertical form of a glyph of a face (index): the glyph its 'vert'
 * (else 'vrt2') features substitute, or the glyph itself when they do not.
 */
unsigned
text_vertical_index(
	struct text_system *system,
	int face_index,
	unsigned index)
{
	struct text_face *face;
	unsigned found;

	/* Only an open face with a GSUB table has vertical forms. */
	if (face_index < 0 || face_index >= TEXT_FACES || index == 0)
		return index;
	face = &system->faces[face_index];
	if (!face->open || face->bytes == NULL)
		return index;
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);

	/* Succeeded: what its vertical forms make of the glyph. */
	found = ligature_form_index(face, face->vertical_singles, face->vertical_single_lookups, face->vertical_single_count, index);
	return found;
}

/*
 * Finds the proportional form of a glyph of a face (index): the glyph its
 * 'pwid' features substitute, or the glyph itself when they do not.
 */
unsigned
text_proportional_index(
	struct text_system *system,
	int face_index,
	unsigned index)
{
	struct text_face *face;
	unsigned found;

	/* Only an open face with a GSUB table has proportional forms. */
	if (face_index < 0 || face_index >= TEXT_FACES || index == 0)
		return index;
	face = &system->faces[face_index];
	if (!face->open || face->bytes == NULL)
		return index;
	if (portable_atomic_load(&face->ligature_bytes, PORTABLE_ACQUIRE) != face->bytes)
		ligature_read(system, face);

	/* Succeeded: what its proportional forms make of the glyph. */
	found = ligature_form_index(face, face->proportional_singles, face->proportional_single_lookups, face->proportional_single_count, index);
	return found;
}

/* Changes a glyph by each lookup of forms in turn, by the first of its subtables that covers it; one past the face's glyphs is none. */
static unsigned
ligature_form_index(
	const struct text_face *face,
	const uint32_t *singles,
	const uint16_t *lookups,
	unsigned count,
	unsigned index)
{
	unsigned single;
	unsigned found;
	unsigned substitute;
	int changed;
	int covered;

	/* Each lookup in turn. */
	found = index;
	changed = 0;
	for (single = 0; single < count; single++) {
		if (single > 0 && lookups[single] != lookups[single - 1U])
			changed = 0;
		if (changed)
			continue;
		covered = ligature_single_find(&face->bytes->data, singles[single], found, &substitute);
		if (covered) {
			found = substitute;
			changed = 1;
		}
	}

	/* A form past the face's glyphs is none. */
	if (found == 0 || found >= face->ligature_glyphs)
		return index;
	return found;
}

/*
 * Finds the language system whose features apply: the default one of the
 * Latin script, else of the default script, else of the first script (or
 * its first language system when it has no default).  0 when there is none.
 */
size_t
text_table_lang_sys(
	const struct wb_buffer *data,
	size_t scripts)
{
	static const char *const wanted[] = { "latn", "DFLT" };
	size_t script;
	size_t record;
	unsigned count;
	unsigned offset;
	unsigned index;
	unsigned pass;

	/* The script, by the tags wanted and then the first. */
	if (!text_table_u16(data, scripts, &count) || count == 0)
		return 0;
	script = 0;
	for (pass = 0; pass < 2U && script == 0; pass++) {
		for (index = 0; index < count && script == 0; index++) {
			record = scripts + 2U + (size_t)index * 6U;
			if (record + 6U > data->length)
				return 0;
			if (memcmp((const unsigned char *)data->data + record, wanted[pass], 4U) != 0)
				continue;
			if (text_table_u16(data, record + 4U, &offset) && offset != 0)
				script = scripts + offset;
		}
	}
	if (script == 0 && text_table_u16(data, scripts + 6U, &offset) && offset != 0)
		script = scripts + offset;
	if (script == 0)
		return 0;

	/* Its default language system, else its first. */
	if (text_table_u16(data, script, &offset) && offset != 0)
		return script + offset;
	if (text_table_u16(data, script + 2U, &count) && count > 0 && text_table_u16(data, script + 8U, &offset) && offset != 0)
		return script + offset;
	return 0;
}

/*
 * Adds the subtables of one lookup to the face's: a ligature substitution's
 * (type 4) or a single substitution's (type 1), or those an extension
 * lookup (type 7) holds.
 */
static void
ligature_add_lookup(
	struct text_face *face,
	size_t lookups,
	unsigned lookup,
	int into,
	int optional)
{
	const struct wb_buffer *data;
	unsigned count;
	unsigned offset;
	unsigned type;
	unsigned kind;
	unsigned format;
	unsigned subtables;
	unsigned index;
	size_t table;
	size_t subtable;
	uint32_t extension;

	/* The lookup, when it is in the list. */
	data = &face->bytes->data;
	if (!text_table_u16(data, lookups, &count) || lookup >= count)
		return;
	if (!text_table_u16(data, lookups + 2U + (size_t)lookup * 2U, &offset))
		return;
	table = lookups + offset;
	if (!text_table_u16(data, table, &type) || !text_table_u16(data, table + 4U, &subtables))
		return;
	if (type != 1U && type != 4U && type != 7U)
		return;

	/* Each subtable (an extension's points to the subtable it holds, of the type it names). */
	for (index = 0; index < subtables; index++) {
		if (!text_table_u16(data, table + 6U + (size_t)index * 2U, &offset))
			return;
		subtable = table + offset;
		kind = type;
		if (type == 7U) {
			if (!text_table_u16(data, subtable + 2U, &kind) || (kind != 1U && kind != 4U))
				continue;
			if (!text_table_u32(data, subtable + 4U, &extension) || extension > data->length - subtable)
				continue;
			subtable += extension;
		}
		if (!text_table_u16(data, subtable, &format) || subtable > UINT32_MAX)
			continue;

		/* A vertical or a proportional form is a single substitution of format 1 or 2. */
		if (into == LIGATURE_INTO_VERTICAL) {
			if (kind == 1U && (format == 1U || format == 2U) && face->vertical_single_count < TEXT_VERTICAL_TABLES) {
				face->vertical_single_lookups[face->vertical_single_count] = (uint16_t)lookup;
				face->vertical_singles[face->vertical_single_count++] = (uint32_t)subtable;
			}
			continue;
		}
		if (into == LIGATURE_INTO_REQUIRED) {
			if (kind == 1U && (format == 1U || format == 2U) && face->required_single_count < TEXT_VERTICAL_TABLES) {
				face->required_single_lookups[face->required_single_count] = (uint16_t)lookup;
				face->required_singles[face->required_single_count++] = (uint32_t)subtable;
			}
			continue;
		}
		if (into == LIGATURE_INTO_PROPORTIONAL) {
			if (kind == 1U && (format == 1U || format == 2U) && face->proportional_single_count < TEXT_VERTICAL_TABLES) {
				face->proportional_single_lookups[face->proportional_single_count] = (uint16_t)lookup;
				face->proportional_singles[face->proportional_single_count++] = (uint32_t)subtable;
			}
			continue;
		}

		/* A ligature substitution of format 1, or a single substitution of format 1 or 2. */
		if (kind == 4U && format == 1U && face->ligature_count < TEXT_LIGATURE_TABLES) {
			face->ligature_table_lookups[face->ligature_count] = (uint16_t)lookup;
			face->ligature_table_optional[face->ligature_count] = (uint8_t)optional;
			face->ligature_tables[face->ligature_count++] = (uint32_t)subtable;
			ligature_first_add(face, subtable);
		}
		if (kind == 1U && (format == 1U || format == 2U) && face->ligature_single_count < TEXT_LIGATURE_TABLES) {
			face->ligature_single_lookups[face->ligature_single_count] = (uint16_t)lookup;
			face->ligature_single_optional[face->ligature_single_count] = (uint8_t)optional;
			face->ligature_singles[face->ligature_single_count++] = (uint32_t)subtable;
		}
	}
}

/*
 * Widens the range of glyphs a face's ligatures start with by a subtable's
 * coverage: the first and last glyph it covers (the whole range when the
 * coverage cannot be read).
 */
static void
ligature_first_add(
	struct text_face *face,
	size_t table)
{
	const struct wb_buffer *data;
	unsigned coverage;
	unsigned format;
	unsigned count;
	unsigned least;
	unsigned most;
	unsigned first;
	unsigned last;
	unsigned step;

	data = &face->bytes->data;
	least = 0;
	most = UINT16_MAX;
	step = 0;
	if (text_table_u16(data, table + 2U, &coverage) && text_table_u16(data, table + coverage, &format) &&
	    text_table_u16(data, table + coverage + 2U, &count) && count > 0) {
		/* The glyphs are sorted: the first and the last are the range's ends. */
		if (format == 1U)
			step = 2U;
		else if (format == 2U)
			step = 6U;
	}
	if (step != 0 && text_table_u16(data, table + coverage + 4U, &first) &&
	    text_table_u16(data, table + coverage + 4U + (size_t)(count - 1U) * step + (step == 6U ? 2U : 0U), &last)) {
		least = first;
		most = last;
	}
	if (least < face->ligature_first_least)
		face->ligature_first_least = least;
	if (most > face->ligature_first_most)
		face->ligature_first_most = most;
}

/* Finds a glyph's index in a coverage table (format 1, a sorted list, or 2, sorted ranges); 0 when it is not covered. */
int
text_table_coverage(
	const struct wb_buffer *data,
	size_t coverage,
	unsigned glyph,
	unsigned *index)
{
	unsigned format;
	unsigned count;
	unsigned low;
	unsigned high;
	unsigned middle;
	unsigned first;
	unsigned last;
	unsigned start;
	size_t at;

	if (!text_table_u16(data, coverage, &format) || !text_table_u16(data, coverage + 2U, &count))
		return 0;
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (format == 1U) {
			if (!text_table_u16(data, coverage + 4U + (size_t)middle * 2U, &first))
				return 0;
			last = first;
			start = middle;
		} else if (format == 2U) {
			at = coverage + 4U + (size_t)middle * 6U;
			if (!text_table_u16(data, at, &first) || !text_table_u16(data, at + 2U, &last) || !text_table_u16(data, at + 4U, &start))
				return 0;
		} else {
			return 0;
		}
		if (glyph < first) {
			high = middle;
		} else if (glyph > last) {
			low = middle + 1U;
		} else {
			*index = start + (glyph - first);
			return 1;
		}
	}
	return 0;
}

/* Finds the glyph of the component-th character after the first (0 when the text ends or a space comes before it). */
static int
ligature_glyph_at(
	struct ligature_run *run,
	size_t component,
	unsigned *glyph)
{
	uint32_t code_point;
	size_t at;

	while (run->count <= component && !run->ended) {
		at = 0;
		if (run->count > 0)
			at = run->ends[run->count - 1U];
		if (at >= run->length) {
			run->ended = 1;
			break;
		}
		at += wb_utf16_decode(run->text + at, run->length - at, &code_point);

		/* The emoji presentation selector is no component: the character after it is, and takes its units. */
		while (run->selectors && code_point == 0xfe0fU && at < run->length)
			at += wb_utf16_decode(run->text + at, run->length - at, &code_point);
		if (run->selectors && code_point == 0xfe0fU) {
			run->ended = 1;
			break;
		}
		if (text_is_space(code_point)) {
			run->ended = 1;
			break;
		}
		run->glyphs[run->count] = ligature_required(run->face, truetype_glyph_index(run->face->face, code_point));
		run->ends[run->count] = at;
		run->count++;
	}
	if (component >= run->count)
		return 0;
	*glyph = run->glyphs[component];
	return 1;
}

/*
 * Finds the first ligature of a subtable (format 1) that starts with the
 * glyph first and whose other components are the glyphs of the characters
 * after it: its glyph, and the units after the first character it covers.
 */
static int
ligature_match(
	const struct wb_buffer *data,
	size_t table,
	unsigned first,
	struct ligature_run *run,
	unsigned *glyph,
	size_t *end)
{
	unsigned coverage;
	unsigned covered;
	unsigned sets;
	unsigned offset;
	unsigned count;
	unsigned index;
	unsigned components;
	unsigned component;
	unsigned wanted;
	unsigned found;
	unsigned result;
	size_t set;
	size_t ligature;

	/* The set of ligatures that start with the glyph. */
	if (!text_table_u16(data, table + 2U, &coverage) || !text_table_coverage(data, table + coverage, first, &covered))
		return 0;
	if (!text_table_u16(data, table + 4U, &sets) || covered >= sets)
		return 0;
	if (!text_table_u16(data, table + 6U + (size_t)covered * 2U, &offset))
		return 0;
	set = table + offset;
	if (!text_table_u16(data, set, &count))
		return 0;

	/* The first whose components follow, in the font's order of preference. */
	for (index = 0; index < count; index++) {
		if (run->candidates == 0) {
			run->spent = 1;
			return 0;
		}
		run->candidates--;
		if (!text_table_u16(data, set + 2U + (size_t)index * 2U, &offset))
			return 0;
		ligature = set + offset;
		if (!text_table_u16(data, ligature, &result) || !text_table_u16(data, ligature + 2U, &components))
			return 0;
		if (components < 2U || components - 1U > LIGATURE_COMPONENTS)
			continue;
		for (component = 0; component + 1U < components; component++) {
			if (run->compares == 0) {
				run->spent = 1;
				return 0;
			}
			run->compares--;
			if (!text_table_u16(data, ligature + 4U + (size_t)component * 2U, &wanted))
				return 0;
			if (!ligature_glyph_at(run, component, &found) || found != wanted)
				break;
		}
		if (component + 1U < components)
			continue;
		*glyph = result;
		*end = run->ends[components - 2U];
		return 1;
	}
	return 0;
}

/*
 * Changes a glyph by a single substitution subtable (format 1 adds a delta
 * to the glyph's number, format 2 lists each covered glyph's substitute):
 * the glyph it substitutes, or the glyph itself when it does not cover it.
 */
static unsigned
ligature_single(
	const struct wb_buffer *data,
	size_t table,
	unsigned glyph)
{
	unsigned substitute;

	if (!ligature_single_find(data, table, glyph, &substitute))
		return glyph;
	return substitute;
}

/*
 * Finds the glyph a single substitution subtable substitutes for a glyph
 * (*substitute).  1 when the subtable covers the glyph and has its
 * substitute, else 0.
 */
static int
ligature_single_find(
	const struct wb_buffer *data,
	size_t table,
	unsigned glyph,
	unsigned *substitute)
{
	unsigned format;
	unsigned coverage;
	unsigned covered;
	unsigned value;

	if (!text_table_u16(data, table, &format) || !text_table_u16(data, table + 2U, &coverage))
		return 0;
	if (!text_table_coverage(data, table + coverage, glyph, &covered))
		return 0;
	if (!text_table_u16(data, table + 4U, &value))
		return 0;
	if (format == 1U) {
		*substitute = (glyph + value) & 0xffffU;
		return 1;
	}
	if (covered >= value || !text_table_u16(data, table + 6U + (size_t)covered * 2U, substitute))
		return 0;
	return 1;
}
