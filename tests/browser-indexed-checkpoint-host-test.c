/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of storage/indexed-checkpoint: checkpoints over the crash store
 * behind the real queue, with commits before, during and after them.  What
 * the database holds is compared with what the answers of the commits say it
 * must hold, and the records on the disk with what the manifest names: a
 * checkpoint removes only what nothing names any more, whatever fails and
 * wherever the power is cut.
 *
 * The database has two object stores: the first with a multiEntry index on
 * "m", the second without an index and with a key generator.  A record is made
 * of its key and a version number:
 * { m: [key, VERSION_BASE + version], p: a string }.  The length of the string
 * comes from the version: long ones (in V records) for multiples of five, long
 * ones kept inside the leaves from VERSION_BIG on, medium ones else.
 *
 * Built three times by tests/browser-indexed-checkpoint-host-test.sh: with ASan
 * and UBSan, with INDEXED_TEST_LARGE (no sanitizer, a database of 256 MiB),
 * and with INDEXED_TEST_ALLOC_HOOK and a wrapped allocator (every N-th
 * allocation of a checkpoint failing).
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
#include "storage/indexed-name.h"
#include "storage/indexed-transaction.h"
#include "storage/indexed-tree.h"
#include "storage/indexed-value.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The H and K of the database of the tests. */
#define TEST_H		0xaaU
#define TEST_K		0xbbU

/* The storage key of the database. */
#define TEST_SITE	"https://a.example"

/* The two stores; keys are numbers below KEYS_MAX. */
#define STORE_A		1U
#define STORE_B		2U
#define STORES		2U
#define KEYS_MAX	16384U

/* A version's key in the index, so that it meets no record's key. */
#define VERSION_BASE	100000000.0

/* The versions whose strings are long and kept inside the leaves. */
#define VERSION_BIG	1000000U

/* The lengths of the strings. */
#define BIG_LENGTH	32000U
#define LONG_LENGTH	40000U
#define MEDIUM_LENGTH	1500U

/* The keys of the random test, and its rounds. */
#define RANDOM_KEYS	160U
#define RANDOM_ROUNDS	400U

/* The records of the database whose one record is rewritten. */
#define REWRITE_RECORDS	10000U

/* The records of a chunk of the large database, its chunks, and its keys. */
#define LARGE_CHUNK	1024U
#define LARGE_CHUNKS	8U

/* The seeds of the power cuts while an M may be on the disk or the removals are not flushed. */
#define CUT_SEEDS	1000U

/* The kinds of change of one commit. */
enum op_kind {
	OP_PUT,
	OP_DELETE,
	OP_CLEAR,
	OP_NEXT
};

/* The failures of the checkpoint scenarios. */
enum failure {
	FAIL_STOP,		/* the power goes at the N-th change */
	FAIL_ONCE,		/* the N-th change fails */
	FAIL_LASTING,		/* every change from the N-th on fails until the commits are over */
	FAIL_PLACED		/* the N-th change happens and is told failed */
};

/* One change of a commit: keys key to upper for a delete, version the next key for OP_NEXT. */
struct op {
	enum op_kind kind;
	uint32_t store;
	uint32_t key;
	uint32_t upper;
	uint32_t version;
};

/* What the database holds: the version of each key, 0 for absent, and the generator. */
struct model {
	uint32_t version[STORES][KEYS_MAX];
	uint64_t next_key;
	uint32_t keys;		/* the keys checked: 1 to keys - 1 */
};

/* The bench: the rig, the cache and the database. */
struct bench {
	struct rig rig;
	struct wb_idb_leaf_cache *cache;
	struct wb_idb_database *database;
	size_t cache_limit;
};

/* The answer of one commit. */
struct answer {
	int told;
	enum wb_idb_result result;
};

/* The most records a check of the disk may be told to let stay. */
#define STAY_MAX	128U

/*
 * The records that may stay on the disk though nothing names them: those whose
 * removal failed (they go at the next open), and the values of a commit whose
 * log record may be on the disk (they go after a later record).
 */
struct stay {
	char names[STAY_MAX][WB_IDB_NAME_MAX];
	size_t count;
};

/* The records on the disk, as a check counts them. */
struct disk {
	const struct wb_idb_manifest *manifest;
	const struct stay *stay;	/* NULL: none may stay */
	size_t leaves;		/* D records the manifest names */
	size_t orphans;		/* D records it does not */
	size_t values;		/* V records of the values it names */
	size_t extra;		/* V records of other values */
	size_t old_logs;	/* L records before its first one */
	size_t logs;		/* the others */
};

static unsigned test_checks;
static unsigned test_failures;
static struct wb_buffer test_site;
static struct wb_units test_title;

#define CHECK(condition) test_check((condition), #condition, __LINE__)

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
static pthread_t alloc_engine;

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
static void test_checkpoint_alloc_failures(void);
#elif defined(INDEXED_TEST_LARGE)
static pthread_mutex_t large_lock = PTHREAD_MUTEX_INITIALIZER;
static int large_written;
static int large_error;

static void test_local_write_during_large(void);
static void large_done(void *context, int error);
static double now_seconds(void);
#else
static void test_random_checkpoints(void);
static void test_one_record_rewrite(void);
static void test_log_in_flight(void);
static void test_failure_scenarios(void);
static void scenario(int kind, size_t at, size_t *attempts);
static int failed_changes(struct bench *bench, int kind, size_t at, struct stay *stay);
static void stay_add(struct stay *stay, const char *name);
static void wait_told(struct bench *bench, const struct answer *answer);
static void check_values_there(struct bench *bench, const struct stay *stay);
static void test_placed_manifest(void);
static void test_stage_failures(void);
static void test_cut_manifest(void);
static void test_bad_leaf(void);
static void test_table_limit(void);
static void test_due(void);
static void prepare(struct bench *bench, struct model *model);
static uint32_t random_below(uint32_t limit);
static size_t count_leaves(const struct wb_idb_manifest_tree *tree, const struct wb_idb_manifest_tree *old);
static size_t removals_in_log(struct bench *bench);
#endif

static void test_check(int ok, const char *what, unsigned line);
static void number_key(struct wb_buffer *out, double number);
static void put_ascii(struct wb_buffer *out, const char *text);
static void put_number(struct wb_buffer *out, double number);
static size_t length_of(uint32_t version);
static void make_value(uint32_t key, uint32_t version, struct wb_buffer *out);
static void units_of(struct wb_units *units, const char *text);
static void build_manifest(struct wb_idb_manifest *manifest);
static void manifest_store(struct wb_idb_manifest *manifest, uint32_t id, const char *name, int with_index);
static void bench_start(struct bench *bench, size_t cache_limit);
static void bench_open_database(struct bench *bench);
static void bench_stop(struct bench *bench);
static void bench_restart(struct bench *bench, int cut);
static void model_start(struct model *model, uint32_t keys);
static void model_apply(struct model *model, const struct op *ops, size_t count);
static void commit_done(void *context, enum wb_idb_result result);
static void send(struct bench *bench, const struct op *ops, size_t count, struct answer *answer);
static void commit_now(struct bench *bench, struct model *model, const struct op *ops, size_t count);
static void send_range(struct bench *bench, uint32_t first, uint32_t last, uint32_t version, struct answer *answer);
static void model_range(struct model *model, uint32_t first, uint32_t last, uint32_t version);
static void commit_range(struct bench *bench, struct model *model, uint32_t first, uint32_t last, uint32_t version);
static int store_matches(struct bench *bench, uint32_t store, const struct model *model);
static int database_matches(struct bench *bench, const struct model *model);
static void check_model(struct bench *bench, const struct model *model);
static void check_disk(struct bench *bench, int strict);
static void check_disk_but(struct bench *bench, int strict, const struct stay *stay);
static int disk_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static int stays(const struct stay *stay, const char *name);
static size_t count_records(struct bench *bench, char kind);
static int count_record(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static int drive_rounds(struct bench *bench, unsigned rounds);
static void drive(struct bench *bench);
static void checkpoint_now(struct bench *bench);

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
	test_checkpoint_alloc_failures();
#elif defined(INDEXED_TEST_LARGE)
	test_local_write_during_large();
#else
	test_random_checkpoints();
	test_one_record_rewrite();
	test_log_in_flight();
	test_failure_scenarios();
	test_placed_manifest();
	test_stage_failures();
	test_cut_manifest();
	test_bad_leaf();
	test_table_limit();
	test_due();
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

/* Makes the key of a number into out. */
static void
number_key(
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

/* Appends an ASCII string item. */
static void
put_ascii(
	struct wb_buffer *out,
	const char *text)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t units[8];
	size_t length;
	size_t i;

	length = strlen(text);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)text[i];
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
}

/* Appends a number item. */
static void
put_number(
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

/* The length of the string of a version. */
static size_t
length_of(
	uint32_t version)
{
	if (version >= VERSION_BIG)
		return BIG_LENGTH;
	if (version % 5U == 0)
		return LONG_LENGTH;
	return MEDIUM_LENGTH;
}

/* The serialized record { m: [key, VERSION_BASE + version], p: a string }. */
static void
make_value(
	uint32_t key,
	uint32_t version,
	struct wb_buffer *out)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	size_t length;
	size_t i;

	out->length = 0;
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	put_ascii(out, "o");
	put_number(out, 2.0);
	put_ascii(out, "m");
	put_ascii(out, "a");
	put_number(out, 2.0);
	put_ascii(out, "d");
	put_number(out, (double)key);
	put_ascii(out, "d");
	put_number(out, VERSION_BASE + (double)version);
	put_ascii(out, "p");
	put_ascii(out, "s");
	length = length_of(version);
	units = malloc(length * sizeof(*units));
	CHECK(units != NULL);
	if (units == NULL)
		return;
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + (i + version) % 26U);
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = units;
	item.length = length;
	writer.out = out;
	writer.items = 0;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	free(units);
}

/* UTF-16 units of an ASCII text. */
static void
units_of(
	struct wb_units *units,
	const char *text)
{
	uint16_t unit;
	size_t i;

	wb_units_init(units);
	for (i = 0; i < strlen(text); i++) {
		unit = (uint16_t)text[i];
		CHECK(wb_units_append(units, &unit, 1) == 0);
	}
}

/* The manifest of the test database: its two stores. */
static void
build_manifest(
	struct wb_idb_manifest *manifest)
{
	CHECK(wb_buffer_append(&manifest->site, TEST_SITE, strlen(TEST_SITE)) == 0);
	CHECK(wb_units_append(&manifest->name, test_title.data, test_title.length) == 0);
	manifest->k = TEST_K;
	manifest->made = 5;
	manifest->number = 1;
	manifest->generation = 1;
	manifest->version = 1;
	manifest->log_start = 1;
	manifest->log_before = 0x1234;
	manifest->next_leaf = 1;
	manifest->next_value = 1;
	manifest->next_store = 3;
	manifest->next_index = 2;
	manifest_store(manifest, STORE_A, "a", 1);
	manifest_store(manifest, STORE_B, "b", 0);
}

/* One object store of the manifest, with a multiEntry index on "m" or none. */
static void
manifest_store(
	struct wb_idb_manifest *manifest,
	uint32_t id,
	const char *name,
	int with_index)
{
	struct wb_idb_manifest_store store;
	struct wb_idb_manifest_index index;
	struct wb_units path;

	/* The store without an index makes its keys. */
	memset(&store, 0, sizeof(store));
	store.id = id;
	store.next_key = 1;
	store.auto_increment = with_index == 0;
	units_of(&store.name, name);
	wb_vector_init(&store.path.strings, sizeof(struct wb_units));
	wb_vector_init(&store.values, sizeof(struct wb_idb_manifest_value));
	wb_vector_init(&store.indexes, sizeof(struct wb_idb_manifest_index));
	wb_vector_init(&store.data.leaves, sizeof(struct wb_idb_manifest_leaf));
	wb_vector_init(&store.back.leaves, sizeof(struct wb_idb_manifest_leaf));

	if (with_index != 0) {
		memset(&index, 0, sizeof(index));
		index.id = 1;
		index.multi_entry = 1;
		units_of(&index.name, "i");
		index.path.kind = WB_IDB_PATH_ONE;
		wb_vector_init(&index.path.strings, sizeof(struct wb_units));
		units_of(&path, "m");
		CHECK(wb_vector_push(&index.path.strings, &path) == 0);
		wb_vector_init(&index.tree.leaves, sizeof(struct wb_idb_manifest_leaf));
		CHECK(wb_vector_push(&store.indexes, &index) == 0);
	}
	CHECK(wb_vector_push(&manifest->stores, &store) == 0);
}

/* A rig with the manifest of the database, opened with a cache of cache_limit bytes. */
static void
bench_start(
	struct bench *bench,
	size_t cache_limit)
{
	struct wb_idb_manifest manifest;
	struct wb_buffer record;
	struct wb_idb_name name;
	char text[WB_IDB_NAME_MAX];

	memset(bench, 0, sizeof(*bench));
	bench->cache_limit = cache_limit;
	CHECK(rig_open(&bench->rig) == 0);
	wb_idb_manifest_init(&manifest);
	build_manifest(&manifest);
	wb_buffer_init(&record);
	CHECK(wb_idb_manifest_write(&manifest, &record) == 0);
	memset(&name, 0, sizeof(name));
	name.kind = 'b';
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	wb_idb_name_write(&name, text);
	CHECK(wb_crash_store_put(bench->rig.store, BROWSER_STORAGE_INDEXED, text, record.data, record.length) == 0);
	wb_buffer_release(&record);
	wb_idb_manifest_release(&manifest);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, cache_limit, &bench->cache) == WB_IDB_OK);
	bench_open_database(bench);
}

/* Opens the database of the bench. */
static void
bench_open_database(
	struct bench *bench)
{
	struct wb_idb_name name;
	int present;

	memset(&name, 0, sizeof(name));
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	present = 0;
	CHECK(wb_idb_database_open(bench->rig.io, bench->cache, &name, &test_site, &test_title, &bench->database, &present) == WB_IDB_OK);
	CHECK(present == 1);
	rig_settle(&bench->rig);
}

/* Frees the bench. */
static void
bench_stop(
	struct bench *bench)
{
	rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	wb_idb_leaf_cache_close(bench->cache);
	rig_close(&bench->rig);
}

/* Starts the engine again over the same records, the power cut first with cut. */
static void
bench_restart(
	struct bench *bench,
	int cut)
{
	rig_settle(&bench->rig);
	wb_idb_database_free(bench->database);
	bench->database = NULL;
	wb_idb_leaf_cache_close(bench->cache);
	bench->cache = NULL;
	CHECK(rig_restart(&bench->rig, cut) == 0);
	CHECK(wb_idb_leaf_cache_open(bench->rig.io, bench->cache_limit, &bench->cache) == WB_IDB_OK);
	bench_open_database(bench);
}

/* An empty database whose first keys keys are checked. */
static void
model_start(
	struct model *model,
	uint32_t keys)
{
	memset(model, 0, sizeof(*model));
	model->next_key = 1;
	model->keys = keys;
}

/* What the changes of a commit make of the database. */
static void
model_apply(
	struct model *model,
	const struct op *ops,
	size_t count)
{
	const struct op *op;
	uint32_t *version;
	uint32_t key;
	size_t i;

	for (i = 0; i < count; i++) {
		op = &ops[i];
		version = model->version[op->store - 1U];
		if (op->kind == OP_PUT)
			version[op->key] = op->version;
		if (op->kind == OP_DELETE) {
			for (key = op->key; key <= op->upper; key++)
				version[key] = 0;
		}
		if (op->kind == OP_CLEAR)
			memset(version, 0, sizeof(model->version[0]));
		if (op->kind == OP_NEXT)
			model->next_key = op->version;
	}
}

/* Records the answer of a commit. */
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

/* Commits the changes in one transaction without waiting for the answer. */
static void
send(
	struct bench *bench,
	const struct op *ops,
	size_t count,
	struct answer *answer)
{
	struct wb_idb_transaction *transaction;
	struct wb_idb_put put;
	struct wb_idb_range range;
	struct wb_buffer key;
	struct wb_buffer upper;
	struct wb_buffer value;
	const struct op *op;
	enum wb_idb_result result;
	size_t i;

	memset(answer, 0, sizeof(*answer));
	transaction = NULL;
	CHECK(wb_idb_transaction_open(bench->database, 1, &transaction) == WB_IDB_OK);
	if (transaction == NULL)
		return;
	wb_buffer_init(&value);
	for (i = 0; i < count; i++) {
		op = &ops[i];
		if (op->kind == OP_PUT) {
			number_key(&key, (double)op->key);
			make_value(op->key, op->version, &value);
			memset(&put, 0, sizeof(put));
			put.store = op->store;
			put.key = key.data;
			put.key_length = key.length;
			put.value = value.data;
			put.length = value.length;
			result = wb_idb_transaction_put(transaction, &put);

			/* After the power went, the records it pretended to write are not there. */
			if (result != WB_IDB_OK)
				CHECK(wb_crash_store_stopped(bench->rig.store) != 0);
			wb_buffer_release(&key);
		}
		if (op->kind == OP_DELETE) {
			number_key(&key, (double)op->key);
			number_key(&upper, (double)op->upper);
			memset(&range, 0, sizeof(range));
			range.lower = key.data;
			range.lower_length = key.length;
			range.lower_including = 1;
			range.upper = upper.data;
			range.upper_length = upper.length;
			range.upper_including = 1;
			CHECK(wb_idb_transaction_delete(transaction, op->store, &range) == WB_IDB_OK);
			wb_buffer_release(&key);
			wb_buffer_release(&upper);
		}
		if (op->kind == OP_CLEAR)
			CHECK(wb_idb_transaction_clear(transaction, op->store) == WB_IDB_OK);
		if (op->kind == OP_NEXT)
			wb_idb_transaction_set_next_key(transaction, op->store, op->version);
	}
	wb_buffer_release(&value);
	wb_idb_transaction_commit(transaction, commit_done, answer);
}

/* Commits the changes, which must succeed, and applies them to the model. */
static void
commit_now(
	struct bench *bench,
	struct model *model,
	const struct op *ops,
	size_t count)
{
	struct answer answer;

	send(bench, ops, count, &answer);
	rig_settle(&bench->rig);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	model_apply(model, ops, count);
}

/* Commits puts of the keys first to last of the first store without waiting. */
static void
send_range(
	struct bench *bench,
	uint32_t first,
	uint32_t last,
	uint32_t version,
	struct answer *answer)
{
	struct op *ops;
	uint32_t i;
	uint32_t count;

	count = last - first + 1U;
	ops = malloc(count * sizeof(*ops));
	CHECK(ops != NULL);
	if (ops == NULL)
		return;
	for (i = 0; i < count; i++) {
		ops[i].kind = OP_PUT;
		ops[i].store = STORE_A;
		ops[i].key = first + i;
		ops[i].upper = 0;
		ops[i].version = version;
	}
	send(bench, ops, count, answer);
	free(ops);
}

/* What a commit of send_range makes of the database. */
static void
model_range(
	struct model *model,
	uint32_t first,
	uint32_t last,
	uint32_t version)
{
	uint32_t key;

	for (key = first; key <= last; key++)
		model->version[0][key] = version;
}

/* Commits puts of the keys first to last of the first store, which must succeed. */
static void
commit_range(
	struct bench *bench,
	struct model *model,
	uint32_t first,
	uint32_t last,
	uint32_t version)
{
	struct answer answer;

	send_range(bench, first, last, version, &answer);
	rig_settle(&bench->rig);
	CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
	model_range(model, first, last, version);
}

/* Whether one store holds exactly the records of the model, values and index items included. */
static int
store_matches(
	struct bench *bench,
	uint32_t store,
	const struct model *model)
{
	struct wb_idb_tree data;
	struct wb_idb_tree back;
	struct wb_idb_tree index;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_buffer number;
	struct wb_buffer expected;
	struct wb_buffer bytes;
	uint32_t version;
	uint32_t at;
	uint64_t count;
	uint32_t i;
	int present;
	int same;

	wb_idb_database_tree(bench->database, NULL, store, WB_IDB_TREE_DATA, 0, &data);
	wb_idb_database_tree(bench->database, NULL, store, WB_IDB_TREE_BACK, 0, &back);
	if (store == STORE_A)
		wb_idb_database_tree(bench->database, NULL, store, WB_IDB_TREE_INDEX, 1, &index);
	memset(&seen, 0, sizeof(seen));
	wb_buffer_init(&expected);
	wb_buffer_init(&bytes);
	count = 0;
	same = 1;
	for (at = 1; at < model->keys && same != 0; at++) {
		number_key(&key, (double)at);
		version = model->version[store - 1U][at];
		present = 0;
		if (wb_idb_tree_find(&data, key.data, key.length, &seen, &present) != WB_IDB_OK)
			same = 0;
		if (same != 0 && present != (version != 0))
			same = 0;
		if (same != 0 && present != 0) {
			count++;
			make_value(at, version, &expected);
			bytes.length = 0;
			if (seen.outside != 0) {
				if (wb_idb_tree_value(&data, &seen, &bytes) != WB_IDB_OK)
					same = 0;
			} else {
				CHECK(wb_buffer_append(&bytes, seen.payload.data, seen.payload.length) == 0);
			}
			if (bytes.length != expected.length || memcmp(bytes.data, expected.data, bytes.length) != 0)
				same = 0;
		}

		/* The index items of the key and of the version. */
		for (i = 0; store == STORE_A && same != 0 && present != 0 && i < 2U; i++) {
			number_key(&number, i == 0 ? (double)at : VERSION_BASE + (double)version);
			CHECK(wb_buffer_append(&number, key.data, key.length) == 0);
			present = 0;
			if (wb_idb_tree_find(&index, number.data, number.length, &seen, &present) != WB_IDB_OK || present != 1)
				same = 0;
			wb_buffer_release(&number);
		}
		wb_buffer_release(&key);
	}
	if (same != 0 && wb_idb_tree_count(&data) != count)
		same = 0;
	if (same != 0 && store == STORE_A && (wb_idb_tree_count(&back) != count || wb_idb_tree_count(&index) != count * 2U))
		same = 0;
	wb_idb_seen_release(&seen);
	wb_buffer_release(&expected);
	wb_buffer_release(&bytes);
	return same;
}

/* Whether the database holds exactly the model, its generator included. */
static int
database_matches(
	struct bench *bench,
	const struct model *model)
{
	struct wb_idb_transaction *transaction;
	uint64_t next;

	if (store_matches(bench, STORE_A, model) == 0)
		return 0;
	if (store_matches(bench, STORE_B, model) == 0)
		return 0;
	transaction = NULL;
	if (wb_idb_transaction_open(bench->database, 0, &transaction) != WB_IDB_OK)
		return 0;
	next = wb_idb_transaction_next_key(transaction, STORE_B);
	wb_idb_transaction_abort(transaction);
	return next == model->next_key;
}

/* Checks that the database holds exactly the model. */
static void
check_model(
	struct bench *bench,
	const struct model *model)
{
	CHECK(store_matches(bench, STORE_A, model) == 1);
	CHECK(store_matches(bench, STORE_B, model) == 1);
	CHECK(database_matches(bench, model) == 1);
}

/*
 * The records on the disk against the manifest there: every leaf and value it
 * names, no other leaf, no log record before its first one.  Strict, after a
 * checkpoint with no commit since: no log record and no other value either.
 */
static void
check_disk(
	struct bench *bench,
	int strict)
{
	check_disk_but(bench, strict, NULL);
}

/* As check_disk, letting the records of stay be there though nothing names them. */
static void
check_disk_but(
	struct bench *bench,
	int strict,
	const struct stay *stay)
{
	struct wb_idb_manifest manifest;
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_value *value;
	struct wb_idb_name name;
	struct disk disk;
	char text[WB_IDB_NAME_MAX];
	unsigned char *bytes;
	size_t length;
	size_t leaves;
	size_t parts;
	size_t i;
	size_t n;
	int found;

	rig_settle(&bench->rig);
	memset(&name, 0, sizeof(name));
	name.kind = 'b';
	name.h = TEST_H;
	name.k = TEST_K;
	name.database = 1;
	wb_idb_name_write(&name, text);
	bytes = NULL;
	length = 0;
	found = 0;
	CHECK(wb_crash_store_get(bench->rig.store, BROWSER_STORAGE_INDEXED, text, &bytes, &length, &found) == 0);
	CHECK(found == 1);
	wb_idb_manifest_init(&manifest);
	CHECK(wb_idb_manifest_read(bytes, length, &manifest) == 0);
	free(bytes);
	CHECK(manifest.generation == bench->database->manifest.generation);
	CHECK(manifest.log_start == bench->database->manifest.log_start);

	/* What it names. */
	leaves = 0;
	parts = 0;
	for (i = 0; i < manifest.stores.count; i++) {
		store = wb_vector_at(&manifest.stores, i);
		leaves += store->data.leaves.count + store->back.leaves.count;
		for (n = 0; n < store->indexes.count; n++) {
			index = wb_vector_at(&store->indexes, n);
			leaves += index->tree.leaves.count;
		}
		for (n = 0; n < store->values.count; n++) {
			value = wb_vector_at(&store->values, n);
			parts += (size_t)((value->length + WB_IDB_VALUE_PART - 1U) / WB_IDB_VALUE_PART);
		}
	}

	/* What is there. */
	memset(&disk, 0, sizeof(disk));
	disk.manifest = &manifest;
	disk.stay = stay;
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, disk_record, &disk) == 0);
	CHECK(disk.orphans == 0);
	CHECK(disk.leaves == leaves);
	CHECK(disk.values == parts);
	CHECK(disk.old_logs == 0);
	if (strict != 0) {
		CHECK(disk.extra == 0);
		CHECK(disk.logs == 0);
	}
	wb_idb_manifest_release(&manifest);
}

/* Whether a record is one that may stay. */
static int
stays(
	const struct stay *stay,
	const char *name)
{
	size_t i;

	if (stay == NULL)
		return 0;
	for (i = 0; i < stay->count; i++) {
		if (strcmp(stay->names[i], name) == 0)
			return 1;
	}
	return 0;
}

/* Sorts one record of the disk into the counts. */
static int
disk_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_tree *tree;
	const struct wb_idb_manifest_leaf *leaf;
	const struct wb_idb_manifest_value *value;
	struct wb_idb_name name;
	struct disk *disk;
	size_t i;
	size_t n;
	size_t t;
	int named;

	(void)space;
	(void)bytes;
	(void)length;
	disk = context;
	if (wb_idb_name_read(key, &name) != 0 || name.database != 1U)
		return 0;
	if (name.kind == 'a') {
		if (stays(disk->stay, key) != 0)
			return 0;
		if (name.number < disk->manifest->log_start)
			disk->old_logs++;
		else
			disk->logs++;
		return 0;
	}
	if (name.kind != 'd' && name.kind != 'e')
		return 0;

	/* Whether the manifest names it. */
	named = 0;
	for (i = 0; i < disk->manifest->stores.count && named == 0; i++) {
		store = wb_vector_at(&disk->manifest->stores, i);
		for (t = 0; t < 2U + store->indexes.count && name.kind == 'd'; t++) {
			tree = t == 0 ? &store->data : &store->back;
			if (t >= 2U) {
				index = wb_vector_at(&store->indexes, t - 2U);
				tree = &index->tree;
			}
			for (n = 0; n < tree->leaves.count; n++) {
				leaf = wb_vector_at(&tree->leaves, n);
				if (leaf->number == name.number)
					named = 1;
			}
		}
		for (n = 0; n < store->values.count && name.kind == 'e'; n++) {
			value = wb_vector_at(&store->values, n);
			if (value->number == name.number)
				named = 1;
		}
	}
	if (name.kind == 'd' && named != 0)
		disk->leaves++;
	if (name.kind == 'd' && named == 0 && stays(disk->stay, key) == 0)
		disk->orphans++;
	if (name.kind == 'e' && named != 0)
		disk->values++;
	if (name.kind == 'e' && named == 0 && stays(disk->stay, key) == 0)
		disk->extra++;
	return 0;
}

/* The records of one kind on the disk. */
static size_t
count_records(
	struct bench *bench,
	char kind)
{
	struct {
		char kind;
		size_t count;
	} counted;

	rig_settle(&bench->rig);
	counted.kind = kind;
	counted.count = 0;
	CHECK(wb_crash_store_foreach(bench->rig.store, BROWSER_STORAGE_INDEXED, count_record, &counted) == 0);
	return counted.count;
}

/* Counts a record of the kind asked for. */
static int
count_record(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct {
		char kind;
		size_t count;
	} *counted;

	(void)space;
	(void)bytes;
	(void)length;
	counted = context;
	if (key[0] == counted->kind)
		counted->count++;
	return 0;
}

/* Runs the checkpoint until it ends, or for rounds; 1 when it ended. */
static int
drive_rounds(
	struct bench *bench,
	unsigned rounds)
{
	uint32_t wait;
	unsigned i;

	for (i = 0; i < rounds; i++) {
		rig_settle(&bench->rig);
		if (bench->database->checkpoint == NULL)
			return 1;
		wait = wb_idb_database_wait_ms(bench->database);
		if (wait != 0 && wait != UINT32_MAX)
			rig_advance(&bench->rig, wait);
		wb_idb_database_run(bench->database);
	}
	return 0;
}

/* Runs the checkpoint until it ends, which it must. */
static void
drive(
	struct bench *bench)
{
	CHECK(drive_rounds(bench, 10000U) == 1);
}

/* One whole checkpoint, which must take effect. */
static void
checkpoint_now(
	struct bench *bench)
{
	uint64_t generation;

	generation = bench->database->manifest.generation;
	wb_idb_checkpoint_start(bench->database);
	drive(bench);
	CHECK(bench->database->manifest.generation == generation + 1U);
}

#if !defined(INDEXED_TEST_ALLOC_HOOK) && !defined(INDEXED_TEST_LARGE)
/* The numbers of the random test, the same every run. */
static uint64_t test_seed = UINT64_C(0x2545f4914f6cdd1d);

static uint32_t
random_below(
	uint32_t limit)
{
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 7;
	test_seed ^= test_seed << 17;
	return (uint32_t)((test_seed >> 16) % limit);
}

/*
 * Commits of random changes with checkpoints started before, during and after
 * them, some right after a clear or after everything was deleted, some one
 * after another, and restarts.  The database always holds the model, and after
 * a checkpoint with nothing in flight the disk holds nothing but what M names.
 */
static void
test_random_checkpoints(void)
{
	static struct model model;
	struct op ops[8];
	struct answer first;
	struct answer second;
	struct op extra;
	struct bench bench;
	unsigned round;
	size_t count;
	size_t i;
	uint32_t version;
	uint32_t pick;
	int cleared;
	unsigned failed;
	unsigned checkpoints;
	unsigned restarts;
	unsigned beside;
	int overlap;

	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, RANDOM_KEYS);
	version = 0;
	checkpoints = 0;
	restarts = 0;
	beside = 0;
	failed = test_failures;
	for (round = 0; round < RANDOM_ROUNDS && test_failures == failed; round++) {
		/* The changes of one commit. */
		count = 1U + random_below(7);
		cleared = 0;
		for (i = 0; i < count; i++) {
			memset(&ops[i], 0, sizeof(ops[i]));
			ops[i].store = 1U + random_below(2);
			ops[i].key = 1U + random_below(RANDOM_KEYS - 1U);
			pick = random_below(100);
			ops[i].kind = OP_PUT;
			ops[i].version = ++version;
			if (pick >= 70U) {
				ops[i].kind = OP_DELETE;
				ops[i].upper = ops[i].key + random_below(20);
				if (ops[i].upper >= RANDOM_KEYS)
					ops[i].upper = RANDOM_KEYS - 1U;
			}
			if (pick >= 94U) {
				ops[i].kind = OP_CLEAR;
				cleared = 1;
			}
			if (pick >= 97U) {
				ops[i].kind = OP_NEXT;
				ops[i].store = STORE_B;
				ops[i].version = 1U + random_below(1000);
			}
		}

		/* Now and then everything goes. */
		if (random_below(40) == 0) {
			memset(ops, 0, 2U * sizeof(ops[0]));
			ops[0].kind = OP_CLEAR;
			ops[0].store = STORE_A;
			ops[1].kind = OP_CLEAR;
			ops[1].store = STORE_B;
			count = 2;
			cleared = 1;
		}
		send(&bench, ops, count, &first);
		model_apply(&model, ops, count);

		/* A checkpoint while the commit is written, or once it was. */
		pick = random_below(8);
		if (pick == 0 || (cleared != 0 && pick < 4U)) {
			wb_idb_checkpoint_start(bench.database);
			checkpoints++;
		}
		if (pick == 4U) {
			rig_settle(&bench.rig);
			wb_idb_checkpoint_start(bench.database);
			checkpoints++;
		}
		if (pick == 5U) {
			wb_storage_queue_flush(bench.rig.queue);
			wb_idb_io_pump(bench.rig.io);
			wb_idb_checkpoint_start(bench.database);
			checkpoints++;
		}

		/*
		 * A second commit that goes while the checkpoint does.  The order of
		 * the transactions, which the caller of the engine keeps: two that
		 * write one store do not run at once, so on a store the first writes
		 * the second starts only after the first is told; on the other store it
		 * goes beside the first.
		 */
		memset(&extra, 0, sizeof(extra));
		extra.kind = OP_PUT;
		extra.store = 1U + random_below(2);
		extra.key = 1U + random_below(RANDOM_KEYS - 1U);
		extra.version = ++version;
		overlap = 0;
		for (i = 0; i < count; i++) {
			if (ops[i].store == extra.store)
				overlap = 1;
		}
		if (overlap != 0)
			wait_told(&bench, &first);
		if (first.told == 0)
			beside++;
		send(&bench, &extra, 1, &second);
		model_apply(&model, &extra, 1);
		rig_settle(&bench.rig);
		CHECK(first.told == 1 && first.result == WB_IDB_OK);
		CHECK(second.told == 1 && second.result == WB_IDB_OK);


		/* The checkpoint goes on, ends, or is followed by another at once. */
		pick = random_below(3);
		if (pick == 0) {
			drive(&bench);
		} else if (pick == 1U) {
			drive(&bench);
			checkpoint_now(&bench);
			check_disk(&bench, 1);
			checkpoints++;
		} else if (bench.database->checkpoint != NULL) {
			wb_idb_database_run(bench.database);
		}
		if (round % 7U == 0)
			check_model(&bench, &model);

		/* Now and then the engine starts again. */
		if (random_below(30) == 0) {
			drive(&bench);
			bench_restart(&bench, 0);
			check_model(&bench, &model);
			restarts++;
		}
	}
	drive(&bench);
	checkpoint_now(&bench);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_restart(&bench, 0);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_stop(&bench);
	CHECK(beside > 0);
	printf("random checkpoints: %u checkpoints, %u restarts, %u commits beside another\n", checkpoints, restarts, beside);
}

/* Pumps until a commit is told, leaving a checkpoint that runs where it is. */
static void
wait_told(
	struct bench *bench,
	const struct answer *answer)
{
	unsigned round;

	for (round = 0; round < 100000U && answer->told == 0; round++) {
		wb_storage_queue_flush(bench->rig.queue);
		wb_idb_io_pump(bench->rig.io);
	}
	CHECK(answer->told == 1);
}

/* The leaves of a tree that old does not list: the ones a checkpoint wrote. */
static size_t
count_leaves(
	const struct wb_idb_manifest_tree *tree,
	const struct wb_idb_manifest_tree *old)
{
	const struct wb_idb_manifest_leaf *leaf;
	const struct wb_idb_manifest_leaf *before;
	size_t count;
	size_t i;
	size_t n;
	int found;

	count = 0;
	for (i = 0; i < tree->leaves.count; i++) {
		leaf = wb_vector_at(&tree->leaves, i);
		found = 0;
		for (n = 0; n < old->leaves.count; n++) {
			before = wb_vector_at(&old->leaves, n);
			if (before->number == leaf->number)
				found = 1;
		}
		if (found == 0)
			count++;
	}
	return count;
}

/*
 * A database of 10,000 records: a checkpoint writes a few leaves a call, and
 * after one record is rewritten, one or two leaves a tree.
 */
static void
test_one_record_rewrite(void)
{
	static struct model model;
	struct wb_idb_manifest before;
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_store *old;
	const struct wb_idb_manifest_index *index;
	const struct wb_idb_manifest_index *old_index;
	struct bench bench;
	uint64_t next;
	uint32_t first;
	uint32_t last;
	size_t data;
	size_t back;
	size_t entries;
	unsigned calls;

	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, REWRITE_RECORDS + 1U);
	for (first = 1; first <= REWRITE_RECORDS; first += 2000U) {
		last = first + 1999U;
		commit_range(&bench, &model, first, last, 1);
	}

	/* The first checkpoint, call by call: no call writes more than its share. */
	calls = 0;
	next = bench.database->next_leaf;
	wb_idb_checkpoint_start(bench.database);
	CHECK(bench.database->next_leaf - next <= 9U);
	while (bench.database->checkpoint != NULL && calls < 1000U) {
		rig_settle(&bench.rig);
		if (bench.database->checkpoint == NULL)
			break;
		next = bench.database->next_leaf;
		wb_idb_database_run(bench.database);
		CHECK(bench.database->next_leaf - next <= 9U);
		calls++;
	}
	CHECK(bench.database->checkpoint == NULL);
	check_disk(&bench, 1);
	CHECK(count_records(&bench, 'd') > 16U);

	/* One record rewritten. */
	commit_range(&bench, &model, 5000, 5000, 2);
	wb_idb_manifest_init(&before);
	CHECK(wb_idb_manifest_copy(&bench.database->manifest, &before, 1) == 0);
	checkpoint_now(&bench);
	store = wb_vector_at(&bench.database->manifest.stores, 0);
	old = wb_vector_at(&before.stores, 0);
	index = wb_vector_at(&store->indexes, 0);
	old_index = wb_vector_at(&old->indexes, 0);
	data = count_leaves(&store->data, &old->data);
	back = count_leaves(&store->back, &old->back);
	entries = count_leaves(&index->tree, &old_index->tree);
	CHECK(data >= 1U && data <= 2U);
	CHECK(back >= 1U && back <= 2U);
	CHECK(entries >= 1U && entries <= 2U);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_restart(&bench, 0);
	check_model(&bench, &model);
	bench_stop(&bench);
	wb_idb_manifest_release(&before);
	printf("one record: %zu data, %zu back, %zu index leaves; %u calls\n", data, back, entries, calls);
}

/*
 * A log record still on its way when the changes are frozen is not part of the
 * checkpoint: its commit is there after the manifest and a power cut.  The
 * record is given to the queue before the freeze, without and with a value in
 * V records, or is made after it, once the V records are written.
 */
static void
test_log_in_flight(void)
{
	static struct model model;
	struct op op;
	struct answer answer;
	struct bench bench;
	uint64_t number;
	uint32_t version;
	unsigned which;
	int written;

	for (which = 0; which < 3U; which++) {
		version = which == 0 ? 3U : 5U;
		written = which < 2U;
		bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
		model_start(&model, 16);
		commit_range(&bench, &model, 1, 4, 1);
		wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, version);
		memset(&op, 0, sizeof(op));
		op.kind = OP_PUT;
		op.store = STORE_A;
		op.key = 9;
		op.version = version;
		number = bench.database->log_number;
		send(&bench, &op, 1, &answer);
		if (written != 0) {
			/* The V records land, and the pump gives the log record to the queue. */
			wb_storage_queue_flush(bench.rig.queue);
			wb_idb_io_pump(bench.rig.io);
			CHECK(bench.database->commits.writing != NULL);
		} else {
			CHECK(bench.database->commits.writing == NULL);
		}
		CHECK(answer.told == 0 && bench.database->log_number == number);
		wb_idb_checkpoint_start(bench.database);
		drive(&bench);
		rig_settle(&bench.rig);
		CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
		model_apply(&model, &op, 1);
		CHECK(bench.database->manifest.log_start == number + 1U);
		check_model(&bench, &model);
		bench_restart(&bench, 1);
		check_model(&bench, &model);
		bench_stop(&bench);
	}
}

/*
 * A database with a checkpoint behind it, its values long ones too, and
 * changes in its log the next checkpoint writes: deletions, rewrites that drop
 * values, new records.
 */
static void
prepare(
	struct bench *bench,
	struct model *model)
{
	struct op ops[32];
	size_t n;
	uint32_t i;

	bench_start(bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(model, 128);
	commit_range(bench, model, 1, 80, 3);
	commit_range(bench, model, 20, 30, 5);
	memset(ops, 0, sizeof(ops));
	for (i = 0; i < 8U; i++) {
		ops[i].kind = OP_PUT;
		ops[i].store = STORE_B;
		ops[i].key = 1U + i;
		ops[i].version = i == 3U ? 10U : 7U;
	}
	commit_now(bench, model, ops, 8);
	checkpoint_now(bench);

	/* What the next one writes. */
	memset(ops, 0, sizeof(ops));
	ops[0].kind = OP_DELETE;
	ops[0].store = STORE_A;
	ops[0].key = 40;
	ops[0].upper = 49;
	ops[1].kind = OP_DELETE;
	ops[1].store = STORE_A;
	ops[1].key = 20;
	ops[1].upper = 22;
	n = 2;
	for (i = 0; i < 6U; i++) {
		ops[n].kind = OP_PUT;
		ops[n].store = STORE_A;
		ops[n].key = 23U + i * 9U;
		ops[n].version = i % 2U == 0 ? 15U : 11U;
		n++;
	}
	ops[n].kind = OP_PUT;
	ops[n].store = STORE_A;
	ops[n].key = 90;
	ops[n].version = 20;
	n++;
	commit_now(bench, model, ops, n);
}

/*
 * A checkpoint with two commits during it and one failure at the N-th change
 * of the disk; then a checkpoint that must succeed, a restart.  Gives the
 * number of changes when attempts is not NULL (and fails nothing).
 */
static void
scenario(
	int kind,
	size_t at,
	size_t *attempts)
{
	static struct model prefix[3];
	static struct model told;
	static struct stay stay;
	struct op first[4];
	struct op second[3];
	struct answer answers[2];
	struct bench bench;
	size_t base;
	size_t i;
	size_t confirmed;
	size_t last;
	int matched;
	int kept;

	memset(first, 0, sizeof(first));
	first[0].kind = OP_PUT;
	first[0].store = STORE_A;
	first[0].key = 5;
	first[0].version = 25;
	first[1].kind = OP_PUT;
	first[1].store = STORE_A;
	first[1].key = 50;
	first[1].version = 3;
	first[2].kind = OP_DELETE;
	first[2].store = STORE_A;
	first[2].key = 60;
	first[2].upper = 70;
	first[3].kind = OP_NEXT;
	first[3].store = STORE_B;
	first[3].version = 1000;
	memset(second, 0, sizeof(second));
	second[0].kind = OP_CLEAR;
	second[0].store = STORE_B;
	second[1].kind = OP_PUT;
	second[1].store = STORE_B;
	second[1].key = 2;
	second[1].version = 30;
	second[2].kind = OP_PUT;
	second[2].store = STORE_A;
	second[2].key = 23;
	second[2].version = 35;

	prepare(&bench, &prefix[0]);
	prefix[1] = prefix[0];
	model_apply(&prefix[1], first, 4);
	prefix[2] = prefix[1];
	model_apply(&prefix[2], second, 3);
	wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, 7U + at);
	base = wb_crash_store_attempts(bench.rig.store);
	if (attempts == NULL && kind == FAIL_STOP)
		wb_crash_store_stop_at(bench.rig.store, base + at);
	if (attempts == NULL && kind == FAIL_ONCE)
		wb_crash_store_fail_at(bench.rig.store, base + at, 1, EIO);
	if (attempts == NULL && kind == FAIL_LASTING)
		wb_crash_store_fail_at(bench.rig.store, base + at, 100000, EIO);
	if (attempts == NULL && kind == FAIL_PLACED)
		wb_crash_store_fail_placed(bench.rig.store, base + at, EIO);

	wb_crash_store_enable_log(bench.rig.store, 1);

	/* The checkpoint, a commit before its leaves are done, another one after. */
	wb_idb_checkpoint_start(bench.database);
	send(&bench, first, 4, &answers[0]);
	wb_idb_database_run(bench.database);
	rig_settle(&bench.rig);
	CHECK(answers[0].told == 1);
	send(&bench, second, 3, &answers[1]);
	wb_idb_database_run(bench.database);
	(void)drive_rounds(&bench, 20U);
	rig_settle(&bench.rig);
	CHECK(answers[1].told == 1);
	if (attempts != NULL) {
		drive(&bench);
		*attempts = wb_crash_store_attempts(bench.rig.store) - base;
		check_model(&bench, &prefix[2]);
		bench_stop(&bench);
		return;
	}

	/* A power cut: the state after some of the commits, never fewer than were confirmed. */
	if (kind == FAIL_STOP) {
		confirmed = 0;
		for (i = 0; i < 2U; i++) {
			if (answers[i].result == WB_IDB_OK && wb_crash_store_stopped(bench.rig.store) == 0)
				confirmed = i + 1U;
		}
		bench_restart(&bench, 1);
		matched = 0;
		last = 0;
		for (i = confirmed; i < 3U && matched == 0; i++) {
			if (database_matches(&bench, &prefix[i]) != 0) {
				matched = 1;
				last = i;
			}
		}
		CHECK(matched == 1);
		checkpoint_now(&bench);
		check_disk(&bench, 1);
		check_model(&bench, &prefix[last]);
		commit_range(&bench, &prefix[last], 100, 100, 1);
		checkpoint_now(&bench);
		check_disk(&bench, 1);
		check_model(&bench, &prefix[last]);
		bench_stop(&bench);
		return;
	}

	/* What was told is what is seen; with the disk well again a checkpoint goes through. */
	told = prefix[0];
	if (answers[0].result == WB_IDB_OK)
		model_apply(&told, first, 4);
	if (answers[1].result == WB_IDB_OK)
		model_apply(&told, second, 3);
	kept = failed_changes(&bench, kind, at, &stay);
	wb_crash_store_enable_log(bench.rig.store, 0);
	check_model(&bench, &told);
	wb_crash_store_fail_at(bench.rig.store, 0, 0, 0);
	wb_crash_store_fail_placed(bench.rig.store, 0, 0);
	drive(&bench);
	rig_advance(&bench.rig, 600000U);
	checkpoint_now(&bench);
	check_disk_but(&bench, 1, &stay);
	check_model(&bench, &told);
	if (kept != 0 && answers[1].result != WB_IDB_OK)
		check_values_there(&bench, &stay);

	/* The values kept for a log record that may be on the disk go after a later one. */
	if (kept != 0 && (answers[0].result != WB_IDB_OK || answers[1].result != WB_IDB_OK)) {
		commit_range(&bench, &told, 101, 101, 1);
		checkpoint_now(&bench);
		check_disk(&bench, 1);
		check_model(&bench, &told);
	}
	/* What the cut brought back goes with the next write; then nothing is left. */
	bench_restart(&bench, 1);
	check_model(&bench, &told);
	commit_range(&bench, &told, 100, 100, 1);
	checkpoint_now(&bench);
	check_disk(&bench, 1);
	check_model(&bench, &told);
	bench_stop(&bench);
}

/*
 * Reads from the store's log what the failures of a scenario hit, and gives in
 * stay the records that may stay for it: the names whose removal failed, and,
 * when a log record was placed and told failed, the values written.  Returns 1
 * in that last case.
 */
static int
failed_changes(
	struct bench *bench,
	int kind,
	size_t at,
	struct stay *stay)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned space;
	size_t change;
	size_t i;
	char what;
	int failed;
	int kept;

	stay->count = 0;
	kept = 0;
	change = 0;
	for (i = 0; i < wb_crash_store_log_count(bench->rig.store); i++) {
		what = 0;
		if (wb_crash_store_log_entry(bench->rig.store, i, &what, &space, key, sizeof(key)) == 0)
			continue;
		if (what != 'W' && what != 'X')
			continue;
		failed = 0;
		if (kind == FAIL_ONCE && change == at)
			failed = 1;
		if (kind == FAIL_LASTING && change >= at)
			failed = 1;
		if (failed != 0 && what == 'X')
			stay_add(stay, key);
		if (kind == FAIL_PLACED && change == at && what == 'W' && key[0] == 'a')
			kept = 1;
		change++;
	}
	if (kept == 0)
		return 0;

	/* The values of the commit whose record was placed. */
	for (i = 0; i < wb_crash_store_log_count(bench->rig.store); i++) {
		what = 0;
		if (wb_crash_store_log_entry(bench->rig.store, i, &what, &space, key, sizeof(key)) == 0)
			continue;
		if (what == 'W' && key[0] == 'e')
			stay_add(stay, key);
	}
	return 1;
}

/*
 * Checks that every value of stay is on the disk: a log record that may be on
 * the disk must never name a value that is not there, and no later record has
 * taken its number yet.
 */
static void
check_values_there(
	struct bench *bench,
	const struct stay *stay)
{
	size_t values;
	size_t length;
	size_t i;
	int found;

	rig_settle(&bench->rig);
	values = 0;
	for (i = 0; i < stay->count; i++) {
		if (stay->names[i][0] != 'e')
			continue;
		values++;
		found = 0;
		length = 0;
		CHECK(wb_crash_store_get(bench->rig.store, BROWSER_STORAGE_INDEXED, stay->names[i], NULL, &length, &found) == 0);
		CHECK(found == 1);
	}
	CHECK(values > 0);
}

/* Adds a name to those that may stay. */
static void
stay_add(
	struct stay *stay,
	const char *name)
{
	CHECK(stay->count < STAY_MAX);
	if (stay->count >= STAY_MAX)
		return;
	snprintf(stay->names[stay->count], sizeof(stay->names[0]), "%s", name);
	stay->count++;
}

/* Each kind of failure at every change the checkpoint and its two commits make. */
static void
test_failure_scenarios(void)
{
	size_t attempts;
	size_t at;
	unsigned failed;
	int kind;

	scenario(FAIL_ONCE, 0, &attempts);
	CHECK(attempts >= 8U);
	for (kind = FAIL_STOP; kind <= FAIL_PLACED; kind++) {
		failed = test_failures;
		for (at = 0; at < attempts + 2U; at++) {
			scenario(kind, at, NULL);
			if (test_failures != failed) {
				printf("scenario %d failed at %zu\n", kind, at);
				break;
			}
		}
	}
	printf("failure scenarios: %zu changes\n", attempts);
}

/*
 * M happens and is told failed, five times: the same bytes are written again,
 * no leaf is made or removed, commits go on; once it succeeds the old records
 * go.
 */
static void
test_placed_manifest(void)
{
	static struct model model;
	struct bench bench;
	struct op op;
	size_t leaves;
	size_t base;
	uint64_t generation;
	uint32_t delay;
	uint32_t expected;
	unsigned i;

	prepare(&bench, &model);
	generation = bench.database->manifest.generation;
	wb_idb_checkpoint_start(bench.database);
	wb_storage_queue_flush(bench.rig.queue);
	base = wb_crash_store_attempts(bench.rig.store);
	wb_crash_store_fail_placed(bench.rig.store, base, EIO);
	rig_settle(&bench.rig);
	CHECK(bench.database->checkpoint != NULL);
	CHECK(bench.database->checkpoint_delay == 30000U);
	leaves = count_records(&bench, 'd');
	expected = 30000U;
	for (i = 0; i < 5U; i++) {
		memset(&op, 0, sizeof(op));
		op.kind = OP_PUT;
		op.store = STORE_A;
		op.key = 100U + i;
		op.version = 40U + i;
		commit_now(&bench, &model, &op, 1);
		delay = wb_idb_database_wait_ms(bench.database);
		CHECK(delay > 0 && delay <= expected);

		/* No other checkpoint starts while this M waits. */
		base = wb_crash_store_attempts(bench.rig.store);
		wb_idb_checkpoint_start(bench.database);
		rig_settle(&bench.rig);
		CHECK(wb_crash_store_attempts(bench.rig.store) == base);
		base = wb_crash_store_attempts(bench.rig.store);
		wb_crash_store_fail_placed(bench.rig.store, base, EIO);
		rig_advance(&bench.rig, delay);
		wb_idb_database_run(bench.database);
		rig_settle(&bench.rig);
		expected *= 2U;
		if (expected > 600000U)
			expected = 600000U;
		CHECK(bench.database->checkpoint_delay == expected);
		CHECK(wb_crash_store_attempts(bench.rig.store) == base + 1U);
		CHECK(count_records(&bench, 'd') == leaves);
		CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms + 10000000U, 1) == 0);
		check_model(&bench, &model);
	}
	CHECK(bench.database->manifest.generation == generation);

	/* The disk answers again: the old records go. */
	wb_crash_store_fail_placed(bench.rig.store, 0, 0);
	drive(&bench);
	CHECK(bench.database->manifest.generation == generation + 1U);
	CHECK(bench.database->checkpoint_delay == 0);
	check_disk(&bench, 0);
	check_model(&bench, &model);
	bench_restart(&bench, 1);
	check_model(&bench, &model);
	checkpoint_now(&bench);
	check_disk(&bench, 1);
	bench_stop(&bench);
}

/*
 * A leaf write that fails, and M that is not placed at all: the leaves of the
 * checkpoint go, the frozen changes come back, and the next one succeeds after
 * its delay.
 */
static void
test_stage_failures(void)
{
	static struct model model;
	struct bench bench;
	size_t leaves;
	size_t values;
	size_t logs;
	size_t base;
	uint64_t generation;
	int stage;

	for (stage = 0; stage < 2; stage++) {
		prepare(&bench, &model);
		generation = bench.database->manifest.generation;
		leaves = count_records(&bench, 'd');
		values = count_records(&bench, 'e');
		logs = count_records(&bench, 'a');
		base = wb_crash_store_attempts(bench.rig.store);
		if (stage == 0)
			wb_crash_store_fail_at(bench.rig.store, base + 1U, 1, EIO);
		wb_idb_checkpoint_start(bench.database);
		wb_storage_queue_flush(bench.rig.queue);
		if (stage == 1) {
			base = wb_crash_store_attempts(bench.rig.store);
			wb_crash_store_fail_at(bench.rig.store, base, 1, ENOSPC);
		}
		drive(&bench);
		CHECK(bench.database->manifest.generation == generation);
		CHECK(bench.database->checkpoint_delay == 30000U);
		CHECK(count_records(&bench, 'd') == leaves);
		CHECK(count_records(&bench, 'e') == values);
		CHECK(count_records(&bench, 'a') == logs);
		CHECK(bench.database->is_frozen == 0);
		check_model(&bench, &model);
		CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms, 1) == 0);
		rig_advance(&bench.rig, 30000U);
		checkpoint_now(&bench);
		CHECK(bench.database->checkpoint_delay == 0);
		check_disk(&bench, 1);
		check_model(&bench, &model);
		bench_restart(&bench, 0);
		check_model(&bench, &model);
		bench_stop(&bench);
	}
}

/*
 * The power cut with M happened but not flushed, or with the removals after a
 * checkpoint not flushed: each seed keeps a part of them.  After the open, a
 * commit, and a second cut, everything is there.
 */
static void
test_cut_manifest(void)
{
	static struct model model;
	struct op op;
	struct bench bench;
	size_t base;
	uint32_t seed;
	unsigned failed;

	failed = test_failures;
	for (seed = 0; seed < CUT_SEEDS && test_failures == failed; seed++) {
		bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
		model_start(&model, 32);
		commit_range(&bench, &model, 1, 12, 3);
		commit_range(&bench, &model, 3, 6, 5);
		checkpoint_now(&bench);
		commit_range(&bench, &model, 2, 4, 7);
		commit_range(&bench, &model, 14, 16, 10);
		wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, seed);
		if (seed % 2U == 0) {
			wb_idb_checkpoint_start(bench.database);
			wb_storage_queue_flush(bench.rig.queue);
			base = wb_crash_store_attempts(bench.rig.store);
			wb_crash_store_fail_placed(bench.rig.store, base, EIO);
			rig_settle(&bench.rig);
			CHECK(bench.database->checkpoint != NULL);
		} else {
			checkpoint_now(&bench);
		}
		bench_restart(&bench, 1);
		check_model(&bench, &model);
		wb_crash_store_cut_any(bench.rig.store, 1U << BROWSER_STORAGE_INDEXED, seed * 31U + 5U);
		memset(&op, 0, sizeof(op));
		op.kind = OP_PUT;
		op.store = STORE_A;
		op.key = 20;
		op.version = 9;
		commit_now(&bench, &model, &op, 1);
		bench_restart(&bench, 1);
		check_model(&bench, &model);
		bench_stop(&bench);
		if (test_failures != failed)
			printf("cut failed at seed %u\n", seed);
	}
}

/* The removals the store was asked for since its log was enabled. */
static size_t
removals_in_log(
	struct bench *bench)
{
	char key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned space;
	size_t count;
	size_t i;
	char kind;

	count = 0;
	for (i = 0; i < wb_crash_store_log_count(bench->rig.store); i++) {
		kind = 0;
		if (wb_crash_store_log_entry(bench->rig.store, i, &kind, &space, key, sizeof(key)) != 0 && kind == 'X')
			count++;
	}
	return count;
}

/*
 * An old leaf the checkpoint reads is damaged or cannot be read: the database
 * is lost or the checkpoint given up, and nothing is removed or replaced.
 */
static void
test_bad_leaf(void)
{
	static struct model model;
	const struct wb_idb_manifest_store *store;
	const struct wb_idb_manifest_leaf *leaf;
	struct wb_idb_tree data;
	struct wb_idb_seen seen;
	struct wb_buffer key;
	struct wb_idb_name name;
	struct bench bench;
	struct op op;
	char text[WB_IDB_NAME_MAX];
	size_t leaves;
	uint64_t generation;
	int present;
	int error;
	int kind;

	for (kind = 0; kind < 2; kind++) {
		error = kind == 0 ? EINVAL : EIO;
		bench_start(&bench, 1);
		model_start(&model, 256);
		commit_range(&bench, &model, 1, 200, 3);
		checkpoint_now(&bench);
		bench_restart(&bench, 0);
		memset(&op, 0, sizeof(op));
		op.kind = OP_PUT;
		op.store = STORE_A;
		op.key = 1;
		op.version = 4;
		commit_now(&bench, &model, &op, 1);

		/* Another leaf takes the only place of the cache. */
		wb_idb_database_tree(bench.database, NULL, STORE_A, WB_IDB_TREE_DATA, 0, &data);
		number_key(&key, 200.0);
		memset(&seen, 0, sizeof(seen));
		present = 0;
		CHECK(wb_idb_tree_find(&data, key.data, key.length, &seen, &present) == WB_IDB_OK && present == 1);
		wb_idb_seen_release(&seen);
		wb_buffer_release(&key);
		store = wb_vector_at(&bench.database->manifest.stores, 0);
		CHECK(store->data.leaves.count > 2U);
		leaf = wb_vector_at(&store->data.leaves, 0);
		memset(&name, 0, sizeof(name));
		name.kind = 'd';
		name.h = TEST_H;
		name.k = TEST_K;
		name.database = 1;
		name.number = leaf->number;
		wb_idb_name_write(&name, text);
		CHECK(wb_crash_store_read_fault(bench.rig.store, text, error, error == EIO ? 1U : 0U) == 0);
		generation = bench.database->manifest.generation;
		leaves = count_records(&bench, 'd');
		wb_crash_store_enable_log(bench.rig.store, 1);
		wb_idb_checkpoint_start(bench.database);
		drive(&bench);
		CHECK(bench.database->lost == (kind == 0 ? 1 : 0));
		CHECK(bench.database->manifest.generation == generation);
		CHECK(removals_in_log(&bench) == 0);
		CHECK(count_records(&bench, 'd') == leaves);
		wb_crash_store_enable_log(bench.rig.store, 0);
		wb_crash_store_read_faults_clear(bench.rig.store);
		if (kind == 1) {
			/* A read that failed is tried again only after a while. */
			rig_advance(&bench.rig, 60000U);
			check_model(&bench, &model);
			checkpoint_now(&bench);
			check_disk(&bench, 1);
			check_model(&bench, &model);
		} else {
			CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms + 1000000U, 1) == 0);
		}
		bench_stop(&bench);
	}
}

/*
 * The tables of the changes past their limit: a commit waits for a checkpoint,
 * is told FULL while none can make room, and passes once one succeeded; one
 * commit alone larger than the limit passes over empty tables.
 */
static void
test_table_limit(void)
{
	static struct model model;
	struct answer answer;
	struct bench bench;
	int failing;

	for (failing = 0; failing < 2; failing++) {
		bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
		model_start(&model, KEYS_MAX);
		model.keys = 2400;
		commit_range(&bench, &model, 1, 1600, VERSION_BIG);
		CHECK(wb_idb_changes_bytes(&bench.database->live) > WB_IDB_TABLE_BYTES_MAX / 2U);
		send_range(&bench, 1601, 2100, VERSION_BIG + 1U, &answer);
		rig_settle(&bench.rig);
		CHECK(answer.told == 0);
		CHECK(bench.database->held == 1);
		CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms, 0) == 1);
		CHECK(wb_idb_database_wait_ms(bench.database) == 0);
		if (failing != 0)
			wb_crash_store_fail_always(bench.rig.store, ENOSPC);
		wb_idb_checkpoint_start(bench.database);
		drive(&bench);
		rig_settle(&bench.rig);
		CHECK(answer.told == 1);
		CHECK(answer.result == (failing != 0 ? WB_IDB_FULL : WB_IDB_OK));
		if (failing != 0) {
			/* Still failing: the next one is told at once. */
			send_range(&bench, 1601, 2100, VERSION_BIG + 1U, &answer);
			rig_settle(&bench.rig);
			CHECK(answer.told == 1 && answer.result == WB_IDB_FULL);
			check_model(&bench, &model);

			/* The disk has room again: a checkpoint, then the commit passes. */
			wb_crash_store_fail_always(bench.rig.store, 0);
			rig_advance(&bench.rig, 600000U);
			checkpoint_now(&bench);
			send_range(&bench, 1601, 2100, VERSION_BIG + 1U, &answer);
			rig_settle(&bench.rig);
			CHECK(answer.told == 1 && answer.result == WB_IDB_OK);
		}
		model_range(&model, 1601, 2100, VERSION_BIG + 1U);
		check_model(&bench, &model);
		bench_restart(&bench, 0);
		check_model(&bench, &model);
		bench_stop(&bench);
	}

	/* One commit larger than the limit, the tables empty. */
	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, KEYS_MAX);
	model.keys = 2400;
	commit_range(&bench, &model, 1, 2200, VERSION_BIG);
	CHECK(wb_idb_changes_bytes(&bench.database->live) > WB_IDB_TABLE_BYTES_MAX);
	checkpoint_now(&bench);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_stop(&bench);
}

/* When a checkpoint is due, how the delay grows after failures, and how long to wait. */
static void
test_due(void)
{
	static const uint32_t delays[] = { 30000U, 60000U, 120000U, 240000U, 480000U, 600000U, 600000U };
	static struct model model;
	struct bench bench;
	uint64_t now;
	uint32_t i;

	/* A small log: never; 64 records once quiet or closing. */
	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, 1024);
	for (i = 1; i <= 63U; i++)
		commit_range(&bench, &model, i, i, 1);
	CHECK(wb_idb_checkpoint_due(bench.database, bench.rig.now_ms + 10000000U, 1) == 0);
	CHECK(wb_idb_database_wait_ms(bench.database) == UINT32_MAX);
	commit_range(&bench, &model, 64, 64, 1);
	now = bench.database->written_ms;
	CHECK(wb_idb_checkpoint_due(bench.database, now + 4999U, 0) == 0);
	CHECK(wb_idb_checkpoint_due(bench.database, now + 5000U, 0) == 1);
	CHECK(wb_idb_checkpoint_due(bench.database, now, 1) == 1);
	CHECK(wb_idb_database_wait_ms(bench.database) == (uint32_t)(now + 5000U - bench.rig.now_ms));

	/* 512 records: at once. */
	for (i = 65; i <= 511U; i++)
		commit_range(&bench, &model, i, i, 1);
	CHECK(wb_idb_checkpoint_due(bench.database, bench.database->written_ms, 0) == 0);
	commit_range(&bench, &model, 512, 512, 1);
	CHECK(wb_idb_checkpoint_due(bench.database, bench.database->written_ms, 0) == 1);
	CHECK(wb_idb_database_wait_ms(bench.database) == 0);

	/* Failures: 30 seconds, then twice as long, up to 10 minutes. */
	for (i = 0; i < 7U; i++) {
		wb_crash_store_fail_always(bench.rig.store, EIO);
		wb_idb_checkpoint_start(bench.database);
		drive(&bench);
		wb_crash_store_fail_always(bench.rig.store, 0);
		CHECK(bench.database->checkpoint_delay == delays[i]);
		now = bench.database->checkpoint_after;
		CHECK(now == bench.rig.now_ms + delays[i] || now + 50U >= bench.rig.now_ms + delays[i]);
		CHECK(wb_idb_checkpoint_due(bench.database, now - 1U, 1) == 0);
		CHECK(wb_idb_checkpoint_due(bench.database, now, 0) == 1);
		CHECK(wb_idb_database_wait_ms(bench.database) == (uint32_t)(now - bench.rig.now_ms));
		rig_advance(&bench.rig, delays[i]);
	}
	checkpoint_now(&bench);
	CHECK(bench.database->checkpoint_delay == 0);
	CHECK(bench.database->log_count == 0 && bench.database->log_bytes == 0);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_stop(&bench);

	/* 1 MiB once quiet, 8 MiB at once. */
	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, 512);
	commit_range(&bench, &model, 1, 40, VERSION_BIG);
	now = bench.database->written_ms;
	CHECK(wb_idb_checkpoint_due(bench.database, now, 0) == 0);
	CHECK(wb_idb_checkpoint_due(bench.database, now + 5000U, 0) == 1);
	commit_range(&bench, &model, 41, 300, VERSION_BIG);
	CHECK(wb_idb_checkpoint_due(bench.database, bench.database->written_ms, 0) == 1);
	bench_stop(&bench);
}
#endif

#ifdef INDEXED_TEST_LARGE
/* The seconds of a clock that only goes forward. */
static double
now_seconds(void)
{
	struct timespec spec;

	clock_gettime(CLOCK_MONOTONIC, &spec);
	return (double)spec.tv_sec + (double)spec.tv_nsec / 1e9;
}

/* Notes that the write of another space was done, on the queue's thread. */
static void
large_done(
	void *context,
	int error)
{
	(void)context;
	pthread_mutex_lock(&large_lock);
	large_written = 1;
	large_error = error;
	pthread_mutex_unlock(&large_lock);
}

/*
 * While a checkpoint rewrites a database of 256 MiB on a disk that takes time
 * for each change, a write of localStorage through the same queue is done
 * within a second.
 */
static void
test_local_write_during_large(void)
{
	static struct model model;
	static struct op ops[LARGE_CHUNK * LARGE_CHUNKS / 3U + 1U];
	struct bench bench;
	static const char local[] = "local";
	size_t count;
	uint32_t key;
	uint32_t i;
	double start;
	double elapsed;
	uint64_t generation;
	uint64_t first_leaf;
	size_t done;
	int written;

	bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
	model_start(&model, LARGE_CHUNK * LARGE_CHUNKS + 1U);
	for (i = 0; i < LARGE_CHUNKS; i++) {
		commit_range(&bench, &model, i * LARGE_CHUNK + 1U, (i + 1U) * LARGE_CHUNK, VERSION_BIG);
		checkpoint_now(&bench);
	}

	/* A delete in every leaf: all of the data is rewritten. */
	count = 0;
	for (key = 2; key <= LARGE_CHUNK * LARGE_CHUNKS; key += 3U) {
		memset(&ops[count], 0, sizeof(ops[count]));
		ops[count].kind = OP_DELETE;
		ops[count].store = STORE_A;
		ops[count].key = key;
		ops[count].upper = key;
		count++;
	}
	commit_now(&bench, &model, ops, count);
	generation = bench.database->manifest.generation;
	wb_crash_store_set_delay(bench.rig.store, 2000);
	done = wb_crash_store_completed(bench.rig.store);
	first_leaf = bench.database->next_leaf;
	wb_idb_checkpoint_start(bench.database);
	for (i = 0; i < 3U; i++) {
		wb_idb_io_pump(bench.rig.io);
		wb_idb_database_run(bench.database);
	}

	/*
	 * A leaf of the checkpoint is still on its way to the disk.  The queue
	 * does not grow long: each old leaf the checkpoint reads waits for the
	 * writes given before it.
	 */
	CHECK(bench.database->checkpoint != NULL);
	CHECK(wb_crash_store_completed(bench.rig.store) - done < bench.database->next_leaf - first_leaf);
	start = now_seconds();
	CHECK(wb_storage_queue_write_then(bench.rig.queue, BROWSER_STORAGE_LOCAL, "0123abcd", local, sizeof(local), large_done, NULL) == 0);
	written = 0;
	while (written == 0 && now_seconds() - start < 10.0) {
		usleep(200);
		pthread_mutex_lock(&large_lock);
		written = large_written;
		pthread_mutex_unlock(&large_lock);
	}
	elapsed = now_seconds() - start;
	CHECK(written == 1 && large_error == 0);
	CHECK(elapsed < 1.0);
	CHECK(bench.database->manifest.generation == generation);
	wb_crash_store_set_delay(bench.rig.store, 0);
	drive(&bench);
	CHECK(bench.database->manifest.generation == generation + 1U);
	check_disk(&bench, 1);
	check_model(&bench, &model);
	bench_stop(&bench);
	printf("local write during a large checkpoint: %.3f s\n", elapsed);
}
#endif

#ifdef INDEXED_TEST_ALLOC_HOOK
/*
 * A checkpoint with its N-th allocation failing: it is given up or takes
 * effect, the database holds the same, and after a restart nothing is left
 * that M does not name.
 */
static void
test_checkpoint_alloc_failures(void)
{
	static struct model model;
	struct op ops[6];
	struct bench bench;
	size_t fail_at;
	size_t calls;
	size_t live;
	unsigned succeeded;
	unsigned given;
	uint64_t generation;
	unsigned failed;

	memset(ops, 0, sizeof(ops));
	ops[0].kind = OP_PUT;
	ops[0].store = STORE_A;
	ops[0].key = 2;
	ops[0].version = 9;
	ops[1].kind = OP_PUT;
	ops[1].store = STORE_A;
	ops[1].key = 3;
	ops[1].version = 10;
	ops[2].kind = OP_DELETE;
	ops[2].store = STORE_A;
	ops[2].key = 4;
	ops[2].upper = 7;
	ops[3].kind = OP_CLEAR;
	ops[3].store = STORE_B;
	ops[4].kind = OP_PUT;
	ops[4].store = STORE_B;
	ops[4].key = 6;
	ops[4].version = 15;
	ops[5].kind = OP_NEXT;
	ops[5].store = STORE_B;
	ops[5].version = 77;
	succeeded = 0;
	given = 0;
	failed = test_failures;
	for (fail_at = 1; ; fail_at++) {
		live = alloc_live_now();
		bench_start(&bench, WB_IDB_LEAF_CACHE_BYTES);
		model_start(&model, 16);
		commit_range(&bench, &model, 1, 12, 5);
		commit_range(&bench, &model, 2, 3, 3);
		checkpoint_now(&bench);
		commit_now(&bench, &model, ops, 6);
		generation = bench.database->manifest.generation;
		alloc_arm(fail_at);
		wb_idb_checkpoint_start(bench.database);
		drive(&bench);
		calls = alloc_disarm();
		CHECK(bench.database->lost == 0);
		if (bench.database->manifest.generation == generation) {
			CHECK(calls >= fail_at);
			given++;
		} else {
			succeeded++;
		}
		check_model(&bench, &model);
		bench_restart(&bench, 0);
		check_model(&bench, &model);
		commit_range(&bench, &model, 9, 9, 11);
		check_disk(&bench, 0);
		checkpoint_now(&bench);
		check_disk(&bench, 1);
		check_model(&bench, &model);
		bench_stop(&bench);
		CHECK(alloc_live_now() == live);
		if (calls < fail_at || test_failures != failed)
			break;
	}
	printf("checkpoint: %zu allocation points, %u given up, %u done\n", fail_at - 1U, given, succeeded);
}

/* Allocation hooks: counting and failing only the test's thread while armed. */
static int
alloc_take(void)
{
	int fail;

	fail = 0;
	pthread_mutex_lock(&alloc_lock);
	if (alloc_armed != 0 && pthread_equal(pthread_self(), alloc_engine)) {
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

/* Starts counting the test thread's allocations; the fail_at-th fails (0: none). */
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
#endif
