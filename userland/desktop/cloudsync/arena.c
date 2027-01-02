/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Records and texts kept packed in pieces of one mebibyte (arena.h).
 *
 * A record's number counts the records from 1.  A text's number holds the piece
 * in its high bits and the place in the piece, in units of eight bytes, in its
 * low bits.  Records and texts have pieces of their own.  Given-back places are
 * kept in lists whose links lie in the places themselves: one list of records,
 * and one of texts for every size a text is rounded to.
 */

#include "userland/desktop/cloudsync/arena.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifdef CL_ARENA_POISON
#include <sanitizer/asan_interface.h>
#define ARENA_HIDE(start, size)		ASAN_POISON_MEMORY_REGION((start), (size))
#define ARENA_SHOW(start, size)		ASAN_UNPOISON_MEMORY_REGION((start), (size))
#define ARENA_CHECK_GIVEN(byte)		arena_check_given(byte)
#else
#define ARENA_HIDE(start, size)		((void)(start), (void)(size))
#define ARENA_SHOW(start, size)		((void)(start), (void)(size))
#define ARENA_CHECK_GIVEN(byte)		((void)(byte))
#endif

#ifdef CL_ARENA_TEST_HOOKS
extern int cl_arena_test_piece(void);
#endif

/* The bytes of one unit of a text, and the bits of a text number for the unit. */
#define ARENA_UNIT		8U
#define ARENA_UNIT_BITS		17U

/* The units of one piece, and the most pieces of texts a number can name. */
#define ARENA_UNITS		(CL_ARENA_PIECE / ARENA_UNIT)
#define ARENA_TEXT_PIECES	(1U << (32U - ARENA_UNIT_BITS))

/*
 * A text of up to this many units keeps its own size; a longer one is rounded
 * up to a power of two, of which the largest is one whole piece.
 */
#define ARENA_EXACT		64U
#define ARENA_CLASSES		(ARENA_EXACT + ARENA_UNIT_BITS - 6U)

/*
 * The first record or text of a list of given-back places, and the number of
 * the first unit of a new text, which is neither NULL nor "".
 */
#define ARENA_NONE		0U
#define ARENA_FIRST_TEXT	2U

/*
 * One place for records and texts: its pieces, which never move, and the lists
 * of given-back places.  It lives as long as the tree that made it.
 */
struct cl_arena {
	size_t record;			/* bytes of one record, a multiple of eight */
	size_t per;			/* records in one piece */

	unsigned char **records;	/* the pieces of records */
	size_t record_count;
	size_t record_room;
	uint32_t last;			/* the largest number ever taken */
	uint32_t free_record;		/* the given-back record to use next */

	unsigned char **texts;		/* the pieces of texts */
	size_t text_count;
	size_t text_room;
	uint32_t next_unit;		/* the first unused unit of the last piece of texts */
	uint32_t free_text[ARENA_CLASSES];	/* the given-back texts of each size */
};

static int arena_piece(unsigned char ***pieces, size_t *count, size_t *room);
static unsigned char *arena_record(const struct cl_arena *arena, uint32_t number);
static unsigned char *arena_bytes(const struct cl_arena *arena, uint32_t number);
static uint32_t arena_class(uint32_t units, uint32_t *rounded);
static void arena_drop_pieces(unsigned char **pieces, size_t count);
#ifdef CL_ARENA_POISON
static void arena_check_given(const void *byte);
#endif

/*
 * Makes an empty place for records of the given size, with its first piece of
 * texts.
 */
int
cl_arena_new(
	size_t record,
	struct cl_arena **arena)
{
	struct cl_arena *created;
	int error;

	/* Refuses a size of record this place cannot keep. */
	if (arena == NULL)
		return EINVAL;
	*arena = NULL;
	if (record < 16U || record > 4096U)
		return EINVAL;

	/* Makes the empty place, with records rounded up to whole units. */
	created = calloc(1U, sizeof(*created));
	if (created == NULL)
		return ENOMEM;
	created->record = (record + ARENA_UNIT - 1U) & ~(size_t)(ARENA_UNIT - 1U);
	created->per = CL_ARENA_PIECE / created->record;

	/* Takes the piece that holds the empty text, so that number 1 reads as "". */
	error = arena_piece(&created->texts, &created->text_count, &created->text_room);
	if (error != 0) {
		free(created->texts);
		free(created);
		return error;
	}
	created->next_unit = ARENA_FIRST_TEXT;

	/* Succeeded: the caller owns the place. */
	*arena = created;
	return 0;
}

/*
 * Takes a record of zeroes and reports its number.
 */
int
cl_arena_take(
	struct cl_arena *arena,
	uint32_t *number)
{
	unsigned char *bytes;
	uint32_t taken;
	int error;

	/* Uses a given-back record again first: its link is the next one. */
	if (arena->free_record != ARENA_NONE) {
		taken = arena->free_record;
		bytes = arena_record(arena, taken);
		memcpy(&arena->free_record, bytes, sizeof(arena->free_record));
		ARENA_SHOW(bytes, arena->record);
		memset(bytes, 0, arena->record);
		*number = taken;
		return 0;
	}

	/* Refuses to go past the last number a link can hold. */
	if (arena->last == UINT32_MAX)
		return ENOMEM;

	/* Takes another piece when the last one is full; its bytes are zero. */
	if ((size_t)arena->last == arena->record_count * arena->per) {
		error = arena_piece(&arena->records, &arena->record_count, &arena->record_room);
		if (error != 0)
			return error;
	}

	/* Succeeded: the next number. */
	arena->last++;
	*number = arena->last;
	return 0;
}

/*
 * Gives a record back, to be used again by a later take.
 */
void
cl_arena_give(
	struct cl_arena *arena,
	uint32_t number)
{
	unsigned char *bytes;

	/* Number 0 names nothing. */
	if (number == ARENA_NONE)
		return;

	/* Stops a test build that gives a record back twice; one of 16 bytes has nothing hidden to tell by. */
	bytes = arena_record(arena, number);
	if (arena->record > 16U)
		ARENA_CHECK_GIVEN(bytes + 16);

	/* Clears the record and puts it at the head of the list of free ones. */
	memset(bytes, 0, arena->record);
	memcpy(bytes, &arena->free_record, sizeof(arena->free_record));
	arena->free_record = number;

	/* Only its first sixteen bytes may be read until it is taken again. */
	ARENA_HIDE(bytes + 16, arena->record - 16U);
}

/*
 * Reports where a record is.
 */
void *
cl_arena_at(
	const struct cl_arena *arena,
	uint32_t number)
{
	unsigned char *bytes;

	/* Number 0 and numbers never taken have no record. */
	if (number == ARENA_NONE || number > arena->last)
		return NULL;

	/* Succeeded: the record stays where it is until the place is freed. */
	bytes = arena_record(arena, number);
	return bytes;
}

/*
 * Reports the largest number a record has ever had.
 */
uint32_t
cl_arena_last(
	const struct cl_arena *arena)
{
	/* The numbers run from 1 to this one. */
	return arena->last;
}

/*
 * Keeps a copy of a text and reports its number.
 */
int
cl_arena_text(
	struct cl_arena *arena,
	const char *text,
	uint32_t *number)
{
	unsigned char *bytes;
	size_t length;
	size_t shown;
	uint32_t units;
	uint32_t rounded;
	uint32_t list;
	uint32_t taken;
	int error;

	/* NULL and the empty text have numbers of their own and take no place. */
	if (text == NULL) {
		*number = 0U;
		return 0;
	}
	if (text[0] == '\0') {
		*number = 1U;
		return 0;
	}

	/* Refuses a text that with its end does not fit in one piece. */
	length = strlen(text);
	if (length >= CL_ARENA_PIECE)
		return EMSGSIZE;

	/* Finds the size this text is kept in. */
	units = (uint32_t)((length + 1U + ARENA_UNIT - 1U) / ARENA_UNIT);
	list = arena_class(units, &rounded);

	/* Uses a given-back place of the same size, or the end of the last piece. */
	if (arena->free_text[list] != ARENA_NONE) {
		taken = arena->free_text[list];
		bytes = arena_bytes(arena, taken);
		memcpy(&arena->free_text[list], bytes, sizeof(arena->free_text[list]));
	} else {
		/* Leaves the rest of a piece too small for it and takes a new one. */
		if (rounded > ARENA_UNITS - arena->next_unit) {
			if (arena->text_count == ARENA_TEXT_PIECES)
				return ENOMEM;
			error = arena_piece(&arena->texts, &arena->text_count, &arena->text_room);
			if (error != 0)
				return error;
			arena->next_unit = 0U;
		}
		taken = ((uint32_t)(arena->text_count - 1U) << ARENA_UNIT_BITS) | arena->next_unit;
		arena->next_unit += rounded;
		bytes = arena_bytes(arena, taken);
	}

	/*
	 * Writes the text with its end.  At least one whole unit is shown, so that
	 * the byte a drop looks at is hidden only while the place is given back.
	 */
	shown = length + 1U;
	if (shown < ARENA_UNIT)
		shown = ARENA_UNIT;
	ARENA_SHOW(bytes, shown);
	memcpy(bytes, text, length + 1U);

	/* Succeeded: the text stays where it is until it is dropped. */
	*number = taken;
	return 0;
}

/*
 * Reports where a text is.
 */
const char *
cl_arena_read(
	const struct cl_arena *arena,
	uint32_t number)
{
	unsigned char *bytes;

	/* Number 0 is NULL; number 1 reads as "" from the first piece's zeroes. */
	if (number == ARENA_NONE)
		return NULL;

	/* Succeeded: the text. */
	bytes = arena_bytes(arena, number);
	return (const char *)bytes;
}

/*
 * Gives a text back, to be used again by a later text of the same size.
 */
void
cl_arena_drop(
	struct cl_arena *arena,
	uint32_t number)
{
	unsigned char *bytes;
	size_t length;
	uint32_t units;
	uint32_t rounded;
	uint32_t list;

	/* NULL and "" take no place. */
	if (number < ARENA_FIRST_TEXT)
		return;

	/* Stops a test build that drops a text twice, before its link is read as a text. */
	bytes = arena_bytes(arena, number);
	ARENA_CHECK_GIVEN(bytes + 4);

	/* Finds from its length the size it was kept in. */
	length = strlen((const char *)bytes);
	units = (uint32_t)((length + 1U + ARENA_UNIT - 1U) / ARENA_UNIT);
	list = arena_class(units, &rounded);

	/* Puts it at the head of the list of free places of that size. */
	memcpy(bytes, &arena->free_text[list], sizeof(arena->free_text[list]));
	arena->free_text[list] = number;

	/* Only its link may be read until it is used again. */
	ARENA_HIDE(bytes + 4, (size_t)rounded * ARENA_UNIT - 4U);
}

/*
 * Gives every piece back to the system and frees the place.
 */
void
cl_arena_free(
	struct cl_arena *arena)
{
	/* Allows freeing nothing. */
	if (arena == NULL)
		return;

	/* Returns the pieces of both kinds, then the tables and the place. */
	arena_drop_pieces(arena->records, arena->record_count);
	arena_drop_pieces(arena->texts, arena->text_count);
	free(arena->records);
	free(arena->texts);
	free(arena);
}

/* Appends one new piece of zeroes to a table of pieces. */
static int
arena_piece(
	unsigned char ***pieces,
	size_t *count,
	size_t *room)
{
	unsigned char **grown;
	void *piece;
	size_t wanted;
#ifdef CL_ARENA_TEST_HOOKS
	int refused;
#endif

	/* Makes room in the table first, so that nothing can fail once the piece is taken. */
	if (*count == *room) {
		if (*room == 0U)
			wanted = 8U;
		else
			wanted = *room * 2U;
		grown = realloc(*pieces, wanted * sizeof(*grown));
		if (grown == NULL)
			return ENOMEM;
		*pieces = grown;
		*room = wanted;
	}

#ifdef CL_ARENA_TEST_HOOKS
	/* Lets a test refuse the piece. */
	refused = cl_arena_test_piece();
	if (refused != 0)
		return ENOMEM;
#endif

	/* Maps the piece; it comes filled with zeroes. */
	piece = mmap(NULL, CL_ARENA_PIECE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (piece == MAP_FAILED)
		return ENOMEM;
	(*pieces)[*count] = piece;
	(*count)++;

	/* Succeeded: the piece is the last one of the table. */
	return 0;
}

/* Finds the bytes of a record that has been taken. */
static unsigned char *
arena_record(
	const struct cl_arena *arena,
	uint32_t number)
{
	size_t index;

	/* Numbers count from 1 through the pieces in order. */
	index = (size_t)number - 1U;

	/* The place of the record within its piece. */
	return arena->records[index / arena->per] + (index % arena->per) * arena->record;
}

/* Finds the bytes of a text number. */
static unsigned char *
arena_bytes(
	const struct cl_arena *arena,
	uint32_t number)
{
	/* The piece is in the high bits and the unit in the low bits. */
	return arena->texts[number >> ARENA_UNIT_BITS] + (size_t)(number & (ARENA_UNITS - 1U)) * ARENA_UNIT;
}

/* Finds the list of a size of text and the units such a place is. */
static uint32_t
arena_class(
	uint32_t units,
	uint32_t *rounded)
{
	uint32_t power;
	uint32_t list;

	/* A short text has a list and a size of its own. */
	if (units <= ARENA_EXACT) {
		*rounded = units;
		return units - 1U;
	}

	/* A longer one is rounded up to the next power of two. */
	power = ARENA_EXACT * 2U;
	list = ARENA_EXACT;
	while (power < units) {
		power *= 2U;
		list++;
	}
	*rounded = power;

	/* The lists of the powers follow those of the short texts. */
	return list;
}

/* Returns every piece of a table to the system. */
static void
arena_drop_pieces(
	unsigned char **pieces,
	size_t count)
{
	size_t i;

	/* Unmaps each piece, unpoisoned so that a later mapping there is not refused. */
	for (i = 0U; i < count; i++) {
		ARENA_SHOW(pieces[i], CL_ARENA_PIECE);
		(void)munmap(pieces[i], CL_ARENA_PIECE);
	}
}

#ifdef CL_ARENA_POISON
/* Stops the program when a byte that only a given-back place hides is hidden. */
static void
arena_check_given(
	const void *byte)
{
	int hidden;

	/* Asks the sanitizer whether the place has already been given back. */
	hidden = __asan_address_is_poisoned(byte);
	if (hidden != 0)
		abort();
}
#endif
