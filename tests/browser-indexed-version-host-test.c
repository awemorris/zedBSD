/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-door-change.c: the change of version of a database,
 * what a version change and a delete ask of the connections and wait for, and
 * what a failure, a close or a leave do to them, through the engine's thread,
 * over the crash store behind the real queue.
 *
 * The bench's clock stands still unless the test moves it.  The answers of one
 * window come in the order the engine gave them.
 *
 * Built with -Wl,--wrap of the allocators, so that an allocation of the
 * engine's thread can be made to fail on demand.
 *
 * Run by tests/browser-indexed-version-host-test.sh; prints PASS when all
 * pass.
 */

#include "tests/browser-indexed-engine-rig.h"

#include "storage/indexed-key.h"
#include "storage/indexed-read.h"
#include "storage/indexed-site.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Counts a failed check and says where. */
#define CHECK(condition) \
	do { \
		if (!(condition)) \
			check_failed(__LINE__, #condition); \
	} while (0)

/* The storage key of the tests. */
#define KEY		"http://version.test"

/* The number of a barrier, far above any the tests give. */
#define BARRIER		UINT64_C(900000)

/* The units of a string long enough to be a value record of its own. */
#define LONG_UNITS	40000U

/* The records an index is built over in more than one step. */
#define MANY_RECORDS	2500U

/* The ids of the store and the index of every database made here. */
#define STORE		1U
#define INDEX		1U

/* The serial and the next ids an answer told. */
struct told {
	uint64_t serial;
	uint32_t next_store;
	uint32_t next_index;
};

/* The checks that failed (only the test's thread checks). */
static unsigned long check_failures;

/* The failure of an allocation of the engine's thread on demand. */
static int alloc_armed;
static size_t alloc_count;
static size_t alloc_fail_at;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *pointer, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *pointer, size_t size);

static void check_failed(int line, const char *condition);
static int alloc_fails(void);
static void units_of(struct wb_units *units, const char *text);
static void key_of(struct wb_buffer *out, double number);
static void tag_of(struct wb_idb_value_writer *writer, char tag);
static void value_of(struct wb_buffer *out, const char *text);
static void long_value(struct wb_buffer *out);
static struct wb_idb_request *request_of(int kind, uint64_t number, uint64_t connection, uint64_t transaction);
static void send(struct engine_window *window, struct wb_idb_request *request);
static void send_open(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, const char *name, uint64_t version);
static void send_delete(struct engine_window *window, uint64_t number, const char *name);
static void send_plain(struct engine_window *window, int kind, uint64_t connection, uint64_t transaction);
static void send_told(struct engine_window *window, uint64_t connection, uint64_t serial);
static void send_begin(struct engine_window *window, uint64_t transaction, uint64_t connection, int write);
static void send_store_new(struct engine_window *window, uint64_t number, uint64_t transaction, uint32_t id, const char *name);
static void send_index_new(struct engine_window *window, uint64_t number, uint64_t transaction, uint32_t store, uint32_t id, const char *name);
static void send_put(struct engine_window *window, uint64_t number, uint64_t transaction, uint32_t store, unsigned key, const struct wb_buffer *value);
static void send_text(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned key, const char *text);
static void send_get(struct engine_window *window, uint64_t number, uint64_t transaction, uint32_t store, unsigned key);
static void send_count(struct engine_window *window, uint64_t number, uint64_t transaction, uint32_t store, uint32_t index);
static struct wb_idb_answer *take(struct engine_rig *rig, struct engine_window *window);
static int expect(struct engine_window *window, int kind, uint64_t number, int failure);
static int expect_upgrade(struct engine_window *window, uint64_t number, uint64_t from, uint64_t to, struct told *told);
static int expect_open(struct engine_window *window, uint64_t number, uint64_t to);
static int expect_version_change(struct engine_window *window, uint64_t connection, uint64_t from, uint64_t to, struct told *told);
static int expect_blocked(struct engine_window *window, uint64_t number, uint64_t from, uint64_t to);
static int expect_count(struct engine_window *window, uint64_t number, uint64_t count);
static int expect_record(struct engine_window *window, uint64_t number, const struct wb_buffer *value);
static int expect_text(struct engine_window *window, uint64_t number, const char *text);
static void quiet(struct engine_window *window);
static void hold(struct engine_rig *rig, struct engine_window *window);
static void release(struct engine_rig *rig, struct engine_window *window);
static double seconds(void);
static void make_database(struct engine_window *window, const char *name);
static void upgrade_records(struct engine_window *window, uint64_t transaction, const struct told *told);
static void reboot(struct engine_rig *rig);
static uint64_t version_on_disk(struct wb_storage_queue *queue, const char *name, unsigned records);
static void check_index_count(struct wb_idb_transaction *transaction, unsigned count);
static void check_read(struct wb_idb_transaction *transaction, unsigned key, const struct wb_buffer *value);
static void check_not_seen(struct engine_window *window, int existing);
static void test_new(void);
static void test_index_steps(void);
static void test_shape_changes(void);
static void test_answers(void);
static void test_chromium(void);
static void test_running_transaction(void);
static void test_delete(void);
static void test_leaves(void);
static void leave_round(int stage, int holder_leaves);
static void test_close_inside(void);
static void test_leave_commit(void);
static void test_new_failures(void);
static int new_failure_round(int kind, size_t offset, int *reached);
static void test_manifest_failure(void);
static size_t find_manifest_write(void);
static void test_allocations(int existing);

/*
 * Runs every test.
 */
int
main(void)
{
	int error;

	/* The engine's threads are the POSIX ones. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL: no threads\n");
		return 1;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);

	/* Each part says when it is through, so that a hang is told apart. */
	test_new();
	printf("new database: done\n");
	test_index_steps();
	printf("index built in steps: done\n");
	test_shape_changes();
	printf("shape changes: done\n");
	test_answers();
	printf("answers of the connections: done\n");
	test_chromium();
	printf("page order: done\n");
	test_running_transaction();
	printf("running transaction: done\n");
	test_delete();
	printf("delete: done\n");
	test_leaves();
	printf("leaves: done\n");
	test_close_inside();
	printf("close inside: done\n");
	test_leave_commit();
	printf("leave after commit: done\n");
	test_new_failures();
	printf("new database failures: done\n");
	test_manifest_failure();
	printf("manifest failure: done\n");
	test_allocations(0);
	test_allocations(1);
	printf("allocations: done\n");

	/* The result. */
	if (check_failures != 0) {
		printf("FAIL: %lu checks\n", check_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
}

/* The engine's thread's allocations, failing the one asked. */
void *
__wrap_malloc(
	size_t size)
{
	int fails;

	/* One of the engine's thread may fail. */
	fails = alloc_fails();
	if (fails != 0)
		return NULL;
	return __real_malloc(size);
}

/* As __wrap_malloc. */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	int fails;

	/* One of the engine's thread may fail. */
	fails = alloc_fails();
	if (fails != 0)
		return NULL;
	return __real_calloc(count, size);
}

/* As __wrap_malloc. */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	int fails;

	/* One of the engine's thread may fail. */
	fails = alloc_fails();
	if (fails != 0)
		return NULL;
	return __real_realloc(pointer, size);
}

/* Says where a check failed and counts it. */
static void
check_failed(
	int line,
	const char *condition)
{
	printf("FAIL: line %d: %s\n", line, condition);
	check_failures++;
}

/* Tells whether this allocation is the one to fail. */
static int
alloc_fails(void)
{
	size_t count;
	size_t at;
	int armed;
	int engine;

	armed = __atomic_load_n(&alloc_armed, __ATOMIC_SEQ_CST);
	if (armed == 0)
		return 0;
	engine = engine_rig_on_engine_thread();
	if (engine == 0)
		return 0;
	count = __atomic_add_fetch(&alloc_count, 1U, __ATOMIC_SEQ_CST);
	at = __atomic_load_n(&alloc_fail_at, __ATOMIC_SEQ_CST);
	return count == at;
}

/* Fills units with an ASCII string. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	size_t i;

	wb_units_init(units);
	for (i = 0; text[i] != '\0'; i++)
		CHECK(wb_units_append_code_point(units, (unsigned char)text[i]) == 0);
}

/* Fills out with the comparison bytes of a number key. */
static void
key_of(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_key_writer writer;

	wb_buffer_init(out);
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(out, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
}

/* Writes the tag that says what kind of value follows. */
static void
tag_of(
	struct wb_idb_value_writer *writer,
	char tag)
{
	struct wb_idb_item item;
	uint16_t unit;

	unit = (unsigned char)tag;
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = &unit;
	item.length = 1;
	CHECK(wb_idb_value_put(writer, &item) == 0);
}

/* Fills out with the serialized value of an ASCII string. */
static void
value_of(
	struct wb_buffer *out,
	const char *text)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t units[64];
	size_t length;
	size_t i;

	length = strlen(text);
	CHECK(length <= 64U);
	for (i = 0; i < length; i++)
		units[i] = (unsigned char)text[i];
	wb_buffer_init(out);
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	tag_of(&writer, 's');
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* Fills out with the value of a string of LONG_UNITS units. */
static void
long_value(
	struct wb_buffer *out)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	size_t i;

	units = malloc(LONG_UNITS * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < LONG_UNITS; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	wb_buffer_init(out);
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	tag_of(&writer, 's');
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = LONG_UNITS;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(units);
}

/* A request of a kind with its numbers. */
static struct wb_idb_request *
request_of(
	int kind,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction)
{
	struct wb_idb_request *request;

	request = wb_idb_request_new(kind);
	CHECK(request != NULL);
	request->number = number;
	request->connection = connection;
	request->transaction = transaction;
	return request;
}

/* Sends a request, which the engine takes. */
static void
send(
	struct engine_window *window,
	struct wb_idb_request *request)
{
	int error;

	error = wb_idb_client_send(window->client, request);
	CHECK(error == 0);
	if (error != 0)
		wb_idb_request_free(request);
}

/* Sends an open of a version (0: none asked). */
static void
send_open(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction,
	const char *name,
	uint64_t version)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_OPEN, number, connection, transaction);
	units_of(&request->name, name);
	request->version = version;
	send(window, request);
}

/* Sends a delete of a database. */
static void
send_delete(
	struct engine_window *window,
	uint64_t number,
	const char *name)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_DELETE_DATABASE, number, 0, 0);
	units_of(&request->name, name);
	send(window, request);
}

/* Sends a CLOSE, COMMIT or ABORT. */
static void
send_plain(
	struct engine_window *window,
	int kind,
	uint64_t connection,
	uint64_t transaction)
{
	struct wb_idb_request *request;

	request = request_of(kind, 0, connection, transaction);
	send(window, request);
}

/* Sends the TOLD of a serial. */
static void
send_told(
	struct engine_window *window,
	uint64_t connection,
	uint64_t serial)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_TOLD, 0, connection, 0);
	request->version = serial;
	send(window, request);
}

/* Begins a transaction of the store STORE. */
static void
send_begin(
	struct engine_window *window,
	uint64_t transaction,
	uint64_t connection,
	int write)
{
	struct wb_idb_request *request;
	uint32_t store;

	request = request_of(WB_IDB_REQUEST_BEGIN, transaction, connection, transaction);
	request->write = write;
	store = STORE;
	CHECK(wb_vector_push(&request->scope, &store) == 0);
	send(window, request);
}

/* Sends the making of a store with no key path. */
static void
send_store_new(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	uint32_t id,
	const char *name)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_STORE_NEW, number, 1, transaction);
	units_of(&request->name, name);
	request->id = id;
	request->path.kind = WB_IDB_PATH_NONE;
	send(window, request);
}

/* Sends the making of an index of a store over the key path "length". */
static void
send_index_new(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	uint32_t store,
	uint32_t id,
	const char *name)
{
	struct wb_idb_request *request;
	struct wb_units part;

	request = request_of(WB_IDB_REQUEST_INDEX_NEW, number, 1, transaction);
	units_of(&request->name, name);
	request->store = store;
	request->id = id;
	request->path.kind = WB_IDB_PATH_ONE;
	units_of(&part, "length");
	CHECK(wb_vector_push(&request->path.strings, &part) == 0);
	send(window, request);
}

/* Puts a value at a number key. */
static void
send_put(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	uint32_t store,
	unsigned key,
	const struct wb_buffer *value)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_PUT, number, 1, transaction);
	request->store = store;
	key_of(&request->key, (double)key);
	CHECK(wb_buffer_append(&request->value, value->data, value->length) == 0);
	send(window, request);
}

/* Puts a short string at a number key of the store STORE. */
static void
send_text(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned key,
	const char *text)
{
	struct wb_buffer value;

	value_of(&value, text);
	send_put(window, number, transaction, STORE, key, &value);
	wb_buffer_release(&value);
}

/* Gets the record of a number key. */
static void
send_get(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	uint32_t store,
	unsigned key)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_GET, number, 1, transaction);
	request->store = store;
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	send(window, request);
}

/* Counts a store or an index. */
static void
send_count(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	uint32_t store,
	uint32_t index)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_COUNT, number, 1, transaction);
	request->store = store;
	request->index = index;
	send(window, request);
}

/*
 * The next answer of a window, moving the clock while it waits, so that what
 * is due by the clock happens; NULL when none came.
 */
static struct wb_idb_answer *
take(
	struct engine_rig *rig,
	struct engine_window *window)
{
	struct wb_idb_answer *answer;
	unsigned round;

	for (round = 0; round < 5000U; round++) {
		answer = wb_idb_client_take(window->client);
		if (answer != NULL)
			return answer;
		engine_rig_advance(rig, 5);
		usleep(1000);
	}
	return NULL;
}

/* Takes the next answer of a kind with a number and a failure. */
static int
expect(
	struct engine_window *window,
	int kind,
	uint64_t number,
	int failure)
{
	return engine_window_expect(window, kind, number, failure);
}

/* Takes the next answer: the UPGRADE of an open, keeping the next ids it told. */
static int
expect_upgrade(
	struct engine_window *window,
	uint64_t number,
	uint64_t from,
	uint64_t to,
	struct told *told)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_UPGRADE && answer->number == number &&
	    answer->failure == WB_IDB_FAILURE_NONE && answer->from == from && answer->to == to && answer->shape != NULL;
	if (good != 0 && told != NULL) {
		told->next_store = answer->shape->next_store;
		told->next_index = answer->shape->next_index;
	}
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: a successful open at a version. */
static int
expect_open(
	struct engine_window *window,
	uint64_t number,
	uint64_t to)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number &&
	    answer->failure == WB_IDB_FAILURE_NONE && answer->to == to && answer->shape != NULL;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: a connection is asked to close. */
static int
expect_version_change(
	struct engine_window *window,
	uint64_t connection,
	uint64_t from,
	uint64_t to,
	struct told *told)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_VERSION_CHANGE && answer->connection == connection &&
	    answer->from == from && answer->to == to && answer->serial != 0;
	if (good != 0 && told != NULL)
		told->serial = answer->serial;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: the asker is blocked. */
static int
expect_blocked(
	struct engine_window *window,
	uint64_t number,
	uint64_t from,
	uint64_t to)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_BLOCKED && answer->number == number &&
	    answer->from == from && answer->to == to;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: the count of a request. */
static int
expect_count(
	struct engine_window *window,
	uint64_t number,
	uint64_t count)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number &&
	    answer->failure == WB_IDB_FAILURE_NONE && answer->count == count;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: the result of a get with this value, or with no record (NULL). */
static int
expect_record(
	struct engine_window *window,
	uint64_t number,
	const struct wb_buffer *value)
{
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	int good;
	int compared;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = 0;
	if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number && answer->failure == WB_IDB_FAILURE_NONE) {
		if (value == NULL) {
			good = answer->records.count == 0;
		} else if (answer->records.count == 1U) {
			record = wb_vector_at(&answer->records, 0);
			if (record->value.length == value->length) {
				compared = memcmp(record->value.data, value->data, value->length);
				good = compared == 0;
			}
		}
	}
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: the result of a get of a short string, or of nothing (NULL). */
static int
expect_text(
	struct engine_window *window,
	uint64_t number,
	const char *text)
{
	struct wb_buffer value;
	int good;

	if (text == NULL)
		return expect_record(window, number, NULL);
	value_of(&value, text);
	good = expect_record(window, number, &value);
	wb_buffer_release(&value);
	return good;
}

/* Two round trips: what was sent before is handled, and no answer of the window is left. */
static void
quiet(
	struct engine_window *window)
{
	CHECK(engine_window_barrier(window, BARRIER));
	CHECK(engine_window_barrier(window, BARRIER + 1U));
}

/* Holds the engine's thread, so that what is sent next is read in one batch. */
static void
hold(
	struct engine_rig *rig,
	struct engine_window *window)
{
	engine_rig_gate(rig, 1);
	CHECK(engine_window_send(window, WB_IDB_REQUEST_ESTIMATE, BARRIER + 2U) == 0);
	CHECK(engine_rig_wait_held(rig));
}

/* Lets the engine's thread go on. */
static void
release(
	struct engine_rig *rig,
	struct engine_window *window)
{
	engine_rig_gate(rig, 0);
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, BARRIER + 2U, WB_IDB_FAILURE_UNKNOWN));
}

/* The system's monotonic clock in seconds. */
static double
seconds(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (double)now.tv_sec + (double)now.tv_nsec / 1e9;
}

/*
 * Makes the database of a name at version 1 through the engine: the store "s"
 * with the index "len" and the records 1 "abc", 2 "de" and 3, long.  The
 * window's connection 2 is used and closed.
 */
static void
make_database(
	struct engine_window *window,
	const char *name)
{
	struct told told;

	send_open(window, 50, 2, 51, name, 1);
	CHECK(expect_upgrade(window, 50, 0, 1, &told));
	upgrade_records(window, 51, &told);
	send_plain(window, WB_IDB_REQUEST_COMMIT, 2, 51);
	CHECK(expect(window, WB_IDB_ANSWER_ENDED, 50, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(window, 50, 1));
	send_plain(window, WB_IDB_REQUEST_CLOSE, 2, 0);
}

/* Makes the store, the index and the three records in a change of version, and takes their results. */
static void
upgrade_records(
	struct engine_window *window,
	uint64_t transaction,
	const struct told *told)
{
	struct wb_buffer value;

	CHECK(told->next_store == STORE && told->next_index == INDEX);
	long_value(&value);
	send_store_new(window, 60, transaction, told->next_store, "s");
	send_index_new(window, 61, transaction, STORE, told->next_index, "len");
	send_text(window, 62, transaction, 1, "abc");
	send_text(window, 63, transaction, 2, "de");
	send_put(window, 64, transaction, STORE, 3, &value);
	send_count(window, 65, transaction, STORE, INDEX);
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 60, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 61, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 62, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 63, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 64, WB_IDB_FAILURE_NONE));
	CHECK(expect_count(window, 65, 3));
	wb_buffer_release(&value);
}

/* Closes the engine and the queue, gives the disk whole again, and starts anew over the same records. */
static void
reboot(
	struct engine_rig *rig)
{
	wb_idb_engine_close(rig->engine);
	rig->engine = NULL;
	wb_storage_queue_close(rig->queue);
	rig->queue = NULL;
	wb_crash_store_reset_controls(rig->store);
	CHECK(wb_storage_queue_open(wb_crash_store_calls(), rig->store, &rig->queue) == 0);
	CHECK(wb_idb_engine_open(rig->queue, NULL, &rig->engine) == 0);
}

/*
 * The version of a database on the disk, 0 when it is not there; with records
 * 3 or 4 a database that is there is checked to hold the store, its index and
 * the records of make_database (with 4 also key 4, "four").
 */
static uint64_t
version_on_disk(
	struct wb_storage_queue *queue,
	const char *name,
	unsigned records)
{
	const struct wb_idb_manifest_store *store_of;
	struct wb_idb_transaction *transaction;
	struct wb_idb_database *database;
	struct wb_idb_store *store;
	struct wb_idb_site *site;
	struct wb_buffer value;
	struct wb_units units;
	uint64_t version;
	int present;

	store = NULL;
	CHECK(wb_idb_store_open(queue, NULL, &store) == WB_IDB_OK);
	CHECK(wb_idb_site_open(store, (const unsigned char *)KEY, strlen(KEY), &site) == WB_IDB_OK);
	units_of(&units, name);
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	version = 0;
	if (present != 0 && records == 0U)
		version = database->manifest.version;
	if (present != 0 && records != 0U) {
		version = database->manifest.version;
		store_of = wb_idb_manifest_find_store(&database->manifest, STORE);
		CHECK(store_of != NULL && wb_idb_manifest_find_index(store_of, INDEX) != NULL);
		transaction = NULL;
		CHECK(wb_idb_transaction_open(database, 0, &transaction) == WB_IDB_OK);
		value_of(&value, "abc");
		check_read(transaction, 1, &value);
		wb_buffer_release(&value);
		value_of(&value, "de");
		check_read(transaction, 2, &value);
		wb_buffer_release(&value);
		long_value(&value);
		check_read(transaction, 3, &value);
		wb_buffer_release(&value);
		if (records >= 4U) {
			value_of(&value, "four");
			check_read(transaction, 4, &value);
			wb_buffer_release(&value);
		} else {
			check_read(transaction, 4, NULL);
		}
		check_index_count(transaction, records);
		wb_idb_transaction_abort(transaction);
	}
	if (present != 0)
		wb_idb_site_leave(site, database);
	wb_units_release(&units);
	wb_idb_store_close(store);
	wb_storage_queue_flush(queue);
	return version;
}

/* Checks the number of records the index holds. */
static void
check_index_count(
	struct wb_idb_transaction *transaction,
	unsigned count)
{
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;

	request = request_of(WB_IDB_REQUEST_COUNT, 1, 1, 1);
	request->store = STORE;
	request->index = INDEX;
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);
	CHECK(wb_idb_request_read(transaction, request, answer) == WB_IDB_OK);
	CHECK(answer->count == count);
	wb_idb_answer_free(answer);
	wb_idb_request_free(request);
}

/* Checks the record of a key: this value, or none (NULL). */
static void
check_read(
	struct wb_idb_transaction *transaction,
	unsigned key,
	const struct wb_buffer *value)
{
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	int compared;

	request = request_of(WB_IDB_REQUEST_GET, 1, 1, 1);
	request->store = STORE;
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);
	CHECK(wb_idb_request_read(transaction, request, answer) == WB_IDB_OK);
	if (value == NULL) {
		CHECK(answer->records.count == 0);
	} else {
		CHECK(answer->records.count == 1U);
		if (answer->records.count == 1U) {
			record = wb_vector_at(&answer->records, 0);
			CHECK(record->value.length == value->length);
			if (record->value.length == value->length) {
				compared = memcmp(record->value.data, value->data, value->length);
				CHECK(compared == 0);
			}
		}
	}
	wb_idb_answer_free(answer);
	wb_idb_request_free(request);
}

/*
 * A new database: UPGRADE, the results of its requests, ENDED, then the result
 * of the open; after closing and opening again the records are there.
 */
static void
test_new(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;
	struct told told;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "n", 0);
	CHECK(expect_upgrade(&window, 1, 0, 1, &told));

	/* A transaction of the connection that changes its version is over at once. */
	send_begin(&window, 3, 1, 0);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_ABORTED));

	/* The stores it makes are read at once. */
	upgrade_records(&window, 2, &told);
	send_get(&window, 66, 2, STORE, 1);
	CHECK(expect_text(&window, 66, "abc"));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&window, 1, 1));

	/* Closed, and opened again with no version. */
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	send_open(&window, 4, 4, 5, "n", 0);
	CHECK(expect_open(&window, 4, 1));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 4, 0);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);

	/* Read from the disk after a restart. */
	reboot(&rig);
	CHECK(version_on_disk(rig.queue, "n", 3) == 1);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 7, 1, 8, "n", 0);
	CHECK(expect_open(&window, 7, 1));
	send_begin(&window, 9, 1, 0);
	send_get(&window, 10, 9, STORE, 2);
	send_count(&window, 11, 9, STORE, INDEX);
	long_value(&value);
	send_get(&window, 12, 9, STORE, 3);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 9);
	CHECK(expect_text(&window, 10, "de"));
	CHECK(expect_count(&window, 11, 3));
	CHECK(expect_record(&window, 12, &value));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 9, WB_IDB_FAILURE_NONE));
	wb_buffer_release(&value);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/* An index over more records than one step takes is built in several, and requests behind it wait. */
static void
test_index_steps(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct told told;
	struct wb_buffer value;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "n", 1);
	CHECK(expect_upgrade(&window, 1, 0, 1, &told));
	send_store_new(&window, 3, 2, told.next_store, "s");
	value_of(&value, "abc");
	for (i = 1; i <= MANY_RECORDS; i++)
		send_put(&window, 100U + i, 2, STORE, i, &value);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	for (i = 1; i <= MANY_RECORDS; i++)
		CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 100U + i, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&window, 1, 1));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);

	/* A second version builds the index over them. */
	send_open(&window, 4, 1, 5, "n", 2);
	CHECK(expect_upgrade(&window, 4, 1, 2, &told));
	CHECK(told.next_index == INDEX);
	send_index_new(&window, 6, 5, STORE, told.next_index, "len");
	send_count(&window, 7, 5, STORE, INDEX);
	send_put(&window, 8, 5, STORE, MANY_RECORDS + 1U, &value);
	send_count(&window, 9, 5, STORE, INDEX);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 5);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 6, WB_IDB_FAILURE_NONE));
	CHECK(expect_count(&window, 7, MANY_RECORDS));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 8, WB_IDB_FAILURE_NONE));
	CHECK(expect_count(&window, 9, MANY_RECORDS + 1U));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 4, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&window, 4, 2));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);

	/* An abort while an index is built drops it. */
	send_open(&window, 10, 1, 11, "n", 3);
	CHECK(expect_upgrade(&window, 10, 2, 3, &told));
	send_index_new(&window, 12, 11, STORE, told.next_index, "more");
	send_plain(&window, WB_IDB_REQUEST_ABORT, 1, 11);
	for (;;) {
		struct wb_idb_answer *answer;
		int ended;

		answer = engine_window_next(&window);
		CHECK(answer != NULL);
		if (answer == NULL)
			break;
		ended = answer->kind == WB_IDB_ANSWER_ENDED;
		if (ended != 0)
			CHECK(answer->failure == WB_IDB_FAILURE_ABORTED);
		wb_idb_answer_free(answer);
		if (ended != 0)
			break;
	}
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 10, WB_IDB_FAILURE_ABORTED));

	/* A unique index over records that have one key fails the change. */
	send_open(&window, 15, 1, 16, "n", 3);
	CHECK(expect_upgrade(&window, 15, 2, 3, &told));
	{
		struct wb_idb_request *request;
		struct wb_units part;

		request = request_of(WB_IDB_REQUEST_INDEX_NEW, 17, 1, 16);
		units_of(&request->name, "one");
		request->store = STORE;
		request->id = told.next_index;
		request->unique = 1;
		request->path.kind = WB_IDB_PATH_ONE;
		units_of(&part, "length");
		CHECK(wb_vector_push(&request->path.strings, &part) == 0);
		send(&window, request);
	}
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 17, WB_IDB_FAILURE_CONSTRAINT));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 15, WB_IDB_FAILURE_CONSTRAINT));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 15, WB_IDB_FAILURE_ABORTED));
	send_open(&window, 13, 1, 14, "n", 0);
	CHECK(expect_open(&window, 13, 2));
	quiet(&window);
	wb_buffer_release(&value);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/* Renaming and removing in a change of version, a store put into after its removal, and an id that is not the next. */
static void
test_shape_changes(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_buffer value;
	struct told told;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "n");

	/* A second store is made and removed, the index renamed and then removed. */
	send_open(&window, 1, 1, 2, "n", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2, &told));
	send_store_new(&window, 3, 2, told.next_store, "t");
	request = request_of(WB_IDB_REQUEST_STORE_RENAME, 4, 1, 2);
	request->store = STORE;
	units_of(&request->name, "renamed");
	send(&window, request);
	request = request_of(WB_IDB_REQUEST_INDEX_REMOVE, 5, 1, 2);
	request->store = STORE;
	request->index = INDEX;
	send(&window, request);
	request = request_of(WB_IDB_REQUEST_STORE_REMOVE, 6, 1, 2);
	request->store = told.next_store;
	send(&window, request);
	value_of(&value, "gone");
	send_put(&window, 7, 2, told.next_store, 1, &value);
	wb_buffer_release(&value);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 5, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 6, WB_IDB_FAILURE_NONE));

	/* A put into the store removed is the page's mistake: the change is aborted. */
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 7, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_ABORTED));

	/* An id that is not the next aborts it too. */
	send_open(&window, 8, 1, 9, "n", 2);
	CHECK(expect_upgrade(&window, 8, 1, 2, &told));
	send_store_new(&window, 10, 9, told.next_store + 1U, "t");
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 10, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 8, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 8, WB_IDB_FAILURE_ABORTED));

	/* The rename that committed is in the shape the open tells. */
	send_open(&window, 11, 1, 12, "n", 2);
	CHECK(expect_upgrade(&window, 11, 1, 2, &told));
	request = request_of(WB_IDB_REQUEST_STORE_RENAME, 13, 1, 12);
	request->store = STORE;
	units_of(&request->name, "renamed");
	send(&window, request);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 12);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 13, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 11, WB_IDB_FAILURE_NONE));
	answer = engine_window_next(&window);
	CHECK(answer != NULL && answer->kind == WB_IDB_ANSWER_RESULT && answer->shape != NULL);
	if (answer != NULL && answer->shape != NULL) {
		const struct wb_idb_manifest_store *store;

		store = wb_idb_manifest_find_store(answer->shape, STORE);
		CHECK(store != NULL && store->name.length == 7U && store->name.data[0] == 'r');
	}
	wb_idb_answer_free(answer);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * What a connection answers: a CLOSE before its TOLD blocks nobody, a TOLD
 * before its CLOSE and a TOLD alone block once; a TOLD of an older question
 * does not count.
 */
static void
test_answers(void)
{
	struct engine_window holder;
	struct engine_window asker;
	struct engine_window other;
	struct engine_rig rig;
	struct told told;
	int variant;

	for (variant = 0; variant < 4; variant++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		CHECK(engine_window_open(&rig, &holder, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &asker, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &other, KEY, 0) == 0);
		make_database(&holder, "n");
		send_open(&holder, 1, 1, 2, "n", 0);
		CHECK(expect_open(&holder, 1, 1));
		if (variant == 3) {
			send_open(&other, 1, 1, 2, "n", 0);
			CHECK(expect_open(&other, 1, 1));
		}

		send_open(&asker, 3, 1, 4, "n", 2);
		CHECK(expect_version_change(&holder, 1, 1, 2, &told));
		if (variant == 3) {
			struct told second;

			/* One closes, the other only says it was told. */
			CHECK(expect_version_change(&other, 1, 1, 2, &second));
			CHECK(second.serial == told.serial);
			send_plain(&other, WB_IDB_REQUEST_CLOSE, 1, 0);
			quiet(&asker);
		}
		switch (variant) {
		case 0:
			/* CLOSE from the handler, then TOLD: nobody is blocked. */
			send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
			send_told(&holder, 1, told.serial);
			CHECK(expect_upgrade(&asker, 3, 1, 2, NULL));
			break;
		case 1:
			/* TOLD, then CLOSE a little later: blocked once. */
			send_told(&holder, 1, told.serial);
			CHECK(expect_blocked(&asker, 3, 1, 2));
			usleep(50000);
			engine_rig_advance(&rig, 50);
			quiet(&asker);
			send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
			CHECK(expect_upgrade(&asker, 3, 1, 2, NULL));
			break;
		default:
			/* TOLD alone (and an old serial before it): blocked once, and waits for the close. */
			send_told(&holder, 1, told.serial - 1U);
			quiet(&asker);
			send_told(&holder, 1, told.serial);
			CHECK(expect_blocked(&asker, 3, 1, 2));
			send_told(&holder, 1, told.serial);
			quiet(&asker);
			engine_rig_advance(&rig, 100000);
			quiet(&asker);
			send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
			CHECK(expect_upgrade(&asker, 3, 1, 2, NULL));
			break;
		}
		send_plain(&asker, WB_IDB_REQUEST_ABORT, 1, 4);
		CHECK(expect(&asker, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_ABORTED));
		CHECK(expect(&asker, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_ABORTED));
		quiet(&asker);
		quiet(&holder);
		engine_window_leave(&holder);
		engine_window_leave(&asker);
		engine_window_leave(&other);
		engine_rig_close(&rig);
		engine_window_destroy(&holder);
		engine_window_destroy(&asker);
		engine_window_destroy(&other);
	}
}

/*
 * The order a page sees: versionchange 1>2, blocked 1>2, closed, upgrade, and
 * after an abort in it the open fails and the version stays 1; a lower version
 * is refused.
 */
static void
test_chromium(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct told told;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "a");
	send_open(&window, 1, 1, 2, "a", 0);
	CHECK(expect_open(&window, 1, 1));

	send_open(&window, 3, 3, 4, "a", 2);
	CHECK(expect_version_change(&window, 1, 1, 2, &told));
	send_told(&window, 1, told.serial);
	CHECK(expect_blocked(&window, 3, 1, 2));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	CHECK(expect_upgrade(&window, 3, 1, 2, NULL));
	send_plain(&window, WB_IDB_REQUEST_ABORT, 3, 4);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_ABORTED));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_ABORTED));

	/* The version after the abort, and a version below it. */
	send_open(&window, 5, 5, 6, "a", 0);
	CHECK(expect_open(&window, 5, 1));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 5, 0);
	send_open(&window, 7, 7, 8, "a", 3);
	CHECK(expect_upgrade(&window, 7, 1, 3, NULL));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 7, 8);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 7, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&window, 7, 3));
	send_open(&window, 9, 9, 10, "a", 2);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 9, WB_IDB_FAILURE_VERSION));
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * A connection closed while its transaction runs: the change of version of
 * another waits for the end of the transaction, without blocked.
 */
static void
test_running_transaction(void)
{
	struct engine_window holder;
	struct engine_window asker;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &holder, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &asker, KEY, 0) == 0);
	make_database(&holder, "n");
	send_open(&holder, 1, 1, 2, "n", 0);
	CHECK(expect_open(&holder, 1, 1));
	send_begin(&holder, 3, 1, 1);
	send_text(&holder, 4, 3, 4, "four");
	CHECK(expect(&holder, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_NONE));
	send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);

	send_open(&asker, 5, 1, 6, "n", 2);
	quiet(&asker);
	quiet(&holder);
	send_plain(&holder, WB_IDB_REQUEST_COMMIT, 1, 3);
	CHECK(expect(&holder, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect_upgrade(&asker, 5, 1, 2, NULL));

	/* What it committed is there. */
	send_get(&asker, 7, 6, STORE, 4);
	CHECK(expect_text(&asker, 7, "four"));
	send_plain(&asker, WB_IDB_REQUEST_COMMIT, 1, 6);
	CHECK(expect(&asker, WB_IDB_ANSWER_ENDED, 5, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&asker, 5, 2));
	engine_window_leave(&holder);
	engine_window_leave(&asker);
	engine_window_destroy(&holder);
	engine_window_destroy(&asker);
	reboot(&rig);
	CHECK(version_on_disk(rig.queue, "n", 4) == 2);
	engine_rig_close(&rig);
}

/* A delete asks the connections, is blocked once, and then deletes. */
static void
test_delete(void)
{
	struct engine_window holder;
	struct engine_window asker;
	struct engine_rig rig;
	struct wb_idb_answer *answer;
	struct told told;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &holder, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &asker, KEY, 0) == 0);
	make_database(&holder, "n");
	send_open(&holder, 1, 1, 2, "n", 0);
	CHECK(expect_open(&holder, 1, 1));
	send_delete(&asker, 3, "n");
	CHECK(expect_version_change(&holder, 1, 1, 0, &told));
	send_told(&holder, 1, told.serial);
	CHECK(expect_blocked(&asker, 3, 1, 0));
	send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
	answer = engine_window_next(&asker);
	CHECK(answer != NULL && answer->kind == WB_IDB_ANSWER_RESULT && answer->number == 3);
	CHECK(answer != NULL && answer->failure == WB_IDB_FAILURE_NONE && answer->from == 1);
	wb_idb_answer_free(answer);

	/* It is gone: opening it makes a new one. */
	send_open(&asker, 4, 1, 5, "n", 0);
	CHECK(expect_upgrade(&asker, 4, 0, 1, NULL));
	send_plain(&asker, WB_IDB_REQUEST_ABORT, 1, 5);
	CHECK(expect(&asker, WB_IDB_ANSWER_ENDED, 4, WB_IDB_FAILURE_ABORTED));
	CHECK(expect(&asker, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_ABORTED));
	quiet(&asker);
	engine_window_leave(&holder);
	engine_window_leave(&asker);
	engine_window_destroy(&holder);
	engine_window_destroy(&asker);
	reboot(&rig);
	CHECK(version_on_disk(rig.queue, "n", 3) == 0);
	engine_rig_close(&rig);
}

/* The asker or the holder leaves at each stage of the wait and the change. */
static void
test_leaves(void)
{
	int stage;
	int holder;

	for (stage = 0; stage < 4; stage++) {
		for (holder = 0; holder < 2; holder++)
			leave_round(stage, holder);
	}
}

/*
 * One leave: stage 0 before the door looked, 1 while the holder is asked, 2
 * while its close is waited for, 3 while the change runs.  The next open goes
 * on within a second.
 */
static void
leave_round(
	int stage,
	int holder_leaves)
{
	struct engine_window holder;
	struct engine_window asker;
	struct engine_window next;
	struct engine_rig rig;
	struct told told;
	struct told again;
	double start;
	double end;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &holder, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &asker, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &next, KEY, 0) == 0);
	make_database(&holder, "n");
	send_open(&holder, 1, 1, 2, "n", 0);
	CHECK(expect_open(&holder, 1, 1));

	/* Up to the stage. */
	if (stage == 0) {
		hold(&rig, &next);
		send_open(&asker, 3, 1, 4, "n", 2);
		if (holder_leaves != 0)
			engine_window_leave(&holder);
		else
			engine_window_leave(&asker);
		release(&rig, &next);
	} else {
		send_open(&asker, 3, 1, 4, "n", 2);
		CHECK(expect_version_change(&holder, 1, 1, 2, &told));
		if (stage == 2) {
			send_told(&holder, 1, told.serial);
			CHECK(expect_blocked(&asker, 3, 1, 2));
		}
		if (stage == 3) {
			send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
			send_told(&holder, 1, told.serial);
			CHECK(expect_upgrade(&asker, 3, 1, 2, NULL));
		}
		if (holder_leaves != 0)
			engine_window_leave(&holder);
		else
			engine_window_leave(&asker);
	}

	start = seconds();
	if (holder_leaves != 0) {
		/* The asker's change goes on; aborted, the next one opens. */
		if (stage != 3)
			CHECK(expect_upgrade(&asker, 3, 1, 2, NULL));
		send_plain(&asker, WB_IDB_REQUEST_ABORT, 1, 4);
		CHECK(expect(&asker, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_ABORTED));
		CHECK(expect(&asker, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_ABORTED));
		send_open(&next, 7, 1, 8, "n", 0);
		CHECK(expect_open(&next, 7, 1));
	} else if (stage == 1) {
		/* The next one asks again; an answer to the first question does not count. */
		send_open(&next, 7, 1, 8, "n", 2);
		CHECK(expect_version_change(&holder, 1, 1, 2, &again));
		CHECK(again.serial > told.serial);
		send_told(&holder, 1, told.serial);
		quiet(&next);
		send_told(&holder, 1, again.serial);
		CHECK(expect_blocked(&next, 7, 1, 2));
		send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
		CHECK(expect_upgrade(&next, 7, 1, 2, NULL));
		send_plain(&next, WB_IDB_REQUEST_ABORT, 1, 8);
		CHECK(expect(&next, WB_IDB_ANSWER_ENDED, 7, WB_IDB_FAILURE_ABORTED));
		CHECK(expect(&next, WB_IDB_ANSWER_RESULT, 7, WB_IDB_FAILURE_ABORTED));
	} else {
		/* The database is at version 1 and opens. */
		send_open(&next, 7, 1, 8, "n", 0);
		CHECK(expect_open(&next, 7, 1));
	}
	end = seconds();
	CHECK(end - start < 1.0);
	quiet(&next);

	if (holder.client != NULL)
		engine_window_leave(&holder);
	if (asker.client != NULL)
		engine_window_leave(&asker);
	engine_window_leave(&next);
	engine_rig_close(&rig);
	engine_window_destroy(&holder);
	engine_window_destroy(&asker);
	engine_window_destroy(&next);
}

/* A CLOSE inside a change of version: the change is carried out, and the open is told as aborted. */
static void
test_close_inside(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct told told;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "n");
	send_open(&window, 1, 1, 2, "n", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2, &told));
	send_text(&window, 3, 2, 4, "four");
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_ABORTED));

	/* The connection is closed: a transaction of it is over at once. */
	send_begin(&window, 4, 1, 0);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 4, WB_IDB_FAILURE_ABORTED));
	engine_window_leave(&window);
	engine_window_destroy(&window);
	reboot(&rig);
	CHECK(version_on_disk(rig.queue, "n", 4) == 2);
	engine_rig_close(&rig);
}

/*
 * A leave after COMMIT writes the change, a new database included; a leave
 * before it takes the change back.
 */
static void
test_leave_commit(void)
{
	struct engine_window window;
	struct engine_window probe;
	struct engine_rig rig;
	struct told told;
	int commit;

	for (commit = 0; commit < 2; commit++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &probe, KEY, 0) == 0);
		send_open(&window, 1, 1, 2, "n", 1);
		CHECK(expect_upgrade(&window, 1, 0, 1, &told));
		upgrade_records(&window, 2, &told);
		if (commit != 0)
			send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
		engine_window_leave(&window);
		send_open(&probe, 5, 1, 6, "n", 0);
		if (commit != 0) {
			CHECK(expect_open(&probe, 5, 1));
		} else {
			CHECK(expect_upgrade(&probe, 5, 0, 1, NULL));
			send_plain(&probe, WB_IDB_REQUEST_ABORT, 1, 6);
			CHECK(expect(&probe, WB_IDB_ANSWER_ENDED, 5, WB_IDB_FAILURE_ABORTED));
			CHECK(expect(&probe, WB_IDB_ANSWER_RESULT, 5, WB_IDB_FAILURE_ABORTED));
		}
		engine_window_leave(&probe);
		engine_window_destroy(&window);
		engine_window_destroy(&probe);
		reboot(&rig);
		CHECK(version_on_disk(rig.queue, "n", 3) == (commit != 0 ? 1U : 0U));
		engine_rig_close(&rig);
	}
}

/*
 * The making of a new database with every write and remove in turn cut off (0),
 * failed (1) or done and reported as failed (2): after a restart it is there
 * whole or not at all, and there when its end or result said so.
 */
static void
test_new_failures(void)
{
	unsigned long runs;
	size_t offset;
	int reached;
	int kind;

	runs = 0;
	for (kind = 0; kind < 3; kind++) {
		for (offset = 0; offset < 200U; offset++) {
			if (new_failure_round(kind, offset, &reached) == 0)
				break;
			runs++;
			if (reached == 0)
				break;
		}
		CHECK(offset > 3U && offset < 200U);
	}
	printf("new database failures: %lu runs\n", runs);
}

/* One round of test_new_failures; returns 0 when a check failed, and whether the failing mutation was reached. */
static int
new_failure_round(
	int kind,
	size_t offset,
	int *reached)
{
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;
	unsigned long before;
	uint64_t version;
	size_t base;
	size_t after;
	int ended;
	int result;
	int told;
	int upgraded;

	before = check_failures;
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	quiet(&window);
	wb_storage_queue_flush(rig.queue);
	base = wb_crash_store_attempts(rig.store);
	if (kind == 0)
		wb_crash_store_stop_at(rig.store, base + offset);
	if (kind == 1)
		wb_crash_store_fail_at(rig.store, base + offset, 1, EIO);
	if (kind == 2)
		wb_crash_store_fail_placed(rig.store, base + offset, EIO);

	/* The whole change, with whatever fails. */
	send_open(&window, 1, 1, 2, "n", 1);
	ended = -1;
	result = -1;
	upgraded = 0;
	told = 0;
	while (result < 0) {
		answer = take(&rig, &window);
		CHECK(answer != NULL);
		if (answer == NULL)
			break;
		if (answer->kind == WB_IDB_ANSWER_UPGRADE) {
			upgraded = 1;
			long_value(&value);
			send_store_new(&window, 3, 2, STORE, "s");
			send_index_new(&window, 4, 2, STORE, INDEX, "len");
			send_text(&window, 5, 2, 1, "abc");
			send_text(&window, 6, 2, 2, "de");
			send_put(&window, 7, 2, STORE, 3, &value);
			send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
			wb_buffer_release(&value);
		} else if (answer->kind == WB_IDB_ANSWER_ENDED) {
			CHECK(ended < 0);
			ended = answer->failure;
		} else if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == 1) {
			result = answer->failure;
		}
		wb_idb_answer_free(answer);
		told++;
		if (told > 100)
			break;
	}
	CHECK(upgraded == 0 || ended >= 0);
	quiet(&window);

	/* A failed write is no surprise: a change told complete has an open that succeeds. */
	if (kind != 0 && ended == WB_IDB_FAILURE_NONE)
		CHECK(result == WB_IDB_FAILURE_NONE);

	/* What the site tries again is tried: nothing told complete is taken away. */
	engine_rig_advance(&rig, WB_IDB_SITE_AGAIN_MS + 100U);
	quiet(&window);
	wb_storage_queue_flush(rig.queue);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	wb_idb_engine_close(rig.engine);
	rig.engine = NULL;
	wb_storage_queue_flush(rig.queue);
	after = wb_crash_store_attempts(rig.store);
	*reached = after > base + offset;

	/* What a restart finds. */
	wb_storage_queue_close(rig.queue);
	rig.queue = NULL;
	wb_crash_store_reset_controls(rig.store);
	CHECK(wb_storage_queue_open(wb_crash_store_calls(), rig.store, &rig.queue) == 0);
	version = version_on_disk(rig.queue, "n", 3);
	CHECK(version == 0 || version == 1U);

	/* A cut loses what came after it, so what was told is held against only when the disk said so. */
	if (kind != 0 || *reached == 0) {
		if (ended == WB_IDB_FAILURE_NONE || result == WB_IDB_FAILURE_NONE)
			CHECK(version == 1U);
	}
	if (*reached == 0)
		CHECK(result == WB_IDB_FAILURE_NONE && version == 1U);
	engine_rig_close(&rig);
	return check_failures == before;
}

/*
 * The M of a change of version of a database that is there is done and
 * reported as failed: the change is told as aborted, the database opens at
 * once with the old version and contents.
 */
static void
test_manifest_failure(void)
{
	struct engine_window window;
	struct engine_rig rig;
	size_t offset;
	size_t base;
	struct told told;

	offset = find_manifest_write();
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "n");
	quiet(&window);
	wb_storage_queue_flush(rig.queue);
	base = wb_crash_store_attempts(rig.store);
	wb_crash_store_fail_placed(rig.store, base + offset, EIO);
	send_open(&window, 1, 1, 2, "n", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2, &told));
	send_text(&window, 3, 2, 4, "four");
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_ABORTED));

	/* At once the old version with the old contents. */
	send_open(&window, 4, 1, 5, "n", 0);
	CHECK(expect_open(&window, 4, 1));
	send_begin(&window, 6, 1, 0);
	send_get(&window, 7, 6, STORE, 4);
	send_get(&window, 8, 6, STORE, 1);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 6);
	CHECK(expect_text(&window, 7, NULL));
	CHECK(expect_text(&window, 8, "abc"));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 6, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&window);

	/* The old M is written again after its delay, so a restart sees it too. */
	engine_rig_advance(&rig, WB_IDB_UPGRADE_AGAIN_MS + 100U);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	reboot(&rig);
	CHECK(version_on_disk(rig.queue, "n", 3) == 1);
	engine_rig_close(&rig);
}

/* The number, from the start of a change of version of a database made by make_database, of the write of its M. */
static size_t
find_manifest_write(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct told told;
	char name[64];
	unsigned space;
	size_t count;
	size_t offset;
	size_t i;
	char kind;
	int found;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "n");
	quiet(&window);
	wb_storage_queue_flush(rig.queue);
	wb_crash_store_enable_log(rig.store, 1);
	send_open(&window, 1, 1, 2, "n", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2, &told));
	send_text(&window, 3, 2, 4, "four");
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect_open(&window, 1, 2));
	wb_storage_queue_flush(rig.queue);

	/* The writes, removes and clears before the first write of an M. */
	count = wb_crash_store_log_count(rig.store);
	offset = 0;
	found = 0;
	for (i = 0; i < count; i++) {
		if (wb_crash_store_log_entry(rig.store, i, &kind, &space, name, sizeof(name)) == 0)
			break;
		if (kind == 'W' && name[0] == 'b' && name[1] == '-') {
			found = 1;
			break;
		}
		if (kind == 'W' || kind == 'X' || kind == 'C')
			offset++;
	}
	CHECK(found != 0);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
	return offset;
}

/* Checks that an open in the same run sees what was there before a change that failed. */
static void
check_not_seen(
	struct engine_window *window,
	int existing)
{
	struct told told;

	/* The old version of an existing database. */
	if (existing != 0) {
		send_open(window, 70, 7, 8, "n", 0);
		CHECK(expect_open(window, 70, 1));
		send_plain(window, WB_IDB_REQUEST_CLOSE, 7, 0);
		quiet(window);
		return;
	}

	/* A new one is not there: the open makes it again, and is given up. */
	send_open(window, 70, 7, 8, "n", 0);
	CHECK(expect_upgrade(window, 70, 0, 1, &told));
	send_plain(window, WB_IDB_REQUEST_ABORT, 7, 8);
	CHECK(expect(window, WB_IDB_ANSWER_ENDED, 70, WB_IDB_FAILURE_ABORTED));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 70, WB_IDB_FAILURE_ABORTED));
	quiet(window);
}

/*
 * Every allocation of the engine's thread fails once while a change of version
 * runs, of a new database (0) or of one that a connection holds (1): each open
 * has one result, and an UPGRADE has one ENDED.
 */
static void
test_allocations(
	int existing)
{
	struct wb_idb_answer *answer;
	struct engine_window holder;
	struct engine_window asker;
	struct engine_rig rig;
	struct wb_buffer value;
	unsigned long succeeded;
	unsigned long failed;
	size_t fail_at;
	int upgraded;
	int ended;
	int result;
	int ends;
	int results;
	int injected;
	unsigned records;
	int put_failed;
	int i;
	uint64_t version;

	succeeded = 0;
	failed = 0;
	for (fail_at = 1; fail_at < 3000U; fail_at++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		CHECK(engine_window_open(&rig, &holder, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &asker, KEY, 0) == 0);
		if (existing != 0) {
			make_database(&holder, "n");
			send_open(&holder, 1, 1, 2, "n", 0);
			CHECK(expect_open(&holder, 1, 1));
		}

		__atomic_store_n(&alloc_count, 0U, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_fail_at, fail_at, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_armed, 1, __ATOMIC_SEQ_CST);

		send_open(&asker, 3, 1, 4, "n", existing != 0 ? 2U : 1U);
		upgraded = 0;
		ended = -1;
		result = -1;
		ends = 0;
		results = 0;
		put_failed = 0;
		for (i = 0; i < 5000 && result < 0; i++) {
			/* The holder closes when asked. */
			answer = wb_idb_client_take(holder.client);
			if (answer != NULL) {
				if (answer->kind == WB_IDB_ANSWER_VERSION_CHANGE) {
					send_plain(&holder, WB_IDB_REQUEST_CLOSE, 1, 0);
					send_told(&holder, 1, answer->serial);
				}
				wb_idb_answer_free(answer);
			}
			answer = wb_idb_client_take(asker.client);
			if (answer == NULL) {
				engine_rig_advance(&rig, 5);
				usleep(1000);
				continue;
			}
			if (answer->kind == WB_IDB_ANSWER_UPGRADE) {
				upgraded = 1;
				value_of(&value, "four");
				if (existing != 0) {
					send_put(&asker, 5, 4, STORE, 4, &value);
				} else {
					send_store_new(&asker, 5, 4, STORE, "s");
				}
				send_plain(&asker, WB_IDB_REQUEST_COMMIT, 1, 4);
				wb_buffer_release(&value);
			} else if (answer->kind == WB_IDB_ANSWER_ENDED) {
				ends++;
				ended = answer->failure;
			} else if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == 3) {
				results++;
				result = answer->failure;
			} else if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == 5) {
				if (answer->failure != WB_IDB_FAILURE_NONE)
					put_failed = 1;
			}
			wb_idb_answer_free(answer);
		}
		CHECK(results == 1);
		CHECK(ends == (upgraded != 0 ? 1 : 0));
		quiet(&asker);
		quiet(&holder);
		injected = __atomic_load_n(&alloc_count, __ATOMIC_SEQ_CST) >= fail_at;
		__atomic_store_n(&alloc_armed, 0, __ATOMIC_SEQ_CST);

		/* A change that failed is not seen again in the same run. */
		if (ended != WB_IDB_FAILURE_NONE)
			check_not_seen(&asker, existing);

		/* What was told is what is there. */
		if (result == WB_IDB_FAILURE_NONE)
			succeeded++;
		else
			failed++;
		engine_window_leave(&holder);
		engine_window_leave(&asker);
		engine_window_destroy(&holder);
		engine_window_destroy(&asker);
		reboot(&rig);

		/*
		 * A change told complete is there.  One that failed may be there
		 * after a restart, but only as a whole.
		 */
		version = version_on_disk(rig.queue, "n", 0);
		if (ended == WB_IDB_FAILURE_NONE)
			CHECK(version == (existing != 0 ? 2U : 1U));
		if (existing != 0) {
			records = 3U;
			if (version == 2U && put_failed == 0)
				records = 4U;
			CHECK(version == 1U || version == 2U);
			CHECK(version_on_disk(rig.queue, "n", records) == version);
		} else {
			CHECK(version == 0U || version == 1U);
		}
		if (result == WB_IDB_FAILURE_NONE)
			CHECK(ended == WB_IDB_FAILURE_NONE);
		engine_rig_close(&rig);
		if (injected == 0)
			break;
	}
	printf("allocations (%s): %lu tried, %lu succeeded, %lu failed\n",
	    existing != 0 ? "existing" : "new", (unsigned long)(fail_at - 1U), succeeded, failed);
	CHECK(fail_at > 5U && fail_at < 3000U);
	CHECK(succeeded > 0U && failed > 0U);
}
