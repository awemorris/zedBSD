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
	ledger->clock_doubted = 0;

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
	ledger->clock_doubted = 0;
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
		present = wb_idb_ledger_has_record(io, h, aside->k, aside->number);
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
	struct wb_idb_ledger_site row;
	struct wb_idb_name name;
	enum wb_idb_repair_read read;
	uint64_t checksum;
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
	row.used = wb_idb_ledger_catalogue_used(io, name.h, &catalogue);
	row.asides = catalogue.aside.count;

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

/*
 * Gives what a row counts of a catalogue.
 */
uint64_t
wb_idb_ledger_catalogue_used(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_idb_catalogue *catalogue)
{
	const struct wb_idb_catalogue_database *database;
	uint64_t used;
	uint64_t aside;
	size_t i;

	/* The databases listed, then those set aside that are still there. */
	used = 0;
	for (i = 0; i < catalogue->databases.count; i++) {
		database = wb_vector_at(&catalogue->databases, i);
		used = wb_idb_room_add(used, database->used);
	}
	aside = wb_idb_ledger_aside_used(io, h, catalogue);
	used = wb_idb_room_add(used, aside);

	/* Succeeded: their sum. */
	return used;
}

/*
 * Removes what has been set aside too long in the sites not read.
 */
void
wb_idb_ledger_expire(
	struct wb_idb_ledger *ledger,
	struct wb_idb_io *io,
	uint32_t day)
{
	struct wb_idb_ledger_site *row;
	uint32_t latest;
	size_t i;

	/* A clock far past every day the sites were used would remove what is not old. */
	latest = 0;
	for (i = 0; i < ledger->sites.count; i++) {
		row = wb_vector_at(&ledger->sites, i);
		if (row->day > latest)
			latest = row->day;
	}
	if (ledger->sites.count != 0 && day > latest && day - latest >= WB_IDB_LEDGER_CLOCK_DAYS) {
		ledger->clock_doubted = 1;
		return;
	}

	/* Only a site that sets something aside has anything that may be old. */
	for (i = 0; i < ledger->sites.count; i++) {
		row = wb_vector_at(&ledger->sites, i);
		if (row->asides != 0)
			wb_idb_ledger_expire_site(io, row->h, &row->key, day);
	}
}

/*
 * Removes what one site has set aside too long.
 */
void
wb_idb_ledger_expire_site(
	struct wb_idb_io *io,
	uint64_t h,
	const struct wb_buffer *site,
	uint32_t day)
{
	struct wb_idb_catalogue catalogue;
	const struct wb_idb_catalogue_aside *aside;
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	enum wb_idb_result result;
	uint64_t number;
	uint64_t checksum;
	size_t i;
	size_t j;
	int found;
	int expired;
	int error;

	/* Only by a C that may be trusted: every C of the hash reads right, and one of the key is there. */
	wb_idb_catalogue_init(&catalogue);
	found = 0;
	number = 0;
	checksum = 0;
	result = wb_idb_repair_sole_catalogue(io, h, site, &catalogue, &number, &checksum, &found);
	if (result != WB_IDB_OK || found == 0) {
		wb_idb_catalogue_release(&catalogue);
		return;
	}

	/*
	 * Each database set aside that is older than the days kept (one of a day
	 * after today is not): its records, M first, after a later write.
	 */
	for (i = 0; i < catalogue.aside.count; i++) {
		aside = wb_vector_at(&catalogue.aside, i);
		expired = wb_idb_ledger_expired(aside->day, day);
		if (expired == 0)
			continue;
		wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
		error = wb_idb_repair_record_names(io, h, aside->k, aside->number, "bdae", &names);
		for (j = 0; error == 0 && j < names.count; j++) {
			entry = wb_vector_at(&names, j);
			wb_idb_io_remove_later(io, entry->text);
		}
		wb_vector_release(&names);
	}
	wb_idb_catalogue_release(&catalogue);
}

/*
 * Tells whether a database set aside is older than the days it is kept.
 */
int
wb_idb_ledger_expired(
	uint32_t aside,
	uint32_t today)
{
	/* One set aside today or later (a clock that went back) is not old. */
	if (today <= aside)
		return 0;

	/* Older than the days kept: aside + days < today. */
	return today - aside > WB_IDB_LEDGER_ASIDE_DAYS;
}

/*
 * Tells whether a database still has a record.
 */
int
wb_idb_ledger_has_record(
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
