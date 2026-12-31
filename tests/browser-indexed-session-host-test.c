/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-session.c: the order of the transactions, their
 * requests, commits and aborts, and what a client that leaves and a closing
 * engine do with them, through the engine's thread, over the crash store
 * behind the real queue.  The databases are made before the engine's thread
 * starts.
 *
 * The bench's clock stands still unless the test moves it, so that a round of
 * the engine goes on until nothing moves: after two barriers, everything that
 * what was sent before could do (but for the storage thread) has happened.
 *
 * Built with -Wl,--wrap of the allocators, so that an allocation of the
 * engine's thread can be made to fail on demand.
 *
 * Run by tests/browser-indexed-session-host-test.sh; prints PASS when all
 * pass.
 */

#include "tests/browser-indexed-engine-rig.h"

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-key.h"
#include "storage/indexed-read.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "storage/records.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Counts a failed check and says where. */
#define CHECK(condition) \
	do { \
		if (!(condition)) \
			check_failed(__LINE__, #condition); \
	} while (0)

/* The storage key of the tests. */
#define KEY		"http://session.test"

/* The stores of every database, and the numbers of the barriers and of the requests. */
#define STORES		8U
#define BARRIER		UINT64_C(900000)
#define REQUEST_BASE	UINT64_C(1000)

/* The units of a string long enough to be a value record of its own, and of one kept inside (a byte a unit). */
#define LONG_UNITS	40000U
#define WIDE_UNITS	30000U

/* The random test: the transactions, the windows, the databases, the keys of a store. */
#define RANDOM_TRANSACTIONS	5000U
#define RANDOM_WINDOWS		2U
#define RANDOM_DATABASES	2U
#define RANDOM_STORES		4U
#define RANDOM_KEYS		12U
#define RANDOM_OPEN		6U
#define RANDOM_OPS		4U
#define RANDOM_GENERATIONS	400U

/* The text of a value of the random test. */
#define RANDOM_TEXT		32U

/* One change of the random test. */
struct random_op {
	int kind;			/* 0: put, 1: delete, 2: clear */
	unsigned store;
	unsigned key;
	char text[RANDOM_TEXT];
};

/* One transaction of the random test, in the order of BEGIN. */
struct random_transaction {
	unsigned window;		/* the generation of the window that made it */
	unsigned database;
	unsigned stores;		/* a mask */
	int write;
	int committed;			/* COMMIT was sent */
	int aborted;			/* ABORT was sent, or its window left before a COMMIT */
	unsigned ends;			/* ENDED answers taken */
	int failure;
	unsigned count;
	struct random_op ops[RANDOM_OPS];
};

/* One window of the random test. */
struct random_window {
	struct engine_window window;
	unsigned generation;
	unsigned open[RANDOM_OPEN];	/* the transaction numbers still undecided; 0: none */
	uint64_t next_request;
};

/* The checks that failed (only the test's thread checks). */
static unsigned long check_failures;

/* The ids the stores of the databases got. */
static uint32_t store_ids[STORES];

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
static void upgrade_done(void *context, enum wb_idb_result result);
static void settle_store(struct wb_storage_queue *queue, struct wb_idb_store *store, const enum wb_idb_result *done);
static void make_database(struct engine_rig *rig, const char *name);
static void key_of(struct wb_buffer *out, double number);
static void string_of(struct wb_buffer *out, const uint16_t *units, size_t length);
static void text_value(struct wb_buffer *out, const char *text);
static void sized_value(struct wb_buffer *out, size_t length);
static struct wb_idb_request *request_of(int kind, uint64_t number, uint64_t transaction);
static void send(struct engine_window *window, struct wb_idb_request *request);
static void open_database(struct engine_window *window, uint64_t number, uint64_t connection, const char *name);
static void begin(struct engine_window *window, uint64_t transaction, uint64_t connection, int write, unsigned stores);
static void put_value(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned store, unsigned key, const struct wb_buffer *value, int add);
static void put_text(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned store, unsigned key, const char *text);
static void put_generated(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned store, const char *text);
static void get(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned store, unsigned key);
static void delete_key(struct engine_window *window, uint64_t number, uint64_t transaction, unsigned store, unsigned key);
static void decide(struct engine_window *window, int kind, uint64_t transaction);
static int expect_result(struct engine_window *window, uint64_t number, int failure);
static int expect_key(struct engine_window *window, uint64_t number, unsigned key);
static int expect_record(struct engine_window *window, uint64_t number, const struct wb_buffer *value);
static int expect_text(struct engine_window *window, uint64_t number, const char *text);
static int expect_ended(struct engine_window *window, uint64_t transaction, int failure);
static void quiet(struct engine_window *window);
static void start_rig(struct engine_rig *rig, struct engine_window *window, int real_clock);
static void stop_rig(struct engine_rig *rig, struct engine_window *window);
static int stored(struct wb_idb_store *store, const char *name, unsigned place, unsigned key, const struct wb_buffer *value);
static int stored_text(struct wb_idb_store *store, const char *name, unsigned place, unsigned key, const char *text);
static size_t log_writes(struct wb_crash_store *store);
static void test_order_table(void);
static void test_order_pages(void);
static void test_order_behind_waiting(void);
static void test_slow_values(void);
static void test_many_commits(void);
static void test_abort(void);
static void test_refused(void);
static void test_commit_failures(void);
static int commit_failure_round(int error, int placed, size_t offset, int *failed);
static void test_leave_commit(void);
static void test_close_commit(void);
static void test_close_full(void);
static void test_random(void);
static void random_run(struct random_window *windows, struct random_transaction *transactions);
static void random_open_window(struct engine_rig *rig, struct random_window *window, unsigned generation);
static void random_step(struct random_window *window, struct random_transaction *transactions, unsigned *begun, unsigned *seed);
static void random_drain(struct random_window *window, struct random_transaction *transactions, int wait);
static void random_note(struct random_window *window, struct random_transaction *transactions, struct wb_idb_answer *answer);
static void random_leave(struct random_window *window, struct random_transaction *transactions);
static void random_verify(struct engine_rig *rig, const struct random_transaction *transactions, unsigned begun);
static void test_allocations(void);
static struct wb_idb_answer *next_advancing(struct engine_rig *rig, struct engine_window *window);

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
	test_order_table();
	printf("order table: done\n");
	test_order_pages();
	printf("order of the page: done\n");
	test_order_behind_waiting();
	printf("order behind a waiting one: done\n");
	test_slow_values();
	printf("slow values: done\n");
	test_many_commits();
	printf("many commits: done\n");
	test_abort();
	printf("abort: done\n");
	test_refused();
	printf("refused: done\n");
	test_commit_failures();
	printf("commit failures: done\n");
	test_leave_commit();
	printf("leave: done\n");
	test_close_commit();
	printf("close: done\n");
	test_close_full();
	printf("close with full tables: done\n");
	test_random();
	printf("random: done\n");
	test_allocations();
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
settle_store(
	struct wb_storage_queue *queue,
	struct wb_idb_store *store,
	const enum wb_idb_result *done)
{
	uint32_t wait;
	unsigned round;

	for (round = 0; round < 1000000U; round++) {
		wb_storage_queue_flush(queue);
		wb_idb_store_run(store);
		wb_storage_queue_flush(queue);
		wait = wb_idb_store_wait_ms(store);
		if (*done != WB_IDB_STOPPED && wait > 50U)
			return;
	}
	CHECK(0);
}

/*
 * Makes a database at version 1 with the object stores s0 to s7, each with a
 * key generator and no key path, before the engine's thread starts.
 */
static void
make_database(
	struct engine_rig *rig,
	const char *name)
{
	struct wb_idb_store_shape shape;
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_store *store;
	struct wb_idb_site *site;
	struct wb_units units;
	enum wb_idb_result done;
	char store_name[8];
	unsigned i;

	CHECK(wb_idb_store_open(rig->queue, NULL, &store) == WB_IDB_OK);
	units_of(&units, name);
	CHECK(wb_idb_site_open(store, (const unsigned char *)KEY, strlen(KEY), &site) == WB_IDB_OK);
	database = NULL;
	CHECK(wb_idb_site_new(site, &units, &database) == WB_IDB_OK);
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(database, 1, &transaction) == WB_IDB_OK);

	/* The stores. */
	for (i = 0; i < STORES; i++) {
		memset(&shape, 0, sizeof(shape));
		snprintf(store_name, sizeof(store_name), "s%u", i);
		units_of(&shape.name, store_name);
		shape.auto_increment = 1;
		shape.path.kind = WB_IDB_PATH_NONE;
		wb_vector_init(&shape.path.strings, sizeof(struct wb_units));
		CHECK(wb_idb_upgrade_store_new(transaction, &shape, &store_ids[i]) == WB_IDB_OK);
		wb_units_release(&shape.name);
	}
	done = WB_IDB_STOPPED;
	wb_idb_upgrade_commit(transaction, upgrade_done, &done);
	settle_store(rig->queue, store, &done);
	CHECK(done == WB_IDB_OK);
	CHECK(wb_idb_site_created(site, database, done) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	done = WB_IDB_OK;
	settle_store(rig->queue, store, &done);
	wb_units_release(&units);
	wb_idb_store_close(store);
	wb_storage_queue_flush(rig->queue);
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

/* Fills out with the serialized value of a string. */
static void
string_of(
	struct wb_buffer *out,
	const uint16_t *units,
	size_t length)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;

	wb_buffer_init(out);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* The value of a short ASCII string. */
static void
text_value(
	struct wb_buffer *out,
	const char *text)
{
	uint16_t units[64];
	size_t length;
	size_t i;

	length = strlen(text);
	CHECK(length <= 64U);
	for (i = 0; i < length; i++)
		units[i] = (unsigned char)text[i];
	string_of(out, units, length);
}

/* The value of a string of so many units. */
static void
sized_value(
	struct wb_buffer *out,
	size_t length)
{
	uint16_t *units;
	size_t i;

	units = malloc((length + 1U) * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	string_of(out, units, length);
	free(units);
}

/* A request of a kind with a number in a transaction of connection 1. */
static struct wb_idb_request *
request_of(
	int kind,
	uint64_t number,
	uint64_t transaction)
{
	struct wb_idb_request *request;

	request = wb_idb_request_new(kind);
	CHECK(request != NULL);
	request->number = number;
	request->connection = 1;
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

/* Opens a database and waits for the connection. */
static void
open_database(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	const char *name)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_OPEN, number, 0);
	request->connection = connection;
	units_of(&request->name, name);
	send(window, request);
	CHECK(expect_result(window, number, WB_IDB_FAILURE_NONE));
}

/* Begins a transaction of the stores of a mask; its number is also that of its BEGIN. */
static void
begin(
	struct engine_window *window,
	uint64_t transaction,
	uint64_t connection,
	int write,
	unsigned stores)
{
	struct wb_idb_request *request;
	unsigned i;

	request = request_of(WB_IDB_REQUEST_BEGIN, transaction, transaction);
	request->connection = connection;
	request->write = write;
	for (i = 0; i < STORES; i++) {
		if ((stores & (1U << i)) != 0)
			CHECK(wb_vector_push(&request->scope, &store_ids[i]) == 0);
	}
	send(window, request);
}

/* Puts (or adds) a value at a number key. */
static void
put_value(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned store,
	unsigned key,
	const struct wb_buffer *value,
	int add)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_PUT, number, transaction);
	request->store = store_ids[store];
	request->add = add;
	key_of(&request->key, (double)key);
	CHECK(wb_buffer_append(&request->value, value->data, value->length) == 0);
	send(window, request);
}

/* Puts a short string at a number key. */
static void
put_text(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned store,
	unsigned key,
	const char *text)
{
	struct wb_buffer value;

	text_value(&value, text);
	put_value(window, number, transaction, store, key, &value, 0);
	wb_buffer_release(&value);
}

/* Puts a short string at a key the store's generator makes. */
static void
put_generated(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned store,
	const char *text)
{
	struct wb_idb_request *request;
	struct wb_buffer value;

	request = request_of(WB_IDB_REQUEST_PUT, number, transaction);
	request->store = store_ids[store];
	request->generate = 1;
	text_value(&value, text);
	CHECK(wb_buffer_append(&request->value, value.data, value.length) == 0);
	wb_buffer_release(&value);
	send(window, request);
}

/* Gets the record of a number key. */
static void
get(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned store,
	unsigned key)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_GET, number, transaction);
	request->store = store_ids[store];
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	send(window, request);
}

/* Deletes the record of a number key. */
static void
delete_key(
	struct engine_window *window,
	uint64_t number,
	uint64_t transaction,
	unsigned store,
	unsigned key)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_DELETE, number, transaction);
	request->store = store_ids[store];
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	send(window, request);
}

/* Sends the COMMIT or ABORT of a transaction. */
static void
decide(
	struct engine_window *window,
	int kind,
	uint64_t transaction)
{
	struct wb_idb_request *request;

	request = request_of(kind, 0, transaction);
	send(window, request);
}

/* Takes the next answer: the result of a request with this failure. */
static int
expect_result(
	struct engine_window *window,
	uint64_t number,
	int failure)
{
	int same;

	same = engine_window_expect(window, WB_IDB_ANSWER_RESULT, number, failure);
	return same;
}

/* Takes the next answer: the result of a put, with the number key it used. */
static int
expect_key(
	struct engine_window *window,
	uint64_t number,
	unsigned key)
{
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	struct wb_buffer bytes;
	int same;
	int compared;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	key_of(&bytes, (double)key);
	same = 0;
	if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number &&
	    answer->failure == WB_IDB_FAILURE_NONE && answer->records.count == 1U) {
		record = wb_vector_at(&answer->records, 0);
		if (record->key.length == bytes.length) {
			compared = memcmp(record->key.data, bytes.data, bytes.length);
			same = compared == 0;
		}
	}
	wb_buffer_release(&bytes);
	wb_idb_answer_free(answer);
	return same;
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
	int same;
	int compared;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	same = 0;
	if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number && answer->failure == WB_IDB_FAILURE_NONE) {
		if (value == NULL) {
			same = answer->records.count == 0;
		} else if (answer->records.count == 1U) {
			record = wb_vector_at(&answer->records, 0);
			if (record->value.length == value->length) {
				compared = memcmp(record->value.data, value->data, value->length);
				same = compared == 0;
			}
		}
	}
	wb_idb_answer_free(answer);
	return same;
}

/* Takes the next answer: the result of a get of a short string, or of nothing (NULL). */
static int
expect_text(
	struct engine_window *window,
	uint64_t number,
	const char *text)
{
	struct wb_buffer value;
	int same;

	if (text == NULL) {
		same = expect_record(window, number, NULL);
		return same;
	}
	text_value(&value, text);
	same = expect_record(window, number, &value);
	wb_buffer_release(&value);
	return same;
}

/* Takes the next answer: the end of a transaction. */
static int
expect_ended(
	struct engine_window *window,
	uint64_t transaction,
	int failure)
{
	int same;

	same = engine_window_expect(window, WB_IDB_ANSWER_ENDED, transaction, failure);
	return same;
}

/*
 * Two round trips: what was sent before is handled and the transactions have
 * moved as far as they can; no answer of theirs may be left untaken.
 */
static void
quiet(
	struct engine_window *window)
{
	CHECK(engine_window_barrier(window, BARRIER));
	CHECK(engine_window_barrier(window, BARRIER + 1U));
}

/*
 * A bench with the database "d" and one window with the connection 1 to it;
 * with real_clock the engine's clock moves by itself.
 */
static void
start_rig(
	struct engine_rig *rig,
	struct engine_window *window,
	int real_clock)
{
	CHECK(engine_rig_open(rig, 0, real_clock) == 0);
	make_database(rig, "d");
	CHECK(engine_window_open(rig, window, KEY, 0) == 0);
	open_database(window, 1, 1, "d");
}

/* Leaves the window and closes the bench. */
static void
stop_rig(
	struct engine_rig *rig,
	struct engine_window *window)
{
	engine_window_leave(window);
	engine_rig_close(rig);
	engine_window_destroy(window);
}

/* Tells whether the record of a number key of a store on the disk holds this value (NULL: none). */
static int
stored(
	struct wb_idb_store *store,
	const char *name,
	unsigned place,
	unsigned key,
	const struct wb_buffer *value)
{
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	struct wb_idb_site *site;
	struct wb_units units;
	int present;
	int same;
	int compared;

	units_of(&units, name);
	CHECK(wb_idb_site_open(store, (const unsigned char *)KEY, strlen(KEY), &site) == WB_IDB_OK);
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &units, &database, &present) == WB_IDB_OK);
	wb_units_release(&units);
	CHECK(present != 0);
	if (present == 0)
		return 0;
	transaction = NULL;
	CHECK(wb_idb_transaction_open(database, 0, &transaction) == WB_IDB_OK);
	request = request_of(WB_IDB_REQUEST_GET, 1, 1);
	request->store = store_ids[place];
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);
	CHECK(wb_idb_request_read(transaction, request, answer) == WB_IDB_OK);
	same = 0;
	if (value == NULL) {
		same = answer->records.count == 0;
	} else if (answer->records.count == 1U) {
		record = wb_vector_at(&answer->records, 0);
		if (record->value.length == value->length) {
			compared = memcmp(record->value.data, value->data, value->length);
			same = compared == 0;
		}
	}
	wb_idb_answer_free(answer);
	wb_idb_request_free(request);
	wb_idb_transaction_abort(transaction);
	wb_idb_site_leave(site, database);
	return same;
}

/* The same with a short string. */
static int
stored_text(
	struct wb_idb_store *store,
	const char *name,
	unsigned place,
	unsigned key,
	const char *text)
{
	struct wb_buffer value;
	int same;

	if (text == NULL) {
		same = stored(store, name, place, key, NULL);
		return same;
	}
	text_value(&value, text);
	same = stored(store, name, place, key, &value);
	wb_buffer_release(&value);
	return same;
}

/* The writes of log records the crash store recorded. */
static size_t
log_writes(
	struct wb_crash_store *store)
{
	char key[256];
	char kind;
	unsigned space;
	size_t count;
	size_t entries;
	size_t i;

	count = 0;
	entries = wb_crash_store_log_count(store);
	for (i = 0; i < entries; i++) {
		if (wb_crash_store_log_entry(store, i, &kind, &space, key, sizeof(key)) == 0)
			continue;
		if (kind == 'W' && strncmp(key, "a-", 2) == 0)
			count++;
	}
	return count;
}

/*
 * Twelve pairs: the first transaction stays open; the second starts at once
 * unless their scopes meet and one of them writes, and then only after the
 * first has ended.
 */
static void
test_order_table(void)
{
	static const unsigned first_scope[3] = { 0x1U, 0x1U, 0x3U };
	static const unsigned second_scope[3] = { 0x1U, 0x2U, 0x6U };
	static const unsigned second_store[3] = { 0U, 1U, 1U };
	struct engine_window window;
	struct engine_rig rig;
	uint64_t a;
	uint64_t b;
	int relation;
	int write_a;
	int write_b;
	int waits;

	start_rig(&rig, &window, 0);
	a = 10;
	for (relation = 0; relation < 3; relation++) {
		for (write_a = 0; write_a < 2; write_a++) {
			for (write_b = 0; write_b < 2; write_b++) {
				/* Same scope and partly the same meet; apart do not. */
				waits = relation != 1 && (write_a != 0 || write_b != 0);
				b = a + 1U;
				begin(&window, a, 1, write_a, first_scope[relation]);
				get(&window, a + REQUEST_BASE, a, 0, 1);
				CHECK(expect_text(&window, a + REQUEST_BASE, NULL));
				begin(&window, b, 1, write_b, second_scope[relation]);
				get(&window, b + REQUEST_BASE, b, second_store[relation], 1);
				if (waits == 0)
					CHECK(expect_text(&window, b + REQUEST_BASE, NULL));
				quiet(&window);
				decide(&window, WB_IDB_REQUEST_COMMIT, a);
				CHECK(expect_ended(&window, a, WB_IDB_FAILURE_NONE));
				if (waits != 0)
					CHECK(expect_text(&window, b + REQUEST_BASE, NULL));
				decide(&window, WB_IDB_REQUEST_COMMIT, b);
				CHECK(expect_ended(&window, b, WB_IDB_FAILURE_NONE));
				a += 2U;
			}
		}
	}
	stop_rig(&rig, &window);
}

/*
 * The order a page sees: a writes a store, b reads it, c reads another.  c is
 * not held up, and b reads what a wrote last, after a has ended.
 */
static void
test_order_pages(void)
{
	struct engine_window window;
	struct engine_rig rig;

	start_rig(&rig, &window, 0);

	/* All in one batch. */
	engine_rig_gate(&rig, 1);
	begin(&window, 2, 1, 1, 0x1U);
	CHECK(engine_rig_wait_held(&rig));
	begin(&window, 3, 1, 0, 0x1U);
	begin(&window, 4, 1, 0, 0x2U);
	put_text(&window, 100, 2, 0, 9, "1");
	get(&window, 101, 3, 0, 9);
	get(&window, 102, 4, 1, 9);
	engine_rig_gate(&rig, 0);
	CHECK(expect_key(&window, 100, 9));
	CHECK(expect_text(&window, 102, NULL));
	quiet(&window);

	/* a puts again after its first success, then commits; b commits before it has started. */
	put_text(&window, 103, 2, 0, 9, "2");
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_key(&window, 103, 9));
	quiet(&window);
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));
	CHECK(expect_text(&window, 101, "2"));
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_NONE));
	decide(&window, WB_IDB_REQUEST_COMMIT, 4);
	CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_NONE));
	stop_rig(&rig, &window);
}

/*
 * One that waits holds up those behind that meet it, though they do not meet
 * the one it waits for.
 */
static void
test_order_behind_waiting(void)
{
	struct engine_window window;
	struct engine_rig rig;

	start_rig(&rig, &window, 0);
	begin(&window, 2, 1, 1, 0x1U);
	begin(&window, 3, 1, 0, 0x3U);
	begin(&window, 4, 1, 1, 0x2U);
	get(&window, 100, 4, 1, 1);
	quiet(&window);
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));
	quiet(&window);
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect_text(&window, 100, NULL));
	decide(&window, WB_IDB_REQUEST_COMMIT, 4);
	CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_NONE));
	stop_rig(&rig, &window);
}

/*
 * The second writer of a store starts only when the first commit is done: the
 * value record of the first is held at the storage thread meanwhile.
 */
static void
test_slow_values(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;

	start_rig(&rig, &window, 0);
	sized_value(&value, LONG_UNITS);
	wb_crash_store_set_gate(rig.store, 1);
	begin(&window, 2, 1, 1, 0x1U);
	put_value(&window, 100, 2, 0, 1, &value, 0);
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	CHECK(expect_key(&window, 100, 1));
	begin(&window, 3, 1, 1, 0x1U);
	get(&window, 101, 3, 0, 1);
	quiet(&window);
	wb_crash_store_set_gate(rig.store, 0);
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));
	CHECK(expect_record(&window, 101, &value));
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_NONE));
	wb_buffer_release(&value);
	stop_rig(&rig, &window);
}

/*
 * A hundred small writes sent one after another: they end in the order they
 * were made, in fewer log records than there are transactions.
 */
static void
test_many_commits(void)
{
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	uint64_t next;
	unsigned results;
	unsigned i;
	size_t writes;

	start_rig(&rig, &window, 0);
	wb_crash_store_enable_log(rig.store, 1);
	wb_crash_store_set_gate(rig.store, 1);
	for (i = 0; i < 100U; i++) {
		begin(&window, 10U + i, 1, 1, 1U << (i % STORES));
		put_text(&window, REQUEST_BASE + i, 10U + i, i % STORES, i + 1U, "v");
		decide(&window, WB_IDB_REQUEST_COMMIT, 10U + i);
	}
	CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, BARRIER) == 0);

	/* The results of those that started come while the storage thread is held. */
	next = 10;
	results = 0;
	for (;;) {
		answer = engine_window_next(&window);
		CHECK(answer != NULL);
		if (answer == NULL)
			break;
		if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == BARRIER) {
			wb_idb_answer_free(answer);
			break;
		}
		CHECK(answer->kind == WB_IDB_ANSWER_RESULT && answer->failure == WB_IDB_FAILURE_NONE);
		results++;
		wb_idb_answer_free(answer);
	}
	wb_crash_store_set_gate(rig.store, 0);
	while (next < 110U) {
		answer = engine_window_next(&window);
		CHECK(answer != NULL);
		if (answer == NULL)
			break;
		CHECK(answer->failure == WB_IDB_FAILURE_NONE);
		if (answer->kind == WB_IDB_ANSWER_ENDED) {
			CHECK(answer->number == next);
			next++;
		} else {
			results++;
		}
		wb_idb_answer_free(answer);
	}
	CHECK(results == 100U);
	writes = log_writes(rig.store);
	printf("many commits: %lu log records for 100 transactions\n", (unsigned long)writes);
	CHECK(writes > 0 && writes < 100U);
	wb_crash_store_enable_log(rig.store, 0);
	stop_rig(&rig, &window);
}

/*
 * An abort drops the waiting requests without answers; after a COMMIT it is
 * too late; one not started ends at once; a generated key comes again after
 * an abort.
 */
static void
test_abort(void)
{
	struct engine_window window;
	struct engine_rig rig;

	start_rig(&rig, &window, 0);

	/* In the middle of its requests: one answer, the end. */
	engine_rig_gate(&rig, 1);
	begin(&window, 2, 1, 1, 0x1U);
	CHECK(engine_rig_wait_held(&rig));
	put_text(&window, 100, 2, 0, 1, "a");
	put_text(&window, 101, 2, 0, 2, "b");
	decide(&window, WB_IDB_REQUEST_ABORT, 2);
	engine_rig_gate(&rig, 0);
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_ABORTED));
	quiet(&window);

	/* After the requests were answered: the changes are taken back. */
	begin(&window, 3, 1, 1, 0x1U);
	put_text(&window, 102, 3, 0, 3, "c");
	CHECK(expect_key(&window, 102, 3));
	decide(&window, WB_IDB_REQUEST_ABORT, 3);
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_ABORTED));

	/* Nothing of either is there. */
	begin(&window, 4, 1, 0, 0x1U);
	get(&window, 103, 4, 0, 1);
	get(&window, 104, 4, 0, 3);
	decide(&window, WB_IDB_REQUEST_COMMIT, 4);
	CHECK(expect_text(&window, 103, NULL));
	CHECK(expect_text(&window, 104, NULL));
	CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_NONE));

	/* An ABORT after the COMMIT is dropped, as are requests after it. */
	engine_rig_gate(&rig, 1);
	begin(&window, 5, 1, 1, 0x1U);
	CHECK(engine_rig_wait_held(&rig));
	put_text(&window, 105, 5, 0, 4, "d");
	decide(&window, WB_IDB_REQUEST_COMMIT, 5);
	decide(&window, WB_IDB_REQUEST_ABORT, 5);
	put_text(&window, 106, 5, 0, 5, "e");
	engine_rig_gate(&rig, 0);
	CHECK(expect_key(&window, 105, 4));
	CHECK(expect_ended(&window, 5, WB_IDB_FAILURE_NONE));
	quiet(&window);

	/* Before it started: the one in front stays open. */
	begin(&window, 6, 1, 1, 0x1U);
	get(&window, 107, 6, 0, 4);
	CHECK(expect_text(&window, 107, "d"));
	begin(&window, 7, 1, 1, 0x1U);
	put_text(&window, 108, 7, 0, 6, "f");
	decide(&window, WB_IDB_REQUEST_ABORT, 7);
	CHECK(expect_ended(&window, 7, WB_IDB_FAILURE_ABORTED));
	get(&window, 109, 6, 0, 6);
	CHECK(expect_text(&window, 109, NULL));
	decide(&window, WB_IDB_REQUEST_COMMIT, 6);
	CHECK(expect_ended(&window, 6, WB_IDB_FAILURE_NONE));

	/* The generator: the key of an aborted put comes again. */
	begin(&window, 8, 1, 1, 0x4U);
	put_generated(&window, 110, 8, 2, "g");
	CHECK(expect_key(&window, 110, 1));
	decide(&window, WB_IDB_REQUEST_ABORT, 8);
	CHECK(expect_ended(&window, 8, WB_IDB_FAILURE_ABORTED));
	begin(&window, 9, 1, 1, 0x4U);
	put_generated(&window, 111, 9, 2, "h");
	CHECK(expect_key(&window, 111, 1));
	put_generated(&window, 112, 9, 2, "i");
	CHECK(expect_key(&window, 112, 2));
	decide(&window, WB_IDB_REQUEST_COMMIT, 9);
	CHECK(expect_ended(&window, 9, WB_IDB_FAILURE_NONE));
	stop_rig(&rig, &window);
}

/*
 * A request that fails leaves the transaction; one the transaction may not
 * make, or a scope that is wrong, ends it.
 */
static void
test_refused(void)
{
	struct wb_idb_request *request;
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;
	uint32_t unknown;

	start_rig(&rig, &window, 0);

	/* A second add of a key: the request fails, the transaction commits the rest. */
	begin(&window, 2, 1, 1, 0x1U);
	put_text(&window, 100, 2, 0, 1, "first");
	CHECK(expect_key(&window, 100, 1));
	text_value(&value, "second");
	put_value(&window, 101, 2, 0, 1, &value, 1);
	wb_buffer_release(&value);
	CHECK(expect_result(&window, 101, WB_IDB_FAILURE_CONSTRAINT));
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));
	begin(&window, 3, 1, 0, 0x1U);
	get(&window, 102, 3, 0, 1);
	CHECK(expect_text(&window, 102, "first"));
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_NONE));

	/* A store outside the scope: the request is unknown and the transaction goes. */
	begin(&window, 4, 1, 1, 0x1U);
	put_text(&window, 103, 4, 0, 2, "x");
	put_text(&window, 104, 4, 1, 2, "y");
	CHECK(expect_key(&window, 103, 2));
	CHECK(expect_result(&window, 104, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_UNKNOWN));
	put_text(&window, 105, 4, 0, 3, "z");
	quiet(&window);

	/* A change in one that only reads. */
	begin(&window, 5, 1, 0, 0x1U);
	delete_key(&window, 106, 5, 0, 1);
	CHECK(expect_result(&window, 106, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_ended(&window, 5, WB_IDB_FAILURE_UNKNOWN));

	/* A scope of no store, and of a store that is not there. */
	begin(&window, 6, 1, 1, 0);
	CHECK(expect_ended(&window, 6, WB_IDB_FAILURE_UNKNOWN));
	unknown = 9999;
	request = request_of(WB_IDB_REQUEST_BEGIN, 7, 7);
	CHECK(wb_vector_push(&request->scope, &unknown) == 0);
	send(&window, request);
	CHECK(expect_ended(&window, 7, WB_IDB_FAILURE_UNKNOWN));

	/* A transaction of a connection that is not there. */
	begin(&window, 8, 77, 0, 0x1U);
	CHECK(expect_ended(&window, 8, WB_IDB_FAILURE_ABORTED));

	/* Nothing of the aborted one is there. */
	begin(&window, 9, 1, 0, 0x1U);
	get(&window, 107, 9, 0, 2);
	CHECK(expect_text(&window, 107, NULL));

	/* A close waits for the last transaction: a new one is refused meanwhile. */
	send(&window, request_of(WB_IDB_REQUEST_CLOSE, 108, 0));
	begin(&window, 10, 1, 0, 0x1U);
	CHECK(expect_ended(&window, 10, WB_IDB_FAILURE_ABORTED));
	get(&window, 109, 9, 0, 1);
	CHECK(expect_text(&window, 109, "first"));
	decide(&window, WB_IDB_REQUEST_COMMIT, 9);
	CHECK(expect_ended(&window, 9, WB_IDB_FAILURE_NONE));
	quiet(&window);
	engine_rig_gate(&rig, 1);
	CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, 110) == 0);
	CHECK(engine_rig_wait_held(&rig));
	CHECK(window.client->connections == NULL);
	engine_rig_gate(&rig, 0);
	CHECK(expect_result(&window, 110, WB_IDB_FAILURE_UNKNOWN));
	stop_rig(&rig, &window);
}

/*
 * A commit that fails at its every mutation: the end tells QUOTA for a full
 * disk and UNKNOWN otherwise, the same engine reads the old values, and the
 * next commit passes.
 */
static void
test_commit_failures(void)
{
	static const int errors[2] = { ENOSPC, EIO };
	size_t offset;
	unsigned seen;
	int failed;
	int triggered;
	int kind;
	int placed;

	for (kind = 0; kind < 2; kind++) {
		for (placed = 0; placed < 2; placed++) {
			seen = 0;
			for (offset = 0; offset < 100U; offset++) {
				failed = 0;
				triggered = commit_failure_round(errors[kind], placed, offset, &failed);
				seen += (unsigned)failed;
				if (triggered == 0)
					break;
			}
			printf("commit failures: error %d, placed %d: %lu mutations, %u ends failed\n",
			    errors[kind], placed, (unsigned long)offset, seen);
			CHECK(offset < 100U);
			CHECK(seen > 0);
		}
	}
}

/*
 * One commit with its mutation offset failing; returns whether the commit got
 * that far, and *failed whether its end told a failure.
 */
static int
commit_failure_round(
	int error,
	int placed,
	size_t offset,
	int *failed)
{
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;
	size_t start;
	size_t after;
	int told;

	start_rig(&rig, &window, 0);
	begin(&window, 2, 1, 1, 0x1U);
	put_text(&window, 100, 2, 0, 1, "old");
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	CHECK(expect_key(&window, 100, 1));
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));
	wb_storage_queue_flush(rig.queue);

	/* The commit with a log record and a value record, one of whose mutations fails. */
	start = wb_crash_store_attempts(rig.store);
	if (placed != 0) {
		wb_crash_store_fail_placed(rig.store, start + offset, error);
	} else {
		wb_crash_store_fail_at(rig.store, start + offset, 1, error);
	}
	sized_value(&value, LONG_UNITS);
	begin(&window, 3, 1, 1, 0x1U);
	put_text(&window, 101, 3, 0, 1, "new");
	put_value(&window, 102, 3, 0, 2, &value, 0);
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_key(&window, 101, 1));
	CHECK(expect_key(&window, 102, 2));
	answer = engine_window_next(&window);
	CHECK(answer != NULL && answer->kind == WB_IDB_ANSWER_ENDED && answer->number == 3);
	told = answer != NULL ? answer->failure : WB_IDB_FAILURE_UNKNOWN;
	wb_idb_answer_free(answer);
	wb_storage_queue_flush(rig.queue);
	after = wb_crash_store_attempts(rig.store);
	if (told != WB_IDB_FAILURE_NONE) {
		*failed = 1;
		CHECK(told == (error == ENOSPC ? WB_IDB_FAILURE_QUOTA : WB_IDB_FAILURE_UNKNOWN));
	}

	/* The same engine shows what was told. */
	begin(&window, 4, 1, 0, 0x1U);
	get(&window, 103, 4, 0, 1);
	get(&window, 104, 4, 0, 2);
	decide(&window, WB_IDB_REQUEST_COMMIT, 4);
	CHECK(expect_text(&window, 103, told == WB_IDB_FAILURE_NONE ? "new" : "old"));
	CHECK(expect_record(&window, 104, told == WB_IDB_FAILURE_NONE ? &value : NULL));
	CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_NONE));

	/* The next commit passes. */
	wb_crash_store_reset_controls(rig.store);
	begin(&window, 5, 1, 1, 0x1U);
	put_text(&window, 105, 5, 0, 3, "next");
	decide(&window, WB_IDB_REQUEST_COMMIT, 5);
	CHECK(expect_key(&window, 105, 3));
	CHECK(expect_ended(&window, 5, WB_IDB_FAILURE_NONE));
	wb_buffer_release(&value);
	stop_rig(&rig, &window);

	/* Whether the failing mutation was one of this round's. */
	return after > start + offset;
}

/*
 * A commit asked before a leave is carried out; puts without one are dropped.
 */
static void
test_leave_commit(void)
{
	struct engine_window window;
	struct engine_window watcher;
	struct engine_rig rig;
	struct wb_idb_store *store;
	int committing;

	for (committing = 0; committing < 2; committing++) {
		start_rig(&rig, &window, 0);
		CHECK(engine_window_open(&rig, &watcher, KEY, 0) == 0);
		engine_rig_gate(&rig, 1);
		begin(&window, 2, 1, 1, 0x1U);
		CHECK(engine_rig_wait_held(&rig));
		put_text(&window, 100, 2, 0, 1, "left");
		if (committing != 0)
			decide(&window, WB_IDB_REQUEST_COMMIT, 2);
		engine_window_leave(&window);
		engine_rig_gate(&rig, 0);
		quiet(&watcher);
		engine_window_leave(&watcher);
		wb_idb_engine_close(rig.engine);
		rig.engine = NULL;
		CHECK(wb_idb_store_open(rig.queue, NULL, &store) == WB_IDB_OK);
		CHECK(stored_text(store, "d", 0, 1, committing != 0 ? "left" : NULL));
		wb_idb_store_close(store);
		engine_rig_close(&rig);
		engine_window_destroy(&window);
		engine_window_destroy(&watcher);
	}
}

/*
 * A close of the engine waits for the commits asked, on a slow disk, also for
 * one that has not started yet; one not asked to commit is dropped.
 */
static void
test_close_commit(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_idb_store *store;
	struct wb_buffer value;

	start_rig(&rig, &window, 0);
	sized_value(&value, LONG_UNITS);
	wb_crash_store_set_delay(rig.store, 20000);
	begin(&window, 2, 1, 1, 0x1U);
	put_value(&window, 100, 2, 0, 1, &value, 0);
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	begin(&window, 3, 1, 1, 0x1U);
	put_text(&window, 101, 3, 0, 2, "second");
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	begin(&window, 4, 1, 1, 0x1U);
	put_text(&window, 102, 4, 0, 3, "third");
	wb_idb_engine_close(rig.engine);
	rig.engine = NULL;
	wb_crash_store_set_delay(rig.store, 0);
	CHECK(wb_idb_store_open(rig.queue, NULL, &store) == WB_IDB_OK);
	CHECK(stored(store, "d", 0, 1, &value));
	CHECK(stored_text(store, "d", 0, 2, "second"));
	CHECK(stored_text(store, "d", 0, 3, NULL));
	wb_idb_store_close(store);
	wb_buffer_release(&value);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * A commit that waits for a checkpoint to make room in the tables is waited
 * for by the close too.
 */
static void
test_close_full(void)
{
	struct idb_door *door;
	struct engine_window window;
	struct engine_rig rig;
	struct wb_idb_store *store;
	struct wb_buffer value;
	uint64_t number;
	unsigned i;
	int held;

	start_rig(&rig, &window, 0);
	sized_value(&value, WIDE_UNITS);

	/* A first commit of more than half the tables' limit, on a slow disk. */
	wb_crash_store_set_delay(rig.store, 20000);
	number = REQUEST_BASE;
	begin(&window, 2, 1, 1, 0x1U);
	for (i = 0; i < 1200U; i++)
		put_value(&window, number++, 2, 0, i + 1U, &value, 0);
	decide(&window, WB_IDB_REQUEST_COMMIT, 2);
	for (i = 0; i < 1200U; i++)
		CHECK(expect_key(&window, REQUEST_BASE + i, i + 1U));
	CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));

	/*
	 * While its checkpoint runs, a small commit of another store is being
	 * written when the second large one is handed over: the large one finds
	 * the small one's changes in the tables and does not fit.
	 */
	wb_crash_store_set_gate(rig.store, 1);
	begin(&window, 3, 1, 1, 0x2U);
	put_text(&window, 50, 3, 1, 1, "small");
	decide(&window, WB_IDB_REQUEST_COMMIT, 3);
	CHECK(expect_key(&window, 50, 1));
	begin(&window, 4, 1, 1, 0x1U);
	for (i = 0; i < 1100U; i++)
		put_value(&window, number++, 4, 0, 2000U + i, &value, 0);
	decide(&window, WB_IDB_REQUEST_COMMIT, 4);
	for (i = 0; i < 1100U; i++)
		CHECK(expect_key(&window, REQUEST_BASE + 1200U + i, 2000U + i));
	quiet(&window);
	wb_crash_store_set_gate(rig.store, 0);
	CHECK(expect_ended(&window, 3, WB_IDB_FAILURE_NONE));

	/* Held it is, seen while the engine's thread stands still. */
	engine_rig_gate(&rig, 1);
	CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, BARRIER) == 0);
	CHECK(engine_rig_wait_held(&rig));
	door = rig.engine->doors;
	held = door != NULL && door->connections != NULL && door->connections->database->held != 0;
	CHECK(held);
	engine_rig_gate(&rig, 0);

	/* The close returns only when it is written. */
	wb_idb_engine_close(rig.engine);
	rig.engine = NULL;
	wb_crash_store_set_delay(rig.store, 0);
	CHECK(wb_idb_store_open(rig.queue, NULL, &store) == WB_IDB_OK);
	CHECK(stored(store, "d", 0, 1, &value));
	CHECK(stored_text(store, "d", 1, 1, "small"));
	CHECK(stored(store, "d", 0, 2000, &value));
	CHECK(stored(store, "d", 0, 3099, &value));
	wb_idb_store_close(store);
	wb_buffer_release(&value);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * Two windows, two databases, thousands of transactions at random with
 * windows that leave: every transaction of a window that stays ends, and the
 * databases hold what a table would that applies the committed ones in the
 * order they were begun (writers that meet cannot run together).
 */
static void
test_random(void)
{
	static struct random_window windows[RANDOM_WINDOWS];
	struct random_transaction *transactions;

	transactions = calloc(RANDOM_TRANSACTIONS + 1U, sizeof(*transactions));
	CHECK(transactions != NULL);
	if (transactions == NULL)
		return;
	random_run(windows, transactions);
	free(transactions);
}

/* The steps of the random test, then what is left is committed and checked. */
static void
random_run(
	struct random_window *windows,
	struct random_transaction *transactions)
{
	static struct engine_window left[RANDOM_GENERATIONS];
	struct engine_rig rig;
	struct random_window *window;
	unsigned generations;
	unsigned seed;
	unsigned begun;
	unsigned leaves;
	unsigned i;
	unsigned j;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	make_database(&rig, "d");
	make_database(&rig, "e");
	generations = 0;
	for (i = 0; i < RANDOM_WINDOWS; i++)
		random_open_window(&rig, &windows[i], generations++);

	seed = 4321U;
	begun = 0;
	leaves = 0;
	while (begun < RANDOM_TRANSACTIONS) {
		window = &windows[rand_r(&seed) % RANDOM_WINDOWS];

		/* Now and then a window goes, and another comes in its place. */
		if (rand_r(&seed) % 300 == 0 && generations < RANDOM_GENERATIONS) {
			random_drain(window, transactions, 0);
			random_leave(window, transactions);
			left[leaves++] = window->window;
			random_open_window(&rig, window, generations++);
			continue;
		}
		random_step(window, transactions, &begun, &seed);
		random_drain(window, transactions, 0);
	}

	/* What is still open is committed, and every end awaited. */
	for (i = 0; i < RANDOM_WINDOWS; i++) {
		window = &windows[i];
		for (j = 0; j < RANDOM_OPEN; j++) {
			if (window->open[j] == 0)
				continue;
			decide(&window->window, WB_IDB_REQUEST_COMMIT, window->open[j]);
			transactions[window->open[j]].committed = 1;
			window->open[j] = 0;
		}
	}
	for (i = 0; i < RANDOM_WINDOWS; i++)
		random_drain(&windows[i], transactions, 1);

	/* Every transaction of a window that stayed ended once, as it was decided. */
	for (i = 1; i <= begun; i++) {
		if (transactions[i].window != windows[0].generation && transactions[i].window != windows[1].generation) {
			CHECK(transactions[i].ends <= 1U);
			continue;
		}
		CHECK(transactions[i].ends == 1U);
		CHECK(transactions[i].failure == (transactions[i].committed != 0 ? WB_IDB_FAILURE_NONE : WB_IDB_FAILURE_ABORTED));
	}

	for (i = 0; i < RANDOM_WINDOWS; i++)
		engine_window_leave(&windows[i].window);
	wb_idb_engine_close(rig.engine);
	rig.engine = NULL;
	printf("random: %u transactions, %u windows left\n", begun, leaves);
	random_verify(&rig, transactions, begun);
	engine_rig_close(&rig);
	for (i = 0; i < RANDOM_WINDOWS; i++)
		engine_window_destroy(&windows[i].window);
	for (i = 0; i < leaves; i++)
		engine_window_destroy(&left[i]);
}

/* A new window with a connection to each database (1 and 2). */
static void
random_open_window(
	struct engine_rig *rig,
	struct random_window *window,
	unsigned generation)
{
	memset(window, 0, sizeof(*window));
	window->generation = generation;
	window->next_request = REQUEST_BASE;
	CHECK(engine_window_open(rig, &window->window, KEY, 0) == 0);
	open_database(&window->window, 1, 1, "d");
	open_database(&window->window, 2, 2, "e");
}

/* One step of a window: a new transaction, a change or a read in one, a commit or an abort. */
static void
random_step(
	struct random_window *window,
	struct random_transaction *transactions,
	unsigned *begun,
	unsigned *seed)
{
	struct random_transaction *transaction;
	struct wb_idb_request *request;
	struct random_op *op;
	unsigned slot;
	unsigned number;
	unsigned store;
	unsigned choice;

	slot = (unsigned)rand_r(seed) % RANDOM_OPEN;
	number = window->open[slot];

	/* An empty slot begins one. */
	if (number == 0) {
		number = ++*begun;
		transaction = &transactions[number];
		transaction->window = window->generation;
		transaction->database = (unsigned)rand_r(seed) % RANDOM_DATABASES;
		transaction->write = rand_r(seed) % 3 != 0;
		transaction->stores = 1U << ((unsigned)rand_r(seed) % RANDOM_STORES);
		if (rand_r(seed) % 4 == 0)
			transaction->stores |= 1U << ((unsigned)rand_r(seed) % RANDOM_STORES);
		begin(&window->window, number, transaction->database + 1U, transaction->write, transaction->stores);
		window->open[slot] = number;
		return;
	}

	transaction = &transactions[number];
	choice = (unsigned)rand_r(seed) % 10U;

	/* A decision. */
	if (choice >= 6U || transaction->count == RANDOM_OPS) {
		if (choice == 9U) {
			decide(&window->window, WB_IDB_REQUEST_ABORT, number);
			transaction->aborted = 1;
		} else {
			decide(&window->window, WB_IDB_REQUEST_COMMIT, number);
			transaction->committed = 1;
		}
		window->open[slot] = 0;
		return;
	}

	/* A store of the scope. */
	do {
		store = (unsigned)rand_r(seed) % RANDOM_STORES;
	} while ((transaction->stores & (1U << store)) == 0);

	/* A read. */
	if (transaction->write == 0) {
		get(&window->window, window->next_request++, number, store, 1U + (unsigned)rand_r(seed) % RANDOM_KEYS);
		return;
	}

	/* A change. */
	op = &transaction->ops[transaction->count];
	op->store = store;
	op->key = 1U + (unsigned)rand_r(seed) % RANDOM_KEYS;
	op->kind = choice < 4U ? 0 : 1;
	if (choice == 5U && rand_r(seed) % 4 == 0)
		op->kind = 2;
	if (op->kind == 0) {
		snprintf(op->text, sizeof(op->text), "t%u-%u", number, transaction->count);
		put_text(&window->window, window->next_request++, number, store, op->key, op->text);
	} else if (op->kind == 1) {
		delete_key(&window->window, window->next_request++, number, store, op->key);
	} else {
		request = request_of(WB_IDB_REQUEST_CLEAR, window->next_request++, number);
		request->store = store_ids[store];
		send(&window->window, request);
	}
	transaction->count++;
}

/* Takes the answers that are there; with wait, until every transaction of the window ended. */
static void
random_drain(
	struct random_window *window,
	struct random_transaction *transactions,
	int wait)
{
	struct wb_idb_answer *answer;
	unsigned pending;
	unsigned i;

	for (;;) {
		answer = wb_idb_client_take(window->window.client);
		if (answer == NULL) {
			if (wait == 0)
				return;
			pending = 0;
			for (i = 1; i <= RANDOM_TRANSACTIONS; i++) {
				if (transactions[i].window == window->generation &&
				    (transactions[i].committed != 0 || transactions[i].aborted != 0) &&
				    transactions[i].ends == 0)
					pending++;
			}
			if (pending == 0)
				return;
			answer = engine_window_next(&window->window);
			CHECK(answer != NULL);
			if (answer == NULL)
				return;
		}
		random_note(window, transactions, answer);
	}
}

/* Keeps what an answer of the random test says. */
static void
random_note(
	struct random_window *window,
	struct random_transaction *transactions,
	struct wb_idb_answer *answer)
{
	struct random_transaction *transaction;

	if (answer->kind == WB_IDB_ANSWER_ENDED) {
		transaction = &transactions[answer->number];
		CHECK(transaction->window == window->generation);
		transaction->ends++;
		transaction->failure = answer->failure;
	} else {
		CHECK(answer->kind == WB_IDB_ANSWER_RESULT);
		CHECK(answer->failure == WB_IDB_FAILURE_NONE);
	}
	wb_idb_answer_free(answer);
}

/* A window leaves: what it did not ask to commit is aborted. */
static void
random_leave(
	struct random_window *window,
	struct random_transaction *transactions)
{
	unsigned j;

	for (j = 0; j < RANDOM_OPEN; j++) {
		if (window->open[j] == 0)
			continue;
		transactions[window->open[j]].aborted = 1;
		window->open[j] = 0;
	}
	engine_window_leave(&window->window);
}

/* Compares the databases on the disk with the table of the committed changes. */
static void
random_verify(
	struct engine_rig *rig,
	const struct random_transaction *transactions,
	unsigned begun)
{
	static char table[RANDOM_DATABASES][RANDOM_STORES][RANDOM_KEYS + 1U][RANDOM_TEXT];
	const struct random_transaction *transaction;
	const struct random_op *op;
	struct wb_idb_store *store;
	static const char *const names[RANDOM_DATABASES] = { "d", "e" };
	const char *text;
	unsigned d;
	unsigned s;
	unsigned k;
	unsigned i;
	unsigned j;
	unsigned committed;
	unsigned wrong;

	memset(table, 0, sizeof(table));
	committed = 0;
	for (i = 1; i <= begun; i++) {
		transaction = &transactions[i];
		if (transaction->committed == 0 || transaction->write == 0)
			continue;
		committed++;
		for (j = 0; j < transaction->count; j++) {
			op = &transaction->ops[j];
			if (op->kind == 0) {
				strcpy(table[transaction->database][op->store][op->key], op->text);
			} else if (op->kind == 1) {
				table[transaction->database][op->store][op->key][0] = '\0';
			} else {
				memset(table[transaction->database][op->store], 0, sizeof(table[0][0]));
			}
		}
	}
	printf("random: %u writes committed\n", committed);
	CHECK(committed > 1000U);

	CHECK(wb_idb_store_open(rig->queue, NULL, &store) == WB_IDB_OK);
	wrong = 0;
	for (d = 0; d < RANDOM_DATABASES; d++) {
		for (s = 0; s < RANDOM_STORES; s++) {
			for (k = 1; k <= RANDOM_KEYS; k++) {
				text = table[d][s][k][0] != '\0' ? table[d][s][k] : NULL;
				if (stored_text(store, names[d], s, k, text) == 0)
					wrong++;
			}
		}
	}
	CHECK(wrong == 0);
	wb_idb_store_close(store);
}

/*
 * Each allocation of the engine's thread fails once during a transaction: it
 * ends once, completed or aborted, and the database holds what the answers
 * said.
 */
static void
test_allocations(void)
{
	struct wb_idb_answer *answer;
	struct engine_window window;
	struct engine_rig rig;
	struct wb_buffer value;
	size_t fail_at;
	unsigned aborted;
	unsigned completed;
	int results[3];
	int ended;
	int injected;

	sized_value(&value, LONG_UNITS);
	aborted = 0;
	completed = 0;
	for (fail_at = 1; fail_at < 2000U; fail_at++) {
		start_rig(&rig, &window, 0);
		begin(&window, 2, 1, 1, 0x1U);
		put_text(&window, 100, 2, 0, 1, "old");
		decide(&window, WB_IDB_REQUEST_COMMIT, 2);
		CHECK(expect_key(&window, 100, 1));
		CHECK(expect_ended(&window, 2, WB_IDB_FAILURE_NONE));

		/* The transaction under test. */
		__atomic_store_n(&alloc_count, 0U, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_fail_at, fail_at, __ATOMIC_SEQ_CST);
		__atomic_store_n(&alloc_armed, 1, __ATOMIC_SEQ_CST);
		begin(&window, 3, 1, 1, 0x1U);
		put_text(&window, 101, 3, 0, 1, "new");
		put_value(&window, 102, 3, 0, 2, &value, 0);
		get(&window, 103, 3, 0, 1);
		decide(&window, WB_IDB_REQUEST_COMMIT, 3);
		results[0] = -1;
		results[1] = -1;
		results[2] = -1;
		ended = -1;
		while (ended < 0) {
			answer = next_advancing(&rig, &window);
			CHECK(answer != NULL);
			if (answer == NULL)
				break;
			if (answer->kind == WB_IDB_ANSWER_ENDED) {
				CHECK(answer->number == 3);
				ended = answer->failure;
			} else {
				CHECK(answer->number >= 101 && answer->number <= 103);
				if (answer->number >= 101 && answer->number <= 103)
					results[answer->number - 101] = answer->failure;
			}
			wb_idb_answer_free(answer);
		}
		quiet(&window);
		injected = __atomic_load_n(&alloc_count, __ATOMIC_SEQ_CST) >= fail_at;
		__atomic_store_n(&alloc_armed, 0, __ATOMIC_SEQ_CST);

		/* What the answers say is what is there. */
		begin(&window, 4, 1, 0, 0x1U);
		get(&window, 104, 4, 0, 1);
		get(&window, 105, 4, 0, 2);
		decide(&window, WB_IDB_REQUEST_COMMIT, 4);
		CHECK(expect_text(&window, 104, ended == WB_IDB_FAILURE_NONE && results[0] == WB_IDB_FAILURE_NONE ? "new" : "old"));
		CHECK(expect_record(&window, 105, ended == WB_IDB_FAILURE_NONE && results[1] == WB_IDB_FAILURE_NONE ? &value : NULL));
		CHECK(expect_ended(&window, 4, WB_IDB_FAILURE_NONE));
		if (ended == WB_IDB_FAILURE_NONE) {
			completed++;
			CHECK(results[0] >= 0 && results[1] >= 0 && results[2] >= 0);
		} else {
			aborted++;
		}
		stop_rig(&rig, &window);
		if (injected == 0)
			break;
	}
	printf("allocations: %lu tried, %u completed, %u aborted\n", (unsigned long)(fail_at - 1U), completed, aborted);
	CHECK(fail_at > 5U && fail_at < 2000U);
	CHECK(aborted > 0U && completed > 0U);
	wb_buffer_release(&value);
}

/*
 * Takes the next answer while the bench's clock moves: the layer over the disk
 * tries again by the clock when it lacks memory.  NULL after ten seconds.
 */
static struct wb_idb_answer *
next_advancing(
	struct engine_rig *rig,
	struct engine_window *window)
{
	struct wb_idb_answer *answer;
	unsigned round;

	for (round = 0; round < 10000U; round++) {
		answer = wb_idb_client_take(window->client);
		if (answer != NULL)
			return answer;
		engine_rig_advance(rig, 5);
		usleep(1000);
	}
	return NULL;
}
