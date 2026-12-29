/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of a sequence of writes across a power cut, over storage/queue.c
 * and the crash backend (tests/browser-storage-crash.h).
 *
 * The sample writes a value and then a log record naming it, two data records
 * and then a manifest naming them, then a new data record, a new manifest,
 * and removes the data record the new manifest no longer names.  The power is
 * cut at every change, with and without one failed change before it, and the
 * disk keeps a part of what no directory flush covered, in every possible
 * way.  Whenever a record that names others is there, the named ones are.
 *
 * The same sample is shown to break when a stage is queued without waiting
 * for the done of the one before, when the writes may be merged, and when the
 * directory is not flushed.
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

/* The spaces the files backend flushes the directory of after a write. */
#define FLUSHED_SPACES		(1U << BROWSER_STORAGE_INDEXED)

/* The seeds tried at each cut, enough for every part of up to three changes. */
#define SEEDS			32U

/* No change fails. */
#define NO_FAILURE		SIZE_MAX

/* How long a test waits before it gives up on a done call. */
#define DONE_WAIT_SECONDS	30

/* The ways the sample queues its stages. */
enum sample_mode {
	SAMPLE_WAITING,
	SAMPLE_AT_ONCE,
	SAMPLE_MERGING
};

/*
 * One change of the sample: a write of value, or a removal when value is
 * NULL.  A stage is queued only once the changes of the stages before it are
 * done.
 */
struct sample_change {
	unsigned stage;
	const char *key;
	const char *value;
};

/*
 * What one done call was told.
 */
struct ticket {
	pthread_mutex_t lock;
	pthread_cond_t changed;
	int calls;
	int error;
};

/*
 * The sample: the value e1, then the log f1 naming it; the data d1 and d2,
 * then the manifest c1 naming them; the data d3, then the manifest again, then
 * d1 goes.  Keys are hexadecimal, as the queue requires.
 */
static const struct sample_change sample[] = {
	{ 0, "e1", "value" },
	{ 1, "f1", "e1" },
	{ 2, "d1", "data one" },
	{ 2, "d2", "data two" },
	{ 3, "c1", "d1 d2" },
	{ 4, "d3", "data three" },
	{ 5, "c1", "d2 d3" },
	{ 6, "d1", NULL }
};

/* The number of changes of the sample. */
#define SAMPLE_CHANGES		(sizeof(sample) / sizeof(sample[0]))

/* Global count of failed checks. */
static int test_failures;

static void check(int condition, const char *detail, int line);
static void ticket_init(struct ticket *ticket);
static void ticket_done(void *context, int error);
static int ticket_wait(struct ticket *ticket);
static int queue_change(struct wb_storage_queue *queue, const struct sample_change *change, struct ticket *ticket);
static void write_waiting(struct wb_storage_queue *queue);
static void write_at_once(struct wb_storage_queue *queue);
static void write_merging(struct wb_storage_queue *queue);
static int pointers_hold(struct wb_crash_store *store);
static int run_sample(enum sample_mode mode, unsigned flushed_spaces, size_t failure, size_t stop, uint64_t seed, size_t *unflushed, uint64_t *kept);
static unsigned sweep(enum sample_mode mode, unsigned flushed_spaces, int failures, int every_part);

/*
 * Runs the sweeps.
 */
int
main(void)
{
	unsigned broken;
	int error;

	/* Installs the POSIX thread table for the queue. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL setup: browser_threads_set=%d\n", error);
		return 1;
	}

	/* The stages in order, each waited for: nothing may break. */
	broken = sweep(SAMPLE_WAITING, FLUSHED_SPACES, 1, 1);
	printf("waiting for each stage: %u broken\n", broken);
	check(broken == 0, "waiting holds", __LINE__);

	/* Queued without waiting, a failed change no longer stops the later stages. */
	broken = sweep(SAMPLE_AT_ONCE, FLUSHED_SPACES, 1, 0);
	printf("without waiting: %u broken\n", broken);
	check(broken > 0, "without waiting breaks", __LINE__);

	/* Merged, the second manifest takes the first one's place, before the data it names. */
	broken = sweep(SAMPLE_MERGING, FLUSHED_SPACES, 0, 0);
	printf("merged writes: %u broken\n", broken);
	check(broken > 0, "merging breaks", __LINE__);

	/* Waiting, but with no directory flush the power cut undoes the order. */
	broken = sweep(SAMPLE_WAITING, 0, 0, 0);
	printf("no directory flush: %u broken\n", broken);
	check(broken > 0, "no flush breaks", __LINE__);

	/* Reports the outcome on the last line. */
	if (test_failures != 0) {
		printf("browser-storage-powercut-host-test: FAIL (%d failures)\n", test_failures);
		return 1;
	}

	/* Succeeded: every check held. */
	printf("browser-storage-powercut-host-test: PASS\n");
	return 0;
}

/* Records a failed check. */
static void
check(
	int condition,
	const char *detail,
	int line)
{
	/* A held condition is silent. */
	if (condition != 0)
		return;
	printf("FAIL line %d: %s\n", line, detail);
	test_failures++;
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

/* Waits for a ticket's done call and returns its error; a lost done ends the test. */
static int
ticket_wait(
	struct ticket *ticket)
{
	struct timespec deadline;
	int status;
	int calls;
	int error;

	/* Waits with a time limit so a lost done fails the test instead of hanging it. */
	clock_gettime(CLOCK_REALTIME, &deadline);
	deadline.tv_sec += DONE_WAIT_SECONDS;
	pthread_mutex_lock(&ticket->lock);
	status = 0;
	while (ticket->calls == 0 && status == 0)
		status = pthread_cond_timedwait(&ticket->changed, &ticket->lock, &deadline);
	calls = ticket->calls;
	error = ticket->error;
	pthread_mutex_unlock(&ticket->lock);

	/* The queue still holds the ticket, so a missing call cannot be passed over. */
	if (calls == 0) {
		printf("browser-storage-powercut-host-test: FAIL (no done call)\n");
		exit(1);
	}

	/* The queue's outcome of the change. */
	return error;
}

/* Queues a change that reports its outcome to a ticket. */
static int
queue_change(
	struct wb_storage_queue *queue,
	const struct sample_change *change,
	struct ticket *ticket)
{
	size_t length;
	int error;

	/* A removal, or a write of the value's bytes. */
	ticket_init(ticket);
	if (change->value == NULL) {
		error = wb_storage_queue_remove_then(queue, BROWSER_STORAGE_INDEXED, change->key, ticket_done, ticket);
		return error;
	}
	length = strlen(change->value);
	error = wb_storage_queue_write_then(queue, BROWSER_STORAGE_INDEXED, change->key, change->value, length, ticket_done, ticket);
	return error;
}

/* Queues each stage once every change of the one before is done; a failure ends it. */
static void
write_waiting(
	struct wb_storage_queue *queue)
{
	struct ticket tickets[SAMPLE_CHANGES];
	size_t first;
	size_t end;
	size_t index;
	int error;
	int failed;

	/* One stage at a time. */
	failed = 0;
	for (first = 0; first < SAMPLE_CHANGES && failed == 0; first = end) {
		for (end = first; end < SAMPLE_CHANGES && sample[end].stage == sample[first].stage; end++) {
			error = queue_change(queue, &sample[end], &tickets[end]);
			check(error == 0, "queued", __LINE__);
		}
		for (index = first; index < end; index++) {
			error = ticket_wait(&tickets[index]);
			if (error != 0)
				failed = 1;
		}
	}
}

/* Queues every change without waiting for the ones before. */
static void
write_at_once(
	struct wb_storage_queue *queue)
{
	struct ticket tickets[SAMPLE_CHANGES];
	size_t index;
	int error;

	/* All of them, then the answers, so the tickets stay alive. */
	for (index = 0; index < SAMPLE_CHANGES; index++) {
		error = queue_change(queue, &sample[index], &tickets[index]);
		check(error == 0, "queued", __LINE__);
	}
	for (index = 0; index < SAMPLE_CHANGES; index++)
		(void)ticket_wait(&tickets[index]);
}

/* Queues every change as a plain write or removal, which the queue may merge. */
static void
write_merging(
	struct wb_storage_queue *queue)
{
	size_t index;
	size_t length;
	int error;

	/* No answer is asked for. */
	for (index = 0; index < SAMPLE_CHANGES; index++) {
		if (sample[index].value == NULL) {
			error = wb_storage_queue_remove(queue, BROWSER_STORAGE_INDEXED, sample[index].key);
		} else {
			length = strlen(sample[index].value);
			error = wb_storage_queue_write(queue, BROWSER_STORAGE_INDEXED, sample[index].key, sample[index].value, length);
		}
		check(error == 0, "queued", __LINE__);
	}
}

/* Reports whether every record named by the log or the manifest is there. */
static int
pointers_hold(
	struct wb_crash_store *store)
{
	static const char *const pointers[] = { "f1", "c1" };
	unsigned char *bytes;
	size_t length;
	size_t index;
	char *name;
	char *rest;
	int found;
	int named;
	int holds;
	int error;

	/* Reads each naming record and looks for every name in it. */
	holds = 1;
	for (index = 0; index < sizeof(pointers) / sizeof(pointers[0]); index++) {
		bytes = NULL;
		error = wb_crash_store_get(store, BROWSER_STORAGE_INDEXED, pointers[index], &bytes, &length, &found);
		check(error == 0, "read pointer", __LINE__);
		if (found == 0)
			continue;
		for (name = strtok_r((char *)bytes, " ", &rest); name != NULL; name = strtok_r(NULL, " ", &rest)) {
			error = wb_crash_store_get(store, BROWSER_STORAGE_INDEXED, name, NULL, NULL, &named);
			check(error == 0, "read named", __LINE__);
			if (named == 0)
				holds = 0;
		}
		free(bytes);
	}

	/* Whether no name led nowhere. */
	return holds;
}

/* Writes the sample with the power cut at stop, and reports whether what is left holds. */
static int
run_sample(
	enum sample_mode mode,
	unsigned flushed_spaces,
	size_t failure,
	size_t stop,
	uint64_t seed,
	size_t *unflushed,
	uint64_t *kept)
{
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	int holds;
	int error;

	/* The disk of this run, its failure and its power cut. */
	error = wb_crash_store_create(&store);
	check(error == 0, "create store", __LINE__);
	wb_crash_store_cut_any(store, flushed_spaces, seed);
	if (failure != NO_FAILURE)
		wb_crash_store_fail_at(store, failure, 1, EIO);
	wb_crash_store_stop_at(store, stop);

	/* A held first call lets the plain writes meet in the queue. */
	if (mode == SAMPLE_MERGING)
		wb_crash_store_set_gate(store, 1);
	error = wb_storage_queue_open(wb_crash_store_calls(), store, &queue);
	check(error == 0, "open queue", __LINE__);
	if (mode == SAMPLE_WAITING) {
		write_waiting(queue);
	} else if (mode == SAMPLE_AT_ONCE) {
		write_at_once(queue);
	} else {
		write_merging(queue);
		wb_crash_store_set_gate(store, 0);
	}
	wb_storage_queue_close(queue);

	/* The power goes off after the run if it did not during it. */
	wb_crash_store_cut_now(store);
	wb_crash_store_cut_result(store, unflushed, kept);
	holds = pointers_hold(store);
	wb_crash_store_destroy(store);

	/* Whether the disk is consistent. */
	return holds;
}

/*
 * Runs the sample with the power cut at every change and, with failures, one
 * change failed before; returns the number of broken runs.  With every_part,
 * the seeds are checked to have kept every part of the unflushed changes.
 */
static unsigned
sweep(
	enum sample_mode mode,
	unsigned flushed_spaces,
	int failures,
	int every_part)
{
	size_t failure;
	size_t failure_choice;
	size_t stop;
	size_t unflushed;
	uint64_t seed;
	uint64_t kept;
	uint64_t seen;
	unsigned broken;
	unsigned parts;
	unsigned expected;
	int holds;

	/* The choice one past the changes is no failure. */
	broken = 0;
	for (failure_choice = failures != 0 ? 0 : SAMPLE_CHANGES; failure_choice <= SAMPLE_CHANGES; failure_choice++) {
		failure = failure_choice < SAMPLE_CHANGES ? failure_choice : NO_FAILURE;
		for (stop = 0; stop <= SAMPLE_CHANGES; stop++) {
			seen = 0;
			unflushed = 0;
			for (seed = 1; seed <= SEEDS; seed++) {
				holds = run_sample(mode, flushed_spaces, failure, stop, seed, &unflushed, &kept);
				if (holds == 0)
					broken++;
				if (every_part != 0 && unflushed < 6U)
					seen |= UINT64_C(1) << kept;
			}
			if (every_part == 0)
				continue;

			/* Every one of the 2^n parts of n unflushed changes was kept by some seed. */
			check(unflushed < 6U, "few unflushed changes", __LINE__);
			for (parts = 0; seen != 0; seen &= seen - 1U)
				parts++;
			expected = 1U << unflushed;
			check(parts == expected, "every part kept", __LINE__);
		}
	}

	/* The number of runs that left a name leading nowhere. */
	return broken;
}
