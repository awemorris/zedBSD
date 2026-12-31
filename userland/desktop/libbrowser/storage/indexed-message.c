/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The messages between a client of the IndexedDB engine and the engine's
 * thread (storage/indexed-message.h): making and freeing the requests and the
 * answers.
 */

#include "storage/indexed-message.h"

#include <stdlib.h>
#include <string.h>

/* What a waiting request counts for besides its bytes. */
#define MESSAGE_REQUEST_FIXED	256U

static unsigned message_spares(int kind);
static void message_path_release(struct wb_idb_manifest_path *path);

/*
 * Makes a request with the empty answers it is sure to need.
 */
struct wb_idb_request *
wb_idb_request_new(
	int kind)
{
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	unsigned spares;
	unsigned i;

	/* The request, empty but for its kind. */
	request = calloc(1, sizeof(*request));
	if (request == NULL)
		return NULL;
	request->kind = kind;
	wb_units_init(&request->name);
	wb_vector_init(&request->scope, sizeof(uint32_t));
	wb_vector_init(&request->path.strings, sizeof(struct wb_units));
	wb_buffer_init(&request->key);
	wb_buffer_init(&request->original);
	wb_buffer_init(&request->value);
	wb_buffer_init(&request->lower);
	wb_buffer_init(&request->upper);
	wb_buffer_init(&request->at);
	wb_buffer_init(&request->at_primary);
	wb_buffer_init(&request->target);
	wb_buffer_init(&request->target_primary);

	/* Its answers, all of them or none. */
	spares = message_spares(kind);
	for (i = 0; i < spares; i++) {
		answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
		if (answer == NULL) {
			wb_idb_request_free(request);
			return NULL;
		}
		answer->next = request->spare;
		request->spare = answer;
	}

	/* Succeeded: the caller fills the request and gives it to the engine. */
	return request;
}

/*
 * Frees a request and its spare answers.
 */
void
wb_idb_request_free(
	struct wb_idb_request *request)
{
	struct wb_idb_answer *answer;
	struct wb_idb_answer *next;

	/* Ignores a missing request. */
	if (request == NULL)
		return;

	/* The answers nobody took. */
	for (answer = request->spare; answer != NULL; answer = next) {
		next = answer->next;
		wb_idb_answer_free(answer);
	}

	/* What the request holds. */
	wb_units_release(&request->name);
	wb_vector_release(&request->scope);
	message_path_release(&request->path);
	wb_buffer_release(&request->key);
	wb_buffer_release(&request->original);
	wb_buffer_release(&request->value);
	wb_buffer_release(&request->lower);
	wb_buffer_release(&request->upper);
	wb_buffer_release(&request->at);
	wb_buffer_release(&request->at_primary);
	wb_buffer_release(&request->target);
	wb_buffer_release(&request->target_primary);
	free(request);
}

/*
 * Gives what a waiting request counts against the limit of a client.
 */
size_t
wb_idb_request_bytes(
	const struct wb_idb_request *request)
{
	const struct wb_units *string;
	size_t bytes;
	size_t i;

	/* The fixed part and the buffers. */
	bytes = MESSAGE_REQUEST_FIXED;
	bytes += request->key.length;
	bytes += request->original.length;
	bytes += request->value.length;
	bytes += request->lower.length;
	bytes += request->upper.length;
	bytes += request->at.length;
	bytes += request->at_primary.length;
	bytes += request->target.length;
	bytes += request->target_primary.length;

	/* The name, the scope and the strings of the key path. */
	bytes += request->name.length * sizeof(uint16_t);
	bytes += request->scope.count * sizeof(uint32_t);
	for (i = 0; i < request->path.strings.count; i++) {
		string = wb_vector_at(&request->path.strings, i);
		bytes += string->length * sizeof(uint16_t);
	}

	/* Succeeded: the count of the request. */
	return bytes;
}

/*
 * Makes an empty answer of a kind.
 */
struct wb_idb_answer *
wb_idb_answer_new(
	int kind)
{
	struct wb_idb_answer *answer;

	/* The answer, empty but for its kind. */
	answer = calloc(1, sizeof(*answer));
	if (answer == NULL)
		return NULL;
	answer->kind = kind;
	wb_vector_init(&answer->records, sizeof(struct wb_idb_record));
	wb_vector_init(&answer->databases, sizeof(struct wb_idb_database_info));
	wb_units_init(&answer->name);
	wb_buffer_init(&answer->site);

	/* Succeeded: the caller owns it. */
	return answer;
}

/*
 * Takes one of the spare answers of a request.
 */
struct wb_idb_answer *
wb_idb_request_answer(
	struct wb_idb_request *request,
	int kind)
{
	struct wb_idb_answer *answer;

	/* The first spare one, when one is left. */
	answer = request->spare;
	if (answer == NULL)
		return NULL;
	request->spare = answer->next;
	answer->next = NULL;

	/* It tells of this request. */
	answer->kind = kind;
	answer->number = request->number;
	answer->connection = request->connection;
	answer->transaction = request->transaction;

	/* Succeeded: the caller owns it. */
	return answer;
}

/*
 * Frees an answer with what it holds.
 */
void
wb_idb_answer_free(
	struct wb_idb_answer *answer)
{
	struct wb_idb_database_info *database;
	struct wb_idb_record *record;
	size_t i;

	/* Ignores a missing answer. */
	if (answer == NULL)
		return;

	/* The records. */
	for (i = 0; i < answer->records.count; i++) {
		record = wb_vector_at(&answer->records, i);
		wb_buffer_release(&record->key);
		wb_buffer_release(&record->primary);
		wb_buffer_release(&record->shown_key);
		wb_buffer_release(&record->shown_primary);
		wb_buffer_release(&record->value);
	}
	wb_vector_release(&answer->records);

	/* The names of the databases. */
	for (i = 0; i < answer->databases.count; i++) {
		database = wb_vector_at(&answer->databases, i);
		wb_units_release(&database->name);
	}
	wb_vector_release(&answer->databases);

	/* The shape, the name and the site. */
	if (answer->shape != NULL) {
		wb_idb_manifest_release(answer->shape);
		free(answer->shape);
	}
	wb_units_release(&answer->name);
	wb_buffer_release(&answer->site);
	free(answer);
}

/*
 * Adds an empty record to an answer.
 */
struct wb_idb_record *
wb_idb_answer_record(
	struct wb_idb_answer *answer)
{
	struct wb_idb_record record;
	struct wb_idb_record *added;
	int error;

	/* An empty record owns nothing: all zeros. */
	memset(&record, 0, sizeof(record));
	error = wb_vector_push(&answer->records, &record);
	if (error != 0)
		return NULL;

	/* Succeeded: the record at the end. */
	added = wb_vector_at(&answer->records, answer->records.count - 1U);
	return added;
}

/*
 * Gives the failure a result of the store is told as.
 */
int
wb_idb_failure_of(
	enum wb_idb_result result)
{
	/* One failure a result; a lost database is closed by the engine besides. */
	switch (result) {
	case WB_IDB_OK:
		return WB_IDB_FAILURE_NONE;
	case WB_IDB_FULL:
		return WB_IDB_FAILURE_QUOTA;
	case WB_IDB_EXISTS:
		return WB_IDB_FAILURE_CONSTRAINT;
	case WB_IDB_UNREADABLE:
		return WB_IDB_FAILURE_UNREADABLE;
	case WB_IDB_NO_MEMORY:
	case WB_IDB_FAILED:
	case WB_IDB_STOPPED:
	case WB_IDB_LOST:
		break;
	}

	/* Everything else is told as unknown. */
	return WB_IDB_FAILURE_UNKNOWN;
}

/* How many answers a request of a kind is sure to need. */
static unsigned
message_spares(
	int kind)
{
	/* An open may tell of much; a few kinds tell nothing of their own. */
	switch (kind) {
	case WB_IDB_REQUEST_OPEN:
		return 6U;
	case WB_IDB_REQUEST_DELETE_DATABASE:
		return 2U;
	case WB_IDB_REQUEST_CLOSE:
	case WB_IDB_REQUEST_TOLD:
	case WB_IDB_REQUEST_COMMIT:
	case WB_IDB_REQUEST_ABORT:
		return 0U;
	default:
		break;
	}

	/* The result, or for BEGIN the end of the transaction. */
	return 1U;
}

/* Frees the strings of a key path. */
static void
message_path_release(
	struct wb_idb_manifest_path *path)
{
	size_t i;

	/* Frees each string, then the array. */
	for (i = 0; i < path->strings.count; i++)
		wb_units_release(wb_vector_at(&path->strings, i));
	wb_vector_release(&path->strings);
}
