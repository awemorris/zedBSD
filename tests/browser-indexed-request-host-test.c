/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-request and storage/indexed-message: the
 * requests of IndexedDB done on transactions, over the crash store behind the
 * real queue (tests/browser-indexed-rig.[ch]) and in memory only.  The keys
 * and counts expected are worked out by hand from the rules of the key
 * generator and of key ranges; the first numbers of the generator are those a
 * Chromium browser gives.
 *
 * Built twice by tests/browser-indexed-request-host-test.sh: with ASan and
 * UBSan, and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th
 * allocation of a request failing).
 */

#define _GNU_SOURCE

#include "tests/browser-indexed-rig.h"
#include "tests/browser-storage-crash.h"

#include "base/base.h"
#include "storage/indexed-checkpoint.h"
#include "storage/indexed-database.h"
#include "storage/indexed-disk.h"
#include "storage/indexed-io.h"
#include "storage/indexed-key.h"
#include "storage/indexed-manifest.h"
#include "storage/indexed-message.h"
#include "storage/indexed-name.h"
#include "storage/indexed-request.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-upgrade.h"
#include "storage/indexed-value.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The H and K of the database of the tests. */
#define TEST_H		0xaaU
#define TEST_K		0xbbU

/* The storage key of the database. */
#define TEST_SITE	"https://a.example"

/* The stores of the test database: s makes keys (keyPath id, a unique index on u), k does not. */
#define STORE_S		1U
#define STORE_K		2U
#define INDEX_U		1U

/* 2^53, the last number a key generator gives. */
#define GENERATOR_MAX	9007199254740992.0

/* The length of a string that makes a value go to V records. */
#define LONG_LENGTH	40000U

/* The records of the index build, and the distinct values of u among them. */
#define BUILD_RECORDS	5000U
#define BUILD_VALUES	50U

/* The bench: the rig, the cache and the database (no rig in memory only). */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database;
	int memory;
	uint64_t version;
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* How one request went, copied out of its answer. */
struct done {
	struct wb_idb_request_outcome outcome;
	int failure;
	size_t records;
	double key;		/* the number of the answered key; NAN when it is none */
	int shown;		/* the answer carries a key with its -0 kept */
	unsigned steps;		/* the calls that told more */
};

static unsigned test_checks;
static unsigned test_failures;
static struct wb_buffer test_site;
static struct wb_units test_title;

#define CHECK(condition) test_check((condition), #condition, __LINE__)

/* The test's own helpers allocate between these, which the failing allocator skips. */
#ifdef INDEXED_TEST_ALLOC_HOOK
#define ALLOC_PAUSE()	(alloc_paused++)
#define ALLOC_RESUME()	(alloc_paused--)
#else
#define ALLOC_PAUSE()	((void)0)
#define ALLOC_RESUME()	((void)0)
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
extern void *__real_malloc(size_t size);
extern void *__real_calloc(size_t nmemb, size_t size);
extern void *__real_realloc(void *ptr, size_t size);
extern void __real_free(void *ptr);

/* The most allocations alive at once. */
#define ALLOC_LIVE_MAX	262144U

/*
 * The wrapped allocator: the live pointers (to count leaks), the number of
 * allocations of the test's thread since it was armed, and which one fails.
 */
static pthread_mutex_t alloc_lock = PTHREAD_MUTEX_INITIALIZER;
static void *alloc_live[ALLOC_LIVE_MAX];
static size_t alloc_live_count;
static size_t alloc_calls;
static size_t alloc_fail_at;
static int alloc_armed;
static int alloc_paused;	/* the test's own allocations are not the engine's */
static pthread_t alloc_engine;

/* The requests the failing allocator tries. */
enum alloc_case {
	ALLOC_PUT_MEMORY,
	ALLOC_PUT_DISK,
	ALLOC_PUT_LONG,
	ALLOC_STORE_NEW,
	ALLOC_INDEX_NEW,
	ALLOC_DELETE,
	ALLOC_CASES
};

void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t nmemb, size_t size);
void *__wrap_realloc(void *ptr, size_t size);
void __wrap_free(void *ptr);
static int alloc_take(void);
static void alloc_note(void *ptr);
static void alloc_forget(void *ptr);
static size_t alloc_live_now(void);
static void alloc_arm(size_t fail_at);
static size_t alloc_disarm(void);
static void test_alloc_messages(void);
static void test_alloc_requests(void);
static int alloc_request(enum alloc_case which, size_t fail_at);
#else
static void test_generator(int memory);
static void test_generator_edges(int memory);
static void test_full(void);
static void test_delete(int memory);
static int range_takes(double key, double lower, int lower_including, double upper, int upper_including);
static void test_index_build(void);
static void test_shapes(int memory);
static void test_refusals(void);
static void test_messages(void);
#endif

static void test_check(int ok, const char *what, unsigned line);
static void bench_start(struct bench *bench, int memory);
static void bench_stop(struct bench *bench);
static void settle(struct bench *bench);
static void commit_done(void *context, enum wb_idb_result result);
static void commit(struct bench *bench, struct wb_idb_transaction *transaction);
static void abort_now(struct bench *bench, struct wb_idb_transaction *transaction);
static struct wb_idb_transaction *open_write(struct bench *bench, int write);
static struct wb_idb_transaction *open_change(struct bench *bench);
static struct wb_idb_request *request_of(int kind, uint32_t store);
static struct done perform(struct wb_idb_transaction *transaction, struct wb_idb_request *request);
static struct done perform_kind(struct wb_idb_transaction *transaction, int kind, uint32_t store, uint32_t index);
static struct wb_idb_request *put_request(uint32_t store, uint32_t u, size_t length);
static void set_number(struct wb_buffer *key, struct wb_buffer *original, double number);
static struct done put_generated(struct wb_idb_transaction *transaction, uint32_t store, uint32_t u);
static struct done put_number_key(struct wb_idb_transaction *transaction, uint32_t store, double number, uint32_t u, int add);
static struct done put_string_key(struct wb_idb_transaction *transaction, uint32_t store, const char *text, uint32_t u);
static void units_of(struct wb_units *units, const char *text);
static void path_of(struct wb_idb_manifest_path *path, const char *text);
static struct done new_store(struct wb_idb_transaction *transaction, uint32_t id, const char *name, const char *path, int auto_increment);
static struct done new_index(struct wb_idb_transaction *transaction, uint32_t store, uint32_t id, const char *name, const char *path, int unique);
static void setup(struct bench *bench, int memory);
static void value_string(struct wb_buffer *out, const uint16_t *units, size_t length);
static void value_text(struct wb_buffer *out, const char *text);
static void value_number(struct wb_buffer *out, double number);
static void make_value(struct wb_buffer *out, uint32_t u, size_t length);
static uint64_t tree_count(struct wb_idb_transaction *transaction, uint32_t store, uint32_t tree, uint32_t index);
static int has_key(struct wb_idb_transaction *transaction, uint32_t store, double number);
static uint64_t next_of(struct wb_idb_transaction *transaction, uint32_t store);

/*
 * Runs the tests of the build.
 */
int
main(void)
{
	static const uint16_t title[] = { 'd', 'b' };
	int error;

	/* The queue's thread is made through the POSIX table. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	wb_buffer_init(&test_site);
	CHECK(wb_buffer_append(&test_site, TEST_SITE, strlen(TEST_SITE)) == 0);
	wb_units_init(&test_title);
	CHECK(wb_units_append(&test_title, title, 2) == 0);

#ifdef INDEXED_TEST_ALLOC_HOOK
	test_alloc_messages();
	test_alloc_requests();
#else
	test_generator(1);
	test_generator(0);
	test_generator_edges(1);
	test_generator_edges(0);
	test_full();
	test_delete(1);
	test_delete(0);
	test_index_build();
	test_shapes(1);
	test_shapes(0);
	test_refusals();
	test_messages();
#endif

	wb_buffer_release(&test_site);
	wb_units_release(&test_title);
	printf("checks=%u failures=%u\n", test_checks, test_failures);
	printf("%s\n", test_failures == 0 ? "PASS" : "FAIL");
	return test_failures == 0 ? 0 : 1;
}

/* Counts one check and prints the first failures. */
static void
test_check(
	int ok,
	const char *what,
	unsigned line)
{
	test_checks++;
	if (ok)
		return;

	/* Only the first few are printed. */
	test_failures++;
	if (test_failures <= 30)
		printf("FAIL line %u: %s\n", line, what);
}

/* A new database, on the disk of a rig or in memory only. */
static void
bench_start(
	struct bench *bench,
	int memory)
{
	struct wb_idb_name name;

	memset(bench, 0, sizeof(*bench));
	bench->memory = memory;
	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	if (memory != 0) {
		CHECK(wb_idb_database_new(NULL, NULL, &name, 5, &test_site, &test_title, &bench->database) == WB_IDB_OK);
		return;
	}
	CHECK(rig_open(&bench->rig) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, WB_IDB_LEAF_CACHE_BYTES, &bench->cache) == WB_IDB_OK);
	CHECK(wb_idb_database_new(bench->rig.io, bench->cache, &name, 5, &test_site, &test_title, &bench->database) == WB_IDB_OK);
}

/* Frees the bench. */
static void
bench_stop(
	struct bench *bench)
{
	settle(bench);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	if (bench->memory == 0) {
		wb_idb_leaf_cache_close(bench->cache);
		rig_close(&bench->rig);
	}
}

/* Runs what the database and the queue do by themselves. */
static void
settle(
	struct bench *bench)
{
	uint32_t wait;
	unsigned round;

	if (bench->memory != 0)
		return;
	for (round = 0; round < 100000U; round++) {
		rig_settle(&bench->rig);
		if (bench->database->checkpoint == NULL && bench->database->upgrade == NULL)
			return;
		wait = wb_idb_database_wait_ms(bench->database);
		if (wait > 50U)
			return;
		bench->rig.now_ms += wait;
		wb_idb_database_run(bench->database);
	}
	CHECK(0);
}

/* The done of a commit. */
static void
commit_done(
	void *context,
	enum wb_idb_result result)
{
	struct answer *answer;

	answer = context;
	answer->told++;
	answer->result = result;
}

/* Commits a transaction, which must succeed. */
static void
commit(
	struct bench *bench,
	struct wb_idb_transaction *transaction)
{
	static struct answer answer;

	memset(&answer, 0, sizeof(answer));
	wb_idb_transaction_commit(transaction, commit_done, &answer);
	settle(bench);
	CHECK(answer.told == 1);
	CHECK(answer.result == WB_IDB_OK);
}

/* Aborts a transaction and lets its V records go. */
static void
abort_now(
	struct bench *bench,
	struct wb_idb_transaction *transaction)
{
	wb_idb_transaction_abort(transaction);
	settle(bench);
}

/* Opens a transaction that must open. */
static struct wb_idb_transaction *
open_write(
	struct bench *bench,
	int write)
{
	struct wb_idb_transaction *transaction;

	transaction = NULL;
	CHECK(wb_idb_transaction_open(bench->database, write, &transaction) == WB_IDB_OK);
	return transaction;
}

/* Opens a change of version to the next version. */
static struct wb_idb_transaction *
open_change(
	struct bench *bench)
{
	struct wb_idb_transaction *transaction;

	transaction = NULL;
	bench->version = bench->database->manifest.version + 1U;
	CHECK(wb_idb_upgrade_open(bench->database, bench->version, &transaction) == WB_IDB_OK);
	return transaction;
}

/* A request of a kind on a store. */
static struct wb_idb_request *
request_of(
	int kind,
	uint32_t store)
{
	struct wb_idb_request *request;

	ALLOC_PAUSE();
	request = wb_idb_request_new(kind);
	ALLOC_RESUME();
	CHECK(request != NULL);
	request->number = 7;
	request->connection = 3;
	request->transaction = 5;
	request->store = store;
	return request;
}

/* Does a request until it tells no more, copies how it went and frees it. */
static struct done
perform(
	struct wb_idb_transaction *transaction,
	struct wb_idb_request *request)
{
	struct wb_idb_request_run run;
	struct wb_idb_key_reader reader;
	struct wb_idb_key_token token;
	struct wb_idb_record *record;
	struct wb_idb_answer *answer;
	struct done done;

	memset(&done, 0, sizeof(done));
	done.key = NAN;
	memset(&run, 0, sizeof(run));
	answer = wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);

	for (;;) {
		wb_idb_request_write(transaction, request, &run, answer, &done.outcome);
		if (done.outcome.more == 0 || done.steps > 100000U)
			break;
		done.steps++;
	}

	done.failure = answer->failure;
	done.records = answer->records.count;
	if (done.records != 0) {
		record = wb_vector_at(&answer->records, 0);
		done.shown = record->shown_key.length != 0;
		CHECK(answer->bytes == record->key.length + record->shown_key.length);
		wb_idb_key_reader_init(&reader, record->key.data, record->key.length, 0);
		ALLOC_PAUSE();
		CHECK(wb_idb_key_reader_next(&reader, &token) == 0);
		if (token.kind == WB_IDB_KEY_NUMBER)
			done.key = token.number;
		wb_idb_key_reader_release(&reader);
		ALLOC_RESUME();
	}

	wb_idb_answer_free(answer);
	wb_buffer_release(&run.after);
	wb_idb_request_free(request);
	return done;
}

/* Does a request that takes nothing but a store and an index. */
static struct done
perform_kind(
	struct wb_idb_transaction *transaction,
	int kind,
	uint32_t store,
	uint32_t index)
{
	struct wb_idb_request *request;

	request = request_of(kind, store);
	request->index = index;
	return perform(transaction, request);
}

/* A put of the value {u: u}, with a string of length units when length is not 0. */
static struct wb_idb_request *
put_request(
	uint32_t store,
	uint32_t u,
	size_t length)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_PUT, store);
	ALLOC_PAUSE();
	make_value(&request->value, u, length);
	ALLOC_RESUME();
	return request;
}

/* The bytes of a number key into key, and into original when it is -0. */
static void
set_number(
	struct wb_buffer *key,
	struct wb_buffer *original,
	double number)
{
	struct wb_idb_key_writer writer;

	ALLOC_PAUSE();
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_number(&writer, number) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(key, writer.key.data, writer.key.length) == 0);
	if (writer.minus_zero != 0 && original != NULL)
		CHECK(wb_buffer_append(original, writer.original.data, writer.original.length) == 0);
	wb_idb_key_writer_release(&writer);
	ALLOC_RESUME();
}

/* Puts {u: u} with a generated key. */
static struct done
put_generated(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t u)
{
	struct wb_idb_request *request;

	request = put_request(store, u, 0);
	request->generate = 1;
	request->inject = 1;
	return perform(transaction, request);
}

/* Puts (or adds) {u: u} under a number key. */
static struct done
put_number_key(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	double number,
	uint32_t u,
	int add)
{
	struct wb_idb_request *request;

	request = put_request(store, u, 0);
	request->add = add;
	set_number(&request->key, &request->original, number);
	return perform(transaction, request);
}

/* Puts {u: u} under a string key. */
static struct done
put_string_key(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	const char *text,
	uint32_t u)
{
	struct wb_idb_request *request;
	struct wb_idb_key_writer writer;
	struct wb_units units;

	request = put_request(store, u, 0);
	units_of(&units, text);
	ALLOC_PAUSE();
	wb_idb_key_writer_begin(&writer);
	CHECK(wb_idb_key_writer_string(&writer, units.data, units.length) == 0);
	CHECK(wb_idb_key_writer_end(&writer) == 0);
	CHECK(wb_buffer_append(&request->key, writer.key.data, writer.key.length) == 0);
	wb_idb_key_writer_release(&writer);
	wb_units_release(&units);
	ALLOC_RESUME();
	return perform(transaction, request);
}

/* UTF-16 units of an ASCII text. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	size_t i;

	ALLOC_PAUSE();
	wb_units_init(units);
	for (i = 0; i < strlen(text); i++) {
		unit = (uint16_t)text[i];
		CHECK(wb_units_append(units, &unit, 1) == 0);
	}
	ALLOC_RESUME();
}

/* A key path of one string, or none for NULL; the request frees it. */
static void
path_of(
	struct wb_idb_manifest_path *path,
	const char *text)
{
	struct wb_units units;

	path->kind = WB_IDB_PATH_NONE;
	if (text == NULL)
		return;
	path->kind = WB_IDB_PATH_ONE;
	units_of(&units, text);
	ALLOC_PAUSE();
	CHECK(wb_vector_push(&path->strings, &units) == 0);
	ALLOC_RESUME();
}

/* Makes a store by a request. */
static struct done
new_store(
	struct wb_idb_transaction *transaction,
	uint32_t id,
	const char *name,
	const char *path,
	int auto_increment)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_STORE_NEW, 0);
	request->id = id;
	request->auto_increment = auto_increment;
	units_of(&request->name, name);
	path_of(&request->path, path);
	return perform(transaction, request);
}

/* Makes an index by a request. */
static struct done
new_index(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t id,
	const char *name,
	const char *path,
	int unique)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_INDEX_NEW, store);
	request->id = id;
	request->unique = unique;
	units_of(&request->name, name);
	path_of(&request->path, path);
	return perform(transaction, request);
}

/* The test database at version 1, made by requests. */
static void
setup(
	struct bench *bench,
	int memory)
{
	struct wb_idb_transaction *change;
	struct done done;

	bench_start(bench, memory);
	change = open_change(bench);
	done = new_store(change, STORE_S, "s", "id", 1);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = new_index(change, STORE_S, INDEX_U, "u", "u", 1);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = new_store(change, STORE_K, "k", NULL, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	commit(bench, change);
}

/* Appends a string item to a value. */
static void
value_string(
	struct wb_buffer *out,
	const uint16_t *units,
	size_t length)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;

	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* Appends a short ASCII string item to a value. */
static void
value_text(
	struct wb_buffer *out,
	const char *text)
{
	uint16_t units[8];
	size_t i;

	for (i = 0; i < strlen(text); i++)
		units[i] = (uint16_t)text[i];
	value_string(out, units, strlen(text));
}

/* Appends a number item to a value. */
static void
value_number(
	struct wb_buffer *out,
	double number)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;

	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_NUMBER;
	item.number = number;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* The value {u: u}, or {u: u, s: a string of length units}. */
static void
make_value(
	struct wb_buffer *out,
	uint32_t u,
	size_t length)
{
	static uint16_t units[LONG_LENGTH];
	struct wb_idb_value_writer writer;
	size_t i;

	CHECK(wb_idb_value_begin(&writer, out) == 0);
	value_text(out, "o");
	value_number(out, length == 0 ? 1.0 : 2.0);
	value_text(out, "u");
	value_text(out, "d");
	value_number(out, (double)u);
	if (length == 0)
		return;
	CHECK(length <= LONG_LENGTH);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	value_text(out, "s");
	value_text(out, "s");
	value_string(out, units, length);
}

/* The items of one tree as the transaction sees it. */
static uint64_t
tree_count(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	uint32_t tree,
	uint32_t index)
{
	struct wb_idb_tree view;

	wb_idb_transaction_tree(transaction, store, tree, index, &view);
	return wb_idb_tree_count(&view);
}

/* Whether a number key is in a store. */
static int
has_key(
	struct wb_idb_transaction *transaction,
	uint32_t store,
	double number)
{
	struct wb_idb_tree view;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	int present;

	wb_buffer_init(&key);
	set_number(&key, NULL, number);
	memset(&seen, 0, sizeof(seen));
	present = 0;
	wb_idb_transaction_tree(transaction, store, WB_IDB_TREE_DATA, 0, &view);
	ALLOC_PAUSE();
	CHECK(wb_idb_tree_find(&view, key.data, key.length, &seen, &present) == WB_IDB_OK);
	wb_idb_seen_release(&seen);
	ALLOC_RESUME();
	wb_buffer_release(&key);
	return present;
}

/* The next number of a store's generator. */
static uint64_t
next_of(
	struct wb_idb_transaction *transaction,
	uint32_t store)
{
	return wb_idb_transaction_next_key(transaction, store);
}

#ifndef INDEXED_TEST_ALLOC_HOOK

/*
 * The numbers of the generator: 1, past 10.5 to 11, and no number taken by a
 * refused put (Chromium: the put after a refused one takes 12); keys that are
 * not numbers past the generator leave it.
 */
static void
test_generator(
	int memory)
{
	struct wb_idb_transaction *transaction;
	struct bench bench;
	struct done done;

	setup(&bench, memory);
	transaction = open_write(&bench, 1);

	done = put_generated(transaction, STORE_S, 1);
	CHECK(done.outcome.result == WB_IDB_OK && done.records == 1 && done.key == 1.0);
	done = put_number_key(transaction, STORE_S, 10.5, 2, 1);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == 10.5);
	done = put_generated(transaction, STORE_S, 3);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == 11.0);

	/* The unique index refuses u 1 again; the number stays free. */
	done = put_generated(transaction, STORE_S, 1);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	CHECK(done.failure == WB_IDB_FAILURE_CONSTRAINT);
	CHECK(done.records == 0 && done.outcome.fatal == 0 && done.outcome.lost == 0);
	CHECK(next_of(transaction, STORE_S) == 12);
	done = put_generated(transaction, STORE_S, 9);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == 12.0);
	CHECK(next_of(transaction, STORE_S) == 13);

	/* An add of a key that is there, and a number past the generator that is refused. */
	done = put_number_key(transaction, STORE_S, 11.0, 100, 1);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	done = put_number_key(transaction, STORE_S, 100.0, 1, 0);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	CHECK(next_of(transaction, STORE_S) == 13);

	/* Negative numbers, strings and numbers below the next leave it. */
	done = put_number_key(transaction, STORE_S, -5.0, 101, 0);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == -5.0);
	done = put_string_key(transaction, STORE_S, "x", 102);
	CHECK(done.outcome.result == WB_IDB_OK && done.records == 1);
	done = put_number_key(transaction, STORE_S, 12.7, 103, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == 13);
	done = put_number_key(transaction, STORE_S, 13.2, 104, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == 14);

	/* -0 is shown with its sign. */
	done = put_number_key(transaction, STORE_S, -0.0, 105, 0);
	CHECK(done.outcome.result == WB_IDB_OK && done.shown == 1);
	CHECK(next_of(transaction, STORE_S) == 14);

	/* Nine records went in; the refused ones did not. */
	CHECK(tree_count(transaction, STORE_S, WB_IDB_TREE_DATA, 0) == 9);
	CHECK(tree_count(transaction, STORE_S, WB_IDB_TREE_INDEX, INDEX_U) == 9);
	commit(&bench, transaction);

	/* What the commit kept: the generator at 14. */
	transaction = open_write(&bench, 1);
	CHECK(next_of(transaction, STORE_S) == 14);
	done = put_generated(transaction, STORE_S, 200);
	CHECK(done.key == 14.0);

	/* An abort takes the numbers back. */
	abort_now(&bench, transaction);
	transaction = open_write(&bench, 1);
	CHECK(next_of(transaction, STORE_S) == 14);
	abort_now(&bench, transaction);
	bench_stop(&bench);
}

/* The numbers around 2^53, where the generator stops. */
static void
test_generator_edges(
	int memory)
{
	struct wb_idb_transaction *transaction;
	struct bench bench;
	struct done done;

	setup(&bench, memory);
	transaction = open_write(&bench, 1);
	done = put_number_key(transaction, STORE_S, GENERATOR_MAX - 1.0, 1, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740992));
	done = put_generated(transaction, STORE_S, 2);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == GENERATOR_MAX);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740993));
	done = put_generated(transaction, STORE_S, 3);
	CHECK(done.outcome.result == WB_IDB_EXISTS && done.failure == WB_IDB_FAILURE_CONSTRAINT);
	done = put_number_key(transaction, STORE_S, GENERATOR_MAX + 2.0, 4, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740993));
	done = put_number_key(transaction, STORE_S, 5.0, 5, 1);
	CHECK(done.outcome.result == WB_IDB_OK);
	commit(&bench, transaction);
	transaction = open_write(&bench, 1);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740993));
	done = put_generated(transaction, STORE_S, 6);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	abort_now(&bench, transaction);
	bench_stop(&bench);

	/* 2^53 itself given by the page, and the infinities. */
	setup(&bench, memory);
	transaction = open_write(&bench, 1);
	done = put_number_key(transaction, STORE_S, -INFINITY, 1, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == 1);
	done = put_number_key(transaction, STORE_S, GENERATOR_MAX, 2, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740993));
	done = put_generated(transaction, STORE_S, 3);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	abort_now(&bench, transaction);
	transaction = open_write(&bench, 1);
	done = put_number_key(transaction, STORE_S, INFINITY, 4, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(next_of(transaction, STORE_S) == UINT64_C(9007199254740993));
	abort_now(&bench, transaction);
	bench_stop(&bench);
}

/*
 * A put refused because the storage is full: the V records of an earlier put
 * of the transaction could not be written.  The generator does not move, and
 * the same put in a new transaction takes the same number.
 */
static void
test_full(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_request *request;
	struct bench bench;
	struct done done;

	setup(&bench, 0);
	transaction = open_write(&bench, 1);
	wb_crash_store_fail_always(bench.rig.store, ENOSPC);
	request = put_request(STORE_S, 1, LONG_LENGTH);
	request->generate = 1;
	done = perform(transaction, request);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == 1.0);
	rig_settle(&bench.rig);
	done = put_generated(transaction, STORE_S, 2);
	CHECK(done.outcome.result == WB_IDB_FULL);
	CHECK(done.failure == WB_IDB_FAILURE_QUOTA);
	CHECK(done.records == 0 && done.outcome.fatal == 0);
	CHECK(next_of(transaction, STORE_S) == 2);
	abort_now(&bench, transaction);
	wb_crash_store_fail_always(bench.rig.store, 0);
	settle(&bench);

	transaction = open_write(&bench, 1);
	done = put_generated(transaction, STORE_S, 2);
	CHECK(done.outcome.result == WB_IDB_OK && done.key == 1.0);
	commit(&bench, transaction);
	bench_stop(&bench);
}

/* Whether a range takes a key; NAN is no bound. */
static int
range_takes(
	double key,
	double lower,
	int lower_including,
	double upper,
	int upper_including)
{
	if (!isnan(lower)) {
		if (key < lower)
			return 0;
		if (key == lower && lower_including == 0)
			return 0;
	}
	if (!isnan(upper)) {
		if (key > upper)
			return 0;
		if (key == upper && upper_including == 0)
			return 0;
	}
	return 1;
}

/* Deletes of every shape of range, over records committed and records of the transaction. */
static void
test_delete(
	int memory)
{
	const double lowers[] = { NAN, -1.0, 0.0, 3.0, 3.5, 19.0, 25.0 };
	const double uppers[] = { NAN, -1.0, 0.0, 12.0, 12.5, 19.0, 25.0 };
	struct wb_idb_transaction *transaction;
	struct wb_idb_request *request;
	struct bench bench;
	struct done done;
	unsigned lower;
	unsigned upper;
	unsigned including;
	unsigned left;
	int lower_including;
	int upper_including;
	int gone;
	int k;

	setup(&bench, memory);
	transaction = open_write(&bench, 1);
	for (k = 0; k < 20; k += 2) {
		done = put_number_key(transaction, STORE_K, (double)k, (uint32_t)k, 0);
		CHECK(done.outcome.result == WB_IDB_OK);
	}
	commit(&bench, transaction);

	for (lower = 0; lower < sizeof(lowers) / sizeof(lowers[0]); lower++) {
		for (upper = 0; upper < sizeof(uppers) / sizeof(uppers[0]); upper++) {
			for (including = 0; including < 4U; including++) {
				lower_including = (including & 1U) != 0;
				upper_including = (including & 2U) != 0;
				transaction = open_write(&bench, 1);
				for (k = 1; k < 20; k += 2) {
					done = put_number_key(transaction, STORE_K, (double)k, (uint32_t)k, 0);
					CHECK(done.outcome.result == WB_IDB_OK);
				}
				request = request_of(WB_IDB_REQUEST_DELETE, STORE_K);
				if (!isnan(lowers[lower]))
					set_number(&request->lower, NULL, lowers[lower]);
				if (!isnan(uppers[upper]))
					set_number(&request->upper, NULL, uppers[upper]);
				request->lower_including = lower_including;
				request->upper_including = upper_including;
				done = perform(transaction, request);
				CHECK(done.outcome.result == WB_IDB_OK && done.records == 0);

				left = 0;
				for (k = 0; k < 20; k++) {
					gone = range_takes((double)k, lowers[lower], lower_including, uppers[upper], upper_including);
					CHECK(has_key(transaction, STORE_K, (double)k) == !gone);
					if (!gone)
						left++;
				}
				CHECK(tree_count(transaction, STORE_K, WB_IDB_TREE_DATA, 0) == left);
				abort_now(&bench, transaction);
			}
		}
	}

	/* A clear empties the records and indexes and keeps the generator. */
	transaction = open_write(&bench, 1);
	done = put_generated(transaction, STORE_S, 1);
	done = put_generated(transaction, STORE_S, 2);
	done = perform_kind(transaction, WB_IDB_REQUEST_CLEAR, STORE_S, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	CHECK(tree_count(transaction, STORE_S, WB_IDB_TREE_DATA, 0) == 0);
	CHECK(tree_count(transaction, STORE_S, WB_IDB_TREE_INDEX, INDEX_U) == 0);
	CHECK(next_of(transaction, STORE_S) == 3);
	abort_now(&bench, transaction);
	bench_stop(&bench);
}

/* An index made over 5000 records takes several steps; a unique one they break is refused. */
static void
test_index_build(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *change;
	const struct wb_idb_manifest_store *store;
	struct bench bench;
	struct done done;
	uint32_t i;

	setup(&bench, 0);
	transaction = open_write(&bench, 1);
	for (i = 0; i < BUILD_RECORDS; i++) {
		done = put_number_key(transaction, STORE_K, (double)i, i % BUILD_VALUES, 1);
		CHECK(done.outcome.result == WB_IDB_OK);
	}
	commit(&bench, transaction);

	change = open_change(&bench);
	done = new_index(change, STORE_K, 2, "byu", "u", 0);
	CHECK(done.outcome.result == WB_IDB_OK && done.outcome.fatal == 0);
	CHECK(done.steps >= 4 && done.steps <= 100000U);
	CHECK(tree_count(change, STORE_K, WB_IDB_TREE_INDEX, 2) == BUILD_RECORDS);
	commit(&bench, change);

	change = open_change(&bench);
	done = new_index(change, STORE_K, 3, "once", "u", 1);
	CHECK(done.outcome.result == WB_IDB_EXISTS);
	CHECK(done.failure == WB_IDB_FAILURE_CONSTRAINT);
	CHECK(done.outcome.fatal == 1 && done.outcome.more == 0);
	abort_now(&bench, change);
	store = wb_idb_manifest_find_store(&bench.database->manifest, STORE_K);
	CHECK(store != NULL && store->indexes.count == 1);

	transaction = open_write(&bench, 0);
	CHECK(tree_count(transaction, STORE_K, WB_IDB_TREE_INDEX, 2) == BUILD_RECORDS);
	abort_now(&bench, transaction);
	bench_stop(&bench);
}

/* The other changes of the shape: rename and remove of stores and indexes. */
static void
test_shapes(
	int memory)
{
	struct wb_idb_transaction *change;
	struct wb_idb_request *request;
	const struct wb_idb_manifest_store *store;
	struct bench bench;
	struct done done;

	setup(&bench, memory);
	change = open_change(&bench);
	done = new_store(change, 3, "t", NULL, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = new_index(change, 3, 2, "a", "a", 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = new_index(change, 3, 3, "b", "b", 0);
	CHECK(done.outcome.result == WB_IDB_OK);

	request = request_of(WB_IDB_REQUEST_STORE_RENAME, 3);
	units_of(&request->name, "t2");
	done = perform(change, request);
	CHECK(done.outcome.result == WB_IDB_OK);
	request = request_of(WB_IDB_REQUEST_INDEX_RENAME, 3);
	request->index = 2;
	units_of(&request->name, "a2");
	done = perform(change, request);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = perform_kind(change, WB_IDB_REQUEST_INDEX_REMOVE, 3, 3);
	CHECK(done.outcome.result == WB_IDB_OK);
	done = perform_kind(change, WB_IDB_REQUEST_STORE_REMOVE, STORE_K, 0);
	CHECK(done.outcome.result == WB_IDB_OK);
	commit(&bench, change);

	CHECK(wb_idb_manifest_find_store(&bench.database->manifest, STORE_K) == NULL);
	store = wb_idb_manifest_find_store(&bench.database->manifest, 3);
	CHECK(store != NULL && store->name.length == 2 && store->indexes.count == 1);
	CHECK(store != NULL && wb_idb_manifest_find_index(store, 2) != NULL);
	bench_stop(&bench);
}

/* What is refused changes nothing. */
static void
test_refusals(void)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_transaction *change;
	const struct wb_idb_manifest *shape;
	struct bench bench;
	struct done done;
	size_t stores;

	setup(&bench, 0);

	/* Ids other than the next ones, and a name that is taken. */
	change = open_change(&bench);
	done = new_store(change, 4, "t", NULL, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.failure == WB_IDB_FAILURE_UNKNOWN);
	CHECK(done.outcome.fatal == 1);
	done = new_index(change, STORE_K, 5, "a", "a", 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 1);
	shape = wb_idb_transaction_shape(change);
	CHECK(shape->stores.count == 2 && shape->next_store == 3 && shape->next_index == 2);
	done = new_store(change, 3, "s", NULL, 0);
	CHECK(done.outcome.result == WB_IDB_EXISTS && done.failure == WB_IDB_FAILURE_CONSTRAINT);
	CHECK(done.outcome.fatal == 1);
	abort_now(&bench, change);

	/* A transaction that only reads changes nothing. */
	transaction = open_write(&bench, 0);
	done = put_number_key(transaction, STORE_K, 1.0, 1, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 0 && done.records == 0);
	done = put_generated(transaction, STORE_S, 1);
	CHECK(done.outcome.result == WB_IDB_FAILED);
	done = perform_kind(transaction, WB_IDB_REQUEST_CLEAR, STORE_K, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED);
	done = perform_kind(transaction, WB_IDB_REQUEST_DELETE, STORE_K, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED);
	CHECK(next_of(transaction, STORE_S) == 1);
	abort_now(&bench, transaction);

	/* The shape changes only in a change of version. */
	transaction = open_write(&bench, 1);
	stores = wb_idb_transaction_shape(transaction)->stores.count;
	done = new_store(transaction, 3, "t", NULL, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 1);
	done = new_index(transaction, STORE_K, 2, "a", "a", 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 1);
	done = perform_kind(transaction, WB_IDB_REQUEST_STORE_REMOVE, STORE_K, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 1);
	CHECK(wb_idb_transaction_shape(transaction)->stores.count == stores);

	/* A generated key of a store that makes none, a store that is not there, a read. */
	done = put_generated(transaction, STORE_K, 1);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.records == 0);
	CHECK(next_of(transaction, STORE_K) == 1);
	done = put_number_key(transaction, 99, 1.0, 1, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED);
	done = perform_kind(transaction, WB_IDB_REQUEST_GET, STORE_K, 0);
	CHECK(done.outcome.result == WB_IDB_FAILED && done.outcome.fatal == 0);
	CHECK(tree_count(transaction, STORE_K, WB_IDB_TREE_DATA, 0) == 0);
	abort_now(&bench, transaction);
	bench_stop(&bench);
}

/* The requests and answers themselves. */
static void
test_messages(void)
{
	static const uint16_t four[] = { 'p', 'a', 't', 'h' };
	struct wb_idb_database_info info;
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_idb_answer *spare;
	struct wb_idb_record *record;
	struct wb_units units;
	unsigned expected;
	unsigned count;
	uint32_t id;
	int kind;
	int i;

	/* The answers each kind comes with. */
	for (kind = WB_IDB_REQUEST_OPEN; kind <= WB_IDB_REQUEST_INDEX_RENAME; kind++) {
		expected = 1;
		if (kind == WB_IDB_REQUEST_OPEN)
			expected = 6;
		if (kind == WB_IDB_REQUEST_DELETE_DATABASE)
			expected = 2;
		if (kind == WB_IDB_REQUEST_CLOSE || kind == WB_IDB_REQUEST_TOLD ||
		    kind == WB_IDB_REQUEST_COMMIT || kind == WB_IDB_REQUEST_ABORT)
			expected = 0;
		request = wb_idb_request_new(kind);
		CHECK(request != NULL && request->kind == kind);
		count = 0;
		for (spare = request->spare; spare != NULL; spare = spare->next)
			count++;
		CHECK(count == expected);
		wb_idb_request_free(request);
	}

	/* A spare answer takes the request's numbers; none is left after the last. */
	request = request_of(WB_IDB_REQUEST_DELETE_DATABASE, 0);
	answer = wb_idb_request_answer(request, WB_IDB_ANSWER_BLOCKED);
	CHECK(answer != NULL && answer->kind == WB_IDB_ANSWER_BLOCKED);
	CHECK(answer != NULL && answer->number == 7 && answer->connection == 3 && answer->transaction == 5);
	wb_idb_answer_free(answer);
	answer = wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT);
	wb_idb_answer_free(answer);
	CHECK(wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT) == NULL);
	wb_idb_request_free(request);

	/* The bytes a waiting request counts: 256, the buffers, names and scope. */
	request = wb_idb_request_new(WB_IDB_REQUEST_BEGIN);
	CHECK(wb_idb_request_bytes(request) == 256);
	CHECK(wb_buffer_append(&request->key, "0123456789", 10) == 0);
	CHECK(wb_buffer_append(&request->target_primary, "ab", 2) == 0);
	units_of(&request->name, "abc");
	id = 1;
	CHECK(wb_vector_push(&request->scope, &id) == 0);
	CHECK(wb_vector_push(&request->scope, &id) == 0);
	wb_units_init(&units);
	CHECK(wb_units_append(&units, four, 4) == 0);
	request->path.kind = WB_IDB_PATH_ONE;
	CHECK(wb_vector_push(&request->path.strings, &units) == 0);
	CHECK(wb_idb_request_bytes(request) == 256 + 10 + 2 + 6 + 8 + 8);
	wb_idb_request_free(request);
	wb_idb_request_free(NULL);

	/* An answer frees all it owns (the sanitizer looks for what stays). */
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	CHECK(answer != NULL);
	for (i = 0; i < 20; i++) {
		record = wb_idb_answer_record(answer);
		CHECK(record != NULL && record->key.length == 0 && record->inject == 0);
		CHECK(wb_buffer_append(&record->key, "k", 1) == 0);
		CHECK(wb_buffer_append(&record->value, "v", 1) == 0);
	}
	CHECK(answer->records.count == 20);
	memset(&info, 0, sizeof(info));
	units_of(&info.name, "d");
	CHECK(wb_vector_push(&answer->databases, &info) == 0);
	answer->shape = malloc(sizeof(*answer->shape));
	CHECK(answer->shape != NULL);
	wb_idb_manifest_init(answer->shape);
	CHECK(wb_buffer_append(&answer->site, TEST_SITE, strlen(TEST_SITE)) == 0);
	units_of(&answer->name, "d");
	wb_idb_answer_free(answer);
	wb_idb_answer_free(NULL);

	/* What each result of the store is told as. */
	CHECK(wb_idb_failure_of(WB_IDB_OK) == WB_IDB_FAILURE_NONE);
	CHECK(wb_idb_failure_of(WB_IDB_NO_MEMORY) == WB_IDB_FAILURE_UNKNOWN);
	CHECK(wb_idb_failure_of(WB_IDB_FULL) == WB_IDB_FAILURE_QUOTA);
	CHECK(wb_idb_failure_of(WB_IDB_FAILED) == WB_IDB_FAILURE_UNKNOWN);
	CHECK(wb_idb_failure_of(WB_IDB_STOPPED) == WB_IDB_FAILURE_UNKNOWN);
	CHECK(wb_idb_failure_of(WB_IDB_UNREADABLE) == WB_IDB_FAILURE_UNREADABLE);
	CHECK(wb_idb_failure_of(WB_IDB_LOST) == WB_IDB_FAILURE_UNKNOWN);
	CHECK(wb_idb_failure_of(WB_IDB_EXISTS) == WB_IDB_FAILURE_CONSTRAINT);
}

#else /* INDEXED_TEST_ALLOC_HOOK */

/* Every allocation of a new request or record failing gives NULL and leaks nothing. */
static void
test_alloc_messages(void)
{
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	size_t fail_at;
	size_t calls;
	size_t live;
	int kind;

	for (kind = WB_IDB_REQUEST_OPEN; kind <= WB_IDB_REQUEST_INDEX_RENAME; kind++) {
		for (fail_at = 1; fail_at < 100U; fail_at++) {
			live = alloc_live_now();
			alloc_arm(fail_at);
			request = wb_idb_request_new(kind);
			calls = alloc_disarm();
			if (calls >= fail_at)
				CHECK(request == NULL);
			else
				CHECK(request != NULL);
			wb_idb_request_free(request);
			CHECK(alloc_live_now() == live);
			if (calls < fail_at)
				break;
		}
	}

	live = alloc_live_now();
	answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
	alloc_arm(1);
	record = wb_idb_answer_record(answer);
	alloc_disarm();
	CHECK(record == NULL && answer->records.count == 0);
	wb_idb_answer_free(answer);
	CHECK(alloc_live_now() == live);
}

/* Every allocation of every case failing in turn. */
static void
test_alloc_requests(void)
{
	enum alloc_case which;
	size_t fail_at;
	unsigned failed;

	for (which = ALLOC_PUT_MEMORY; which < ALLOC_CASES; which++) {
		failed = test_failures;
		for (fail_at = 1; fail_at < 1000U; fail_at++) {
			if (alloc_request(which, fail_at) == 0 || test_failures != failed)
				break;
		}
		printf("case %d: %zu allocations tried\n", (int)which, fail_at - 1U);
		CHECK(fail_at > 1U && fail_at < 1000U);
	}
}

/*
 * Does one case with the fail_at-th allocation failing; gives 0 when the
 * request made fewer allocations.  A put that fails leaves the generator and
 * the records, and does the same when done again.
 */
static int
alloc_request(
	enum alloc_case which,
	size_t fail_at)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_request_outcome outcome;
	struct wb_idb_request_run run;
	struct wb_idb_request *request;
	struct wb_idb_answer *answer;
	struct bench bench;
	struct done done;
	uint64_t count;
	uint64_t next;
	size_t calls;
	size_t live;
	size_t records;
	int memory;
	uint32_t i;

	live = alloc_live_now();
	memory = which == ALLOC_PUT_MEMORY;
	setup(&bench, memory);

	/* A few records, committed, that the case meets. */
	transaction = open_write(&bench, 1);
	for (i = 0; i < 4U; i++) {
		done = put_number_key(transaction, STORE_K, (double)i, i, 0);
		CHECK(done.outcome.result == WB_IDB_OK);
	}
	done = put_generated(transaction, STORE_S, 1);
	CHECK(done.outcome.result == WB_IDB_OK);
	commit(&bench, transaction);

	if (which == ALLOC_STORE_NEW || which == ALLOC_INDEX_NEW)
		transaction = open_change(&bench);
	else
		transaction = open_write(&bench, 1);

	switch (which) {
	case ALLOC_STORE_NEW:
		request = request_of(WB_IDB_REQUEST_STORE_NEW, 0);
		request->id = 3;
		units_of(&request->name, "t");
		path_of(&request->path, "id");
		break;
	case ALLOC_INDEX_NEW:
		request = request_of(WB_IDB_REQUEST_INDEX_NEW, STORE_K);
		request->id = 2;
		units_of(&request->name, "byu");
		path_of(&request->path, "u");
		break;
	case ALLOC_DELETE:
		request = request_of(WB_IDB_REQUEST_DELETE, STORE_K);
		set_number(&request->lower, NULL, 1.0);
		request->lower_including = 1;
		break;
	default:
		request = put_request(STORE_S, 2, which == ALLOC_PUT_LONG ? LONG_LENGTH : 0);
		request->generate = 1;
		break;
	}
	ALLOC_PAUSE();
	answer = wb_idb_request_answer(request, WB_IDB_ANSWER_RESULT);
	ALLOC_RESUME();
	memset(&run, 0, sizeof(run));
	next = next_of(transaction, STORE_S);
	count = tree_count(transaction, STORE_K, WB_IDB_TREE_DATA, 0);

	alloc_arm(fail_at);
	do {
		wb_idb_request_write(transaction, request, &run, answer, &outcome);
	} while (outcome.more != 0);
	calls = alloc_disarm();

	records = answer->records.count;
	CHECK(outcome.result == WB_IDB_OK || outcome.result == WB_IDB_NO_MEMORY);
	if (calls < fail_at)
		CHECK(outcome.result == WB_IDB_OK);
	CHECK(answer->failure == (outcome.result == WB_IDB_OK ? WB_IDB_FAILURE_NONE : WB_IDB_FAILURE_UNKNOWN));
	if (which == ALLOC_PUT_MEMORY || which == ALLOC_PUT_DISK || which == ALLOC_PUT_LONG) {
		CHECK(outcome.fatal == 0);
		if (outcome.result == WB_IDB_OK) {
			CHECK(records == 1 && next_of(transaction, STORE_S) == next + 1U);
		} else {
			CHECK(records == 0 && next_of(transaction, STORE_S) == next);
			CHECK(tree_count(transaction, STORE_S, WB_IDB_TREE_DATA, 0) == 1);
		}
	}
	if (which == ALLOC_DELETE) {
		CHECK(outcome.fatal == 0);
		CHECK(tree_count(transaction, STORE_K, WB_IDB_TREE_DATA, 0) == (outcome.result == WB_IDB_OK ? 1U : count));
	}
	if ((which == ALLOC_STORE_NEW || which == ALLOC_INDEX_NEW) && outcome.result != WB_IDB_OK)
		CHECK(outcome.fatal == 1);

	/* The same put again takes the same number. */
	if (outcome.result != WB_IDB_OK &&
	    (which == ALLOC_PUT_MEMORY || which == ALLOC_PUT_DISK || which == ALLOC_PUT_LONG)) {
		wb_idb_request_write(transaction, request, &run, answer, &outcome);
		if (which == ALLOC_PUT_LONG && outcome.result != WB_IDB_OK) {
			/* The batch of V records may have failed for good: the transaction goes. */
			CHECK(next_of(transaction, STORE_S) == next);
		} else {
			CHECK(outcome.result == WB_IDB_OK && answer->records.count == 1);
			CHECK(next_of(transaction, STORE_S) == next + 1U);
		}
	}

	wb_idb_answer_free(answer);
	wb_buffer_release(&run.after);
	wb_idb_request_free(request);
	abort_now(&bench, transaction);
	bench_stop(&bench);
	CHECK(alloc_live_now() == live);

	/* Done when the request allocated less than the one to fail. */
	if (calls < fail_at)
		return 0;
	return 1;
}

/* Whether this allocation is the one to fail. */
static int
alloc_take(void)
{
	int fail;

	fail = 0;
	pthread_mutex_lock(&alloc_lock);
	if (alloc_armed != 0 && alloc_paused == 0 && pthread_equal(pthread_self(), alloc_engine)) {
		alloc_calls++;
		if (alloc_calls == alloc_fail_at)
			fail = 1;
	}
	pthread_mutex_unlock(&alloc_lock);
	return fail;
}

/* Keeps a live pointer. */
static void
alloc_note(
	void *ptr)
{
	size_t i;

	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);
	for (i = 0; i < ALLOC_LIVE_MAX; i++) {
		if (alloc_live[i] == NULL) {
			alloc_live[i] = ptr;
			alloc_live_count++;
			break;
		}
	}
	pthread_mutex_unlock(&alloc_lock);
}

/* Forgets a freed pointer. */
static void
alloc_forget(
	void *ptr)
{
	size_t i;

	if (ptr == NULL)
		return;
	pthread_mutex_lock(&alloc_lock);
	for (i = 0; i < ALLOC_LIVE_MAX; i++) {
		if (alloc_live[i] == ptr) {
			alloc_live[i] = NULL;
			alloc_live_count--;
			break;
		}
	}
	pthread_mutex_unlock(&alloc_lock);
}

/* The pointers alive now. */
static size_t
alloc_live_now(void)
{
	size_t count;

	pthread_mutex_lock(&alloc_lock);
	count = alloc_live_count;
	pthread_mutex_unlock(&alloc_lock);
	return count;
}

/* Starts counting the test thread's allocations; the fail_at-th fails. */
static void
alloc_arm(
	size_t fail_at)
{
	pthread_mutex_lock(&alloc_lock);
	alloc_engine = pthread_self();
	alloc_calls = 0;
	alloc_fail_at = fail_at;
	alloc_armed = 1;
	pthread_mutex_unlock(&alloc_lock);
}

/* Stops counting and gives the number counted. */
static size_t
alloc_disarm(void)
{
	size_t calls;

	pthread_mutex_lock(&alloc_lock);
	alloc_armed = 0;
	calls = alloc_calls;
	pthread_mutex_unlock(&alloc_lock);
	return calls;
}

void *
__wrap_malloc(
	size_t size)
{
	void *ptr;

	if (alloc_take() != 0)
		return NULL;
	ptr = __real_malloc(size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_calloc(
	size_t nmemb,
	size_t size)
{
	void *ptr;

	if (alloc_take() != 0)
		return NULL;
	ptr = __real_calloc(nmemb, size);
	alloc_note(ptr);
	return ptr;
}

void *
__wrap_realloc(
	void *ptr,
	size_t size)
{
	void *grown;

	if (alloc_take() != 0)
		return NULL;
	grown = __real_realloc(ptr, size);
	if (grown != NULL) {
		alloc_forget(ptr);
		alloc_note(grown);
	}
	return grown;
}

void
__wrap_free(
	void *ptr)
{
	alloc_forget(ptr);
	__real_free(ptr);
}

#endif /* INDEXED_TEST_ALLOC_HOOK */
