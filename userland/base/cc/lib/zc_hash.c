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

static uint64_t hash_bytes(const char *key, size_t length);
static size_t find_slot(const struct zc_hash *hash, const char *key, size_t length, uint64_t code);
static void rehash(struct zc_hash *hash, size_t new_slot_count);

/*
 * Initializes an empty table.
 */
void
zc_hash_init(
	struct zc_hash *hash)
{
	/* Entries are kept in insertion order in a vector. */
	zc_vec_init(&hash->entries, sizeof(struct zc_hash_entry));

	/* The slot array is built by the first put. */
	hash->slots = NULL;
	hash->slot_count = 0;
}

/*
 * Frees the table's own memory (not the keys or the values).
 */
void
zc_hash_free(
	struct zc_hash *hash)
{
	/* Releases the entries and the slot array; the table can be used again. */
	zc_vec_free(&hash->entries);
	free(hash->slots);
	hash->slots = NULL;
	hash->slot_count = 0;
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
	uint64_t code;
	size_t index;
	size_t slot;
	const struct zc_hash_entry *entry;

	/* A table that never had a put has no slots and no keys. */
	if (hash->slot_count == 0)
		return NULL;

	/* Finds the slot where the key is, or the empty slot that ends its probe run. */
	code = hash_bytes(key, key_length);
	index = find_slot(hash, key, key_length, code);

	/* An empty slot means the key is not in the table. */
	slot = hash->slots[index];
	if (slot == 0)
		return NULL;

	/* Succeeded: the value stored for the key. */
	entry = zc_hash_entry_at(hash, slot - 1);
	return entry->value;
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
	uint64_t code;
	size_t index;
	size_t slot;
	struct zc_hash_entry *entry;

	/* NULL is how a missing key is reported, so it cannot be a value. */
	if (value == NULL)
		zc_internal_error(__FILE__, __LINE__, "hash value is NULL");

	/* The first put builds the slot array. */
	if (hash->slot_count == 0)
		rehash(hash, 16);

	/* Replaces the value of a key that is already present, keeping its position. */
	code = hash_bytes(key, key_length);
	index = find_slot(hash, key, key_length, code);
	slot = hash->slots[index];
	if (slot != 0) {
		entry = zc_vec_at(&hash->entries, slot - 1);
		entry->value = value;
		return;
	}

	/* Keeps the slots at most half full, so a probe always ends at an empty slot. */
	if ((hash->entries.count + 1) * 2 > hash->slot_count) {
		rehash(hash, hash->slot_count * 2);
		index = find_slot(hash, key, key_length, code);
	}

	/* Appends the new entry in insertion order. */
	entry = zc_vec_push(&hash->entries);
	entry->key = key;
	entry->key_length = key_length;
	entry->value = value;

	/* Points the empty slot at the new entry (index + 1, 0 being empty). */
	hash->slots[index] = hash->entries.count;
}

/*
 * Returns the number of keys in the table.
 */
size_t
zc_hash_count(
	const struct zc_hash *hash)
{
	/* Succeeded: every key is one entry. */
	return hash->entries.count;
}

/*
 * Returns the entry inserted index-th (insertion order).
 */
const struct zc_hash_entry *
zc_hash_entry_at(
	const struct zc_hash *hash,
	size_t index)
{
	const struct zc_hash_entry *entry;

	/* The vector refuses an index past the count. */
	entry = zc_vec_at(&hash->entries, index);

	/* Succeeded: the entry. */
	return entry;
}

/* FNV-1a 64. */
static uint64_t
hash_bytes(
	const char *key,
	size_t length)
{
	/*
	 * Values referenced: FNV-1a 64-bit offset basis 0xcbf29ce484222325 and
	 * prime 0x100000001b3, as published by G. Fowler, L. C. Noll and
	 * K.-P. Vo (IETF draft-eastlake-fnv).  They are built from 32-bit
	 * halves so the constants are valid ISO C90 integer constants.
	 */
	uint64_t code;
	uint64_t prime;
	size_t index;

	/* Starts from the offset basis. */
	code = ((uint64_t)0xcbf29ce4UL << 32) | (uint64_t)0x84222325UL;
	prime = ((uint64_t)0x100UL << 32) | (uint64_t)0x000001b3UL;

	/* Mixes each byte in: xor it, then multiply by the prime. */
	for (index = 0; index < length; index++) {
		code = code ^ (uint64_t)(unsigned char)key[index];
		code = code * prime;
	}

	/* Succeeded: the hash of the bytes. */
	return code;
}

/* Finds the slot holding key, or the empty slot where it would go. */
static size_t
find_slot(
	const struct zc_hash *hash,
	const char *key,
	size_t length,
	uint64_t code)
{
	size_t mask;
	size_t index;
	size_t slot;
	const struct zc_hash_entry *entry;
	int difference;

	/* Starts at the slot the hash picks; the slot count is a power of two. */
	mask = hash->slot_count - 1;
	index = (size_t)(code & (uint64_t)mask);

	/* Probes forward until the key or an empty slot turns up. */
	for (;;) {
		slot = hash->slots[index];

		/* An empty slot ends the run: the key is absent. */
		if (slot == 0)
			return index;

		/* A key of another length cannot match; otherwise the bytes decide. */
		entry = zc_hash_entry_at(hash, slot - 1);
		if (entry->key_length == length) {
			if (length == 0)
				return index;
			difference = memcmp(entry->key, key, length);
			if (difference == 0)
				return index;
		}

		/* Moves to the next slot, wrapping at the end. */
		index = (index + 1) & mask;
	}
}

/* Rebuilds the slots from the entries. */
static void
rehash(
	struct zc_hash *hash,
	size_t new_slot_count)
{
	size_t entry_index;
	size_t index;
	const struct zc_hash_entry *entry;
	uint64_t code;

	/* Replaces the slot array with an empty, larger one. */
	free(hash->slots);
	hash->slots = zc_xcalloc(new_slot_count, sizeof(size_t));
	hash->slot_count = new_slot_count;

	/* Re-enters every entry, in insertion order, into its new slot. */
	for (entry_index = 0; entry_index < hash->entries.count; entry_index++) {
		entry = zc_hash_entry_at(hash, entry_index);
		code = hash_bytes(entry->key, entry->key_length);
		index = find_slot(hash, entry->key, entry->key_length, code);
		hash->slots[index] = entry_index + 1;
	}
}
