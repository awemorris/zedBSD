/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The change of version of an IndexedDB database (storage/indexed-upgrade.h).
 *
 * A commit goes in stages: the V records of the transaction are written (the
 * batch of every writing transaction), then a running checkpoint is waited
 * for, then the builder of storage/indexed-checkpoint.h writes the leaves of
 * the draft, then M.  The step the database is at lives in upgrade->state.
 * Each failure before M removes what the change wrote; a failed M that may be
 * on the disk keeps it until the old M is written again.
 *
 * The shape of the new M is taken from the draft, but its values, generators
 * and counters are taken from the database at the time the leaves are built,
 * since a checkpoint may have ended since the transaction was opened.
 */

#include "storage/indexed-upgrade.h"

#include "storage/indexed-checkpoint.h"
#include "storage/indexed-room.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-name.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The leaves written in one call of the build. */
#define UPGRADE_STEP_LEAVES	8U

/* Where a change of version is. */
enum upgrade_state {
	UPGRADE_OPEN,		/* the transaction takes requests */
	UPGRADE_VALUES,		/* committing: its V records are on their way */
	UPGRADE_WAITING,	/* committing: a checkpoint runs */
	UPGRADE_BUILDING,	/* the leaves are being built */
	UPGRADE_LEAVES,		/* the leaves are on their way */
	UPGRADE_MANIFEST,	/* M is on its way */
	UPGRADE_RESTORE		/* M failed and may be on the disk: the old one is written again */
};

/* One change of version of a database. */
struct wb_idb_upgrade {
	struct wb_idb_transaction *transaction;
	struct wb_idb_manifest draft;		/* the shape being made, without leaves */
	uint64_t version;
	struct wb_idb_changes removed;		/* the V records of the stores removed */
	enum upgrade_state state;
	int flushing;				/* a checkpoint's M is being written from go_on */
	struct wb_idb_manifest next;		/* the new M while it is made */
	struct wb_buffer old_record;		/* the bytes of the M in use */
	uint64_t checksum;			/* of the new M */
	struct wb_idb_builder *builder;
	struct wb_idb_batch *batch;		/* of the leaves, while they are built */
	struct wb_idb_changes live;		/* the empty tables of the new shape */
	struct wb_idb_changes frozen;
	enum wb_idb_result result;		/* of a build that failed */
	uint64_t restore_after;			/* when the old M is written again */
	int restoring;				/* that write is on its way */
};

static enum wb_idb_result upgrade_open_checks(struct wb_idb_database *database, uint64_t version);
static struct wb_idb_upgrade *upgrade_of(struct wb_idb_transaction *transaction);
static int upgrade_same_name(const struct wb_units *first, const struct wb_units *second);
static int upgrade_store_named(const struct wb_idb_manifest *draft, const struct wb_units *name, uint32_t *id);
static int upgrade_index_named(const struct wb_idb_manifest_store *store, const struct wb_units *name, uint32_t *id);
static enum wb_idb_result upgrade_rename(struct wb_units *to, const struct wb_units *name);
static uint64_t upgrade_seed(const struct wb_idb_database *database, uint32_t id);
static void upgrade_commit_memory(struct wb_idb_database *database);
static void upgrade_start_build(struct wb_idb_database *database);
static enum wb_idb_result upgrade_prepare(struct wb_idb_database *database);
static enum wb_idb_result upgrade_prepare_store(struct wb_idb_database *database, struct wb_idb_manifest_store *store);
static void upgrade_build_failed(struct wb_idb_database *database, enum wb_idb_result result);
static void upgrade_leaves_done(void *context, enum wb_idb_result result);
static void upgrade_manifest_done(void *context, enum wb_idb_result result);
static void upgrade_succeed(struct wb_idb_database *database);
static void upgrade_land(struct wb_idb_database *database);
static void upgrade_fail(struct wb_idb_database *database, enum wb_idb_result result);
static void upgrade_remove_written(struct wb_idb_database *database);
static void upgrade_finish(struct wb_idb_database *database, enum wb_idb_result result);
static void upgrade_restore_write(struct wb_idb_database *database);
static void upgrade_restore_done(void *context, enum wb_idb_result result);
static void upgrade_restored(struct wb_idb_database *database);
static void upgrade_free(struct wb_idb_upgrade *upgrade);

/*
 * Makes a database that is not there yet.
 */
enum wb_idb_result
wb_idb_database_new(
	struct wb_idb_io *io,
	struct wb_idb_leaf_cache *cache,
	const struct wb_idb_name *name,
	uint64_t made,
	const struct wb_buffer *site,
	const struct wb_units *title,
	struct wb_idb_database **database)
{
	struct wb_idb_database *new_database;
	struct wb_idb_manifest *manifest;
	struct wb_idb_name prefix;
	enum wb_idb_result result;
	int error;

	/* Refuses missing arguments; a database on disk reads its leaves through a cache. */
	if (database == NULL)
		return WB_IDB_FAILED;
	*database = NULL;
	if (name == NULL || site == NULL || title == NULL)
		return WB_IDB_FAILED;
	if (io != NULL && cache == NULL)
		return WB_IDB_FAILED;

	/* Allocates it with empty members. */
	new_database = calloc(1, sizeof(*new_database));
	if (new_database == NULL)
		return WB_IDB_NO_MEMORY;
	new_database->io = io;
	new_database->cache = cache;
	new_database->name = *name;
	new_database->name.kind = 'b';
	new_database->name.number = 0;
	new_database->name.part = 0;
	prefix = new_database->name;
	prefix.kind = 'd';
	wb_idb_name_prefix(&prefix, 3, new_database->leaf_prefix);
	new_database->next_leaf = 1;
	new_database->next_value = 1;

	/* The manifest it starts from: no store, nothing applied. */
	manifest = &new_database->manifest;
	wb_idb_manifest_init(manifest);
	manifest->k = name->k;
	manifest->made = made;
	manifest->number = name->database;
	manifest->log_start = 1;
	manifest->next_leaf = 1;
	manifest->next_value = 1;
	manifest->next_store = 1;
	manifest->next_index = 1;
	error = wb_buffer_append(&manifest->site, site->data, site->length);
	if (error == 0)
		error = wb_units_append(&manifest->name, title->data, title->length);
	result = WB_IDB_NO_MEMORY;
	if (error == 0)
		result = wb_idb_changes_init(&new_database->live, manifest, name->k ^ name->database);
	if (result == WB_IDB_OK)
		result = wb_idb_changes_init(&new_database->frozen, manifest, name->k ^ ~name->database);
	if (result != WB_IDB_OK) {
		wb_idb_database_free(new_database);
		return result;
	}

	/* Succeeded: the caller owns it. */
	*database = new_database;
	return WB_IDB_OK;
}

/*
 * Opens the transaction that changes the version.
 */
enum wb_idb_result
wb_idb_upgrade_open(
	struct wb_idb_database *database,
	uint64_t version,
	struct wb_idb_transaction **transaction)
{
	struct wb_idb_transaction *made;
	struct wb_idb_upgrade *upgrade;
	enum wb_idb_result result;
	int error;

	/* Refuses missing arguments. */
	if (transaction == NULL)
		return WB_IDB_FAILED;
	*transaction = NULL;
	if (database == NULL)
		return WB_IDB_FAILED;

	/* What a change before still has to do, and the version asked. */
	result = upgrade_open_checks(database, version);
	if (result != WB_IDB_OK)
		return result;

	/* The transaction takes the changes of each store. */
	result = wb_idb_transaction_open(database, 1, &made);
	if (result != WB_IDB_OK)
		return result;

	/* The draft is the manifest's shape. */
	upgrade = calloc(1, sizeof(*upgrade));
	if (upgrade == NULL) {
		wb_idb_transaction_abort(made);
		return WB_IDB_NO_MEMORY;
	}
	wb_idb_manifest_init(&upgrade->draft);
	wb_idb_manifest_init(&upgrade->next);
	wb_vector_init(&upgrade->removed.stores, sizeof(struct wb_idb_store_changes));
	wb_vector_init(&upgrade->live.stores, sizeof(struct wb_idb_store_changes));
	wb_vector_init(&upgrade->frozen.stores, sizeof(struct wb_idb_store_changes));
	upgrade->version = version;
	upgrade->transaction = made;
	upgrade->state = UPGRADE_OPEN;
	error = wb_idb_manifest_copy(&database->manifest, &upgrade->draft, 0);
	if (error != 0) {
		upgrade_free(upgrade);
		wb_idb_transaction_abort(made);
		return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: the database changes its version until it is committed or aborted. */
	made->upgrade = upgrade;
	database->upgrade = upgrade;
	*transaction = made;
	return WB_IDB_OK;
}

/*
 * Makes an object store.
 */
enum wb_idb_result
wb_idb_upgrade_store_new(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_store_shape *shape,
	uint32_t *id)
{
	struct wb_idb_upgrade *upgrade;
	const struct wb_idb_manifest_store *store;
	enum wb_idb_result result;
	uint32_t new_id;
	uint32_t other;
	uint64_t seed;
	int named;
	int error;

	/* Refuses missing arguments and a transaction that does not change the version. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL || shape == NULL || id == NULL)
		return WB_IDB_FAILED;

	/* The name must be free and an id left. */
	named = upgrade_store_named(&upgrade->draft, &shape->name, &other);
	if (named != 0)
		return WB_IDB_EXISTS;
	if (upgrade->draft.next_store == UINT32_MAX)
		return WB_IDB_FAILED;

	/* The store in the draft. */
	new_id = upgrade->draft.next_store;
	error = wb_idb_manifest_add_store(&upgrade->draft, new_id, &shape->name, shape->auto_increment, &shape->path);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* Its empty changes in the transaction. */
	store = wb_idb_manifest_find_store(&upgrade->draft, new_id);
	seed = upgrade_seed(transaction->database, new_id);
	result = wb_idb_changes_add_store(&transaction->changes, store, seed);
	if (result != WB_IDB_OK) {
		wb_idb_manifest_remove_store(&upgrade->draft, new_id);
		return result;
	}

	/* Succeeded: the id is taken. */
	upgrade->draft.next_store++;
	*id = new_id;
	return WB_IDB_OK;
}

/*
 * Removes an object store.
 */
enum wb_idb_result
wb_idb_upgrade_store_remove(
	struct wb_idb_transaction *transaction,
	uint32_t store)
{
	struct wb_idb_upgrade *upgrade;
	const struct wb_idb_manifest_store *listed;
	int error;

	/* Only a store of the draft. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL)
		return WB_IDB_FAILED;
	listed = wb_idb_manifest_find_store(&upgrade->draft, store);
	if (listed == NULL)
		return WB_IDB_FAILED;

	/* Room for the values the transaction made in it, before anything moves. */
	error = wb_vector_reserve(&upgrade->removed.stores, 1);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: its changes keep only those values, and the draft forgets it. */
	wb_idb_changes_take_store(&transaction->changes, store, &upgrade->removed);
	wb_idb_manifest_remove_store(&upgrade->draft, store);
	return WB_IDB_OK;
}

/*
 * Renames an object store.
 */
enum wb_idb_result
wb_idb_upgrade_store_rename(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const struct wb_units *name)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest_store *listed;
	enum wb_idb_result result;
	uint32_t other;
	int named;

	/* Only a store of the draft. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL || name == NULL)
		return WB_IDB_FAILED;
	listed = wb_idb_manifest_find_store(&upgrade->draft, store);
	if (listed == NULL)
		return WB_IDB_FAILED;

	/* No other store may have the name. */
	named = upgrade_store_named(&upgrade->draft, name, &other);
	if (named != 0 && other != store)
		return WB_IDB_EXISTS;

	/* Succeeded or out of memory, as the copy said. */
	result = upgrade_rename(&listed->name, name);
	return result;
}

/*
 * Makes an index of a store.
 */
enum wb_idb_result
wb_idb_upgrade_index_new(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const struct wb_idb_index_shape *shape,
	uint32_t *id)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest_store *listed;
	struct wb_idb_store_changes *changes;
	enum wb_idb_result result;
	uint32_t new_id;
	uint32_t other;
	uint64_t seed;
	int named;
	int error;

	/* Refuses missing arguments and a store the draft lacks. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL || shape == NULL || id == NULL)
		return WB_IDB_FAILED;
	listed = wb_idb_manifest_find_store(&upgrade->draft, store);
	changes = wb_idb_changes_find(&transaction->changes, store);
	if (listed == NULL || changes == NULL)
		return WB_IDB_FAILED;

	/* The name must be free in the store and an id left. */
	named = upgrade_index_named(listed, &shape->name, &other);
	if (named != 0)
		return WB_IDB_EXISTS;
	if (upgrade->draft.next_index == UINT32_MAX)
		return WB_IDB_FAILED;

	/* The index in the draft. */
	new_id = upgrade->draft.next_index;
	error = wb_idb_manifest_add_index(listed, new_id, &shape->name, shape->unique, shape->multi_entry, &shape->path);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* Its empty layer in the transaction. */
	seed = upgrade_seed(transaction->database, new_id);
	result = wb_idb_changes_add_index(changes, new_id, seed);
	if (result != WB_IDB_OK) {
		wb_idb_manifest_remove_index(listed, new_id);
		return result;
	}

	/* Succeeded: the id is taken. */
	upgrade->draft.next_index++;
	*id = new_id;
	return WB_IDB_OK;
}

/*
 * Puts the next records of a store into an index.
 */
enum wb_idb_result
wb_idb_upgrade_index_step(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	struct wb_buffer *after,
	int *finished)
{
	struct wb_idb_upgrade *upgrade;
	enum wb_idb_result result;

	/* Only a change of version builds indexes. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL || after == NULL || finished == NULL)
		return WB_IDB_FAILED;

	/* The records are read and changed as a request does it. */
	result = wb_idb_transaction_index_build(transaction, store, index, after, finished);
	return result;
}

/*
 * Removes an index.
 */
enum wb_idb_result
wb_idb_upgrade_index_remove(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest_store *listed;
	struct wb_idb_manifest_index *found;
	struct wb_idb_store_changes *changes;

	/* Only an index of the draft. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL)
		return WB_IDB_FAILED;
	listed = wb_idb_manifest_find_store(&upgrade->draft, store);
	found = wb_idb_manifest_find_index(listed, index);
	changes = wb_idb_changes_find(&transaction->changes, store);
	if (found == NULL || changes == NULL)
		return WB_IDB_FAILED;

	/* Succeeded: the back items may still name it, which readers skip. */
	wb_idb_manifest_remove_index(listed, index);
	wb_idb_changes_remove_index(changes, index);
	return WB_IDB_OK;
}

/*
 * Renames an index.
 */
enum wb_idb_result
wb_idb_upgrade_index_rename(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	const struct wb_units *name)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest_store *listed;
	struct wb_idb_manifest_index *found;
	enum wb_idb_result result;
	uint32_t other;
	int named;

	/* Only an index of the draft. */
	upgrade = upgrade_of(transaction);
	if (upgrade == NULL || name == NULL)
		return WB_IDB_FAILED;
	listed = wb_idb_manifest_find_store(&upgrade->draft, store);
	found = wb_idb_manifest_find_index(listed, index);
	if (found == NULL)
		return WB_IDB_FAILED;

	/* No other index of the store may have the name. */
	named = upgrade_index_named(listed, name, &other);
	if (named != 0 && other != index)
		return WB_IDB_EXISTS;

	/* Succeeded or out of memory, as the copy said. */
	result = upgrade_rename(&found->name, name);
	return result;
}

/*
 * Gives the shape a transaction works on.
 */
const struct wb_idb_manifest *
wb_idb_transaction_shape(
	const struct wb_idb_transaction *transaction)
{
	/* The draft of a change of version, else the database's manifest. */
	if (transaction->upgrade != NULL)
		return &transaction->upgrade->draft;
	return &transaction->database->manifest;
}

/*
 * Commits a change of version.
 */
void
wb_idb_upgrade_commit(
	struct wb_idb_transaction *transaction,
	void (*done)(void *context, enum wb_idb_result result),
	void *context)
{
	struct wb_idb_database *database;
	struct wb_idb_upgrade *upgrade;

	/* The done comes once, when the version changed or did not. */
	database = transaction->database;
	upgrade = transaction->upgrade;
	transaction->done = done;
	transaction->context = context;

	/* A database in memory only changes at once. */
	if (database->io == NULL) {
		upgrade_commit_memory(database);
		return;
	}

	/* Waits for its V records first. */
	upgrade->state = UPGRADE_VALUES;
	wb_idb_batch_close(transaction->batch);
}

/*
 * Takes back a change of version.
 */
void
wb_idb_upgrade_abort(
	struct wb_idb_transaction *transaction)
{
	struct wb_idb_database *database;
	struct wb_idb_upgrade *upgrade;

	/* The V records of the stores removed are named by nothing now. */
	database = transaction->database;
	upgrade = transaction->upgrade;
	wb_idb_database_remove_values(database, &upgrade->removed);

	/* The draft goes; the rest is an ordinary transaction's abort. */
	database->upgrade = NULL;
	transaction->upgrade = NULL;
	upgrade_free(upgrade);
	wb_idb_transaction_abort(transaction);
}

/*
 * Takes the outcome of the V records.
 */
void
wb_idb_upgrade_values_done(
	struct wb_idb_transaction *transaction,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;

	/* V records that failed fail the change. */
	database = transaction->database;
	if (result != WB_IDB_OK) {
		upgrade_fail(database, result);
		return;
	}

	/* A checkpoint that runs is waited for. */
	transaction->upgrade->state = UPGRADE_WAITING;
	wb_idb_upgrade_go_on(database);
}

/*
 * Goes on with a commit that waited for a checkpoint.
 */
void
wb_idb_upgrade_go_on(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	enum wb_idb_result result;
	int rewriting;

	/* Only a commit that waits; not from the write this function makes itself. */
	upgrade = database->upgrade;
	if (upgrade == NULL || upgrade->state != UPGRADE_WAITING)
		return;
	if (upgrade->flushing != 0)
		return;

	/* A damaged leaf leaves nothing to build from. */
	if (database->lost != 0) {
		upgrade_fail(database, WB_IDB_LOST);
		return;
	}

	/*
	 * A checkpoint that still runs ends later.  One that waits to write its M
	 * again is tried once now; the change does not wait for it.
	 */
	if (database->checkpoint != NULL) {
		rewriting = wb_idb_checkpoint_rewriting(database);
		if (rewriting == 0)
			return;
		upgrade->flushing = 1;
		result = wb_idb_checkpoint_flush(database);
		upgrade->flushing = 0;
		if (result != WB_IDB_OK) {
			upgrade_fail(database, WB_IDB_FAILED);
			return;
		}
	}

	/* Nothing holds it now. */
	upgrade_start_build(database);
}

/*
 * Goes on with the build or the write of the old M.
 */
void
wb_idb_upgrade_run(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	enum wb_idb_result result;
	uint64_t now;
	int finished;

	/* Nothing changes. */
	upgrade = database->upgrade;
	if (upgrade == NULL)
		return;

	/* The old M is written again once its delay passed. */
	if (upgrade->state == UPGRADE_RESTORE) {
		if (upgrade->restoring != 0)
			return;
		now = wb_idb_io_now_ms(database->io);
		if (now >= upgrade->restore_after)
			upgrade_restore_write(database);
		return;
	}
	if (upgrade->state != UPGRADE_BUILDING)
		return;

	/* A few leaves more; the batch is closed when all are built or one failed. */
	finished = 0;
	result = wb_idb_builder_run(upgrade->builder, UPGRADE_STEP_LEAVES, &finished);
	if (result == WB_IDB_OK && finished == 0)
		return;
	if (result != WB_IDB_OK) {
		upgrade_build_failed(database, result);
		return;
	}
	upgrade->state = UPGRADE_LEAVES;
	wb_idb_batch_close(upgrade->batch);
	upgrade->batch = NULL;
}

/*
 * How long until the change of version has something to do by itself.
 */
uint32_t
wb_idb_upgrade_wait_ms(
	const struct wb_idb_database *database)
{
	const struct wb_idb_upgrade *upgrade;
	uint64_t now;
	size_t waiting;

	/* Nothing changes. */
	upgrade = database->upgrade;
	if (upgrade == NULL || database->io == NULL)
		return UINT32_MAX;

	/* A build goes on as soon as the queue keeps up. */
	if (upgrade->state == UPGRADE_BUILDING) {
		waiting = wb_idb_io_waiting(database->io);
		if (waiting > WB_IDB_BUILDER_WAITING_MAX)
			return UINT32_MAX;
		return 0;
	}

	/* The old M again after its delay; everything else waits for the disk. */
	if (upgrade->state != UPGRADE_RESTORE || upgrade->restoring != 0)
		return UINT32_MAX;
	now = wb_idb_io_now_ms(database->io);
	if (now >= upgrade->restore_after)
		return 0;
	return (uint32_t)(upgrade->restore_after - now);
}

/*
 * Frees the change of version of a database that is freed.
 */
void
wb_idb_database_release_upgrade(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;

	/* None runs. */
	upgrade = database->upgrade;
	if (upgrade == NULL)
		return;

	/*
	 * A batch on its way belongs to the layer below: a database that is busy
	 * is freed only when that layer is closed next, which runs no done.
	 */
	database->upgrade = NULL;
	upgrade->transaction->upgrade = NULL;
	wb_idb_transaction_free(upgrade->transaction);
	upgrade_free(upgrade);
}

/* Tells whether a change of version can be opened, writing the old M first when one waits for it. */
static enum wb_idb_result
upgrade_open_checks(
	struct wb_idb_database *database,
	uint64_t version)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;

	/* A damaged database changes no more. */
	if (database->lost != 0)
		return WB_IDB_LOST;

	/* Only one at a time; one that writes its old M again is tried once now. */
	upgrade = database->upgrade;
	if (upgrade != NULL) {
		if (upgrade->state != UPGRADE_RESTORE || upgrade->restoring != 0)
			return WB_IDB_FAILED;
		name = database->name;
		name.kind = 'b';
		wb_idb_name_write(&name, text);
		result = wb_idb_io_write_now(database->io, text, upgrade->old_record.data, upgrade->old_record.length);
		if (result == WB_IDB_STOPPED)
			return result;
		if (result != WB_IDB_OK)
			return WB_IDB_FAILED;
		upgrade_restored(database);
	}

	/* A checkpoint that waits to write its M again is tried once too. */
	result = wb_idb_checkpoint_flush(database);
	if (result == WB_IDB_STOPPED)
		return result;
	if (result != WB_IDB_OK)
		return WB_IDB_FAILED;

	/* The version goes up. */
	if (version <= database->manifest.version)
		return WB_IDB_FAILED;

	/* Succeeded: it can be opened. */
	return WB_IDB_OK;
}

/* Gives the change of version of a transaction that still takes requests, or NULL. */
static struct wb_idb_upgrade *
upgrade_of(
	struct wb_idb_transaction *transaction)
{
	/* Only an open change of version takes a change of the shape. */
	if (transaction == NULL || transaction->upgrade == NULL)
		return NULL;
	if (transaction->upgrade->state != UPGRADE_OPEN)
		return NULL;
	return transaction->upgrade;
}

/* Tells whether two names are the same code units. */
static int
upgrade_same_name(
	const struct wb_units *first,
	const struct wb_units *second)
{
	int order;

	/* The lengths first; an empty name has no units to compare. */
	if (first->length != second->length)
		return 0;
	if (first->length == 0)
		return 1;
	order = memcmp(first->data, second->data, first->length * sizeof(*first->data));
	return order == 0;
}

/* Finds the store of the draft that has a name. */
static int
upgrade_store_named(
	const struct wb_idb_manifest *draft,
	const struct wb_units *name,
	uint32_t *id)
{
	const struct wb_idb_manifest_store *store;
	size_t i;
	int same;

	/* Every store, which are few. */
	for (i = 0; i < draft->stores.count; i++) {
		store = wb_vector_at(&draft->stores, i);
		same = upgrade_same_name(&store->name, name);
		if (same != 0) {
			*id = store->id;
			return 1;
		}
	}

	/* Succeeded: the name is free. */
	return 0;
}

/* Finds the index of a store that has a name. */
static int
upgrade_index_named(
	const struct wb_idb_manifest_store *store,
	const struct wb_units *name,
	uint32_t *id)
{
	const struct wb_idb_manifest_index *index;
	size_t i;
	int same;

	/* Every index of the store. */
	for (i = 0; i < store->indexes.count; i++) {
		index = wb_vector_at(&store->indexes, i);
		same = upgrade_same_name(&index->name, name);
		if (same != 0) {
			*id = index->id;
			return 1;
		}
	}

	/* Succeeded: the name is free. */
	return 0;
}

/* Puts a copy of a name in the place of another; on failure the old one stays. */
static enum wb_idb_result
upgrade_rename(
	struct wb_units *to,
	const struct wb_units *name)
{
	struct wb_units copy;
	int error;

	/* The new one is made apart, also when it is the same one. */
	wb_units_init(&copy);
	error = wb_units_append(&copy, name->data, name->length);
	if (error != 0) {
		wb_units_release(&copy);
		return WB_IDB_NO_MEMORY;
	}

	/* Succeeded: it takes the old one's place. */
	wb_units_release(to);
	*to = copy;
	return WB_IDB_OK;
}

/* Gives the seed of the tables of a new store or index. */
static uint64_t
upgrade_seed(
	const struct wb_idb_database *database,
	uint32_t id)
{
	/* Apart from the seeds of the other tables of the database. */
	return database->name.k + database->name.database + (uint64_t)id * 1000U + 7U;
}

/* Changes the version of a database in memory only: no D and no M. */
static void
upgrade_commit_memory(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	enum wb_idb_result result;

	/* The empty tables of the new shape are taken first, so that the rest cannot fail. */
	upgrade = database->upgrade;
	upgrade->draft.version = upgrade->version;
	upgrade->draft.generation = database->manifest.generation + 1U;
	result = wb_idb_changes_init(&upgrade->live, &upgrade->draft, database->name.k ^ database->name.database);
	if (result == WB_IDB_OK)
		result = wb_idb_changes_init(&upgrade->frozen, &upgrade->draft, database->name.k ^ ~database->name.database);
	if (result != WB_IDB_OK) {
		upgrade_fail(database, result);
		return;
	}

	/* What the tables held and what the transaction changed, over them; removed stores are left out. */
	wb_idb_changes_merge(&upgrade->live, &database->live);
	wb_idb_changes_merge(&upgrade->live, &upgrade->transaction->changes);

	/* The draft is the manifest now. */
	upgrade_land(database);
	wb_idb_manifest_release(&database->manifest);
	database->manifest = upgrade->draft;
	wb_idb_manifest_init(&upgrade->draft);
	wb_idb_changes_release(&database->live);
	database->live = upgrade->live;
	wb_vector_init(&upgrade->live.stores, sizeof(struct wb_idb_store_changes));
	wb_idb_changes_release(&database->frozen);
	database->frozen = upgrade->frozen;
	wb_vector_init(&upgrade->frozen.stores, sizeof(struct wb_idb_store_changes));
	wb_idb_database_recount(database);

	/* Succeeded. */
	upgrade_finish(database, WB_IDB_OK);
}

/* Makes the new manifest and starts the build of its leaves. */
static void
upgrade_start_build(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_changes *sets[2];
	enum wb_idb_result result;

	/* The shape, values and counters of the new M, and the old M's bytes. */
	upgrade = database->upgrade;
	result = upgrade_prepare(database);
	if (result == WB_IDB_OK)
		result = wb_idb_batch_open(database->io, upgrade_leaves_done, database, &upgrade->batch);
	if (result != WB_IDB_OK) {
		upgrade_fail(database, result);
		return;
	}

	/* The transaction's changes over the live table; no frozen one is left. */
	sets[0] = &upgrade->transaction->changes;
	sets[1] = &database->live;
	upgrade->state = UPGRADE_BUILDING;
	result = wb_idb_builder_open(database, sets, 2, &upgrade->next, upgrade->batch, &upgrade->builder);
	if (result != WB_IDB_OK) {
		upgrade_build_failed(database, result);
		return;
	}

	/* The first leaves. */
	wb_idb_upgrade_run(database);
}

/* Makes the new manifest without its leaves, the empty tables of its shape and the bytes of the old M. */
static enum wb_idb_result
upgrade_prepare(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest_store *store;
	enum wb_idb_result result;
	uint64_t before;
	size_t i;
	int error;

	/* The shape is the draft's. */
	upgrade = database->upgrade;
	error = wb_idb_manifest_copy(&upgrade->draft, &upgrade->next, 0);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Each store's generator and values, as the database has them now. */
	for (i = 0; i < upgrade->next.stores.count; i++) {
		store = wb_vector_at(&upgrade->next.stores, i);
		result = upgrade_prepare_store(database, store);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The new version, and a log chain no record made before can follow. */
	error = wb_idb_io_random(database->io, &before, sizeof(before));
	if (error != 0)
		return WB_IDB_FAILED;
	upgrade->next.version = upgrade->version;
	upgrade->next.log_start = database->log_number + 1U;
	upgrade->next.log_before = before;

	/* The tables of the new shape, so that the success needs no memory. */
	result = wb_idb_changes_init(&upgrade->live, &upgrade->next, database->name.k ^ database->name.database);
	if (result == WB_IDB_OK)
		result = wb_idb_changes_init(&upgrade->frozen, &upgrade->next, database->name.k ^ ~database->name.database);
	if (result != WB_IDB_OK)
		return result;

	/* The old M, to write it again if the new one fails; a new database has none. */
	if (database->manifest.version == 0)
		return WB_IDB_OK;
	error = wb_idb_manifest_write(&database->manifest, &upgrade->old_record);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* Succeeded: only the leaves are missing. */
	return WB_IDB_OK;
}

/* Sets one new store's generator and values: the manifest's, then the live marks, then the transaction's. */
static enum wb_idb_result
upgrade_prepare_store(
	struct wb_idb_database *database,
	struct wb_idb_manifest_store *store)
{
	const struct wb_idb_manifest_store *old;
	const struct wb_idb_manifest_value *value;
	struct wb_idb_changes *sets[2];
	struct wb_idb_store_changes *changes;
	enum wb_idb_result result;
	size_t i;
	int error;

	/* The values of the draft are those of when it was opened: they are taken again. */
	wb_vector_clear(&store->values);
	old = wb_idb_manifest_find_store(&database->manifest, store->id);
	if (old != NULL) {
		for (i = 0; i < old->values.count; i++) {
			value = wb_vector_at(&old->values, i);
			error = wb_vector_push(&store->values, value);
			if (error != 0)
				return WB_IDB_NO_MEMORY;
		}
		store->next_key = old->next_key;
	}

	/* The marks over them, the live table's first. */
	sets[0] = &database->live;
	sets[1] = &database->upgrade->transaction->changes;
	for (i = 0; i < 2; i++) {
		changes = wb_idb_changes_find(sets[i], store->id);
		if (changes == NULL)
			continue;
		if (changes->next_key != 0 && store->auto_increment != 0)
			store->next_key = changes->next_key;
		result = wb_idb_checkpoint_values(store, &changes->values);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Succeeded. */
	return WB_IDB_OK;
}

/* Gives a build up through the done of its batch. */
static void
upgrade_build_failed(
	struct wb_idb_database *database,
	enum wb_idb_result result)
{
	struct wb_idb_upgrade *upgrade;

	/* What was not sent is dropped; the done removes what was. */
	upgrade = database->upgrade;
	upgrade->result = result;
	upgrade->state = UPGRADE_LEAVES;
	wb_idb_batch_cancel(upgrade->batch);
	wb_idb_batch_close(upgrade->batch);
	upgrade->batch = NULL;
}

/* Writes M once every leaf is on the disk. */
static void
upgrade_leaves_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_batch *batch;
	struct wb_idb_name name;
	struct wb_buffer record;
	char text[WB_IDB_NAME_MAX];
	int error;

	/* A build that failed, or of a database deleted meanwhile, gives up, however the writes went. */
	database = context;
	upgrade = database->upgrade;
	if (upgrade->result != WB_IDB_OK)
		result = upgrade->result;
	if (database->removed != 0)
		result = WB_IDB_FAILED;
	if (result != WB_IDB_OK) {
		upgrade_fail(database, result);
		return;
	}

	/* The manifest of the new leaves. */
	upgrade->next.next_leaf = database->next_leaf;
	upgrade->next.next_value = database->next_value;
	upgrade->next.generation = database->manifest.generation + 1U;
	wb_buffer_init(&record);
	error = wb_idb_manifest_write(&upgrade->next, &record);
	if (error == 0)
		error = wb_idb_record_checksum(record.data, record.length, &upgrade->checksum);
	if (error != 0) {
		wb_buffer_release(&record);
		result = WB_IDB_FAILED;
		if (error == ENOMEM)
			result = WB_IDB_NO_MEMORY;
		if (error == EFBIG)
			result = WB_IDB_FULL;
		upgrade_fail(database, result);
		return;
	}

	/* The point where the change takes effect: M in a batch of its own. */
	result = wb_idb_batch_open(database->io, upgrade_manifest_done, database, &batch);
	if (result != WB_IDB_OK) {
		wb_buffer_release(&record);
		upgrade_fail(database, result);
		return;
	}
	upgrade->state = UPGRADE_MANIFEST;
	name = database->name;
	name.kind = 'b';
	wb_idb_name_write(&name, text);
	result = wb_idb_batch_write(batch, text, &record);
	if (result != WB_IDB_OK)
		wb_idb_batch_cancel(batch);
	wb_idb_batch_close(batch);
}

/* Takes the outcome of M. */
static void
upgrade_manifest_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_transaction *transaction;
	void (*done)(void *context, enum wb_idb_result result);
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	int placed;

	/* The new M is in use. */
	database = context;
	upgrade = database->upgrade;
	if (result == WB_IDB_OK) {
		upgrade_succeed(database);
		return;
	}

	/* A new database is taken away whole later: nothing of it is removed here. */
	if (database->manifest.version == 0) {
		upgrade_finish(database, result);
		return;
	}

	/* The old M still there: nothing happened. */
	name = database->name;
	name.kind = 'b';
	wb_idb_name_write(&name, text);
	placed = wb_idb_io_placed(database->io, text, 1, database->manifest_checksum);
	if (placed == 0) {
		upgrade_fail(database, result);
		return;
	}

	/* The new one may be on the disk: the old one is written again, nothing is removed yet. */
	upgrade->state = UPGRADE_RESTORE;
	upgrade->restore_after = wb_idb_io_now_ms(database->io) + WB_IDB_UPGRADE_AGAIN_MS;
	transaction = upgrade->transaction;
	done = transaction->done;
	context = transaction->context;
	transaction->done = NULL;
	if (done != NULL)
		done(context, result);
}

/* Puts the new M in use and removes what only the old one and the tables named. */
static void
upgrade_succeed(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_manifest old;
	struct wb_idb_changes *sets[3];
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	uint64_t number;

	/* The manifest in memory changes with the one on the disk. */
	upgrade = database->upgrade;
	old = database->manifest;
	database->manifest = upgrade->next;
	wb_idb_manifest_init(&upgrade->next);
	database->manifest_checksum = upgrade->checksum;

	/* The log records the leaves cover. */
	name = database->name;
	name.kind = 'a';
	for (number = old.log_start; number < database->manifest.log_start; number++) {
		name.number = number;
		wb_idb_name_write(&name, text);
		wb_idb_io_remove(database->io, text);
	}

	/* The old leaves and the values no longer named, before the tables that name them go. */
	sets[0] = &upgrade->transaction->changes;
	sets[1] = &upgrade->removed;
	sets[2] = &database->live;
	wb_idb_database_forget(database, &old, sets, 3);
	wb_idb_manifest_release(&old);

	/* The tables of the new shape start empty, after the new log chain's start. */
	wb_idb_changes_release(&database->live);
	database->live = upgrade->live;
	wb_vector_init(&upgrade->live.stores, sizeof(struct wb_idb_store_changes));
	wb_idb_changes_release(&database->frozen);
	database->frozen = upgrade->frozen;
	wb_vector_init(&upgrade->frozen.stores, sizeof(struct wb_idb_store_changes));
	database->log_checksum = database->manifest.log_before;
	database->log_bytes = 0;
	database->log_count = 0;
	database->full = 0;
	database->held = 0;
	database->checkpoint_delay = 0;
	database->checkpoint_after = 0;
	database->written_ms = wb_idb_io_now_ms(database->io);
	upgrade_land(database);

	/* Succeeded. */
	upgrade_finish(database, WB_IDB_OK);
}

/* Moves the bytes a change of version took into the settled ones: its M is on the disk. */
static void
upgrade_land(
	struct wb_idb_database *database)
{
	struct wb_idb_transaction *transaction;

	/* Without a room nothing was taken. */
	transaction = database->upgrade->transaction;
	if (database->room == NULL)
		return;
	wb_idb_room_land(database->room, transaction->taken);
	database->counted = wb_idb_room_add(database->counted, transaction->taken);
	transaction->taken = 0;
}

/* Gives a change of version up: what it wrote goes, and the database keeps the old version. */
static void
upgrade_fail(
	struct wb_idb_database *database,
	enum wb_idb_result result)
{
	/* Nothing names the leaves and the values it wrote. */
	upgrade_remove_written(database);

	/* The done says why. */
	upgrade_finish(database, result);
}

/* Removes the leaves and the values a change of version wrote. */
static void
upgrade_remove_written(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;

	/* The builder knows its leaves, the transaction and the removed stores their values. */
	upgrade = database->upgrade;
	wb_idb_builder_remove(upgrade->builder);
	wb_idb_database_remove_values(database, &upgrade->transaction->changes);
	wb_idb_database_remove_values(database, &upgrade->removed);
}

/* Ends a change of version and tells its transaction's done, last of all. */
static void
upgrade_finish(
	struct wb_idb_database *database,
	enum wb_idb_result result)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_transaction *transaction;
	void (*done)(void *context, enum wb_idb_result result);
	void *context;

	/* The database is the old or the new one from here; the done may start the next transaction. */
	upgrade = database->upgrade;
	transaction = upgrade->transaction;
	done = transaction->done;
	context = transaction->context;
	database->upgrade = NULL;
	transaction->upgrade = NULL;
	wb_idb_transaction_free(transaction);
	upgrade_free(upgrade);
	if (done != NULL)
		done(context, result);
}

/* Gives the bytes of the old M to the queue again. */
static void
upgrade_restore_write(
	struct wb_idb_database *database)
{
	struct wb_idb_upgrade *upgrade;
	struct wb_idb_batch *batch;
	struct wb_idb_name name;
	struct wb_buffer copy;
	char text[WB_IDB_NAME_MAX];
	enum wb_idb_result result;
	int error;

	/* A deleted database takes no M any more: what the change wrote goes. */
	if (database->removed != 0) {
		upgrade_restored(database);
		return;
	}

	/* A copy, since the same bytes may have to be written again. */
	upgrade = database->upgrade;
	wb_buffer_init(&copy);
	error = wb_buffer_append(&copy, upgrade->old_record.data, upgrade->old_record.length);
	result = WB_IDB_NO_MEMORY;
	if (error == 0)
		result = wb_idb_batch_open(database->io, upgrade_restore_done, database, &batch);
	if (result != WB_IDB_OK) {
		wb_buffer_release(&copy);
		upgrade->restore_after = wb_idb_io_now_ms(database->io) + WB_IDB_UPGRADE_AGAIN_MS;
		return;
	}

	/* The done says how it went. */
	upgrade->restoring = 1;
	name = database->name;
	name.kind = 'b';
	wb_idb_name_write(&name, text);
	result = wb_idb_batch_write(batch, text, &copy);
	if (result != WB_IDB_OK)
		wb_idb_batch_cancel(batch);
	wb_idb_batch_close(batch);
}

/* Takes the outcome of the old M written again. */
static void
upgrade_restore_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_upgrade *upgrade;

	/* One change of version waits for it: no other can be opened while it is on its way. */
	database = context;
	upgrade = database->upgrade;
	upgrade->restoring = 0;
	if (result != WB_IDB_OK) {
		upgrade->restore_after = wb_idb_io_now_ms(database->io) + WB_IDB_UPGRADE_AGAIN_MS;
		return;
	}

	/* Succeeded: the disk holds the old M again. */
	upgrade_restored(database);
}

/* Ends a change of version whose old M is on the disk again. */
static void
upgrade_restored(
	struct wb_idb_database *database)
{
	/* Its done ran when M failed; what it wrote can go now. */
	upgrade_remove_written(database);
	upgrade_finish(database, WB_IDB_FAILED);
}

/* Frees a change of version; its transaction is the caller's. */
static void
upgrade_free(
	struct wb_idb_upgrade *upgrade)
{
	/* The draft, the new manifest, the old bytes, the builder and the tables. */
	wb_idb_manifest_release(&upgrade->draft);
	wb_idb_manifest_release(&upgrade->next);
	wb_buffer_release(&upgrade->old_record);
	wb_idb_builder_free(upgrade->builder);
	wb_idb_changes_release(&upgrade->removed);
	wb_idb_changes_release(&upgrade->live);
	wb_idb_changes_release(&upgrade->frozen);
	free(upgrade);
}
