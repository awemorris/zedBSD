/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Atoms: the strings interned in a heap's atom table.
 *
 * Element and attribute names, property names and CSS identifiers are
 * atoms, so comparing two names compares two pointers.  Atoms live as
 * long as their heap: the collector marks the whole table.  An atom is
 * always an old cell, never moved: the engine keeps atoms by their address
 * in C structures it does not trace (style, layout, the DOM's names).
 */

#define VM_SLOT_API 1

#include "vm/internal.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The size of the table when the first atom arrives. */
#define ATOM_TABLE_MIN		256U

static int atom_table_grow(struct vm_heap *heap);
static size_t atom_slot_for_units(const struct vm_atom_table *table, uint32_t hash, const uint16_t *units, size_t length);
static int atom_matches_units(const struct vm_string *atom, const uint16_t *units, size_t length);
static int atom_insert(struct vm_heap *heap, struct vm_string *string);

/*
 * Finds or makes the atom with a string's characters; NULL without memory.
 *
 * When no atom has them yet, a string that was made to stay where it is
 * becomes the atom itself.  Any other is copied, for an atom is never moved:
 * the caller uses what this returns, and its own string is still its own.
 * No cell that moves is made.
 */
struct vm_string *
vm_atom_from_text(
	struct vm_heap *heap,
	const struct vm_text *text)
{
	struct vm_atom_table *table;
	struct vm_string *candidate;
	struct vm_string *string;
	uint32_t hash;
	size_t slot;
	int same;
	int error;

	/* An atom is its own atom. */
	if ((text->string.flags & VM_STRING_ATOM) != 0)
		return (struct vm_string *)&text->string;

	/* Probes the table from the string's hash for a string with its characters. */
	table = &heap->atoms;
	hash = vm_text_hash(text);
	if (table->capacity != 0) {
		slot = hash & (table->capacity - 1U);
		while (table->slots[slot] != NULL) {
			candidate = table->slots[slot];
			if (candidate->hash == hash) {
				same = vm_text_equal(vm_text_of_string(candidate), text);
				if (same)
					return candidate;
			}

			/* Moves to the next slot of the probe. */
			slot = (slot + 1U) & (table->capacity - 1U);
		}
	}

	/* The string, or its copy, stays where it is from here on (the copy has the hash, and making it leaves the table as it is). */
	string = vm_string_fix(heap, vm_value_cell(text));
	if (string == NULL)
		return NULL;

	/* The string becomes the atom for its characters. */
	error = atom_insert(heap, string);
	if (error != 0)
		return NULL;

	/* Succeeded: the string is interned. */
	return string;
}

/*
 * Finds or makes the atom for an ASCII name.
 *
 * An existing atom is found without allocating: only a name the table
 * does not have yet makes a string.  Bytes at or above 0x80 count as
 * Latin-1.
 */
struct vm_string *
vm_atom_from_ascii(
	struct vm_heap *heap,
	const char *ascii)
{
	struct vm_atom_table *table;
	struct vm_string *candidate;
	struct vm_string *string;
	struct vm_string *atom;
	uint32_t hash;
	size_t length;
	size_t index;
	size_t slot;
	int same;

	/* Probes the table from the name's hash for an atom with its characters. */
	table = &heap->atoms;
	length = strlen(ascii);
	if (table->capacity != 0) {
		hash = wb_hash_bytes(ascii, length);
		slot = hash & (table->capacity - 1U);
		while (table->slots[slot] != NULL) {
			candidate = table->slots[slot];

			/* An atom with the same hash, length and characters is the one. */
			if (candidate->hash == hash && candidate->length == length) {
				same = 1;
				for (index = 0; same && index < length; index++) {
					if (vm_string_at(candidate, index) != (unsigned char)ascii[index])
						same = 0;
				}
				if (same)
					return candidate;
			}

			/* Moves to the next slot of the probe. */
			slot = (slot + 1U) & (table->capacity - 1U);
		}
	}

	/* Makes a string of the name that stays where it is and interns it. */
	string = vm_string_fixed_latin1(heap, (const unsigned char *)ascii, length);
	if (string == NULL)
		return NULL;
	atom = vm_atom_from_text(heap, vm_text_of_string(string));
	if (atom == NULL)
		return NULL;

	/* Succeeded: the atom holds the name. */
	return atom;
}

/*
 * Finds or makes the string of one UTF-16 unit.
 *
 * A unit below 256 is an atom kept in the heap's cache, so asking again
 * allocates nothing; a larger unit makes a new string each time.
 */
int
vm_string_new_unit(
	struct vm_heap *heap,
	uint16_t unit,
	vm_value *result)
{
	struct vm_string *atom;
	int error;

	/* A unit above the cache's range is a plain string. */
	if (unit >= VM_CHAR_ATOMS) {
		error = vm_string_new_units(heap, &unit, 1, result);
		return error;
	}

	/* A unit not seen before gets its atom, which the atom table keeps alive. */
	atom = heap->char_atoms[unit];
	if (atom == NULL) {
		atom = vm_atom_from_units(heap, &unit, 1);
		if (atom == NULL)
			return ENOMEM;
		heap->char_atoms[unit] = atom;
	}

	/* Succeeded: the atom is the unit's string. */
	*result = vm_value_cell(atom);
	return 0;
}

/*
 * Finds or makes the atom for length UTF-16 units.
 *
 * An existing atom is found without allocating, which is what a parser
 * wants for the names it sees again and again.
 */
struct vm_string *
vm_atom_from_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *string;
	struct vm_string *atom;

	/* Looks for the atom first. */
	atom = vm_atom_find_units(heap, units, length);
	if (atom != NULL)
		return atom;

	/* Makes a string of the units that stays where it is. */
	string = vm_string_fixed_units(heap, units, length);
	if (string == NULL)
		return NULL;

	/* Interns it. */
	atom = vm_atom_from_text(heap, vm_text_of_string(string));
	if (atom == NULL)
		return NULL;

	/* Succeeded: the atom holds the units. */
	return atom;
}

/*
 * Finds the atom for length UTF-16 units, or NULL when there is none.
 */
struct vm_string *
vm_atom_find_units(
	struct vm_heap *heap,
	const uint16_t *units,
	size_t length)
{
	struct vm_atom_table *table;
	uint32_t hash;
	size_t slot;

	/* An empty table holds nothing. */
	table = &heap->atoms;
	if (table->capacity == 0)
		return NULL;

	/* Probes the table from the units' hash. */
	hash = wb_hash_units(units, length);
	slot = atom_slot_for_units(table, hash, units, length);

	/* Reports the atom found, or NULL for the empty slot probing stopped at. */
	return table->slots[slot];
}

/*
 * Says that several threads, which take turns, make atoms and strings in
 * the heap from now on: held tells whether the turn is the calling thread's.
 * NULL says that it is over.  The heap's thread calls this while no other
 * one uses the heap, and a heap is shared by one caller at a time.
 *
 * Nothing here takes a lock.  A string made among the cells that stay where
 * they are, or an atom, out of turn would break the heap's lists, so it ends
 * the program at once instead (heap_strings_check).  A cell that may be moved
 * is made without the check.
 */
void
vm_heap_share_strings(
	struct vm_heap *heap,
	int (*held)(void))
{
	/* A second caller's end would take the check from the first one. */
	assert(held == NULL || heap->strings_held == NULL);

	/* Read by every thread that makes a string, and written only while there is one. */
	heap->strings_held = held;
}

/*
 * Ends the program for a string made out of turn (heap_strings_check): the
 * lists of the heap may be broken already, so going on could write anywhere.
 */
void
vm_heap_strings_unheld(
	const char *file,
	int line)
{
	fprintf(stderr, "browser: a string that never moves was made without the lock while threads share the heap (%s:%d)\n", file, line);
	abort();
}

/*
 * Marks the atoms in count slots of the table from a slot on (fewer at its
 * end), for a collection, and reports the slot after them.
 */
size_t
vm_atom_table_trace(
	struct vm_heap *heap,
	size_t from,
	size_t count)
{
	size_t index;
	size_t end;

	/* The table's end, when it comes first. */
	end = heap->atoms.capacity;
	if (end - from > count)
		end = from + count;

	/* Marks the string in every used slot. */
	for (index = from; index < end; index++) {
		/* Empty slots hold nothing. */
		if (heap->atoms.slots[index] == NULL)
			continue;

		/* The atom is kept. */
		vm_heap_mark(heap, &heap->atoms.slots[index]->cell);
	}

	/* Where the next slots start. */
	return end;
}

/*
 * Frees the atom table (the atoms themselves go with the heap's cells).
 */
void
vm_atom_table_release(
	struct vm_heap *heap)
{
	/* Frees the slots and forgets the atoms. */
	free(heap->atoms.slots);
	heap->atoms.slots = NULL;
	heap->atoms.capacity = 0;
	heap->atoms.count = 0;
}

/* Doubles the table and moves every atom into the new slots. */
static int
atom_table_grow(
	struct vm_heap *heap)
{
	struct vm_string **old_slots;
	struct vm_string **slots;
	size_t old_capacity;
	size_t capacity;
	size_t slot;
	size_t index;

	/* Allocates the larger, empty table. */
	old_slots = heap->atoms.slots;
	old_capacity = heap->atoms.capacity;
	capacity = old_capacity * 2U;
	if (capacity < ATOM_TABLE_MIN)
		capacity = ATOM_TABLE_MIN;
	slots = calloc(capacity, sizeof(*slots));
	if (slots == NULL)
		return ENOMEM;

	/* Moves each atom to the first free slot from its hash. */
	for (index = 0; index < old_capacity; index++) {
		/* Empty slots carry nothing over. */
		if (old_slots[index] == NULL)
			continue;

		/* Puts it in the first free slot from its hash. */
		slot = old_slots[index]->hash & (capacity - 1U);
		while (slots[slot] != NULL)
			slot = (slot + 1U) & (capacity - 1U);
		slots[slot] = old_slots[index];
	}

	/* Publishes the new table. */
	free(old_slots);
	heap->atoms.slots = slots;
	heap->atoms.capacity = capacity;

	/* Succeeded: the table has room. */
	return 0;
}

/* Probes for the slot of the atom with these units, or the empty slot where it would go. */
static size_t
atom_slot_for_units(
	const struct vm_atom_table *table,
	uint32_t hash,
	const uint16_t *units,
	size_t length)
{
	struct vm_string *candidate;
	size_t slot;
	int same;

	/* Walks the probe sequence until the atom or an empty slot. */
	slot = hash & (table->capacity - 1U);
	while (table->slots[slot] != NULL) {
		candidate = table->slots[slot];

		/* An atom with the same hash and characters ends the search. */
		if (candidate->hash == hash) {
			same = atom_matches_units(candidate, units, length);
			if (same)
				return slot;
		}

		/* Moves to the next slot of the probe. */
		slot = (slot + 1U) & (table->capacity - 1U);
	}

	/* The atom is not in the table; this is where it would go. */
	return slot;
}

/* Tells whether an atom holds exactly these units. */
static int
atom_matches_units(
	const struct vm_string *atom,
	const uint16_t *units,
	size_t length)
{
	const unsigned char *narrow;
	const uint16_t *wide;
	size_t index;

	/* The lengths must agree. */
	if (atom->length != length)
		return 0;

	/* A wide atom's units: one that differs settles it. */
	if ((atom->flags & VM_STRING_WIDE) != 0) {
		wide = vm_string_units(atom);
		for (index = 0; index < length; index++) {
			if (wide[index] != units[index])
				return 0;
		}

		/* Every unit matched. */
		return 1;
	}

	/* A narrow atom's bytes, the same way. */
	narrow = vm_string_latin1(atom);
	for (index = 0; index < length; index++) {
		if (narrow[index] != units[index])
			return 0;
	}

	/* Every unit matched. */
	return 1;
}

/* Adds a string that is not yet an atom to the table. */
static int
atom_insert(
	struct vm_heap *heap,
	struct vm_string *string)
{
	struct vm_atom_table *table;
	size_t slot;
	int error;

	/* The table is the one thread's whose turn it is. */
	heap_strings_check(heap);

	/* Grows the table when adding would fill more than half of it. */
	table = &heap->atoms;
	if ((table->count + 1U) * 2U > table->capacity) {
		error = atom_table_grow(heap);
		if (error != 0)
			return error;
	}

	/* Puts the string in the first free slot from its hash. */
	slot = vm_string_hash(string) & (table->capacity - 1U);
	while (table->slots[slot] != NULL)
		slot = (slot + 1U) & (table->capacity - 1U);
	table->slots[slot] = string;
	table->count++;

	/* The string is now its heap's atom for its characters (an old cell, never young). */
	assert(!vm_heap_is_young(heap, string));
	string->flags |= VM_STRING_ATOM;

	/* Succeeded: the atom is in the table. */
	return 0;
}
