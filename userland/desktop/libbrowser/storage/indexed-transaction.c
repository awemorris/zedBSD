/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The changes of one transaction: puts, deletes and clears gathered in the
 * layers of the transaction, over what the database holds.
 *
 * Each request is made whole before any of it happens: the changes of the
 * trees, the values it drops and the V records it makes are collected, their
 * size is checked, the V records are given to the batch, and only then are
 * the changes put into the layers, which cannot fail.
 *
 * A put (and a step of an index build) takes the bytes it adds from the
 * database's room before it gives a V record to the batch; the transaction
 * gives them back when it is freed, unless its commit moved them into the
 * settled bytes first.  A delete or a clear takes nothing.
 */

#include "storage/indexed-transaction.h"

#include "storage/indexed-back.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-key.h"
#include "storage/indexed-name.h"
#include "storage/indexed-room.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "storage/records.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* One change of a tree a request will make: not yet in its layer. */
struct transaction_change {
	struct wb_idb_layer *layer;
	struct wb_idb_entry *entry;
};

/* One value of V records a request makes; the bytes are borrowed until they are written. */
struct transaction_value {
	uint64_t number;
	const unsigned char *bytes;
	size_t length;
	struct wb_idb_value_mark *mark;
};

/* What one request will do, made whole before any of it happens. */
struct transaction_request {
	struct wb_idb_transaction *transaction;
	struct wb_idb_store_changes *store;
	const struct wb_idb_manifest_store *listed;
	struct wb_vector changes;	/* struct transaction_change */
	struct wb_vector drops;		/* struct wb_idb_value_mark * */
	struct wb_vector values;	/* struct transaction_value */
	size_t bytes;			/* of the entries of the changes */
	int adds;			/* a put or an index build: its bytes are taken from the room */
	uint64_t handed;		/* of the values whose V records went to the batch */
};

static enum wb_idb_result transaction_start(struct transaction_request *request, struct wb_idb_transaction *transaction, uint32_t store);
static enum wb_idb_result transaction_add(struct transaction_request *request, uint32_t tree, uint32_t index, const struct wb_idb_leaf_item *item, int put, int existed);
static enum wb_idb_result transaction_drop(struct transaction_request *request, uint64_t number);
static enum wb_idb_result transaction_value(struct transaction_request *request, struct wb_idb_leaf_item *item, const unsigned char *bytes, size_t length);
static enum wb_idb_result transaction_apply(struct transaction_request *request);
static enum wb_idb_result transaction_take(struct transaction_request *request, uint64_t *taken);
static enum wb_idb_result transaction_write_values(struct transaction_request *request);
static enum wb_idb_result transaction_write_value(struct transaction_request *request, const struct transaction_value *value);
static void transaction_release(struct transaction_request *request);
static enum wb_idb_result transaction_put_record(struct transaction_request *request, const struct wb_idb_put *put, struct wb_idb_key_list *lists, struct wb_buffer *back);
static enum wb_idb_result transaction_keys(const struct wb_idb_manifest_store *store, const struct wb_idb_put *put, struct wb_idb_key_list *lists);
static enum wb_idb_result transaction_index_keys(const struct wb_idb_value *value, const struct wb_idb_manifest_index *index, const struct wb_idb_injected *injected, struct wb_idb_key_list *list);
static enum wb_idb_result transaction_unique(struct transaction_request *request, const struct wb_idb_put *put, const struct wb_idb_key_list *lists);
static enum wb_idb_result transaction_taken(struct transaction_request *request, uint32_t index, const unsigned char *key, size_t length, const struct wb_idb_put *put);
static enum wb_idb_result transaction_old_back(struct transaction_request *request, const unsigned char *key, size_t length, struct wb_buffer *back, int *present);
static enum wb_idb_result transaction_old_run(const struct wb_buffer *back, uint32_t index, struct wb_idb_back_run *run);
static enum wb_idb_result transaction_index_changes(struct transaction_request *request, const struct wb_idb_manifest_index *index, const struct wb_idb_put *put, const struct wb_idb_key_list *list, const struct wb_idb_back_run *old);
static enum wb_idb_result transaction_index_put(struct transaction_request *request, uint32_t index, const struct wb_idb_key_writer *key, const struct wb_idb_put *put, int was_there);
static enum wb_idb_result transaction_index_remove(struct transaction_request *request, uint32_t index, const unsigned char *key, size_t length, const unsigned char *primary, size_t primary_length);
static enum wb_idb_result transaction_delete_record(struct transaction_request *request, const struct wb_idb_seen *data, struct wb_buffer *back);
static enum wb_idb_result transaction_index_record(struct wb_idb_transaction *transaction, uint32_t store, uint32_t index, const struct wb_idb_seen *data);
static enum wb_idb_result transaction_index_one(struct transaction_request *request, struct wb_idb_manifest_index *index, const struct wb_idb_put *put, struct wb_idb_key_list *list);
static enum wb_idb_result transaction_drop_back(struct transaction_request *request, const unsigned char *key, size_t length);
static int transaction_join(struct wb_buffer *out, const unsigned char *first, size_t first_length, const unsigned char *second, size_t second_length);
static int transaction_beyond(const struct wb_idb_range *range, const unsigned char *key, size_t length);

/*
 * Opens a transaction.
 */
enum wb_idb_result
wb_idb_transaction_open(
	struct wb_idb_database *database,
	int write,
	struct wb_idb_transaction **transaction)
{
	struct wb_idb_transaction *made;
	int result;

	/* Refuses missing arguments. */
	if (transaction == NULL)
		return WB_IDB_FAILED;
	*transaction = NULL;
	if (database == NULL)
		return WB_IDB_FAILED;

	/* Allocates it with no change. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return WB_IDB_NO_MEMORY;
	made->database = database;
	made->write = write != 0;
	made->values_result = WB_IDB_OK;

	/* A writing one takes its changes, and the batch that will tell the outcome of its V records. */
	if (made->write != 0) {
		result = wb_idb_changes_init(&made->changes, &database->manifest, database->name.k + database->name.database + 7U);
		if (result != WB_IDB_OK) {
			free(made);
			return result;
		}
		if (database->io != NULL) {
			result = wb_idb_batch_open(database->io, wb_idb_commit_values_done, made, &made->batch);
			if (result != WB_IDB_OK) {
				wb_idb_transaction_free(made);
				return result;
			}
		}
	}

	/* Succeeded: the caller owns the transaction. */
	*transaction = made;
	return WB_IDB_OK;
}

/*
 * Puts one record.
 */
enum wb_idb_result
wb_idb_transaction_put(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_put *put)
{
	struct transaction_request request;
	struct wb_idb_key_list *lists;
	struct wb_buffer back;
	enum wb_idb_result result;
	size_t count;
	size_t i;

	/* Refuses missing arguments and an empty key or value. */
	if (put == NULL || put->key == NULL || put->key_length == 0)
		return WB_IDB_FAILED;
	if (put->value == NULL || put->length == 0)
		return WB_IDB_FAILED;
	result = transaction_start(&request, transaction, put->store);
	if (result != WB_IDB_OK)
		return result;
	request.adds = 1;

	/* One key list an index of the store. */
	lists = NULL;
	count = request.listed->indexes.count;
	if (count != 0) {
		lists = calloc(count, sizeof(*lists));
		if (lists == NULL) {
			transaction_release(&request);
			return WB_IDB_NO_MEMORY;
		}
		for (i = 0; i < count; i++)
			wb_idb_key_list_init(&lists[i]);
	}

	/* Makes the whole request, then lets it happen. */
	wb_buffer_init(&back);
	result = transaction_put_record(&request, put, lists, &back);
	if (result == WB_IDB_OK)
		result = transaction_apply(&request);

	/* Frees what the request used. */
	wb_buffer_release(&back);
	for (i = 0; i < count; i++)
		wb_idb_key_list_release(&lists[i]);
	free(lists);
	transaction_release(&request);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/*
 * Deletes the records in a range.
 */
enum wb_idb_result
wb_idb_transaction_delete(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const struct wb_idb_range *range)
{
	struct transaction_request request;
	struct wb_idb_tree tree;
	struct wb_idb_seen data;
	struct wb_buffer back;
	enum wb_idb_result result;
	int present;
	int beyond;

	/* No bound at all clears the store. */
	if (range == NULL || (range->lower == NULL && range->upper == NULL)) {
		result = wb_idb_transaction_clear(transaction, store);
		return result;
	}
	result = transaction_start(&request, transaction, store);
	if (result != WB_IDB_OK)
		return result;

	/* Walks the records from the lower bound, making what deleting each takes. */
	memset(&data, 0, sizeof(data));
	wb_buffer_init(&back);
	wb_idb_transaction_tree(transaction, store, WB_IDB_TREE_DATA, 0, &tree);
	present = 0;
	result = wb_idb_tree_step(&tree, range->lower, range->lower_length, 0, range->lower_including, &data, &present);

	/* One record a step. */
	while (result == WB_IDB_OK && present != 0) {
		beyond = transaction_beyond(range, data.key.data, data.key.length);
		if (beyond != 0)
			break;
		result = transaction_delete_record(&request, &data, &back);
		if (result != WB_IDB_OK)
			break;
		result = wb_idb_tree_step(&tree, data.key.data, data.key.length, 0, 0, &data, &present);
	}

	/* Lets it happen when every record was made ready. */
	if (result == WB_IDB_OK)
		result = transaction_apply(&request);
	wb_buffer_release(&back);
	wb_idb_seen_release(&data);
	transaction_release(&request);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/*
 * Clears a store.
 */
enum wb_idb_result
wb_idb_transaction_clear(
	struct wb_idb_transaction *transaction,
	uint32_t store)
{
	struct wb_idb_store_changes *changes;
	struct wb_idb_index_changes *index;
	struct wb_idb_value_mark *mark;
	struct wb_idb_entry *entry;
	size_t i;

	/* Only a writing transaction changes, and only a store it has. */
	if (transaction == NULL || transaction->write == 0)
		return WB_IDB_FAILED;
	changes = wb_idb_changes_find(&transaction->changes, store);
	if (changes == NULL)
		return WB_IDB_FAILED;

	/* Every tree is emptied. */
	wb_idb_layer_clear(&changes->data);
	wb_idb_layer_clear(&changes->back);
	for (i = 0; i < changes->indexes.count; i++) {
		index = wb_vector_at(&changes->indexes, i);
		wb_idb_layer_clear(&index->layer);
	}

	/* The values the transaction made are dropped; those below are dropped by the mark. */
	for (entry = wb_idb_table_first(&changes->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
		mark = entry->extra;
		if (mark->added != 0)
			mark->dropped = 1;
	}
	changes->values.cleared = 1;

	/* Its commit may make room. */
	transaction->shrinks = 1;

	/* Succeeded: nothing of the store is left, and its generator stays. */
	return WB_IDB_OK;
}

/*
 * Puts a step of a store's records into a new index.
 */
enum wb_idb_result
wb_idb_transaction_index_build(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	struct wb_buffer *after,
	int *finished)
{
	const struct wb_idb_manifest_store *listed;
	const struct wb_idb_manifest_index *found;
	const struct wb_idb_manifest *shape;
	struct wb_idb_database *database;
	struct wb_idb_tree tree;
	struct wb_idb_seen data;
	enum wb_idb_result result;
	uint64_t deadline;
	uint64_t now;
	unsigned count;
	int present;
	int including;
	int error;

	/* Only a writing transaction, and only an index of its shape. */
	if (transaction == NULL || transaction->write == 0 || after == NULL || finished == NULL)
		return WB_IDB_FAILED;
	*finished = 0;
	shape = wb_idb_transaction_shape(transaction);
	listed = wb_idb_manifest_find_store(shape, store);
	found = wb_idb_manifest_find_index(listed, index);
	if (found == NULL)
		return WB_IDB_FAILED;

	/* A step on disk is also kept short in time. */
	database = transaction->database;
	deadline = 0;
	if (database->io != NULL)
		deadline = wb_idb_io_now_ms(database->io) + WB_IDB_UPGRADE_STEP_MS;

	/* One record after the other, from the one after the last taken. */
	memset(&data, 0, sizeof(data));
	result = WB_IDB_OK;
	for (count = 0; count < WB_IDB_UPGRADE_STEP_RECORDS; count++) {
		wb_idb_transaction_tree(transaction, store, WB_IDB_TREE_DATA, 0, &tree);
		including = after->length == 0;
		present = 0;
		result = wb_idb_tree_step(&tree, after->data, after->length, 0, including, &data, &present);
		if (result != WB_IDB_OK)
			break;
		if (present == 0) {
			*finished = 1;
			break;
		}
		result = transaction_index_record(transaction, store, index, &data);
		if (result != WB_IDB_OK)
			break;

		/* The next step goes on after this record. */
		wb_buffer_clear(after);
		error = wb_buffer_append(after, data.key.data, data.key.length);
		if (error != 0) {
			result = WB_IDB_NO_MEMORY;
			break;
		}
		if (database->io != NULL) {
			now = wb_idb_io_now_ms(database->io);
			if (now >= deadline)
				break;
		}
	}
	wb_idb_seen_release(&data);

	/* Succeeded or failed, as the records said. */
	return result;
}

/*
 * Gives the next generated key of a store.
 */
uint64_t
wb_idb_transaction_next_key(
	struct wb_idb_transaction *transaction,
	uint32_t store)
{
	struct wb_idb_database *database;
	struct wb_idb_store_changes *changes;
	const struct wb_idb_manifest_store *listed;
	const struct wb_idb_manifest *shape;

	/* The store the transaction and the database know. */
	database = transaction->database;
	shape = wb_idb_transaction_shape(transaction);
	listed = wb_idb_manifest_find_store(shape, store);
	if (listed == NULL)
		return 0;

	/* The newest set that changed it answers: the transaction, the live table, the frozen one. */
	changes = NULL;
	if (transaction->write != 0)
		changes = wb_idb_changes_find(&transaction->changes, store);
	if (changes != NULL && changes->next_key != 0)
		return changes->next_key;
	changes = wb_idb_changes_find(&database->live, store);
	if (changes != NULL && changes->next_key != 0)
		return changes->next_key;
	if (database->is_frozen != 0) {
		changes = wb_idb_changes_find(&database->frozen, store);
		if (changes != NULL && changes->next_key != 0)
			return changes->next_key;
	}

	/* No set changed it: the manifest's. */
	return listed->next_key;
}

/*
 * Sets the next generated key of a store.
 */
void
wb_idb_transaction_set_next_key(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint64_t next)
{
	struct wb_idb_store_changes *changes;

	/* A reading transaction changes nothing. */
	if (transaction->write == 0)
		return;

	/* The transaction's own next key. */
	changes = wb_idb_changes_find(&transaction->changes, store);
	if (changes != NULL)
		changes->next_key = next;
}

/*
 * Fills out with what the transaction reads of one tree.
 */
void
wb_idb_transaction_tree(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t tree,
	uint32_t index,
	struct wb_idb_tree *out)
{
	struct wb_idb_changes *own;

	/* A reading transaction has no changes of its own. */
	own = NULL;
	if (transaction->write != 0)
		own = &transaction->changes;
	wb_idb_database_tree(transaction->database, own, store, tree, index, out);
}

/*
 * Gives what the V records of a transaction have come to so far.
 */
enum wb_idb_result
wb_idb_transaction_values_result(
	const struct wb_idb_transaction *transaction)
{
	enum wb_idb_result result;

	/* A batch that still runs knows the first failure; one that ended left it. */
	if (transaction->batch != NULL) {
		result = wb_idb_batch_result(transaction->batch);
		return result;
	}

	/* Succeeded: what the batch ended with, or OK when there was none. */
	return transaction->values_result;
}

/*
 * Takes back a transaction.
 */
void
wb_idb_transaction_abort(
	struct wb_idb_transaction *transaction)
{
	struct wb_idb_database *database;

	/* Aborting nothing does nothing. */
	if (transaction == NULL)
		return;

	/* A change of version takes its draft back first, then comes here again. */
	if (transaction->upgrade != NULL) {
		wb_idb_upgrade_abort(transaction);
		return;
	}

	/* Without a batch nothing was written for it. */
	if (transaction->batch == NULL) {
		wb_idb_transaction_free(transaction);
		return;
	}

	/* Drops what was not sent and removes what was: no log record names these values. */
	database = transaction->database;
	wb_idb_batch_cancel(transaction->batch);
	wb_idb_transaction_remove_values(transaction);
	transaction->discard = 1;
	transaction->next = database->commits.discarded;
	database->commits.discarded = transaction;

	/* The batch's done frees it. */
	wb_idb_batch_close(transaction->batch);
}

/*
 * Removes the V records the transaction made.
 */
void
wb_idb_transaction_remove_values(
	struct wb_idb_transaction *transaction)
{
	/* Those its changes mark. */
	wb_idb_database_remove_values(transaction->database, &transaction->changes);
}

/*
 * Removes the V records a set of changes marks as added.
 */
void
wb_idb_database_remove_values(
	struct wb_idb_database *database,
	const struct wb_idb_changes *changes)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_value_mark *mark;
	const struct wb_idb_entry *entry;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];
	uint64_t parts;
	uint64_t at;
	size_t i;

	/* Only a database on disk made records. */
	if (database->io == NULL)
		return;
	name = database->name;
	name.kind = 'e';

	/* Every value marked added, part by part. */
	for (i = 0; i < changes->stores.count; i++) {
		store = wb_vector_at(&changes->stores, i);
		for (entry = wb_idb_table_first(&store->values.table); entry != NULL; entry = wb_idb_table_next(entry)) {
			mark = entry->extra;
			if (mark->added == 0)
				continue;
			name.number = wb_idb_values_number(entry);
			parts = (mark->length + WB_IDB_VALUE_PART - 1U) / WB_IDB_VALUE_PART;
			for (at = 0; at < parts; at++) {
				name.part = at;
				wb_idb_name_write(&name, text);
				wb_idb_io_remove(database->io, text);
			}
		}
	}
}

/*
 * Frees a transaction.
 */
void
wb_idb_transaction_free(
	struct wb_idb_transaction *transaction)
{
	/* A missing one holds nothing. */
	if (transaction == NULL)
		return;

	/* What a commit did not move into the settled bytes is open no more. */
	if (transaction->taken != 0 && transaction->database->room != NULL)
		wb_idb_room_give(transaction->database->room, transaction->taken);

	/* Frees the changes and the transaction. */
	wb_idb_changes_release(&transaction->changes);
	free(transaction);
}

/* Starts a request of a writing transaction on a store. */
static enum wb_idb_result
transaction_start(
	struct transaction_request *request,
	struct wb_idb_transaction *transaction,
	uint32_t store)
{
	const struct wb_idb_manifest *shape;
	enum wb_idb_result result;

	/* Only a writing transaction changes. */
	if (transaction == NULL || transaction->write == 0)
		return WB_IDB_FAILED;

	/* V records that failed already fail the commit; nothing more is made. */
	if (transaction->batch != NULL) {
		result = wb_idb_batch_result(transaction->batch);
		if (result != WB_IDB_OK)
			return result;
	}

	/* Takes the store's changes and its shape. */
	memset(request, 0, sizeof(*request));
	request->transaction = transaction;
	request->store = wb_idb_changes_find(&transaction->changes, store);
	shape = wb_idb_transaction_shape(transaction);
	request->listed = wb_idb_manifest_find_store(shape, store);
	if (request->store == NULL || request->listed == NULL)
		return WB_IDB_FAILED;
	wb_vector_init(&request->changes, sizeof(struct transaction_change));
	wb_vector_init(&request->drops, sizeof(struct wb_idb_value_mark *));
	wb_vector_init(&request->values, sizeof(struct transaction_value));

	/* Succeeded: the request is empty. */
	return WB_IDB_OK;
}

/* Adds to a request the change of one item of a tree. */
static enum wb_idb_result
transaction_add(
	struct transaction_request *request,
	uint32_t tree,
	uint32_t index,
	const struct wb_idb_leaf_item *item,
	int put,
	int existed)
{
	struct transaction_change change;
	struct wb_idb_tree view;
	enum wb_idb_result result;
	int error;

	/* The transaction's layer of the tree is the top one of its view. */
	wb_idb_transaction_tree(request->transaction, request->store->id, tree, index, &view);
	change.layer = view.layers[0];

	/* Makes the change apart from the layer. */
	result = wb_idb_layer_new_change(change.layer, item, put, existed, &change.entry);
	if (result != WB_IDB_OK)
		return result;
	error = wb_vector_push(&request->changes, &change);
	if (error != 0) {
		wb_idb_entry_free(change.entry);
		return WB_IDB_NO_MEMORY;
	}
	request->bytes += change.entry->size;

	/* Succeeded: the request holds it. */
	return WB_IDB_OK;
}

/* Adds to a request a value it drops; the mark is made now, set when the request happens. */
static enum wb_idb_result
transaction_drop(
	struct transaction_request *request,
	uint64_t number)
{
	struct wb_idb_value_mark *mark;
	int error;

	/* Finds or makes the mark. */
	mark = wb_idb_values_mark(&request->store->values, number);
	if (mark == NULL)
		return WB_IDB_NO_MEMORY;
	error = wb_vector_push(&request->drops, &mark);
	if (error != 0)
		return WB_IDB_NO_MEMORY;

	/* Succeeded: the request holds it. */
	return WB_IDB_OK;
}

/* Turns a long value of an item into a value of V records; a database in memory only keeps it inside. */
static enum wb_idb_result
transaction_value(
	struct transaction_request *request,
	struct wb_idb_leaf_item *item,
	const unsigned char *bytes,
	size_t length)
{
	struct transaction_value value;
	struct wb_idb_database *database;
	int error;

	/* A short value, and every value in memory only, lies inside. */
	database = request->transaction->database;
	item->payload = bytes;
	item->payload_length = length;
	if (database->io == NULL || length <= WB_IDB_PAYLOAD_INSIDE_MAX)
		return WB_IDB_OK;

	/* Takes the next number; the records are written when the request happens. */
	value.number = database->next_value;
	value.bytes = bytes;
	value.length = length;
	value.mark = NULL;
	error = wb_vector_push(&request->values, &value);
	if (error != 0)
		return WB_IDB_NO_MEMORY;
	database->next_value++;

	/* The item names the value instead of holding it. */
	item->payload = NULL;
	item->payload_length = 0;
	item->outside = 1;
	item->value_number = value.number;
	item->value_length = length;
	item->value_hash = wb_storage_hash(bytes, length);

	/* Succeeded. */
	return WB_IDB_OK;
}

/* Lets a whole request happen: the size, the room, the V records, then the changes, which cannot fail. */
static enum wb_idb_result
transaction_apply(
	struct transaction_request *request)
{
	struct wb_idb_value_mark **drop;
	struct transaction_change *change;
	enum wb_idb_result result;
	uint64_t taken;
	size_t bytes;
	size_t i;

	/* The changes of a transaction keep to their limit. */
	bytes = wb_idb_changes_bytes(&request->transaction->changes);
	if (bytes > WB_IDB_TRANSACTION_BYTES_MAX || request->bytes > WB_IDB_TRANSACTION_BYTES_MAX - bytes)
		return WB_IDB_FULL;

	/* What it adds is taken from the site's room before anything goes to the disk. */
	result = transaction_take(request, &taken);
	if (result != WB_IDB_OK)
		return result;

	/* The V records are given to the batch; a request that fails keeps only the bytes handed to it. */
	result = transaction_write_values(request);
	if (result != WB_IDB_OK) {
		if (taken != 0) {
			taken = wb_idb_room_less(taken, request->handed);
			wb_idb_room_give(request->transaction->database->room, taken);
			request->transaction->taken = wb_idb_room_less(request->transaction->taken, taken);
		}
		return result;
	}

	/* The values the request drops. */
	for (i = 0; i < request->drops.count; i++) {
		drop = wb_vector_at(&request->drops, i);
		(*drop)->dropped = 1;
	}

	/* The changes go into their layers, which owns them from here. */
	for (i = 0; i < request->changes.count; i++) {
		change = wb_vector_at(&request->changes, i);
		wb_idb_layer_set(change->layer, change->entry);
		change->entry = NULL;
	}

	/* A removal that happened may make room once it is committed. */
	if (request->adds == 0 && request->changes.count != 0)
		request->transaction->shrinks = 1;

	/* Succeeded: the request happened. */
	return WB_IDB_OK;
}

/*
 * Takes the bytes a put adds from the database's room into the transaction:
 * its changes and its long values.  *taken is what was taken.  A refusal marks
 * the database so that the next checkpoint does not wait.
 */
static enum wb_idb_result
transaction_take(
	struct transaction_request *request,
	uint64_t *taken)
{
	const struct transaction_value *value;
	struct wb_idb_database *database;
	uint64_t bytes;
	size_t i;
	int result;

	/* Only a put, and only of a database with a room, is counted. */
	*taken = 0;
	database = request->transaction->database;
	if (request->adds == 0 || database->room == NULL)
		return WB_IDB_OK;

	/* The entries of the changes and the values that go to V records. */
	bytes = request->bytes;
	for (i = 0; i < request->values.count; i++) {
		value = wb_vector_at(&request->values, i);
		bytes = wb_idb_room_add(bytes, value->length);
	}

	/* The room refuses past a limit; a checkpoint may give room back. */
	result = wb_idb_room_take(database->room, bytes);
	if (result != WB_IDB_OK) {
		database->pressed = 1;
		return result;
	}
	request->transaction->taken = wb_idb_room_add(request->transaction->taken, bytes);
	*taken = bytes;

	/* Succeeded: the bytes are the transaction's. */
	return WB_IDB_OK;
}

/*
 * Writes the V records of a request.  Every mark is made first; when a write
 * fails the values written so far are marked dropped as well, since no item
 * will name them.
 */
static enum wb_idb_result
transaction_write_values(
	struct transaction_request *request)
{
	struct transaction_value *value;
	enum wb_idb_result result;
	size_t i;

	/* The marks need memory; an empty one says nothing. */
	for (i = 0; i < request->values.count; i++) {
		value = wb_vector_at(&request->values, i);
		value->mark = wb_idb_values_mark(&request->store->values, value->number);
		if (value->mark == NULL)
			return WB_IDB_NO_MEMORY;
	}

	/* Each value in turn; a mark says added from its first record on, so that an abort removes it. */
	result = WB_IDB_OK;
	for (i = 0; i < request->values.count; i++) {
		value = wb_vector_at(&request->values, i);
		value->mark->length = value->length;
		value->mark->added = 1;
		result = transaction_write_value(request, value);
		if (result != WB_IDB_OK)
			break;
	}
	if (result == WB_IDB_OK)
		return WB_IDB_OK;

	/* Nothing names what was written. */
	for (i = 0; i < request->values.count; i++) {
		value = wb_vector_at(&request->values, i);
		if (value->mark->added != 0)
			value->mark->dropped = 1;
	}

	/* Failed, as the write said. */
	return result;
}

/* Writes the parts of one value into the batch. */
static enum wb_idb_result
transaction_write_value(
	struct transaction_request *request,
	const struct transaction_value *value)
{
	struct wb_idb_name name;
	struct wb_buffer record;
	char text[WB_IDB_NAME_MAX];
	size_t parts;
	size_t at;
	int error;
	int result;

	/* The names of its parts. */
	name = request->transaction->database->name;
	name.kind = 'e';
	name.number = value->number;
	parts = (value->length + WB_IDB_VALUE_PART - 1U) / WB_IDB_VALUE_PART;

	/* One record a part. */
	for (at = 0; at < parts; at++) {
		wb_buffer_init(&record);
		error = wb_idb_value_part_write(&record, value->number, (uint32_t)at, value->bytes, value->length);
		if (error != 0) {
			wb_buffer_release(&record);
			return WB_IDB_NO_MEMORY;
		}
		name.part = at;
		wb_idb_name_write(&name, text);
		result = wb_idb_batch_write(request->transaction->batch, text, &record);
		if (result != WB_IDB_OK)
			return result;

		/* Once its first record is handed over, the value may reach the disk. */
		if (at == 0)
			request->handed = wb_idb_room_add(request->handed, value->length);
	}

	/* Succeeded: every part is on its way. */
	return WB_IDB_OK;
}

/* Frees what a request holds and did not give away. */
static void
transaction_release(
	struct transaction_request *request)
{
	struct transaction_change *change;
	size_t i;

	/* The changes that did not go into a layer. */
	for (i = 0; i < request->changes.count; i++) {
		change = wb_vector_at(&request->changes, i);
		if (change->entry != NULL)
			wb_idb_entry_free(change->entry);
	}
	wb_vector_release(&request->changes);
	wb_vector_release(&request->drops);
	wb_vector_release(&request->values);
}

/*
 * Makes the changes of a put: the record that was there, the keys of each
 * index, the unique indexes, then the data, back and index items.
 */
static enum wb_idb_result
transaction_put_record(
	struct transaction_request *request,
	const struct wb_idb_put *put,
	struct wb_idb_key_list *lists,
	struct wb_buffer *back)
{
	const struct wb_idb_manifest_index *index;
	struct wb_idb_back_run run;
	struct wb_idb_leaf_item item;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer old;
	enum wb_idb_result result;
	uint64_t old_value;
	size_t i;
	int present;
	int had_back;
	int outside;
	int error;

	/* The record of the key that is there now; an add refuses it. */
	memset(&seen, 0, sizeof(seen));
	wb_idb_transaction_tree(request->transaction, put->store, WB_IDB_TREE_DATA, 0, &tree);
	result = wb_idb_tree_find(&tree, put->key, put->key_length, &seen, &present);
	outside = 0;
	old_value = 0;
	if (result == WB_IDB_OK && present != 0) {
		outside = seen.outside;
		old_value = seen.value_number;
	}
	wb_idb_seen_release(&seen);
	if (result != WB_IDB_OK)
		return result;
	if (present != 0 && put->add != 0)
		return WB_IDB_EXISTS;

	/* The keys the value gives each index. */
	result = transaction_keys(request->listed, put, lists);
	if (result != WB_IDB_OK)
		return result;

	/* What the record put into the indexes before, even when there is no index now. */
	wb_buffer_init(&old);
	had_back = 0;
	result = transaction_old_back(request, put->key, put->key_length, &old, &had_back);
	if (result != WB_IDB_OK)
		goto out;

	/* No key of a unique index may be another record's. */
	result = transaction_unique(request, put, lists);
	if (result != WB_IDB_OK)
		goto out;

	/* The data item, its value in V records when it is long. */
	memset(&item, 0, sizeof(item));
	item.key = put->key;
	item.key_length = put->key_length;
	item.original = put->original;
	item.original_length = put->original_length;
	item.inject = put->inject != 0;
	result = transaction_value(request, &item, put->value, put->length);
	if (result != WB_IDB_OK)
		goto out;
	result = transaction_add(request, WB_IDB_TREE_DATA, 0, &item, 1, present);
	if (result != WB_IDB_OK)
		goto out;
	if (outside != 0) {
		result = transaction_drop(request, old_value);
		if (result != WB_IDB_OK)
			goto out;
	}

	/* The index items, against what the back item says was there, and the new back bytes. */
	for (i = 0; i < request->listed->indexes.count; i++) {
		index = wb_vector_at(&request->listed->indexes, i);
		memset(&run, 0, sizeof(run));
		if (had_back != 0) {
			result = transaction_old_run(&old, index->id, &run);
			if (result != WB_IDB_OK)
				goto out;
		}
		result = transaction_index_changes(request, index, put, &lists[i], &run);
		if (result != WB_IDB_OK)
			goto out;
		error = wb_idb_back_append(back, index->id, &lists[i]);
		if (error != 0) {
			result = WB_IDB_FAILED;
			if (error == ENOMEM)
				result = WB_IDB_NO_MEMORY;
			goto out;
		}
	}

	/* The value of the back item that is replaced or removed goes with it. */
	if (had_back != 0) {
		result = transaction_drop_back(request, put->key, put->key_length);
		if (result != WB_IDB_OK)
			goto out;
	}

	/* The back item: the new keys, or none when the record has none now. */
	memset(&item, 0, sizeof(item));
	item.key = put->key;
	item.key_length = put->key_length;
	if (back->length != 0) {
		result = transaction_value(request, &item, back->data, back->length);
		if (result != WB_IDB_OK)
			goto out;
		result = transaction_add(request, WB_IDB_TREE_BACK, 0, &item, 1, had_back);
	} else if (had_back != 0) {
		result = transaction_add(request, WB_IDB_TREE_BACK, 0, &item, 0, 1);
	}

out:
	wb_buffer_release(&old);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/* Evaluates the key path of every index of the store against the value. */
static enum wb_idb_result
transaction_keys(
	const struct wb_idb_manifest_store *store,
	const struct wb_idb_put *put,
	struct wb_idb_key_list *lists)
{
	const struct wb_idb_manifest_index *index;
	const struct wb_units *path;
	struct wb_idb_injected injected;
	struct wb_idb_value value;
	enum wb_idb_result result;
	size_t i;
	int error;

	/* A store without indexes reads nothing of the value. */
	if (store->indexes.count == 0)
		return WB_IDB_OK;

	/* Opens the value; the caller gave bytes that were checked already. */
	error = wb_idb_value_open(put->value, put->length, &value);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* A generated key is seen at the store's key path without rewriting the value. */
	memset(&injected, 0, sizeof(injected));
	if (put->inject != 0) {
		if (store->path.kind != WB_IDB_PATH_ONE || store->path.strings.count != 1U) {
			wb_idb_value_close(&value);
			return WB_IDB_FAILED;
		}
		path = wb_vector_at(&store->path.strings, 0);
		injected.path = path->data;
		injected.path_length = path->length;
		injected.key = put->key;
		injected.key_length = put->key_length;
		injected.original = put->original;
		injected.original_length = put->original_length;
	}

	/* Each index. */
	result = WB_IDB_OK;
	for (i = 0; i < store->indexes.count; i++) {
		index = wb_vector_at(&store->indexes, i);
		if (put->inject != 0)
			result = transaction_index_keys(&value, index, &injected, &lists[i]);
		else
			result = transaction_index_keys(&value, index, NULL, &lists[i]);
		if (result != WB_IDB_OK)
			break;
	}
	wb_idb_value_close(&value);

	/* Succeeded or failed, as the paths said. */
	return result;
}

/* Gives the keys of one index; a value without a valid key has none. */
static enum wb_idb_result
transaction_index_keys(
	const struct wb_idb_value *value,
	const struct wb_idb_manifest_index *index,
	const struct wb_idb_injected *injected,
	struct wb_idb_key_list *list)
{
	struct wb_idb_path_string *strings;
	struct wb_idb_key_path path;
	const struct wb_units *units;
	size_t count;
	size_t i;
	int found;
	int error;

	/* The strings of the path, as the evaluation takes them. */
	count = index->path.strings.count;
	strings = calloc(count, sizeof(*strings));
	if (strings == NULL)
		return WB_IDB_NO_MEMORY;
	for (i = 0; i < count; i++) {
		units = wb_vector_at(&index->path.strings, i);
		strings[i].units = units->data;
		strings[i].length = units->length;
	}

	/* Evaluates them. */
	memset(&path, 0, sizeof(path));
	path.items = strings;
	path.count = count;
	path.is_sequence = index->path.kind == WB_IDB_PATH_SEQUENCE;
	path.multi_entry = index->multi_entry;
	error = wb_idb_value_keys(value, &path, injected, list, &found);
	free(strings);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* A value with no valid key is not put into the index. */
	if (found != WB_IDB_KEY_FOUND)
		wb_idb_key_list_clear(list);

	/* Succeeded. */
	return WB_IDB_OK;
}

/* Refuses a put whose key of a unique index is another record's. */
static enum wb_idb_result
transaction_unique(
	struct transaction_request *request,
	const struct wb_idb_put *put,
	const struct wb_idb_key_list *lists)
{
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_key_writer *key;
	enum wb_idb_result result;
	size_t i;
	size_t n;

	/* Each key of each unique index. */
	for (i = 0; i < request->listed->indexes.count; i++) {
		index = wb_vector_at(&request->listed->indexes, i);
		if (index->unique == 0)
			continue;
		for (n = 0; n < lists[i].count; n++) {
			key = &lists[i].items[n];
			result = transaction_taken(request, index->id, key->key.data, key->key.length, put);
			if (result != WB_IDB_OK)
				return result;
		}
	}

	/* Succeeded: every key is free or the record's own. */
	return WB_IDB_OK;
}

/* Gives WB_IDB_EXISTS when an index holds the key for another record. */
static enum wb_idb_result
transaction_taken(
	struct transaction_request *request,
	uint32_t index,
	const unsigned char *key,
	size_t length,
	const struct wb_idb_put *put)
{
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	enum wb_idb_result result;
	int present;
	int same;

	/* The items of an index key begin with its bytes, since a key ends by itself. */
	memset(&seen, 0, sizeof(seen));
	wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_INDEX, index, &tree);
	present = 0;
	result = wb_idb_tree_step(&tree, key, length, 0, 1, &seen, &present);

	/* The rest of such an item is the primary key it is of. */
	while (result == WB_IDB_OK && present != 0) {
		if (seen.key.length <= length)
			break;
		same = memcmp(seen.key.data, key, length);
		if (same != 0)
			break;
		same = seen.key.length - length == put->key_length && memcmp(seen.key.data + length, put->key, put->key_length) == 0;
		if (same == 0) {
			result = WB_IDB_EXISTS;
			break;
		}
		result = wb_idb_tree_step(&tree, seen.key.data, seen.key.length, 0, 0, &seen, &present);
	}
	wb_idb_seen_release(&seen);

	/* Succeeded or not, as the items said. */
	return result;
}

/*
 * Reads the bytes of the back item of a primary key into back.  A value in V
 * records that the transaction wrote itself and cannot read yet is not taken
 * as damage.
 */
static enum wb_idb_result
transaction_old_back(
	struct transaction_request *request,
	const unsigned char *key,
	size_t length,
	struct wb_buffer *back,
	int *present)
{
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	const struct wb_idb_entry *own;
	enum wb_idb_result result;
	uint64_t count;
	int found;
	int error;

	/* An empty tree has nothing to read. */
	*present = 0;
	back->length = 0;
	wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_BACK, 0, &tree);
	count = wb_idb_tree_count(&tree);
	if (count == 0)
		return WB_IDB_OK;

	/* The item of the key. */
	memset(&seen, 0, sizeof(seen));
	found = 0;
	result = wb_idb_tree_find(&tree, key, length, &seen, &found);
	if (result != WB_IDB_OK || found == 0)
		goto out;

	/* Its bytes, from V records when they lie outside. */
	if (seen.outside != 0) {
		result = wb_idb_tree_value(&tree, &seen, back);
		if (result == WB_IDB_LOST) {
			/* The transaction's own records may still be on their way. */
			own = wb_idb_table_find(&tree.layers[0]->table, key, length);
			if (own != NULL)
				result = WB_IDB_UNREADABLE;
		}
	} else {
		error = wb_buffer_append(back, seen.payload.data, seen.payload.length);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	if (result != WB_IDB_OK)
		goto out;

	/* A list that cannot be walked means damage. */
	error = wb_idb_back_check(back->data, back->length);
	if (error != 0) {
		result = WB_IDB_LOST;
		goto out;
	}
	*present = 1;

out:
	wb_idb_seen_release(&seen);

	/* Succeeded or failed, as the item said. */
	return result;
}

/* Gives the run of an index in back bytes that were checked; an empty one when there is none. */
static enum wb_idb_result
transaction_old_run(
	const struct wb_buffer *back,
	uint32_t index,
	struct wb_idb_back_run *run)
{
	struct wb_idb_back_run next;
	size_t at;
	int present;
	int error;

	/* Looks through the runs, which ascend by their indexes. */
	at = 0;
	for (;;) {
		error = wb_idb_back_next(back->data, back->length, &at, &next, &present);
		if (error != 0)
			return WB_IDB_LOST;
		if (present == 0 || next.index > index)
			break;
		if (next.index == index) {
			*run = next;
			break;
		}
	}

	/* Succeeded. */
	return WB_IDB_OK;
}

/*
 * Makes the changes of one index: the keys that are new are put, the keys
 * that are gone removed, and a key in both is put again only when a -0 it
 * keeps differs.  Both lists ascend.
 */
static enum wb_idb_result
transaction_index_changes(
	struct transaction_request *request,
	const struct wb_idb_manifest_index *index,
	const struct wb_idb_put *put,
	const struct wb_idb_key_list *list,
	const struct wb_idb_back_run *old)
{
	const unsigned char *gone;
	const struct wb_idb_key_writer *key;
	enum wb_idb_result result;
	size_t at;
	size_t gone_length;
	size_t n;
	int has_gone;
	int order;
	int error;

	/* The first old key, when the record had keys in this index. */
	at = 0;
	has_gone = 0;
	gone = NULL;
	gone_length = 0;
	if (old->length != 0) {
		error = wb_idb_back_key(old, &at, &gone, &gone_length, &has_gone);
		if (error != 0)
			return WB_IDB_LOST;
	}

	/* Walks both lists in order. */
	n = 0;
	while (n < list->count || has_gone != 0) {
		order = 0;
		key = NULL;
		if (n < list->count)
			key = &list->items[n];
		if (key == NULL)
			order = 1;
		else if (has_gone == 0)
			order = -1;
		else
			order = wb_idb_key_compare(key->key.data, key->key.length, gone, gone_length);

		/* A new key, one in both, or one that is gone. */
		if (order < 0) {
			result = transaction_index_put(request, index->id, key, put, 0);
			if (result != WB_IDB_OK)
				return result;
			n++;
			continue;
		}
		if (order == 0) {
			result = transaction_index_put(request, index->id, key, put, 1);
			if (result != WB_IDB_OK)
				return result;
			n++;
		} else {
			result = transaction_index_remove(request, index->id, gone, gone_length, put->key, put->key_length);
			if (result != WB_IDB_OK)
				return result;
		}
		error = wb_idb_back_key(old, &at, &gone, &gone_length, &has_gone);
		if (error != 0)
			return WB_IDB_LOST;
	}

	/* Succeeded: the index follows the record. */
	return WB_IDB_OK;
}

/*
 * Puts the item of an index key and the record's primary key.  was_there says
 * the back item names the key, so that the item must be there and is put again
 * only when its -0 changed.
 */
static enum wb_idb_result
transaction_index_put(
	struct transaction_request *request,
	uint32_t index,
	const struct wb_idb_key_writer *key,
	const struct wb_idb_put *put,
	int was_there)
{
	const unsigned char *first;
	const unsigned char *second;
	struct wb_idb_leaf_item item;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer joined;
	struct wb_buffer original;
	enum wb_idb_result result;
	int present;
	int same;
	int error;

	/* The key of the item and, when either part keeps a -0, its original. */
	wb_buffer_init(&joined);
	wb_buffer_init(&original);
	memset(&seen, 0, sizeof(seen));
	error = transaction_join(&joined, key->key.data, key->key.length, put->key, put->key_length);
	if (error == 0 && (key->minus_zero != 0 || put->original != NULL)) {
		first = key->key.data;
		if (key->minus_zero != 0)
			first = key->original.data;
		second = put->key;
		if (put->original != NULL)
			second = put->original;
		error = transaction_join(&original, first, key->key.length, second, put->key_length);
	}
	if (error != 0) {
		result = WB_IDB_NO_MEMORY;
		goto out;
	}

	/* What is there now. */
	wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_INDEX, index, &tree);
	present = 0;
	result = wb_idb_tree_find(&tree, joined.data, joined.length, &seen, &present);
	if (result != WB_IDB_OK)
		goto out;
	if (was_there != 0 && present == 0) {
		result = WB_IDB_LOST;
		goto out;
	}

	/* An item that stays as it is is not touched. */
	if (was_there != 0) {
		if (original.length == 0)
			same = seen.has_original == 0;
		else
			same = seen.has_original != 0 && seen.original.length == original.length && memcmp(seen.original.data, original.data, original.length) == 0;
		if (same != 0)
			goto out;
	}

	/* The item holds no value. */
	memset(&item, 0, sizeof(item));
	item.key = joined.data;
	item.key_length = joined.length;
	if (original.length != 0) {
		item.original = original.data;
		item.original_length = original.length;
	}
	result = transaction_add(request, WB_IDB_TREE_INDEX, index, &item, 1, present);

out:
	wb_idb_seen_release(&seen);
	wb_buffer_release(&original);
	wb_buffer_release(&joined);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/* Removes the item of an index key and a primary key, which must be there. */
static enum wb_idb_result
transaction_index_remove(
	struct transaction_request *request,
	uint32_t index,
	const unsigned char *key,
	size_t length,
	const unsigned char *primary,
	size_t primary_length)
{
	struct wb_idb_leaf_item item;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	struct wb_buffer joined;
	enum wb_idb_result result;
	int present;
	int error;

	/* The key of the item. */
	wb_buffer_init(&joined);
	memset(&seen, 0, sizeof(seen));
	error = transaction_join(&joined, key, length, primary, primary_length);
	if (error != 0) {
		result = WB_IDB_NO_MEMORY;
		goto out;
	}

	/* An item the back item names but the index lacks would throw the counts off: the database is damaged. */
	wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_INDEX, index, &tree);
	present = 0;
	result = wb_idb_tree_find(&tree, joined.data, joined.length, &seen, &present);
	if (result != WB_IDB_OK)
		goto out;
	if (present == 0) {
		result = WB_IDB_LOST;
		goto out;
	}

	/* The removal of the item. */
	memset(&item, 0, sizeof(item));
	item.key = joined.data;
	item.key_length = joined.length;
	result = transaction_add(request, WB_IDB_TREE_INDEX, index, &item, 0, 1);

out:
	wb_idb_seen_release(&seen);
	wb_buffer_release(&joined);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/* Makes the removal of one record: its index items, its back item, its data item and their values. */
static enum wb_idb_result
transaction_delete_record(
	struct transaction_request *request,
	const struct wb_idb_seen *data,
	struct wb_buffer *back)
{
	const struct wb_idb_manifest_index *index;
	const unsigned char *key;
	struct wb_idb_back_run run;
	struct wb_idb_leaf_item item;
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	enum wb_idb_result result;
	size_t key_length;
	size_t at;
	size_t i;
	int had_back;
	int present;
	int has_key;
	int error;

	/* What the record put into the indexes. */
	had_back = 0;
	result = transaction_old_back(request, data->key.data, data->key.length, back, &had_back);
	if (result != WB_IDB_OK)
		return result;

	/* Each index item it names. */
	for (i = 0; had_back != 0 && i < request->listed->indexes.count; i++) {
		index = wb_vector_at(&request->listed->indexes, i);
		memset(&run, 0, sizeof(run));
		result = transaction_old_run(back, index->id, &run);
		if (result != WB_IDB_OK)
			return result;
		at = 0;
		has_key = 0;
		while (run.length != 0) {
			error = wb_idb_back_key(&run, &at, &key, &key_length, &has_key);
			if (error != 0)
				return WB_IDB_LOST;
			if (has_key == 0)
				break;
			result = transaction_index_remove(request, index->id, key, key_length, data->key.data, data->key.length);
			if (result != WB_IDB_OK)
				return result;
		}
	}

	/* The back item, and its value when it lies outside. */
	memset(&item, 0, sizeof(item));
	item.key = data->key.data;
	item.key_length = data->key.length;
	if (had_back != 0) {
		memset(&seen, 0, sizeof(seen));
		wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_BACK, 0, &tree);
		present = 0;
		result = wb_idb_tree_find(&tree, data->key.data, data->key.length, &seen, &present);
		if (result == WB_IDB_OK && present != 0 && seen.outside != 0)
			result = transaction_drop(request, seen.value_number);
		wb_idb_seen_release(&seen);
		if (result != WB_IDB_OK)
			return result;
		result = transaction_add(request, WB_IDB_TREE_BACK, 0, &item, 0, 1);
		if (result != WB_IDB_OK)
			return result;
	}

	/* The data item, and its value when it lies outside. */
	result = transaction_add(request, WB_IDB_TREE_DATA, 0, &item, 0, 1);
	if (result != WB_IDB_OK)
		return result;
	if (data->outside != 0)
		result = transaction_drop(request, data->value_number);

	/* Succeeded or failed, as the drop said. */
	return result;
}

/* Puts one record that is there already into one index, and into its back item. */
static enum wb_idb_result
transaction_index_record(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t index,
	const struct wb_idb_seen *data)
{
	struct transaction_request request;
	struct wb_idb_manifest_index *found;
	struct wb_idb_manifest_store one;
	struct wb_idb_key_list list;
	const struct wb_idb_entry *own;
	struct wb_idb_tree tree;
	struct wb_idb_put put;
	struct wb_buffer value;
	enum wb_idb_result result;
	int error;

	/* The request of this record. */
	result = transaction_start(&request, transaction, store);
	if (result != WB_IDB_OK)
		return result;
	request.adds = 1;
	found = wb_idb_manifest_find_index(request.listed, index);
	if (found == NULL) {
		transaction_release(&request);
		return WB_IDB_FAILED;
	}

	/* The record's value, from its V records when it lies outside. */
	wb_buffer_init(&value);
	wb_idb_key_list_init(&list);
	result = WB_IDB_OK;
	if (data->outside != 0) {
		wb_idb_transaction_tree(transaction, store, WB_IDB_TREE_DATA, 0, &tree);
		result = wb_idb_tree_value(&tree, data, &value);
		if (result == WB_IDB_LOST) {
			/* The transaction's own records may still be on their way. */
			own = wb_idb_table_find(&tree.layers[0]->table, data->key.data, data->key.length);
			if (own != NULL)
				result = WB_IDB_UNREADABLE;
		}
	} else {
		error = wb_buffer_append(&value, data->payload.data, data->payload.length);
		if (error != 0)
			result = WB_IDB_NO_MEMORY;
	}
	if (result != WB_IDB_OK)
		goto out;

	/* The record as a put of it would see it: its generated key, when it has one, at the store's key path. */
	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = data->key.data;
	put.key_length = data->key.length;
	if (data->has_original != 0) {
		put.original = data->original.data;
		put.original_length = data->original.length;
	}
	put.value = value.data;
	put.length = value.length;
	put.inject = data->inject;

	/* A store of this one index alone, borrowed from the shape. */
	one = *request.listed;
	one.indexes.items = found;
	one.indexes.count = 1;
	one.indexes.capacity = 1;
	request.listed = &one;

	/* Its keys; a value that cannot be walked cannot be read. */
	result = transaction_keys(&one, &put, &list);
	if (result == WB_IDB_FAILED)
		result = WB_IDB_UNREADABLE;
	if (result != WB_IDB_OK)
		goto out;

	/* The changes it takes, and they happen. */
	result = transaction_index_one(&request, found, &put, &list);

out:
	wb_idb_key_list_release(&list);
	wb_buffer_release(&value);
	transaction_release(&request);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/*
 * Makes the changes of putting the keys of a record into a new index: the
 * items of the index, and the back item with the new run at its end, the
 * index's id being the largest.
 */
static enum wb_idb_result
transaction_index_one(
	struct transaction_request *request,
	struct wb_idb_manifest_index *index,
	const struct wb_idb_put *put,
	struct wb_idb_key_list *list)
{
	struct wb_idb_back_run run;
	struct wb_idb_leaf_item item;
	struct wb_buffer back;
	enum wb_idb_result result;
	size_t n;
	int had_back;
	int error;

	/* A value with no key of the index adds nothing. */
	if (list->count == 0)
		return WB_IDB_OK;

	/* The record put after the index was made is in it already. */
	wb_buffer_init(&back);
	had_back = 0;
	result = transaction_old_back(request, put->key, put->key_length, &back, &had_back);
	if (result != WB_IDB_OK)
		goto out;
	memset(&run, 0, sizeof(run));
	if (had_back != 0) {
		result = transaction_old_run(&back, index->id, &run);
		if (result != WB_IDB_OK)
			goto out;
	}
	if (run.length != 0)
		goto out;

	/* No key of a unique index may be another record's. */
	result = transaction_unique(request, put, list);
	if (result != WB_IDB_OK)
		goto out;
	for (n = 0; n < list->count; n++) {
		result = transaction_index_put(request, index->id, &list->items[n], put, 0);
		if (result != WB_IDB_OK)
			goto out;
	}

	/* The back item with the new run at its end, in the place of the old one. */
	error = wb_idb_back_append(&back, index->id, list);
	if (error != 0) {
		result = WB_IDB_FAILED;
		if (error == ENOMEM)
			result = WB_IDB_NO_MEMORY;
		goto out;
	}
	if (had_back != 0) {
		result = transaction_drop_back(request, put->key, put->key_length);
		if (result != WB_IDB_OK)
			goto out;
	}
	memset(&item, 0, sizeof(item));
	item.key = put->key;
	item.key_length = put->key_length;
	result = transaction_value(request, &item, back.data, back.length);
	if (result != WB_IDB_OK)
		goto out;
	result = transaction_add(request, WB_IDB_TREE_BACK, 0, &item, 1, had_back);
	if (result != WB_IDB_OK)
		goto out;

	/* The values are written while the bytes are still here. */
	result = transaction_apply(request);

out:
	wb_buffer_release(&back);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/* Drops the V records of the back item a request replaces or removes, when it lies outside. */
static enum wb_idb_result
transaction_drop_back(
	struct transaction_request *request,
	const unsigned char *key,
	size_t length)
{
	struct wb_idb_tree tree;
	struct wb_idb_seen seen;
	enum wb_idb_result result;
	int present;

	/* The item as the transaction sees it now. */
	memset(&seen, 0, sizeof(seen));
	wb_idb_transaction_tree(request->transaction, request->store->id, WB_IDB_TREE_BACK, 0, &tree);
	present = 0;
	result = wb_idb_tree_find(&tree, key, length, &seen, &present);
	if (result == WB_IDB_OK && present != 0 && seen.outside != 0)
		result = transaction_drop(request, seen.value_number);
	wb_idb_seen_release(&seen);

	/* Succeeded or failed, as the item said. */
	return result;
}

/* Appends two runs of bytes to out.  Returns 0 or ENOMEM. */
static int
transaction_join(
	struct wb_buffer *out,
	const unsigned char *first,
	size_t first_length,
	const unsigned char *second,
	size_t second_length)
{
	int error;

	/* The first run, then the second. */
	error = wb_buffer_append(out, first, first_length);
	if (error != 0)
		return ENOMEM;
	error = wb_buffer_append(out, second, second_length);
	if (error != 0)
		return ENOMEM;

	/* Succeeded. */
	return 0;
}

/* Tells whether a key lies past the upper bound of a range. */
static int
transaction_beyond(
	const struct wb_idb_range *range,
	const unsigned char *key,
	size_t length)
{
	int order;

	/* No bound is never passed. */
	if (range->upper == NULL)
		return 0;

	/* Past it, or on it when it is left out. */
	order = wb_idb_key_compare(key, length, range->upper, range->upper_length);
	if (order > 0)
		return 1;
	if (order == 0 && range->upper_including == 0)
		return 1;

	/* Within the range. */
	return 0;
}
