/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The ledger of the sites on disk that are not in memory
 * (storage/indexed-ledger.h).
 */

#include "storage/indexed-ledger.h"

#include "storage/indexed-name.h"
#include "storage/indexed-repair.h"
#include "storage/indexed-room.h"
#include "storage/indexed-table.h"

#include <string.h>

static enum wb_idb_result ledger_add(struct wb_idb_io *io, struct wb_idb_ledger *ledger, const char *text);
static int ledger_has_record(struct wb_idb_io *io, uint64_t h, uint64_t k, uint64_t database);

/*
 * Reads every catalogue.
 */
enum wb_idb_result
wb_idb_ledger_read(
	struct wb_idb_io *io,
	struct wb_idb_ledger *ledger)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	enum wb_idb_result result;
	int ready;
	int error;
	size_t i;

	/* An empty ledger first. */
	wb_vector_init(&ledger->sites, sizeof(struct wb_idb_ledger_site));
	ledger->used = 0;

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(io);
	if (ready != WB_IDB_OK)
		return ready;

	/* The names of every catalogue, gathered before any is read: a read may change the table. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	error = wb_idb_repair_names(io, "c-", &names);
	result = WB_IDB_OK;
	if (error != 0)
		result = WB_IDB_NO_MEMORY;

	/* One row a catalogue that reads well. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		result = ledger_add(io, ledger, entry->text);
	}
	wb_vector_release(&names);

	/* A ledger with a row missing for want of memory is not kept. */
	if (result != WB_IDB_OK) {
		wb_idb_ledger_release(ledger);
		return result;
	}

	/* Succeeded: every catalogue that reads well is counted. */
	return WB_IDB_OK;
}

/*
 * Takes out the rows of a storage key.
 */
void
wb_idb_ledger_take(
	struct wb_idb_ledger *ledger,
	const unsigned char *key,
	size_t length)
{
	struct wb_idb_ledger_site *row;
	struct wb_idb_ledger_site *place;
	size_t kept;
	size_t i;
	int same;

	/* The rows that stay move down over those taken out. */
	kept = 0;
	for (i = 0; i < ledger->sites.count; i++) {
		row = wb_vector_at(&ledger->sites, i);
		same = 0;
		if (row->key.length == length)
			same = memcmp(row->key.data, key, length) == 0;
		if (same != 0) {
			ledger->used = wb_idb_room_less(ledger->used, row->used);
			wb_buffer_release(&row->key);
			continue;
		}
		place = wb_vector_at(&ledger->sites, kept);
		*place = *row;
		kept++;
	}

	/* The places past the kept rows go. */
	while (ledger->sites.count > kept)
		wb_vector_pop(&ledger->sites);
}

/*
 * Frees the rows of a ledger.
 */
void
wb_idb_ledger_release(
	struct wb_idb_ledger *ledger)
{
	struct wb_idb_ledger_site *row;
	size_t i;

	/* Each row's key, then the rows. */
	for (i = 0; i < ledger->sites.count; i++) {
		row = wb_vector_at(&ledger->sites, i);
		wb_buffer_release(&row->key);
	}
	wb_vector_release(&ledger->sites);
	ledger->used = 0;
}

/*
 * Gives the bytes of the databases set aside that are still there.
 */
uint64_t
wb_idb_ledger_aside_used(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_aside *aside;
	uint64_t used;
	size_t i;
	int present;

	/* Each one set aside whose bytes are known and that has a record. */
	used = 0;
	for (i = 0; i < catalogue->aside.count; i++) {
		aside = wb_vector_at(&catalogue->aside, i);
		if (aside->used_known == 0)
			continue;
		present = ledger_has_record(io, h, aside->k, aside->number);
		if (present != 0)
			used = wb_idb_room_add(used, aside->used);
	}

	/* Succeeded: their sum. */
	return used;
}

/*
 * Adds the row of the catalogue of one name.  A name that is no catalogue, or
 * one that does not read well, adds nothing.  Returns WB_IDB_OK or
 * WB_IDB_NO_MEMORY.
 */
static enum wb_idb_result
ledger_add(
	struct wb_idb_io *io,
	struct wb_idb_ledger *ledger,
	const char *text)
{
	struct wb_idb_catalogue catalogue;
	const struct wb_idb_catalogue_database *database;
	struct wb_idb_ledger_site row;
	struct wb_idb_name name;
	enum wb_idb_repair_read read;
	uint64_t checksum;
	uint64_t aside;
	size_t i;
	int error;

	/* Only a name of a catalogue. */
	error = wb_idb_name_read(text, &name);
	if (error != 0 || name.kind != 'c')
		return WB_IDB_OK;

	/* A damaged one, or one that cannot be known, keeps bytes no one can tell. */
	wb_idb_catalogue_init(&catalogue);
	read = wb_idb_repair_read_catalogue(io, text, &catalogue, &checksum);
	if (read != WB_IDB_REPAIR_GOOD) {
		wb_idb_catalogue_release(&catalogue);
		if (read == WB_IDB_REPAIR_NO_MEMORY)
			return WB_IDB_NO_MEMORY;
		return WB_IDB_OK;
	}

	/* The bytes of its databases and of those set aside. */
	memset(&row, 0, sizeof(row));
	row.h = name.h;
	row.number = name.number;
	row.day = catalogue.day;
	for (i = 0; i < catalogue.databases.count; i++) {
		database = wb_vector_at(&catalogue.databases, i);
		row.used = wb_idb_room_add(row.used, database->used);
	}
	aside = wb_idb_ledger_aside_used(io, name.h, &catalogue);
	row.used = wb_idb_room_add(row.used, aside);

	/* The row takes the catalogue's storage key. */
	row.key = catalogue.site;
	wb_buffer_init(&catalogue.site);
	wb_idb_catalogue_release(&catalogue);
	error = wb_vector_push(&ledger->sites, &row);
	if (error != 0) {
		wb_buffer_release(&row.key);
		return WB_IDB_NO_MEMORY;
	}
	ledger->used = wb_idb_room_add(ledger->used, row.used);

	/* Succeeded: the site is counted. */
	return WB_IDB_OK;
}

/* Tells whether a database of (h, k) still has its M, a leaf, a log record or a value. */
static int
ledger_has_record(
	struct wb_idb_io *io,
	uint64_t h,
	uint64_t k,
	uint64_t database)
{
	static const char kinds[] = "dae";
	struct wb_idb_name name;
	struct wb_idb_entry *entry;
	char text[WB_IDB_NAME_MAX];
	size_t length;
	size_t kind;

	/* M has no part after the database: only its exact name is it. */
	memset(&name, 0, sizeof(name));
	name.kind = 'b';
	name.h = h;
	name.k = k;
	name.database = database;
	wb_idb_name_write(&name, text);
	length = strlen(text);
	entry = wb_idb_io_names(io, text);
	if (entry != NULL && entry->key_length == length)
		return 1;

	/* The others have a number after the database. */
	for (kind = 0; kinds[kind] != '\0'; kind++) {
		name.kind = kinds[kind];
		wb_idb_name_prefix(&name, 3, text);
		entry = wb_idb_io_names(io, text);
		if (entry != NULL)
			return 1;
	}

	/* Nothing of it is left. */
	return 0;
}
