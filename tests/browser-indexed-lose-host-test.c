/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests what the engine does when a database turns out damaged or the room
 * runs out: forcing the database shut (storage/indexed-door.c), making room
 * for a put refused for the limit of every site together and when the disk
 * is full (storage/indexed-session.c), the estimate and the notes, through
 * the engine's thread, over the crash store behind the real queue.
 *
 * The bench's clock stands still unless the test moves it.  The answers of one
 * window come in the order the engine gave them.
 *
 * Run by tests/browser-indexed-lose-host-test.sh; prints PASS when all pass.
 */

#include "tests/browser-indexed-engine-rig.h"

#include "storage/indexed-key.h"
#include "storage/indexed-site.h"
#include "storage/indexed-value.h"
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

/* The storage keys of the tests. */
#define KEY		"http://lose.test"
#define KEY_OLD		"http://old.test"

/* The number of a barrier, far above any the tests give. */
#define BARRIER		UINT64_C(900000)

/* The units of a string long enough to be a value record of its own. */
#define LONG_UNITS	40000U

/*
 * The long values the old site keeps (more than the ledger lets go by
 * unrecorded), and the units of one past a site's limit.
 */
#define OLD_VALUES	40U
#define HUGE_UNITS	600000U

/*
 * Enough commits for a checkpoint of a database that is not used, and two
 * halves neither of which is: together they are.
 */
#define COMMITS		70U
#define HALF_COMMITS	40U

/* The names of records a snapshot holds. */
#define NAMES_MAX	1024U
#define NAME_LENGTH	160U

/* The ids of the stores. */
#define STORE		1U
#define OTHER		2U

/* The names of the indexed space at one time. */
struct names {
	char text[NAMES_MAX][NAME_LENGTH];
	unsigned count;
};

/* The checks that failed (only the test's thread checks). */
static unsigned long check_failures;

/* The snapshots of the tests. */
static struct names names_before;
static struct names names_after;

static void check_failed(int line, const char *condition);
static void units_of(struct wb_units *units, const char *text);
static void key_of(struct wb_buffer *out, double number);
static void string_value(struct wb_buffer *out, size_t length);
static struct wb_idb_request *request_of(int kind, uint64_t number, uint64_t connection, uint64_t transaction);
static void send(struct engine_window *window, struct wb_idb_request *request);
static void send_open(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, const char *name, uint64_t version);
static void send_plain(struct engine_window *window, int kind, uint64_t connection, uint64_t transaction);
static void send_begin(struct engine_window *window, uint64_t transaction, uint64_t connection, uint32_t store, int write);
static void send_store_new(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, uint32_t id, const char *name, int auto_increment);
static void send_index_new(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, uint32_t id, const char *name);
static void send_put(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, uint32_t store, unsigned key, size_t length);
static void send_get(struct engine_window *window, uint64_t number, uint64_t connection, uint64_t transaction, uint32_t store, unsigned key);
static struct wb_idb_answer *take(struct engine_rig *rig, struct engine_window *window);
static int expect(struct engine_window *window, int kind, uint64_t number, int failure);
static int expect_upgrade(struct engine_window *window, uint64_t number, uint64_t from, uint64_t to);
static int expect_key(struct engine_window *window, uint64_t number, double key);
static int expect_closed(struct engine_window *window, uint64_t connection);
static void expect_aborted_and_closed(struct engine_window *window);
static void expect_later(struct engine_rig *rig, struct engine_window *window, int kind, uint64_t number, int failure);
static void quiet(struct engine_window *window);
static void estimate(struct engine_window *window, uint64_t number, uint64_t *usage, uint64_t *quota);
static int keep_name(void *context, unsigned space, const char *key, const unsigned char *bytes, size_t length);
static void snapshot(struct engine_rig *rig, struct names *names);
static int holds(const struct names *names, const char *name);
static unsigned count_of(const struct names *names, const char *prefix);
static void damage(struct engine_rig *rig, const char *prefix);
static void make_database(struct engine_window *window, const char *name, int two);
static void commit_puts(struct engine_window *window, uint64_t connection, unsigned count);
static void build_leaf(struct engine_rig *rig, const char *name, int two);
static void check_emptied(struct engine_window *window, const char *name);
static void test_lost_get(void);
static void test_lost_checkpoint(void);
static void test_lost_upgrade(void);
static void test_lost_commit(void);
static void test_lost_write(void);
static void test_lost_index(int committed);
static void test_lost_build(void);
static void test_room(void);
static void test_disk_full(void);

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
	test_lost_get();
	printf("lost in a get: done\n");
	test_lost_checkpoint();
	printf("lost in a checkpoint: done\n");
	test_lost_upgrade();
	printf("lost in a change of version: done\n");
	test_lost_commit();
	printf("lost during a commit: done\n");
	test_lost_write();
	printf("lost in a write: done\n");
	test_lost_index(0);
	test_lost_index(1);
	printf("lost in an index build: done\n");
	test_lost_build();
	printf("lost in writing a version: done\n");
	test_room();
	printf("room made: done\n");
	test_disk_full();
	printf("disk full: done\n");

	/* The result. */
	if (check_failures != 0) {
		printf("FAIL: %lu checks\n", check_failures);
		return 1;
	}
	printf("PASS\n");
	return 0;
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

/* Fills out with the serialized value of a string of length units. */
static void
string_value(
	struct wb_buffer *out,
	size_t length)
{
	struct wb_idb_value_writer writer;
	struct wb_idb_item item;
	uint16_t *units;
	uint16_t tag;
	size_t i;

	units = malloc(length * sizeof(*units));
	CHECK(units != NULL);
	for (i = 0; i < length; i++)
		units[i] = (uint16_t)('a' + i % 26U);
	wb_buffer_init(out);
	CHECK(wb_idb_value_begin(&writer, out) == 0);
	tag = 's';
	memset(&item, 0, sizeof(item));
	item.type = WB_IDB_ITEM_STRING;
	item.units = &tag;
	item.length = 1;
	CHECK(wb_idb_value_put(&writer, &item) == 0);
	item.units = units;
	item.length = length;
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

/* Begins a transaction of one store; its number is its transaction. */
static void
send_begin(
	struct engine_window *window,
	uint64_t transaction,
	uint64_t connection,
	uint32_t store,
	int write)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_BEGIN, transaction, connection, transaction);
	request->write = write;
	CHECK(wb_vector_push(&request->scope, &store) == 0);
	send(window, request);
}

/* Sends the making of a store with no key path. */
static void
send_store_new(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction,
	uint32_t id,
	const char *name,
	int auto_increment)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_STORE_NEW, number, connection, transaction);
	units_of(&request->name, name);
	request->id = id;
	request->path.kind = WB_IDB_PATH_NONE;
	request->auto_increment = auto_increment;
	send(window, request);
}

/* Sends the making of an index of the store STORE on the value itself. */
static void
send_index_new(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction,
	uint32_t id,
	const char *name)
{
	struct wb_idb_request *request;
	struct wb_units part;

	request = request_of(WB_IDB_REQUEST_INDEX_NEW, number, connection, transaction);
	units_of(&request->name, name);
	request->store = STORE;
	request->id = id;
	request->path.kind = WB_IDB_PATH_ONE;
	units_of(&part, "");
	CHECK(wb_vector_push(&request->path.strings, &part) == 0);
	send(window, request);
}

/* Puts a string of length units at a number key, or at a generated key (0). */
static void
send_put(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction,
	uint32_t store,
	unsigned key,
	size_t length)
{
	struct wb_idb_request *request;
	struct wb_buffer value;

	request = request_of(WB_IDB_REQUEST_PUT, number, connection, transaction);
	request->store = store;
	if (key == 0)
		request->generate = 1;
	else
		key_of(&request->key, (double)key);
	string_value(&value, length);
	CHECK(wb_buffer_append(&request->value, value.data, value.length) == 0);
	wb_buffer_release(&value);
	send(window, request);
}

/* Gets the record of a number key. */
static void
send_get(
	struct engine_window *window,
	uint64_t number,
	uint64_t connection,
	uint64_t transaction,
	uint32_t store,
	unsigned key)
{
	struct wb_idb_request *request;

	request = request_of(WB_IDB_REQUEST_GET, number, connection, transaction);
	request->store = store;
	key_of(&request->lower, (double)key);
	key_of(&request->upper, (double)key);
	request->lower_including = 1;
	request->upper_including = 1;
	send(window, request);
}

/*
 * The next answer of a window that is not a NOTE, moving the clock while it
 * waits, so that what is due by the clock happens; NULL when none came.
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
		if (answer != NULL && answer->kind != WB_IDB_ANSWER_NOTE)
			return answer;
		if (answer != NULL) {
			window->notes++;
			window->note = answer->note;
			wb_idb_answer_free(answer);
			continue;
		}
		engine_rig_advance(rig, 20);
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

/* Takes the next answer: the UPGRADE of an open. */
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
	    answer->failure == WB_IDB_FAILURE_NONE && answer->from == from && answer->to == to;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: the result of a put with this key. */
static int
expect_key(
	struct engine_window *window,
	uint64_t number,
	double key)
{
	struct wb_idb_answer *answer;
	struct wb_idb_record *record;
	struct wb_buffer expected;
	int good;
	int compared;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = 0;
	key_of(&expected, key);
	if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number &&
	    answer->failure == WB_IDB_FAILURE_NONE && answer->records.count == 1U) {
		record = wb_vector_at(&answer->records, 0);
		if (record->key.length == expected.length) {
			compared = memcmp(record->key.data, expected.data, expected.length);
			good = compared == 0;
		}
	}
	wb_buffer_release(&expected);
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the next answer: a connection was forced shut. */
static int
expect_closed(
	struct engine_window *window,
	uint64_t connection)
{
	struct wb_idb_answer *answer;
	int good;

	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;
	good = answer->kind == WB_IDB_ANSWER_CLOSED && answer->connection == connection;
	wb_idb_answer_free(answer);
	return good;
}

/* Takes the result of the open 1, aborted, and CLOSED for connection 1, in either order. */
static void
expect_aborted_and_closed(
	struct engine_window *window)
{
	struct wb_idb_answer *answer;
	int opened;
	int closed;
	unsigned i;

	opened = 0;
	closed = 0;
	for (i = 0; i < 2U; i++) {
		answer = engine_window_next(window);
		CHECK(answer != NULL);
		if (answer == NULL)
			break;
		if (answer->kind == WB_IDB_ANSWER_RESULT && answer->number == 1U && answer->failure == WB_IDB_FAILURE_ABORTED)
			opened++;
		if (answer->kind == WB_IDB_ANSWER_CLOSED && answer->connection == 1U)
			closed++;
		wb_idb_answer_free(answer);
	}
	CHECK(opened == 1 && closed == 1);
}

/* As expect, for what the clock brings. */
static void
expect_later(
	struct engine_rig *rig,
	struct engine_window *window,
	int kind,
	uint64_t number,
	int failure)
{
	struct wb_idb_answer *answer;

	answer = take(rig, window);
	CHECK(answer != NULL);
	if (answer == NULL)
		return;
	CHECK(answer->kind == kind && answer->number == number && answer->failure == failure);
	wb_idb_answer_free(answer);
}

/* Two round trips: what was sent before is handled, and no answer of the window is left. */
static void
quiet(
	struct engine_window *window)
{
	CHECK(engine_window_barrier(window, BARRIER));
	CHECK(engine_window_barrier(window, BARRIER + 1U));
}

/* What a window's storage key uses and may use. */
static void
estimate(
	struct engine_window *window,
	uint64_t number,
	uint64_t *usage,
	uint64_t *quota)
{
	struct wb_idb_answer *answer;

	*usage = 0;
	*quota = 0;
	CHECK(engine_window_send(window, WB_IDB_REQUEST_ESTIMATE, number) == 0);
	answer = engine_window_next(window);
	CHECK(answer != NULL);
	if (answer == NULL)
		return;
	CHECK(answer->kind == WB_IDB_ANSWER_RESULT && answer->number == number && answer->failure == WB_IDB_FAILURE_NONE);
	*usage = answer->from;
	*quota = answer->to;
	wb_idb_answer_free(answer);
}

/* Keeps the name of one record. */
static int
keep_name(
	void *context,
	unsigned space,
	const char *key,
	const unsigned char *bytes,
	size_t length)
{
	struct names *names;

	(void)space;
	(void)bytes;
	(void)length;
	names = context;
	CHECK(names->count < NAMES_MAX);
	if (names->count < NAMES_MAX) {
		snprintf(names->text[names->count], NAME_LENGTH, "%s", key);
		names->count++;
	}
	return 0;
}

/* Keeps the names of the records of the indexed space, once the queue is through. */
static void
snapshot(
	struct engine_rig *rig,
	struct names *names)
{
	wb_storage_queue_flush(rig->queue);
	names->count = 0;
	CHECK(wb_crash_store_foreach(rig->store, BROWSER_STORAGE_INDEXED, keep_name, names) == 0);
}

/* Tells whether a snapshot holds a name. */
static int
holds(
	const struct names *names,
	const char *name)
{
	unsigned i;
	int compared;

	for (i = 0; i < names->count; i++) {
		compared = strcmp(names->text[i], name);
		if (compared == 0)
			return 1;
	}
	return 0;
}

/* The names of a snapshot with a prefix. */
static unsigned
count_of(
	const struct names *names,
	const char *prefix)
{
	unsigned i;
	unsigned count;
	int compared;

	count = 0;
	for (i = 0; i < names->count; i++) {
		compared = strncmp(names->text[i], prefix, strlen(prefix));
		if (compared == 0)
			count++;
	}
	return count;
}

/* Makes every read of the records with a prefix give damaged bytes. */
static void
damage(
	struct engine_rig *rig,
	const char *prefix)
{
	unsigned i;
	int compared;

	snapshot(rig, &names_before);
	CHECK(count_of(&names_before, prefix) > 0);
	for (i = 0; i < names_before.count; i++) {
		compared = strncmp(names_before.text[i], prefix, strlen(prefix));
		if (compared == 0)
			CHECK(wb_crash_store_read_fault(rig->store, names_before.text[i], EINVAL, 0) == 0);
	}
}

/*
 * Makes a database at version 1 on connection 1: the store "s" with a long
 * value at key 1000, and with two also the store "t".  The connection stays.
 */
static void
make_database(
	struct engine_window *window,
	const char *name,
	int two)
{
	send_open(window, 1, 1, 2, name, 1);
	CHECK(expect_upgrade(window, 1, 0, 1));
	send_store_new(window, 3, 1, 2, STORE, "s", 0);
	send_put(window, 4, 1, 2, STORE, 1000, LONG_UNITS);
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_NONE));
	if (two != 0) {
		send_store_new(window, 5, 1, 2, OTHER, "t", 0);
		CHECK(expect(window, WB_IDB_ANSWER_RESULT, 5, WB_IDB_FAILURE_NONE));
	}
	send_plain(window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
}

/* Puts and commits the keys 1 to count of the store "s", one transaction each. */
static void
commit_puts(
	struct engine_window *window,
	uint64_t connection,
	unsigned count)
{
	uint64_t transaction;
	unsigned i;

	for (i = 1; i <= count; i++) {
		transaction = 100U + i;
		send_begin(window, transaction, connection, STORE, 1);
		send_put(window, 1000U + i, connection, transaction, STORE, i, 10);
		send_plain(window, WB_IDB_REQUEST_COMMIT, connection, transaction);
		CHECK(expect(window, WB_IDB_ANSWER_RESULT, 1000U + i, WB_IDB_FAILURE_NONE));
		CHECK(expect(window, WB_IDB_ANSWER_ENDED, transaction, WB_IDB_FAILURE_NONE));
	}
}

/*
 * Makes a database of KEY with a leaf of "s", then starts anew over it.  A
 * database no one uses is checkpointed once it has enough commits.
 */
static void
build_leaf(
	struct engine_rig *rig,
	const char *name,
	int two)
{
	struct engine_window window;
	unsigned round;

	CHECK(engine_window_open(rig, &window, KEY, 0) == 0);
	make_database(&window, name, two);
	commit_puts(&window, 1, COMMITS);
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	for (round = 0; round < 500U; round++) {
		quiet(&window);
		snapshot(rig, &names_before);
		if (count_of(&names_before, "d-") != 0 && count_of(&names_before, "a-") == 0)
			break;
		engine_rig_advance(rig, 20);
		usleep(1000);
	}
	CHECK(count_of(&names_before, "d-") != 0 && count_of(&names_before, "a-") == 0);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	CHECK(engine_rig_reboot(rig) == 0);
}

/* The next open of a database forced shut finds none: a new one at version 0. */
static void
check_emptied(
	struct engine_window *window,
	const char *name)
{
	send_open(window, 90, 9, 91, name, 0);
	CHECK(expect_upgrade(window, 90, 0, 1));
	send_plain(window, WB_IDB_REQUEST_COMMIT, 9, 91);
	CHECK(expect(window, WB_IDB_ANSWER_ENDED, 90, WB_IDB_FAILURE_NONE));
	CHECK(expect(window, WB_IDB_ANSWER_RESULT, 90, WB_IDB_FAILURE_NONE));
	send_plain(window, WB_IDB_REQUEST_CLOSE, 9, 0);
}

/*
 * A get finds a damaged leaf while two windows are open: the request fails,
 * every transaction ends, each connection is told CLOSED once, the next open
 * is empty and the records are all kept.
 */
static void
test_lost_get(void)
{
	struct engine_window first;
	struct engine_window second;
	struct engine_rig rig;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "x", 0);
	damage(&rig, "d-");
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &second, KEY, 0) == 0);
	send_open(&first, 1, 1, 2, "x", 0);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_open(&second, 1, 1, 2, "x", 0);
	CHECK(expect(&second, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_begin(&second, 10, 1, STORE, 0);
	quiet(&second);
	snapshot(&rig, &names_before);
	send_begin(&first, 10, 1, STORE, 0);
	send_get(&first, 20, 1, 10, STORE, 5);

	/* One ENDED and one CLOSED each, after the result. */
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 20, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&first, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_closed(&first, 1));
	CHECK(expect(&second, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_closed(&second, 1));

	/* Nothing begins on a connection that was forced shut. */
	send_begin(&second, 11, 1, STORE, 0);
	CHECK(expect(&second, WB_IDB_ANSWER_ENDED, 11, WB_IDB_FAILURE_ABORTED));
	quiet(&first);
	quiet(&second);
	CHECK(first.notes + second.notes == 1U);

	/* The window of the get is told, and of its own site, by name. */
	CHECK(first.note == WB_IDB_NOTE_SET_ASIDE);
	CHECK(strcmp(first.note_site, KEY) == 0 && first.note_name == 1U);
	CHECK(engine_rig_told(&rig) == 1U);

	/* Empty, with every record kept. */
	wb_crash_store_read_faults_clear(rig.store);
	check_emptied(&first, "x");
	quiet(&first);
	snapshot(&rig, &names_after);
	for (i = 0; i < names_before.count; i++)
		CHECK(holds(&names_after, names_before.text[i]));
	engine_window_leave(&first);
	engine_window_destroy(&first);
	engine_window_leave(&second);
	engine_window_destroy(&second);
	engine_rig_close(&rig);
}

/*
 * A checkpoint finds the damage, with no request reading it: both windows are
 * forced shut.
 */
static void
test_lost_checkpoint(void)
{
	struct engine_window first;
	struct engine_window second;
	struct engine_rig rig;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "x", 0);

	/* A log over the leaf that no checkpoint took, short of one by itself. */
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	send_open(&first, 1, 1, 2, "x", 0);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	commit_puts(&first, 1, HALF_COMMITS);
	send_plain(&first, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&first);
	engine_window_leave(&first);
	engine_window_destroy(&first);
	CHECK(engine_rig_reboot(&rig) == 0);

	/*
	 * The leaf goes bad.  Puts of keys the log has read no leaf; together with
	 * it they make a checkpoint due once the database is quiet.
	 */
	damage(&rig, "d-");
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &second, KEY, 0) == 0);
	send_open(&first, 1, 1, 2, "x", 0);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_open(&second, 1, 1, 2, "x", 0);
	CHECK(expect(&second, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	commit_puts(&first, 1, HALF_COMMITS);
	send_begin(&second, 10, 1, STORE, 0);
	quiet(&second);
	snapshot(&rig, &names_before);
	expect_later(&rig, &second, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_UNKNOWN);
	expect_later(&rig, &second, WB_IDB_ANSWER_CLOSED, 1, WB_IDB_FAILURE_NONE);
	expect_later(&rig, &first, WB_IDB_ANSWER_CLOSED, 1, WB_IDB_FAILURE_NONE);
	quiet(&first);
	quiet(&second);
	CHECK(first.notes + second.notes == 1U);

	/* Empty, with every record kept. */
	wb_crash_store_read_faults_clear(rig.store);
	check_emptied(&first, "x");
	quiet(&first);
	snapshot(&rig, &names_after);
	for (i = 0; i < names_before.count; i++)
		CHECK(holds(&names_after, names_before.text[i]));
	engine_window_leave(&first);
	engine_window_destroy(&first);
	engine_window_leave(&second);
	engine_window_destroy(&second);
	engine_rig_close(&rig);
}

/*
 * The damage is found by a get inside a change of version: the change ends,
 * the open fails as aborted and the connection is told CLOSED.
 */
static void
test_lost_upgrade(void)
{
	struct engine_window window;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "x", 0);
	damage(&rig, "d-");
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2));
	send_get(&window, 20, 1, 2, STORE, 5);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 20, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_UNKNOWN));

	expect_aborted_and_closed(&window);
	quiet(&window);
	wb_crash_store_read_faults_clear(rig.store);
	check_emptied(&window, "x");
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * The damage is found while a commit is on its way: that commit ends as its
 * done says, then its window is told CLOSED.
 */
static void
test_lost_commit(void)
{
	struct engine_window first;
	struct engine_window second;
	struct engine_rig rig;

	/* "y" has a leaf of "s", and another store "t" with none. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "y", 1);
	damage(&rig, "d-");

	/* One window writes "t", the other reads "s". */
	CHECK(engine_window_open(&rig, &first, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &second, KEY, 0) == 0);
	send_open(&first, 1, 1, 2, "y", 0);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_open(&second, 1, 1, 2, "y", 0);
	CHECK(expect(&second, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_begin(&first, 10, 1, OTHER, 1);
	send_put(&first, 20, 1, 10, OTHER, 1, 10);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, 20, WB_IDB_FAILURE_NONE));
	send_begin(&second, 10, 1, STORE, 0);
	quiet(&second);

	/* Both are read in one batch: the commit is handed over first. */
	engine_rig_gate(&rig, 1);
	CHECK(engine_window_send(&first, WB_IDB_REQUEST_ESTIMATE, BARRIER + 2U) == 0);
	CHECK(engine_rig_wait_held(&rig));
	send_plain(&first, WB_IDB_REQUEST_COMMIT, 1, 10);
	send_get(&second, 30, 1, 10, STORE, 5);
	engine_rig_gate(&rig, 0);
	CHECK(expect(&first, WB_IDB_ANSWER_RESULT, BARRIER + 2U, WB_IDB_FAILURE_NONE));
	CHECK(expect(&first, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_NONE));
	CHECK(expect_closed(&first, 1));
	CHECK(expect(&second, WB_IDB_ANSWER_RESULT, 30, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&second, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_closed(&second, 1));
	wb_crash_store_read_faults_clear(rig.store);
	quiet(&first);
	quiet(&second);
	engine_window_leave(&first);
	engine_window_destroy(&first);
	engine_window_leave(&second);
	engine_window_destroy(&second);
	engine_rig_close(&rig);
}

/*
 * A put that replaces a record reads what the index held of it.  Values the
 * transaction wrote itself and cannot read are only that request's trouble;
 * those of a record committed earlier, not yet checkpointed, that are damaged
 * lose the database.
 */
static void
test_lost_write(void)
{
	struct engine_window window;
	struct engine_rig rig;
	unsigned i;

	/* "k": a store indexed on its value, one long value committed. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "k", 1);
	CHECK(expect_upgrade(&window, 1, 0, 1));
	send_store_new(&window, 3, 1, 2, STORE, "s", 0);
	send_index_new(&window, 4, 1, 2, 1, "whole");
	send_put(&window, 5, 1, 2, STORE, 1, LONG_UNITS);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 5, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	CHECK(engine_rig_reboot(&rig) == 0);

	/* The transaction's own values, damaged once written: only that put fails. */
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "k", 0);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_begin(&window, 10, 1, STORE, 1);
	quiet(&window);
	snapshot(&rig, &names_before);
	send_put(&window, 11, 1, 10, STORE, 2, LONG_UNITS);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 11, WB_IDB_FAILURE_NONE));
	quiet(&window);
	snapshot(&rig, &names_after);
	for (i = 0; i < names_after.count; i++) {
		if (strncmp(names_after.text[i], "e-", 2) == 0 && !holds(&names_before, names_after.text[i]))
			CHECK(wb_crash_store_read_fault(rig.store, names_after.text[i], EINVAL, 0) == 0);
	}
	send_put(&window, 12, 1, 10, STORE, 2, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 12, WB_IDB_FAILURE_UNREADABLE));

	send_plain(&window, WB_IDB_REQUEST_ABORT, 1, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_ABORTED));

	/*
	 * Those of the committed record, damaged, lose the database, read by the
	 * first change of a transaction.
	 */
	wb_crash_store_read_faults_clear(rig.store);
	damage(&rig, "e-");
	send_begin(&window, 13, 1, STORE, 1);
	send_put(&window, 14, 1, 13, STORE, 1, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 14, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 13, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_closed(&window, 1));
	wb_crash_store_read_faults_clear(rig.store);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * An index built over a value committed earlier, not yet checkpointed, that
 * is damaged loses the database: the change of version ends and the
 * connection is told CLOSED; also when the change's commit was asked already.
 */
static void
test_lost_index(
	int committed)
{
	struct engine_window window;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "x", 0);
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	CHECK(engine_rig_reboot(&rig) == 0);
	damage(&rig, "e-");
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2));
	if (committed == 0) {
		send_index_new(&window, 20, 1, 2, 1, "whole");
	} else {
		/* Both are read in one batch, before the index is built. */
		engine_rig_gate(&rig, 1);
		CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, BARRIER + 2U) == 0);
		CHECK(engine_rig_wait_held(&rig));
		send_index_new(&window, 20, 1, 2, 1, "whole");
		send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
		engine_rig_gate(&rig, 0);
		CHECK(expect(&window, WB_IDB_ANSWER_RESULT, BARRIER + 2U, WB_IDB_FAILURE_NONE));
	}
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 20, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_UNKNOWN));

	expect_aborted_and_closed(&window);
	quiet(&window);
	wb_crash_store_read_faults_clear(rig.store);
	check_emptied(&window, "x");
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * The commit of a change of version reads the leaves the log changes to write
 * the new version: a damaged one ends it, and the database is set aside.
 */
static void
test_lost_build(void)
{
	struct engine_window window;
	struct engine_rig rig;

	/* A log over the leaf that no checkpoint took, short of one by itself. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "x", 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 0);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	commit_puts(&window, 1, HALF_COMMITS);
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	CHECK(engine_rig_reboot(&rig) == 0);
	damage(&rig, "d-");
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 2);
	CHECK(expect_upgrade(&window, 1, 1, 2));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_UNKNOWN));
	expect_aborted_and_closed(&window);
	quiet(&window);
	wb_crash_store_read_faults_clear(rig.store);
	check_emptied(&window, "x");
	quiet(&window);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}

/*
 * The limit of every site together: a put past a site's own limit is refused
 * and changes nothing; one past the whole limit removes the old site and is
 * done once, with one NOTE and one key taken from the generator.
 */
static void
test_room(void)
{
	struct engine_window window;
	struct engine_window old;
	struct engine_rig rig;
	uint64_t usage;
	uint64_t old_usage;
	uint64_t old_again;
	uint64_t quota;
	unsigned i;

	/* The old site keeps many long values; this one an autoIncrement store. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &old, KEY_OLD, 0) == 0);
	make_database(&old, "x", 0);
	send_begin(&old, 10, 1, STORE, 1);
	for (i = 1; i <= OLD_VALUES; i++) {
		send_put(&old, 100U + i, 1, 10, STORE, i, LONG_UNITS);
		CHECK(expect(&old, WB_IDB_ANSWER_RESULT, 100U + i, WB_IDB_FAILURE_NONE));
	}
	send_plain(&old, WB_IDB_REQUEST_COMMIT, 1, 10);
	CHECK(expect(&old, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_NONE));
	send_plain(&old, WB_IDB_REQUEST_CLOSE, 1, 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 1);
	CHECK(expect_upgrade(&window, 1, 0, 1));
	send_store_new(&window, 3, 1, 2, STORE, "s", 1);
	send_put(&window, 4, 1, 2, STORE, 0, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	CHECK(expect_key(&window, 4, 1));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 2);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 1, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	estimate(&window, 5, &usage, &quota);
	estimate(&old, 5, &old_usage, &quota);
	CHECK(old_usage > (uint64_t)OLD_VALUES * LONG_UNITS);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_window_leave(&old);
	engine_window_destroy(&old);

	/* A free space that leaves 10,000 bytes past what is kept. */
	wb_crash_store_set_space(rig.store, 4U * (usage + old_usage) + 5U * 10000U, 0);
	CHECK(engine_rig_reboot(&rig) == 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	CHECK(engine_window_open(&rig, &old, KEY_OLD, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 0);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	estimate(&window, 5, &usage, &quota);
	CHECK(quota > (uint64_t)2U * LONG_UNITS);
	CHECK(quota < (uint64_t)HUGE_UNITS);

	/* Past the site's own limit: refused, and no other site goes. */
	send_begin(&window, 10, 1, STORE, 1);
	send_put(&window, 11, 1, 10, STORE, 0, HUGE_UNITS);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 11, WB_IDB_FAILURE_QUOTA));
	send_plain(&window, WB_IDB_REQUEST_ABORT, 1, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_ABORTED));
	CHECK(window.notes == 0 && old.notes == 0);
	estimate(&old, 6, &old_again, &quota);
	CHECK(old_again == old_usage);

	/* Past the whole limit: the old site makes the room. */
	send_begin(&window, 12, 1, STORE, 1);
	send_put(&window, 13, 1, 12, STORE, 0, LONG_UNITS);
	CHECK(expect_key(&window, 13, 2));
	CHECK(window.notes == 1U && window.note == WB_IDB_NOTE_EVICTED);

	/* The window is of another site: only the program is told which one went. */
	CHECK(window.note_site[0] == '\0' && window.note_name == 0U);
	CHECK(engine_rig_told(&rig) == 1U && strcmp(rig.told_site, KEY_OLD) == 0);
	send_put(&window, 14, 1, 12, STORE, 0, 10);
	CHECK(expect_key(&window, 14, 3));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 12);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 12, WB_IDB_FAILURE_NONE));
	estimate(&old, 7, &old_again, &quota);
	CHECK(old_again == 0);
	quiet(&window);
	quiet(&old);
	CHECK(window.notes + old.notes == 1U);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_window_leave(&old);
	engine_window_destroy(&old);
	engine_rig_close(&rig);
}

/*
 * A full disk: the commit fails for the quota and the database set aside goes,
 * the next commit works; a second full disk removes nothing more.
 */
static void
test_disk_full(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_idb_store *store;
	struct wb_idb_site *site;
	struct wb_idb_database *database;
	struct wb_units name;
	static struct names plain;
	static struct names with_bad;
	int present;
	unsigned i;
	unsigned gone;

	/* "z" with a leaf, "x", and then "bad" which is set aside. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	build_leaf(&rig, "z", 0);
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	make_database(&window, "x", 0);
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 1, 0);
	quiet(&window);
	snapshot(&rig, &plain);
	send_open(&window, 2, 2, 3, "bad", 1);
	CHECK(expect_upgrade(&window, 2, 0, 1));
	send_store_new(&window, 4, 2, 3, STORE, "s", 0);
	send_put(&window, 5, 2, 3, STORE, 1, LONG_UNITS);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 4, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 5, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 2, 3);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 2, WB_IDB_FAILURE_NONE));
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 2, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_CLOSE, 2, 0);
	quiet(&window);
	snapshot(&rig, &with_bad);
	engine_window_leave(&window);
	engine_window_destroy(&window);
	CHECK(engine_rig_reboot(&rig) == 0);

	/* Set aside before the engine reads the site. */
	store = NULL;
	CHECK(wb_idb_store_open(rig.queue, NULL, &store) == WB_IDB_OK);
	CHECK(wb_idb_site_open(store, (const unsigned char *)KEY, strlen(KEY), &site) == WB_IDB_OK);
	units_of(&name, "bad");
	database = NULL;
	present = 0;
	CHECK(wb_idb_site_database(site, &name, &database, &present) == WB_IDB_OK && present != 0);
	CHECK(wb_idb_site_set_aside(site, database) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	wb_units_release(&name);
	wb_idb_store_close(store);
	wb_storage_queue_flush(rig.queue);

	/* The first full disk. */
	CHECK(engine_window_open(&rig, &window, KEY, 0) == 0);
	send_open(&window, 1, 1, 2, "x", 0);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_NONE));
	send_begin(&window, 10, 1, STORE, 1);
	send_put(&window, 11, 1, 10, STORE, 1, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 11, WB_IDB_FAILURE_NONE));
	wb_crash_store_fail_writes(rig.store, ENOSPC);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 10, WB_IDB_FAILURE_QUOTA));
	quiet(&window);
	wb_crash_store_fail_writes(rig.store, 0);
	snapshot(&rig, &names_after);
	gone = 0;
	for (i = 0; i < with_bad.count; i++) {
		if (!holds(&plain, with_bad.text[i]) && !holds(&names_after, with_bad.text[i]))
			gone++;
	}
	CHECK(gone == with_bad.count - plain.count && gone != 0);

	/* The next one works. */
	send_begin(&window, 12, 1, STORE, 1);
	send_put(&window, 13, 1, 12, STORE, 2, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 13, WB_IDB_FAILURE_NONE));
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 12);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 12, WB_IDB_FAILURE_NONE));
	quiet(&window);

	/* "z" is found damaged and set aside. */
	damage(&rig, "d-");
	send_open(&window, 3, 3, 4, "z", 0);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));
	send_begin(&window, 20, 3, STORE, 0);
	send_get(&window, 21, 3, 20, STORE, 5);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 21, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 20, WB_IDB_FAILURE_UNKNOWN));
	CHECK(expect_closed(&window, 3));
	wb_crash_store_read_faults_clear(rig.store);
	quiet(&window);
	snapshot(&rig, &names_before);

	/* The second full disk removes nothing. */
	send_begin(&window, 14, 1, STORE, 1);
	send_put(&window, 15, 1, 14, STORE, 3, 10);
	CHECK(expect(&window, WB_IDB_ANSWER_RESULT, 15, WB_IDB_FAILURE_NONE));
	wb_crash_store_fail_writes(rig.store, ENOSPC);
	send_plain(&window, WB_IDB_REQUEST_COMMIT, 1, 14);
	CHECK(expect(&window, WB_IDB_ANSWER_ENDED, 14, WB_IDB_FAILURE_QUOTA));
	quiet(&window);
	wb_crash_store_fail_writes(rig.store, 0);
	snapshot(&rig, &names_after);
	for (i = 0; i < names_before.count; i++)
		CHECK(holds(&names_after, names_before.text[i]));
	engine_window_leave(&window);
	engine_window_destroy(&window);
	engine_rig_close(&rig);
}
