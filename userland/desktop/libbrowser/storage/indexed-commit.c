/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commits of a database: the changes of the transactions that wait are
 * written to the log as one group, and only when the record that ends the
 * group is on the disk are they put onto the live table.
 *
 * The order: every V record of a transaction is written first, in its own
 * batch.  Then the log records of the group, one at a time, split between
 * changes at WB_IDB_LOG_PART; only the last says that the commit ends.  When
 * it is written, the changes are merged onto the live table, which allocates
 * nothing and cannot fail, and every transaction of the group is told OK.
 *
 * When a record fails, the live table stays as it was and every transaction
 * of the group gets the same answer.  The records of the group that may be on
 * the disk are removed, the last first.  The V records of the group are
 * removed at once only when no record of the group can be on the disk;
 * otherwise they stay until a later record of this database takes the number
 * and succeeds, because a record that could not be removed may still be
 * applied after a restart, and a record must never name a value that is not
 * there.
 *
 * A commit whose changes would take the live and frozen tables past
 * WB_IDB_TABLE_BYTES_MAX waits for a checkpoint to make room, unless both the
 * live table and the group are empty (a single large commit goes); while no
 * checkpoint can make room it is told FULL.  When the manifest would be too
 * large, a commit that puts anything is told FULL.
 */

#include "storage/indexed-transaction.h"

#include "storage/indexed-checkpoint.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-log.h"
#include "storage/indexed-name.h"
#include "storage/indexed-room.h"
#include "storage/indexed-upgrade.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The parts of a store's changes, in the order they are written. */
enum commit_part {
	COMMIT_CLEAR,
	COMMIT_GENERATOR,
	COMMIT_DROPS,
	COMMIT_BACK,
	COMMIT_DATA,
	COMMIT_INDEXES,
	COMMIT_END
};

static void commit_record_done(void *context, enum wb_idb_result result);
static void commit_advance(struct wb_idb_database *database);
static void commit_take_group(struct wb_idb_database *database);
static enum wb_idb_result commit_admit(const struct wb_idb_database *database, const struct wb_idb_transaction *transaction, size_t taken, size_t live, int empty, int *wait);
static int commit_puts(const struct wb_idb_transaction *transaction);
static enum wb_idb_result commit_write(struct wb_idb_database *database);
static enum wb_idb_result commit_build(struct wb_idb_database *database, struct wb_buffer *record);
static void commit_name(const struct wb_idb_database *database, uint64_t number, char *out);
static void commit_succeed(struct wb_idb_database *database);
static void commit_press(struct wb_idb_database *database);
static void commit_fail(struct wb_idb_database *database, enum wb_idb_result result, int given);
static void commit_tell(struct wb_idb_transaction *transaction, enum wb_idb_result result, int freeing);
static void commit_append(struct wb_idb_transaction **list, struct wb_idb_transaction *transaction);
static void commit_unlink(struct wb_idb_transaction **list, struct wb_idb_transaction *transaction);
static void commit_release_list(struct wb_idb_transaction **list);
static void commit_cursor_start(struct wb_idb_commit_cursor *cursor, struct wb_idb_transaction *transaction);
static void commit_cursor_enter(struct wb_idb_commit_cursor *cursor);
static int commit_cursor_seek(struct wb_idb_commit_cursor *cursor);
static void commit_cursor_next(struct wb_idb_commit_cursor *cursor);
static void commit_cursor_change(const struct wb_idb_commit_cursor *cursor, struct wb_idb_log_change *change);

/*
 * Commits a transaction.
 */
void
wb_idb_transaction_commit(
	struct wb_idb_transaction *transaction,
	void (*done)(void *context, enum wb_idb_result result),
	void *context)
{
	struct wb_idb_database *database;
	struct wb_idb_commit_cursor cursor;
	int changed;

	/* A change of version takes effect through M, also when no record changed. */
	if (transaction->upgrade != NULL) {
		wb_idb_upgrade_commit(transaction, done, context);
		return;
	}

	/* Is there anything a log record would hold? */
	database = transaction->database;
	changed = 0;
	if (transaction->write != 0) {
		commit_cursor_start(&cursor, transaction);
		changed = commit_cursor_seek(&cursor);
	}

	/* Nothing to write: V records made by requests that failed are named by nothing. */
	if (changed == 0) {
		wb_idb_transaction_abort(transaction);
		if (done != NULL)
			done(context, WB_IDB_OK);
		return;
	}

	/* No record may be written while the version changes, or while the old M still has to be. */
	if (database->upgrade != NULL) {
		wb_idb_transaction_abort(transaction);
		if (done != NULL)
			done(context, WB_IDB_FAILED);
		return;
	}

	/* A database in memory only takes the changes at once, and is counted again. */
	if (database->io == NULL) {
		wb_idb_changes_merge(&database->live, &transaction->changes);
		wb_idb_database_recount(database);
		wb_idb_transaction_free(transaction);
		if (done != NULL)
			done(context, WB_IDB_OK);
		return;
	}

	/* Waits for its V records, then for its turn. */
	transaction->done = done;
	transaction->context = context;
	commit_append(&database->commits.waiting, transaction);
	wb_idb_batch_close(transaction->batch);
}

/*
 * Takes the outcome of the V records of a transaction.
 */
void
wb_idb_commit_values_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_database *database;

	/* The batch is gone. */
	transaction = context;
	database = transaction->database;
	transaction->batch = NULL;
	transaction->values_done = 1;
	transaction->values_result = result;

	/* An aborted one, or one with nothing to write, ends here. */
	if (transaction->discard != 0) {
		commit_unlink(&database->commits.discarded, transaction);
		wb_idb_transaction_free(transaction);
		return;
	}

	/* A change of version goes on by itself; it is in none of the lists. */
	if (transaction->upgrade != NULL) {
		wb_idb_upgrade_values_done(transaction, result);
		return;
	}

	/* V records that failed fail the commit on its own; no log record names them. */
	if (result != WB_IDB_OK) {
		commit_unlink(&database->commits.waiting, transaction);
		wb_idb_transaction_remove_values(transaction);
		commit_tell(transaction, result, 1);
	}

	/* The next group may be ready. */
	commit_advance(database);
}

/*
 * Tells whether a database must stay in memory.
 */
int
wb_idb_database_busy(
	const struct wb_idb_database *database)
{
	const struct wb_idb_commits *commits;

	/* A commit or an abort that is not finished, a failed log record or its values. */
	commits = &database->commits;
	if (commits->waiting != NULL || commits->writing != NULL)
		return 1;
	if (commits->discarded != NULL || commits->orphans != NULL)
		return 1;
	if (commits->failed_log != 0)
		return 1;

	/* A checkpoint that runs holds it too, and a change of version, which may still write the old M. */
	if (database->checkpoint != NULL)
		return 1;
	if (database->upgrade != NULL)
		return 1;

	/* Nothing holds it. */
	return 0;
}

/*
 * Starts the next group of commits.
 */
void
wb_idb_database_commit_next(
	struct wb_idb_database *database)
{
	/* The same as after a record or V records are done. */
	commit_advance(database);

	/* A change of version that waits for the checkpoint goes on. */
	wb_idb_upgrade_go_on(database);
}

/*
 * Frees the transactions of a database that are committing or aborting.
 */
void
wb_idb_database_release_commits(
	struct wb_idb_database *database)
{
	/* Every list; no done runs. */
	commit_release_list(&database->commits.waiting);
	commit_release_list(&database->commits.writing);
	commit_release_list(&database->commits.discarded);
	commit_release_list(&database->commits.orphans);
}

/* Takes the outcome of one log record. */
static void
commit_record_done(
	void *context,
	enum wb_idb_result result)
{
	struct wb_idb_database *database;
	struct wb_idb_commits *commits;
	int more;

	/* A record that could not be given to the queue failed as well. */
	database = context;
	commits = &database->commits;
	if (commits->result != WB_IDB_OK)
		result = commits->result;
	if (result != WB_IDB_OK) {
		commit_fail(database, result, 1);
		commit_advance(database);
		return;
	}

	/* The record is on the disk. */
	commits->records++;
	commits->bytes += commits->length;

	/* The group's next record, or its end. */
	more = commit_cursor_seek(&commits->cursor);
	if (more == 0) {
		commit_succeed(database);
		commit_advance(database);
		return;
	}
	commits->number++;
	result = commit_write(database);
	if (result != WB_IDB_OK) {
		commit_fail(database, result, 0);
		commit_advance(database);
	}
}

/* Starts the next group while none is written and one is ready. */
static void
commit_advance(
	struct wb_idb_database *database)
{
	struct wb_idb_commits *commits;
	enum wb_idb_result result;

	/* One group at a time; a group that fails at once lets the next one try. */
	commits = &database->commits;
	while (commits->writing == NULL) {
		commit_take_group(database);
		if (commits->writing == NULL)
			break;
		commits->number = database->log_number + 1U;
		commits->checksum = database->log_checksum;
		commits->records = 0;
		commits->bytes = 0;
		commit_cursor_start(&commits->cursor, commits->writing);
		(void)commit_cursor_seek(&commits->cursor);
		result = commit_write(database);
		if (result == WB_IDB_OK)
			break;
		commit_fail(database, result, 0);
	}
}

/*
 * Moves the waiting transactions whose V records are written into the group,
 * in order, until one has to wait for room; those that cannot go at all are
 * told FULL.
 */
static void
commit_take_group(
	struct wb_idb_database *database)
{
	struct wb_idb_commits *commits;
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *next;
	struct wb_idb_transaction *refused;
	enum wb_idb_result result;
	size_t live;
	size_t taken;
	int wait;

	/* What the tables hold already. */
	commits = &database->commits;
	live = wb_idb_changes_bytes(&database->live);
	taken = 0;
	if (database->is_frozen != 0)
		taken = wb_idb_changes_bytes(&database->frozen);
	taken += live;

	/* The waiting ones that are ready. */
	database->held = 0;
	refused = NULL;
	for (transaction = commits->waiting; transaction != NULL; transaction = next) {
		next = transaction->next;
		if (transaction->values_done == 0)
			continue;
		result = commit_admit(database, transaction, taken, live, commits->writing == NULL, &wait);
		if (wait != 0) {
			database->held = 1;
			break;
		}
		commit_unlink(&commits->waiting, transaction);
		if (result != WB_IDB_OK) {
			commit_append(&refused, transaction);
			continue;
		}
		taken += wb_idb_changes_bytes(&transaction->changes);
		commit_append(&commits->writing, transaction);
	}

	/* The refused ones are told once the list is left alone. */
	while (refused != NULL) {
		transaction = refused;
		refused = transaction->next;
		wb_idb_transaction_remove_values(transaction);
		commit_tell(transaction, WB_IDB_FULL, 1);
	}
}

/*
 * Tells whether a ready transaction can join the group: WB_IDB_OK to take it,
 * WB_IDB_FULL to refuse it, with *wait set when it waits for room instead.
 * taken is what the tables and the group hold, live what the live table holds,
 * empty whether the group is empty.
 */
static enum wb_idb_result
commit_admit(
	const struct wb_idb_database *database,
	const struct wb_idb_transaction *transaction,
	size_t taken,
	size_t live,
	int empty,
	int *wait)
{
	size_t bytes;
	int puts;
	int waitable;

	/* A full manifest takes no new items. */
	*wait = 0;
	if (database->full != 0) {
		puts = commit_puts(transaction);
		if (puts != 0)
			return WB_IDB_FULL;
	}

	/* There is room, or a single commit goes into empty tables. */
	bytes = wb_idb_changes_bytes(&transaction->changes);
	if (taken + bytes <= WB_IDB_TABLE_BYTES_MAX)
		return WB_IDB_OK;
	if (live == 0 && empty != 0)
		return WB_IDB_OK;

	/* A checkpoint makes room, when one can. */
	waitable = wb_idb_checkpoint_waitable(database);
	if (waitable != 0) {
		*wait = 1;
		return WB_IDB_OK;
	}

	/* Succeeded: no room is coming. */
	return WB_IDB_FULL;
}

/* Whether a transaction puts any item. */
static int
commit_puts(
	const struct wb_idb_transaction *transaction)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_entry *entry;
	const struct wb_idb_change *change;
	size_t i;

	/* A record put is an item of the data tree. */
	for (i = 0; i < transaction->changes.stores.count; i++) {
		store = wb_vector_at(&transaction->changes.stores, i);
		for (entry = wb_idb_table_first(&store->data.table); entry != NULL; entry = wb_idb_table_next(entry)) {
			change = entry->extra;
			if (change->put != 0)
				return 1;
		}
	}

	/* Nothing but removals. */
	return 0;
}

/*
 * Builds the group's next record and gives it to the queue.  Returns WB_IDB_OK
 * when its done will come, otherwise nothing of it was given.
 */
static enum wb_idb_result
commit_write(
	struct wb_idb_database *database)
{
	struct wb_idb_commits *commits;
	struct wb_idb_batch *batch;
	struct wb_buffer record;
	char name[WB_IDB_NAME_MAX];
	enum wb_idb_result result;

	/* The record. */
	commits = &database->commits;
	wb_buffer_init(&record);
	result = commit_build(database, &record);
	if (result != WB_IDB_OK) {
		wb_buffer_release(&record);
		return result;
	}

	/* A batch of it alone, whose done goes on. */
	result = wb_idb_batch_open(database->io, commit_record_done, database, &batch);
	if (result != WB_IDB_OK) {
		wb_buffer_release(&record);
		return result;
	}
	commit_name(database, commits->number, name);
	commits->length = record.length;
	commits->result = wb_idb_batch_write(batch, name, &record);
	if (commits->result != WB_IDB_OK)
		wb_idb_batch_cancel(batch);
	wb_idb_batch_close(batch);

	/* Succeeded: the done says how it went. */
	return WB_IDB_OK;
}

/* Builds the next log record of the group from the cursor, up to the size it is split at. */
static enum wb_idb_result
commit_build(
	struct wb_idb_database *database,
	struct wb_buffer *record)
{
	struct wb_idb_commits *commits;
	struct wb_idb_commit_cursor after;
	struct wb_idb_log_writer writer;
	struct wb_idb_log_change change;
	struct wb_idb_log_id id;
	size_t length;
	int more;
	int error;

	/* Which record it is; a random number of its own makes its checksum unlike any other. */
	commits = &database->commits;
	memset(&id, 0, sizeof(id));
	id.k = database->name.k;
	id.database = database->name.database;
	id.number = commits->number;
	id.before = commits->checksum;
	error = wb_idb_io_random(database->io, &id.own, sizeof(id.own));
	if (error != 0)
		return WB_IDB_FAILED;
	error = wb_idb_log_begin(&writer, record, &id);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/*
	 * Changes, one after another, until the record is long enough.  A change
	 * that passes the log's rules fits an empty record: it holds at most two
	 * keys and their originals, each of WB_IDB_KEY_MAX at most, and a value of
	 * WB_IDB_PAYLOAD_INSIDE_MAX at most, far below a storage record even after
	 * WB_IDB_LOG_PART.  Were one not to fit, the record would hold no change,
	 * its end would be refused and the commit would fail.
	 */
	for (;;) {
		more = commit_cursor_seek(&commits->cursor);
		if (more == 0)
			break;
		commit_cursor_change(&commits->cursor, &change);
		error = wb_idb_log_put(&writer, &change);
		if (error == EFBIG)
			break;
		if (error == ENOMEM)
			return WB_IDB_NO_MEMORY;
		if (error != 0)
			return WB_IDB_FAILED;
		commit_cursor_next(&commits->cursor);
		length = wb_idb_log_length(&writer);
		if (length >= WB_IDB_LOG_PART)
			break;
	}

	/* The last record says the commit ends with it. */
	after = commits->cursor;
	more = commit_cursor_seek(&after);
	error = wb_idb_log_end(&writer, more == 0, &commits->checksum);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;

	/* Succeeded: the record is whole. */
	return WB_IDB_OK;
}

/* Writes the name of a log record of the database. */
static void
commit_name(
	const struct wb_idb_database *database,
	uint64_t number,
	char *out)
{
	struct wb_idb_name name;

	/* The database's name with the kind of a log record. */
	name = database->name;
	name.kind = 'a';
	name.number = number;
	wb_idb_name_write(&name, out);
}

/*
 * Puts the group onto the live table and tells it OK.  Nothing here allocates
 * until the orphans of an earlier failure are removed, and nothing fails.
 */
static void
commit_succeed(
	struct wb_idb_database *database)
{
	struct wb_idb_commits *commits;
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *group;
	struct wb_idb_transaction *next;
	int shrinks;

	/* The changes are on the disk: they are what the database holds now, and their bytes settled. */
	commits = &database->commits;
	shrinks = 0;
	for (transaction = commits->writing; transaction != NULL; transaction = transaction->next) {
		wb_idb_changes_merge(&database->live, &transaction->changes);
		if (database->room != NULL) {
			wb_idb_room_land(database->room, transaction->taken);
			database->counted = wb_idb_room_add(database->counted, transaction->taken);
			transaction->taken = 0;
		}
		if (transaction->shrinks != 0)
			shrinks = 1;
	}
	database->log_number = commits->number;
	database->log_checksum = commits->checksum;
	database->log_bytes += commits->bytes;
	database->log_count += commits->records;
	database->written_ms = wb_idb_io_now_ms(database->io);
	group = commits->writing;
	commits->writing = NULL;

	/* This record took the number of those that failed, for good: their values go. */
	commits->failed_log = 0;
	for (transaction = commits->orphans; transaction != NULL; transaction = next) {
		next = transaction->next;
		wb_idb_transaction_remove_values(transaction);
		wb_idb_transaction_free(transaction);
	}
	commits->orphans = NULL;

	/* A removal in a site close to its limit: a checkpoint should give the room back soon. */
	if (shrinks != 0 && database->room != NULL)
		commit_press(database);

	/* Everything is in place before a done may start the next transaction. */
	for (transaction = group; transaction != NULL; transaction = next) {
		next = transaction->next;
		commit_tell(transaction, WB_IDB_OK, 1);
	}
}

/* Marks the database pressed when its site takes more than three quarters of its limit. */
static void
commit_press(
	struct wb_idb_database *database)
{
	const struct wb_idb_room *room;
	uint64_t taken;
	uint64_t most;

	/* What the site takes, against three quarters of what it may. */
	room = database->room;
	taken = wb_idb_room_add(room->settled, room->open);
	most = room->limit - room->limit / 4U;
	if (taken > most)
		database->pressed = 1;
}

/*
 * Fails the group.  given tells that the record of commits.number was given to
 * the queue and may be on the disk.
 */
static void
commit_fail(
	struct wb_idb_database *database,
	enum wb_idb_result result,
	int given)
{
	struct wb_idb_commits *commits;
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *group;
	struct wb_idb_transaction *next;
	char name[WB_IDB_NAME_MAX];
	uint64_t number;
	int logged;
	int placed;

	/* Does the failed record remain? */
	commits = &database->commits;
	logged = commits->records > 0;
	if (given != 0) {
		commit_name(database, commits->number, name);
		placed = wb_idb_io_placed(database->io, name, 0, 0);
		if (placed != 0) {
			logged = 1;
			wb_idb_io_remove(database->io, name);
		}
	}

	/* The records of the group that are written go, the last first. */
	for (number = database->log_number + commits->records; number > database->log_number; number--) {
		commit_name(database, number, name);
		wb_idb_io_remove(database->io, name);
	}

	/* Values no record can name go now; others wait for the number to be taken. */
	group = commits->writing;
	commits->writing = NULL;
	if (logged == 0) {
		for (transaction = group; transaction != NULL; transaction = next) {
			next = transaction->next;
			wb_idb_transaction_remove_values(transaction);
			commit_tell(transaction, result, 1);
		}
		return;
	}

	/* The group becomes orphans before any done runs. */
	commits->failed_log = 1;
	commit_append(&commits->orphans, group);
	for (transaction = group; transaction != NULL; transaction = transaction->next)
		commit_tell(transaction, result, 0);
}

/* Calls the done of a transaction, freeing it first when it is not kept. */
static void
commit_tell(
	struct wb_idb_transaction *transaction,
	enum wb_idb_result result,
	int freeing)
{
	void (*done)(void *context, enum wb_idb_result answer);
	void *context;

	/* Takes what outlives the transaction. */
	done = transaction->done;
	context = transaction->context;
	transaction->done = NULL;
	if (freeing != 0)
		wb_idb_transaction_free(transaction);

	/* Tells the caller. */
	if (done != NULL)
		done(context, result);
}

/* Appends a transaction, or a list that starts with it, to the end of a list. */
static void
commit_append(
	struct wb_idb_transaction **list,
	struct wb_idb_transaction *transaction)
{
	/* The end of the list. */
	while (*list != NULL)
		list = &(*list)->next;
	*list = transaction;
}

/* Takes a transaction out of a list. */
static void
commit_unlink(
	struct wb_idb_transaction **list,
	struct wb_idb_transaction *transaction)
{
	/* The place that points at it. */
	while (*list != NULL && *list != transaction)
		list = &(*list)->next;
	if (*list == transaction)
		*list = transaction->next;
	transaction->next = NULL;
}

/* Frees every transaction of a list. */
static void
commit_release_list(
	struct wb_idb_transaction **list)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *next;

	/* One after another. */
	for (transaction = *list; transaction != NULL; transaction = next) {
		next = transaction->next;
		wb_idb_transaction_free(transaction);
	}
	*list = NULL;
}

/* Places a cursor before the first change of a transaction and those after it. */
static void
commit_cursor_start(
	struct wb_idb_commit_cursor *cursor,
	struct wb_idb_transaction *transaction)
{
	/* The first part of the first store. */
	cursor->transaction = transaction;
	cursor->store = 0;
	cursor->part = COMMIT_CLEAR;
	cursor->index = 0;
	cursor->entry = NULL;
}

/* Takes the first entry of the table the cursor's part walks. */
static void
commit_cursor_enter(
	struct wb_idb_commit_cursor *cursor)
{
	struct wb_idb_store_changes *store;
	struct wb_idb_index_changes *index;

	/* The tables of the parts. */
	cursor->entry = NULL;
	store = wb_vector_at(&cursor->transaction->changes.stores, cursor->store);
	switch (cursor->part) {
	case COMMIT_DROPS:
		cursor->entry = wb_idb_table_first(&store->values.table);
		break;
	case COMMIT_BACK:
		cursor->entry = wb_idb_table_first(&store->back.table);
		break;
	case COMMIT_DATA:
		cursor->entry = wb_idb_table_first(&store->data.table);
		break;
	case COMMIT_INDEXES:
		if (cursor->index < store->indexes.count) {
			index = wb_vector_at(&store->indexes, cursor->index);
			cursor->entry = wb_idb_table_first(&index->layer.table);
		}
		break;
	default:
		break;
	}
}

/* Moves the cursor to the change at or after it; 0 when there is none. */
static int
commit_cursor_seek(
	struct wb_idb_commit_cursor *cursor)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_value_mark *mark;

	/* Goes on until a part has something. */
	while (cursor->transaction != NULL) {
		if (cursor->store >= cursor->transaction->changes.stores.count) {
			cursor->transaction = cursor->transaction->next;
			cursor->store = 0;
			cursor->part = COMMIT_CLEAR;
			continue;
		}
		store = wb_vector_at(&cursor->transaction->changes.stores, cursor->store);
		switch (cursor->part) {
		case COMMIT_CLEAR:
			if (store->data.cleared != 0)
				return 1;
			break;
		case COMMIT_GENERATOR:
			if (store->next_key != 0)
				return 1;
			break;
		case COMMIT_DROPS:
			/* A value made and dropped by the transaction is in no change. */
			while (cursor->entry != NULL) {
				mark = cursor->entry->extra;
				if (mark->dropped != 0 && mark->added == 0)
					return 1;
				cursor->entry = wb_idb_table_next(cursor->entry);
			}
			break;
		case COMMIT_BACK:
		case COMMIT_DATA:
			if (cursor->entry != NULL)
				return 1;
			break;
		case COMMIT_INDEXES:
			if (cursor->entry != NULL)
				return 1;
			if (cursor->index + 1U < store->indexes.count) {
				cursor->index++;
				commit_cursor_enter(cursor);
				continue;
			}
			break;
		default:
			break;
		}

		/* The next part, or the next store. */
		cursor->part++;
		cursor->index = 0;
		if (cursor->part >= COMMIT_END) {
			cursor->store++;
			cursor->part = COMMIT_CLEAR;
			continue;
		}
		commit_cursor_enter(cursor);
	}

	/* The end of the group. */
	return 0;
}

/* Moves the cursor past the change it is at. */
static void
commit_cursor_next(
	struct wb_idb_commit_cursor *cursor)
{
	/* A part of one change is done; a table goes to its next entry. */
	if (cursor->part == COMMIT_CLEAR || cursor->part == COMMIT_GENERATOR) {
		cursor->part++;
		commit_cursor_enter(cursor);
		return;
	}
	cursor->entry = wb_idb_table_next(cursor->entry);
}

/* Fills change with what the cursor is at; it borrows the transaction's entries. */
static void
commit_cursor_change(
	const struct wb_idb_commit_cursor *cursor,
	struct wb_idb_log_change *change)
{
	const struct wb_idb_store_changes *store;
	const struct wb_idb_index_changes *index;
	const struct wb_idb_change *held;

	/* Which store it is of. */
	memset(change, 0, sizeof(*change));
	store = wb_vector_at(&cursor->transaction->changes.stores, cursor->store);
	change->store = store->id;

	/* The changes of one kind. */
	if (cursor->part == COMMIT_CLEAR) {
		change->kind = WB_IDB_CHANGE_CLEAR;
		return;
	}
	if (cursor->part == COMMIT_GENERATOR) {
		change->kind = WB_IDB_CHANGE_GENERATOR;
		change->number = store->next_key;
		return;
	}
	if (cursor->part == COMMIT_DROPS) {
		change->kind = WB_IDB_CHANGE_DROP;
		change->number = wb_idb_values_number(cursor->entry);
		return;
	}

	/* A put or a removal of a tree. */
	change->tree = WB_IDB_TREE_DATA;
	if (cursor->part == COMMIT_BACK)
		change->tree = WB_IDB_TREE_BACK;
	if (cursor->part == COMMIT_INDEXES) {
		index = wb_vector_at(&store->indexes, cursor->index);
		change->tree = WB_IDB_TREE_INDEX;
		change->index = index->id;
	}
	held = cursor->entry->extra;
	change->item.key = cursor->entry->key;
	change->item.key_length = cursor->entry->key_length;
	if (held->put == 0) {
		change->kind = WB_IDB_CHANGE_DELETE;
		return;
	}
	change->kind = WB_IDB_CHANGE_PUT;
	change->existed = held->existed;
	change->item.original = held->original;
	change->item.original_length = held->original_length;
	change->item.payload = held->payload;
	change->item.payload_length = held->payload_length;
	change->item.outside = held->outside;
	change->item.inject = held->inject;
	change->item.value_number = held->value_number;
	change->item.value_length = held->value_length;
	change->item.value_hash = held->value_hash;
}
