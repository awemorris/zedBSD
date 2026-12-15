/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads the LC_COLLATE tables of a locale record and compares and transforms
 * strings with them.
 *
 * A text is first turned into code points.  Each character or collating
 * element then has one weight for each level of the locale; the weights of a
 * level that are not IGNORE make that level's sequence, which is read from the
 * end when the level is backward, and which keeps a mark in the place of an
 * ignored character when the level is position.  Two texts are compared level
 * by level, and when every level is the same, by their code points, so that
 * two different texts never compare equal.
 */

#include "src/libc/locale-collate.h"
#include "src/libc/locale-ctype.h"
#include "src/libc/locale-db.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The state of the tables of a record before and after they are checked. */
#define COLLATE_STATE_UNKNOWN 0U
#define COLLATE_STATE_TABLES 1U
#define COLLATE_STATE_NONE 2U

/* The bits of a level's directive in the header table. */
#define COLLATE_DIRECTIVE_BACKWARD 1U
#define COLLATE_DIRECTIVE_POSITION 2U

/* The most characters of a collating element, the largest code point, and where bytes that are not characters go. */
#define COLLATE_ELEMENT_CHARS_MAX ZED_COLLATE_ELEMENT_CHARS_MAX
#define COLLATE_CODEPOINT_MAX 0x10ffffU
#define COLLATE_INVALID_BASE 0x110000U

/*
 * How a value is written by the transformation functions: in base 254, each
 * digit raised by 2 so that no digit is a NUL or the separator (1).
 */
#define COLLATE_DIGIT_BASE 254U
#define COLLATE_DIGIT_BIAS 2U
#define COLLATE_SEPARATOR 1U

/* How many characters of a text keep their working space on the stack. */
#define COLLATE_STACK_CHARS 256U

/*
 * The tables of a locale as the comparison reads them, the weights of a
 * level that has no weight for a character already worked out.
 *
 * It is made for each call from the blobs of the record, which were checked
 * once, and it only points into them.
 */
struct collate_view {
	unsigned levels;
	unsigned directives[COLL_WEIGHTS_MAX];
	uint32_t undefined[COLL_WEIGHTS_MAX];
	uint32_t placeholder;
	const unsigned char *chars;
	uint32_t char_count;
	uint32_t char_stride;
	const unsigned char *elements;
	uint32_t element_count;
	uint32_t element_stride;
	unsigned utf8;
};

/* Where the output of a transformation goes, and how much of it there would be. */
struct collate_emitter {
	char *bytes;
	wchar_t *wides;
	size_t capacity;
	size_t length;
};

/* Forward declarations. */
static int view_get(locale_t locale, struct collate_view *view);
static int tables_valid(const unsigned char *header, uint32_t header_size, const unsigned char *chars, uint32_t chars_size, const unsigned char *elements, uint32_t elements_size, uint32_t *maximum);
static int elements_valid(const unsigned char *elements, uint32_t size, unsigned levels, uint32_t *maximum);
static size_t utf8_next(const unsigned char *bytes, size_t available, uint32_t *codepoint);
static size_t decode_bytes(unsigned utf8, const char *text, size_t length, uint32_t *codepoints);
static size_t decode_wide(const wchar_t *text, size_t length, uint32_t *codepoints);
static const unsigned char *char_find(const struct collate_view *view, uint32_t codepoint);
static uint32_t element_first(const struct collate_view *view, uint32_t index);
static size_t element_match(const struct collate_view *view, uint32_t index, const uint32_t *text, size_t count, size_t position);
static void weights_at(const struct collate_view *view, const uint32_t *text, size_t count, size_t *position, uint32_t weights[COLL_WEIGHTS_MAX]);
static void keys_build(const struct collate_view *view, const uint32_t *text, size_t count, uint32_t *keys, size_t lengths[COLL_WEIGHTS_MAX]);
static int compare_words(const uint32_t *left, size_t left_count, const uint32_t *right, size_t right_count);
static int compare_texts(const struct collate_view *view, const uint32_t *left, size_t left_count, const uint32_t *right, size_t right_count, uint32_t *work);
static void emit_value(struct collate_emitter *emitter, int wide, uint32_t value, int separator);
static void emit_text(const struct collate_view *view, const uint32_t *keys, const size_t lengths[COLL_WEIGHTS_MAX], const uint32_t *text, size_t count, struct collate_emitter *emitter, int wide);
static size_t transform_text(const struct collate_view *view, const uint32_t *text, size_t count, uint32_t *work, struct collate_emitter *emitter, int wide);
static int same_words_ascending(const uint32_t *left, size_t left_count, const uint32_t *right, size_t right_count);

/*
 * Stores the weights of the character or collating element at a position.
 *
 * The longest collating element that the text has at the position is taken,
 * else the one character there.  A character the locale does not order gets
 * the weight of UNDEFINED at every level.  Returns 1 with the weights stored
 * and the position moved past what was weighed, or 0 when the locale has no
 * tables (nothing is stored or moved).
 */
int
__zed_collate_weights(locale_t locale, const uint32_t *text, size_t count,
		      size_t *position, uint32_t weights[COLL_WEIGHTS_MAX])
{
	struct collate_view view;
	unsigned level;
	int ready;

	/* Reads the tables of the locale. */
	ready = view_get(locale, &view);
	if (!ready)
		return 0;

	/* A position at the end of the text has nothing to weigh. */
	if (*position >= count)
		return 0;

	/* Levels the locale does not have weigh as IGNORE. */
	for (level = 0; level < COLL_WEIGHTS_MAX; level++)
		weights[level] = 0;
	weights_at(&view, text, count, position, weights);

	/* Succeeded: the weights of one step of the text are stored. */
	return 1;
}

/*
 * Compares two texts of code points in the order of a locale.
 *
 * Returns a negative number, 0 or a positive number.  A locale without
 * tables, and a text pair whose working space cannot be had, are compared by
 * code point.
 */
int
__zed_collate_cmp(locale_t locale, const uint32_t *left, size_t left_count,
		  const uint32_t *right, size_t right_count)
{
	struct collate_view view;
	uint32_t stack[COLLATE_STACK_CHARS * 2U * COLL_WEIGHTS_MAX];
	uint32_t *work;
	size_t words;
	int result;
	int ready;

	/* Without tables the order is the order of code points. */
	ready = view_get(locale, &view);
	if (!ready)
		return compare_words(left, left_count, right, right_count);

	/* Finds room for the weights of both texts. */
	if (left_count > SIZE_MAX / 8U || right_count > SIZE_MAX / 8U)
		return compare_words(left, left_count, right, right_count);
	words = (left_count + right_count) * view.levels;
	work = stack;
	if (words > sizeof(stack) / sizeof(stack[0])) {
		work = malloc(words * sizeof(*work));
		if (work == NULL)
			return compare_words(left, left_count, right,
					     right_count);
	}

	/* Compares the levels, then the code points. */
	result = compare_texts(&view, left, left_count, right, right_count,
			       work);
	if (work != stack)
		free(work);

	/* Succeeded: the sign of the comparison. */
	return result;
}

/*
 * Stores the characters that have the same first-level weight as a
 * character, the character first.
 *
 * A character the locale does not order, or one ignored at the first level
 * (weight 0), is equal to no other.  Returns how many characters are stored,
 * never more than the capacity.
 */
int
__zed_collate_equiv(locale_t locale, uint32_t character, uint32_t *out,
		    size_t capacity)
{
	struct collate_view view;
	const unsigned char *entry;
	uint32_t weight;
	uint32_t index;
	uint32_t other;
	uint32_t other_weight;
	size_t count;
	int ready;

	/* A call with no room has nothing to store. */
	if (capacity == 0)
		return 0;

	/* The character is always in its own class. */
	out[0] = character;
	count = 1;

	/* Without tables the character is alone. */
	ready = view_get(locale, &view);
	if (!ready)
		return (int)count;

	/* So is a character the tables do not order. */
	entry = char_find(&view, character);
	if (entry == NULL)
		return (int)count;

	/* So is one that is ignored at the first level. */
	weight = kern_locale_get32(entry + 4U);
	if (weight == 0)
		return (int)count;

	/* Takes every other character that has the weight at the first level. */
	for (index = 0; index < view.char_count && count < capacity; index++) {
		entry = view.chars + 4U + index * view.char_stride;
		other = kern_locale_get32(entry);
		other_weight = kern_locale_get32(entry + 4U);
		if (other == character || other_weight != weight)
			continue;

		/* Adds the character to the class. */
		out[count] = other;
		count++;
	}

	/* Succeeded: the class. */
	return (int)count;
}

/*
 * Turns the name inside [.name.] into the characters it stands for.
 *
 * Returns 0 with the characters in seq, or -1 when the name is empty, is not
 * valid text, is several characters that are no collating element of the
 * locale, or is too long to be one.
 */
int
__zed_collate_symbol(locale_t locale, const char *name, size_t length,
		     uint32_t *seq, size_t *seq_len)
{
	struct collate_view view;
	struct zed_locale_record *ctype;
	uint32_t codes[COLLATE_ELEMENT_CHARS_MAX * 4U];
	uint32_t first;
	uint32_t element_start;
	unsigned utf8;
	size_t count;
	size_t index;
	size_t matched;
	int ready;

	/* An element is at most 32 characters of at most 4 bytes. */
	if (length == 0 || length > sizeof(codes) / sizeof(codes[0]))
		return -1;

	/* Finds how the locale encodes characters: from the tables, or from LC_CTYPE. */
	ready = view_get(locale, &view);
	utf8 = 1;
	if (ready) {
		utf8 = view.utf8;
	} else {
		ctype = __zed_locale_ctype_record(locale);
		if (ctype != NULL)
			utf8 = zed_locale_record_utf8(ctype);
	}

	/* Reads the characters of the name. */
	count = decode_bytes(utf8, name, length, codes);
	if (count == 0 || count > COLLATE_ELEMENT_CHARS_MAX)
		return -1;

	/* A byte that is no character is not part of a name. */
	for (index = 0; index < count; index++) {
		if (codes[index] > COLLATE_CODEPOINT_MAX)
			return -1;
	}

	/* One character stands for itself. */
	if (count == 1) {
		seq[0] = codes[0];
		*seq_len = 1;
		return 0;
	}

	/* Several characters must be a collating element of the locale. */
	if (!ready)
		return -1;

	/* Looks for an element that is the name. */
	first = codes[0];
	for (index = 0; index < view.element_count; index++) {
		element_start = element_first(&view, (uint32_t)index);
		if (element_start != first)
			continue;

		/* Takes an element that is just the name, not one that only begins with it. */
		matched = element_match(&view, (uint32_t)index, codes, count,
					0);
		if (matched != count)
			continue;

		/* Succeeded: the characters of the element. */
		memcpy(seq, codes, count * sizeof(codes[0]));
		*seq_len = count;
		return 0;
	}

	/* The name is no element. */
	return -1;
}

/*
 * Compares two strings in the collating sequence of a locale.
 *
 * Returns 1 with the result stored when the locale has tables, and 0 when it
 * has none or memory ran short (the caller then compares the bytes).
 */
int
__zed_collate_strcoll(locale_t locale, const char *left, const char *right,
		      int *result)
{
	struct collate_view view;
	uint32_t stack[(COLLATE_STACK_CHARS * 2U) * (1U + COLL_WEIGHTS_MAX)];
	uint32_t *buffer;
	uint32_t *left_codes;
	uint32_t *right_codes;
	uint32_t *work;
	size_t left_length;
	size_t right_length;
	size_t left_count;
	size_t right_count;
	size_t words;
	int ready;

	/* Reads the tables of the locale. */
	ready = view_get(locale, &view);
	if (!ready)
		return 0;

	/* Finds room for the code points and the weights of both strings. */
	left_length = strlen(left);
	right_length = strlen(right);
	if (left_length > SIZE_MAX / 64U || right_length > SIZE_MAX / 64U)
		return 0;
	words = (left_length + right_length) * (1U + view.levels);
	buffer = stack;
	if (left_length > COLLATE_STACK_CHARS ||
	    right_length > COLLATE_STACK_CHARS) {
		buffer = malloc((words != 0 ? words : 1U) * sizeof(*buffer));
		if (buffer == NULL)
			return 0;
	}
	left_codes = buffer;
	right_codes = buffer + left_length;
	work = buffer + left_length + right_length;

	/* Turns the bytes into code points and compares them. */
	left_count = decode_bytes(view.utf8, left, left_length, left_codes);
	right_count = decode_bytes(view.utf8, right, right_length, right_codes);
	*result = compare_texts(&view, left_codes, left_count, right_codes,
				right_count, work);
	if (buffer != stack)
		free(buffer);

	/* Succeeded: the answer is stored. */
	return 1;
}

/*
 * Transforms a string so that comparing the results as bytes gives the
 * order of strcoll.
 *
 * The result is the weights of each level (three bytes each) with a byte of 1
 * after each level, then the code points (three bytes each).  The length it
 * would have is stored; at most count bytes are written, the last of them a
 * NUL when count is not 0.  Returns 1, or 0 when the locale has no tables or
 * memory ran short.
 */
int
__zed_collate_strxfrm(locale_t locale, char *destination, const char *source,
		      size_t count, size_t *length)
{
	struct collate_view view;
	struct collate_emitter emitter;
	uint32_t stack[COLLATE_STACK_CHARS * (1U + COLL_WEIGHTS_MAX)];
	uint32_t *buffer;
	size_t source_length;
	size_t text_count;
	int ready;

	/* Reads the tables of the locale. */
	ready = view_get(locale, &view);
	if (!ready)
		return 0;

	/* Finds room for the code points and the weights. */
	source_length = strlen(source);
	if (source_length > SIZE_MAX / 64U)
		return 0;
	buffer = stack;
	if (source_length > COLLATE_STACK_CHARS) {
		buffer = malloc(source_length * (1U + view.levels) *
				sizeof(*buffer));
		if (buffer == NULL)
			return 0;
	}

	/* Writes the transformed string. */
	text_count = decode_bytes(view.utf8, source, source_length, buffer);
	emitter.bytes = destination;
	emitter.wides = NULL;
	emitter.capacity = count;
	emitter.length = 0;
	*length = transform_text(&view, buffer, text_count, buffer + source_length,
				 &emitter, 0);
	if (buffer != stack)
		free(buffer);

	/* Succeeded: the length is stored. */
	return 1;
}

/*
 * Compares two wide strings in the collating sequence of a locale.
 *
 * Returns 1 with the result stored when the locale has tables, and 0 when it
 * has none or memory ran short.
 */
int
__zed_collate_wcscoll(locale_t locale, const wchar_t *left,
		      const wchar_t *right, int *result)
{
	struct collate_view view;
	uint32_t stack[(COLLATE_STACK_CHARS * 2U) * (1U + COLL_WEIGHTS_MAX)];
	uint32_t *buffer;
	uint32_t *left_codes;
	uint32_t *right_codes;
	uint32_t *work;
	size_t left_length;
	size_t right_length;
	size_t words;
	int ready;

	/* Reads the tables of the locale. */
	ready = view_get(locale, &view);
	if (!ready)
		return 0;

	/* Finds room for the code points and the weights of both strings. */
	left_length = 0;
	while (left[left_length] != 0)
		left_length++;
	right_length = 0;
	while (right[right_length] != 0)
		right_length++;
	if (left_length > SIZE_MAX / 64U || right_length > SIZE_MAX / 64U)
		return 0;
	words = (left_length + right_length) * (1U + view.levels);
	buffer = stack;
	if (left_length > COLLATE_STACK_CHARS ||
	    right_length > COLLATE_STACK_CHARS) {
		buffer = malloc((words != 0 ? words : 1U) * sizeof(*buffer));
		if (buffer == NULL)
			return 0;
	}
	left_codes = buffer;
	right_codes = buffer + left_length;
	work = buffer + left_length + right_length;

	/* Compares the code points of the strings. */
	(void)decode_wide(left, left_length, left_codes);
	(void)decode_wide(right, right_length, right_codes);
	*result = compare_texts(&view, left_codes, left_length, right_codes,
				right_length, work);
	if (buffer != stack)
		free(buffer);

	/* Succeeded: the answer is stored. */
	return 1;
}

/*
 * Transforms a wide string so that comparing the results as wide strings
 * gives the order of wcscoll.
 *
 * The result has one wide character for each weight (the weight plus 2), one
 * of value 1 after each level, then one for each code point.  The length it
 * would have is stored; at most count characters are written, the last of
 * them a null when count is not 0.  Returns 1, or 0 when the locale has no
 * tables or memory ran short.
 */
int
__zed_collate_wcsxfrm(locale_t locale, wchar_t *destination,
		      const wchar_t *source, size_t count, size_t *length)
{
	struct collate_view view;
	struct collate_emitter emitter;
	uint32_t stack[COLLATE_STACK_CHARS * (1U + COLL_WEIGHTS_MAX)];
	uint32_t *buffer;
	size_t source_length;
	int ready;

	/* Reads the tables of the locale. */
	ready = view_get(locale, &view);
	if (!ready)
		return 0;

	/* Finds room for the code points and the weights. */
	source_length = 0;
	while (source[source_length] != 0)
		source_length++;
	if (source_length > SIZE_MAX / 64U)
		return 0;
	buffer = stack;
	if (source_length > COLLATE_STACK_CHARS) {
		buffer = malloc(source_length * (1U + view.levels) *
				sizeof(*buffer));
		if (buffer == NULL)
			return 0;
	}

	/* Writes the transformed string. */
	(void)decode_wide(source, source_length, buffer);
	emitter.bytes = NULL;
	emitter.wides = destination;
	emitter.capacity = count;
	emitter.length = 0;
	*length = transform_text(&view, buffer, source_length,
				 buffer + source_length, &emitter, 1);
	if (buffer != stack)
		free(buffer);

	/* Succeeded: the length is stored. */
	return 1;
}

/*
 * Reads the collation tables of a locale, and checks them the first time.
 *
 * The verdict is kept in the record, so a record is checked once.  Returns 1
 * with the view filled when the tables are well formed, and 0 when the locale
 * has none or they are not well formed (the locale then orders by code point).
 */
static int
view_get(locale_t locale, struct collate_view *view)
{
	struct zed_locale_record *record;
	struct zed_locale_record *ctype;
	const unsigned char *header;
	const unsigned char *chars;
	const unsigned char *elements;
	uint32_t header_size;
	uint32_t chars_size;
	uint32_t elements_size;
	uint32_t maximum;
	unsigned state;
	unsigned level;
	int valid;

	/* Finds the LC_COLLATE record of the locale. */
	record = __zed_locale_collate_record(locale);
	if (record == NULL)
		return 0;
	state = zed_locale_record_collate_state(record, &maximum);
	if (state == COLLATE_STATE_NONE)
		return 0;

	/* Reads the three tables the record may have. */
	header = zed_locale_record_blob(record,
					KERN_LOCALE_BLOB_COLLATE_HEADER,
					&header_size);
	chars = zed_locale_record_blob(record, KERN_LOCALE_BLOB_COLLATE_CHARS,
				       &chars_size);
	elements = zed_locale_record_blob(record,
					  KERN_LOCALE_BLOB_COLLATE_ELEMENTS,
					  &elements_size);

	/* Checks the shape of the tables the first time. */
	if (state == COLLATE_STATE_UNKNOWN) {
		valid = 0;
		if (header != NULL && chars != NULL)
			valid = tables_valid(header, header_size, chars,
					     chars_size, elements,
					     elements_size, &maximum);
		if (!valid) {
			zed_locale_record_set_collate_state(
			    record, COLLATE_STATE_NONE, 0);
			return 0;
		}
		zed_locale_record_set_collate_state(record,
						    COLLATE_STATE_TABLES,
						    maximum);
	}

	/* Takes the levels and what each of them does. */
	view->levels = kern_locale_get32(header);
	for (level = 0; level < view->levels; level++) {
		view->directives[level] =
		    kern_locale_get32(header + 4U + level * 4U);
		view->undefined[level] = kern_locale_get32(
		    header + 4U + (view->levels + level) * 4U);

		/* A level without a weight for UNDEFINED puts them after all. */
		if (view->undefined[level] == 0)
			view->undefined[level] = maximum + 1U;
	}
	for (level = view->levels; level < COLL_WEIGHTS_MAX; level++) {
		view->directives[level] = 0;
		view->undefined[level] = 0;
	}

	/* The mark of an ignored character on a position level is above all weights. */
	view->placeholder = maximum + 2U;

	/* Takes the characters and the collating elements. */
	view->chars = chars;
	view->char_count = kern_locale_get32(chars);
	view->char_stride = (1U + view->levels) * 4U;
	view->elements = elements;
	view->element_count = elements != NULL ? kern_locale_get32(elements) : 0;
	view->element_stride = (2U + view->levels) * 4U;

	/* Characters are decoded as the locale of the characters decodes them. */
	view->utf8 = 1;
	ctype = __zed_locale_ctype_record(locale);
	if (ctype != NULL)
		view->utf8 = zed_locale_record_utf8(ctype);

	/* Succeeded: the tables are ready to be read. */
	return 1;
}

/*
 * Checks the shape of the three tables.
 *
 * The header has 1 to COLL_WEIGHTS_MAX levels, directives of the two known
 * bits, and a weight of UNDEFINED for each level.  The characters are
 * ascending by code point.  The collating elements, which the record may not
 * have, are valid sequences of at least two characters inside the table, in
 * ascending order.  No weight is larger than a transformed string can hold.
 * Returns 1 and the largest weight, or 0.
 */
static int
tables_valid(const unsigned char *header, uint32_t header_size,
	     const unsigned char *chars, uint32_t chars_size,
	     const unsigned char *elements, uint32_t elements_size,
	     uint32_t *maximum)
{
	uint32_t levels;
	uint32_t count;
	uint32_t index;
	uint32_t level;
	uint32_t stride;
	uint32_t value;
	uint32_t previous;
	const unsigned char *entry;

	*maximum = 0;

	/* The header holds the number of levels, then two words for each. */
	if (header_size < 4U)
		return 0;
	levels = kern_locale_get32(header);
	if (levels < 1U || levels > COLL_WEIGHTS_MAX)
		return 0;
	if (header_size != 4U + levels * 8U)
		return 0;

	/* Each directive uses only the bits that are defined. */
	for (level = 0; level < levels; level++) {
		value = kern_locale_get32(header + 4U + level * 4U);
		if ((value & ~(COLLATE_DIRECTIVE_BACKWARD |
			       COLLATE_DIRECTIVE_POSITION)) != 0)
			return 0;
	}

	/* The weights of UNDEFINED are within what a transformation holds. */
	for (level = 0; level < levels; level++) {
		value = kern_locale_get32(header + 4U + (levels + level) * 4U);
		if (value > ZED_COLLATE_WEIGHT_MAX)
			return 0;
		if (value > *maximum)
			*maximum = value;
	}

	/* The characters are a count, then that many code points with weights. */
	if (chars_size < 4U)
		return 0;
	count = kern_locale_get32(chars);
	stride = (1U + levels) * 4U;
	if (count > (chars_size - 4U) / stride)
		return 0;
	if (chars_size != 4U + count * stride)
		return 0;
	previous = 0;
	for (index = 0; index < count; index++) {
		entry = chars + 4U + index * stride;
		value = kern_locale_get32(entry);
		if (index > 0 && value <= previous)
			return 0;
		previous = value;
		for (level = 0; level < levels; level++) {
			value = kern_locale_get32(entry + 4U + level * 4U);
			if (value > ZED_COLLATE_WEIGHT_MAX)
				return 0;
			if (value > *maximum)
				*maximum = value;
		}
	}

	/* A record without collating elements is as good as one with none. */
	if (elements == NULL)
		return 1;
	return elements_valid(elements, elements_size, levels, maximum);
}

/*
 * Checks the table of collating elements: a count, that many entries of an
 * offset, a length and the weights, then the characters the entries point at
 * as UTF-8.  The sequences ascend, so that a text position finds its
 * candidates by a binary search.
 */
static int
elements_valid(const unsigned char *elements, uint32_t size, unsigned levels,
	       uint32_t *maximum)
{
	uint32_t count;
	uint32_t index;
	uint32_t stride;
	uint32_t first;
	uint32_t offset;
	uint32_t length;
	uint32_t used;
	uint32_t value;
	uint32_t previous[COLLATE_ELEMENT_CHARS_MAX];
	uint32_t current[COLLATE_ELEMENT_CHARS_MAX];
	size_t previous_count;
	size_t current_count;
	size_t step;
	unsigned level;
	const unsigned char *entry;

	/* The table holds at least its count, and the entries it counts. */
	if (size < 4U)
		return 0;
	count = kern_locale_get32(elements);
	stride = (2U + levels) * 4U;
	if (count > (size - 4U) / stride)
		return 0;
	first = 4U + count * stride;
	previous_count = 0;

	/* Checks each entry. */
	for (index = 0; index < count; index++) {
		entry = elements + 4U + index * stride;
		offset = kern_locale_get32(entry);
		length = kern_locale_get32(entry + 4U);

		/* The characters of the entry lie after the entries, inside the table. */
		if (length < 2U || offset < first || offset > size ||
		    length > size - offset)
			return 0;

		/* The weights are within what a transformation holds. */
		for (level = 0; level < levels; level++) {
			value = kern_locale_get32(entry + 8U + level * 4U);
			if (value > ZED_COLLATE_WEIGHT_MAX)
				return 0;
			if (value > *maximum)
				*maximum = value;
		}

		/* The characters are UTF-8, at least two of them, as many as the length holds. */
		used = 0;
		current_count = 0;
		while (used < length) {
			if (current_count == COLLATE_ELEMENT_CHARS_MAX)
				return 0;
			step = utf8_next(elements + offset + used, length - used,
					 &current[current_count]);
			if (step == 0)
				return 0;
			used += (uint32_t)step;
			current_count++;
		}
		if (current_count < 2U)
			return 0;

		/* The entries ascend by their characters, none twice. */
		if (index > 0 &&
		    !same_words_ascending(previous, previous_count, current,
					  current_count))
			return 0;
		memcpy(previous, current, current_count * sizeof(previous[0]));
		previous_count = current_count;
	}

	/* Succeeded: every entry is well formed. */
	return 1;
}

/* Tells whether the first sequence is less than the second. */
static int
same_words_ascending(const uint32_t *left, size_t left_count,
		     const uint32_t *right, size_t right_count)
{
	int order;

	/* Compares the words of the two sequences. */
	order = compare_words(left, left_count, right, right_count);
	if (order < 0)
		return 1;

	/* The first is not before the second. */
	return 0;
}

/*
 * Reads one character of UTF-8 from bytes that may end early.
 *
 * Returns the number of bytes it takes and stores the code point, or 0 when
 * the bytes do not start a character: a stray continuation byte, a byte that
 * no character starts with, a character cut short, a longer form than needed,
 * a surrogate, or a value past ISO/IEC 10646.
 */
static size_t
utf8_next(const unsigned char *bytes, size_t available, uint32_t *codepoint)
{
	unsigned char first;
	unsigned char second;
	size_t needed;
	size_t index;
	uint32_t value;

	/* Nothing to read. */
	if (available == 0)
		return 0;

	/* A byte below 0x80 is a character by itself. */
	first = bytes[0];
	if (first < 0x80U) {
		*codepoint = first;
		return 1;
	}

	/* The first byte tells how many bytes the character takes. */
	if (first >= 0xc2U && first <= 0xdfU) {
		needed = 2;
		value = first & 0x1fU;
	} else if (first >= 0xe0U && first <= 0xefU) {
		needed = 3;
		value = first & 0x0fU;
	} else if (first >= 0xf0U && first <= 0xf4U) {
		needed = 4;
		value = first & 0x07U;
	} else {
		return 0;
	}
	if (available < needed)
		return 0;

	/* The rest are continuation bytes. */
	for (index = 1; index < needed; index++) {
		if ((bytes[index] & 0xc0U) != 0x80U)
			return 0;
		value = (value << 6) | (bytes[index] & 0x3fU);
	}

	/* The forms that are longer than they need to be, surrogates and the part past 10FFFF are not characters. */
	second = bytes[1];
	if (first == 0xe0U && second < 0xa0U)
		return 0;
	if (first == 0xf0U && second < 0x90U)
		return 0;
	if (value >= 0xd800U && value <= 0xdfffU)
		return 0;
	if (value > COLLATE_CODEPOINT_MAX)
		return 0;

	/* Succeeded: one character. */
	*codepoint = value;
	return needed;
}

/*
 * Turns the bytes of a string into code points.
 *
 * In a UTF-8 locale a byte that does not start a valid character becomes the
 * code point 0x110000 plus the byte, which keeps the order of such bytes and
 * stays above every character.  In another locale each byte is a code point.
 * Returns how many code points there are, never more than the bytes.
 */
static size_t
decode_bytes(unsigned utf8, const char *text, size_t length,
	     uint32_t *codepoints)
{
	size_t position;
	size_t count;
	size_t step;
	uint32_t value;

	position = 0;
	count = 0;

	/* Reads the characters in turn. */
	while (position < length) {
		if (!utf8) {
			codepoints[count++] = (unsigned char)text[position++];
			continue;
		}
		step = utf8_next((const unsigned char *)text + position,
				 length - position, &value);
		if (step == 0) {
			codepoints[count++] =
			    COLLATE_INVALID_BASE +
			    (unsigned char)text[position];
			position++;
			continue;
		}
		codepoints[count++] = value;
		position += step;
	}

	/* Succeeded: the code points are stored. */
	return count;
}

/*
 * Turns a wide string into code points.
 *
 * A value that is not a code point of ISO/IEC 10646 becomes 0x110000 plus its
 * lowest byte, so that every value stays within what a transformed string
 * holds.  Returns how many there are, which is the length.
 */
static size_t
decode_wide(const wchar_t *text, size_t length, uint32_t *codepoints)
{
	size_t index;
	uint32_t value;

	/* Takes each wide character as a code point. */
	for (index = 0; index < length; index++) {
		value = (uint32_t)text[index];
		if (value > COLLATE_CODEPOINT_MAX)
			value = COLLATE_INVALID_BASE + (value & 0xffU);
		codepoints[index] = value;
	}

	/* Succeeded: as many code points as characters. */
	return length;
}

/* Finds the entry of a character in the table of characters, or NULL. */
static const unsigned char *
char_find(const struct collate_view *view, uint32_t codepoint)
{
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t value;
	const unsigned char *entry;

	low = 0;
	high = view->char_count;

	/* Searches the characters, which ascend. */
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = view->chars + 4U + middle * view->char_stride;
		value = kern_locale_get32(entry);
		if (codepoint < value) {
			high = middle;
		} else if (codepoint > value) {
			low = middle + 1U;
		} else {
			return entry;
		}
	}

	/* The locale does not order the character. */
	return NULL;
}

/* Returns the first code point of a collating element. */
static uint32_t
element_first(const struct collate_view *view, uint32_t index)
{
	const unsigned char *entry;
	uint32_t offset;
	uint32_t length;
	uint32_t codepoint;

	/* The element was checked to start with a character. */
	entry = view->elements + 4U + index * view->element_stride;
	offset = kern_locale_get32(entry);
	length = kern_locale_get32(entry + 4U);
	codepoint = 0;
	(void)utf8_next(view->elements + offset, length, &codepoint);

	/* Succeeded: the first character. */
	return codepoint;
}

/*
 * Tells how many characters of the text at a position a collating element
 * takes, or 0 when the text does not have the element there.
 */
static size_t
element_match(const struct collate_view *view, uint32_t index,
	      const uint32_t *text, size_t count, size_t position)
{
	const unsigned char *entry;
	const unsigned char *sequence;
	uint32_t offset;
	uint32_t length;
	uint32_t used;
	uint32_t codepoint;
	size_t matched;
	size_t step;

	entry = view->elements + 4U + index * view->element_stride;
	offset = kern_locale_get32(entry);
	length = kern_locale_get32(entry + 4U);
	sequence = view->elements + offset;
	used = 0;
	matched = 0;

	/* Compares the characters of the element with the text. */
	while (used < length) {
		step = utf8_next(sequence + used, length - used, &codepoint);
		if (step == 0)
			return 0;
		if (position + matched >= count)
			return 0;
		if (text[position + matched] != codepoint)
			return 0;
		used += (uint32_t)step;
		matched++;
	}

	/* Succeeded: the element is there. */
	return matched;
}

/* Stores the weights of the character or element at a position and moves past it. */
static void
weights_at(const struct collate_view *view, const uint32_t *text,
	   size_t count, size_t *position, uint32_t weights[COLL_WEIGHTS_MAX])
{
	const unsigned char *entry;
	uint32_t codepoint;
	uint32_t low;
	uint32_t high;
	uint32_t middle;
	uint32_t index;
	uint32_t best;
	size_t best_length;
	size_t matched;
	unsigned level;

	codepoint = text[*position];
	best = 0;
	best_length = 0;

	/* Finds the first collating element that starts with the character. */
	low = 0;
	high = view->element_count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (element_first(view, middle) < codepoint)
			low = middle + 1U;
		else
			high = middle;
	}

	/* Takes the longest of the elements that the text has here. */
	for (index = low; index < view->element_count; index++) {
		if (element_first(view, index) != codepoint)
			break;
		matched = element_match(view, index, text, count, *position);
		if (matched > best_length) {
			best_length = matched;
			best = index;
		}
	}
	if (best_length > 0) {
		entry = view->elements + 4U + best * view->element_stride;
		for (level = 0; level < view->levels; level++)
			weights[level] =
			    kern_locale_get32(entry + 8U + level * 4U);
		*position += best_length;
		return;
	}

	/* Else the one character, or UNDEFINED when the locale does not order it. */
	entry = char_find(view, codepoint);
	for (level = 0; level < view->levels; level++) {
		if (entry != NULL)
			weights[level] =
			    kern_locale_get32(entry + 4U + level * 4U);
		else
			weights[level] = view->undefined[level];
	}
	*position += 1U;
}

/*
 * Builds the weight sequence of each level of a text.
 *
 * The sequence of level L is stored at keys + L * count and has lengths[L]
 * weights.  A weight of 0 (IGNORE) is left out, except on a position level,
 * where a mark above all weights takes its place.  A backward level is
 * reversed.
 */
static void
keys_build(const struct collate_view *view, const uint32_t *text,
	   size_t count, uint32_t *keys, size_t lengths[COLL_WEIGHTS_MAX])
{
	uint32_t weights[COLL_WEIGHTS_MAX];
	size_t position;
	size_t first;
	size_t last;
	uint32_t swap;
	unsigned level;

	for (level = 0; level < COLL_WEIGHTS_MAX; level++) {
		weights[level] = 0;
		lengths[level] = 0;
	}
	position = 0;

	/* Weighs the text one character or element at a time. */
	while (position < count) {
		weights_at(view, text, count, &position, weights);
		for (level = 0; level < view->levels; level++) {
			if (weights[level] != 0) {
				keys[level * count + lengths[level]] =
				    weights[level];
				lengths[level]++;
			} else if ((view->directives[level] &
				    COLLATE_DIRECTIVE_POSITION) != 0) {
				keys[level * count + lengths[level]] =
				    view->placeholder;
				lengths[level]++;
			}
		}
	}

	/* Reverses the levels that are read from the end. */
	for (level = 0; level < view->levels; level++) {
		if ((view->directives[level] & COLLATE_DIRECTIVE_BACKWARD) ==
		    0)
			continue;
		first = 0;
		last = lengths[level];
		while (first + 1U < last) {
			last--;
			swap = keys[level * count + first];
			keys[level * count + first] = keys[level * count + last];
			keys[level * count + last] = swap;
			first++;
		}
	}
}

/*
 * Compares two sequences of words, the shorter one coming first when it is
 * the start of the longer.  Returns -1, 0 or 1.
 */
static int
compare_words(const uint32_t *left, size_t left_count, const uint32_t *right,
	      size_t right_count)
{
	size_t shorter;
	size_t index;

	shorter = left_count < right_count ? left_count : right_count;

	/* Finds the first word that differs. */
	for (index = 0; index < shorter; index++) {
		if (left[index] < right[index])
			return -1;
		if (left[index] > right[index])
			return 1;
	}

	/* The words are the same as far as both go, so the shorter is first. */
	if (left_count < right_count)
		return -1;
	if (left_count > right_count)
		return 1;
	return 0;
}

/*
 * Compares two texts of code points: the levels in turn, then the code
 * points.  The work space holds one word for each character and level of
 * both texts.  Returns -1, 0 or 1.
 */
static int
compare_texts(const struct collate_view *view, const uint32_t *left,
	      size_t left_count, const uint32_t *right, size_t right_count,
	      uint32_t *work)
{
	size_t left_lengths[COLL_WEIGHTS_MAX];
	size_t right_lengths[COLL_WEIGHTS_MAX];
	uint32_t *left_keys;
	uint32_t *right_keys;
	unsigned level;
	int order;

	/* Builds the weights of both texts. */
	left_keys = work;
	right_keys = work + left_count * view->levels;
	keys_build(view, left, left_count, left_keys, left_lengths);
	keys_build(view, right, right_count, right_keys, right_lengths);

	/* The first level that differs decides. */
	for (level = 0; level < view->levels; level++) {
		order = compare_words(left_keys + level * left_count,
				      left_lengths[level],
				      right_keys + level * right_count,
				      right_lengths[level]);
		if (order != 0)
			return order;
	}

	/* Every level is the same, so the code points decide. */
	return compare_words(left, left_count, right, right_count);
}

/* Writes one value of a transformed string, as three bytes or one wide character. */
static void
emit_value(struct collate_emitter *emitter, int wide, uint32_t value,
	   int separator)
{
	unsigned char digits[3];
	unsigned index;
	size_t count;

	/* A wide string holds each value in one character. */
	if (wide) {
		if (emitter->wides != NULL &&
		    emitter->length + 1U < emitter->capacity)
			emitter->wides[emitter->length] =
			    (wchar_t)(separator ? COLLATE_SEPARATOR
						: value + COLLATE_DIGIT_BIAS);
		emitter->length++;
		return;
	}

	/* The separator is one byte. */
	if (separator) {
		if (emitter->bytes != NULL &&
		    emitter->length + 1U < emitter->capacity)
			emitter->bytes[emitter->length] =
			    (char)COLLATE_SEPARATOR;
		emitter->length++;
		return;
	}

	/* A value is three digits of base 254, the most significant first. */
	digits[2] = (unsigned char)(value % COLLATE_DIGIT_BASE +
				    COLLATE_DIGIT_BIAS);
	value /= COLLATE_DIGIT_BASE;
	digits[1] = (unsigned char)(value % COLLATE_DIGIT_BASE +
				    COLLATE_DIGIT_BIAS);
	value /= COLLATE_DIGIT_BASE;
	digits[0] = (unsigned char)(value % COLLATE_DIGIT_BASE +
				    COLLATE_DIGIT_BIAS);
	for (index = 0; index < 3U; index++) {
		count = emitter->length;
		if (emitter->bytes != NULL && count + 1U < emitter->capacity)
			emitter->bytes[count] = (char)digits[index];
		emitter->length++;
	}
}

/* Writes the sequences of the levels, then the code points. */
static void
emit_text(const struct collate_view *view, const uint32_t *keys,
	  const size_t lengths[COLL_WEIGHTS_MAX], const uint32_t *text,
	  size_t count, struct collate_emitter *emitter, int wide)
{
	size_t index;
	unsigned level;

	/* Each level, then a separator. */
	for (level = 0; level < view->levels; level++) {
		for (index = 0; index < lengths[level]; index++)
			emit_value(emitter, wide, keys[level * count + index],
				   0);
		emit_value(emitter, wide, 0, 1);
	}

	/* The code points are the last level. */
	for (index = 0; index < count; index++)
		emit_value(emitter, wide, text[index], 0);
}

/*
 * Writes the transformation of a text and returns the length it has.
 *
 * Writes at most the capacity of the emitter and ends what it wrote with a
 * NUL when the capacity is not 0.  The work space holds one word for each
 * character and level.
 */
static size_t
transform_text(const struct collate_view *view, const uint32_t *text,
	       size_t count, uint32_t *work, struct collate_emitter *emitter,
	       int wide)
{
	size_t lengths[COLL_WEIGHTS_MAX];
	size_t end;

	/* Builds the weights of the text and writes them. */
	keys_build(view, text, count, work, lengths);
	emit_text(view, work, lengths, text, count, emitter, wide);

	/* Ends the output with a NUL inside the capacity. */
	if (emitter->capacity != 0) {
		end = emitter->length < emitter->capacity - 1U
			  ? emitter->length
			  : emitter->capacity - 1U;
		if (wide && emitter->wides != NULL)
			emitter->wides[end] = 0;
		if (!wide && emitter->bytes != NULL)
			emitter->bytes[end] = '\0';
	}

	/* The length the output has, whatever fitted. */
	return emitter->length;
}
