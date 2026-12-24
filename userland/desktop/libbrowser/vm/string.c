/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Strings in the heap.
 *
 * A string holds Latin-1 bytes when every unit is below 256 and UTF-16
 * units otherwise; the makers narrow automatically, so two strings with
 * the same characters always have the same form.  The characters never
 * change.  They follow the header in the same cell, except in a string
 * made by concatenation that appending can go on from (VM_STRING_BUFFERED).
 *
 * The characters of such a string are the first length units of a buffer
 * cell, and the buffer's invariants are these:
 *
 *   1. length <= buffer->used <= buffer->capacity, and the string is a
 *      prefix of the buffer (it has no offset).
 *   2. The units below used are written once and never change; appending
 *      writes only at used and above, and then advances used.
 *   3. A string appends in place only when its length is the buffer's used
 *      (it is the last string made from the buffer), the buffer is not
 *      grown (see 5), the room is enough, and the form fits (the buffer is
 *      wide, or both it and the new text are narrow).  The new text is read
 *      before used moves, so a string may append itself.
 *   4. The string is wide exactly when its buffer is.  A wide buffer was
 *      made for text with a unit above 0xff, and every string that points
 *      to it is at least as long as that text, so it holds such a unit:
 *      the form is still the one the makers would have chosen.
 *   5. A buffer is never grown; a new one is made and the old one is
 *      left to the strings that point to it.  A new one is made from the
 *      used units of a buffer only once: the buffer is then marked grown,
 *      and a string that points to it concatenates into an ordinary string
 *      from then on, so strings that branch off one buffer do not each
 *      take a buffer of their own.
 *   6. Only the thread that owns the heap appends.  Another thread that
 *      reads a string reads below its length, which no append writes.
 *   7. The string's trace marks its buffer; the buffer refers to no cell.
 *   8. generation is fixed when the buffer is made: the number of buffers
 *      made by growing before it, up to STRING_GROWTH_EXACT.  Below that
 *      the capacity is what the buffer's heap cell has room for anyway (so
 *      a concatenation made once wastes nothing); from there on it is twice
 *      the length, so a string built by appending copies its characters a
 *      constant number of times in all.
 */

#include "vm/internal.h"

#include <assert.h>
#include <string.h>

/* The longest string, in units (lengths are 32-bit and JavaScript caps them lower). */
#define STRING_MAX_LENGTH	VM_STRING_LENGTH_MAX

/* A concatenation at least this long (in units) is made in a buffer that appending can go on in. */
#define STRING_BUFFER_MIN	1024U

/* The generation from which a new buffer has twice the room (below it, only what its heap cell holds anyway). */
#define STRING_GROWTH_EXACT	8U

static int string_fits_latin1(const uint16_t *units, size_t length);
static void string_trace(struct vm_heap *heap, struct vm_cell *cell);
static struct vm_string *string_concat_flat(struct vm_heap *heap, const struct vm_string *left, const struct vm_string *right, size_t length, int is_wide);
static struct vm_string *string_concat_in_place(struct vm_heap *heap, const struct vm_string *left, const struct vm_string *right, size_t length);
static struct vm_string *string_concat_buffered(struct vm_heap *heap, const struct vm_string *left, const struct vm_string *right, size_t length, int is_wide, unsigned generation);
static struct vm_string_buffer *string_buffer_alloc(struct vm_heap *heap, size_t capacity, size_t unit_size);
static struct vm_string *string_copy_as_old(struct vm_heap *heap, const struct vm_string *string);
static void string_copy_units(void *destination, int destination_wide, const struct vm_string *source);
static const void *string_characters(const struct vm_string *string);
static PORTABLE_ALWAYS_INLINE struct vm_string *string_alloc(struct vm_heap *heap, size_t length, int wide, int old);
static PORTABLE_ALWAYS_INLINE struct vm_string *string_from_latin1(struct vm_heap *heap, const unsigned char *bytes, size_t length, int old);
static PORTABLE_ALWAYS_INLINE struct vm_string *string_from_units(struct vm_heap *heap, const uint16_t *units, size_t length, int old);

/*
 * The type of every string cell: a string owns nothing outside its cell,
 * and refers to no other cell but the buffer of a string with
 * VM_STRING_BUFFERED.
 */
const struct vm_cell_type vm_string_type = {
	"string",
	string_trace,
	NULL, VM_CELL_SIZED | VM_CELL_TEXT
};

/*
 * The type of the buffer cells that growing strings share: characters
 * only, referring to no other cell.
 */
static const struct vm_cell_type string_buffer_type = {
	"string buffer",
	NULL,
	NULL, VM_CELL_SIZED | VM_CELL_TEXT
};

/*
 * Makes a string of length Latin-1 bytes.
 */
struct vm_string *
vm_string_from_latin1(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length)
{
	/* A string like any other cell. */
	return string_from_latin1(heap, bytes, length, 0);
}

/* Makes a string of Latin-1 bytes among the old cells (one that becomes an atom). */
struct vm_string *
vm_string_from_latin1_old(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length)
{
	/* A string that is never young. */
	return string_from_latin1(heap, bytes, length, 1);
}

/*
 * Makes a string of length UTF-16 units, narrowed to Latin-1 when every
 * unit is below 256.
 */
struct vm_string *
vm_string_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	/* A string like any other cell. */
	return string_from_units(heap, units, length, 0);
}

/* Makes a string of UTF-16 units among the old cells (one that becomes an atom). */
struct vm_string *
vm_string_from_units_old(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	/* A string that is never young. */
	return string_from_units(heap, units, length, 1);
}

/* Makes a string of Latin-1 bytes, among the old cells when old is set. */
static PORTABLE_ALWAYS_INLINE struct vm_string *
string_from_latin1(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length,
	int old)
{
	struct vm_string *string;

	/* Allocates a narrow string and copies the bytes. */
	string = string_alloc(heap, length, 0, old);
	if (string == NULL)
		return NULL;
	if (length != 0)
		memcpy(vm_string_latin1_mutable(string), bytes, length);

	/* Succeeded: the string holds the bytes. */
	return string;
}

/* Makes a string of UTF-16 units (narrowed when they all fit a byte), among the old cells when old is set. */
static PORTABLE_ALWAYS_INLINE struct vm_string *
string_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length,
	int old)
{
	struct vm_string *string;
	unsigned char *narrow;
	size_t index;
	int fits;

	/* Allocates the narrow form when the units allow it. */
	fits = string_fits_latin1(units, length);
	string = string_alloc(heap, length, !fits, old);
	if (string == NULL)
		return NULL;

	/* Copies the units, narrowing each to a byte in the narrow form. */
	if (fits) {
		narrow = vm_string_latin1_mutable(string);
		for (index = 0; index < length; index++)
			narrow[index] = (unsigned char)units[index];
	} else {
		memcpy(vm_string_units_mutable(string), units, length * sizeof(*units));
	}

	/* Succeeded: the string holds the units. */
	return string;
}

/*
 * Makes a string from UTF-8 bytes (malformed sequences become U+FFFD).
 */
struct vm_string *
vm_string_from_utf8(
	struct vm_heap *heap,
	const char *bytes,
	size_t length)
{
	struct vm_string *string;
	struct wb_units units;
	int error;

	/* Decodes the bytes into UTF-16. */
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)bytes, length, &units);
	if (error != 0) {
		wb_units_release(&units);
		return NULL;
	}

	/* Makes the string from the units and frees them. */
	string = vm_string_from_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (string == NULL)
		return NULL;

	/* Succeeded: the string holds the decoded text. */
	return string;
}

/*
 * Makes the string of left followed by right.
 *
 * An empty side gives back the other string itself.  The result is an
 * ordinary string, except that a long one is made so that appending to it
 * again is cheap (VM_STRING_BUFFERED):
 *   - left is the last string made from its buffer and the buffer has room:
 *     the text is written into the buffer and only a small header is made;
 *   - left is that last string but the buffer is full: a new buffer is made
 *     (once for the buffer: it is then marked grown).  It has the room of
 *     its heap cell for the first few such buffers in a row and twice the
 *     length after that, so a string built by appending copies its
 *     characters a constant number of times in all;
 *   - left is some earlier string of its buffer (the text was appended to
 *     twice), or the buffer is grown already: an ordinary string of exactly
 *     the size needed;
 *   - left is an ordinary string and the result is at least
 *     STRING_BUFFER_MIN units: a buffer with the room of its heap cell, so
 *     a concatenation made once costs only the headers, and the next append
 *     is the one that makes room.
 */
struct vm_string *
vm_string_concat(
	struct vm_heap *heap,
	const struct vm_string *left,
	const struct vm_string *right)
{
	const struct vm_string_buffered *buffered;
	struct vm_string_buffer *buffer;
	struct vm_string *result;
	unsigned generation;
	size_t length;
	int is_wide;

	/* Refuses a result longer than a string may be. */
	length = (size_t)left->length + right->length;
	if (length > STRING_MAX_LENGTH)
		return NULL;

	/* An empty side leaves the other string as the result. */
	if (right->length == 0)
		return (struct vm_string *)(uintptr_t)left;
	if (left->length == 0)
		return (struct vm_string *)(uintptr_t)right;

	/* The result is wide when either side is. */
	is_wide = 0;
	if ((left->flags & VM_STRING_WIDE) != 0 || (right->flags & VM_STRING_WIDE) != 0)
		is_wide = 1;

	/* A string that was made from a buffer: appends in place or into a bigger buffer when it is the buffer's last. */
	if ((left->flags & VM_STRING_BUFFERED) != 0) {
		buffered = (const struct vm_string_buffered *)left;
		buffer = buffered->buffer;
		if (left->length != buffer->used || buffer->grown != 0U)
			return string_concat_flat(heap, left, right, length, is_wide);
		if (length <= buffer->capacity && (is_wide == 0 || (left->flags & VM_STRING_WIDE) != 0))
			return string_concat_in_place(heap, left, right, length);

		/* Makes the next buffer; only when it exists is this one marked grown (the mark is written after the allocations, which may collect). */
		generation = buffer->generation + 1U;
		if (generation > STRING_GROWTH_EXACT)
			generation = STRING_GROWTH_EXACT;
		result = string_concat_buffered(heap, left, right, length, is_wide, generation);
		if (result != NULL)
			buffer->grown = 1U;
		return result;
	}

	/* A long result starts a buffer (with the room its heap cell has anyway). */
	if (length >= STRING_BUFFER_MIN)
		return string_concat_buffered(heap, left, right, length, is_wide, 0U);

	/* A short result is an ordinary string. */
	return string_concat_flat(heap, left, right, length, is_wide);
}

/* Makes an ordinary string of left followed by right. */
static struct vm_string *
string_concat_flat(
	struct vm_heap *heap,
	const struct vm_string *left,
	const struct vm_string *right,
	size_t length,
	int is_wide)
{
	struct vm_string *string;
	unsigned char *characters;
	size_t unit_size;

	/* Allocates the string. */
	string = vm_string_alloc(heap, length, is_wide);
	if (string == NULL)
		return NULL;

	/* Copies each side, widening a narrow one when the result is wide. */
	unit_size = is_wide ? 2U : 1U;
	characters = (unsigned char *)(string + 1);
	string_copy_units(characters, is_wide, left);
	string_copy_units(characters + (size_t)left->length * unit_size, is_wide, right);

	/* Succeeded: the string holds both sides. */
	return string;
}

/*
 * Appends right to left, the last string made from its buffer, in the
 * buffer itself.  The header is allocated first, so that a failure leaves
 * the buffer as it was.
 */
static struct vm_string *
string_concat_in_place(
	struct vm_heap *heap,
	const struct vm_string *left,
	const struct vm_string *right,
	size_t length)
{
	const struct vm_string_buffered *buffered;
	struct vm_string_buffered *header;
	struct vm_string_buffer *buffer;
	unsigned char *characters;
	size_t unit_size;
	int is_wide;

	/* The header, which may collect: the buffer stays reachable through left, which the caller holds. */
	buffered = (const struct vm_string_buffered *)left;
	buffer = buffered->buffer;
	is_wide = (left->flags & VM_STRING_WIDE) != 0;
	header = vm_heap_alloc(heap, &vm_string_type, sizeof(*header));
	if (header == NULL)
		return NULL;

	/* Writes right after the used units (it may be left itself or a prefix of the buffer: those units do not move). */
	unit_size = is_wide ? 2U : 1U;
	characters = (unsigned char *)(buffer + 1);
	string_copy_units(characters + (size_t)buffer->used * unit_size, is_wide, right);
	buffer->used = (uint32_t)length;

	/* The header is the string of the longer prefix. */
	header->string.length = (uint32_t)length;
	header->string.flags = VM_STRING_BUFFERED | (is_wide ? VM_STRING_WIDE : 0U);
	header->buffer = buffer;

	/* Succeeded: the string holds both sides. */
	return &header->string;
}

/*
 * Makes the string of left followed by right in a new buffer whose
 * generation is given.  Its room is length units, or twice as many from
 * STRING_GROWTH_EXACT on (falling back to length when the heap cannot give
 * that much), and then as many units as its heap cell holds anyway.
 */
static struct vm_string *
string_concat_buffered(
	struct vm_heap *heap,
	const struct vm_string *left,
	const struct vm_string *right,
	size_t length,
	int is_wide,
	unsigned generation)
{
	struct vm_string_buffered *header;
	struct vm_string_buffer *buffer;
	struct vm_cell *guard;
	unsigned char *characters;
	size_t capacity;
	size_t unit_size;

	/* The capacity: twice the length from the last generation on (still a string's length), else the length. */
	unit_size = is_wide ? 2U : 1U;
	capacity = length;
	if (generation >= STRING_GROWTH_EXACT) {
		capacity = length * 2U;
		if (capacity > STRING_MAX_LENGTH)
			capacity = STRING_MAX_LENGTH;
	}

	/* The buffer, with all the room its heap cell has; when the larger one cannot be had, the exact one. */
	buffer = string_buffer_alloc(heap, capacity, unit_size);
	if (buffer == NULL && capacity > length) {
		capacity = length;
		buffer = string_buffer_alloc(heap, capacity, unit_size);
	}
	if (buffer == NULL)
		return NULL;
	capacity = (vm_heap_cell_size(sizeof(*buffer) + capacity * unit_size) - sizeof(*buffer)) / unit_size;
	if (capacity > STRING_MAX_LENGTH)
		capacity = STRING_MAX_LENGTH;

	/* Keeps the buffer while the header is allocated (that may collect, and the buffer is in no cell yet). */
	guard = &buffer->cell;
	if (vm_heap_add_root_fast(heap, &guard) != 0)
		return NULL;
	header = vm_heap_alloc(heap, &vm_string_type, sizeof(*header));
	vm_heap_remove_root_fast(heap, &guard);
	if (header == NULL)
		return NULL;

	/* Fills the buffer with both sides, widening a narrow one when the result is wide. */
	characters = (unsigned char *)(buffer + 1);
	string_copy_units(characters, is_wide, left);
	string_copy_units(characters + (size_t)left->length * unit_size, is_wide, right);
	buffer->capacity = (uint32_t)capacity;
	buffer->used = (uint32_t)length;
	buffer->generation = (uint16_t)generation;
	buffer->grown = 0U;

	/* The header is the string of the whole buffer. */
	header->string.length = (uint32_t)length;
	header->string.flags = VM_STRING_BUFFERED | (is_wide ? VM_STRING_WIDE : 0U);
	header->buffer = buffer;

	/* Succeeded: the string holds both sides. */
	return &header->string;
}

/* Allocates a buffer cell with room for capacity units. */
static struct vm_string_buffer *
string_buffer_alloc(
	struct vm_heap *heap,
	size_t capacity,
	size_t unit_size)
{
	return vm_heap_alloc(heap, &string_buffer_type, sizeof(struct vm_string_buffer) + capacity * unit_size);
}

/*
 * Copies a string's characters to destination in the form of destination
 * (wide units when destination_wide, else bytes); a narrow source is widened
 * for a wide destination.  A wide source never goes to a narrow destination.
 */
static void
string_copy_units(
	void *destination,
	int destination_wide,
	const struct vm_string *source)
{
	const unsigned char *narrow;
	uint16_t *wide;
	size_t index;

	/* Wide to wide, and narrow to narrow, are plain copies. */
	if ((source->flags & VM_STRING_WIDE) != 0) {
		assert(destination_wide);
		memcpy(destination, string_characters(source), (size_t)source->length * sizeof(uint16_t));
		return;
	}
	if (!destination_wide) {
		memcpy(destination, string_characters(source), source->length);
		return;
	}

	/* Narrow to wide widens each byte. */
	narrow = string_characters(source);
	wide = destination;
	for (index = 0; index < source->length; index++)
		wide[index] = narrow[index];
}

/*
 * Copies a string into an ordinary one among the old cells, in its form, with
 * its hash when that is known (allocating may collect; the caller keeps the
 * source).  Returns NULL without memory.
 */
static struct vm_string *
string_copy_as_old(
	struct vm_heap *heap,
	const struct vm_string *string)
{
	struct vm_string *copy;
	int wide;

	/* The copy, in the source's form. */
	wide = (string->flags & VM_STRING_WIDE) != 0;
	copy = string_alloc(heap, string->length, wide, 1);
	if (copy == NULL)
		return NULL;
	string_copy_units(copy + 1, wide, string);

	/* The hash goes along when it is known. */
	if ((string->flags & VM_STRING_HASHED) != 0) {
		copy->hash = string->hash;
		copy->flags |= VM_STRING_HASHED;
	}

	/* Succeeded: the copy has the source's characters. */
	return copy;
}

/* Finds where a string's characters are: after its header, or in its buffer. */
static const void *
string_characters(
	const struct vm_string *string)
{
	const struct vm_string_buffered *buffered;

	/* A string with a buffer has its characters at the start of it. */
	if ((string->flags & VM_STRING_BUFFERED) != 0) {
		buffered = (const struct vm_string_buffered *)string;
		return buffered->buffer + 1;
	}

	/* Any other string has them after its header. */
	return string + 1;
}

/* Marks the buffer of a string that has one. */
static void
string_trace(
	struct vm_heap *heap,
	struct vm_cell *cell)
{
	struct vm_string_buffered *buffered;

	/* An ordinary string refers to nothing. */
	buffered = (struct vm_string_buffered *)cell;
	if ((buffered->string.flags & VM_STRING_BUFFERED) == 0)
		return;

	/* Keeps the characters. */
	VM_HEAP_VISIT_FIELD(heap, buffered->buffer);
}

/*
 * Finds the Latin-1 bytes of a narrow string.
 */
const unsigned char *
vm_string_latin1(
	const struct vm_string *string)
{
	assert((string->flags & VM_STRING_WIDE) == 0);

	/* The bytes follow the header, or are in the buffer. */
	return string_characters(string);
}

/*
 * Finds the UTF-16 units of a wide string.
 */
const uint16_t *
vm_string_units(
	const struct vm_string *string)
{
	assert((string->flags & VM_STRING_WIDE) != 0);

	/* The units follow the header, or are in the buffer. */
	return string_characters(string);
}

/*
 * Reads the unit at index, whatever the string's form.
 */
uint16_t
vm_string_at(
	const struct vm_string *string,
	size_t index)
{
	assert(index < string->length);

	/* A wide string stores the unit. */
	if ((string->flags & VM_STRING_WIDE) != 0)
		return ((const uint16_t *)string_characters(string))[index];

	/* A narrow string stores its low byte. */
	return ((const unsigned char *)string_characters(string))[index];
}

/*
 * Reports the string's hash, computing it the first time.
 *
 * A narrow and a wide string with the same characters hash alike.
 */
uint32_t
vm_string_hash(
	struct vm_string *string)
{
	/* A hash computed before is kept in the string. */
	if ((string->flags & VM_STRING_HASHED) != 0)
		return string->hash;

	/* Hashes the characters in their form. */
	if ((string->flags & VM_STRING_WIDE) != 0) {
		string->hash = wb_hash_units(vm_string_units(string), string->length);
	} else {
		string->hash = wb_hash_bytes(vm_string_latin1(string), string->length);
	}

	/* The flag says the hash field is filled; the characters never change, so it stays right. */
	string->flags |= VM_STRING_HASHED;

	/* Reports the hash. */
	return string->hash;
}

/*
 * Tells whether two strings have the same characters.
 */
int
vm_string_equal(
	const struct vm_string *left,
	const struct vm_string *right)
{
	int differs;

	/* The same cell, and two atoms that are not the same cell, answer at once. */
	if (left == right)
		return 1;
	if ((left->flags & VM_STRING_ATOM) != 0 && (right->flags & VM_STRING_ATOM) != 0)
		return 0;

	/* Different lengths or forms cannot hold the same characters (the makers narrow). */
	if (left->length != right->length)
		return 0;
	if ((left->flags & VM_STRING_WIDE) != (right->flags & VM_STRING_WIDE))
		return 0;

	/* Compares the characters. */
	if ((left->flags & VM_STRING_WIDE) != 0) {
		differs = memcmp(vm_string_units(left), vm_string_units(right), left->length * sizeof(uint16_t));
	} else {
		differs = memcmp(vm_string_latin1(left), vm_string_latin1(right), left->length);
	}

	/* A difference anywhere means the strings differ. */
	if (differs != 0)
		return 0;

	/* The characters are the same. */
	return 1;
}

/*
 * Tells whether a string holds exactly the given ASCII text.
 */
int
vm_string_equal_ascii(
	const struct vm_string *string,
	const char *ascii)
{
	uint16_t unit;
	size_t length;
	size_t index;

	/* The lengths must agree. */
	length = strlen(ascii);
	if (length != string->length)
		return 0;

	/* Compares unit by unit. */
	for (index = 0; index < length; index++) {
		/* One differing unit settles it. */
		unit = vm_string_at(string, index);
		if (unit != (unsigned char)ascii[index])
			return 0;
	}

	/* Every unit matched. */
	return 1;
}

/*
 * Tells whether a string holds exactly length UTF-16 units.
 */
int
vm_string_equal_units(
	const struct vm_string *string,
	const uint16_t *units,
	size_t length)
{
	uint16_t unit;
	size_t index;

	/* The lengths must agree. */
	if (length != string->length)
		return 0;

	/* Compares unit by unit. */
	for (index = 0; index < length; index++) {
		/* One differing unit settles it. */
		unit = vm_string_at(string, index);
		if (unit != units[index])
			return 0;
	}

	/* Every unit matched. */
	return 1;
}

/*
 * Compares two strings by their UTF-16 units, as JavaScript's < does.
 *
 * Returns a negative number, zero or a positive number.
 */
int
vm_string_compare(
	const struct vm_string *left,
	const struct vm_string *right)
{
	uint16_t left_unit;
	uint16_t right_unit;
	size_t length;
	size_t index;

	/* Compares the units the two share. */
	length = left->length;
	if (right->length < length)
		length = right->length;
	for (index = 0; index < length; index++) {
		left_unit = vm_string_at(left, index);
		right_unit = vm_string_at(right, index);

		/* The first difference decides. */
		if (left_unit != right_unit)
			return (int)left_unit - (int)right_unit;
	}

	/* A prefix sorts first. */
	if (left->length < right->length)
		return -1;
	if (left->length > right->length)
		return 1;

	/* The strings are equal. */
	return 0;
}

/*
 * Appends the string to a byte buffer as UTF-8 (lone surrogates become
 * U+FFFD).
 */
int
vm_string_to_utf8(
	const struct vm_string *string,
	struct wb_buffer *buffer)
{
	const unsigned char *narrow;
	size_t index;
	size_t run;
	int error;

	/* A wide string is encoded from its UTF-16. */
	if ((string->flags & VM_STRING_WIDE) != 0) {
		error = wb_units_to_utf8(vm_string_units(string), string->length, buffer);
		if (error != 0)
			return error;

		/* Succeeded: the text is at the end of the buffer. */
		return 0;
	}

	/* A narrow string: each run of ASCII is copied at once, and each other character is encoded. */
	narrow = vm_string_latin1(string);
	run = 0;
	for (index = 0; index < string->length; index++) {
		if (narrow[index] < 0x80U)
			continue;
		error = index > run ? wb_buffer_append(buffer, narrow + run, index - run) : 0;
		if (error == 0)
			error = wb_buffer_append_utf8(buffer, narrow[index]);
		if (error != 0)
			return error;
		run = index + 1U;
	}
	error = string->length > run ? wb_buffer_append(buffer, narrow + run, string->length - run) : 0;
	if (error != 0)
		return error;

	/* Succeeded: the text is at the end of the buffer. */
	return 0;
}

/*
 * Appends the string's characters to a list of UTF-16 units.
 */
int
vm_string_append_units(
	const struct vm_string *string,
	struct wb_units *units)
{
	const unsigned char *narrow;
	size_t index;
	int error;

	/* A wide string's units as they are. */
	if ((string->flags & VM_STRING_WIDE) != 0) {
		error = wb_units_append(units, vm_string_units(string), string->length);
		if (error != 0)
			return error;
		return 0;
	}

	/* A narrow string's bytes, each a unit, in room made once. */
	narrow = vm_string_latin1(string);
	error = wb_units_reserve(units, string->length);
	if (error != 0)
		return error;
	for (index = 0; index < string->length; index++)
		units->data[units->length + index] = narrow[index];
	units->length += string->length;

	/* Succeeded: the characters are at the end of the list. */
	return 0;
}

/*
 * Allocates a string of length units in the narrow or the wide form; the
 * characters are left zero for the caller to fill.
 */
struct vm_string *
vm_string_alloc(
	struct vm_heap *heap,
	size_t length,
	int wide)
{
	/* A string like any other cell. */
	return string_alloc(heap, length, wide, 0);
}

/*
 * Allocates a string as vm_string_alloc does, among the old cells: one that
 * becomes an atom, which is never moved.
 */
struct vm_string *
vm_string_alloc_old(
	struct vm_heap *heap,
	size_t length,
	int wide)
{
	/* A string that is never young. */
	return string_alloc(heap, length, wide, 1);
}

/*
 * Copies a string into a new ordinary string among the old cells (to be
 * made an atom), with its characters in the same form and its hash.
 */
struct vm_string *
vm_string_copy_old(
	struct vm_heap *heap,
	struct vm_string *string)
{
	struct vm_string *copy;

	/* The hash an atom has, which the copy takes with the characters. */
	(void)vm_string_hash(string);
	copy = string_copy_as_old(heap, string);
	if (copy == NULL)
		return NULL;

	/* Succeeded: the copy has the source's characters. */
	return copy;
}

/*
 * Reports a string with the same characters that is not young: the string
 * itself when it is old already, and a copy among the old cells otherwise.
 * It is for a C structure that keeps the string by its address for long: a
 * young cell such a structure holds stays where it is, and the pool has a
 * cell less.  Without memory for the copy it is the string itself, which is
 * as correct.  The caller keeps the string (the copy may collect).
 */
struct vm_string *
vm_string_tenure(
	struct vm_heap *heap,
	struct vm_string *string)
{
	struct vm_string *copy;

	/* An old string, and every string while there are no young cells, serves as it is. */
	if (!vm_heap_is_young(heap, string))
		return string;

	/* The copy, without which the string itself has to do. */
	copy = string_copy_as_old(heap, string);
	if (copy == NULL)
		return string;

	/* The copy has the string's characters. */
	return copy;
}

/*
 * Reports a string with the characters of a string's value that is never
 * moved, for C code that keeps it by its address: the string itself when it
 * is an atom or was made to stay, and a copy of it otherwise.  Returns NULL
 * without memory for the copy.
 */
struct vm_string *
vm_string_fix(
	struct vm_heap *heap,
	vm_value string)
{
	struct vm_string *source;
	struct vm_string *copy;

	/* A string that stays already. */
	source = (struct vm_string *)(void *)vm_value_as_cell(string);
	if ((source->flags & (VM_STRING_ATOM | VM_STRING_FIXED)) != 0)
		return source;

	/* The copy has its characters after its header, whatever the source has. */
	copy = string_copy_as_old(heap, source);
	if (copy == NULL)
		return NULL;

	/* From here on no collection moves it. */
	copy->flags |= VM_STRING_FIXED;

	/* Succeeded: the copy stays where it is. */
	return copy;
}

/*
 * Makes a string of length Latin-1 bytes that is never moved.
 */
struct vm_string *
vm_string_fixed_latin1(
	struct vm_heap *heap,
	const unsigned char *bytes,
	size_t length)
{
	struct vm_string *string;

	/* A string that is never young. */
	string = vm_string_from_latin1_old(heap, bytes, length);
	if (string == NULL)
		return NULL;

	/* From here on no collection moves it. */
	string->flags |= VM_STRING_FIXED;

	/* Succeeded: the string stays where it is. */
	return string;
}

/*
 * Makes a string of length UTF-16 units that is never moved, narrowed as
 * vm_string_from_units does.
 */
struct vm_string *
vm_string_fixed_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *string;

	/* A string that is never young. */
	string = vm_string_from_units_old(heap, units, length);
	if (string == NULL)
		return NULL;

	/* From here on no collection moves it. */
	string->flags |= VM_STRING_FIXED;

	/* Succeeded: the string stays where it is. */
	return string;
}

/*
 * Makes a string of UTF-8 bytes (malformed sequences become U+FFFD) that is
 * never moved.
 */
struct vm_string *
vm_string_fixed_utf8(
	struct vm_heap *heap,
	const char *bytes,
	size_t length)
{
	struct vm_string *string;
	struct wb_units units;
	int error;

	/* Decodes the bytes into UTF-16. */
	wb_units_init(&units);
	error = wb_utf8_to_units((const unsigned char *)bytes, length, &units);
	if (error != 0) {
		wb_units_release(&units);
		return NULL;
	}

	/* Makes the string from the units and frees them. */
	string = vm_string_fixed_units(heap, units.data, units.length);
	wb_units_release(&units);
	if (string == NULL)
		return NULL;

	/* Succeeded: the string stays where it is. */
	return string;
}

/* Allocates a string's cell, among the old cells when old is set; the characters are left zero (inlined: the common allocation pays no extra call). */
static PORTABLE_ALWAYS_INLINE struct vm_string *
string_alloc(
	struct vm_heap *heap,
	size_t length,
	int wide,
	int old)
{
	struct vm_string *string;
	size_t unit_size;
	size_t size;

	/* Refuses a string longer than a string may be. */
	if (length > STRING_MAX_LENGTH)
		return NULL;

	/* Allocates the header and the characters in one cell. */
	unit_size = 1;
	if (wide)
		unit_size = 2;
	size = sizeof(*string) + length * unit_size;
	if (old) {
		heap_strings_check(heap);
		string = vm_heap_alloc_old(heap, &vm_string_type, size);
	} else {
		string = vm_heap_alloc(heap, &vm_string_type, size);
	}
	if (string == NULL)
		return NULL;

	/* Records the length and the form. */
	string->length = (uint32_t)length;
	if (wide)
		string->flags = VM_STRING_WIDE;

	/* Succeeded: the caller fills the characters. */
	return string;
}

/*
 * Finds the bytes of a narrow string that is still being filled (an
 * ordinary string made by vm_string_alloc, never one with a buffer).
 */
unsigned char *
vm_string_latin1_mutable(
	struct vm_string *string)
{
	assert((string->flags & VM_STRING_BUFFERED) == 0);

	/* The bytes follow the header. */
	return (unsigned char *)(string + 1);
}

/*
 * Finds the units of a wide string that is still being filled (an
 * ordinary string made by vm_string_alloc, never one with a buffer).
 */
uint16_t *
vm_string_units_mutable(
	struct vm_string *string)
{
	assert((string->flags & VM_STRING_BUFFERED) == 0);

	/* The units follow the header. */
	return (uint16_t *)(void *)(string + 1);
}

/* Tells whether every unit is below 256, so the string can be narrow. */
static int
string_fits_latin1(
	const uint16_t *units,
	size_t length)
{
	size_t index;

	/* Looks for a unit that needs more than a byte. */
	for (index = 0; index < length; index++) {
		/* One wide unit makes the whole string wide. */
		if (units[index] > 0xffU)
			return 0;
	}

	/* Every unit fits a byte. */
	return 1;
}
