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
 * The catalogue is read from disk only here.  Rebuilding a lost or damaged
 * one from the manifests, and removing what no catalogue names, are not done:
 * a site with a damaged catalogue and none of its own is stopped.
 */

#include "storage/indexed-site.h"

#include "storage/indexed-checkpoint.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-log.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-name.h"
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
	uint64_t checksum;			/* of that C */
	int dirty;				/* the C has to be written again */
	int aside_pending;			/* because a database was set aside: nothing is opened before */
	uint64_t again;				/* when to try the C or a doomed M again */
	struct site_database *databases;
};

/* The sites of an instance. */
struct wb_idb_store {
	struct wb_idb_io *io;			/* NULL: memory only */
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_site *sites;
};

/* A name of a record, gathered before the table of names changes. */
struct site_name {
	char text[WB_IDB_NAME_MAX];
};

/* A catalogue read from the disk that is of the site's storage key. */
struct site_found {
	struct wb_idb_catalogue catalogue;
	uint64_t number;			/* the collision number of its name */
	uint64_t checksum;
};

/* What reading a record of a site came to. */
enum site_read {
	SITE_GOOD,
	SITE_ABSENT,
	SITE_DAMAGED,
	SITE_UNKNOWN,
	SITE_NO_MEMORY
};

static int site_key_form(const unsigned char *key, size_t length);
static int site_key_part(const unsigned char *bytes, size_t length);
static struct wb_idb_site *site_find(struct wb_idb_store *store, const unsigned char *key, size_t length);
static void site_free(struct wb_idb_site *site);
static enum wb_idb_result site_load(struct wb_idb_site *site);
static enum wb_idb_result site_read_catalogues(struct wb_idb_site *site, struct wb_vector *found, int *stopped);
static enum site_read site_read_catalogue(struct wb_idb_io *io, const char *name, struct wb_idb_catalogue *catalogue, uint64_t *checksum);
static enum site_read site_read_manifest(struct wb_idb_site *site, uint64_t number, struct wb_idb_manifest *manifest);
static enum wb_idb_result site_take_catalogues(struct wb_idb_site *site, struct wb_vector *found);
static enum wb_idb_result site_merge_same(struct wb_idb_site *site, struct wb_idb_catalogue *other);
static enum wb_idb_result site_merge_older(struct wb_idb_site *site, struct wb_idb_catalogue *other);
static enum wb_idb_result site_merge_database(struct wb_idb_site *site, uint64_t number, const struct wb_units *name, uint64_t used);
static enum wb_idb_result site_merge_named(struct wb_idb_site *site, uint64_t number, const struct wb_units *name, uint64_t used);
static enum wb_idb_result site_unlisted(struct wb_idb_site *site);
static enum wb_idb_result site_unlisted_numbers(struct wb_idb_site *site, struct wb_vector *numbers);
static int site_noted_aside(const struct wb_idb_site *site, uint64_t number);
static void site_remove_records(struct wb_idb_site *site, uint64_t number, int later, int manifest);
static int site_names(struct wb_idb_io *io, const char *prefix, struct wb_vector *names);
static int site_name_listed(struct wb_idb_io *io, const char *name);
static void site_record_name(const struct wb_idb_site *site, char kind, uint64_t number, char *out);
static int site_free_number(struct wb_idb_site *site);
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
static uint64_t site_manifest_used(const struct wb_idb_manifest *manifest);
static uint64_t site_tree_used(const struct wb_idb_manifest_tree *tree);
static void site_tend(struct wb_idb_site *site, struct site_database *entry);
static void site_release(struct wb_idb_site *site);
static int site_releasable(const struct site_database *entry);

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

	/* A new one, with its key. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->store = store;
	made->number = -1;
	wb_idb_catalogue_init(&made->catalogue);
	error = wb_buffer_append(&made->catalogue.site, key, length);
	if (error != 0) {
		site_free(made);
		return WB_IDB_NO_MEMORY;
	}

	/* On disk, what its catalogue says. */
	if (store->io != NULL) {
		made->h = wb_idb_io_hash(store->io, key, length);
		result = site_load(made);
		if (result != WB_IDB_OK) {
			site_free(made);
			return result;
		}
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
			return result;
		}
		error = wb_idb_catalogue_add(&site->catalogue, entry->number, name->data, name->length, 0);
		if (error != 0) {
			entry->gone = 1;
			return WB_IDB_NO_MEMORY;
		}
		return WB_IDB_OK;
	}

	/* A change that failed takes the database away. */
	if (result != WB_IDB_OK) {
		site_doom(site, entry, 0);
		return result;
	}

	/* It joins the list, and the list is written. */
	used = database->log_bytes + site_manifest_used(&database->manifest);
	error = wb_idb_catalogue_add(&site->catalogue, entry->number, name->data, name->length, used);
	if (error != 0) {
		site_doom(site, entry, 0);
		return error == ENOMEM ? WB_IDB_NO_MEMORY : WB_IDB_FAILED;
	}
	site->catalogue.day = site_day(site);
	written = site_write_catalogue(site);
	if (written != WB_IDB_OK) {
		wb_idb_catalogue_remove(&site->catalogue, entry->number);
		site_doom(site, entry, 0);
		return written == WB_IDB_NO_MEMORY ? WB_IDB_NO_MEMORY : WB_IDB_FAILED;
	}
	entry->generation = database->manifest.generation;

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
		return WB_IDB_OK;
	}

	/* Its manifest was read, so its bytes are known. */
	used = database->log_bytes + site_manifest_used(&database->manifest);
	result = site_aside(site, entry->number, 1, used);
	if (result != WB_IDB_NO_MEMORY)
		entry->gone = 1;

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
	free(site);
}

/* Reads a site: its catalogues, then the records of its K no list names. */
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

	/* With none of its own, a catalogue that cannot be trusted stops the site; else it is new. */
	if (result == WB_IDB_OK && found.count == 0 && stopped != 0)
		result = WB_IDB_STOPPED;
	if (result == WB_IDB_OK && found.count != 0)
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
 * Reads every catalogue of the site's hash, past any gap in the numbers, and
 * keeps those of its storage key.  stopped is set when one cannot be read or
 * is damaged.
 */
static enum wb_idb_result
site_read_catalogues(
	struct wb_idb_site *site,
	struct wb_vector *found,
	int *stopped)
{
	struct wb_vector names;
	struct site_name *entry;
	struct site_found one;
	struct wb_idb_name name;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	enum site_read read;
	enum wb_idb_result result;
	int same;
	int error;
	size_t i;

	/* The names first: a read may change the table of names. */
	memset(&under, 0, sizeof(under));
	under.kind = 'c';
	under.h = site->h;
	wb_idb_name_prefix(&under, 1, prefix);
	wb_vector_init(&names, sizeof(struct site_name));
	error = site_names(site->store->io, prefix, &names);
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
		read = site_read_catalogue(site->store->io, entry->text, &one.catalogue, &one.checksum);
		if (read == SITE_NO_MEMORY)
			result = WB_IDB_NO_MEMORY;
		if (read == SITE_DAMAGED || read == SITE_UNKNOWN)
			*stopped = 1;
		same = 0;
		if (read == SITE_GOOD && one.catalogue.site.length == site->catalogue.site.length)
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

/* Reads and decodes a C record. */
static enum site_read
site_read_catalogue(
	struct wb_idb_io *io,
	const char *name,
	struct wb_idb_catalogue *catalogue,
	uint64_t *checksum)
{
	struct wb_buffer record;
	enum wb_idb_read read;
	int error;

	/* Reads the record. */
	wb_buffer_init(&record);
	read = wb_idb_io_read(io, name, WB_IDB_RECORD_CATALOGUE, &record);
	if (read != WB_IDB_FOUND) {
		wb_buffer_release(&record);
		if (read == WB_IDB_ABSENT)
			return SITE_ABSENT;
		if (read == WB_IDB_UNKNOWN)
			return SITE_UNKNOWN;
		return SITE_DAMAGED;
	}

	/* Decodes it; a newer version cannot be known. */
	error = wb_idb_catalogue_read(record.data, record.length, catalogue);
	if (error == 0)
		error = wb_idb_record_checksum(record.data, record.length, checksum);
	wb_buffer_release(&record);
	if (error == ENOMEM)
		return SITE_NO_MEMORY;
	if (error == ENOTSUP)
		return SITE_UNKNOWN;
	if (error != 0)
		return SITE_DAMAGED;

	/* Succeeded: the catalogue is read. */
	return SITE_GOOD;
}

/* Reads and decodes the M of a database of the site's K. */
static enum site_read
site_read_manifest(
	struct wb_idb_site *site,
	uint64_t number,
	struct wb_idb_manifest *manifest)
{
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_read read;
	int error;

	/* Reads the record. */
	site_record_name(site, 'b', number, name);
	wb_buffer_init(&record);
	read = wb_idb_io_read(site->store->io, name, WB_IDB_RECORD_MANIFEST, &record);
	if (read != WB_IDB_FOUND) {
		wb_buffer_release(&record);
		if (read == WB_IDB_ABSENT)
			return SITE_ABSENT;
		if (read == WB_IDB_UNKNOWN)
			return SITE_UNKNOWN;
		return SITE_DAMAGED;
	}

	/* Decodes it. */
	error = wb_idb_manifest_read(record.data, record.length, manifest);
	wb_buffer_release(&record);
	if (error == ENOMEM)
		return SITE_NO_MEMORY;
	if (error == ENOTSUP)
		return SITE_UNKNOWN;
	if (error != 0)
		return SITE_DAMAGED;

	/* Succeeded: the manifest is read. */
	return SITE_GOOD;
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
	enum site_read read;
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
	if (read == SITE_GOOD) {
		same = site_units_equal(&manifest.name, &mine->name);
		theirs = site_units_equal(&manifest.name, name);
	}
	wb_idb_manifest_release(&manifest);
	if (read == SITE_NO_MEMORY)
		return WB_IDB_NO_MEMORY;
	if (read != SITE_GOOD || same != 0)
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
	enum site_read read;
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
		read = SITE_ABSENT;
		if (present != 0) {
			wb_idb_manifest_init(&manifest);
			read = site_read_manifest(site, *number, &manifest);
			wb_idb_manifest_release(&manifest);
		}
		if (read == SITE_NO_MEMORY)
			result = WB_IDB_NO_MEMORY;
		if (read == SITE_GOOD || read == SITE_ABSENT) {
			error = wb_vector_push(&removals, number);
			if (error != 0)
				result = WB_IDB_NO_MEMORY;
		}
		if (read == SITE_DAMAGED) {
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
	struct site_name *entry;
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
	wb_vector_init(&names, sizeof(struct site_name));
	result = WB_IDB_OK;
	for (kind = 0; result == WB_IDB_OK && kinds[kind] != '\0'; kind++) {
		memset(&under, 0, sizeof(under));
		under.kind = kinds[kind];
		under.h = site->h;
		under.k = site->catalogue.k;
		wb_idb_name_prefix(&under, 2, prefix);
		error = site_names(site->store->io, prefix, &names);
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
	static const char kinds[] = "dae";
	struct wb_vector names;
	struct site_name *entry;
	struct wb_idb_name under;
	char prefix[WB_IDB_NAME_MAX];
	size_t kind;
	size_t i;
	int present;

	/* The names are gathered first: a remove may change the table. */
	wb_vector_init(&names, sizeof(struct site_name));
	for (kind = 0; kinds[kind] != '\0'; kind++) {
		memset(&under, 0, sizeof(under));
		under.kind = kinds[kind];
		under.h = site->h;
		under.k = site->catalogue.k;
		under.database = number;
		wb_idb_name_prefix(&under, 3, prefix);
		(void)site_names(site->store->io, prefix, &names);
	}

	/* The M first, so that what is left is never taken for a database. */
	if (manifest != 0) {
		site_record_name(site, 'b', number, prefix);
		present = site_name_listed(site->store->io, prefix);
		if (present != 0 && later != 0)
			wb_idb_io_remove_later(site->store->io, prefix);
		if (present != 0 && later == 0)
			wb_idb_io_remove(site->store->io, prefix);
	}
	for (i = 0; i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		if (later != 0)
			wb_idb_io_remove_later(site->store->io, entry->text);
		else
			wb_idb_io_remove(site->store->io, entry->text);
	}
	wb_vector_release(&names);
}

/* Appends to names the names that start with prefix.  Returns 0 or ENOMEM. */
static int
site_names(
	struct wb_idb_io *io,
	const char *prefix,
	struct wb_vector *names)
{
	struct wb_idb_entry *entry;
	struct site_name name;
	size_t length;
	int compared;
	int error;

	/* From the first name at or after the prefix while the names start so. */
	length = strlen(prefix);
	for (entry = wb_idb_io_names(io, prefix); entry != NULL; entry = wb_idb_table_next(entry)) {
		if (entry->key_length < length || entry->key_length >= sizeof(name.text))
			break;
		compared = memcmp(entry->key, prefix, length);
		if (compared != 0)
			break;
		memcpy(name.text, entry->key, entry->key_length);
		name.text[entry->key_length] = '\0';
		error = wb_vector_push(names, &name);
		if (error != 0)
			return error;
	}

	/* Succeeded: every name that starts so is there. */
	return 0;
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

/* Gives the lowest collision number no catalogue of the hash uses, -1 when all are taken. */
static int
site_free_number(
	struct wb_idb_site *site)
{
	char name[WB_IDB_NAME_MAX];
	unsigned number;
	int present;

	/* Each number in turn. */
	for (number = 0; number < WB_IDB_SITE_CATALOGUES; number++) {
		site_record_name(site, 'c', number, name);
		present = site_name_listed(site->store->io, name);
		if (present == 0)
			return (int)number;
	}

	/* None is free. */
	return -1;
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
		number = site_free_number(site);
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
		site->catalogue.made = wb_idb_io_wall_ms(site->store->io);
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
	struct wb_vector names;
	struct site_name *entry;
	struct wb_idb_name under;
	struct wb_buffer record;
	char prefix[WB_IDB_NAME_MAX];
	enum site_read read;
	enum wb_idb_read log;
	uint64_t used;
	size_t i;

	/* M first. */
	*known = 0;
	wb_idb_manifest_init(&manifest);
	read = site_read_manifest(site, number, &manifest);
	used = 0;
	if (read == SITE_GOOD) {
		used = site_manifest_used(&manifest);
		*known = 1;
	}
	wb_idb_manifest_release(&manifest);
	if (*known == 0)
		return 0;

	/* Then the log records that can be read. */
	memset(&under, 0, sizeof(under));
	under.kind = 'a';
	under.h = site->h;
	under.k = site->catalogue.k;
	under.database = number;
	wb_idb_name_prefix(&under, 3, prefix);
	wb_vector_init(&names, sizeof(struct site_name));
	(void)site_names(site->store->io, prefix, &names);
	for (i = 0; i < names.count; i++) {
		entry = wb_vector_at(&names, i);
		wb_buffer_init(&record);
		log = wb_idb_io_read(site->store->io, entry->text, WB_IDB_RECORD_LOG, &record);
		if (log == WB_IDB_FOUND)
			used += record.length;
		wb_buffer_release(&record);
	}
	wb_vector_release(&names);

	/* Succeeded: the bytes it takes, as far as they can be read. */
	return used;
}

/* Gives the bytes the leaves and values of a manifest take. */
static uint64_t
site_manifest_used(
	const struct wb_idb_manifest *manifest)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_value *value;
	uint64_t used;
	size_t i;
	size_t j;

	/* Each store's trees and values. */
	used = 0;
	for (i = 0; i < manifest->stores.count; i++) {
		store = wb_vector_at(&manifest->stores, i);
		used += site_tree_used(&store->data);
		used += site_tree_used(&store->back);
		for (j = 0; j < store->indexes.count; j++) {
			index = wb_vector_at(&store->indexes, j);
			used += site_tree_used(&index->tree);
		}
		for (j = 0; j < store->values.count; j++) {
			value = wb_vector_at(&store->values, j);
			used += value->length;
		}
	}

	/* Succeeded: their sum. */
	return used;
}

/* Gives the bytes of the leaves of one tree. */
static uint64_t
site_tree_used(
	const struct wb_idb_manifest_tree *tree)
{
	const struct wb_idb_manifest_leaf *leaf;
	uint64_t used;
	size_t i;

	/* Each leaf's record. */
	used = 0;
	for (i = 0; i < tree->leaves.count; i++) {
		leaf = wb_vector_at(&tree->leaves, i);
		used += leaf->length;
	}

	/* Succeeded: their sum. */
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
	uint64_t change;
	uint64_t now;
	int due;

	/* Only a listed database on disk. */
	database = entry->database;
	if (database == NULL || database->io == NULL)
		return;
	if (entry->gone != 0 || entry->pending != 0)
		return;

	/* A new manifest, and the bytes in C differ much: C is written again. */
	if (database->checkpoint == NULL && database->manifest.generation != entry->generation) {
		entry->generation = database->manifest.generation;
		listed = site_listed_number(site, entry->number);
		used = database->log_bytes + site_manifest_used(&database->manifest);
		if (listed != NULL) {
			change = used > listed->used ? used - listed->used : listed->used - used;
			if (change >= SITE_USED_STEP) {
				listed->used = used;
				site_dirty(site);
			}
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
		site_drop_entry(site, entry);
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
