/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A string-keyed hash table with insertion-order iteration.
 *
 * Entries live in a vector in insertion order; the slot array (a power of
 * two in size, linear probing) holds entry indexes plus one.  Iterating the
 * entries rather than the slots keeps every output built from a table
 * deterministic.  The hash is FNV-1a 64.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"

ZC_STUB_STATIC static uint64_t hash_bytes(const char *key, size_t length);
ZC_STUB_STATIC static size_t find_slot(const struct zc_hash *hash, const char *key, size_t length, uint64_t code);
ZC_STUB_STATIC static void rehash(struct zc_hash *hash, size_t new_slot_count);

/*
 * Initializes an empty table.
 */
void
zc_hash_init(
	struct zc_hash *hash)
{
	ZC_UNUSED_PARAMETER(hash);

	ZC_STUB();
}

/*
 * Frees the table's own memory (not the keys or the values).
 */
void
zc_hash_free(
	struct zc_hash *hash)
{
	ZC_UNUSED_PARAMETER(hash);

	ZC_STUB();
}

/*
 * Returns the value stored for the key_length bytes at key, or NULL.
 */
void *
zc_hash_get(
	const struct zc_hash *hash,
	const char *key,
	size_t key_length)
{
	ZC_UNUSED_PARAMETER(hash);
	ZC_UNUSED_PARAMETER(key);
	ZC_UNUSED_PARAMETER(key_length);

	ZC_STUB();
	return NULL;
}

/*
 * Stores value (not NULL) for the key, replacing an existing value in place.
 */
void
zc_hash_put(
	struct zc_hash *hash,
	const char *key,
	size_t key_length,
	void *value)
{
	ZC_UNUSED_PARAMETER(hash);
	ZC_UNUSED_PARAMETER(key);
	ZC_UNUSED_PARAMETER(key_length);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/*
 * Returns the number of keys in the table.
 */
size_t
zc_hash_count(
	const struct zc_hash *hash)
{
	ZC_UNUSED_PARAMETER(hash);

	ZC_STUB();
	return 0;
}

/*
 * Returns the entry inserted index-th (insertion order).
 */
const struct zc_hash_entry *
zc_hash_entry_at(
	const struct zc_hash *hash,
	size_t index)
{
	ZC_UNUSED_PARAMETER(hash);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/* FNV-1a 64. */
ZC_STUB_STATIC static uint64_t
hash_bytes(
	const char *key,
	size_t length)
{
	ZC_UNUSED_PARAMETER(key);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Finds the slot holding key, or the empty slot where it would go. */
ZC_STUB_STATIC static size_t
find_slot(
	const struct zc_hash *hash,
	const char *key,
	size_t length,
	uint64_t code)
{
	ZC_UNUSED_PARAMETER(hash);
	ZC_UNUSED_PARAMETER(key);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(code);

	ZC_STUB();
	return 0;
}

/* Rebuilds the slots from the entries. */
ZC_STUB_STATIC static void
rehash(
	struct zc_hash *hash,
	size_t new_slot_count)
{
	ZC_UNUSED_PARAMETER(hash);
	ZC_UNUSED_PARAMETER(new_slot_count);

	ZC_STUB();
}
