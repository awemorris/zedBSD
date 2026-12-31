/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The requests that change an IndexedDB database
 * (storage/indexed-request.h): put with the key generator, delete, clear and
 * the changes of the shape in a change of version.
 */

#include "storage/indexed-request.h"
#include "storage/indexed-key.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"

#include <errno.h>
#include <string.h>

/* The largest number a key generator gives: 2^53, past which a double skips integers. */
#define REQUEST_GENERATOR_MAX		UINT64_C(9007199254740992)

static int request_shapes(int kind);
static enum wb_idb_result request_records(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_answer *answer);
static enum wb_idb_result request_shape(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_request_run *run, int *more);
static enum wb_idb_result request_put(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_answer *answer);
static enum wb_idb_result request_put_key(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_key_writer *writer, uint64_t *next, struct wb_idb_put *put);
static enum wb_idb_result request_number_of(const struct wb_buffer *key, double *number, int *is_number);
static uint64_t request_next_after(uint64_t next, double number);
static enum wb_idb_result request_put_record(struct wb_idb_answer *answer, const struct wb_idb_put *put);
static void request_put_record_remove(struct wb_idb_answer *answer);
static enum wb_idb_result request_delete(struct wb_idb_transaction *transaction, const struct wb_idb_request *request);
static enum wb_idb_result request_store_new(struct wb_idb_transaction *transaction, const struct wb_idb_request *request);
static enum wb_idb_result request_index_new(struct wb_idb_transaction *transaction, const struct wb_idb_request *request, struct wb_idb_request_run *run, int *more);

/*
 * Does one request that changes the database.
 */
void
wb_idb_request_write(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_request_run *run,
	struct wb_idb_answer *answer,
	struct wb_idb_request_outcome *outcome)
{
	enum wb_idb_result result;
	int shaping;

	/* Nothing happened yet. */
	memset(outcome, 0, sizeof(*outcome));
	outcome->result = WB_IDB_FAILED;
	if (transaction == NULL || request == NULL || run == NULL || answer == NULL)
		return;

	/* A transaction that only reads changes nothing. */
	shaping = request_shapes(request->kind);
	result = WB_IDB_FAILED;
	if (transaction->write != 0) {
		if (shaping != 0) {
			result = request_shape(transaction, request, run, &outcome->more);
		} else {
			result = request_records(transaction, request, answer);
		}
	}

	/* A shape half changed cannot go on; a damaged database is told. */
	outcome->result = result;
	if (shaping != 0 && result != WB_IDB_OK)
		outcome->fatal = 1;
	if (result == WB_IDB_LOST)
		outcome->lost = 1;
	answer->failure = wb_idb_failure_of(result);
}

/* Tells whether a kind of request changes the shape. */
static int
request_shapes(
	int kind)
{
	/* The six kinds of a change of version. */
	switch (kind) {
	case WB_IDB_REQUEST_STORE_NEW:
	case WB_IDB_REQUEST_STORE_REMOVE:
	case WB_IDB_REQUEST_STORE_RENAME:
	case WB_IDB_REQUEST_INDEX_NEW:
	case WB_IDB_REQUEST_INDEX_REMOVE:
	case WB_IDB_REQUEST_INDEX_RENAME:
		return 1;
	default:
		break;
	}

	/* Everything else leaves the shape. */
	return 0;
}

/* Does a put, delete or clear. */
static enum wb_idb_result
request_records(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_answer *answer)
{
	enum wb_idb_result result;

	/* One function a kind. */
	switch (request->kind) {
	case WB_IDB_REQUEST_PUT:
		result = request_put(transaction, request, answer);
		break;
	case WB_IDB_REQUEST_DELETE:
		result = request_delete(transaction, request);
		break;
	case WB_IDB_REQUEST_CLEAR:
		result = wb_idb_transaction_clear(transaction, request->store);
		break;
	default:
		result = WB_IDB_FAILED;
		break;
	}

	/* Succeeded or failed, as the function said. */
	return result;
}

/* Does one change of the shape; the change of version refuses any other transaction. */
static enum wb_idb_result
request_shape(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_request_run *run,
	int *more)
{
	enum wb_idb_result result;

	/* One function a kind. */
	switch (request->kind) {
	case WB_IDB_REQUEST_STORE_NEW:
		result = request_store_new(transaction, request);
		break;
	case WB_IDB_REQUEST_STORE_REMOVE:
		result = wb_idb_upgrade_store_remove(transaction, request->store);
		break;
	case WB_IDB_REQUEST_STORE_RENAME:
		result = wb_idb_upgrade_store_rename(transaction, request->store, &request->name);
		break;
	case WB_IDB_REQUEST_INDEX_NEW:
		result = request_index_new(transaction, request, run, more);
		break;
	case WB_IDB_REQUEST_INDEX_REMOVE:
		result = wb_idb_upgrade_index_remove(transaction, request->store, request->index);
		break;
	case WB_IDB_REQUEST_INDEX_RENAME:
		result = wb_idb_upgrade_index_rename(transaction, request->store, request->index, &request->name);
		break;
	default:
		result = WB_IDB_FAILED;
		break;
	}

	/* Succeeded or failed, as the function said. */
	return result;
}

/* Puts one record, with a generated key when asked. */
static enum wb_idb_result
request_put(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_answer *answer)
{
	struct wb_idb_key_writer writer;
	struct wb_idb_put put;
	enum wb_idb_result result;
	uint64_t before;
	uint64_t next;

	/* What is put, but for the key. */
	memset(&put, 0, sizeof(put));
	put.store = request->store;
	put.value = request->value.data;
	put.length = request->value.length;
	put.inject = request->inject;
	put.add = request->add;

	/* The key, and where the generator goes when the put succeeds. */
	before = wb_idb_transaction_next_key(transaction, request->store);
	next = before;
	wb_idb_key_writer_begin(&writer);
	result = request_put_key(transaction, request, &writer, &next, &put);

	/* The answer's record is made first: once the put happened nothing may fail. */
	if (result == WB_IDB_OK)
		result = request_put_record(answer, &put);
	if (result == WB_IDB_OK) {
		result = wb_idb_transaction_put(transaction, &put);
		if (result != WB_IDB_OK)
			request_put_record_remove(answer);
	}

	/* The generator moves only with a record. */
	if (result == WB_IDB_OK && next != before)
		wb_idb_transaction_set_next_key(transaction, request->store, next);
	wb_idb_key_writer_release(&writer);

	/* Succeeded or failed, as the steps said. */
	return result;
}

/*
 * Fills the key of a put: the number of the generator, written by writer, or
 * the key of the request; next becomes what the generator holds after it.
 */
static enum wb_idb_result
request_put_key(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_key_writer *writer,
	uint64_t *next,
	struct wb_idb_put *put)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest *shape;
	enum wb_idb_result result;
	double number;
	int is_number;
	int error;

	/* The store the put goes into. */
	shape = wb_idb_transaction_shape(transaction);
	store = wb_idb_manifest_find_store(shape, request->store);
	if (store == NULL)
		return WB_IDB_FAILED;

	/* A generated key: the next number, when the generator has one left. */
	if (request->generate != 0) {
		if (store->auto_increment == 0 || *next == 0)
			return WB_IDB_FAILED;
		if (*next > REQUEST_GENERATOR_MAX)
			return WB_IDB_EXISTS;
		error = wb_idb_key_writer_number(writer, (double)*next);
		if (error == 0)
			error = wb_idb_key_writer_end(writer);
		if (error == ENOMEM)
			return WB_IDB_NO_MEMORY;
		if (error != 0)
			return WB_IDB_FAILED;
		put->key = writer->key.data;
		put->key_length = writer->key.length;
		*next += 1;
		return WB_IDB_OK;
	}

	/* A key of the page, with its -0 kept when it has one. */
	put->key = request->key.data;
	put->key_length = request->key.length;
	if (request->original.length != 0) {
		put->original = request->original.data;
		put->original_length = request->original.length;
	}
	if (store->auto_increment == 0)
		return WB_IDB_OK;

	/* A number the page gave moves the generator past it. */
	result = request_number_of(&request->key, &number, &is_number);
	if (result != WB_IDB_OK)
		return result;
	if (is_number != 0)
		*next = request_next_after(*next, number);

	/* Succeeded: the key is filled. */
	return WB_IDB_OK;
}

/* Reads the number of a key that is a number; is_number is 0 for other keys. */
static enum wb_idb_result
request_number_of(
	const struct wb_buffer *key,
	double *number,
	int *is_number)
{
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	int error;

	/* Only a key that begins as a number is one. */
	*is_number = 0;
	*number = 0.0;
	if (key->length == 0 || key->data[0] != WB_IDB_KEY_TAG_NUMBER)
		return WB_IDB_OK;

	/* Its value, the only token of the key. */
	wb_idb_key_reader_init(&reader, key->data, key->length, 0);
	error = wb_idb_key_reader_next(&reader, &token);
	wb_idb_key_reader_release(&reader);
	if (error == ENOMEM)
		return WB_IDB_NO_MEMORY;
	if (error != 0)
		return WB_IDB_FAILED;
	*number = token.number;
	*is_number = 1;

	/* Succeeded: the number is there. */
	return WB_IDB_OK;
}

/* Gives the next number of a generator after a key the page gave: past its whole part, at most 2^53 + 1. */
static uint64_t
request_next_after(
	uint64_t next,
	double number)
{
	uint64_t after;

	/* A number below 1 is below every number the generator gives. */
	if (number >= (double)REQUEST_GENERATOR_MAX) {
		after = REQUEST_GENERATOR_MAX + 1U;
	} else if (number >= 1.0) {
		after = (uint64_t)number + 1U;
	} else {
		return next;
	}

	/* The generator never goes back. */
	if (after > next)
		return after;

	/* Succeeded: the number was already past. */
	return next;
}

/* Adds the record of a put to the answer: the key it used and the key to show. */
static enum wb_idb_result
request_put_record(
	struct wb_idb_answer *answer,
	const struct wb_idb_put *put)
{
	struct wb_idb_record *record;
	int error;

	/* The record at the end. */
	record = wb_idb_answer_record(answer);
	if (record == NULL)
		return WB_IDB_NO_MEMORY;

	/* The key, and the one with -0 kept when the put has one. */
	error = wb_buffer_append(&record->key, put->key, put->key_length);
	if (error == 0 && put->original_length != 0)
		error = wb_buffer_append(&record->shown_key, put->original, put->original_length);
	if (error != 0) {
		request_put_record_remove(answer);
		return WB_IDB_NO_MEMORY;
	}
	answer->bytes += record->key.length + record->shown_key.length;

	/* Succeeded: the answer holds the key. */
	return WB_IDB_OK;
}

/* Takes the record of a put that did not happen out of the answer. */
static void
request_put_record_remove(
	struct wb_idb_answer *answer)
{
	struct wb_idb_record *record;

	/* The last one, which the put added. */
	record = wb_vector_at(&answer->records, answer->records.count - 1U);
	answer->bytes -= record->key.length + record->shown_key.length;
	wb_buffer_release(&record->key);
	wb_buffer_release(&record->shown_key);
	wb_vector_pop(&answer->records);
}

/* Deletes the records of a range; no bound at all clears the store. */
static enum wb_idb_result
request_delete(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request)
{
	struct wb_idb_range range;
	enum wb_idb_result result;

	/* The bounds that are there. */
	memset(&range, 0, sizeof(range));
	if (request->lower.length != 0) {
		range.lower = request->lower.data;
		range.lower_length = request->lower.length;
		range.lower_including = request->lower_including;
	}
	if (request->upper.length != 0) {
		range.upper = request->upper.data;
		range.upper_length = request->upper.length;
		range.upper_including = request->upper_including;
	}

	/* Succeeded or failed, as the delete said. */
	result = wb_idb_transaction_delete(transaction, request->store, &range);
	return result;
}

/* Makes an object store under the id the client expects. */
static enum wb_idb_result
request_store_new(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request)
{
	const struct wb_idb_manifest *manifest;
	struct wb_idb_store_shape shape;
	enum wb_idb_result result;
	uint32_t id;

	/* The client counted the id: a different one would name another store. */
	manifest = wb_idb_transaction_shape(transaction);
	if (manifest->next_store != request->id)
		return WB_IDB_FAILED;

	/* The name and the key path are borrowed for the call. */
	shape.name = request->name;
	shape.path = request->path;
	shape.auto_increment = request->auto_increment;
	result = wb_idb_upgrade_store_new(transaction, &shape, &id);

	/* Succeeded or failed, as the change said. */
	return result;
}

/* Makes an index under the id the client expects, and builds it a step a call. */
static enum wb_idb_result
request_index_new(
	struct wb_idb_transaction *transaction,
	const struct wb_idb_request *request,
	struct wb_idb_request_run *run,
	int *more)
{
	const struct wb_idb_manifest *manifest;
	struct wb_idb_index_shape shape;
	enum wb_idb_result result;
	uint32_t id;
	int finished;

	/* The first call makes the index, empty. */
	if (run->started == 0) {
		manifest = wb_idb_transaction_shape(transaction);
		if (manifest->next_index != request->id)
			return WB_IDB_FAILED;
		shape.name = request->name;
		shape.path = request->path;
		shape.unique = request->unique;
		shape.multi_entry = request->multi_entry;
		result = wb_idb_upgrade_index_new(transaction, request->store, &shape, &id);
		if (result != WB_IDB_OK)
			return result;
		run->started = 1;
		run->id = id;
		wb_buffer_clear(&run->after);
	}

	/* One step of the records of the store. */
	finished = 0;
	result = wb_idb_upgrade_index_step(transaction, request->store, run->id, &run->after, &finished);
	if (result == WB_IDB_OK && finished == 0)
		*more = 1;

	/* Succeeded or failed, as the step said. */
	return result;
}
