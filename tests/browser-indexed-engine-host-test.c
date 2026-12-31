/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests storage/indexed-engine.c, the thread of the IndexedDB engine and the
 * clients' side of it, over the crash store behind the real queue: the order
 * of the answers and the rings from four windows at once, leaving while
 * requests run, a ring that fails, the limits of waiting requests and untaken
 * answers, an idle engine, closing, the databases of memory clients, and
 * every allocation of the sending thread failing.
 *
 * Built with -Wl,--wrap of the allocators (failures on demand) and of
 * wb_idb_site_remove (the databases deleted are counted).
 *
 * Run by tests/browser-indexed-engine-host-test.sh; prints PASS when all
 * pass.
 */

#include "tests/browser-indexed-engine-rig.h"

#include "storage/indexed-engine-internal.h"
#include "storage/indexed-upgrade.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <browser/browser.h>
#include <browser/storage.h>

#include <errno.h>
#include <pthread.h>
#include <sched.h>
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

/* The windows that send at once, and the requests each sends. */
#define ORDER_WINDOWS	4U
#define ORDER_REQUESTS	10000U

/* The threads that leave at once, and how often each does. */
#define LEAVE_THREADS	4U
#define LEAVE_ROUNDS	2500U

/* One thread of the test of leaving. */
struct leaver {
	struct engine_rig *rig;
	struct engine_window *windows;		/* LEAVE_ROUNDS of them, kept until the engine is closed */
	unsigned number;
	unsigned seed;
	unsigned long failures;
};

/* One thread of the test of the order. */
struct sender {
	struct engine_window window;
	uint64_t expected;			/* the number of the next answer of an ordinary request */
	uint64_t expected_open;			/* and of the next one of an OPEN */
	unsigned long answers;
	unsigned long failures;
};

/* The checks that failed, changed by several threads. */
static pthread_mutex_t check_lock = PTHREAD_MUTEX_INITIALIZER;
static unsigned long check_failures;

/* The databases deleted, counted by the wrapper of wb_idb_site_remove on the engine's thread. */
static unsigned long removes;

/*
 * The failure of an allocation on demand, for one thread only: armed, the
 * number of allocations seen and the one that fails.
 */
static __thread int alloc_armed;
static __thread size_t alloc_count;
static __thread size_t alloc_fail_at;

void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);
void *__real_realloc(void *pointer, size_t size);
void *__wrap_malloc(size_t size);
void *__wrap_calloc(size_t count, size_t size);
void *__wrap_realloc(void *pointer, size_t size);
enum wb_idb_result __real_wb_idb_site_remove(struct wb_idb_site *site, const struct wb_units *name);
enum wb_idb_result __wrap_wb_idb_site_remove(struct wb_idb_site *site, const struct wb_units *name);

static void check_failed(int line, const char *condition);
static int alloc_fails(void);
static void test_order(void);
static void *order_main(void *argument);
static void order_check(struct sender *sender, struct wb_idb_answer *answer);
static int order_kind(uint64_t number);
static uint64_t order_next(uint64_t number, int open);
static void test_leave(void);
static void *leave_main(void *argument);
static void test_ring_failure(void);
static void test_request_limit(void);
static int send_weighing(struct engine_window *window, int kind, uint64_t number, size_t bytes);
static void test_answer_limit(void);
static void test_idle(void);
static void test_close(void);
static void *close_main(void *argument);
static int never_ring(void *context);
static void test_memory_databases(void);
static void make_database(struct wb_idb_store *store, const char *key, const char *name);
static void upgrade_done(void *context, enum wb_idb_result result);
static void test_allocations(void);
static uint64_t cpu_ns(void);
static void pause_ms(unsigned milliseconds);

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
	test_order();
	printf("order: done\n");
	test_leave();
	printf("leave: done\n");
	test_ring_failure();
	printf("ring failure: done\n");
	test_request_limit();
	printf("request limit: done\n");
	test_answer_limit();
	printf("answer limit: done\n");
	test_idle();
	printf("idle: done\n");
	test_close();
	printf("close: done\n");
	test_memory_databases();
	printf("memory databases: done\n");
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
 * Fails on demand, else reallocates.
 */
void *
__wrap_realloc(
	void *pointer,
	size_t size)
{
	void *made;

	/* The one that is to fail. */
	if (alloc_fails() != 0)
		return NULL;
	made = __real_realloc(pointer, size);
	return made;
}

/*
 * Counts a delete of a database, then does it.
 */
enum wb_idb_result
__wrap_wb_idb_site_remove(
	struct wb_idb_site *site,
	const struct wb_units *name)
{
	enum wb_idb_result result;

	/* Counted first, then the real delete. */
	(void)__atomic_add_fetch(&removes, 1UL, __ATOMIC_SEQ_CST);
	result = __real_wb_idb_site_remove(site, name);
	return result;
}

/* Counts a failed check. */
static void
check_failed(
	int line,
	const char *condition)
{
	pthread_mutex_lock(&check_lock);

	check_failures++;
	if (check_failures <= 20UL)
		printf("FAIL: line %d: %s\n", line, condition);

	pthread_mutex_unlock(&check_lock);
}

/* Tells whether this allocation is the one to fail. */
static int
alloc_fails(void)
{
	if (alloc_armed == 0)
		return 0;
	alloc_count++;
	return alloc_count == alloc_fail_at;
}

/*
 * Four windows on four threads send ten thousand requests each: every request
 * that has an answer gets exactly one and there are no more rings than answers.
 * The answers of the opens come in the order the opens were sent, and so do
 * those of the other requests; an open waits at its door, so that its answer
 * may come after those of later requests.
 */
static void
test_order(void)
{
	static struct sender senders[ORDER_WINDOWS];
	struct engine_rig rig;
	pthread_t threads[ORDER_WINDOWS];
	char key[16];
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);

	/* A window each, then all at once. */
	for (i = 0; i < ORDER_WINDOWS; i++) {
		memset(&senders[i], 0, sizeof(senders[i]));
		senders[i].expected = order_next(1, 0);
		senders[i].expected_open = order_next(1, 1);
		snprintf(key, sizeof(key), "order-%u", i);
		CHECK(engine_window_open(&rig, &senders[i].window, key, 0) == 0);
	}

	/* Each on its own thread. */
	for (i = 0; i < ORDER_WINDOWS; i++)
		CHECK(pthread_create(&threads[i], NULL, order_main, &senders[i]) == 0);
	for (i = 0; i < ORDER_WINDOWS; i++)
		CHECK(pthread_join(threads[i], NULL) == 0);

	/* What each saw. */
	for (i = 0; i < ORDER_WINDOWS; i++) {
		CHECK(senders[i].failures == 0);
		CHECK(senders[i].answers > 0);
		CHECK(engine_window_rings(&senders[i].window) <= senders[i].answers);
		CHECK(wb_idb_client_take(senders[i].window.client) == NULL);
		engine_window_leave(&senders[i].window);
	}

	engine_rig_close(&rig);
	for (i = 0; i < ORDER_WINDOWS; i++)
		engine_window_destroy(&senders[i].window);
}

/* One window of the test of the order: sends, takes now and then, then takes the rest. */
static void *
order_main(
	void *argument)
{
	struct sender *sender;
	struct wb_idb_answer *answer;
	uint64_t number;
	unsigned long wanted;
	int error;

	sender = argument;

	/* Sends them all, taking what is there now and then. */
	wanted = 0;
	for (number = 1; number <= ORDER_REQUESTS; number++) {
		error = engine_window_send(&sender->window, order_kind(number), number);
		if (error != 0)
			sender->failures++;
		if (order_kind(number) != WB_IDB_REQUEST_COMMIT)
			wanted++;
		if (number % 101U != 0)
			continue;
		while ((answer = wb_idb_client_take(sender->window.client)) != NULL)
			order_check(sender, answer);
	}

	/* The rest, after the rings. */
	while (sender->answers < wanted) {
		answer = engine_window_next(&sender->window);
		if (answer == NULL) {
			sender->failures++;
			break;
		}
		order_check(sender, answer);
	}
	return NULL;
}

/* Checks that an answer is the one that is due. */
static void
order_check(
	struct sender *sender,
	struct wb_idb_answer *answer)
{
	uint64_t *expected;
	int failure;
	int kind;
	int open;

	/* Opens and the others each come in their own order. */
	open = order_kind(answer->number) == WB_IDB_REQUEST_OPEN;
	expected = open ? &sender->expected_open : &sender->expected;

	/* A BEGIN is of a connection that is not there, so its transaction ends aborted. */
	kind = WB_IDB_ANSWER_RESULT;
	failure = WB_IDB_FAILURE_UNKNOWN;
	if (order_kind(answer->number) == WB_IDB_REQUEST_BEGIN) {
		kind = WB_IDB_ANSWER_ENDED;
		failure = WB_IDB_FAILURE_ABORTED;
	}

	/* The number, the kind and the failure. */
	if (answer->number != *expected || answer->kind != kind || answer->failure != failure)
		sender->failures++;
	*expected = order_next(answer->number + 1U, open);
	sender->answers++;
	wb_idb_answer_free(answer);
}

/* The first number from one on whose request has an answer and is (open not 0) or is not an OPEN. */
static uint64_t
order_next(
	uint64_t number,
	int open)
{
	int kind;

	for (;; number++) {
		kind = order_kind(number);
		if (kind == WB_IDB_REQUEST_COMMIT)
			continue;
		if ((kind == WB_IDB_REQUEST_OPEN) == (open != 0))
			return number;
	}
}

/* The kind of the request of a number: a mix with and without answers. */
static int
order_kind(
	uint64_t number)
{
	if (number % 11U == 0)
		return WB_IDB_REQUEST_COMMIT;
	if (number % 7U == 0)
		return WB_IDB_REQUEST_BEGIN;
	if (number % 13U == 0)
		return WB_IDB_REQUEST_OPEN;
	return WB_IDB_REQUEST_ESTIMATE;
}

/*
 * Ten thousand windows send and leave at random moments: no ring comes after
 * leave returns, and nothing is leaked (the address sanitizer's check).
 */
static void
test_leave(void)
{
	static struct engine_window windows[LEAVE_THREADS][LEAVE_ROUNDS];
	static struct leaver leavers[LEAVE_THREADS];
	struct engine_rig rig;
	pthread_t threads[LEAVE_THREADS];
	unsigned long late;
	unsigned i;
	unsigned j;

	CHECK(engine_rig_open(&rig, 0, 1) == 0);

	/* The threads, each with its own windows. */
	for (i = 0; i < LEAVE_THREADS; i++) {
		leavers[i].rig = &rig;
		leavers[i].windows = windows[i];
		leavers[i].number = i;
		leavers[i].seed = 12345U + i;
		leavers[i].failures = 0;
		CHECK(pthread_create(&threads[i], NULL, leave_main, &leavers[i]) == 0);
	}

	/* All through. */
	for (i = 0; i < LEAVE_THREADS; i++) {
		CHECK(pthread_join(threads[i], NULL) == 0);
		CHECK(leavers[i].failures == 0);
	}

	/* The engine has read every leave by the time it is closed. */
	engine_rig_close(&rig);

	/* No window was rung after it left. */
	late = 0;
	for (i = 0; i < LEAVE_THREADS; i++) {
		for (j = 0; j < LEAVE_ROUNDS; j++) {
			late += windows[i][j].late;
			engine_window_destroy(&windows[i][j]);
		}
	}
	CHECK(late == 0);
}

/* One thread of the test of leaving. */
static void *
leave_main(
	void *argument)
{
	struct leaver *leaver;
	struct engine_window *window;
	struct wb_idb_answer *answer;
	char key[16];
	unsigned round;
	unsigned requests;
	unsigned timing;
	unsigned i;
	int error;

	leaver = argument;
	snprintf(key, sizeof(key), "leave-%u", leaver->number % 2U);

	/* A window a round: open, send a few, maybe take, wait a little or not, leave. */
	for (round = 0; round < LEAVE_ROUNDS; round++) {
		window = &leaver->windows[round];
		error = engine_window_open(leaver->rig, window, key, (int)(round % 2U));
		if (error != 0) {
			leaver->failures++;
			continue;
		}

		/* Now and then the ring fails, so that leaving meets a ring to try again. */
		if (rand_r(&leaver->seed) % 8 == 0) {
			pthread_mutex_lock(&window->lock);
			window->fail = 1;
			pthread_mutex_unlock(&window->lock);
		}

		requests = (unsigned)rand_r(&leaver->seed) % 8U;
		for (i = 0; i < requests; i++) {
			error = engine_window_send(window, WB_IDB_REQUEST_ESTIMATE, i + 1U);
			if (error != 0)
				leaver->failures++;
		}

		/* The moment of leaving varies. */
		timing = (unsigned)rand_r(&leaver->seed) % 4U;
		if (timing == 1U)
			sched_yield();
		if (timing == 2U)
			usleep((useconds_t)(rand_r(&leaver->seed) % 100));
		if (timing == 3U) {
			answer = wb_idb_client_take(window->client);
			wb_idb_answer_free(answer);
		}
		engine_window_leave(window);
	}
	return NULL;
}

/*
 * A ring that fails three times is tried again every 50 ms; the fourth
 * delivers, and no more come.
 */
static void
test_ring_failure(void)
{
	struct engine_window window;
	struct engine_rig rig;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 1) == 0);
	CHECK(engine_window_open(&rig, &window, "ring", 0) == 0);
	window.fail = 3;

	/* The answer rings until the ring goes through. */
	CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, 1) == 0);
	CHECK(engine_window_wait_rings(&window, 4));
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_UNKNOWN));

	/* The tries were 50 ms apart (the engine's clock counts whole ms). */
	for (i = 1; i < 4; i++)
		CHECK(window.ring_ns[i] - window.ring_ns[i - 1U] >= UINT64_C(49000000));

	/* Nothing more rings. */
	pause_ms(200);
	CHECK(engine_window_rings(&window) == 4);

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * The requests of a client that wait are bounded; COMMIT passes anyway, and
 * the room comes back when they are done.
 */
static void
test_request_limit(void)
{
	struct engine_window window;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, "limit", 0) == 0);

	/* One that alone is too large. */
	CHECK(send_weighing(&window, WB_IDB_REQUEST_ESTIMATE, 1, 300U * 1024U * 1024U) == ENOBUFS);

	/* The thread is held, so that what is sent stays counted. */
	engine_rig_gate(&rig, 1);
	CHECK(send_weighing(&window, WB_IDB_REQUEST_ESTIMATE, 2, 200U * 1024U * 1024U) == 0);
	CHECK(engine_rig_wait_held(&rig));
	CHECK(send_weighing(&window, WB_IDB_REQUEST_ESTIMATE, 3, 100U * 1024U * 1024U) == ENOBUFS);
	CHECK(send_weighing(&window, WB_IDB_REQUEST_COMMIT, 4, 100U * 1024U * 1024U) == 0);
	engine_rig_gate(&rig, 0);

	/* Once they are done there is room again. */
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 2, WB_IDB_FAILURE_UNKNOWN));
	CHECK(engine_window_barrier(&window, 5));
	CHECK(send_weighing(&window, WB_IDB_REQUEST_ESTIMATE, 6, 200U * 1024U * 1024U) == 0);
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 6, WB_IDB_FAILURE_UNKNOWN));

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/* Sends a request that counts bytes of value it does not have (the engine reads none yet). */
static int
send_weighing(
	struct engine_window *window,
	int kind,
	uint64_t number,
	size_t bytes)
{
	struct wb_idb_request *request;
	int error;

	request = wb_idb_request_new(kind);
	if (request == NULL)
		return ENOMEM;
	request->number = number;
	request->value.length = bytes;
	error = wb_idb_client_send(window->client, request);
	if (error != 0)
		wb_idb_request_free(request);
	return error;
}

/*
 * Answers not taken are counted; a take that goes below the limit wakes the
 * engine.
 */
static void
test_answer_limit(void)
{
	struct engine_window window;
	struct engine_rig rig;
	struct wb_idb_answer *answer;
	unsigned long reads;
	unsigned long after;
	unsigned i;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &window, "answers", 0) == 0);
	CHECK(engine_window_barrier(&window, 1));

	/* Two large answers put the client over the limit. */
	CHECK(idb_engine_client_full(window.client) == 0);
	for (i = 0; i < 2; i++) {
		answer = wb_idb_answer_new(WB_IDB_ANSWER_RESULT);
		CHECK(answer != NULL);
		answer->number = i + 2U;
		answer->bytes = 200U * 1024U * 1024U;
		idb_engine_post(window.client, answer);
	}
	CHECK(idb_engine_client_full(window.client) == 1);

	/* The engine goes to sleep: its reads of the clock stop. */
	do {
		reads = engine_rig_clock_reads(&rig);
		pause_ms(100);
	} while (engine_rig_clock_reads(&rig) != reads);

	/* The take that frees the room wakes it. */
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 2, WB_IDB_FAILURE_NONE));
	CHECK(idb_engine_client_full(window.client) == 0);
	for (i = 0; i < 100U; i++) {
		after = engine_rig_clock_reads(&rig);
		if (after != reads)
			break;
		pause_ms(100);
	}
	CHECK(engine_rig_clock_reads(&rig) != reads);
	CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 3, WB_IDB_FAILURE_NONE));

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * Without requests there is no thread, or it sleeps: a second costs the
 * process less than 10 ms.
 */
static void
test_idle(void)
{
	struct engine_window window;
	struct engine_rig rig;
	unsigned long started;
	unsigned long before;
	unsigned long joined;
	uint64_t cpu;

	browser_threads_posix_counts(&before, &joined);
	CHECK(engine_rig_open(&rig, 0, 1) == 0);
	CHECK(engine_window_open(&rig, &window, "idle", 0) == 0);

	/* Only the storage thread before the first request. */
	browser_threads_posix_counts(&started, &joined);
	CHECK(started == before + 1U);

	/* The first request starts the engine's; then it sleeps. */
	CHECK(engine_window_barrier(&window, 1));
	browser_threads_posix_counts(&started, &joined);
	CHECK(started == before + 2U);
	pause_ms(100);
	cpu = cpu_ns();
	pause_ms(1000);
	cpu = cpu_ns() - cpu;
	printf("idle: %lu us of CPU in a second\n", (unsigned long)(cpu / 1000U));
	CHECK(cpu < UINT64_C(10000000));

	engine_window_leave(&window);
	engine_rig_close(&rig);
	engine_window_destroy(&window);
}

/*
 * Closing with requests left and windows that did not leave, without a
 * thread, and while a send comes in.
 */
static void
test_close(void)
{
	static struct engine_window windows[3];
	struct engine_window late;
	struct engine_window idle;
	struct engine_rig rig;
	struct wb_idb_client *client;
	pthread_t closer;
	unsigned long started;
	unsigned long joined;
	unsigned long before;
	uint64_t number;
	unsigned i;
	int error;

	/* Nothing. */
	wb_idb_engine_close(NULL);
	wb_idb_client_leave(NULL);
	CHECK(wb_idb_client_take(NULL) == NULL);

	/* Requests left and windows that stayed: all handled or dropped, and the thread joined. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	for (i = 0; i < 3; i++) {
		CHECK(engine_window_open(&rig, &windows[i], "close", (int)(i % 2U)) == 0);
		for (number = 1; number <= 1000U; number++)
			CHECK(engine_window_send(&windows[i], order_kind(number), number) == 0);
	}
	engine_rig_close(&rig);
	browser_threads_posix_counts(&started, &joined);
	CHECK(started == joined);
	for (i = 0; i < 3; i++)
		engine_window_destroy(&windows[i]);

	/* No request: no thread is ever made. */
	browser_threads_posix_counts(&before, &joined);
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &idle, "close", 0) == 0);
	CHECK(engine_window_open(&rig, &late, "close", 1) == 0);
	engine_window_leave(&late);
	engine_rig_close(&rig);
	browser_threads_posix_counts(&started, &joined);
	CHECK(started == before + 1U);
	CHECK(started == joined);
	engine_window_destroy(&idle);
	engine_window_destroy(&late);

	/* Memory only, with no queue. */
	CHECK(engine_rig_open(&rig, 1, 0) == 0);
	CHECK(engine_window_open(&rig, &idle, "close", 0) == 0);
	CHECK(engine_window_barrier(&idle, 1));
	engine_window_leave(&idle);
	engine_rig_close(&rig);
	engine_window_destroy(&idle);

	/* A closing engine refuses; the thread is held so that the close waits meanwhile. */
	CHECK(engine_rig_open(&rig, 0, 0) == 0);
	CHECK(engine_window_open(&rig, &idle, "close", 0) == 0);
	engine_rig_gate(&rig, 1);
	CHECK(engine_window_send(&idle, WB_IDB_REQUEST_ESTIMATE, 1) == 0);
	CHECK(engine_rig_wait_held(&rig));
	CHECK(pthread_create(&closer, NULL, close_main, &rig) == 0);
	error = 0;
	for (i = 0; i < 100000U && error == 0; i++) {
		error = engine_window_send(&idle, WB_IDB_REQUEST_CLOSE, i + 2U);
		usleep(100);
	}
	CHECK(error == ECANCELED);
	client = NULL;
	CHECK(wb_idb_client_open(rig.engine, (const unsigned char *)"x", 1, 0, never_ring, NULL, &client) == ECANCELED);
	CHECK(client == NULL);
	engine_rig_gate(&rig, 0);
	CHECK(pthread_join(closer, NULL) == 0);
	rig.engine = NULL;
	engine_rig_close(&rig);
	engine_window_destroy(&idle);
}

/* Closes the engine of a bench on a thread of its own. */
static void *
close_main(
	void *argument)
{
	struct engine_rig *rig;

	rig = argument;
	wb_idb_engine_close(rig->engine);
	return NULL;
}

/* A ring of a client that is never made. */
static int
never_ring(
	void *context)
{
	(void)context;
	return 0;
}

/*
 * The databases of memory clients are deleted when the last memory client of
 * their storage key leaves, and only then.
 */
static void
test_memory_databases(void)
{
	struct engine_window first;
	struct engine_window second;
	struct engine_window other;
	struct engine_window normal;
	struct engine_rig rig;

	CHECK(engine_rig_open(&rig, 0, 0) == 0);

	/* The memory store is filled before the thread starts, which then sees it. */
	CHECK(wb_idb_store_open(NULL, NULL, &rig.engine->memory) == WB_IDB_OK);
	make_database(rig.engine->memory, "m-key", "d1");
	make_database(rig.engine->memory, "m-other", "d2");

	CHECK(engine_window_open(&rig, &first, "m-key", 1) == 0);
	CHECK(engine_window_open(&rig, &second, "m-key", 1) == 0);
	CHECK(engine_window_open(&rig, &other, "m-other", 1) == 0);
	CHECK(engine_window_open(&rig, &normal, "m-key", 0) == 0);
	CHECK(engine_window_barrier(&first, 1));
	CHECK(engine_window_barrier(&second, 1));
	CHECK(engine_window_barrier(&other, 1));

	/* The first of two: nothing is deleted.  Two round trips pass the reap. */
	engine_window_leave(&first);
	CHECK(engine_window_barrier(&normal, 1));
	CHECK(engine_window_barrier(&normal, 2));
	CHECK(__atomic_load_n(&removes, __ATOMIC_SEQ_CST) == 0UL);

	/* The last one of the key: its database goes. */
	engine_window_leave(&second);
	CHECK(engine_window_barrier(&normal, 3));
	CHECK(engine_window_barrier(&normal, 4));
	CHECK(__atomic_load_n(&removes, __ATOMIC_SEQ_CST) == 1UL);

	/* A normal client deletes nothing, and a close drops the rest without deleting. */
	engine_window_leave(&normal);
	engine_rig_close(&rig);
	CHECK(__atomic_load_n(&removes, __ATOMIC_SEQ_CST) == 1UL);

	engine_window_destroy(&first);
	engine_window_destroy(&second);
	engine_window_destroy(&other);
	engine_window_destroy(&normal);
}

/* Makes a database of a storage key in a memory store. */
static void
make_database(
	struct wb_idb_store *store,
	const char *key,
	const char *name)
{
	struct wb_idb_database *database;
	struct wb_idb_transaction *transaction;
	struct wb_idb_site *site;
	struct wb_units units;
	enum wb_idb_result done;
	size_t i;

	wb_units_init(&units);
	for (i = 0; name[i] != '\0'; i++)
		CHECK(wb_units_append_code_point(&units, (unsigned char)name[i]) == 0);
	CHECK(wb_idb_site_open(store, (const unsigned char *)key, strlen(key), &site) == WB_IDB_OK);
	database = NULL;
	CHECK(wb_idb_site_new(site, &units, &database) == WB_IDB_OK);
	transaction = NULL;
	CHECK(wb_idb_upgrade_open(database, 1, &transaction) == WB_IDB_OK);
	done = WB_IDB_FAILED;
	wb_idb_upgrade_commit(transaction, upgrade_done, &done);
	CHECK(done == WB_IDB_OK);
	CHECK(wb_idb_site_created(site, database, done) == WB_IDB_OK);
	wb_idb_site_leave(site, database);
	wb_units_release(&units);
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

/*
 * Every allocation the calling thread makes while opening an engine, a client
 * and sending fails once: an error comes back, a later send works, and nothing
 * is leaked.
 */
static void
test_allocations(void)
{
	struct engine_window window;
	struct wb_crash_store *store;
	struct wb_storage_queue *queue;
	struct wb_idb_request *request;
	struct wb_idb_engine *engine;
	struct engine_rig rig;
	size_t fail_at;
	unsigned long no_thread;
	int injected;
	int opened;
	int failed;
	int error;

	no_thread = 0;
	for (fail_at = 1; fail_at < 10000U; fail_at++) {
		CHECK(wb_crash_store_create(&store) == 0);
		CHECK(wb_storage_queue_open(wb_crash_store_calls(), store, &queue) == 0);
		memset(&rig, 0, sizeof(rig));
		pthread_mutex_init(&rig.lock, NULL);
		pthread_cond_init(&rig.changed, NULL);
		failed = 0;
		opened = 0;
		memset(&window, 0, sizeof(window));
		request = NULL;
		engine = NULL;

		/* The injection covers the three steps. */
		alloc_count = 0;
		alloc_fail_at = fail_at;
		alloc_armed = 1;
		error = wb_idb_engine_open(queue, NULL, &engine);
		if (error != 0) {
			CHECK(engine == NULL);
			failed = 1;
		} else {
			rig.engine = engine;
			error = engine_window_open(&rig, &window, "alloc", 0);
			opened = 1;
			if (error != 0) {
				CHECK(window.client == NULL);
				failed = 1;
			} else {
				request = wb_idb_request_new(WB_IDB_REQUEST_ESTIMATE);
				if (request == NULL) {
					failed = 1;
				} else {
					request->number = 1;
					error = wb_idb_client_send(window.client, request);
					if (error != 0) {
						CHECK(error == ENOMEM || error == EAGAIN);
						if (error == EAGAIN)
							no_thread++;
						failed = 1;
					}
				}
			}
		}
		injected = alloc_count >= alloc_fail_at;
		alloc_armed = 0;
		CHECK(failed == injected);

		/* A send that failed is made again, and answered. */
		if (window.client != NULL) {
			if (failed != 0 && request != NULL)
				CHECK(wb_idb_client_send(window.client, request) == 0);
			if (request == NULL)
				CHECK(engine_window_send(&window, WB_IDB_REQUEST_ESTIMATE, 1) == 0);
			CHECK(engine_window_expect(&window, WB_IDB_ANSWER_RESULT, 1, WB_IDB_FAILURE_UNKNOWN));
			engine_window_leave(&window);
		} else {
			wb_idb_request_free(request);
		}

		wb_idb_engine_close(engine);
		if (opened != 0)
			engine_window_destroy(&window);
		wb_storage_queue_close(queue);
		wb_crash_store_destroy(store);
		pthread_cond_destroy(&rig.changed);
		pthread_mutex_destroy(&rig.lock);

		/* Past the last allocation: done. */
		if (injected == 0)
			break;
	}
	printf("allocations: %lu tried, %lu without a thread\n", (unsigned long)(fail_at - 1U), no_thread);
	CHECK(fail_at > 5U);
	CHECK(no_thread > 0UL);
}

/* The CPU time of the process so far. */
static uint64_t
cpu_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &now);
	return (uint64_t)now.tv_sec * UINT64_C(1000000000) + (uint64_t)now.tv_nsec;
}

/* Lets so much real time pass. */
static void
pause_ms(
	unsigned milliseconds)
{
	usleep((useconds_t)milliseconds * 1000U);
}
