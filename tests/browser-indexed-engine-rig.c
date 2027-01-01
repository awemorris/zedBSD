/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The test bench of the IndexedDB engine's thread
 * (tests/browser-indexed-engine-rig.h).
 */

#include "tests/browser-indexed-engine-rig.h"

#include <browser/storage.h>

#include <errno.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Set on a thread that is not a bench's owner once it read the clock. */
static __thread int rig_engine_thread;

static int rig_engine_open(struct engine_rig *rig);
static uint64_t rig_now(void *context);
static void rig_note(void *context, int what, const struct wb_buffer *site, const struct wb_units *name);
static int rig_random(void *context, void *bytes, size_t length);
static int window_ring(void *context);
static void window_note(struct engine_window *window, struct wb_idb_answer *answer);
static uint64_t real_ns(void);
static void deadline_after(struct timespec *deadline, int seconds);

/*
 * Makes the store, the queue and the engine.
 */
int
engine_rig_open(
	struct engine_rig *rig,
	int memory_only,
	int real_clock)
{
	int error;

	/* An empty bench whose numbers are always the same. */
	memset(rig, 0, sizeof(*rig));
	rig->now_ms = 1000000;
	rig->random = UINT64_C(0x9e3779b97f4a7c15);
	rig->owner = pthread_self();
	pthread_mutex_init(&rig->lock, NULL);
	pthread_cond_init(&rig->changed, NULL);

	/* The records and the queue. */
	if (memory_only == 0) {
		error = wb_crash_store_create(&rig->store);
		if (error != 0)
			return error;
		error = wb_storage_queue_open(wb_crash_store_calls(), rig->store, &rig->queue);
		if (error != 0)
			return error;
	}

	/* The engine over them. */
	rig->real_clock = real_clock;
	error = rig_engine_open(rig);

	/* Reports what the engine said. */
	return error;
}

/*
 * Starts the engine and the queue again over the store.
 */
int
engine_rig_reboot(
	struct engine_rig *rig)
{
	int error;

	wb_idb_engine_close(rig->engine);
	rig->engine = NULL;
	wb_storage_queue_close(rig->queue);
	rig->queue = NULL;
	wb_crash_store_reset_controls(rig->store);

	/* New ones over what is there. */
	error = wb_storage_queue_open(wb_crash_store_calls(), rig->store, &rig->queue);
	if (error != 0)
		return error;
	error = rig_engine_open(rig);

	/* Reports what the engine said. */
	return error;
}

/*
 * Closes the engine, then the queue, and destroys the store.
 */
void
engine_rig_close(
	struct engine_rig *rig)
{
	/* The engine first: the queue must outlive it. */
	wb_idb_engine_close(rig->engine);
	rig->engine = NULL;
	wb_storage_queue_close(rig->queue);
	rig->queue = NULL;
	wb_crash_store_destroy(rig->store);
	rig->store = NULL;
	pthread_cond_destroy(&rig->changed);
	pthread_mutex_destroy(&rig->lock);
}

/*
 * Gives how often the program was told a note.
 */
unsigned long
engine_rig_told(
	struct engine_rig *rig)
{
	unsigned long told;

	pthread_mutex_lock(&rig->lock);

	told = rig->told;

	pthread_mutex_unlock(&rig->lock);

	return told;
}

/*
 * Moves the bench's clock on.
 */
void
engine_rig_advance(
	struct engine_rig *rig,
	uint64_t ms)
{
	pthread_mutex_lock(&rig->lock);

	rig->now_ms += ms;

	pthread_mutex_unlock(&rig->lock);
}

/*
 * Tells whether the calling thread is an engine's.
 */
int
engine_rig_on_engine_thread(void)
{
	return rig_engine_thread;
}

/*
 * Holds or releases the other threads at the clock.
 */
void
engine_rig_gate(
	struct engine_rig *rig,
	int gated)
{
	pthread_mutex_lock(&rig->lock);

	rig->gated = gated;
	pthread_cond_broadcast(&rig->changed);

	pthread_mutex_unlock(&rig->lock);
}

/*
 * Waits until a thread is held at the gate.
 */
int
engine_rig_wait_held(
	struct engine_rig *rig)
{
	struct timespec deadline;
	int status;
	int held;

	deadline_after(&deadline, ENGINE_RIG_WAIT_SECONDS);

	pthread_mutex_lock(&rig->lock);

	status = 0;
	while (rig->held == 0 && status == 0)
		status = pthread_cond_timedwait(&rig->changed, &rig->lock, &deadline);
	held = rig->held;

	pthread_mutex_unlock(&rig->lock);

	/* Succeeded: whether one is there. */
	return held;
}

/*
 * Gives how often other threads read the clock.
 */
unsigned long
engine_rig_clock_reads(
	struct engine_rig *rig)
{
	unsigned long reads;

	pthread_mutex_lock(&rig->lock);

	reads = rig->clock_reads;

	pthread_mutex_unlock(&rig->lock);

	/* Succeeded: the count so far. */
	return reads;
}

/*
 * Makes a window with a client.
 */
int
engine_window_open(
	struct engine_rig *rig,
	struct engine_window *window,
	const char *key,
	int memory)
{
	int error;

	/* The window's own lock and condition. */
	memset(window, 0, sizeof(*window));
	pthread_mutex_init(&window->lock, NULL);
	pthread_cond_init(&window->rung, NULL);

	/* The client. */
	error = wb_idb_client_open(rig->engine, (const unsigned char *)key, strlen(key), memory, window_ring, window, &window->client);

	/* Reports what the engine said. */
	return error;
}

/*
 * Leaves.
 */
void
engine_window_leave(
	struct engine_window *window)
{
	wb_idb_client_leave(window->client);
	window->client = NULL;

	/* From here on a ring is late. */
	pthread_mutex_lock(&window->lock);

	window->left = 1;

	pthread_mutex_unlock(&window->lock);
}

/*
 * Destroys what a window holds.
 */
void
engine_window_destroy(
	struct engine_window *window)
{
	pthread_cond_destroy(&window->rung);
	pthread_mutex_destroy(&window->lock);
}

/*
 * Sends a request of a kind.
 */
int
engine_window_send(
	struct engine_window *window,
	int kind,
	uint64_t number)
{
	struct wb_idb_request *request;
	int error;

	/* The request. */
	request = wb_idb_request_new(kind);
	if (request == NULL)
		return ENOMEM;
	request->number = number;
	request->connection = 1;
	request->transaction = 1;

	/* Sent, or freed again. */
	error = wb_idb_client_send(window->client, request);
	if (error != 0)
		wb_idb_request_free(request);

	/* Reports what send said. */
	return error;
}

/*
 * Takes the next answer, waiting for a ring.
 */
struct wb_idb_answer *
engine_window_next(
	struct engine_window *window)
{
	struct wb_idb_answer *answer;
	struct timespec deadline;
	unsigned long seen;
	int status;

	deadline_after(&deadline, ENGINE_RIG_WAIT_SECONDS);

	/* Takes; when there is nothing, the next ring comes after this take. */
	for (;;) {
		seen = engine_window_rings(window);
		answer = wb_idb_client_take(window->client);
		if (answer != NULL && answer->kind != WB_IDB_ANSWER_NOTE)
			return answer;

		/* A note is counted and passed over. */
		if (answer != NULL) {
			window_note(window, answer);
			continue;
		}

		/* A ring that came between the count and the take is not waited for again. */
		pthread_mutex_lock(&window->lock);

		status = 0;
		while (window->rings == seen && status == 0)
			status = pthread_cond_timedwait(&window->rung, &window->lock, &deadline);

		pthread_mutex_unlock(&window->lock);

		if (status != 0)
			return NULL;
	}
}

/*
 * Takes the next answer and checks it.
 */
int
engine_window_expect(
	struct engine_window *window,
	int kind,
	uint64_t number,
	int failure)
{
	struct wb_idb_answer *answer;
	int same;

	/* The next one. */
	answer = engine_window_next(window);
	if (answer == NULL)
		return 0;

	/* Of this kind, for this request, with this failure. */
	same = 0;
	if (answer->kind == kind && answer->number == number && answer->failure == failure)
		same = 1;
	wb_idb_answer_free(answer);

	/* Succeeded: whether it is that one. */
	return same;
}

/*
 * Waits until what was sent before is handled.
 */
int
engine_window_barrier(
	struct engine_window *window,
	uint64_t number)
{
	struct wb_idb_request *request;
	int error;
	int same;

	/* A transaction of a connection that is never opened ends as aborted, at once and in order. */
	request = wb_idb_request_new(WB_IDB_REQUEST_BEGIN);
	if (request == NULL)
		return 0;
	request->number = number;
	request->connection = ENGINE_WINDOW_NO_CONNECTION;
	request->transaction = ENGINE_WINDOW_NO_CONNECTION;
	error = wb_idb_client_send(window->client, request);
	if (error != 0) {
		wb_idb_request_free(request);
		return 0;
	}
	same = engine_window_expect(window, WB_IDB_ANSWER_ENDED, number, WB_IDB_FAILURE_ABORTED);

	/* Succeeded: whether the answer came. */
	return same;
}

/*
 * Waits for a number of rings.
 */
int
engine_window_wait_rings(
	struct engine_window *window,
	unsigned long count)
{
	struct timespec deadline;
	unsigned long rings;
	int status;

	deadline_after(&deadline, ENGINE_RIG_WAIT_SECONDS);

	pthread_mutex_lock(&window->lock);

	status = 0;
	while (window->rings < count && status == 0)
		status = pthread_cond_timedwait(&window->rung, &window->lock, &deadline);
	rings = window->rings;

	pthread_mutex_unlock(&window->lock);

	/* Succeeded: whether there were as many. */
	return rings >= count;
}

/*
 * Gives the number of rings.
 */
unsigned long
engine_window_rings(
	struct engine_window *window)
{
	unsigned long rings;

	pthread_mutex_lock(&window->lock);

	rings = window->rings;

	pthread_mutex_unlock(&window->lock);

	/* Succeeded: the count so far. */
	return rings;
}

/* Opens the engine over the queue, with the bench's numbers and maybe its clock. */
static int
rig_engine_open(
	struct engine_rig *rig)
{
	struct wb_idb_io_calls calls;
	int error;

	memset(&calls, 0, sizeof(calls));
	calls.context = rig;
	calls.random = rig_random;
	calls.note = rig_note;
	if (rig->real_clock == 0)
		calls.now_ms = rig_now;
	error = wb_idb_engine_open(rig->queue, &calls, &rig->engine);
	return error;
}

/* The program's note of the engine: keeps the last one. */
static void
rig_note(
	void *context,
	int what,
	const struct wb_buffer *site,
	const struct wb_units *name)
{
	struct engine_rig *rig;
	size_t length;

	(void)what;
	rig = context;
	pthread_mutex_lock(&rig->lock);

	rig->told++;
	length = site->length;
	if (length >= sizeof(rig->told_site))
		length = sizeof(rig->told_site) - 1U;
	memcpy(rig->told_site, site->data, length);
	rig->told_site[length] = '\0';
	rig->told_name = 0;
	if (name != NULL)
		rig->told_name = name->length;

	pthread_mutex_unlock(&rig->lock);
}

/* The bench's clock; a thread other than the owner is counted, and held while the gate is closed. */
static uint64_t
rig_now(
	void *context)
{
	struct engine_rig *rig;
	uint64_t now;
	int own;

	rig = context;

	pthread_mutex_lock(&rig->lock);

	own = pthread_equal(pthread_self(), rig->owner);
	if (own == 0) {
		rig_engine_thread = 1;
		rig->clock_reads++;
		while (rig->gated != 0) {
			rig->held = 1;
			pthread_cond_broadcast(&rig->changed);
			pthread_cond_wait(&rig->changed, &rig->lock);
		}
		rig->held = 0;
	}
	now = rig->now_ms;

	pthread_mutex_unlock(&rig->lock);

	/* Succeeded: the time the test set. */
	return now;
}

/* The bench's random numbers, the same every run. */
static int
rig_random(
	void *context,
	void *bytes,
	size_t length)
{
	struct engine_rig *rig;
	unsigned char *out;
	size_t i;

	rig = context;
	out = bytes;

	pthread_mutex_lock(&rig->lock);

	for (i = 0; i < length; i++) {
		rig->random = rig->random * UINT64_C(6364136223846793005) + 1U;
		out[i] = (unsigned char)(rig->random >> 56);
	}

	pthread_mutex_unlock(&rig->lock);

	/* Succeeded: the bytes are filled. */
	return 0;
}

/* Keeps what a note said, and frees it. */
static void
window_note(
	struct engine_window *window,
	struct wb_idb_answer *answer)
{
	size_t length;

	window->notes++;
	window->note = answer->note;
	length = answer->site.length;
	if (length >= sizeof(window->note_site))
		length = sizeof(window->note_site) - 1U;
	if (length != 0)
		memcpy(window->note_site, answer->site.data, length);
	window->note_site[length] = '\0';
	window->note_name = answer->name.length;
	wb_idb_answer_free(answer);
}

/* The ring of a window: counts, notes the time and fails as often as told. */
static int
window_ring(
	void *context)
{
	struct engine_window *window;
	int result;

	window = context;

	pthread_mutex_lock(&window->lock);

	if (window->rings < ENGINE_WINDOW_TIMES)
		window->ring_ns[window->rings] = real_ns();
	window->rings++;
	if (window->left != 0)
		window->late++;
	result = 0;
	if (window->fail != 0) {
		window->fail--;
		result = ENOMEM;
	}
	pthread_cond_broadcast(&window->rung);

	pthread_mutex_unlock(&window->lock);

	/* Succeeded: whether the ring went through. */
	return result;
}

/* The system's monotonic clock in ns. */
static uint64_t
real_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

/* The wall-clock time a timed wait gives up at. */
static void
deadline_after(
	struct timespec *deadline,
	int seconds)
{
	clock_gettime(CLOCK_REALTIME, deadline);
	deadline->tv_sec += seconds;
}
