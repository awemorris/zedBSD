/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The catalogue records of IndexedDB (their bytes and their rules are
 * described in indexed-catalogue.h).  A catalogue is checked by the same rules
 * before it is written and after it is read, so that nothing is written that
 * cannot be read back.
 */

#include "storage/indexed-catalogue.h"
#include "storage/indexed-bytes.h"
#include "storage/indexed-disk.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* The fixed head of a catalogue body. */
#define CATALOGUE_HEAD		40U

/* The mark of a database set aside whose bytes are known. */
#define CATALOGUE_USED_KNOWN	0x01U

/*
 * The fewest bytes of a database (number, used, an empty name) and of one set
 * aside (K, number, day, mark).
 */
#define CATALOGUE_DATABASE_MIN	3U
#define CATALOGUE_ASIDE_MIN	11U

static int catalogue_check(const struct wb_idb_catalogue *catalogue);
static int catalogue_names_check(const struct wb_idb_catalogue *catalogue);
static int catalogue_name_compare(const void *left, const void *right);
static size_t catalogue_database_find(const struct wb_idb_catalogue *catalogue, uint64_t number, int *found);
static size_t catalogue_aside_find(const struct wb_idb_catalogue *catalogue, uint64_t k, uint64_t number, int *found);
static int catalogue_encode(const struct wb_idb_catalogue *catalogue, struct wb_buffer *out);
static int catalogue_databases_encode(const struct wb_idb_catalogue *catalogue, struct wb_buffer *out);
static int catalogue_aside_encode(const struct wb_idb_catalogue *catalogue, struct wb_buffer *out);
static int catalogue_parse(const unsigned char *body, size_t length, struct wb_idb_catalogue *catalogue);
static int catalogue_databases_parse(const unsigned char *body, size_t length, size_t *at, uint32_t count, struct wb_idb_catalogue *catalogue);
static int catalogue_aside_parse(const unsigned char *body, size_t length, size_t *at, uint32_t count, struct wb_idb_catalogue *catalogue);

/*
 * Makes an empty catalogue.
 */
void
wb_idb_catalogue_init(
	struct wb_idb_catalogue *catalogue)
{
	/* A missing catalogue is nothing to make. */
	if (catalogue == NULL)
		return;

	/* Nothing is held, and each array knows the size of its entries. */
	memset(catalogue, 0, sizeof(*catalogue));
	wb_buffer_init(&catalogue->site);
	wb_vector_init(&catalogue->databases, sizeof(struct wb_idb_catalogue_database));
	wb_vector_init(&catalogue->aside, sizeof(struct wb_idb_catalogue_aside));
}

/*
 * Frees what a catalogue holds and leaves it empty.
 */
void
wb_idb_catalogue_release(
	struct wb_idb_catalogue *catalogue)
{
	struct wb_idb_catalogue_database *database;
	size_t index;

	/* A missing catalogue holds nothing. */
	if (catalogue == NULL)
		return;

	/* Frees the name of every database. */
	for (index = 0;
	     index < catalogue->databases.count;
	     index++) {
		database = wb_vector_at(&catalogue->databases, index);
		wb_units_release(&database->name);
	}

	/* Frees the arrays and the storage key, then starts over. */
	wb_vector_release(&catalogue->databases);
	wb_vector_release(&catalogue->aside);
	wb_buffer_release(&catalogue->site);
	wb_idb_catalogue_init(catalogue);
}

/*
 * Appends the record of a catalogue.
 */
int
wb_idb_catalogue_write(
	const struct wb_idb_catalogue *catalogue,
	struct wb_buffer *out)
{
	size_t before;
	int error;

	/* Refuses missing arguments. */
	if (catalogue == NULL || out == NULL)
		return EINVAL;

	/* Refuses, before anything is written, what the reader would refuse. */
	error = catalogue_check(catalogue);
	if (error != 0)
		return error;

	/* Writes the record, taking it back out when it cannot be whole. */
	before = out->length;
	error = catalogue_encode(catalogue, out);
	if (error != 0) {
		out->length = before;
		if (out->data != NULL)
			out->data[before] = '\0';
		return error;
	}

	/* Succeeded: the record is at the end. */
	return 0;
}

/*
 * Reads the record of a catalogue.
 */
int
wb_idb_catalogue_read(
	const unsigned char *bytes,
	size_t length,
	struct wb_idb_catalogue *catalogue)
{
	const unsigned char *body;
	size_t body_length;
	int error;

	/* Refuses a missing catalogue, and empties the one given. */
	if (catalogue == NULL)
		return EINVAL;
	wb_idb_catalogue_release(catalogue);

	/* Checks the header and finds the body. */
	error = wb_idb_record_check(bytes, length, WB_IDB_RECORD_CATALOGUE, &body, &body_length);
	if (error != 0)
		return error;

	/* Reads the entries, then checks them by the rules. */
	error = catalogue_parse(body, body_length, catalogue);
	if (error == 0)
		error = catalogue_check(catalogue);
	if (error != 0) {
		wb_idb_catalogue_release(catalogue);
		return error;
	}

	/* Succeeded: the catalogue holds what the record says. */
	return 0;
}

/*
 * Adds a database, keeping the order of the numbers.
 */
int
wb_idb_catalogue_add(
	struct wb_idb_catalogue *catalogue,
	uint64_t number,
	const uint16_t *name,
	size_t length,
	uint64_t used)
{
	struct wb_idb_catalogue_database entry;
	struct wb_idb_catalogue_database *databases;
	struct wb_idb_catalogue_database *other;
	size_t place;
	size_t index;
	int found;
	int compared;
	int error;

	/* Refuses missing arguments, the number 0 and a number already there. */
	if (catalogue == NULL || (name == NULL && length != 0))
		return EINVAL;
	if (number == 0)
		return EINVAL;
	place = catalogue_database_find(catalogue, number, &found);
	if (found)
		return EINVAL;

	/* Refuses a name another database has. */
	for (index = 0;
	     index < catalogue->databases.count;
	     index++) {
		other = wb_vector_at(&catalogue->databases, index);
		if (other->name.length != length)
			continue;
		compared = 0;
		if (length != 0)
			compared = memcmp(other->name.data, name, length * sizeof(*name));
		if (compared == 0)
			return EINVAL;
	}

	/* Makes the entry with a copy of the name. */
	memset(&entry, 0, sizeof(entry));
	entry.number = number;
	entry.used = used;
	wb_units_init(&entry.name);
	error = wb_units_append(&entry.name, name, length);
	if (error != 0)
		return error;

	/* Puts it at the end, then moves it to its place. */
	error = wb_vector_push(&catalogue->databases, &entry);
	if (error != 0) {
		wb_units_release(&entry.name);
		return error;
	}
	databases = catalogue->databases.items;
	memmove(databases + place + 1U, databases + place, (catalogue->databases.count - 1U - place) * sizeof(*databases));
	databases[place] = entry;

	/* Succeeded: the database is in the catalogue. */
	return 0;
}

/*
 * Sets a database aside.
 */
int
wb_idb_catalogue_set_aside(
	struct wb_idb_catalogue *catalogue,
	uint64_t k,
	uint64_t number,
	uint32_t day,
	int used_known,
	uint64_t used)
{
	struct wb_idb_catalogue_aside entry;
	struct wb_idb_catalogue_aside *aside;
	size_t place;
	int found;
	int error;

	/* Refuses a missing catalogue and the number 0. */
	if (catalogue == NULL || number == 0)
		return EINVAL;

	/* Notes the pair in its place, unless it is noted already. */
	place = catalogue_aside_find(catalogue, k, number, &found);
	if (!found) {
		memset(&entry, 0, sizeof(entry));
		entry.k = k;
		entry.number = number;
		entry.day = day;
		if (used_known) {
			entry.used_known = 1;
			entry.used = used;
		}
		error = wb_vector_push(&catalogue->aside, &entry);
		if (error != 0)
			return error;
		aside = catalogue->aside.items;
		memmove(aside + place + 1U, aside + place, (catalogue->aside.count - 1U - place) * sizeof(*aside));
		aside[place] = entry;
	}

	/* A database of this catalogue leaves the page's list. */
	if (k == catalogue->k)
		wb_idb_catalogue_remove(catalogue, number);

	/* Succeeded: the database is set aside. */
	return 0;
}

/*
 * Takes the database of a number out of the catalogue.
 */
void
wb_idb_catalogue_remove(
	struct wb_idb_catalogue *catalogue,
	uint64_t number)
{
	struct wb_idb_catalogue_database *databases;
	size_t place;
	int found;

	/* Only a database that is there can be taken out. */
	if (catalogue == NULL)
		return;
	place = catalogue_database_find(catalogue, number, &found);
	if (!found)
		return;

	/* Frees its name and closes the gap. */
	databases = catalogue->databases.items;
	wb_units_release(&databases[place].name);
	memmove(databases + place, databases + place + 1U, (catalogue->databases.count - place - 1U) * sizeof(*databases));
	catalogue->databases.count--;
}

/*
 * Takes a database set aside out of the list of those.
 */
void
wb_idb_catalogue_remove_aside(
	struct wb_idb_catalogue *catalogue,
	size_t place)
{
	struct wb_idb_catalogue_aside *aside;

	/* Only one that is there. */
	if (catalogue == NULL || place >= catalogue->aside.count)
		return;

	/* The later ones move down over it. */
	aside = catalogue->aside.items;
	memmove(aside + place, aside + place + 1U, (catalogue->aside.count - place - 1U) * sizeof(*aside));
	catalogue->aside.count--;
}

/* Checks a catalogue against the rules of the record. */
static int
catalogue_check(
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_database *database;
	const struct wb_idb_catalogue_aside *entry;
	const struct wb_idb_catalogue_aside *previous;
	uint64_t last;
	size_t index;
	int found;
	int error;

	/* A storage key has some bytes, and the next number is 1 or more. */
	if (catalogue->site.length == 0 || catalogue->next == 0)
		return EINVAL;

	/* The databases ascend by number, each below the next one; 0 is no number. */
	last = 0;
	for (index = 0;
	     index < catalogue->databases.count;
	     index++) {
		database = wb_vector_at(&catalogue->databases, index);
		if (database->number <= last || database->number >= catalogue->next)
			return EINVAL;
		last = database->number;
	}

	/* No two databases have the same name. */
	error = catalogue_names_check(catalogue);
	if (error != 0)
		return error;

	/* Those set aside ascend by K and number, no pair twice. */
	previous = NULL;
	for (index = 0;
	     index < catalogue->aside.count;
	     index++) {
		entry = wb_vector_at(&catalogue->aside, index);
		if (entry->number == 0)
			return EINVAL;
		if (previous != NULL) {
			if (entry->k < previous->k)
				return EINVAL;
			if (entry->k == previous->k && entry->number <= previous->number)
				return EINVAL;
		}
		previous = entry;

		/* One of this catalogue's own K was numbered by it and is no database now. */
		if (entry->k != catalogue->k)
			continue;
		if (entry->number >= catalogue->next)
			return EINVAL;
		(void)catalogue_database_find(catalogue, entry->number, &found);
		if (found)
			return EINVAL;
	}

	/* Succeeded: the catalogue follows the rules. */
	return 0;
}

/* Checks that no two databases share a name, by sorting the names and comparing neighbours. */
static int
catalogue_names_check(
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_database *database;
	const struct wb_units **names;
	size_t count;
	size_t index;
	int order;
	int error;

	/* A list of one name has no pair. */
	count = catalogue->databases.count;
	if (count < 2)
		return 0;

	/* Gathers where the names lie. */
	names = malloc(count * sizeof(*names));
	if (names == NULL)
		return ENOMEM;
	for (index = 0;
	     index < count;
	     index++) {
		database = wb_vector_at(&catalogue->databases, index);
		names[index] = &database->name;
	}

	/* Sorts them, so that equal names are next to each other. */
	qsort(names, count, sizeof(*names), catalogue_name_compare);

	/* Refuses two equal neighbours. */
	error = 0;
	for (index = 1;
	     index < count;
	     index++) {
		order = catalogue_name_compare(&names[index - 1U], &names[index]);
		if (order == 0)
			error = EINVAL;
	}
	free(names);

	/* Reports two databases of one name. */
	if (error != 0)
		return error;

	/* Succeeded: every name is its own. */
	return 0;
}

/* Orders two names by their lengths, then their units; only equality matters to the caller. */
static int
catalogue_name_compare(
	const void *left,
	const void *right)
{
	const struct wb_units *first;
	const struct wb_units *second;
	int compared;

	first = *(const struct wb_units *const *)left;
	second = *(const struct wb_units *const *)right;

	/* A shorter name comes first. */
	if (first->length < second->length)
		return -1;
	if (first->length > second->length)
		return 1;
	if (first->length == 0)
		return 0;

	/* The same length: the bytes of the units decide. */
	compared = memcmp(first->data, second->data, first->length * sizeof(*first->data));

	/* Succeeded: the order of the two. */
	return compared;
}

/* Finds by halves where a database of a number lies or would lie. */
static size_t
catalogue_database_find(
	const struct wb_idb_catalogue *catalogue,
	uint64_t number,
	int *found)
{
	const struct wb_idb_catalogue_database *database;
	size_t low;
	size_t high;
	size_t middle;

	/* Narrows the range to the first number not below the one sought. */
	*found = 0;
	low = 0;
	high = catalogue->databases.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		database = wb_vector_at(&catalogue->databases, middle);
		if (database->number < number) {
			low = middle + 1U;
		} else {
			if (database->number == number)
				*found = 1;
			high = middle;
		}
	}

	/* Succeeded: the place. */
	return low;
}

/* Finds by halves where a pair of K and number lies or would lie among those set aside. */
static size_t
catalogue_aside_find(
	const struct wb_idb_catalogue *catalogue,
	uint64_t k,
	uint64_t number,
	int *found)
{
	const struct wb_idb_catalogue_aside *entry;
	size_t low;
	size_t high;
	size_t middle;
	int below;

	/* Narrows the range to the first pair not below the one sought. */
	*found = 0;
	low = 0;
	high = catalogue->aside.count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		entry = wb_vector_at(&catalogue->aside, middle);
		below = 0;
		if (entry->k < k)
			below = 1;
		else if (entry->k == k && entry->number < number)
			below = 1;
		if (below) {
			low = middle + 1U;
		} else {
			if (entry->k == k && entry->number == number)
				*found = 1;
			high = middle;
		}
	}

	/* Succeeded: the place. */
	return low;
}

/* Writes the record of a checked catalogue. */
static int
catalogue_encode(
	const struct wb_idb_catalogue *catalogue,
	struct wb_buffer *out)
{
	unsigned char head[CATALOGUE_HEAD];
	size_t start;
	int error;

	/* Refuses lists whose counts the head cannot hold. */
	if (catalogue->databases.count > UINT32_MAX || catalogue->aside.count > UINT32_MAX)
		return EFBIG;

	/* Starts the record and its fixed head. */
	error = wb_idb_record_begin(out, WB_IDB_RECORD_CATALOGUE, &start);
	if (error != 0)
		return error;
	memset(head, 0, sizeof(head));
	wb_idb_put_u64(head, catalogue->k);
	wb_idb_put_u64(head + 8, catalogue->made);
	wb_idb_put_u64(head + 16, catalogue->next);
	wb_idb_put_u32(head + 24, catalogue->day);
	wb_idb_put_u32(head + 28, (uint32_t)catalogue->databases.count);
	wb_idb_put_u32(head + 32, (uint32_t)catalogue->aside.count);
	error = wb_buffer_append(out, head, sizeof(head));
	if (error != 0)
		return error;

	/* Writes the storage key and the two lists. */
	error = wb_idb_run_append(out, catalogue->site.data, catalogue->site.length);
	if (error != 0)
		return error;
	error = catalogue_databases_encode(catalogue, out);
	if (error != 0)
		return error;
	error = catalogue_aside_encode(catalogue, out);
	if (error != 0)
		return error;

	/* Closes the record. */
	error = wb_idb_record_end(out, start);
	if (error != 0)
		return error;

	/* Succeeded: the record is whole. */
	return 0;
}

/* Writes the databases. */
static int
catalogue_databases_encode(
	const struct wb_idb_catalogue *catalogue,
	struct wb_buffer *out)
{
	const struct wb_idb_catalogue_database *database;
	size_t index;
	int error;

	/* Writes each database: number, bytes used, name. */
	for (index = 0;
	     index < catalogue->databases.count;
	     index++) {
		database = wb_vector_at(&catalogue->databases, index);
		error = wb_idb_varint_append(out, database->number);
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, database->used);
		if (error != 0)
			return error;
		error = wb_idb_text_append(out, &database->name);
		if (error != 0)
			return error;
	}

	/* Succeeded: the databases are written. */
	return 0;
}

/* Writes those set aside. */
static int
catalogue_aside_encode(
	const struct wb_idb_catalogue *catalogue,
	struct wb_buffer *out)
{
	const struct wb_idb_catalogue_aside *entry;
	unsigned char k[8];
	unsigned mark;
	size_t index;
	int error;

	/* Writes each pair, its day and, when known, its bytes. */
	for (index = 0;
	     index < catalogue->aside.count;
	     index++) {
		entry = wb_vector_at(&catalogue->aside, index);
		wb_idb_put_u64(k, entry->k);
		error = wb_buffer_append(out, k, sizeof(k));
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, entry->number);
		if (error != 0)
			return error;
		error = wb_idb_varint_append(out, entry->day);
		if (error != 0)
			return error;
		mark = 0;
		if (entry->used_known)
			mark |= CATALOGUE_USED_KNOWN;
		error = wb_buffer_append_byte(out, (unsigned char)mark);
		if (error != 0)
			return error;
		if (!entry->used_known)
			continue;
		error = wb_idb_varint_append(out, entry->used);
		if (error != 0)
			return error;
	}

	/* Succeeded: those set aside are written. */
	return 0;
}

/* Reads a catalogue body into an empty catalogue; the rules are checked afterwards. */
static int
catalogue_parse(
	const unsigned char *body,
	size_t length,
	struct wb_idb_catalogue *catalogue)
{
	const unsigned char *site;
	size_t site_length;
	size_t at;
	uint32_t databases;
	uint32_t aside;
	uint32_t zero;
	int error;

	/* The fixed head, whose zero must be zero. */
	if (length < CATALOGUE_HEAD)
		return EINVAL;
	catalogue->k = wb_idb_get_u64(body);
	catalogue->made = wb_idb_get_u64(body + 8);
	catalogue->next = wb_idb_get_u64(body + 16);
	catalogue->day = wb_idb_get_u32(body + 24);
	databases = wb_idb_get_u32(body + 28);
	aside = wb_idb_get_u32(body + 32);
	zero = wb_idb_get_u32(body + 36);
	if (zero != 0)
		return EINVAL;

	/* The storage key. */
	at = CATALOGUE_HEAD;
	error = wb_idb_run_read(body, length, &at, &site, &site_length);
	if (error != 0)
		return error;
	error = wb_buffer_append(&catalogue->site, site, site_length);
	if (error != 0)
		return error;

	/* The two lists. */
	error = catalogue_databases_parse(body, length, &at, databases, catalogue);
	if (error != 0)
		return error;
	error = catalogue_aside_parse(body, length, &at, aside, catalogue);
	if (error != 0)
		return error;

	/* Nothing lies after the last entry. */
	if (at != length)
		return EINVAL;

	/* Succeeded: the body is read. */
	return 0;
}

/* Reads the databases. */
static int
catalogue_databases_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	uint32_t count,
	struct wb_idb_catalogue *catalogue)
{
	struct wb_idb_catalogue_database entry;
	struct wb_idb_catalogue_database *database;
	uint32_t index;
	int error;

	/* The count must fit in the bytes that remain. */
	if (count > (length - *at) / CATALOGUE_DATABASE_MIN)
		return EINVAL;

	/* Reads each into an entry the catalogue already holds, which release frees. */
	for (index = 0;
	     index < count;
	     index++) {
		memset(&entry, 0, sizeof(entry));
		wb_units_init(&entry.name);
		error = wb_vector_push(&catalogue->databases, &entry);
		if (error != 0)
			return error;
		database = wb_vector_at(&catalogue->databases, catalogue->databases.count - 1U);

		/* The number, the bytes used and the name. */
		error = wb_idb_varint_read(body, length, at, &database->number);
		if (error != 0)
			return error;
		error = wb_idb_varint_read(body, length, at, &database->used);
		if (error != 0)
			return error;
		error = wb_idb_text_read(body, length, at, &database->name);
		if (error != 0)
			return error;
	}

	/* Succeeded: the databases are read. */
	return 0;
}

/* Reads those set aside. */
static int
catalogue_aside_parse(
	const unsigned char *body,
	size_t length,
	size_t *at,
	uint32_t count,
	struct wb_idb_catalogue *catalogue)
{
	struct wb_idb_catalogue_aside entry;
	uint64_t day;
	unsigned mark;
	uint32_t index;
	int error;

	/* The count must fit in the bytes that remain. */
	if (count > (length - *at) / CATALOGUE_ASIDE_MIN)
		return EINVAL;

	/* Reads each pair, its day and its mark. */
	for (index = 0;
	     index < count;
	     index++) {
		memset(&entry, 0, sizeof(entry));
		if (length - *at < 8U)
			return EINVAL;
		entry.k = wb_idb_get_u64(body + *at);
		*at += 8U;
		error = wb_idb_varint_read(body, length, at, &entry.number);
		if (error != 0)
			return error;
		error = wb_idb_varint_read(body, length, at, &day);
		if (error != 0)
			return error;
		if (day > UINT32_MAX)
			return EINVAL;
		entry.day = (uint32_t)day;
		if (*at >= length)
			return EINVAL;
		mark = body[*at];
		(*at)++;
		if ((mark & ~CATALOGUE_USED_KNOWN) != 0)
			return EINVAL;

		/* The bytes follow only when they are known. */
		if ((mark & CATALOGUE_USED_KNOWN) != 0) {
			entry.used_known = 1;
			error = wb_idb_varint_read(body, length, at, &entry.used);
			if (error != 0)
				return error;
		}

		/* Keeps the entry. */
		error = wb_vector_push(&catalogue->aside, &entry);
		if (error != 0)
			return error;
	}

	/* Succeeded: those set aside are read. */
	return 0;
}
