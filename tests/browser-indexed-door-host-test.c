/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-door.c: opening, closing, deleting and listing the
 * databases through the engine's thread, over the crash store behind the real
 * queue.  The databases are made before the engine's thread starts with the
 * functions of the sites and the change of version.
 *
 * Built with -Wl,--wrap of the allocators, so that an allocation of the
 * engine's thread can be made to fail on demand.
 *
 * Run by tests/browser-indexed-door-host-test.sh; prints PASS when all pass.
 */

#include "tests/browser-indexed-engine-rig.h"

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "storage/indexed-key.h"
#include "storage/records.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Counts a failed check and says where. */
#define CHECK(condition) \
	do { \
		if (!(condition)) \
			check_failed(__LINE__, #condition); \
	} while (0)

/* The storage key of the tests and a number no other request takes. */
#define KEY		"http://door.test"
#define BARRIER		UINT64_C(900000)
#define GATE_NUMBER	UINT64_C(999999)

/* The units of a string long enough to be a value record of its own. */
#define LONG_UNITS	40000U

/* The most bytes of a record name. */
#define NAME_BYTES	128U

/* One record looked for among those of the crash store. */
struct record_search {
	const char *prefix;
	const char *database;		/* NULL: any record of the prefix */
	char name[NAME_BYTES];
	int found;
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
static int units_are(const struct wb_units *units, const char *text);
static void upgrade_done(void *context, enum wb_idb_result result);
static void settle(struct wb_storage_queue *queue, struct wb_idb_store *store, const enum wb_idb_result *done);
static void put_string(struct wb_idb_transaction *transaction, uint32_t store, uint32_t key, size_t length);
static void add_index(struct wb_idb_transaction *transaction, uint32_t store, const char *name, const char *first, const char *second, int unique, int multi_entry);
static void add_stores(struct wb_idb_transaction *transaction);
static void make_database(struct wb_storage_queue *queue, struct wb_idb_store *store, const char *key, const char *name, uint64_t version, int rich);
static void disk_database(struct engine_rig *rig, const char *name, uint64_t version, int rich);
static int record_look(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static void record_name(struct engine_rig *rig, const char *prefix, const char *database, char *out);
static void set_version(struct engine_rig *rig, const char *name, uint32_t version);
static void send_request(struct engine_window *window, int kind, uint64_t number, uint64_t connection, const char *name, uint64_t version);
static struct wb_idb_answer *result_of(struct engine_window *window, uint64_t number);
static int expect_open(struct engine_window *window, uint64_t number, uint64_t to);
static int expect_upgrade(struct engine_window *window, uint64_t number, uint64_t from, uint64_t to);
static int expect_version_change(struct engine_window *window, uint64_t connection, uint64_t from, uint64_t to);
static int expect_failed(struct engine_window *window, uint64_t number, int failure);
static int expect_deleted(struct engine_window *window, uint64_t number, uint64_t from);
static int expect_databases(struct engine_window *window, uint64_t number, size_t count, const char *const *names, const uint64_t *versions);
static void round_trips(struct engine_window *window);
static void advance(struct engine_rig *rig, struct engine_window *window, uint64_t ms);
static void inspect_begin(struct engine_rig *rig, struct engine_window *window);
static void inspect_end(struct engine_rig *rig, struct engine_window *window);
static void check_released(struct engine_rig *rig, struct engine_window *window, const char *database);
static void test_open(void);
static void test_open_failures(void);
static void test_shape(void);
static void test_order(void);
static void test_unused_names(void);
static void test_newer(void);
static void test_databases(void);
static void test_leave(void);
static void test_memory(void);
static void test_close(void);
static void test_allocations(int with_delete);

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

	/* Each part says when it is through, so that a hang is told apart. */
	test_open();
	printf("open: done\n");
	test_open_failures();
	printf("open failures: done\n");
	test_shape();
	printf("shape: done\n");
	test_order();
	printf("order: done\n");
	test_unused_names();
	printf("unused names: done\n");
	test_newer();
	printf("newer records: done\n");
	test_databases();
	printf("databases: done\n");
	test_leave();
	printf("leave: done\n");
	test_memory();
	printf("memory: done\n");
	test_close();
	printf("close: done\n");
	test_allocations(0);
	test_allocations(1);
	printf("allocations: done\n");

	/* The last line says it all. */
	if (check_failures != 0) {
		printf("FAIL: %lu checks\n", check_failures);
		return 1;
	}

	/* Succeeded. */
	printf("PASS\n");
	return 0;
}

/*
 * Fails on demand, else allocates.
 */
void *
__wrap_malloc(
	size_t size)
{
	void *pointer;

	/* The one that is to fail. */
	if (alloc_fails() != 0)
		return NULL;
	pointer = __real_malloc(size);
	return pointer;
}

/*
 * Fails on demand, else allocates zeros.
 */
void *
__wrap_calloc(
	size_t count,
	size_t size)
{
	void *pointer;

	/* The one that is to fail. */
	if (alloc_fails() != 0)
		return NULL;
	pointer = __real_calloc(count, size);
	return pointer;
}

/*
 * Fails on demand, else resizes.
 */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *resized;

	/* The one that is to fail. */
	if (alloc_fails() != 0)
		return NULL;
	resized = __real_realloc(pointer, size);
	return resized;
}

/* Counts a failed check. */
static void
check_failed(
	int line,
	const char *condition)
{
	check_failures++;
	if (check_failures <= 30UL)
		printf("FAIL: line %d: %s\n", line, condition);
}

/* Tells whether this allocation is the one to fail; only those of an engine's thread count. */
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

/* Tells whether units are an ASCII string. */
static int
units_are(
	const struct wb_units *units,
	const char *text)
{
	size_t length;
	size_t i;

	length = strlen(text);
	if (units->length != length)
		return 0;
	for (i = 0; i < length; i++) {
		if (units->data[i] != (unsigned char)text[i])
			return 0;
	}
	return 1;
}

/* Keeps how a change of version went. */
static void
upgrade_done(
	void *context,
	enum wb_idb_result result)
{
	enum wb_idb_result *done;

	done = context;
	*done = result;
}

/* Runs a store until the commit is answered and nothing near is left. */
static void
settle(
	struct wb_storage_queue *queue,
	struct wb_idb_store *store,
	const enum wb_idb_result *done)
{
	uint32_t wait;
	unsigned round;

	for (round = 0; round < 1000000U; round++) {
		if (queue != NULL)
			wb_storage_queue_flush(queue);
		wb_idb_store_run(store);
		if (queue != NULL)
			wb_storage_queue_flush(queue);
		wait = wb_idb_store_wait_ms(store);
		if (*done != WB_IDB_STOPPED && wait > 50U)
			return;
	}
	CHECK(0);
}

/* Puts a record with a number key and a string value of so many units. */
static void
put_string(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t key,
	size_t length)
{
	struct wb_idb_key_writer key_writer;
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	struct wb_idb_put put;
	struct wb_buffer value;
	uint16_t *units;
	size_t i;

	wb_idb_key_writer_begin(&key_writer);
	CHECK(wb_idb_key_writer_number(&key_writer, (double)key) == 0);
	CHECK(wb_idb_key_writer_end(&key_writer) == 0);
	units = malloc((length + 1U) * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	wb_buffer_init(&value);
	CHECK(wb_idb_value_begin(&writer, &value) == 0);
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	memset(&put, 0, sizeof(put));
	put.store = store;
	put.key = key_writer.key.data;
	put.key_length = key_writer.key.length;
	put.value = value.data;
	put.length = value.length;
	CHECK(wb_idb_transaction_put(transaction, &put) == WB_IDB_OK);
	wb_buffer_release(&value);
	wb_idb_key_writer_release(&key_writer);
	free(units);
}

/* Adds an index of one path, or of two as a list. */
static void
add_index(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const char *name,
	const char *first,
	const char *second,
	int unique,
	int multi_entry)
{
	struct wb_idb_index_shape shape;
	struct wb_units string;
	struct wb_buffer after;
	uint32_t index;
	int finished;

	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, name);
	shape.unique = unique;
	shape.multi_entry = multi_entry;
	shape.path.kind = second == NULL ? WB_IDB_PATH_ONE : WB_IDB_PATH_SEQUENCE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	units_of(&string, first);
	CHECK(wb_vector_push(&shape.path.strings, &string) == 0);
	if (second != NULL) {
		units_of(&string, second);
		CHECK(wb_vector_push(&shape.path.strings, &string) == 0);
	}
	CHECK(wb_idb_upgrade_index_new(transaction, store, &shape, &index) == WB_IDB_OK);
	wb_buffer_init(&after);
	finished = 0;
	while (finished == 0)
		CHECK(wb_idb_upgrade_index_step(transaction, store, index, &after, &finished) == WB_IDB_OK);
	wb_buffer_release(&after);
	wb_units_release(&shape.name);
	wb_units_release(wb_vector_at(&shape.path.strings, 0));
	if (second != NULL)
		wb_units_release(wb_vector_at(&shape.path.strings, 1));
	wb_vector_release(&shape.path.strings);
}

/*
 * Adds store "s" (key path "id", its own keys) with indexes "by" (["a","b"],
 * unique) and "tags" ("tags", multiEntry), and store "t" (no key path) with
 * two short records and a long one.
 */
static void
add_stores(
	struct wb_idb_transaction *transaction)
{
	struct wb_idb_store_shape shape;
	struct wb_units string;
	uint32_t store;

	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, "s");
	shape.auto_increment = 1;
	shape.path.kind = WB_IDB_PATH_ONE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	units_of(&string, "id");
	CHECK(wb_vector_push(&shape.path.strings, &string) == 0);
	CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store) == WB_IDB_OK);
	wb_units_release(&shape.name);
	wb_units_release(wb_vector_at(&shape.path.strings, 0));
	wb_vector_release(&shape.path.strings);
	add_index(transaction, store, "by", "a", "b", 1, 0);
	add_index(transaction, store, "tags", "tags", NULL, 0, 1);

	memset(&shape, 0, sizeof(shape));
	units_of(&shape.name, "t");
	shape.path.kind = WB_IDB_PATH_NONE;
	wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
	CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store) == WB_IDB_OK);
	wb_units_release(&shape.name);
	put_string(transaction, store, 1, 8);
	put_string(transaction, store, 2, LONG_UNITS);
	put_string(transaction, store, 3, 8);
}

/* Makes a database of a storage key at a version; with rich, the stores of add_stores. */
static void
make_database(
	struct wb_storage_queue *queue,
	struct wb_idb_store *store,
	const char *key,
	const char *name,
	uint64_t version,
	int rich)
{
	const struct wb_idb_manifest_store *held;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_site *site;
	struct wb_units units;
	enum wb_idb_result done;

	units_of(&units, name);
	CHECK(wb_idb_site_open(store, (const unsigned char *)key, strlen(key), &site) == WB_IDB_OK);
	database = NULL;
	CHECK(wb_idb_site_new(site, &units, &database) == WB_IDB_OK);
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(database, version, &transaction) == WB_IDB_OK);
	if (rich != 0)
		add_stores(transaction);
	done = WB_IDB_STOPPED;
	wb_idb_upgrade_commit(transaction, upgrade_done, &done);
	if (queue != NULL)
		settle(queue, store, &done);
	CHECK(done == WB_IDB_OK);
	CHECK(wb_idb_site_created(site, database, done) == WB_IDB_OK);

	/* The shape test needs leaves and a value record that the answer is to leave out. */
	if (rich != 0 && queue != NULL) {
		held = wb_vector_at(&database->manifest.stores, 1);
		CHECK(held->data.leaves.count > 0);
		CHECK(held->values.count > 0);
	}
	wb_idb_site_leave(site, database);
	wb_units_release(&units);
}

/* Makes a database on the disk of the bench, before the engine's thread starts. */
static void
disk_database(
	struct engine_rig *rig,
	const char *name,
	uint64_t version,
	int rich)
{
	struct wb_idb_store *store;
	enum wb_idb_result done;

	CHECK(wb_idb_store_open(rig->queue, NULL, &store) == WB_IDB_OK);
	make_database(rig->queue, store, KEY, name, version, rich);
	done = WB_IDB_OK;
	settle(rig->queue, store, &done);
	wb_idb_store_close(store);
	wb_storage_queue_flush(rig->queue);
}

/* Looks at one record for a search of its name. */
static int
record_look(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct record_search *search;
	struct wb_idb_manifest manifest;
	int compared;
	int error;

	(void)space;
	search = context;
	compared = strncmp(key, search->prefix, strlen(search->prefix));
	if (compared != 0 || search->found != 0)
		return 0;
	if (search->database != NULL) {
		wb_idb_manifest_init(&manifest);
		error = wb_idb_manifest_read(bytes, length, &manifest);
		compared = 0;
		if (error == 0)
			compared = units_are(&manifest.name, search->database);
		wb_idb_manifest_release(&manifest);
		if (compared == 0)
			return 0;
	}
	snprintf(search->name, sizeof(search->name), "%s", key);
	search->found = 1;
	return 0;
}

/* Finds the name of a record: of a prefix, and for a manifest of a database. */
static void
record_name(
	struct engine_rig *rig,
	const char *prefix,
	const char *database,
	char *out)
{
	struct record_search search;

	memset(&search, 0, sizeof(search));
	search.prefix = prefix;
	search.database = database;
	wb_storage_queue_flush(rig->queue);
	CHECK(wb_crash_store_foreach(rig->store, BROWSER_STORAGE_INDEXED, record_look, &search) == 0);
	CHECK(search.found == 1);
	snprintf(out, NAME_BYTES, "%s", search.name);
}

/* Changes the version of a record and its checksum, as a newer browser would have written it. */
static void
set_version(
	struct engine_rig *rig,
	const char *name,
	uint32_t version)
{
	unsigned char *bytes;
	size_t length;
	uint64_t checksum;
	int found;
	unsigned i;

	found = 0;
	bytes = NULL;
	length = 0;
	CHECK(wb_crash_store_get(rig->store, BROWSER_STORAGE_INDEXED, name, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	if (found == 0)
		return;

	/* The version is at 12; the checksum at 24 is of the record with it zero. */
	for (i = 0; i < 4U; i++)
		bytes[12 + i] = (unsigned char)(version >> (8U * i));
	memset(bytes + 24, 0, 8);
	checksum = wb_storage_hash(bytes, length);
	for (i = 0; i < 8U; i++)
		bytes[24 + i] = (unsigned char)(checksum >> (8U * i));
	CHECK(wb_crash_store_put(rig->store, BROWSER_STORAGE_INDEXED, name, bytes, length) == 0);
	free(bytes);
}

/* Sends a request about a database; the name may be NULL. */
static void
send_request(
	struct engine_window *window,
	int kind,
	uint64_t number,
	uint64_t connection,
	const char *name,
	uint64_t version)
{
	struct wb_idb_request *request;
	int error;

	request = wb_idb_request_new(kind);
	CHECK(request != NULL);
	if (request == NULL)
		return;
	request->number = number;
	request->connection = connection;
	request->transaction = number;
	request->version = version;
	if (name != NULL)
		units_of(&request->name, name);
	error = wb_idb_client_send(window->client, request);
	CHECK(error == 0);
	if (error != 0)
		wb_idb_request_free(request);
}

/* Gives the next answer, which is to be the result of a number; NULL (counted) when it is not. */
static struct wb_idb_answer *
result_of(
	struct engine_window *window,
	uint64_t number)
{
	struct wb_idb_answer *answer;

	answer = engine_window_next(window);
	CHECK(answer != NULL);
	if (answer == NULL)
		return NULL;
	CHECK(answer->kind == WB_IDB_ANSWER_RESULT);
	CHECK(answer->number == number);
	return answer;
}

/* Tells whether the next answer is a successful open at a version. */
static int
expect_open(
	struct engine_window *window,
	uint64_t number,
	uint64_t to)
{
	struct wb_idb_answer *answer;
	int good;

	answer = result_of(window, number);
	if (answer == NULL)
		return 0;
	good = answer->number == number && answer->failure == WB_IDB_FAILURE_NONE &&
	    answer->to == to && answer->shape != NULL;
	wb_idb_answer_free(answer);
	return good;
}

/* Tells whether the next answer is the UPGRADE of an open, from a version to another. */
static int
expect_upgrade(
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
	good = answer->kind == WB_IDB_ANSWER_UPGRADE && answer->number == number &&
	    answer->from == from && answer->to == to && answer->shape != NULL;
	wb_idb_answer_free(answer);
	return good;
}

/* Tells whether the next answer asks a connection to close. */
static int
expect_version_change(
	struct engine_window *window,
	uint64_t connection,
	uint64_t from,
	uint64_t to)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_VERSION_CHANGE && answer->connection == connection &&
	    answer->from == from && answer->to == to && answer->serial != 0;
	wb_idb_answer_free(answer);
	return good;
}

/* Tells whether the next answer is a failed result. */
static int
expect_failed(
	struct engine_window *window,
	uint64_t number,
	int failure)
{
	return engine_window_expect(window, WB_IDB_ANSWER_RESULT, number, failure);
}

/* Tells whether the next answer is a successful delete from a version. */
static int
expect_deleted(
	struct engine_window *window,
	uint64_t number,
	uint64_t from)
{
	struct wb_idb_answer *answer;
	int good;

	answer = result_of(window, number);
	if (answer == NULL)
		return 0;
	good = answer->number == number && answer->failure == WB_IDB_FAILURE_NONE && answer->from == from;
	wb_idb_answer_free(answer);
	return good;
}

/* Tells whether the next answer lists these databases, in this order. */
static int
expect_databases(
	struct engine_window *window,
	uint64_t number,
	size_t count,
	const char *const *names,
	const uint64_t *versions)
{
	const struct wb_idb_database_info *info;
	struct wb_idb_answer *answer;
	int good;
	size_t i;

	answer = result_of(window, number);
	if (answer == NULL)
		return 0;
	good = answer->number == number && answer->failure == WB_IDB_FAILURE_NONE &&
	    answer->databases.count == count;
	for (i = 0; good != 0 && i < count; i++) {
		info = wb_vector_at(&answer->databases, i);
		good = units_are(&info->name, names[i]) && info->version == versions[i];
	}
	wb_idb_answer_free(answer);
	return good;
}

/* Two round trips: what was sent before is handled, and a round of the stores and the doors has ended. */
static void
round_trips(
	struct engine_window *window)
{
	CHECK(engine_window_barrier(window, BARRIER));
	CHECK(engine_window_barrier(window, BARRIER + 1U));
}

/* Moves the clock and lets the engine see it. */
static void
advance(
	struct engine_rig *rig,
	struct engine_window *window,
	uint64_t ms)
{
	engine_rig_advance(rig, ms);
	round_trips(window);
}

/*
 * Holds the engine's thread, so that its lists may be read: a request is sent
 * to wake it, and it stops at its next read of the clock.
 */
static void
inspect_begin(
	struct engine_rig *rig,
	struct engine_window *window)
{
	engine_rig_gate(rig, 1);
	CHECK(engine_window_send(window, WB_IDB_REQUEST_ESTIMATE, GATE_NUMBER) == 0);
	CHECK(engine_rig_wait_held(rig));
}

/* Lets the engine's thread go on. */
static void
inspect_end(
	struct engine_rig *rig,
	struct engine_window *window)
{
	engine_rig_gate(rig, 0);
	CHECK(expect_failed(window, GATE_NUMBER, WB_IDB_FAILURE_UNKNOWN));
}

/*
 * With the manifest unreadable, an open of a database still in memory would
 * succeed: it fails, so no use of it was left behind.  Then it reads again.
 */
static void
check_released(
	struct engine_rig *rig,
	struct engine_window *window,
	const char *database)
{
	char manifest[NAME_BYTES];

	record_name(rig, "b-", database, manifest);
	round_trips(window);
	CHECK(wb_crash_store_read_fault(rig->store, manifest, EIO, 0) == 0);
	send_request(window, WB_IDB_REQUEST_OPEN, 800, 800, database, 0);
	CHECK(expect_failed(window, 800, WB_IDB_FAILURE_UNKNOWN));
	wb_crash_store_read_faults_clear(rig->store);
	advance(rig, window, 2001);
}

/*
 * Five opens of one name from two windows are answered in the order sent, each
 * gets a connection, and the database is in memory once.
 */
static void
test_open(void)
{
	static const unsigned numbers[5] = { 1, 2, 3, 4, 5 };
	struct idb_connection *connection;
	struct engine_window first;
	struct engine_window second;
	struct engine_window *window;
	struct engine_rig rig;
	struct wb_idb_database *database;
	size_t count;
	size_t i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 3, 0);
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &second, KEY, 0) == 0);

	/* Sent in one batch while the thread is held: 1 and 3 and 5 from the first window. */
	inspect_begin(&rig, &first);
	for (i = 0; i < 5; i++) {
		window = numbers[i] % 2U != 0 ? &first : &second;
		send_request(window, WB_IDB_REQUEST_OPEN, numbers[i], numbers[i], "x", 0);
	}
	inspect_end(&rig, &first);
	CHECK(expect_open(&first, 1, 3));
	CHECK(expect_open(&first, 3, 3));
	CHECK(expect_open(&first, 5, 3));
	CHECK(expect_open(&second, 2, 3));
	CHECK(expect_open(&second, 4, 3));

	/* The door made the connections in the order sent, and one database holds them all. */
	inspect_begin(&rig, &first);
	CHECK(rig.engine->doors != NULL);
	count = 0;
	database = NULL;
	for (connection = rig.engine->doors->connections; connection != NULL; connection = connection->next) {
		CHECK(connection->number == numbers[4U - count]);
		if (database == NULL)
			database = connection->database;
		CHECK(connection->database == database);
		count++;
	}
	CHECK(count == 5);
	inspect_end(&rig, &first);

	/* A close of a number that is not there is dropped, as is a told. */
	send_request(&first, WB_IDB_REQUEST_CLOSE, 6, 77, NULL, 0);
	send_request(&first, WB_IDB_REQUEST_TOLD, 7, 1, NULL, 0);
	CHECK(engine_window_barrier(&first, 8));

	/* A transaction of no store ends as unknown; one of a closed connection ends aborted. */
	send_request(&first, WB_IDB_REQUEST_BEGIN, 9, 1, NULL, 0);
	CHECK(engine_window_expect(&first, WB_IDB_ANSWER_ENDED, 9, WB_IDB_FAILURE_UNKNOWN));
	send_request(&first, WB_IDB_REQUEST_CLOSE, 10, 1, NULL, 0);
	send_request(&first, WB_IDB_REQUEST_BEGIN, 11, 1, NULL, 0);
	CHECK(engine_window_expect(&first, WB_IDB_ANSWER_ENDED, 11, WB_IDB_FAILURE_ABORTED));

	/* All closed: the database leaves memory. */
	send_request(&first, WB_IDB_REQUEST_CLOSE, 12, 3, NULL, 0);
	send_request(&first, WB_IDB_REQUEST_CLOSE, 13, 5, NULL, 0);
	send_request(&second, WB_IDB_REQUEST_CLOSE, 14, 2, NULL, 0);
	send_request(&second, WB_IDB_REQUEST_CLOSE, 15, 4, NULL, 0);
	round_trips(&second);
	check_released(&rig, &first, "x");
	inspect_begin(&rig, &first);
	CHECK(rig.engine->doors == NULL);
	inspect_end(&rig, &first);

	engine_window_leave(&first);
	engine_window_leave(&second);
	engine_rig_close(&rig);
	engine_window_destroy(&first);
	engine_window_destroy(&second);
}

/*
 * The failures of an open: a key of another form, an unreadable catalogue or
 * manifest and a lower version.
 */
static void
test_open_failures(void)
{
	struct engine_window window;
	struct engine_window plain;
	struct engine_rig rig;
	char record[NAME_BYTES];

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 3, 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &plain, "plain", 0) == 0);

	/* The catalogue cannot be read: the site is not opened. */
	record_name(&rig, "c-", NULL, record);
	CHECK(wb_crash_store_read_fault(rig.store, record, EIO, 0) == 0);
	send_request(&window, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
	CHECK(expect_failed(&window, 1, WB_IDB_FAILURE_UNKNOWN));
	wb_crash_store_read_faults_clear(rig.store);
	advance(&rig, &window, 2001);

	/* A key that is not of a stored form has no site on the disk. */
	send_request(&plain, WB_IDB_REQUEST_OPEN, 2, 2, "x", 0);
	CHECK(expect_failed(&plain, 2, WB_IDB_FAILURE_UNKNOWN));

	/* The manifest cannot be read. */
	record_name(&rig, "b-", "x", record);
	CHECK(wb_crash_store_read_fault(rig.store, record, EIO, 0) == 0);
	send_request(&window, WB_IDB_REQUEST_OPEN, 3, 3, "x", 0);
	CHECK(expect_failed(&window, 3, WB_IDB_FAILURE_UNKNOWN));
	wb_crash_store_read_faults_clear(rig.store);
	advance(&rig, &window, 2001);

	/* A lower version is refused; a higher one and an unknown name are changes of version, tested on their own. */
	send_request(&window, WB_IDB_REQUEST_OPEN, 4, 4, "x", 2);
	CHECK(expect_failed(&window, 4, WB_IDB_FAILURE_VERSION));

	/* None of them left a use of the database. */
	check_released(&rig, &window, "x");

	/* The version asked, and none asked. */
	send_request(&window, WB_IDB_REQUEST_OPEN, 7, 7, "x", 3);
	CHECK(expect_open(&window, 7, 3));
	send_request(&window, WB_IDB_REQUEST_OPEN, 8, 8, "x", 0);
	CHECK(expect_open(&window, 8, 3));

	engine_window_leave(&window);
	engine_window_leave(&plain);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
	engine_window_destroy(&plain);
}

/* The shape an open tells: stores, indexes, key paths and next numbers as made, and no leaf or value. */
static void
test_shape(void)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_units *strings;
	struct wb_idb_manifest *shape;
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	size_t i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 7, 1);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_request(&window, WB_IDB_REQUEST_OPEN, 1, 1, "x", 7);
	answer = result_of(&window, 1);
	CHECK(answer != NULL && answer->failure == WB_IDB_FAILURE_NONE && answer->shape != NULL);
	if (answer != NULL && answer->shape != NULL) {
		shape = answer->shape;
		CHECK(answer->to == 7 && answer->connection == 1 && answer->bytes > 0);
		CHECK(units_are(&shape->name, "x"));
		CHECK(shape->next_store == 3 && shape->next_index == 3);
		CHECK(shape->stores.count == 2);
		store = wb_idb_manifest_find_store(shape, 1);
		CHECK(store != NULL && units_are(&store->name, "s") && store->auto_increment == 1);
		CHECK(store->path.kind == WB_IDB_PATH_ONE && store->path.strings.count == 1);
		CHECK(units_are(wb_vector_at(&store->path.strings, 0), "id"));
		CHECK(store->indexes.count == 2);
		index = wb_idb_manifest_find_index(store, 1);
		CHECK(index != NULL && units_are(&index->name, "by") && index->unique == 1 && index->multi_entry == 0);
		CHECK(index->path.kind == WB_IDB_PATH_SEQUENCE && index->path.strings.count == 2);
		strings = wb_vector_at(&index->path.strings, 0);
		CHECK(units_are(strings, "a"));
		strings = wb_vector_at(&index->path.strings, 1);
		CHECK(units_are(strings, "b"));
		index = wb_idb_manifest_find_index(store, 2);
		CHECK(index != NULL && units_are(&index->name, "tags") && index->unique == 0 && index->multi_entry == 1);
		store = wb_idb_manifest_find_store(shape, 2);
		CHECK(store != NULL && units_are(&store->name, "t") && store->auto_increment == 0);
		CHECK(store->path.kind == WB_IDB_PATH_NONE && store->indexes.count == 0);
		for (i = 0; i < shape->stores.count; i++) {
			store = wb_vector_at(&shape->stores, i);
			CHECK(store->data.leaves.count == 0 && store->back.leaves.count == 0);
			CHECK(store->values.count == 0);
		}
	}
	wb_idb_answer_free(answer);
	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * The opens and deletes of one name are carried out in the order sent: two
 * deletes and an open, and an open before a delete.
 */
static void
test_order(void)
{
	struct engine_window window;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 3, 0);
	disk_database(&rig, "y", 3, 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);

	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 1, 0, "x", 0);
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 2, 0, "x", 0);
	send_request(&window, WB_IDB_REQUEST_OPEN, 3, 3, "x", 0);
	CHECK(expect_deleted(&window, 1, 3));
	CHECK(expect_deleted(&window, 2, 0));

	/* The open comes after them: the database is new, and it is aborted. */
	CHECK(expect_upgrade(&window, 3, 0, 1));
	send_request(&window, WB_IDB_REQUEST_ABORT, 3, 3, NULL, 0);
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_ENDED, 3, WB_IDB_FAILURE_ABORTED));
	CHECK(expect_failed(&window, 3, WB_IDB_FAILURE_ABORTED));

	/* The open comes first, so the delete asks its connection to close. */
	inspect_begin(&rig, &window);
	send_request(&window, WB_IDB_REQUEST_OPEN, 4, 4, "y", 0);
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 5, 0, "y", 0);
	inspect_end(&rig, &window);
	CHECK(expect_open(&window, 4, 3));
	CHECK(expect_version_change(&window, 4, 3, 0));

	/* Closed, it is deleted, and the next delete finds nothing. */
	send_request(&window, WB_IDB_REQUEST_CLOSE, 6, 4, NULL, 0);
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 7, 0, "y", 0);
	CHECK(expect_deleted(&window, 5, 3));
	CHECK(expect_deleted(&window, 7, 0));

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/* A delete of a name of a stored key that was never used succeeds from version 0. */
static void
test_unused_names(void)
{
	struct engine_window window;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 1, 0, "never", 0);
	CHECK(expect_deleted(&window, 1, 0));
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 2, 0, "", 0);
	CHECK(expect_deleted(&window, 2, 0));
	send_request(&window, WB_IDB_REQUEST_DATABASES, 3, 0, NULL, 0);
	CHECK(expect_databases(&window, 3, 0, NULL, NULL));
	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/* A database whose manifest and log a newer browser wrote: open is unknown, delete succeeds. */
static void
test_newer(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_database *database;
	struct wb_idb_site *site;
	struct wb_idb_store *store;
	struct wb_units units;
	struct engine_window window;
	struct engine_rig rig;
	enum wb_idb_result done;
	char manifest[NAME_BYTES];
	char log[NAME_BYTES];
	int present;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 1, 1);

	/* A commit after the change of version leaves a log record. */
	CHECK(wb_idb_store_open(rig.queue, NULL, &store) == WB_IDB_OK);
	CHECK(wb_idb_site_open(store, (const unsigned char *)KEY, strlen(KEY), &site) == WB_IDB_OK);
	units_of(&units, "x");
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK && present == 1);
	transaction = NULL;
	CHECK(wb_idb_transaction_open(database, 1, &transaction) == WB_IDB_OK);
	put_string(transaction, 2, 9, 8);
	done = WB_IDB_STOPPED;
	wb_idb_transaction_commit(transaction, upgrade_done, &done);
	settle(rig.queue, store, &done);
	CHECK(done == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	wb_units_release(&units);
	wb_idb_store_close(store);
	wb_storage_queue_flush(rig.queue);

	record_name(&rig, "b-", "x", manifest);
	record_name(&rig, "a-", NULL, log);
	set_version(&rig, manifest, 2);
	set_version(&rig, log, 2);

	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_request(&window, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
	CHECK(expect_failed(&window, 1, WB_IDB_FAILURE_UNKNOWN));
	send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 2, 0, "x", 0);
	CHECK(expect_deleted(&window, 2, 0));
	send_request(&window, WB_IDB_REQUEST_DATABASES, 3, 0, NULL, 0);
	CHECK(expect_databases(&window, 3, 0, NULL, NULL));

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * Three databases, one open and one unreadable: two are listed; after 42
 * seconds the unreadable one is set aside for good.  Without the wait it comes
 * back once it reads.
 */
static void
test_databases(void)
{
	static const char *const three[3] = { "a", "b", "c" };
	static const uint64_t three_versions[3] = { 1, 2, 3 };
	static const char *const two[2] = { "a", "c" };
	static const uint64_t two_versions[2] = { 1, 3 };
	struct engine_window window;
	struct engine_rig rig;
	char manifest[NAME_BYTES];
	int gave_up;

	for (gave_up = 0; gave_up < 2; gave_up++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		disk_database(&rig, "a", 1, 0);
		disk_database(&rig, "b", 2, 0);
		disk_database(&rig, "c", 3, 0);
		CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
		send_request(&window, WB_IDB_REQUEST_OPEN, 1, 1, "a", 0);
		CHECK(expect_open(&window, 1, 1));

		/* A listing does not wait at a door: it takes a round a database, so a later request passes it. */
		inspect_begin(&rig, &window);
		send_request(&window, WB_IDB_REQUEST_DATABASES, 2, 0, NULL, 0);
		send_request(&window, WB_IDB_REQUEST_ESTIMATE, 3, 0, NULL, 0);
		engine_rig_gate(&rig, 0);
		CHECK(expect_failed(&window, GATE_NUMBER, WB_IDB_FAILURE_UNKNOWN));
		CHECK(expect_failed(&window, 3, WB_IDB_FAILURE_UNKNOWN));
		CHECK(expect_databases(&window, 2, 3, three, three_versions));

		record_name(&rig, "b-", "b", manifest);
		CHECK(wb_crash_store_read_fault(rig.store, manifest, EIO, 0) == 0);
		send_request(&window, WB_IDB_REQUEST_DATABASES, 4, 0, NULL, 0);
		CHECK(expect_databases(&window, 4, 2, two, two_versions));

		if (gave_up != 0) {
			advance(&rig, &window, 2001);
			advance(&rig, &window, 10001);
			advance(&rig, &window, 30001);
			send_request(&window, WB_IDB_REQUEST_DATABASES, 5, 0, NULL, 0);
			CHECK(expect_databases(&window, 5, 2, two, two_versions));
		}

		wb_crash_store_read_faults_clear(rig.store);
		advance(&rig, &window, 2001);
		send_request(&window, WB_IDB_REQUEST_DATABASES, 6, 0, NULL, 0);
		if (gave_up != 0) {
			CHECK(expect_databases(&window, 6, 2, two, two_versions));
		} else {
			CHECK(expect_databases(&window, 6, 3, three, three_versions));
		}

		engine_window_leave(&window);
		engine_rig_close(&rig);
		engine_window_destroy(&window);
	}
}

/*
 * A window leaves while its open waits, or before it takes the answer: the
 * next one's open goes on, and the database does not stay in memory.
 */
static void
test_leave(void)
{
	struct engine_window leaving;
	struct engine_window staying;
	struct engine_window probe;
	struct engine_rig rig;
	unsigned long rings;
	int answered;

	for (answered = 0; answered < 2; answered++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		disk_database(&rig, "x", 3, 0);
		CHECK(engine_window_open(&rig, &leaving, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &staying, KEY, 0) == 0);
		CHECK(engine_window_open(&rig, &probe, KEY, 0) == 0);
		if (answered == 0) {
			/* The open and the leave are read in one batch. */
			inspect_begin(&rig, &probe);
			send_request(&leaving, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
			send_request(&leaving, WB_IDB_REQUEST_DATABASES, 2, 0, NULL, 0);
			engine_window_leave(&leaving);
			send_request(&staying, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
			inspect_end(&rig, &probe);
		} else {
			send_request(&leaving, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
			rings = 1;
			CHECK(engine_window_wait_rings(&leaving, rings));
			engine_window_leave(&leaving);
			send_request(&staying, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
		}
		CHECK(expect_open(&staying, 1, 3));

		/* Only the staying window has a connection; after it closes the database goes. */
		round_trips(&probe);
		inspect_begin(&rig, &probe);
		CHECK(rig.engine->doors != NULL && rig.engine->doors->connections != NULL);
		CHECK(rig.engine->doors->connections->client == staying.client);
		CHECK(rig.engine->doors->connections->next == NULL);
		CHECK(rig.engine->listings_head == NULL);
		inspect_end(&rig, &probe);
		send_request(&staying, WB_IDB_REQUEST_CLOSE, 2, 1, NULL, 0);
		round_trips(&staying);
		check_released(&rig, &probe, "x");

		CHECK(leaving.late == 0);
		engine_window_leave(&staying);
		engine_window_leave(&probe);
		engine_rig_close(&rig);
		engine_window_destroy(&leaving);
		engine_window_destroy(&staying);
		engine_window_destroy(&probe);
	}
}

/*
 * A memory client's databases of the same key and name are apart from the
 * disk's, and nothing of them is written.
 */
static void
test_memory(void)
{
	static const char *const names[1] = { "x" };
	static const uint64_t five[1] = { 5 };
	static const uint64_t three[1] = { 3 };
	struct engine_window disk;
	struct engine_window memory;
	struct engine_rig rig;
	size_t attempts;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 3, 0);
	CHECK(wb_idb_store_open(NULL, NULL, &rig.engine->memory) == WB_IDB_OK);
	make_database(NULL, rig.engine->memory, KEY, "x", 5, 1);
	CHECK(engine_window_open(&rig, &disk, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &memory, KEY, 1) == 0);

	wb_storage_queue_flush(rig.queue);
	attempts = wb_crash_store_attempts(rig.store);
	send_request(&memory, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
	CHECK(expect_open(&memory, 1, 5));
	send_request(&memory, WB_IDB_REQUEST_DATABASES, 2, 0, NULL, 0);
	CHECK(expect_databases(&memory, 2, 1, names, five));
	send_request(&memory, WB_IDB_REQUEST_CLOSE, 3, 1, NULL, 0);
	send_request(&memory, WB_IDB_REQUEST_DELETE_DATABASE, 4, 0, "x", 0);
	CHECK(expect_deleted(&memory, 4, 5));
	send_request(&memory, WB_IDB_REQUEST_DATABASES, 5, 0, NULL, 0);
	CHECK(expect_databases(&memory, 5, 0, NULL, NULL));
	round_trips(&memory);
	wb_storage_queue_flush(rig.queue);
	CHECK(wb_crash_store_attempts(rig.store) == attempts);

	/* The disk's database is untouched. */
	send_request(&disk, WB_IDB_REQUEST_DATABASES, 6, 0, NULL, 0);
	CHECK(expect_databases(&disk, 6, 1, names, three));
	send_request(&disk, WB_IDB_REQUEST_OPEN, 7, 7, "x", 0);
	CHECK(expect_open(&disk, 7, 3));

	engine_window_leave(&disk);
	engine_window_leave(&memory);
	engine_rig_close(&rig);
	engine_window_destroy(&disk);
	engine_window_destroy(&memory);
}

/* The engine closes with connections open, opens waiting and a listing running; nothing leaks. */
static void
test_close(void)
{
	struct engine_window first;
	struct engine_window second;
	struct engine_rig rig;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	disk_database(&rig, "x", 3, 0);
	disk_database(&rig, "y", 3, 0);
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &second, KEY, 1) == 0);
	send_request(&first, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
	CHECK(expect_open(&first, 1, 3));
	for (i = 0; i < 20U; i++) {
		send_request(&first, WB_IDB_REQUEST_OPEN, 10U + i, 10U + i, i % 2U != 0 ? "x" : "y", 0);
		send_request(&first, WB_IDB_REQUEST_DATABASES, 40U + i, 0, NULL, 0);
		send_request(&second, WB_IDB_REQUEST_OPEN, 10U + i, 10U + i, "x", 0);
	}
	engine_rig_close(&rig);
	engine_window_destroy(&first);
	engine_window_destroy(&second);
}

/*
 * Every allocation of the engine's thread fails once while an open, a close
 * and a listing or a delete run: each request with an answer gets exactly one,
 * and no use of a database is left.
 */
static void
test_allocations(
	int with_delete)
{
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	uint64_t number;
	size_t fail_at;
	size_t count;
	int injected;

	for (fail_at = 1; fail_at < 10000U; fail_at++) {
		CHECK(engine_rig_open(&rig, 0, 0) == 0);
		disk_database(&rig, "x", 1, 0);
		CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);

		__atomic_store_n(&alloc_count, 0U, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_fail_at, fail_at, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_armed, 1, __ATOMIC_SEQ_CST);

		/* A connection is closed once the open that made it is answered. */
		send_request(&window, WB_IDB_REQUEST_OPEN, 1, 1, "x", 0);
		for (number = 1; number <= 2U; number++) {
			answer = engine_window_next(&window);
			CHECK(answer != NULL);
			if (answer != NULL) {
				CHECK(answer->kind == WB_IDB_ANSWER_RESULT);
				CHECK(answer->number == number);
				wb_idb_answer_free(answer);
			}
			if (number != 1U)
				break;
			send_request(&window, WB_IDB_REQUEST_CLOSE, 9, 1, NULL, 0);
			if (with_delete != 0) {
				send_request(&window, WB_IDB_REQUEST_DELETE_DATABASE, 2, 0, "x", 0);
			} else {
				send_request(&window, WB_IDB_REQUEST_DATABASES, 2, 0, NULL, 0);
			}
		}

		/* Nothing more is told of either. */
		round_trips(&window);
		count = __atomic_load_n(&alloc_count, __ATOMIC_SEQ_CST);
		injected = count >= fail_at;
		__atomic_store_n(&alloc_armed, 0, __ATOMIC_SEQ_CST);

		if (with_delete == 0)
			check_released(&rig, &window, "x");

		engine_window_leave(&window);
		engine_rig_close(&rig);
		engine_window_destroy(&window);

		/* Past the last allocation: done. */
		if (injected == 0)
			break;
	}
	printf("allocations (%s): %lu tried\n", with_delete != 0 ? "delete" : "databases", (unsigned long)(fail_at - 1U));
	CHECK(fail_at > 5U);
}
