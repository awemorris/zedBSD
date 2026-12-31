/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sites of the IndexedDB engine (storage/indexed-site.h).
 *
 * A site holds its catalogue in memory and the databases it opened or has to
 * take away.  The disk is changed in one order only: a database is listed
 * after its M was written; it is deleted by removing its M, then writing C,
 * then removing the rest.  A change of C is made in memory first and written
 * at once; when a write of a creation fails, the database never joins the
 * list, and every other change stays and is written again.
 *
 * The catalogue is read from disk here.  Before the first site of a hash is
 * opened, the records no catalogue names are swept, and a storage key that has
 * no catalogue of its own has one rebuilt from its manifests
 * (storage/indexed-repair.h).
 */

#include "storage/indexed-site.h"

#include "storage/indexed-checkpoint.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-log.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-ledger.h"
#include "storage/indexed-name.h"
#include "storage/indexed-repair.h"
#include "storage/indexed-room.h"
#include "storage/indexed-table.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes a database's use must change by before the catalogue is written again for it. */
#define SITE_USED_STEP		(1024UL * 1024UL)

/* The milliseconds of one day. */
#define SITE_DAY_MS		86400000U

/* The most numbers drawn for a K that no record uses. */
#define SITE_K_TRIES		8U

/* One database a site holds in memory, or one it still has to take away. */
struct site_database {
	struct site_database *next;
	struct wb_idb_database *database;	/* NULL: only to be taken away */
	uint64_t number;
	uint64_t generation;			/* of the manifest its bytes were counted from */
	uint64_t noted;				/* the counted bytes when the list's used was last looked at */
	unsigned uses;
	int pending;				/* made by wb_idb_site_new, not listed yet */
	int gone;				/* deleted, set aside or failed: not found by name */
	int doomed;				/* its M has to be removed before anything else is done */
	int listed;				/* doomed, and the catalogue on the disk may list it */
};

/* One site. */
struct wb_idb_site {
	struct wb_idb_site *next;
	struct wb_idb_store *store;
	struct wb_idb_catalogue catalogue;	/* its site is the storage key; k is 0 until a first database */
	uint64_t h;
	int number;				/* the collision number of its C */
	int written;				/* a C of that number is on the disk */
	int over;				/* the collision number of a damaged C the first write goes over, -1 for none */
	uint64_t checksum;			/* of that C */
	int dirty;				/* the C has to be written again */
	int aside_pending;			/* because a database was set aside: nothing is opened before */
	uint64_t again;				/* when to try the C or a doomed M again */
	struct wb_vector unloaded;		/* struct site_unloaded: what databases that left memory take */
	struct wb_idb_room room;		/* the bytes it keeps, against its limit */
	struct site_database *databases;
};

/*
 * What a database that left memory took, which the site counts until it is
 * read again; the list's used, as C holds it, may be less than
 * SITE_USED_STEP off.
 */
struct site_unloaded {
	uint64_t number;
	uint64_t used;
};

/* The sites of an instance. */
struct wb_idb_store {
	struct wb_idb_io *io;			/* NULL: memory only */
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_site *sites;
	struct wb_vector swept;			/* uint64_t: each H whose records no catalogue lists were swept */
	struct wb_idb_budget budget;		/* what every site takes together and may take */
	struct wb_idb_ledger ledger;		/* the sites on disk not in memory */
	uint64_t site_limit;			/* of a site on disk, unless it keeps more */
	int limits_ready;			/* the ledger was read and the limits decided */
};

/* A database set aside that making room may remove; site is NULL for one of a site not read, at row of the ledger. */
struct site_room_aside {
	struct wb_idb_site *site;
	size_t row;
	uint64_t h;
	uint64_t k;
	uint64_t number;
	uint64_t used;
	uint32_t day;
	int used_known;
	int done;
};

/* A site not read that making room may remove, by its row of the ledger. */
struct site_room_row {
	size_t row;
	uint32_t day;
	int done;
};

/* A catalogue read from the disk that is of the site's storage key. */
struct site_found {
	struct wb_idb_catalogue catalogue;
	uint64_t number;			/* the collision number of its name */
	uint64_t checksum;
};

static enum wb_idb_result site_limits(struct wb_idb_store *store);
static void site_counted(struct wb_idb_site *site);
static int site_key_form(const unsigned char *key, size_t length);
static int site_key_part(const unsigned char *bytes, size_t length);
static struct wb_idb_site *site_find(struct wb_idb_store *store, const unsigned char *key, size_t length);
static void site_free(struct wb_idb_site *site);
static enum wb_idb_result site_sweep(struct wb_idb_store *store, uint64_t h);
static enum wb_idb_result site_load(struct wb_idb_site *site);
static void site_room_refresh(struct wb_idb_store *store);
static void site_room_row_set(struct wb_idb_store *store, struct wb_idb_ledger_site *row, uint64_t used);
static int site_room_enough(const struct wb_idb_store *store, uint64_t before, uint64_t bytes);
static enum wb_idb_result site_room_asides(struct wb_idb_store *store, uint64_t before, uint64_t bytes, int used_known);
static enum wb_idb_result site_room_gather(struct wb_idb_store *store, struct wb_vector *asides, int used_known);
static enum wb_idb_result site_room_gather_one(struct wb_idb_store *store, struct wb_vector *asides, struct wb_idb_site *site, size_t row, uint64_t h, const struct wb_idb_catalogue *catalogue, int used_known);
static enum wb_idb_result site_room_drop_aside(struct wb_idb_store *store, const struct site_room_aside *aside);
static enum wb_idb_result site_room_ownerless(struct wb_idb_store *store);
static enum wb_idb_result site_room_ownerless_hash(struct wb_idb_store *store, uint64_t h);
static enum wb_idb_result site_room_leave_memory(struct wb_idb_store *store, const struct wb_idb_site *keep);
static enum wb_idb_result site_room_sites(struct wb_idb_store *store, const struct wb_idb_site *keep, uint64_t before, uint64_t bytes);
static enum wb_idb_result site_room_evict(struct wb_idb_store *store, size_t index);
static enum wb_idb_result site_room_names(struct wb_idb_store *store, uint64_t h, const struct wb_idb_catalogue *catalogue, struct wb_vector *names);
static void site_room_remove(struct wb_idb_io *io, const struct wb_vector *names, int later);
static int site_in_memory_database(const struct wb_idb_site *site, uint64_t number);
static void site_forget_aside(struct wb_idb_site *site);
static void site_expire(struct wb_idb_site *site);
static enum wb_idb_result site_read_catalogues(struct wb_idb_site *site, struct wb_vector *found, int *stopped);
static enum wb_idb_result site_rebuild(struct wb_idb_site *site);
static enum wb_idb_repair_read site_read_manifest(struct wb_idb_site *site, uint64_t number, struct wb_idb_manifest *manifest);
static enum wb_idb_result site_take_catalogues(struct wb_idb_site *site, struct wb_vector *found);
static enum wb_idb_result site_merge_same(struct wb_idb_site *site, struct wb_idb_catalogue *other);
static enum wb_idb_result site_merge_older(struct wb_idb_site *site, struct wb_idb_catalogue *other);
static enum wb_idb_result site_merge_database(struct wb_idb_site *site, uint64_t number, const struct wb_units *name, uint64_t used);
static enum wb_idb_result site_merge_named(struct wb_idb_site *site, uint64_t number, const struct wb_units *name, uint64_t used);
static enum wb_idb_result site_unlisted(struct wb_idb_site *site);
static enum wb_idb_result site_unlisted_numbers(struct wb_idb_site *site, struct wb_vector *numbers);
static int site_noted_aside(const struct wb_idb_site *site, uint64_t number);
static void site_remove_records(struct wb_idb_site *site, uint64_t number, int later, int manifest);
static int site_name_listed(struct wb_idb_io *io, const char *name);
static void site_record_name(const struct wb_idb_site *site, char kind, uint64_t number, char *out);
static int site_over_number(const struct wb_idb_site *site);
static enum wb_idb_result site_write_catalogue(struct wb_idb_site *site);
static void site_dirty(struct wb_idb_site *site);
static uint32_t site_day(const struct wb_idb_site *site);
static enum wb_idb_result site_settle(struct wb_idb_site *site);
static enum wb_idb_result site_finish_doomed(struct wb_idb_site *site, struct site_database *entry);
static void site_doom(struct wb_idb_site *site, struct site_database *entry, int listed);
static enum wb_idb_result site_open_listed(struct wb_idb_site *site, const struct wb_idb_catalogue_database *listed, struct wb_idb_database **database, int *present);
static const struct wb_idb_catalogue_database *site_listed(const struct wb_idb_site *site, const struct wb_units *name);
static struct wb_idb_catalogue_database *site_listed_number(const struct wb_idb_site *site, uint64_t number);
static int site_units_equal(const struct wb_units *left, const struct wb_units *right);
static struct site_database *site_entry(struct wb_idb_site *site, const struct wb_idb_database *database);
static struct site_database *site_live(struct wb_idb_site *site, uint64_t number);
static int site_pending_named(const struct wb_idb_site *site, const struct wb_units *name);
static struct site_database *site_add_entry(struct wb_idb_site *site, uint64_t number);
static void site_drop_entry(struct wb_idb_site *site, struct site_database *entry);
static enum wb_idb_result site_choose_k(struct wb_idb_site *site);
static enum wb_idb_result site_aside(struct wb_idb_site *site, uint64_t number, int used_known, uint64_t used);
static uint64_t site_disk_used(struct wb_idb_site *site, uint64_t number, int *known);
static void site_tend(struct wb_idb_site *site, struct site_database *entry);
static void site_release(struct wb_idb_site *site);
static int site_releasable(const struct site_database *entry);
static void site_recount(struct wb_idb_site *site);
static void site_count_database(struct wb_idb_site *site, struct wb_idb_database *database);
static void site_note_used(struct wb_idb_site *site, struct wb_idb_catalogue_database *listed, uint64_t used);
static void site_unload(struct wb_idb_site *site, const struct site_database *entry);
static struct site_unloaded *site_unloaded_find(const struct wb_idb_site *site, uint64_t number);

/*
 * Makes the sites of an instance.
 */
int
wb_idb_store_open(
	struct wb_storage_queue *queue,
	const struct wb_idb_io_calls *calls,
	struct wb_idb_store **store)
{
	struct wb_idb_store *made;
	int result;

	/* Refuses a missing place for it. */
	if (store == NULL)
		return WB_IDB_FAILED;
	*store = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	wb_vector_init(&made->swept, sizeof(uint64_t));
	wb_vector_init(&made->ledger.sites, sizeof(struct wb_idb_ledger_site));
	made->budget.limit = UINT64_MAX;

	/* Without a queue everything stays in memory. */
	if (queue != NULL) {
		result = wb_idb_io_open(queue, calls, &made->io);
		if (result == WB_IDB_OK)
			result = wb_idb_leaf_cache_open(made->io, WB_IDB_LEAF_CACHE_BYTES, &made->cache);
		if (result != WB_IDB_OK) {
			wb_idb_store_close(made);
			return result;
		}
	}

	/* Succeeded: it holds no site yet. */
	*store = made;
	return WB_IDB_OK;
}

/*
 * Goes on with everything that waits.
 */
void
wb_idb_store_run(
	struct wb_idb_store *store)
{
	struct wb_idb_site *site;
	struct site_database *entry;
	enum wb_idb_result result;
	uint64_t now;

	/* A missing store has nothing to do. */
	if (store == NULL)
		return;

	/* What the storage thread finished first. */
	if (store->io != NULL)
		wb_idb_io_pump(store->io);

	/* Each site's databases, then what it has to take away or write again, then what can leave memory. */
	for (site = store->sites; site != NULL; site = site->next) {
		for (entry = site->databases; entry != NULL; entry = entry->next) {
			if (store->io != NULL && entry->database != NULL)
				wb_idb_database_run(entry->database);
			site_tend(site, entry);
		}
		if (store->io != NULL) {
			now = wb_idb_io_now_ms(store->io);
			for (entry = site->databases; entry != NULL; entry = entry->next) {
				if (entry->doomed != 0 && now >= site->again)
					(void)site_finish_doomed(site, entry);
			}
			if (site->dirty != 0 && now >= site->again) {
				result = site_write_catalogue(site);
				if (result != WB_IDB_OK)
					site->again = now + WB_IDB_SITE_AGAIN_MS;
			}
		}
		site_release(site);
	}
}

/*
 * How long until the store has something to do by itself.
 */
uint32_t
wb_idb_store_wait_ms(
	struct wb_idb_store *store)
{
	struct wb_idb_site *site;
	struct site_database *entry;
	struct wb_idb_database *database;
	uint32_t wait;
	uint32_t own;
	uint64_t now;
	int waits;
	int may;

	/* A store in memory does nothing by itself. */
	if (store == NULL || store->io == NULL)
		return UINT32_MAX;
	wait = wb_idb_io_wait_ms(store->io);
	now = wb_idb_io_now_ms(store->io);

	/* The retries of each site, and the databases that still have work. */
	for (site = store->sites; site != NULL; site = site->next) {
		waits = site->dirty;
		for (entry = site->databases; entry != NULL; entry = entry->next) {
			if (entry->doomed != 0)
				waits = 1;
			may = site_releasable(entry);
			if (may != 0)
				wait = 0;
			database = entry->database;
			if (database == NULL)
				continue;
			if (database->checkpoint == NULL && database->upgrade == NULL && (entry->gone != 0 || entry->pending != 0))
				continue;
			own = wb_idb_database_wait_ms(database);
			if (own < wait)
				wait = own;
		}
		if (waits == 0)
			continue;
		own = 0;
		if (site->again > now)
			own = (uint32_t)(site->again - now);
		if (own < wait)
			wait = own;
	}

	/* Succeeded: the soonest of them. */
	return wait;
}

/*
 * Frees every site and database and the layer under them.
 */
void
wb_idb_store_close(
	struct wb_idb_store *store)
{
	struct wb_idb_site *site;
	struct wb_idb_site *next;

	/* A missing store holds nothing. */
	if (store == NULL)
		return;

	/* The databases go before the layer they read and write through. */
	for (site = store->sites; site != NULL; site = next) {
		next = site->next;
		site_free(site);
	}
	wb_idb_leaf_cache_close(store->cache);
	wb_idb_io_close(store->io);
	wb_vector_release(&store->swept);
	wb_idb_ledger_release(&store->ledger);
	free(store);
}

/*
 * Gives the site of a storage key, reading it the first time.
 */
enum wb_idb_result
wb_idb_site_open(
	struct wb_idb_store *store,
	const unsigned char *key,
	size_t length,
	struct wb_idb_site **site)
{
	struct wb_idb_site *made;
	enum wb_idb_result result;
	int form;
	int error;

	/* Refuses missing arguments and, on disk, a key that is not of a stored form. */
	if (site == NULL)
		return WB_IDB_FAILED;
	*site = NULL;
	if (store == NULL || key == NULL || length == 0)
		return WB_IDB_FAILED;
	if (store->io != NULL) {
		form = site_key_form(key, length);
		if (form == 0)
			return WB_IDB_FAILED;
	}

	/* One already there; a set-aside it has to write is tried first. */
	made = site_find(store, key, length);
	if (made != NULL) {
		if (made->aside_pending != 0) {
			result = site_write_catalogue(made);
			if (result != WB_IDB_OK)
				return WB_IDB_STOPPED;
		}
		*site = made;
		return WB_IDB_OK;
	}

	/* The first site on disk decides the limits, before anything of any site is changed. */
	if (store->io != NULL && store->limits_ready == 0) {
		result = site_limits(store);
		if (result != WB_IDB_OK)
			return result;
	}

	/* A new one, with its key. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->store = store;
	made->number = -1;
	made->over = -1;
	made->room.budget = &store->budget;
	made->room.limit = store->site_limit;
	if (store->io == NULL)
		made->room.limit = WB_IDB_ROOM_MEMORY_SITE_MAX;
	wb_vector_init(&made->unloaded, sizeof(struct site_unloaded));
	wb_idb_catalogue_init(&made->catalogue);
	error = wb_buffer_append(&made->catalogue.site, key, length);
	if (error != 0) {
		site_free(made);
		return WB_IDB_NO_MEMORY;
	}

	/* On disk, what its catalogue says, the sweep of its hash done first. */
	if (store->io != NULL) {
		made->h = wb_idb_io_hash(store->io, key, length);
		result = site_sweep(store, made->h);
		if (result == WB_IDB_OK)
			result = site_load(made);
		if (result != WB_IDB_OK) {
			site_free(made);
			return result;
		}
		site_counted(made);
	}
	made->next = store->sites;
	store->sites = made;

	/* A set-aside that is not written yet holds it back. */
	if (made->aside_pending != 0)
		return WB_IDB_STOPPED;

	/* Succeeded: the site is open. */
	*site = made;
	return WB_IDB_OK;
}

/*
 * Opens the database of a name.
 */
enum wb_idb_result
wb_idb_site_database(
	struct wb_idb_site *site,
	const struct wb_units *name,
	struct wb_idb_database **database,
	int *present)
{
	const struct wb_idb_catalogue_database *listed;
	struct site_database *entry;
	enum wb_idb_result result;

	/* Refuses missing arguments; what was left unfinished comes first. */
	if (database != NULL)
		*database = NULL;
	if (present != NULL)
		*present = 0;
	if (site == NULL || name == NULL || database == NULL || present == NULL)
		return WB_IDB_FAILED;
	result = site_settle(site);
	if (result != WB_IDB_OK)
		return result;

	/* A name the site does not list has no database. */
	listed = site_listed(site, name);
	if (listed == NULL)
		return WB_IDB_OK;

	/* One already in memory; a damaged one is set aside, and the name has none. */
	entry = site_live(site, listed->number);
	if (entry != NULL && entry->database->lost != 0 && site->store->io != NULL) {
		result = wb_idb_site_set_aside(site, entry->database);
		return result;
	}
	if (entry != NULL) {
		entry->uses++;
		*database = entry->database;
		*present = 1;
		return WB_IDB_OK;
	}
	if (site->store->io == NULL)
		return WB_IDB_OK;

	/* Otherwise it is read. */
	result = site_open_listed(site, listed, database, present);

	/* Succeeded or failed, as the read said. */
	return result;
}

/*
 * Gives back a use of a database.
 */
void
wb_idb_site_leave(
	struct wb_idb_site *site,
	struct wb_idb_database *database)
{
	struct site_database *entry;

	/* Only a database of the site. */
	if (site == NULL || database == NULL)
		return;
	entry = site_entry(site, database);
	if (entry == NULL)
		return;

	/* One use less; a last one may start a checkpoint.  It leaves memory when the store runs. */
	if (entry->uses > 0)
		entry->uses--;
	site_tend(site, entry);
}

/*
 * Makes a new database at version 0.
 */
enum wb_idb_result
wb_idb_site_new(
	struct wb_idb_site *site,
	const struct wb_units *name,
	struct wb_idb_database **database)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_idb_catalogue *catalogue;
	struct site_database *entry;
	struct wb_idb_name record;
	enum wb_idb_result result;
	int pending;

	/* Refuses missing arguments; what was left unfinished comes first. */
	if (database != NULL)
		*database = NULL;
	if (site == NULL || name == NULL || database == NULL)
		return WB_IDB_FAILED;
	result = site_settle(site);
	if (result != WB_IDB_OK)
		return result;

	/* The name must be free. */
	listed = site_listed(site, name);
	pending = site_pending_named(site, name);
	if (listed != NULL || pending != 0)
		return WB_IDB_EXISTS;

	/* The first database of a site on disk needs its K. */
	catalogue = &site->catalogue;
	if (site->store->io != NULL && catalogue->k == 0) {
		result = site_choose_k(site);
		if (result != WB_IDB_OK)
			return result;
	}

	/* A number never given before. */
	entry = site_add_entry(site, catalogue->next == 0 ? 1U : catalogue->next);
	if (entry == NULL)
		return WB_IDB_NO_MEMORY;
	catalogue->next = entry->number + 1U;
	memset(&record, 0, sizeof(record));
	record.kind = 'b';
	record.h = site->h;
	record.k = catalogue->k;
	record.database = entry->number;
	result = wb_idb_database_new(site->store->io, site->store->cache, &record, catalogue->made, &catalogue->site, name, &entry->database);
	if (result != WB_IDB_OK) {
		site_drop_entry(site, entry);
		return result;
	}

	/* Succeeded: it is the caller's, and not listed before it is written. */
	entry->pending = 1;
	entry->uses = 1;
	entry->database->room = &site->room;
	site_count_database(site, entry->database);
	*database = entry->database;
	return WB_IDB_OK;
}

/*
 * Takes how the first change of version of a new database went.
 */
enum wb_idb_result
wb_idb_site_created(
	struct wb_idb_site *site,
	struct wb_idb_database *database,
	enum wb_idb_result result)
{
	struct site_database *entry;
	const struct wb_units *name;
	enum wb_idb_result written;
	uint64_t used;
	int error;

	/* Only a database wb_idb_site_new made and that was not answered yet. */
	if (site == NULL || database == NULL)
		return WB_IDB_FAILED;
	entry = site_entry(site, database);
	if (entry == NULL || entry->pending == 0)
		return WB_IDB_FAILED;
	entry->pending = 0;
	name = &database->manifest.name;

	/* In memory the list is all there is. */
	if (site->store->io == NULL) {
		if (result != WB_IDB_OK) {
			entry->gone = 1;
			site_recount(site);
			return result;
		}
		error = wb_idb_catalogue_add(&site->catalogue, entry->number, name->data, name->length, 0);
		if (error != 0) {
			entry->gone = 1;
			site_recount(site);
			return WB_IDB_NO_MEMORY;
		}
		site_count_database(site, database);
		return WB_IDB_OK;
	}

	/* A change that failed takes the database away. */
	if (result != WB_IDB_OK) {
		site_doom(site, entry, 0);
		site_recount(site);
		return result;
	}

	/* It joins the list, and the list is written. */
	used = wb_idb_database_used(database);
	error = wb_idb_catalogue_add(&site->catalogue, entry->number, name->data, name->length, used);
	if (error != 0) {
		site_doom(site, entry, 0);
		site_recount(site);
		return error == ENOMEM ? WB_IDB_NO_MEMORY : WB_IDB_FAILED;
	}
	site->catalogue.day = site_day(site);
	written = site_write_catalogue(site);
	if (written != WB_IDB_OK) {
		wb_idb_catalogue_remove(&site->catalogue, entry->number);
		site_doom(site, entry, 0);
		site_recount(site);
		return written == WB_IDB_NO_MEMORY ? WB_IDB_NO_MEMORY : WB_IDB_FAILED;
	}
	entry->generation = database->manifest.generation;
	site_count_database(site, database);

	/* Succeeded: the database is made. */
	return WB_IDB_OK;
}

/*
 * Deletes the database of a name.
 */
enum wb_idb_result
wb_idb_site_remove(
	struct wb_idb_site *site,
	const struct wb_units *name)
{
	const struct wb_idb_catalogue_database *listed;
	struct site_database *entry;
	char manifest[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	uint64_t number;
	int present;

	/* Refuses missing arguments; what was left unfinished comes first. */
	if (site == NULL || name == NULL)
		return WB_IDB_FAILED;
	result = site_settle(site);
	if (result != WB_IDB_OK)
		return result;

	/* A name the site does not list is deleted already. */
	listed = site_listed(site, name);
	if (listed == NULL)
		return WB_IDB_OK;
	number = listed->number;
	entry = site_live(site, number);

	/* In memory, leaving the list is all there is. */
	if (site->store->io == NULL) {
		wb_idb_catalogue_remove(&site->catalogue, number);
		if (entry != NULL)
			entry->gone = 1;
		site_recount(site);
		return WB_IDB_OK;
	}

	/* A place to remember a remove of M that fails is made before anything changes. */
	if (entry == NULL) {
		entry = site_add_entry(site, number);
		if (entry == NULL)
			return WB_IDB_NO_MEMORY;
	}

	/* The delete never goes back: the list loses it, and no M of it is written again. */
	wb_idb_catalogue_remove(&site->catalogue, number);
	entry->gone = 1;
	if (entry->database != NULL)
		entry->database->removed = 1;
	site_recount(site);

	/* M first, when it may be on the disk. */
	site_record_name(site, 'b', number, manifest);
	present = site_name_listed(site->store->io, manifest);
	if (present != 0) {
		result = wb_idb_io_remove_now(site->store->io, manifest);
		if (result != WB_IDB_OK) {
			entry->doomed = 1;
			entry->listed = 1;
			site->again = wb_idb_io_now_ms(site->store->io) + WB_IDB_SITE_AGAIN_MS;
			return WB_IDB_FAILED;
		}
	}

	/* Then C; when it cannot be written, the rest goes first to make room, and C is tried once more. */
	result = site_write_catalogue(site);
	if (result != WB_IDB_OK) {
		site_remove_records(site, number, 0, 0);
		result = site_write_catalogue(site);
		if (result != WB_IDB_OK) {
			site_dirty(site);
			site->again += WB_IDB_SITE_AGAIN_MS;
			return WB_IDB_FAILED;
		}
		return WB_IDB_OK;
	}
	site_remove_records(site, number, 0, 0);

	/* Succeeded: the database is gone. */
	return WB_IDB_OK;
}

/*
 * Sets a damaged database aside.
 */
enum wb_idb_result
wb_idb_site_set_aside(
	struct wb_idb_site *site,
	struct wb_idb_database *database)
{
	struct site_database *entry;
	enum wb_idb_result result;
	uint64_t used;

	/* Only a listed database of the site, once. */
	if (site == NULL || database == NULL)
		return WB_IDB_FAILED;
	entry = site_entry(site, database);
	if (entry == NULL || entry->pending != 0)
		return WB_IDB_FAILED;
	if (entry->gone != 0)
		return WB_IDB_OK;

	/* In memory, leaving the list is all there is. */
	if (site->store->io == NULL) {
		wb_idb_catalogue_remove(&site->catalogue, entry->number);
		entry->gone = 1;
		site_recount(site);
		return WB_IDB_OK;
	}

	/* Its manifest was read, so its bytes are known. */
	used = wb_idb_database_used(database);
	result = site_aside(site, entry->number, 1, used);
	if (result != WB_IDB_NO_MEMORY)
		entry->gone = 1;
	site_recount(site);

	/* Succeeded or failed, as the catalogue said. */
	return result;
}

/*
 * Gives the number of databases a site lists.
 */
size_t
wb_idb_site_count(
	const struct wb_idb_site *site)
{
	/* A missing site lists none. */
	if (site == NULL)
		return 0;
	return site->catalogue.databases.count;
}

/*
 * Gives one of the databases a site lists.
 */
const struct wb_idb_catalogue_database *
wb_idb_site_at(
	const struct wb_idb_site *site,
	size_t index)
{
	const struct wb_idb_catalogue_database *database;

	/* Past the end there is none. */
	if (site == NULL || index >= site->catalogue.databases.count)
		return NULL;
	database = wb_vector_at(&site->catalogue.databases, index);
	return database;
}

/*
 * Makes room in a store on disk.
 */
uint64_t
wb_idb_store_make_room(
	struct wb_idb_store *store,
	const struct wb_idb_site *keep,
	uint64_t bytes,
	int sites)
{
	enum wb_idb_result result;
	uint64_t before;
	uint64_t used;
	int ready;
	int enough;

	/* Only a store on disk that has read its ledger, and only when something is asked. */
	if (store == NULL || store->io == NULL || store->limits_ready == 0 || bytes == 0)
		return 0;
	ready = wb_idb_io_ready(store->io);
	if (ready != WB_IDB_OK)
		return 0;
	store->budget.short_by = 0;

	/*
	 * What the counts still hold of records that are gone already (those the
	 * 30 days removed) is taken out first: it is free without removing
	 * anything.  A count that went up is not ours to free.
	 */
	before = store->budget.used;
	site_room_refresh(store);
	if (store->budget.used > before)
		before = store->budget.used;

	/*
	 * A full disk first loses all that no count holds: set-asides of unknown
	 * bytes, then the records of damaged K's no one owns.
	 */
	result = WB_IDB_OK;
	if (bytes == WB_IDB_SITE_ALL_ROOM) {
		result = site_room_asides(store, before, bytes, 0);
		if (result == WB_IDB_OK)
			result = site_room_ownerless(store);
	}

	/* The set-asides of known bytes, the oldest first. */
	if (result == WB_IDB_OK)
		result = site_room_asides(store, before, bytes, 1);

	/*
	 * Whole sites, when asked and the limit was not held up to what they have.
	 * Sites with no database open leave memory first; what that changes in the
	 * count is not freed.
	 */
	enough = site_room_enough(store, before, bytes);
	if (result == WB_IDB_OK && sites != 0 && store->budget.held_down == 0 && enough == 0) {
		used = store->budget.used;
		result = site_room_leave_memory(store, keep);
		before = wb_idb_room_less(wb_idb_room_add(before, store->budget.used), used);
		if (result == WB_IDB_OK)
			(void)site_room_sites(store, keep, before, bytes);
	}

	/* Succeeded: what was freed, also when memory ran out on the way. */
	return wb_idb_room_less(before, store->budget.used);
}

/*
 * Gives what the last refusal for the whole limit lacked.
 */
uint64_t
wb_idb_store_short_by(
	const struct wb_idb_store *store)
{
	/* A missing store lacks nothing. */
	if (store == NULL)
		return 0;
	return store->budget.short_by;
}

/*
 * Forgets what the last refusal for the whole limit lacked.
 */
void
wb_idb_store_short_reset(
	struct wb_idb_store *store)
{
	/* A missing store has nothing to forget. */
	if (store != NULL)
		store->budget.short_by = 0;
}

/*
 * Gives what a storage key uses and may use, reading no site.
 */
enum wb_idb_result
wb_idb_store_estimate(
	struct wb_idb_store *store,
	const unsigned char *key,
	size_t length,
	uint64_t *usage,
	uint64_t *quota)
{
	const struct wb_idb_ledger_site *row;
	struct wb_idb_site *site;
	enum wb_idb_result result;
	uint64_t used;
	size_t i;
	int form;
	int same;

	/* Refuses missing arguments and, on disk, a key that is not of a stored form. */
	if (usage == NULL || quota == NULL)
		return WB_IDB_FAILED;
	*usage = 0;
	*quota = 0;
	if (store == NULL || key == NULL || length == 0)
		return WB_IDB_FAILED;
	if (store->io != NULL) {
		form = site_key_form(key, length);
		if (form == 0)
			return WB_IDB_FAILED;
	}

	/* The limits are decided as for the first site: from the catalogues alone. */
	if (store->io != NULL && store->limits_ready == 0) {
		result = site_limits(store);
		if (result != WB_IDB_OK)
			return result;
	}

	/* A site in memory counts itself, writes not committed included. */
	site = site_find(store, key, length);
	if (site != NULL) {
		*usage = wb_idb_room_add(site->room.settled, site->room.open);
		*quota = site->room.limit;
		return WB_IDB_OK;
	}

	/* A store in memory has nothing of a site it has not made. */
	if (store->io == NULL) {
		*quota = WB_IDB_ROOM_MEMORY_SITE_MAX;
		return WB_IDB_OK;
	}

	/* A site not read: what the ledger's rows of its key keep. */
	used = 0;
	for (i = 0; i < store->ledger.sites.count; i++) {
		row = wb_vector_at(&store->ledger.sites, i);
		if (row->key.length != length)
			continue;
		same = memcmp(row->key.data, key, length);
		if (same == 0)
			used = wb_idb_room_add(used, row->used);
	}
	*usage = used;
	*quota = store->site_limit;
	if (used > *quota)
		*quota = used;

	/* Succeeded: both are told. */
	return WB_IDB_OK;
}

/*
 * Counts again the sites in memory and the rows of the ledger that set
 * something aside, from what is on the disk now.  A row whose C may not be
 * trusted keeps its count.
 */
static void
site_room_refresh(
	struct wb_idb_store *store)
{
	struct wb_idb_site *site;
	struct wb_idb_ledger_site *row;
	struct wb_idb_catalogue catalogue;
	enum wb_idb_result result;
	uint64_t number;
	uint64_t checksum;
	uint64_t used;
	size_t i;
	int found;

	/* The sites in memory count their set-asides that still have a record. */
	for (site = store->sites; site != NULL; site = site->next)
		site_recount(site);

	/* The rows that set something aside. */
	for (i = 0; i < store->ledger.sites.count; i++) {
		row = wb_vector_at(&store->ledger.sites, i);
		if (row->asides == 0)
			continue;
		wb_idb_catalogue_init(&catalogue);
		found = 0;
		number = 0;
		checksum = 0;
		result = wb_idb_repair_sole_catalogue(store->io, row->h, &row->key, &catalogue, &number, &checksum, &found);
		if (result == WB_IDB_OK && found != 0) {
			used = wb_idb_ledger_catalogue_used(store->io, row->h, &catalogue);
			row->asides = catalogue.aside.count;
			site_room_row_set(store, row, used);
		}
		wb_idb_catalogue_release(&catalogue);
	}
}

/* Gives a row of the ledger a new count, in the ledger's sum and in the budget. */
static void
site_room_row_set(
	struct wb_idb_store *store,
	struct wb_idb_ledger_site *row,
	uint64_t used)
{
	uint64_t sum;

	/* The old count out, the new one in. */
	sum = wb_idb_room_add(wb_idb_room_less(store->ledger.used, row->used), used);
	store->ledger.used = sum;
	sum = wb_idb_room_add(wb_idb_room_less(store->budget.used, row->used), used);
	store->budget.used = sum;
	row->used = used;
}

/* Tells whether making room has freed what was asked; a full disk is never enough. */
static int
site_room_enough(
	const struct wb_idb_store *store,
	uint64_t before,
	uint64_t bytes)
{
	uint64_t freed;

	/* A full disk asks for all there is. */
	if (bytes == WB_IDB_SITE_ALL_ROOM)
		return 0;
	freed = wb_idb_room_less(before, store->budget.used);
	return freed >= bytes;
}

/*
 * Removes the databases set aside whose bytes are known (used_known) or not,
 * the oldest day first: with bytes known until enough is free, else all of
 * them.  Returns WB_IDB_OK or WB_IDB_NO_MEMORY.
 */
static enum wb_idb_result
site_room_asides(
	struct wb_idb_store *store,
	uint64_t before,
	uint64_t bytes,
	int used_known)
{
	struct wb_vector asides;
	struct site_room_aside *aside;
	struct site_room_aside *oldest;
	enum wb_idb_result result;
	size_t i;
	int enough;

	/* Every one is gathered before anything is removed. */
	wb_vector_init(&asides, sizeof(struct site_room_aside));
	result = site_room_gather(store, &asides, used_known);

	/* The oldest left, one at a time. */
	while (result == WB_IDB_OK) {
		enough = 0;
		if (used_known != 0)
			enough = site_room_enough(store, before, bytes);
		if (enough != 0)
			break;
		oldest = NULL;
		for (i = 0; i < asides.count; i++) {
			aside = wb_vector_at(&asides, i);
			if (aside->done != 0)
				continue;
			if (oldest == NULL || aside->day < oldest->day)
				oldest = aside;
		}
		if (oldest == NULL)
			break;
		oldest->done = 1;
		result = site_room_drop_aside(store, oldest);
	}
	wb_vector_release(&asides);

	/* Succeeded, or without memory. */
	return result;
}

/*
 * Gathers the databases set aside that making room may remove: of the sites
 * in memory whose C on the disk says they are aside, and of the sites not
 * read whose C may be trusted.
 */
static enum wb_idb_result
site_room_gather(
	struct wb_idb_store *store,
	struct wb_vector *asides,
	int used_known)
{
	struct wb_idb_site *site;
	struct wb_idb_ledger_site *row;
	struct wb_idb_catalogue catalogue;
	enum wb_idb_result result;
	uint64_t number;
	uint64_t checksum;
	size_t i;
	int found;

	/*
	 * A site in memory: its C must be on the disk and hold every set-aside
	 * memory holds, or a cut could bring back a database listed with its
	 * records gone.
	 */
	result = WB_IDB_OK;
	for (site = store->sites; result == WB_IDB_OK && site != NULL; site = site->next) {
		if (site->written == 0 || site->aside_pending != 0)
			continue;
		result = site_room_gather_one(store, asides, site, 0, site->h, &site->catalogue, used_known);
	}

	/* A site not read: the C on the disk, when it may be trusted. */
	for (i = 0; result == WB_IDB_OK && i < store->ledger.sites.count; i++) {
		row = wb_vector_at(&store->ledger.sites, i);
		if (row->asides == 0)
			continue;
		wb_idb_catalogue_init(&catalogue);
		found = 0;
		number = 0;
		checksum = 0;
		result = wb_idb_repair_sole_catalogue(store->io, row->h, &row->key, &catalogue, &number, &checksum, &found);
		if (result == WB_IDB_STOPPED)
			result = WB_IDB_OK;
		if (result == WB_IDB_OK && found != 0)
			result = site_room_gather_one(store, asides, NULL, i, row->h, &catalogue, used_known);
		wb_idb_catalogue_release(&catalogue);
	}

	/* Succeeded, or without memory. */
	return result;
}

/*
 * Adds the databases one catalogue sets aside, of the asked kind, that still
 * have a record and are in no memory: one a connection still holds is not
 * touched.
 */
static enum wb_idb_result
site_room_gather_one(
	struct wb_idb_store *store,
	struct wb_vector *asides,
	struct wb_idb_site *site,
	size_t row,
	uint64_t h,
	const struct wb_idb_catalogue *catalogue,
	int used_known)
{
	const struct wb_idb_catalogue_aside *one;
	struct site_room_aside aside;
	size_t i;
	int present;
	int held;
	int error;

	/* Each pair set aside. */
	for (i = 0; i < catalogue->aside.count; i++) {
		one = wb_vector_at(&catalogue->aside, i);
		if ((one->used_known != 0) != (used_known != 0))
			continue;
		present = wb_idb_ledger_has_record(store->io, h, one->k, one->number);
		if (present == 0)
			continue;
		held = 0;
		if (site != NULL && one->k == catalogue->k)
			held = site_in_memory_database(site, one->number);
		if (held != 0)
			continue;
		memset(&aside, 0, sizeof(aside));
		aside.site = site;
		aside.row = row;
		aside.h = h;
		aside.k = one->k;
		aside.number = one->number;
		aside.used = one->used;
		aside.day = one->day;
		aside.used_known = one->used_known;
		error = wb_vector_push(asides, &aside);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: they are gathered. */
	return WB_IDB_OK;
}

/*
 * Removes one database set aside: its M first, then its leaves, log records
 * and values, waiting for the removes.  Its pair stays in C until a read of
 * the site finds no record of it.  What is gone is taken out of the count.
 */
static enum wb_idb_result
site_room_drop_aside(
	struct wb_idb_store *store,
	const struct site_room_aside *aside)
{
	struct wb_idb_ledger_site *row;
	struct wb_vector names;
	uint64_t taken;
	int present;
	int error;

	/* The names of its records, all gathered before the first goes. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	error = wb_idb_repair_record_names(store->io, aside->h, aside->k, aside->number, "bdae", &names);
	if (error != 0) {
		wb_vector_release(&names);
		return WB_IDB_NO_MEMORY;
	}
	site_room_remove(store->io, &names, 0);
	wb_vector_release(&names);

	/* A record that could not be removed keeps the database counted. */
	present = wb_idb_ledger_has_record(store->io, aside->h, aside->k, aside->number);
	if (present != 0)
		return WB_IDB_OK;

	/* The count of its site, or of its row. */
	if (aside->site != NULL) {
		site_recount(aside->site);
		return WB_IDB_OK;
	}
	if (aside->used_known == 0)
		return WB_IDB_OK;
	row = wb_vector_at(&store->ledger.sites, aside->row);
	taken = aside->used;
	if (taken > row->used)
		taken = row->used;
	site_room_row_set(store, row, row->used - taken);

	/* Succeeded: it is gone. */
	return WB_IDB_OK;
}

/*
 * Removes the records of the damaged K's no one owns, hash by hash of the M
 * records on the disk.
 */
static enum wb_idb_result
site_room_ownerless(
	struct wb_idb_store *store)
{
	struct wb_vector names;
	struct wb_vector hashes;
	const struct wb_idb_repair_name *entry;
	const uint64_t *seen;
	struct wb_idb_name name;
	enum wb_idb_result result;
	size_t i;
	size_t j;
	int error;

	/* The hashes of the M records, each once, gathered before anything goes. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	wb_vector_init(&hashes, sizeof(uint64_t));
	result = WB_IDB_OK;
	error = wb_idb_repair_names(store->io, "b-", &names);
	if (error != 0)
		result = WB_IDB_NO_MEMORY;
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0)
			continue;
		for (j = 0; j < hashes.count; j++) {
			seen = wb_vector_at(&hashes, j);
			if (*seen == name.h)
				break;
		}
		if (j < hashes.count)
			continue;
		error = wb_vector_push(&hashes, &name.h);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	wb_vector_release(&names);

	/* Each hash. */
	for (i = 0; result == WB_IDB_OK && i < hashes.count; i++) {
		seen = wb_vector_at(&hashes, i);
		result = site_room_ownerless_hash(store, *seen);
		if (result == WB_IDB_STOPPED)
			result = WB_IDB_OK;
	}
	wb_vector_release(&hashes);

	/* Succeeded, or without memory. */
	return result;
}

/*
 * Removes the records of the damaged K's of one hash no one owns, the M
 * records first; a K a site in memory holds is not one of them.
 */
static enum wb_idb_result
site_room_ownerless_hash(
	struct wb_idb_store *store,
	uint64_t h)
{
	struct wb_vector ks;
	struct wb_vector names;
	const struct wb_idb_site *site;
	const struct wb_idb_catalogue_aside *aside;
	const uint64_t *k;
	enum wb_idb_result result;
	size_t i;
	size_t j;
	int held;
	int error;

	/* The K's the disk says no one owns. */
	wb_vector_init(&ks, sizeof(uint64_t));
	result = wb_idb_repair_ownerless(store->io, h, &ks);

	/* Each K that no site in memory has, whose C may not be written yet. */
	for (i = 0; result == WB_IDB_OK && i < ks.count; i++) {
		k = wb_vector_at(&ks, i);
		held = 0;
		for (site = store->sites; site != NULL; site = site->next) {
			if (site->catalogue.k == *k)
				held = 1;
			for (j = 0; j < site->catalogue.aside.count; j++) {
				aside = wb_vector_at(&site->catalogue.aside, j);
				if (aside->k == *k)
					held = 1;
			}
		}
		if (held != 0)
			continue;

		/* All its names, the M first, then the removes. */
		wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
		error = wb_idb_repair_record_names(store->io, h, *k, 0, "bdae", &names);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
		else
			site_room_remove(store->io, &names, 0);
		wb_vector_release(&names);
	}
	wb_vector_release(&ks);

	/* Succeeded, or failed as the reads said. */
	return result;
}

/*
 * Takes out of memory every site with no database in it, but keep, and puts a
 * row of its C into the ledger.  A site whose C is still to be written, or that
 * has a set-aside to write, stays.
 */
static enum wb_idb_result
site_room_leave_memory(
	struct wb_idb_store *store,
	const struct wb_idb_site *keep)
{
	struct wb_idb_site **place;
	struct wb_idb_site *site;
	struct wb_idb_site *other;
	struct wb_idb_ledger_site row;
	int error;

	/* Each site with nothing of it in memory. */
	place = &store->sites;
	while ((site = *place) != NULL) {
		if (site == keep || site->databases != NULL || site->dirty != 0 || site->aside_pending != 0) {
			place = &site->next;
			continue;
		}

		/* Its row, made whole before anything changes; a site with no C has nothing to count. */
		memset(&row, 0, sizeof(row));
		if (site->written != 0) {
			error = wb_buffer_append(&row.key, site->catalogue.site.data, site->catalogue.site.length);
			if (error == 0) {
				row.h = site->h;
				row.number = (uint64_t)site->number;
				row.day = site->catalogue.day;
				row.used = wb_idb_ledger_catalogue_used(store->io, site->h, &site->catalogue);
				row.asides = site->catalogue.aside.count;
				error = wb_vector_push(&store->ledger.sites, &row);
			}
			if (error != 0) {
				wb_buffer_release(&row.key);
				return WB_IDB_NO_MEMORY;
			}
		}

		/* The count of the site moves to its row. */
		wb_idb_room_settle(&site->room, 0);
		store->ledger.used = wb_idb_room_add(store->ledger.used, row.used);
		store->budget.used = wb_idb_room_add(store->budget.used, row.used);

		/* A site of the same hash must not write over its C any more. */
		for (other = store->sites; other != NULL; other = other->next) {
			if (other != site && other->h == site->h && site->written != 0 && other->over == site->number)
				other->over = -1;
		}
		*place = site->next;
		site_free(site);
	}

	/* Succeeded: every idle site left memory. */
	return WB_IDB_OK;
}

/*
 * Removes whole sites of the ledger, the one used longest ago first, until
 * enough is free; keep is never taken.  Returns WB_IDB_OK or
 * WB_IDB_NO_MEMORY.
 */
static enum wb_idb_result
site_room_sites(
	struct wb_idb_store *store,
	const struct wb_idb_site *keep,
	uint64_t before,
	uint64_t bytes)
{
	struct wb_vector rows;
	struct site_room_row candidate;
	struct site_room_row *one;
	struct site_room_row *oldest;
	const struct wb_idb_ledger_site *row;
	enum wb_idb_result result;
	size_t i;
	int same;
	int enough;
	int error;

	/* The rows that keep bytes, but keep's. */
	wb_vector_init(&rows, sizeof(struct site_room_row));
	result = WB_IDB_OK;
	for (i = 0; result == WB_IDB_OK && i < store->ledger.sites.count; i++) {
		row = wb_vector_at(&store->ledger.sites, i);
		if (row->used == 0)
			continue;
		same = 0;
		if (keep != NULL && keep->catalogue.site.length == row->key.length)
			same = memcmp(keep->catalogue.site.data, row->key.data, row->key.length) == 0;
		if (same != 0)
			continue;
		candidate.row = i;
		candidate.day = row->day;
		candidate.done = 0;
		error = wb_vector_push(&rows, &candidate);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}

	/* The oldest left, one at a time. */
	while (result == WB_IDB_OK) {
		enough = site_room_enough(store, before, bytes);
		if (enough != 0)
			break;
		oldest = NULL;
		for (i = 0; i < rows.count; i++) {
			one = wb_vector_at(&rows, i);
			if (one->done != 0)
				continue;
			if (oldest == NULL || one->day < oldest->day)
				oldest = one;
		}
		if (oldest == NULL)
			break;
		oldest->done = 1;
		result = site_room_evict(store, oldest->row);
	}
	wb_vector_release(&rows);

	/* Succeeded, or without memory. */
	return result;
}

/*
 * Removes one site not in memory, whole.  The order is what keeps a site whole
 * or empty through a cut:
 *
 *  1. Its C is read again and must be the only one of its storage key, with
 *     every C of its hash reading right; otherwise the site is left.
 *  2. The names of its records are gathered: those of its K, and of every pair
 *     C sets aside.
 *  3. C is written with no database and nothing set aside (K, the next number
 *     and the day as they were): the switch.  Should the write fail, C is read
 *     back, and only the new record there goes on, the removes then waiting
 *     for a later write; else nothing is removed.
 *  4. The M records first, then the leaves, log records and values.
 *  5. The empty C stays: removed, a rebuild from records left behind would
 *     bring back half of the site.
 *
 * Returns WB_IDB_OK (also when the site is left) or WB_IDB_NO_MEMORY.
 */
static enum wb_idb_result
site_room_evict(
	struct wb_idb_store *store,
	size_t index)
{
	struct wb_idb_ledger_site *row;
	struct wb_idb_catalogue catalogue;
	struct wb_idb_catalogue again;
	const struct wb_idb_catalogue_database *first;
	struct wb_idb_name record;
	struct wb_vector names;
	struct wb_buffer bytes;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	enum wb_idb_result written;
	enum wb_idb_repair_read read;
	uint64_t number;
	uint64_t checksum;
	uint64_t fresh;
	uint64_t read_checksum;
	int found;
	int later;
	int error;

	/* The C as it is on the disk now. */
	row = wb_vector_at(&store->ledger.sites, index);
	wb_idb_catalogue_init(&catalogue);
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	wb_buffer_init(&bytes);
	found = 0;
	number = 0;
	checksum = 0;
	result = wb_idb_repair_sole_catalogue(store->io, row->h, &row->key, &catalogue, &number, &checksum, &found);
	if (result == WB_IDB_STOPPED)
		result = WB_IDB_OK;
	if (result != WB_IDB_OK || found == 0)
		goto out;

	/* Every name, before anything is written. */
	result = site_room_names(store, row->h, &catalogue, &names);
	if (result != WB_IDB_OK)
		goto out;

	/* The empty C: no database and nothing set aside. */
	while (catalogue.databases.count > 0) {
		first = wb_vector_at(&catalogue.databases, 0);
		wb_idb_catalogue_remove(&catalogue, first->number);
	}
	catalogue.aside.count = 0;
	error = wb_idb_catalogue_write(&catalogue, &bytes);
	if (error == 0)
		error = wb_idb_record_checksum(bytes.data, bytes.length, &fresh);
	if (error != 0) {
		result = error == ENOMEM ? WB_IDB_NO_MEMORY : WB_IDB_OK;
		goto out;
	}
	memset(&record, 0, sizeof(record));
	record.kind = 'c';
	record.h = row->h;
	record.number = number;
	wb_idb_name_write(&record, name);

	/* The switch.  Not surely there, nothing of the site may go. */
	later = 0;
	written = wb_idb_io_write_now(store->io, name, bytes.data, bytes.length);
	if (written == WB_IDB_NO_MEMORY) {
		result = WB_IDB_NO_MEMORY;
		goto out;
	}
	if (written != WB_IDB_OK) {
		wb_idb_catalogue_init(&again);
		read_checksum = 0;
		read = wb_idb_repair_read_catalogue(store->io, name, &again, &read_checksum);
		wb_idb_catalogue_release(&again);
		if (read != WB_IDB_REPAIR_GOOD || read_checksum != fresh)
			goto out;
		later = 1;
	}

	/* The records go, the M first, and the site keeps nothing. */
	site_room_remove(store->io, &names, later);
	row->asides = 0;
	site_room_row_set(store, row, 0);
	wb_idb_io_note(store->io, WB_IDB_NOTE_EVICTED, &row->key, NULL);

out:
	wb_buffer_release(&bytes);
	wb_vector_release(&names);
	wb_idb_catalogue_release(&catalogue);

	/* Succeeded or without memory. */
	return result;
}

/* Names every record a site keeps: the M of its K and of its set-asides first, then all the rest. */
static enum wb_idb_result
site_room_names(
	struct wb_idb_store *store,
	uint64_t h,
	const struct wb_idb_catalogue *catalogue,
	struct wb_vector *names)
{
	static const char *const passes[] = { "b", "dae" };
	const struct wb_idb_catalogue_aside *aside;
	size_t pass;
	size_t i;
	int error;

	/* Its own K (every database of it), then the pairs set aside of other K's. */
	for (pass = 0; pass < sizeof(passes) / sizeof(passes[0]); pass++) {
		error = 0;
		if (catalogue->k != 0)
			error = wb_idb_repair_record_names(store->io, h, catalogue->k, 0, passes[pass], names);
		for (i = 0; error == 0 && i < catalogue->aside.count; i++) {
			aside = wb_vector_at(&catalogue->aside, i);
			if (aside->k == catalogue->k)
				continue;
			error = wb_idb_repair_record_names(store->io, h, aside->k, aside->number, passes[pass], names);
		}
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: all of them are named. */
	return WB_IDB_OK;
}

/*
 * Removes the records of the names in their order: now, the last one waited for
 * (which shows in the table of names what is gone), or once a later write
 * succeeded.
 */
static void
site_room_remove(
	struct wb_idb_io *io,
	const struct wb_vector *names,
	int later)
{
	const struct wb_idb_repair_name *entry;
	size_t i;

	/* Each in turn: the operations reach the disk in this order. */
	for (i = 0; i < names->count; i++) {
		entry = wb_vector_at(names, i);
		if (later != 0)
			wb_idb_io_remove_later(io, entry->text);
		else if (i + 1U < names->count)
			wb_idb_io_remove(io, entry->text);
		else
			(void)wb_idb_io_remove_now(io, entry->text);
	}
}

/* Tells whether a site holds the database of a number of its K in memory. */
static int
site_in_memory_database(
	const struct wb_idb_site *site,
	uint64_t number)
{
	const struct site_database *entry;

	/* Any entry that still has one. */
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->number == number && entry->database != NULL)
			return 1;
	}

	/* None. */
	return 0;
}

/*
 * Reads the ledger and decides the limits of a store on disk.  Returns
 * WB_IDB_OK, WB_IDB_NO_MEMORY or WB_IDB_STOPPED; the next open tries again.
 */
static enum wb_idb_result
site_limits(
	struct wb_idb_store *store)
{
	enum wb_idb_result result;
	uint64_t free_bytes;
	uint64_t start;
	uint64_t all;
	uint64_t share;
	uint64_t per_site;
	uint64_t wall;
	int held_down;
	int error;

	/* What every C says is kept. */
	result = wb_idb_ledger_read(store->io, &store->ledger);
	if (result != WB_IDB_OK)
		return result;
	start = store->ledger.used;

	/* What was set aside too long ago goes after a later write; none is removed before one succeeded. */
	wall = wb_idb_io_wall_ms(store->io);
	wb_idb_ledger_expire(&store->ledger, store->io, (uint32_t)(wall / SITE_DAY_MS));

	/* A fifth of the free space and the kept bytes, at most 4 GiB; an unknown free space gives 4 GiB. */
	all = WB_IDB_ROOM_ALL_MAX;
	free_bytes = 0;
	error = wb_idb_io_space(store->io, &free_bytes);
	if (error == 0) {
		share = wb_idb_room_add(free_bytes, start) / 5U;
		if (share < all)
			all = share;
	}

	/* Never below what is kept: a disk full today removes nothing. */
	held_down = 0;
	if (all < start) {
		all = start;
		held_down = 1;
	}

	/* A site's part. */
	per_site = all / 4U;
	if (per_site > WB_IDB_ROOM_SITE_MAX)
		per_site = WB_IDB_ROOM_SITE_MAX;

	/* The limits stay as they are until the store closes. */
	store->budget.used = start;
	store->budget.limit = all;
	store->budget.short_by = 0;
	store->budget.held_down = held_down;
	store->site_limit = per_site;
	store->limits_ready = 1;

	/* Succeeded: the store has its limits. */
	return WB_IDB_OK;
}

/*
 * Takes a site just read out of the ledger and counts it itself; its limit
 * rises to what it keeps already.
 */
static void
site_counted(
	struct wb_idb_site *site)
{
	struct wb_idb_store *store;
	uint64_t before;
	uint64_t taken;

	/* Its rows go out of the sum of the sites not read. */
	store = site->store;
	before = store->ledger.used;
	wb_idb_ledger_take(&store->ledger, site->catalogue.site.data, site->catalogue.site.length);
	taken = wb_idb_room_less(before, store->ledger.used);
	store->budget.used = wb_idb_room_less(store->budget.used, taken);

	/* Its own count comes in. */
	site_recount(site);
	if (site->room.settled > site->room.limit)
		site->room.limit = site->room.settled;
}

/* Tells whether a storage key is of the form of a stored one: one part, or two with one '^' between. */
static int
site_key_form(
	const unsigned char *key,
	size_t length)
{
	const unsigned char *caret;
	const unsigned char *second;
	size_t first;
	size_t rest;
	int own;
	int top;

	/* One part when there is no '^'. */
	caret = memchr(key, '^', length);
	if (caret == NULL) {
		own = site_key_part(key, length);
		return own;
	}

	/* Two parts, and no third. */
	first = (size_t)(caret - key);
	rest = length - first - 1U;
	second = memchr(caret + 1, '^', rest);
	if (second != NULL)
		return 0;
	own = site_key_part(key, first);
	top = site_key_part(caret + 1, rest);

	/* Both must be of the form. */
	return own != 0 && top != 0;
}

/* Tells whether a part of a storage key starts with one of the schemes a stored one may have. */
static int
site_key_part(
	const unsigned char *bytes,
	size_t length)
{
	static const char *const schemes[] = { "http://", "https://", "file://" };
	size_t scheme;
	size_t i;
	int compared;

	/* Each scheme in turn. */
	for (i = 0; i < sizeof(schemes) / sizeof(schemes[0]); i++) {
		scheme = strlen(schemes[i]);
		if (length < scheme)
			continue;
		compared = memcmp(bytes, schemes[i], scheme);
		if (compared == 0)
			return 1;
	}

	/* None of them. */
	return 0;
}

/* Finds the site of a storage key in memory. */
static struct wb_idb_site *
site_find(
	struct wb_idb_store *store,
	const unsigned char *key,
	size_t length)
{
	struct wb_idb_site *site;
	int compared;

	/* The key's bytes are what tells sites apart, never the hash. */
	for (site = store->sites; site != NULL; site = site->next) {
		if (site->catalogue.site.length != length)
			continue;
		compared = memcmp(site->catalogue.site.data, key, length);
		if (compared == 0)
			return site;
	}

	/* Not in memory. */
	return NULL;
}

/* Frees a site and its databases. */
static void
site_free(
	struct wb_idb_site *site)
{
	struct site_database *entry;
	struct site_database *next;

	/* Each database, then the catalogue. */
	for (entry = site->databases; entry != NULL; entry = next) {
		next = entry->next;
		wb_idb_database_free(entry->database);
		free(entry);
	}
	wb_idb_catalogue_release(&site->catalogue);
	wb_vector_release(&site->unloaded);
	free(site);
}

/* Sweeps the records of a hash no catalogue lists, once, before the first site of it is opened. */
static enum wb_idb_result
site_sweep(
	struct wb_idb_store *store,
	uint64_t h)
{
	const uint64_t *swept;
	enum wb_idb_result result;
	uint64_t wall;
	size_t i;
	int error;

	/* Done once: a later site of the hash may be making a database whose M is not written yet. */
	for (i = 0; i < store->swept.count; i++) {
		swept = wb_vector_at(&store->swept, i);
		if (*swept == h)
			return WB_IDB_OK;
	}

	/* The sweep, with today's day for what it sets aside. */
	wall = wb_idb_io_wall_ms(store->io);
	result = wb_idb_repair_sweep(store->io, h, (uint32_t)(wall / SITE_DAY_MS));
	if (result != WB_IDB_OK)
		return result;
	error = wb_vector_push(&store->swept, &h);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: the hash is swept. */
	return WB_IDB_OK;
}

/* Reads a site: its catalogues (rebuilt when it has none), then the records of its K no list names. */
static enum wb_idb_result
site_load(
	struct wb_idb_site *site)
{
	struct wb_vector found;
	struct site_found *one;
	enum wb_idb_result result;
	int ready;
	int stopped;
	size_t i;
	uint32_t day;

	/* Without the names nothing is known. */
	ready = wb_idb_io_ready(site->store->io);
	if (ready != WB_IDB_OK)
		return ready;

	/* Every catalogue of the hash, and those of this storage key kept. */
	wb_vector_init(&found, sizeof(struct site_found));
	stopped = 0;
	result = site_read_catalogues(site, &found, &stopped);

	/* With none of its own, a catalogue that cannot be known stops the site; else it is rebuilt, or new. */
	if (result == WB_IDB_OK && found.count == 0 && stopped != 0)
		result = WB_IDB_STOPPED;
	if (result == WB_IDB_OK && found.count == 0)
		result = site_rebuild(site);
	else if (result == WB_IDB_OK)
		result = site_take_catalogues(site, &found);
	for (i = 0; i < found.count; i++) {
		one = wb_vector_at(&found, i);
		wb_idb_catalogue_release(&one->catalogue);
	}
	wb_vector_release(&found);
	if (result != WB_IDB_OK)
		return result;

	/* The records of its K that no list names. */
	result = site_unlisted(site);
	if (result != WB_IDB_OK)
		return result;

	/* A database set aside that has no record left leaves the list; one set aside too long ago goes. */
	site_forget_aside(site);
	site_expire(site);

	/* The day it was last used is written when it changed. */
	day = site_day(site);
	if (site->written != 0 && site->catalogue.day != day) {
		site->catalogue.day = day;
		site_dirty(site);
	}

	/* Succeeded: the site is read. */
	return WB_IDB_OK;
}

/*
 * Takes out of the catalogue each database set aside none of whose records is
 * left (no M, leaf, log record or value in the table of names), and has C
 * written.  While a record of one is there, it stays aside, so a removal cut
 * short is done again.
 */
static void
site_forget_aside(
	struct wb_idb_site *site)
{
	const struct wb_idb_catalogue_aside *aside;
	size_t i;
	int present;
	int changed;

	/* From the last, so that the places below stay where they are. */
	changed = 0;
	for (i = site->catalogue.aside.count; i > 0; i--) {
		aside = wb_vector_at(&site->catalogue.aside, i - 1U);
		present = wb_idb_ledger_has_record(site->store->io, site->h, aside->k, aside->number);
		if (present != 0)
			continue;
		wb_idb_catalogue_remove_aside(&site->catalogue, i - 1U);
		changed = 1;
	}

	/* C follows when the list lost something. */
	if (changed != 0)
		site_dirty(site);
}

/*
 * The 30 days of a site as it is read, as for the sites not read at the start
 * (a browser left running for weeks).  Only what the C on the disk sets aside
 * is removed, after a later write.
 */
static void
site_expire(
	struct wb_idb_site *site)
{
	const struct wb_idb_catalogue_aside *aside;
	uint32_t day;
	size_t i;
	int expired;

	/* A clock that was not believed removes nothing for the rest of the run. */
	if (site->store->ledger.clock_doubted != 0)
		return;

	/* The C is read again only when something may be old. */
	day = site_day(site);
	for (i = 0; i < site->catalogue.aside.count; i++) {
		aside = wb_vector_at(&site->catalogue.aside, i);
		expired = wb_idb_ledger_expired(aside->day, day);
		if (expired == 0)
			continue;
		wb_idb_ledger_expire_site(site->store->io, site->h, &site->catalogue.site, day);
		return;
	}
}

/*
 * Reads every catalogue of the site's hash, past any gap in the numbers, and
 * keeps those of its storage key.  stopped is set when one cannot be known.
 */
static enum wb_idb_result
site_read_catalogues(
	struct wb_idb_site *site,
	struct wb_vector *found,
	int *stopped)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct site_found one;
	struct wb_idb_name name;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_repair_read read;
	enum wb_idb_result result;
	int same;
	int error;
	size_t i;

	/* The names first: a read may change the table of names. */
	memset(&under, 0, sizeof(under));
	under.kind = 'c';
	under.h = site->h;
	wb_idb_name_prefix(&under, 1, prefix);
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	error = wb_idb_repair_names(site->store->io, prefix, &names);
	result = WB_IDB_OK;
	if (error != 0)
		result = WB_IDB_NO_MEMORY;

	/* Each catalogue is read; one of another storage key is another site's. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0)
			continue;
		memset(&one, 0, sizeof(one));
		wb_idb_catalogue_init(&one.catalogue);
		one.number = name.number;
		read = wb_idb_repair_read_catalogue(site->store->io, entry->text, &one.catalogue, &one.checksum);
		if (read == WB_IDB_REPAIR_NO_MEMORY)
			result = WB_IDB_NO_MEMORY;
		if (read == WB_IDB_REPAIR_UNKNOWN)
			*stopped = 1;
		same = 0;
		if (read == WB_IDB_REPAIR_GOOD && one.catalogue.site.length == site->catalogue.site.length)
			same = memcmp(one.catalogue.site.data, site->catalogue.site.data, site->catalogue.site.length) == 0;
		if (same != 0) {
			error = wb_vector_push(found, &one);
			if (error == 0)
				continue;
			result = WB_IDB_NO_MEMORY;
		}
		wb_idb_catalogue_release(&one.catalogue);
	}
	wb_vector_release(&names);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/*
 * Rebuilds the catalogue of a site that has none of its own from its
 * manifests, or leaves it new, with the damaged C its first write goes over.
 */
static enum wb_idb_result
site_rebuild(
	struct wb_idb_site *site)
{
	struct wb_idb_catalogue rebuilt;
	struct wb_buffer record;
	enum wb_idb_result result;
	uint64_t number;
	uint64_t wall;
	int found;
	int error;

	/* What the manifests give, written when there is a good one. */
	wall = wb_idb_io_wall_ms(site->store->io);
	wb_idb_catalogue_init(&rebuilt);
	result = wb_idb_repair_catalogue(site->store->io, site->h, &site->catalogue.site, wall, site_day(site), &rebuilt, &number, &found);
	if (result != WB_IDB_OK) {
		wb_idb_catalogue_release(&rebuilt);
		return result;
	}
	wb_idb_catalogue_release(&site->catalogue);
	site->catalogue = rebuilt;

	/* A new site writes its first C over a damaged one when there is one. */
	if (found == 0) {
		if (number < WB_IDB_SITE_CATALOGUES)
			site->over = (int)number;
		return WB_IDB_OK;
	}

	/* The written one is remembered by its number and checksum. */
	wb_buffer_init(&record);
	error = wb_idb_catalogue_write(&site->catalogue, &record);
	if (error == 0)
		error = wb_idb_record_checksum(record.data, record.length, &site->checksum);
	wb_buffer_release(&record);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	site->number = (int)number;
	site->written = 1;

	/* Succeeded: the site has its catalogue again. */
	return WB_IDB_OK;
}

/* Reads and decodes the M of a database of the site's K. */
static enum wb_idb_repair_read
site_read_manifest(
	struct wb_idb_site *site,
	uint64_t number,
	struct wb_idb_manifest *manifest)
{
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_repair_read read;

	/* Reads the record of its name. */
	site_record_name(site, 'b', number, name);
	read = wb_idb_repair_read_manifest(site->store->io, name, manifest);

	/* Succeeded or failed, as the read said. */
	return read;
}

/*
 * Makes the site's catalogue of those read: the one of the K made last (the
 * larger K of two made at once), joined with the others of the same K, and
 * what the older ones hold set aside.  More than one is written as one, and
 * the others removed once that is on the disk.
 */
static enum wb_idb_result
site_take_catalogues(
	struct wb_idb_site *site,
	struct wb_vector *found)
{
	struct site_found *one;
	struct site_found *newest;
	struct site_found *kept;
	char name[WB_IDB_NAME_MAX];
	struct wb_idb_name record;
	enum wb_idb_result result;
	size_t i;

	/* The K made last. */
	newest = wb_vector_at(found, 0);
	for (i = 1; i < found->count; i++) {
		one = wb_vector_at(found, i);
		if (one->catalogue.made > newest->catalogue.made ||
		    (one->catalogue.made == newest->catalogue.made && one->catalogue.k > newest->catalogue.k))
			newest = one;
	}

	/* Its catalogue of the smallest collision number is the one kept. */
	kept = newest;
	for (i = 0; i < found->count; i++) {
		one = wb_vector_at(found, i);
		if (one->catalogue.k == newest->catalogue.k && one->number < kept->number)
			kept = one;
	}
	wb_idb_catalogue_release(&site->catalogue);
	site->catalogue = kept->catalogue;
	wb_idb_catalogue_init(&kept->catalogue);
	site->number = (int)kept->number;
	site->written = 1;
	site->checksum = kept->checksum;

	/* The others join it. */
	result = WB_IDB_OK;
	for (i = 0; result == WB_IDB_OK && i < found->count; i++) {
		one = wb_vector_at(found, i);
		if (one == kept)
			continue;
		if (one->catalogue.k == site->catalogue.k)
			result = site_merge_same(site, &one->catalogue);
		else
			result = site_merge_older(site, &one->catalogue);
	}
	if (result != WB_IDB_OK || found->count == 1)
		return result;

	/* One record holds them all before the others go. */
	result = site_write_catalogue(site);
	if (result != WB_IDB_OK)
		return result == WB_IDB_NO_MEMORY ? WB_IDB_NO_MEMORY : WB_IDB_STOPPED;
	memset(&record, 0, sizeof(record));
	record.kind = 'c';
	record.h = site->h;
	for (i = 0; i < found->count; i++) {
		one = wb_vector_at(found, i);
		if (one->number == (uint64_t)site->number)
			continue;
		record.number = one->number;
		wb_idb_name_write(&record, name);
		wb_idb_io_remove_later(site->store->io, name);
	}

	/* Succeeded: the site has one catalogue. */
	return WB_IDB_OK;
}

/*
 * Joins another catalogue of the same K: the larger next number and the later
 * day, everything either set aside, and every database either lists.
 */
static enum wb_idb_result
site_merge_same(
	struct wb_idb_site *site,
	struct wb_idb_catalogue *other)
{
	struct wb_idb_catalogue *catalogue;
	const struct wb_idb_catalogue_aside *aside;
	const struct wb_idb_catalogue_database *database;
	enum wb_idb_result result;
	int noted;
	int error;
	size_t i;

	/* The numbers and the day. */
	catalogue = &site->catalogue;
	if (other->next > catalogue->next)
		catalogue->next = other->next;
	if (other->day > catalogue->day)
		catalogue->day = other->day;

	/* What it set aside is set aside. */
	for (i = 0; i < other->aside.count; i++) {
		aside = wb_vector_at(&other->aside, i);
		if (aside->k == catalogue->k && aside->number >= catalogue->next)
			catalogue->next = aside->number + 1U;
		error = wb_idb_catalogue_set_aside(catalogue, aside->k, aside->number, aside->day, aside->used_known, aside->used);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* What it lists is listed, unless it was set aside. */
	result = WB_IDB_OK;
	for (i = 0; result == WB_IDB_OK && i < other->databases.count; i++) {
		database = wb_vector_at(&other->databases, i);
		noted = site_noted_aside(site, database->number);
		if (noted == 0)
			result = site_merge_database(site, database->number, &database->name, database->used);
	}

	/* Succeeded or failed, as the databases said. */
	return result;
}

/* Sets aside everything a catalogue of an older K holds. */
static enum wb_idb_result
site_merge_older(
	struct wb_idb_site *site,
	struct wb_idb_catalogue *other)
{
	struct wb_idb_catalogue *catalogue;
	const struct wb_idb_catalogue_aside *aside;
	const struct wb_idb_catalogue_database *database;
	uint32_t day;
	int error;
	size_t i;

	/* Its databases, under its K. */
	catalogue = &site->catalogue;
	day = site_day(site);
	for (i = 0; i < other->databases.count; i++) {
		database = wb_vector_at(&other->databases, i);
		error = wb_idb_catalogue_set_aside(catalogue, other->k, database->number, day, 1, database->used);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* And what it had set aside already. */
	for (i = 0; i < other->aside.count; i++) {
		aside = wb_vector_at(&other->aside, i);
		if (aside->k == catalogue->k && aside->number >= catalogue->next)
			catalogue->next = aside->number + 1U;
		error = wb_idb_catalogue_set_aside(catalogue, aside->k, aside->number, aside->day, aside->used_known, aside->used);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: nothing of it is lost from the lists. */
	return WB_IDB_OK;
}

/*
 * Lists a database another catalogue of the same K lists.  When both give the
 * number with different names, the name M holds is taken; an M of neither
 * name is set aside; an M that cannot be read keeps the name of the
 * catalogue of the smaller collision number.
 */
static enum wb_idb_result
site_merge_database(
	struct wb_idb_site *site,
	uint64_t number,
	const struct wb_units *name,
	uint64_t used)
{
	struct wb_idb_catalogue_database *mine;
	struct wb_idb_manifest manifest;
	enum wb_idb_repair_read read;
	enum wb_idb_result result;
	uint64_t mine_used;
	int same;
	int theirs;
	int error;

	/* A number not listed is added by the rule of names. */
	mine = site_listed_number(site, number);
	if (mine == NULL) {
		result = site_merge_named(site, number, name, used);
		return result;
	}
	same = site_units_equal(&mine->name, name);
	if (same != 0)
		return WB_IDB_OK;

	/* Two names for one number: M says which. */
	wb_idb_manifest_init(&manifest);
	read = site_read_manifest(site, number, &manifest);
	same = 0;
	theirs = 0;
	if (read == WB_IDB_REPAIR_GOOD) {
		same = site_units_equal(&manifest.name, &mine->name);
		theirs = site_units_equal(&manifest.name, name);
	}
	wb_idb_manifest_release(&manifest);
	if (read == WB_IDB_REPAIR_NO_MEMORY)
		return WB_IDB_NO_MEMORY;
	if (read != WB_IDB_REPAIR_GOOD || same != 0)
		return WB_IDB_OK;

	/* A name neither catalogue has: the database is set aside. */
	mine_used = mine->used;
	if (theirs == 0) {
		error = wb_idb_catalogue_set_aside(&site->catalogue, site->catalogue.k, number, site_day(site), 1, mine_used);
		return error != 0 ? WB_IDB_NO_MEMORY : WB_IDB_OK;
	}

	/* The other's name is M's. */
	wb_idb_catalogue_remove(&site->catalogue, number);
	result = site_merge_named(site, number, name, used);

	/* Succeeded or failed, as the list said. */
	return result;
}

/* Lists a database whose number is free: of two with one name, the larger number is listed and the smaller set aside. */
static enum wb_idb_result
site_merge_named(
	struct wb_idb_site *site,
	uint64_t number,
	const struct wb_units *name,
	uint64_t used)
{
	const struct wb_idb_catalogue_database *other;
	uint64_t aside;
	uint64_t aside_used;
	int error;

	/* Which of two of one name stays. */
	other = site_listed(site, name);
	if (other != NULL) {
		aside = number;
		aside_used = used;
		if (number > other->number) {
			aside = other->number;
			aside_used = other->used;
		}
		error = wb_idb_catalogue_set_aside(&site->catalogue, site->catalogue.k, aside, site_day(site), 1, aside_used);
		if (error != 0)
			return WB_IDB_NO_MEMORY;
		if (aside == number)
			return WB_IDB_OK;
	}

	/* The database is listed. */
	error = wb_idb_catalogue_add(&site->catalogue, number, name->data, name->length, used);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: it is in the list. */
	return WB_IDB_OK;
}

/*
 * Takes care of the records of the site's K whose number no list names: a
 * database that never made it into C is removed, a damaged one set aside, one
 * that cannot be read left as it is.  The next number is past every one seen.
 */
static enum wb_idb_result
site_unlisted(
	struct wb_idb_site *site)
{
	struct wb_vector numbers;
	struct wb_vector removals;
	struct wb_idb_manifest manifest;
	const struct wb_idb_catalogue_database *listed;
	const uint64_t *number;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_repair_read read;
	enum wb_idb_result result;
	enum wb_idb_result written;
	uint32_t day;
	int noted;
	int present;
	int set_aside;
	int error;
	size_t i;

	/* A site with no K has no records of its own. */
	if (site->catalogue.k == 0)
		return WB_IDB_OK;

	/* The numbers of every record under the K. */
	wb_vector_init(&numbers, sizeof(uint64_t));
	wb_vector_init(&removals, sizeof(uint64_t));
	result = site_unlisted_numbers(site, &numbers);
	day = site_day(site);
	set_aside = 0;

	/* Each one no list names. */
	for (i = 0; result == WB_IDB_OK && i < numbers.count; i++) {
		number = wb_vector_at(&numbers, i);
		if (*number >= site->catalogue.next)
			site->catalogue.next = *number + 1U;
		listed = site_listed_number(site, *number);
		noted = site_noted_aside(site, *number);
		if (listed != NULL || noted != 0)
			continue;

		/* Without an M, or with a good one, it was never listed. */
		site_record_name(site, 'b', *number, name);
		present = site_name_listed(site->store->io, name);
		read = WB_IDB_REPAIR_ABSENT;
		if (present != 0) {
			wb_idb_manifest_init(&manifest);
			read = site_read_manifest(site, *number, &manifest);
			wb_idb_manifest_release(&manifest);
		}
		if (read == WB_IDB_REPAIR_NO_MEMORY)
			result = WB_IDB_NO_MEMORY;
		if (read == WB_IDB_REPAIR_GOOD || read == WB_IDB_REPAIR_ABSENT) {
			error = wb_vector_push(&removals, number);
			if (error != 0)
				result = WB_IDB_NO_MEMORY;
		}
		if (read == WB_IDB_REPAIR_DAMAGED) {
			error = wb_idb_catalogue_set_aside(&site->catalogue, site->catalogue.k, *number, day, 0, 0);
			if (error != 0)
				result = WB_IDB_NO_MEMORY;
			set_aside = 1;
		}
	}

	/* What was set aside is written before anything is opened. */
	if (result == WB_IDB_OK && set_aside != 0) {
		written = site_write_catalogue(site);
		if (written != WB_IDB_OK) {
			site->aside_pending = 1;
			site_dirty(site);
			site->again += WB_IDB_SITE_AGAIN_MS;
		}
	}

	/* The removes are asked for once everything was read. */
	for (i = 0; result == WB_IDB_OK && i < removals.count; i++) {
		number = wb_vector_at(&removals, i);
		site_remove_records(site, *number, 1, 1);
	}
	wb_vector_release(&removals);
	wb_vector_release(&numbers);

	/* Succeeded or failed, as the reads said. */
	return result;
}

/* Gathers the database numbers of every record under the site's K, each once. */
static enum wb_idb_result
site_unlisted_numbers(
	struct wb_idb_site *site,
	struct wb_vector *numbers)
{
	static const char kinds[] = "bdae";
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	struct wb_idb_name under;
	struct wb_idb_name name;
	const uint64_t *seen;
	char prefix[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int error;
	size_t kind;
	size_t i;
	size_t j;

	/* Every name of every kind but the catalogue's. */
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	result = WB_IDB_OK;
	for (kind = 0; result == WB_IDB_OK && kinds[kind] != '\0'; kind++) {
		memset(&under, 0, sizeof(under));
		under.kind = kinds[kind];
		under.h = site->h;
		under.k = site->catalogue.k;
		wb_idb_name_prefix(&under, 2, prefix);
		error = wb_idb_repair_names(site->store->io, prefix, &names);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}

	/* The database of each, once. */
	for (i = 0; result == WB_IDB_OK && i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		error = wb_idb_name_read(entry->text, &name);
		if (error != 0 || name.database == 0)
			continue;
		for (j = 0; j < numbers->count; j++) {
			seen = wb_vector_at(numbers, j);
			if (*seen == name.database)
				break;
		}
		if (j < numbers->count)
			continue;
		error = wb_vector_push(numbers, &name.database);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	wb_vector_release(&names);

	/* Succeeded or failed, as the memory said. */
	return result;
}

/* Tells whether a database of the site's own K is set aside. */
static int
site_noted_aside(
	const struct wb_idb_site *site,
	uint64_t number)
{
	const struct wb_idb_catalogue_aside *aside;
	size_t i;

	/* Each pair set aside. */
	for (i = 0; i < site->catalogue.aside.count; i++) {
		aside = wb_vector_at(&site->catalogue.aside, i);
		if (aside->k == site->catalogue.k && aside->number == number)
			return 1;
	}

	/* It is not one of them. */
	return 0;
}

/*
 * Removes the records of a database of the site's K, now or once a write
 * succeeded; its M too when manifest is set.  Without memory some stay as
 * orphans.
 */
static void
site_remove_records(
	struct wb_idb_site *site,
	uint64_t number,
	int later,
	int manifest)
{
	struct wb_vector names;
	struct wb_idb_repair_name *entry;
	const char *kinds;
	size_t i;

	/* The names are gathered first, as a remove may change the table; the M first, so that what is left is never taken for a database. */
	kinds = "dae";
	if (manifest != 0)
		kinds = "bdae";
	wb_vector_init(&names, sizeof(struct wb_idb_repair_name));
	(void)wb_idb_repair_record_names(site->store->io, site->h, site->catalogue.k, number, kinds, &names);
	for (i = 0; i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		if (later != 0)
			wb_idb_io_remove_later(site->store->io, entry->text);
		else
			wb_idb_io_remove(site->store->io, entry->text);
	}
	wb_vector_release(&names);
}

/* Tells whether exactly this name is in the table of names. */
static int
site_name_listed(
	struct wb_idb_io *io,
	const char *name)
{
	struct wb_idb_entry *entry;
	size_t length;

	/* A name that starts so comes first when it is there. */
	entry = wb_idb_io_names(io, name);
	if (entry == NULL)
		return 0;
	length = strlen(name);
	return entry->key_length == length;
}

/* Writes the name of a record of the site's K: C by its collision number, M by its database. */
static void
site_record_name(
	const struct wb_idb_site *site,
	char kind,
	uint64_t number,
	char *out)
{
	struct wb_idb_name name;

	/* The fields the kind has. */
	memset(&name, 0, sizeof(name));
	name.kind = kind;
	name.h = site->h;
	if (kind == 'c') {
		name.number = number;
	} else {
		name.k = site->catalogue.k;
		name.database = number;
	}
	wb_idb_name_write(&name, out);
}

/* Gives the collision number of the damaged C a first write goes over, -1 when another site wrote it since. */
static int
site_over_number(
	const struct wb_idb_site *site)
{
	const struct wb_idb_site *other;

	/* Nothing to go over. */
	if (site->over < 0)
		return -1;

	/* A site of the same hash that wrote that number keeps it. */
	for (other = site->store->sites; other != NULL; other = other->next) {
		if (other == site || other->h != site->h)
			continue;
		if (other->written != 0 && other->number == site->over)
			return -1;
	}

	/* The damaged record is written over. */
	return site->over;
}

/*
 * Writes the site's catalogue and waits for it.  A C that is not on the disk
 * yet takes the lowest free collision number.  After a failure, a record that
 * may be there is remembered as the one there.
 */
static enum wb_idb_result
site_write_catalogue(
	struct wb_idb_site *site)
{
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	uint64_t checksum;
	int number;
	int placed;
	int error;

	/* Its number. */
	if (site->written == 0) {
		number = site_over_number(site);
		if (number < 0)
			number = wb_idb_repair_free_number(site->store->io, site->h);
		if (number < 0)
			return WB_IDB_FAILED;
		site->number = number;
	}
	site_record_name(site, 'c', (uint64_t)site->number, name);

	/* The record and its checksum. */
	wb_buffer_init(&record);
	error = wb_idb_catalogue_write(&site->catalogue, &record);
	if (error == 0)
		error = wb_idb_record_checksum(record.data, record.length, &checksum);
	if (error != 0) {
		wb_buffer_release(&record);
		if (error == ENOMEM)
			return WB_IDB_NO_MEMORY;
		if (error == EFBIG)
			return WB_IDB_FULL;
		return WB_IDB_FAILED;
	}

	/* The write, and after a failure whether it may be there. */
	result = wb_idb_io_write_now(site->store->io, name, record.data, record.length);
	wb_buffer_release(&record);
	if (result != WB_IDB_OK) {
		placed = wb_idb_io_placed(site->store->io, name, site->written, site->checksum);
		if (placed != 0) {
			site->written = 1;
			site->checksum = checksum;
		}
		return result;
	}

	/* Succeeded: the disk holds what memory holds. */
	site->written = 1;
	site->checksum = checksum;
	site->dirty = 0;
	site->aside_pending = 0;
	return WB_IDB_OK;
}

/* Marks the catalogue to be written again, at the next run of the store. */
static void
site_dirty(
	struct wb_idb_site *site)
{
	/* A site that never had a C and lists nothing has nothing to write. */
	if (site->written == 0 && site->catalogue.databases.count == 0 && site->catalogue.aside.count == 0)
		return;
	site->dirty = 1;
	site->again = wb_idb_io_now_ms(site->store->io);
}

/* Gives today, in days since 1970. */
static uint32_t
site_day(
	const struct wb_idb_site *site)
{
	uint64_t wall;

	/* The wall clock of the layer. */
	wall = wb_idb_io_wall_ms(site->store->io);
	return (uint32_t)(wall / SITE_DAY_MS);
}

/*
 * Finishes what was left unfinished before anything of the site is opened,
 * made or deleted: a set-aside to write and the M of failed creations and
 * deletions.  Returns WB_IDB_OK or WB_IDB_STOPPED.
 */
static enum wb_idb_result
site_settle(
	struct wb_idb_site *site)
{
	struct site_database *entry;
	enum wb_idb_result result;

	/* In memory nothing is ever left. */
	if (site->store->io == NULL)
		return WB_IDB_OK;

	/* A set-aside first. */
	if (site->aside_pending != 0) {
		result = site_write_catalogue(site);
		if (result != WB_IDB_OK)
			return WB_IDB_STOPPED;
	}

	/* Then each M that has to go. */
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->doomed == 0)
			continue;
		result = site_finish_doomed(site, entry);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded: nothing is left. */
	return WB_IDB_OK;
}

/* Removes the M of a doomed database; then C when it may list it, and the rest once a write succeeded. */
static enum wb_idb_result
site_finish_doomed(
	struct wb_idb_site *site,
	struct site_database *entry)
{
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int present;

	/* The M first. */
	site_record_name(site, 'b', entry->number, name);
	present = site_name_listed(site->store->io, name);
	if (present != 0) {
		result = wb_idb_io_remove_now(site->store->io, name);
		if (result != WB_IDB_OK) {
			site->again = wb_idb_io_now_ms(site->store->io) + WB_IDB_SITE_AGAIN_MS;
			return WB_IDB_STOPPED;
		}
	}

	/* A C that still lists it is written; one that fails is tried again later. */
	if (entry->listed != 0) {
		result = site_write_catalogue(site);
		if (result != WB_IDB_OK) {
			site_dirty(site);
			site->again += WB_IDB_SITE_AGAIN_MS;
		}
	}
	site_remove_records(site, entry->number, 1, 0);
	entry->doomed = 0;
	entry->listed = 0;

	/* Succeeded: it is gone. */
	return WB_IDB_OK;
}

/* Takes away a database whose creation failed: its M has to go first. */
static void
site_doom(
	struct wb_idb_site *site,
	struct site_database *entry,
	int listed)
{
	char name[WB_IDB_NAME_MAX];
	int present;

	/* No M of it is written again. */
	entry->gone = 1;
	entry->doomed = 1;
	entry->listed = listed;
	if (entry->database != NULL)
		entry->database->removed = 1;

	/* Without an M on the disk nothing has to wait. */
	site_record_name(site, 'b', entry->number, name);
	present = site_name_listed(site->store->io, name);
	if (present == 0) {
		(void)site_finish_doomed(site, entry);
		return;
	}
	site->again = wb_idb_io_now_ms(site->store->io) + WB_IDB_SITE_AGAIN_MS;
}

/*
 * Reads a listed database.  One whose M is gone leaves the list; a damaged one
 * is set aside; in both cases the name has no database.
 */
static enum wb_idb_result
site_open_listed(
	struct wb_idb_site *site,
	const struct wb_idb_catalogue_database *listed,
	struct wb_idb_database **database,
	int *present)
{
	struct site_database *entry;
	struct wb_idb_name record;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	uint64_t number;
	uint64_t used;
	int found;
	int known;

	/* An M that is not on the disk was deleted. */
	number = listed->number;
	site_record_name(site, 'b', number, name);
	found = site_name_listed(site->store->io, name);
	if (found == 0) {
		wb_idb_catalogue_remove(&site->catalogue, number);
		site_dirty(site);
		return WB_IDB_OK;
	}

	/* Reads it. */
	entry = site_add_entry(site, number);
	if (entry == NULL)
		return WB_IDB_NO_MEMORY;
	memset(&record, 0, sizeof(record));
	record.kind = 'b';
	record.h = site->h;
	record.k = site->catalogue.k;
	record.database = number;
	found = 0;
	result = wb_idb_database_open(site->store->io, site->store->cache, &record, &site->catalogue.site, &listed->name, &entry->database, &found);
	if (result == WB_IDB_OK && found != 0) {
		entry->generation = entry->database->manifest.generation;
		entry->uses = 1;
		entry->database->room = &site->room;
		site_count_database(site, entry->database);
		*database = entry->database;
		*present = 1;
		return WB_IDB_OK;
	}
	site_drop_entry(site, entry);

	/* Gone while it was looked for, or damaged and set aside. */
	if (result == WB_IDB_OK) {
		wb_idb_catalogue_remove(&site->catalogue, number);
		site_dirty(site);
	}
	if (result == WB_IDB_LOST) {
		known = 0;
		used = site_disk_used(site, number, &known);
		result = site_aside(site, number, known, used);
	}
	site_recount(site);

	/* Succeeded or failed, as the read said. */
	return result;
}

/* Finds the database a site lists under a name, NULL when there is none. */
static const struct wb_idb_catalogue_database *
site_listed(
	const struct wb_idb_site *site,
	const struct wb_units *name)
{
	const struct wb_idb_catalogue_database *database;
	size_t i;
	int same;

	/* The names compare as their units are, without any normalising. */
	for (i = 0; i < site->catalogue.databases.count; i++) {
		database = wb_vector_at(&site->catalogue.databases, i);
		same = site_units_equal(&database->name, name);
		if (same != 0)
			return database;
	}

	/* None of that name. */
	return NULL;
}

/* Finds the database a site lists under a number, NULL when there is none. */
static struct wb_idb_catalogue_database *
site_listed_number(
	const struct wb_idb_site *site,
	uint64_t number)
{
	struct wb_idb_catalogue_database *database;
	size_t i;

	/* Each in turn. */
	for (i = 0; i < site->catalogue.databases.count; i++) {
		database = wb_vector_at(&site->catalogue.databases, i);
		if (database->number == number)
			return database;
	}

	/* None of that number. */
	return NULL;
}

/* Tells whether two runs of UTF-16 units are the same. */
static int
site_units_equal(
	const struct wb_units *left,
	const struct wb_units *right)
{
	int compared;

	/* The lengths, then the units. */
	if (left->length != right->length)
		return 0;
	if (left->length == 0)
		return 1;
	compared = memcmp(left->data, right->data, left->length * sizeof(uint16_t));
	return compared == 0;
}

/* Finds the entry of a database. */
static struct site_database *
site_entry(
	struct wb_idb_site *site,
	const struct wb_idb_database *database)
{
	struct site_database *entry;

	/* Each in turn. */
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->database == database)
			return entry;
	}

	/* Not one of the site's. */
	return NULL;
}

/* Finds the database of a number that is in memory and listed. */
static struct site_database *
site_live(
	struct wb_idb_site *site,
	uint64_t number)
{
	struct site_database *entry;

	/* Neither a pending one nor one that is going. */
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->number != number || entry->database == NULL)
			continue;
		if (entry->gone == 0 && entry->pending == 0)
			return entry;
	}

	/* It is not in memory. */
	return NULL;
}

/* Tells whether a database that is being made has the name. */
static int
site_pending_named(
	const struct wb_idb_site *site,
	const struct wb_units *name)
{
	const struct site_database *entry;
	int same;

	/* Its name is in its manifest until it is listed. */
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->pending == 0 || entry->database == NULL)
			continue;
		same = site_units_equal(&entry->database->manifest.name, name);
		if (same != 0)
			return 1;
	}

	/* None of that name. */
	return 0;
}

/* Adds an entry of a number to a site's databases; NULL without memory. */
static struct site_database *
site_add_entry(
	struct wb_idb_site *site,
	uint64_t number)
{
	struct site_database *entry;

	/* An empty one at the head. */
	entry = calloc(1, sizeof(*entry));
	if (entry == NULL)
		return NULL;
	entry->number = number;
	entry->noted = UINT64_MAX;
	entry->next = site->databases;
	site->databases = entry;
	return entry;
}

/* Takes an entry out of a site and frees it with its database. */
static void
site_drop_entry(
	struct wb_idb_site *site,
	struct site_database *entry)
{
	struct site_database **place;

	/* Its place in the list. */
	for (place = &site->databases; *place != NULL; place = &(*place)->next) {
		if (*place == entry)
			break;
	}
	if (*place != NULL)
		*place = entry->next;
	wb_idb_database_free(entry->database);
	free(entry);
}

/* Draws the K of a site's first database: one no record of the hash uses. */
static enum wb_idb_result
site_choose_k(
	struct wb_idb_site *site)
{
	static const char kinds[] = "dbae";
	struct wb_idb_name under;
	struct wb_idb_entry *entry;
	char prefix[WB_IDB_NAME_MAX];
	uint64_t k;
	uint64_t wall;
	unsigned attempt;
	size_t kind;
	int used;
	int ready;
	int error;

	/* Without the names nothing says a K is free. */
	ready = wb_idb_io_ready(site->store->io);
	if (ready != WB_IDB_OK)
		return ready;

	/* A number with no record under it. */
	for (attempt = 0; attempt < SITE_K_TRIES; attempt++) {
		error = wb_idb_io_random(site->store->io, &k, sizeof(k));
		if (error != 0)
			return WB_IDB_FAILED;
		if (k == 0)
			continue;
		used = 0;
		for (kind = 0; kinds[kind] != '\0'; kind++) {
			memset(&under, 0, sizeof(under));
			under.kind = kinds[kind];
			under.h = site->h;
			under.k = k;
			wb_idb_name_prefix(&under, 2, prefix);
			entry = wb_idb_io_names(site->store->io, prefix);
			if (entry != NULL)
				used = 1;
		}
		if (used != 0)
			continue;
		site->catalogue.k = k;
		wall = wb_idb_io_wall_ms(site->store->io);
		if (wall > site->catalogue.made)
			site->catalogue.made = wall;
		return WB_IDB_OK;
	}

	/* No free number was drawn. */
	return WB_IDB_FAILED;
}

/*
 * Sets a database of the site's K aside and writes C.  Returns WB_IDB_OK,
 * WB_IDB_NO_MEMORY (nothing was changed) or WB_IDB_STOPPED (it is aside in
 * memory; C is tried again and nothing is opened before it is written).
 */
static enum wb_idb_result
site_aside(
	struct wb_idb_site *site,
	uint64_t number,
	int used_known,
	uint64_t used)
{
	const struct wb_idb_catalogue_database *listed;
	struct wb_units name;
	enum wb_idb_result result;
	int error;

	/* The name for the console is copied: the list loses it. */
	wb_units_init(&name);
	listed = site_listed_number(site, number);
	error = 0;
	if (listed != NULL)
		error = wb_units_append(&name, listed->name.data, listed->name.length);
	if (error == 0)
		error = wb_idb_catalogue_set_aside(&site->catalogue, site->catalogue.k, number, site_day(site), used_known, used);
	if (error != 0) {
		wb_units_release(&name);
		return WB_IDB_NO_MEMORY;
	}
	wb_idb_io_note(site->store->io, WB_IDB_NOTE_SET_ASIDE, &site->catalogue.site, &name);
	wb_units_release(&name);

	/* C must say so before anything more is opened. */
	result = site_write_catalogue(site);
	if (result != WB_IDB_OK) {
		site->aside_pending = 1;
		site_dirty(site);
		site->again += WB_IDB_SITE_AGAIN_MS;
		return WB_IDB_STOPPED;
	}

	/* Succeeded: it is aside on the disk too. */
	return WB_IDB_OK;
}

/* Counts the bytes of a database that is not in memory; known is 0 when its M cannot be read. */
static uint64_t
site_disk_used(
	struct wb_idb_site *site,
	uint64_t number,
	int *known)
{
	struct wb_idb_manifest manifest;
	enum wb_idb_repair_read read;
	uint64_t used;

	/* Without M nothing is counted. */
	*known = 0;
	used = 0;
	wb_idb_manifest_init(&manifest);
	read = site_read_manifest(site, number, &manifest);
	if (read == WB_IDB_REPAIR_GOOD) {
		used = wb_idb_repair_database_used(site->store->io, site->h, site->catalogue.k, number, &manifest);
		*known = 1;
	}
	wb_idb_manifest_release(&manifest);

	/* Succeeded: the bytes it takes, as far as they can be read. */
	return used;
}

/*
 * Looks after one database: counts its bytes again after its manifest
 * changed, and starts a checkpoint that is due, also when its last use left.
 */
static void
site_tend(
	struct wb_idb_site *site,
	struct site_database *entry)
{
	struct wb_idb_database *database;
	struct wb_idb_catalogue_database *listed;
	uint64_t used;
	uint64_t now;
	int due;

	/* Only a listed database on disk. */
	database = entry->database;
	if (database == NULL || database->io == NULL)
		return;
	if (entry->gone != 0 || entry->pending != 0)
		return;

	/* A new manifest: its bytes are counted again. */
	if (database->checkpoint == NULL && database->manifest.generation != entry->generation) {
		entry->generation = database->manifest.generation;
		entry->noted = UINT64_MAX;
		site_count_database(site, database);
	}

	/* The bytes changed since C's used was looked at: it follows, and C is written when they differ much. */
	if (database->counted != entry->noted) {
		entry->noted = database->counted;
		listed = site_listed_number(site, entry->number);
		if (listed != NULL) {
			used = wb_idb_database_used(database);
			site_note_used(site, listed, used);
		}
	}

	/* A checkpoint that is due. */
	now = wb_idb_io_now_ms(database->io);
	due = wb_idb_checkpoint_due(database, now, entry->uses == 0);
	if (due != 0)
		wb_idb_checkpoint_start(database);
}

/*
 * Takes out of memory every database no connection uses and that nothing
 * holds: none that is pending, doomed or busy, none in memory only that is
 * still listed; a lost one is set aside first.
 */
static void
site_release(
	struct wb_idb_site *site)
{
	struct site_database *entry;
	struct site_database *next;
	struct wb_idb_database *database;
	enum wb_idb_result result;
	int may;

	/* Each database that may go. */
	for (entry = site->databases; entry != NULL; entry = next) {
		next = entry->next;
		may = site_releasable(entry);
		if (may == 0)
			continue;
		database = entry->database;
		if (database != NULL && database->lost != 0 && entry->gone == 0) {
			result = wb_idb_site_set_aside(site, database);
			if (result == WB_IDB_NO_MEMORY)
				continue;
		}

		/* What it takes is counted on after it leaves memory. */
		if (database != NULL && database->io != NULL && entry->gone == 0)
			site_unload(site, entry);
		site_drop_entry(site, entry);
		site_recount(site);
	}
}

/*
 * Tells whether a database may leave memory: no connection uses it, it is
 * neither pending nor doomed, one on disk is not busy, and one in memory only
 * is no longer listed.
 */
static int
site_releasable(
	const struct site_database *entry)
{
	const struct wb_idb_database *database;
	int busy;

	/* Held by a use, a creation or a removal. */
	if (entry->uses != 0 || entry->pending != 0 || entry->doomed != 0)
		return 0;
	database = entry->database;
	if (database == NULL)
		return 1;
	if (database->io == NULL)
		return entry->gone != 0;
	busy = wb_idb_database_busy(database);

	/* Nothing holds one that is not busy. */
	return busy == 0;
}

/*
 * Counts the site's settled bytes again from its list: each database in memory
 * as it was last counted, each other one as C says, and on disk the databases
 * set aside that are still there.  A database in memory that left the list
 * counts no more.
 */
static void
site_recount(
	struct wb_idb_site *site)
{
	const struct wb_idb_catalogue_database *listed;
	const struct site_unloaded *unloaded;
	struct site_database *entry;
	uint64_t total;
	uint64_t aside;
	size_t i;
	int held;

	/* The databases in memory; one that is gone is taken out. */
	total = 0;
	for (entry = site->databases; entry != NULL; entry = entry->next) {
		if (entry->database == NULL)
			continue;
		if (entry->gone != 0) {
			entry->database->counted = 0;
			continue;
		}
		total = wb_idb_room_add(total, entry->database->counted);
	}

	/* The listed ones that are not in memory, as they were when they left it, else as C says. */
	for (i = 0; i < site->catalogue.databases.count; i++) {
		listed = wb_vector_at(&site->catalogue.databases, i);
		held = 0;
		for (entry = site->databases; entry != NULL; entry = entry->next) {
			if (entry->number == listed->number && entry->database != NULL && entry->gone == 0)
				held = 1;
		}
		if (held != 0)
			continue;
		unloaded = site_unloaded_find(site, listed->number);
		if (unloaded != NULL)
			total = wb_idb_room_add(total, unloaded->used);
		else
			total = wb_idb_room_add(total, listed->used);
	}

	/* The databases set aside whose records are still on the disk. */
	if (site->store->io != NULL) {
		aside = wb_idb_ledger_aside_used(site->store->io, site->h, &site->catalogue);
		total = wb_idb_room_add(total, aside);
	}
	wb_idb_room_settle(&site->room, total);
}

/* Counts one database of the site again, then the site. */
static void
site_count_database(
	struct wb_idb_site *site,
	struct wb_idb_database *database)
{
	/* Its own bytes first, which the site's count takes. */
	database->counted = wb_idb_database_used(database);
	site_recount(site);
}

/*
 * Takes what a database takes into the list when it is SITE_USED_STEP or more
 * off, and marks C to be written.
 */
static void
site_note_used(
	struct wb_idb_site *site,
	struct wb_idb_catalogue_database *listed,
	uint64_t used)
{
	uint64_t change;

	/* How far the list is off; a small difference waits. */
	change = used > listed->used ? used - listed->used : listed->used - used;
	if (change < SITE_USED_STEP)
		return;
	listed->used = used;
	site_dirty(site);
}

/*
 * Keeps what a database takes as it leaves memory.  Without memory for it,
 * the site counts the list's figure, less than SITE_USED_STEP off.
 */
static void
site_unload(
	struct wb_idb_site *site,
	const struct site_database *entry)
{
	struct wb_idb_catalogue_database *listed;
	struct site_unloaded *unloaded;
	struct site_unloaded made;
	uint64_t used;

	/* Only a listed one. */
	listed = site_listed_number(site, entry->number);
	if (listed == NULL)
		return;

	/* C follows when it is far off. */
	used = wb_idb_database_used(entry->database);
	site_note_used(site, listed, used);

	/* The exact figure, over an earlier one. */
	unloaded = site_unloaded_find(site, entry->number);
	if (unloaded != NULL) {
		unloaded->used = used;
		return;
	}
	made.number = entry->number;
	made.used = used;
	(void)wb_vector_push(&site->unloaded, &made);
}

/* Finds what was kept of a database that left memory, NULL when there is nothing. */
static struct site_unloaded *
site_unloaded_find(
	const struct wb_idb_site *site,
	uint64_t number)
{
	struct site_unloaded *unloaded;
	size_t i;

	/* Each in turn. */
	for (i = 0; i < site->unloaded.count; i++) {
		unloaded = wb_vector_at(&site->unloaded, i);
		if (unloaded->number == number)
			return unloaded;
	}

	/* Nothing was kept of it. */
	return NULL;
}
