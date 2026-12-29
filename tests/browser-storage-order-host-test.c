/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the writes of storage/queue.c that report their outcome
 * (wb_storage_queue_write_then and wb_storage_queue_remove_then), over the
 * crash/fault backend (tests/browser-storage-crash.h).
 *
 * done is called exactly once (success, failure, while the queue closes,
 * without a backend) and never when the request was refused; a done that
 * queues the next write runs 10,000 steps; a reporting write is neither
 * merged nor retried; a full queue is tried again after 50 ms; and the
 * failed cookie and localStorage blocks and IndexedDB's waiting writes do
 * not take each other's room.  The free space question is answered only by
 * a table of version 2 that has it, and a table of version 1 works as
 * before.
 */

#include "storage/queue.h"
#include "storage/records.h"
#include "tests/browser-storage-crash.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The number of writes a chain of done calls makes. */
#define CHAIN_STEPS		10000

/* The size of one large block of the limit tests. */
#define BLOCK_BYTES		(8UL * 1024UL * 1024UL)

/* How long a test waits before it gives up on a done call. */
#define DONE_WAIT_SECONDS	30

/*
 * What one done call was told: how often it was called and with what.
 */
struct ticket {
	pthread_mutex_t lock;
	pthread_cond_t changed;
	int calls;
	int error;
};

/*
 * A chain of writes, each queued by the done of the one before.
 */
struct chain {
	struct wb_storage_queue *queue;
	pthread_mutex_t lock;
	int steps;
	int total;
	int failures;
};

/*
 * The table of version 1, which ends before space, as a program built with it
 * hands it over.
 */
struct old_calls {
	int version;
	int (*read)(void *context, unsigned space, const char *key, struct browser_storage_sink *sink, int *found);
	int (*write)(void *context, unsigned space, const char *key, const void *bytes, size_t length);
	int (*remove)(void *context, unsigned space, const char *key);
	int (*list)(void *context, unsigned space, int (*each)(void *each_context, const char *key), void *each_context);
	int (*clear)(void *context, unsigned space);
	void (*close)(void *context);
};

/* Global count of failed checks. */
static int test_failures;

static void check(int condition, const char *detail, int line);
static void ticket_init(struct ticket *ticket);
static void ticket_done(void *context, int error);
static int ticket_calls(struct ticket *ticket);
static int ticket_error(struct ticket *ticket);
static int ticket_wait(struct ticket *ticket);
static void chain_done(void *context, int error);
static void sleep_ms(unsigned ms);
static struct wb_storage_queue *open_queue(struct wb_crash_store **store);
static size_t count_log(struct wb_crash_store *store, char kind, const char *key);
static int record_is(struct wb_crash_store *store, unsigned space, const char *key, const char *value);
static void *ungate_main(void *argument);
static void *close_main(void *argument);
static void test_done_once(void);
static void test_chain(void);
static void test_no_merge(void);
static void test_full_retry(void);
static void test_retry_room(void);
static int fake_space(void *context, uint64_t *free_bytes);
static void test_versions(void);

/*
 * Runs the tests.
 */
int
main(void)
{
	int error;

	/* Installs the POSIX thread table for the queue. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* Runs every case. */
	test_done_once();
	test_chain();
	test_no_merge();
	test_full_retry();
	test_retry_room();
	test_versions();

	/* Reports the outcome on the last line. */
	if (test_failures != 0) {
		printf("browser-storage-order-host-test: FAIL (%d failures)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-storage-order-host-test: PASS\n");
	return 0;
}

/* Records a failed check. */
static void
check(
	int condition,
	const char *detail,
	int line)
{
	/* Nothing to record when it holds. */
	if (condition != 0)
		return;

	/* Counts and reports the failure. */
	test_failures++;
	printf("  FAIL [line %d]: %s\n", line, detail);
}

/* Makes a ticket nobody has called yet. */
static void
ticket_init(
	struct ticket *ticket)
{
	/* The lock and condition the waiting test uses. */
	memset(ticket, 0, sizeof(*ticket));
	pthread_mutex_init(&ticket->lock, NULL);
	pthread_cond_init(&ticket->changed, NULL);
}

/* The done function of a ticket: counts the call and keeps the error. */
static void
ticket_done(
	void *context,
	int error)
{
	struct ticket *ticket;

	/* Publishes the outcome. */
	ticket = context;
	pthread_mutex_lock(&ticket->lock);
	ticket->calls++;
	ticket->error = error;
	pthread_cond_broadcast(&ticket->changed);
	pthread_mutex_unlock(&ticket->lock);
}

/* Reads how often a ticket was called. */
static int
ticket_calls(
	struct ticket *ticket)
{
	int calls;

	/* Reads under the lock. */
	pthread_mutex_lock(&ticket->lock);
	calls = ticket->calls;
	pthread_mutex_unlock(&ticket->lock);
	return calls;
}

/* Reads the error a ticket was told last. */
static int
ticket_error(
	struct ticket *ticket)
{
	int error;

	/* Reads under the lock. */
	pthread_mutex_lock(&ticket->lock);
	error = ticket->error;
	pthread_mutex_unlock(&ticket->lock);
	return error;
}

/* Waits until a ticket was called; returns 1, or 0 when it never was. */
static int
ticket_wait(
	struct ticket *ticket)
{
	struct timespec deadline;
	int status;
	int calls;

	/* Waits with a time limit so a lost done fails the test instead of hanging it. */
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += DONE_WAIT_SECONDS;
	pthread_mutex_lock(&ticket->lock);
	status = 0;
	while (ticket->calls == 0 && status == 0)
		status = pthread_cond_timedwait(&ticket->changed, &ticket->lock, &deadline);
	calls = ticket->calls;
	pthread_mutex_unlock(&ticket->lock);
	return calls != 0;
}

/* The done of a chain: queues the next write until every step ran. */
static void
chain_done(
	void *context,
	int error)
{
	struct chain *chain;
	char key[16];
	int step;
	int queued;

	/* Counts this step. */
	chain = context;
	pthread_mutex_lock(&chain->lock);
	if (error != 0)
		chain->failures++;
	chain->steps++;
	step = chain->steps;
	pthread_mutex_unlock(&chain->lock);

	/* Stops after the last step. */
	if (step >= chain->total)
		return;

	/* Queues the next write, from the storage thread when there is one. */
	snprintf(key, sizeof(key), "c%d", step % 16);
	queued = wb_storage_queue_write_then(chain->queue, BROWSER_STORAGE_INDEXED, key, "x", 1, chain_done, chain);
	if (queued != 0) {
		pthread_mutex_lock(&chain->lock);
		chain->failures++;
		pthread_mutex_unlock(&chain->lock);
	}
}

/* Sleeps for ms milliseconds. */
static void
sleep_ms(
	unsigned ms)
{
	struct timespec ts;

	/* Converts to a timespec. */
	ts.tv_sec = (time_t)(ms / 1000U);
	ts.tv_nsec = (long)((ms % 1000U) * 1000000U);
	(void)nanosleep(&ts, NULL);
}

/* Opens a queue over a new crash store, with its call log on. */
static struct wb_storage_queue *
open_queue(
	struct wb_crash_store **store)
{
	struct wb_storage_queue *queue;
	int error;

	/* Both must work for any test to mean something. */
	error = wb_crash_store_create(store);
	if (error == 0)
		error = wb_storage_queue_open(wb_crash_store_calls(), *store, &queue);
	if (error != 0) {
		printf("FAIL setup: %d\n", error);
		exit(1);
	}
	wb_crash_store_enable_log(*store, 1);
	return queue;
}

/* Counts the backend's calls of one kind on one key. */
static size_t
count_log(
	struct wb_crash_store *store,
	char kind,
	const char *key)
{
	char found_kind;
	char found_key[BROWSER_STORAGE_KEY_MAX + 1];
	unsigned space;
	size_t index;
	size_t count;
	int present;

	/* Walks the whole log. */
	count = 0;
	for (index = 0;; index++) {
		present = wb_crash_store_log_entry(store, index, &found_kind, &space, found_key, sizeof(found_key));
		if (present == 0)
			break;
		if (found_kind == kind && strcmp(found_key, key) == 0)
			count++;
	}
	return count;
}

/* Reports whether a record holds exactly value (NULL: whether it is absent). */
static int
record_is(
	struct wb_crash_store *store,
	unsigned space,
	const char *key,
	const char *value)
{
	unsigned char *bytes;
	size_t length;
	int found;
	int same;
	int error;

	/* Takes a copy of the record. */
	error = wb_crash_store_get(store, space, key, &bytes, &length, &found);
	if (error != 0)
		return 0;
	if (value == NULL) {
		free(bytes);
		return found == 0;
	}

	/* Compares the bytes. */
	same = 0;
	if (found != 0 && length == strlen(value) && memcmp(bytes, value, length) == 0)
		same = 1;
	free(bytes);
	return same;
}

/* Opens the gate of a store after a while. */
static void *
ungate_main(
	void *argument)
{
	/* Lets the queue's writes wait for a few of the caller's tries. */
	sleep_ms(200);
	wb_crash_store_set_gate(argument, 0);
	return NULL;
}

/* Closes a queue on a thread of its own. */
static void *
close_main(
	void *argument)
{
	/* Returns once everything queued, and what done queued, has run. */
	wb_storage_queue_close(argument);
	return NULL;
}

/* done is called once for success, failure and close, never for a refusal, and inline without a backend. */
static void
test_done_once(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_storage_queue *none;
	struct ticket stored;
	struct ticket removed;
	struct ticket failed;
	struct ticket refused;
	struct ticket inlined;
	struct ticket closing;
	pthread_t closer;
	int error;

	/* A write and a remove that succeed. */
	queue = open_queue(&store);
	ticket_init(&stored);
	ticket_init(&removed);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "a1", "one", 3, ticket_done, &stored);
	check(error == 0, "write_then queues", __LINE__);
	check(ticket_wait(&stored), "write_then reports", __LINE__);
	check(ticket_error(&stored) == 0, "write_then succeeded", __LINE__);
	check(record_is(store, BROWSER_STORAGE_INDEXED, "a1", "one"), "record written", __LINE__);
	error = wb_storage_queue_remove_then(queue, BROWSER_STORAGE_INDEXED, "a1", ticket_done, &removed);
	check(error == 0, "remove_then queues", __LINE__);
	check(ticket_wait(&removed), "remove_then reports", __LINE__);
	check(ticket_error(&removed) == 0, "remove_then succeeded", __LINE__);
	check(record_is(store, BROWSER_STORAGE_INDEXED, "a1", NULL), "record removed", __LINE__);

	/* A write the backend fails: told the error, and not tried again, on a cookie key too. */
	ticket_init(&failed);
	wb_storage_queue_set_retry_delay(queue, 5, 5);
	wb_crash_store_fail_at(store, wb_crash_store_attempts(store), 1, EIO);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_COOKIES, "a2", "two", 3, ticket_done, &failed);
	check(error == 0, "failing write_then queues", __LINE__);
	check(ticket_wait(&failed), "failing write_then reports", __LINE__);
	check(ticket_error(&failed) == EIO, "failing write_then reports EIO", __LINE__);
	sleep_ms(100);
	wb_storage_queue_flush(queue);
	check(count_log(store, 'W', "a2") == 1, "a failed write_then is not tried again", __LINE__);

	/* Refusals are returned and done is not called. */
	ticket_init(&refused);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "Z", "x", 1, ticket_done, &refused);
	check(error == EINVAL, "invalid key is EINVAL", __LINE__);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "a3", "x", 1, NULL, NULL);
	check(error == EINVAL, "NULL done is EINVAL", __LINE__);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_CACHE, "a3", "x", WB_STORAGE_QUEUE_CACHE_LIMIT + 1UL, ticket_done, &refused);
	check(error == EFBIG, "too large is EFBIG", __LINE__);
	check(ticket_calls(&refused) == 0, "a refusal calls no done", __LINE__);

	/* A write still waiting when the queue closes is carried out and reported before close returns. */
	ticket_init(&closing);
	wb_crash_store_set_gate(store, 1);
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, "b0", "x", 1);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "a4", "four", 4, ticket_done, &closing);
	check(error == 0, "write_then before close", __LINE__);
	pthread_create(&closer, NULL, close_main, queue);
	sleep_ms(50);
	wb_crash_store_set_gate(store, 0);
	pthread_join(closer, NULL);
	check(ticket_calls(&closing) == 1, "done before close returns, once", __LINE__);
	check(ticket_calls(&stored) == 1 && ticket_calls(&removed) == 1 && ticket_calls(&failed) == 1, "every done was called once", __LINE__);
	wb_crash_store_destroy(store);

	/* Without a backend done is called with 0 before the call returns. */
	error = wb_storage_queue_open(NULL, NULL, &none);
	check(error == 0, "open without backend", __LINE__);
	ticket_init(&inlined);
	error = wb_storage_queue_write_then(none, BROWSER_STORAGE_INDEXED, "a5", "x", 1, ticket_done, &inlined);
	check(error == 0, "write_then without backend", __LINE__);
	check(ticket_calls(&inlined) == 1 && ticket_error(&inlined) == 0, "done inline with 0", __LINE__);
	error = wb_storage_queue_remove_then(none, BROWSER_STORAGE_INDEXED, "a5", ticket_done, &inlined);
	check(error == 0, "remove_then without backend", __LINE__);
	check(ticket_calls(&inlined) == 2, "remove's done inline", __LINE__);
	wb_storage_queue_close(none);
	printf("done_once: checked\n");
}

/* A done that queues the next write runs every step, also while the queue closes and without a backend. */
static void
test_chain(void)
{
	struct wb_crash_store *store;
	struct chain chain;
	int error;

	/* The chain starts and close is asked at once: close returns only after the last step. */
	memset(&chain, 0, sizeof(chain));
	pthread_mutex_init(&chain.lock, NULL);
	chain.total = CHAIN_STEPS;
	chain.queue = open_queue(&store);
	error = wb_storage_queue_write_then(chain.queue, BROWSER_STORAGE_INDEXED, "c0", "x", 1, chain_done, &chain);
	check(error == 0, "chain starts", __LINE__);
	wb_storage_queue_close(chain.queue);
	check(chain.steps == CHAIN_STEPS, "every step ran before close returned", __LINE__);
	check(chain.failures == 0, "no step failed", __LINE__);
	check(wb_crash_store_completed(store) == CHAIN_STEPS, "the backend saw every write", __LINE__);
	wb_crash_store_destroy(store);

	/* Without a backend the same chain nests in the calls. */
	chain.steps = 0;
	chain.failures = 0;
	error = wb_storage_queue_open(NULL, NULL, &chain.queue);
	check(error == 0, "open without backend", __LINE__);
	error = wb_storage_queue_write_then(chain.queue, BROWSER_STORAGE_INDEXED, "c0", "x", 1, chain_done, &chain);
	check(error == 0 && chain.steps == CHAIN_STEPS && chain.failures == 0, "chain without backend", __LINE__);
	wb_storage_queue_close(chain.queue);
	printf("chain: checked\n");
}

/* A reporting write keeps its place: it replaces no earlier write and no later write replaces it. */
static void
test_no_merge(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct ticket first;
	struct ticket second;

	/* Holds the thread so the writes wait in the queue together. */
	queue = open_queue(&store);
	ticket_init(&first);
	ticket_init(&second);
	wb_crash_store_set_gate(store, 1);
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, "00", "x", 1);
	wb_crash_store_wait_entered(store, 1);

	/* plain, reporting, plain on one key; reporting then plain on another. */
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, "d1", "v1", 2);
	(void)wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "d1", "v2", 2, ticket_done, &first);
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, "d1", "v3", 2);
	(void)wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "d2", "v1", 2, ticket_done, &second);
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, "d2", "v2", 2);
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_flush(queue);

	/* Every write reached the backend, the last one last. */
	check(count_log(store, 'W', "d1") == 3, "all three writes of d1 ran", __LINE__);
	check(count_log(store, 'W', "d2") == 2, "both writes of d2 ran", __LINE__);
	check(record_is(store, BROWSER_STORAGE_INDEXED, "d1", "v3"), "d1 ends with the last value", __LINE__);
	check(record_is(store, BROWSER_STORAGE_INDEXED, "d2", "v2"), "d2 ends with the last value", __LINE__);
	check(ticket_calls(&first) == 1 && ticket_calls(&second) == 1, "each done once", __LINE__);
	wb_storage_queue_close(queue);
	wb_crash_store_destroy(store);
	printf("no_merge: checked\n");
}

/* A queue full of other writes refuses with EAGAIN; the caller tries again every 50 ms. */
static void
test_full_retry(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct ticket ticket;
	unsigned char *block;
	pthread_t opener;
	int tries;
	int error;

	/* Fills the normal limit with cache and cookie bytes while the thread is held. */
	block = calloc(1, 16UL * 1024UL * 1024UL);
	check(block != NULL, "allocate", __LINE__);
	queue = open_queue(&store);
	wb_crash_store_set_gate(store, 1);
	(void)wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "00", NULL, 0);
	wb_crash_store_wait_entered(store, 1);
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "e1", block, 16UL * 1024UL * 1024UL);
	error |= wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "e2", block, 16UL * 1024UL * 1024UL);
	error |= wb_storage_queue_write(queue, BROWSER_STORAGE_CACHE, "e3", block, 16UL * 1024UL * 1024UL);
	error |= wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "e4", block, 16UL * 1024UL * 1024UL);
	check(error == 0, "fill the queue", __LINE__);

	/* None of the caller's writes is waiting, so only time tells it when to try again. */
	ticket_init(&ticket);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "e5", "late", 4, ticket_done, &ticket);
	check(error == EAGAIN, "full queue is EAGAIN", __LINE__);
	check(ticket_calls(&ticket) == 0, "no done for a refusal", __LINE__);
	pthread_create(&opener, NULL, ungate_main, store);
	for (tries = 0; tries < 200 && error == EAGAIN; tries++) {
		sleep_ms(50);
		error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "e5", "late", 4, ticket_done, &ticket);
	}
	check(error == 0, "accepted after room was made", __LINE__);
	check(ticket_wait(&ticket) && ticket_error(&ticket) == 0, "written", __LINE__);
	pthread_join(opener, NULL);
	wb_storage_queue_close(queue);
	check(ticket_calls(&ticket) == 1, "done once", __LINE__);
	check(record_is(store, BROWSER_STORAGE_INDEXED, "e5", "late"), "record written", __LINE__);
	wb_crash_store_destroy(store);
	free(block);
	printf("full_retry: checked\n");
}

/*
 * Failed localStorage blocks waiting to be tried again leave IndexedDB its
 * room, and IndexedDB's waiting writes leave cookies theirs.
 */
static void
test_retry_room(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct ticket large[7];
	struct ticket extra;
	unsigned char *block;
	char key[16];
	unsigned i;
	int error;

	/* Ten 8 MiB localStorage writes fail and stay on the retry list (80 MiB). */
	block = calloc(1, BLOCK_BYTES);
	check(block != NULL, "allocate", __LINE__);
	queue = open_queue(&store);
	wb_storage_queue_set_retry_delay(queue, 60000, 60000);
	wb_crash_store_fail_always(store, ENOSPC);
	for (i = 0; i < 10U; i++) {
		snprintf(key, sizeof(key), "f%u", i);
		error = wb_storage_queue_write(queue, BROWSER_STORAGE_LOCAL, key, block, BLOCK_BYTES);
		check(error == 0, "localStorage write accepted", __LINE__);
	}
	wb_storage_queue_flush(queue);
	wb_crash_store_fail_always(store, 0);

	/* IndexedDB still gets its 64 MiB, while the thread is held. */
	wb_crash_store_set_gate(store, 1);
	for (i = 0; i < 7U; i++) {
		ticket_init(&large[i]);
		snprintf(key, sizeof(key), "a%u", i);
		error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, key, block, BLOCK_BYTES, ticket_done, &large[i]);
		check(error == 0, "IndexedDB write accepted beside the retry list", __LINE__);
	}

	/* A cookie write is accepted: 80 MiB of retries, and IndexedDB's 56 MiB not counted. */
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "c1", block, BLOCK_BYTES);
	check(error == 0, "cookie write accepted beside IndexedDB", __LINE__);

	/* IndexedDB's own 64 MiB limit still holds. */
	ticket_init(&extra);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "a9", block, BLOCK_BYTES, ticket_done, &extra);
	check(error == EAGAIN, "IndexedDB past its limit is EAGAIN", __LINE__);

	/* Everything is carried out, the retries at close. */
	wb_crash_store_set_gate(store, 0);
	wb_storage_queue_close(queue);
	for (i = 0; i < 7U; i++)
		check(ticket_calls(&large[i]) == 1, "each IndexedDB done once", __LINE__);
	check(wb_crash_store_record_count(store, BROWSER_STORAGE_LOCAL) == 10U, "retries written at close", __LINE__);
	check(wb_crash_store_record_count(store, BROWSER_STORAGE_COOKIES) == 1U, "cookie written", __LINE__);
	check(wb_crash_store_record_count(store, BROWSER_STORAGE_INDEXED) == 7U, "IndexedDB written", __LINE__);
	wb_crash_store_destroy(store);
	free(block);
	printf("retry_room: checked\n");
}

/* A backend's free space: a fixed answer. */
static int
fake_space(
	void *context,
	uint64_t *free_bytes)
{
	/* The context is the crash store, which is not asked. */
	(void)context;
	*free_bytes = UINT64_C(123456789);
	return 0;
}

/* A table of version 1 works and is never read past; free space only from version 2. */
static void
test_versions(void)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct browser_storage_calls table;
	struct old_calls *old;
	const struct browser_storage_calls *current;
	struct ticket ticket;
	struct wb_buffer out;
	uint64_t free_bytes;
	int found;
	int error;

	/* A copy of the crash store's calls in exactly the bytes of version 1, so a read past it is caught. */
	error = wb_crash_store_create(&store);
	check(error == 0, "create store", __LINE__);
	current = wb_crash_store_calls();
	old = malloc(sizeof(*old));
	check(old != NULL, "allocate", __LINE__);
	old->version = 1;
	old->read = current->read;
	old->write = current->write;
	old->remove = current->remove;
	old->list = current->list;
	old->clear = current->clear;
	old->close = current->close;
	error = wb_storage_queue_open((const struct browser_storage_calls *)(const void *)old, store, &queue);
	check(error == 0, "version 1 is accepted", __LINE__);
	ticket_init(&ticket);
	error = wb_storage_queue_write(queue, BROWSER_STORAGE_COOKIES, "a1", "c", 1);
	error |= wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, "a2", "i", 1, ticket_done, &ticket);
	check(error == 0 && ticket_wait(&ticket) && ticket_error(&ticket) == 0, "writes", __LINE__);
	wb_buffer_init(&out);
	found = 0;
	error = wb_storage_queue_read(queue, BROWSER_STORAGE_COOKIES, "a1", &out, &found);
	check(error == 0 && found == 1 && out.length == 1, "read back", __LINE__);
	wb_buffer_release(&out);
	free_bytes = 1;
	error = wb_storage_queue_space(queue, &free_bytes);
	check(error == ENOTSUP && free_bytes == 0, "version 1 has no space", __LINE__);
	wb_storage_queue_close(queue);
	free(old);

	/* Version 2 without the call, with it, and a version not known yet. */
	table = *current;
	table.space = NULL;
	error = wb_storage_queue_open(&table, store, &queue);
	check(error == 0, "open without space", __LINE__);
	error = wb_storage_queue_space(queue, &free_bytes);
	check(error == ENOTSUP, "no space call", __LINE__);
	wb_storage_queue_close(queue);
	table.space = fake_space;
	error = wb_storage_queue_open(&table, store, &queue);
	check(error == 0, "open with space", __LINE__);
	error = wb_storage_queue_space(queue, &free_bytes);
	check(error == 0 && free_bytes == UINT64_C(123456789), "the backend's answer", __LINE__);
	wb_storage_queue_close(queue);
	table.version = BROWSER_STORAGE_VERSION + 1;
	error = wb_storage_queue_open(&table, store, &queue);
	check(error == ENOTSUP, "a later version is refused", __LINE__);

	/* A queue without a backend has no answer. */
	error = wb_storage_queue_open(NULL, NULL, &queue);
	check(error == 0, "open without backend", __LINE__);
	error = wb_storage_queue_space(queue, &free_bytes);
	check(error == ENOTSUP, "no backend, no space", __LINE__);
	wb_storage_queue_close(queue);
	wb_crash_store_destroy(store);
	printf("versions: checked\n");
}
