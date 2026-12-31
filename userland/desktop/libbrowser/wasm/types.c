/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The process's numbers of function types.
 *
 * Two types with the same parameters and results have one number, whatever
 * module or thread asks; two that differ never share one.  A number lasts as
 * long as the process, so a function of one module can be told from one of
 * another through a table, and a module can be handed to another thread.
 * The numbers begin at 1: 0 stands for none.
 *
 * The types are in a hash table of chains, which only this file reaches, under
 * one mutex.  Nothing is ever taken out, and at most WASM_MAX_TYPES are kept.
 * A second table, of chunks by number, gives the type of a number to any
 * thread without the mutex.
 */

#include "wasm/store.h"
#include "base/base.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The chains the table begins with. */
#define TYPES_BUCKETS_FIRST	256U

/* The types of one chunk of the table by number, and the chunks the most numbers take. */
#define TYPES_CHUNK		1024U
#define TYPES_CHUNKS		(WASM_MAX_TYPES / TYPES_CHUNK + 1U)

/* One type: its parameters' and results' bytes, and its number. */
struct type_entry {
	struct type_entry *next;
	uint32_t hash;
	uint32_t parameters;
	uint32_t results;
	uint32_t number;
	uint8_t types[];
};

static uint32_t type_hash(const uint8_t *types, uint32_t parameters, uint32_t results);
static struct type_entry *type_find(const uint8_t *types, uint32_t parameters, uint32_t results, uint32_t hash);
static int type_add(const uint8_t *types, uint32_t parameters, uint32_t results, uint32_t hash, struct type_entry **added);
static int types_grow(void);

/* The table: its chains, how many there are, and how many types are in it; all under the mutex. */
static struct wb_static_mutex types_lock = WB_STATIC_MUTEX_INIT;
static struct type_entry **types_buckets;
static size_t types_bucket_count;
static uint32_t types_count;

/*
 * The type of each number, in chunks made as the numbers reach them.  A chunk
 * and its entry are written under the mutex before the number is given, and a
 * chunk never moves, so whoever has a number reads it without a lock: the
 * chunk's address is stored with release and loaded with acquire.
 */
static struct wasm_function_type *types_chunks[TYPES_CHUNKS];

/*
 * Reports the number of a function type: its parameters, then its results, in
 * types (NULL where there are none).  Any thread may ask.
 *
 * Returns 0 with the number, EINVAL (more parameters or results than a module
 * may have), ENOMEM (no memory, or WASM_MAX_TYPES types already) or what
 * taking the mutex reported (ENOTSUP without the program's threads); number is
 * 0 on a failure.
 */
int
wasm_type_number(
	const uint8_t *types,
	uint32_t parameters,
	uint32_t results,
	uint32_t *number)
{
	struct type_entry *entry;
	uint32_t hash;
	int error;

	/* No number until there is one. */
	*number = 0U;

	/* A module has no longer list. */
	if (parameters > WASM_MAX_PARAMETERS || results > WASM_MAX_RESULTS)
		return EINVAL;
	hash = type_hash(types, parameters, results);

	/* The table is one for all threads. */
	error = wb_static_mutex_lock(&types_lock);
	if (error != 0)
		return error;

	/* The type's number, or a new one. */
	error = 0;
	entry = type_find(types, parameters, results, hash);
	if (entry == NULL)
		error = type_add(types, parameters, results, hash, &entry);
	if (error == 0)
		*number = entry->number;
	wb_static_mutex_unlock(&types_lock);

	/* Succeeded, or what stopped the addition. */
	return error;
}

/*
 * Reports the type of a number that wasm_type_number gave.  Any thread may
 * ask, without a lock.
 *
 * Returns 0 with the type, or EINVAL for a number no type has.
 */
int
wasm_type_of(
	uint32_t number,
	struct wasm_function_type *type)
{
	const struct wasm_function_type *chunk;

	/* The numbers begin at 1 and end with the most types there can be. */
	if (number == 0U || number > WASM_MAX_TYPES)
		return EINVAL;

	/* The chunk of the number, which is there once the number was given. */
	chunk = portable_atomic_load(&types_chunks[number / TYPES_CHUNK], PORTABLE_ACQUIRE);
	if (chunk == NULL)
		return EINVAL;

	/* An entry without bytes is of no number given. */
	if (chunk[number % TYPES_CHUNK].types == NULL)
		return EINVAL;

	/* Succeeded: the type of the number. */
	*type = chunk[number % TYPES_CHUNK];
	return 0;
}

/* Mixes the bytes of a type and the two counts into a hash. */
static uint32_t
type_hash(
	const uint8_t *types,
	uint32_t parameters,
	uint32_t results)
{
	uint32_t hash;
	size_t length;

	/* The bytes, then the counts, which tell () -> (i32) from (i32) -> (). */
	length = (size_t)parameters + (size_t)results;
	hash = wb_hash_bytes(types, length);
	hash = hash * 31U + parameters;
	hash = hash * 31U + results;
	return hash;
}

/* Finds a type in its chain; NULL when it has no number yet.  The mutex is held. */
static struct type_entry *
type_find(
	const uint8_t *types,
	uint32_t parameters,
	uint32_t results,
	uint32_t hash)
{
	struct type_entry *entry;
	size_t length;
	int differs;

	/* No table yet. */
	if (types_bucket_count == 0U)
		return NULL;

	/* The chain of the hash. */
	length = (size_t)parameters + (size_t)results;
	for (entry = types_buckets[hash % types_bucket_count]; entry != NULL; entry = entry->next) {
		if (entry->hash != hash || entry->parameters != parameters || entry->results != results)
			continue;
		if (length == 0U)
			return entry;
		differs = memcmp(entry->types, types, length);
		if (differs == 0)
			return entry;
	}

	/* It is new. */
	return NULL;
}

/* Gives a new type its number; 0 or ENOMEM, which leaves the table as it was.  The mutex is held. */
static int
type_add(
	const uint8_t *types,
	uint32_t parameters,
	uint32_t results,
	uint32_t hash,
	struct type_entry **added)
{
	struct wasm_function_type *chunk;
	struct type_entry *entry;
	size_t length;
	size_t bucket;
	size_t place;
	size_t index;
	uint8_t closed;
	int error;

	/* The table holds no more. */
	if (types_count >= WASM_MAX_TYPES)
		return ENOMEM;

	/* The chunk of the next number, made before the number is given. */
	place = (size_t)(types_count + 1U) / TYPES_CHUNK;
	chunk = types_chunks[place];
	if (chunk == NULL) {
		chunk = calloc(TYPES_CHUNK, sizeof(*chunk));
		if (chunk == NULL)
			return ENOMEM;
		portable_atomic_store(&types_chunks[place], chunk, PORTABLE_RELEASE);
	}

	/* A chain for every type, more or less. */
	if (types_count >= types_bucket_count) {
		error = types_grow();
		if (error != 0 && types_bucket_count == 0U)
			return error;
	}

	/* The entry and its copy of the bytes. */
	length = (size_t)parameters + (size_t)results;
	entry = malloc(sizeof(*entry) + length);
	if (entry == NULL)
		return ENOMEM;
	entry->hash = hash;
	entry->parameters = parameters;
	entry->results = results;
	if (length != 0U)
		memcpy(entry->types, types, length);

	/* The next number, and the entry at the head of its chain. */
	types_count++;
	entry->number = types_count;
	bucket = hash % types_bucket_count;
	entry->next = types_buckets[bucket];
	types_buckets[bucket] = entry;

	/* A value of one of these types never crosses to or from a script. */
	closed = 0U;
	for (index = 0U; index < length; index++) {
		if (types[index] == WASM_TYPE_EXNREF || types[index] == WASM_TYPE_V128)
			closed = 1U;
	}

	/* What the number means to readers that take no lock. */
	chunk[entry->number % TYPES_CHUNK].types = entry->types;
	chunk[entry->number % TYPES_CHUNK].parameters = parameters;
	chunk[entry->number % TYPES_CHUNK].results = results;
	chunk[entry->number % TYPES_CHUNK].closed = closed;

	/* Succeeded: the type has its number. */
	*added = entry;
	return 0;
}

/*
 * Doubles the chains (or makes the first).  0, or ENOMEM with the old ones,
 * which go on serving: they only grow longer.  The mutex is held.
 */
static int
types_grow(
	void)
{
	struct type_entry **buckets;
	struct type_entry *entry;
	struct type_entry *next;
	size_t count;
	size_t index;
	size_t bucket;

	/* Twice as many. */
	count = types_bucket_count * 2U;
	if (count == 0U)
		count = TYPES_BUCKETS_FIRST;
	buckets = calloc(count, sizeof(*buckets));
	if (buckets == NULL)
		return ENOMEM;

	/* Every entry moves to its chain of the new ones. */
	for (index = 0; index < types_bucket_count; index++) {
		for (entry = types_buckets[index]; entry != NULL; entry = next) {
			next = entry->next;
			bucket = entry->hash % count;
			entry->next = buckets[bucket];
			buckets[bucket] = entry;
		}
	}

	/* The new ones serve. */
	free(types_buckets);
	types_buckets = buckets;
	types_bucket_count = count;

	/* Succeeded. */
	return 0;
}
