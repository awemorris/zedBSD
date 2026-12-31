/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the compiling of a module on a parse thread
 * (libbrowser/wasm/compile-job.c): a valid module, a wrong one (with the error
 * the reading and checking at once give of it), compilings dropped before,
 * while and after they run, the bound of the bytes that wait, and a program
 * without parse threads.  The modules are written here: functions () -> i32 of
 * some 4 KiB each.  browser-wasm-compile-job-host-test.sh links it with
 * -Wl,--wrap=wb_job_queue, so that the queue can be made to refuse.
 */

#include "wasm/compile-job.h"
#include "wasm/validate.h"
#include "base/job.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* The functions of a small module (some 2 MiB) and of a large one (some 16 MiB). */
#define SMALL_FUNCTIONS		512U
#define LARGE_FUNCTIONS		4000U

/* The instructions of a function, in pairs "i32.const 1; drop". */
#define BODY_PAIRS		1400U

/* The host of the test: how often it was woken. */
struct test_host {
	int woken;
};

/* The wakes of every host, under the lock. */
static pthread_mutex_t test_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t test_woke = PTHREAD_COND_INITIALIZER;

/* Set to make the queue refuse, as in a program without threads. */
static int test_refuse_queue;

static int failures;

int __real_wb_job_queue(struct wb_job *job);
int __wrap_wb_job_queue(struct wb_job *job);

static void check(int passed, const char *what);
static void test_wake(void *host);
static void test_wait(struct test_host *host);
static int test_woken(struct test_host *host);
static size_t append(uint8_t *bytes, size_t at, const void *from, size_t length);
static size_t append_number(uint8_t *bytes, size_t at, uint32_t number);
static uint8_t *make_module(uint32_t functions, int wrong, size_t *length);
static void test_valid(void);
static void test_wrong(void);
static void test_many(void);
static void test_drops(void);
static int test_free_of_all(void);
static void test_limit(void);
static void test_without_threads(void);
static int stop_at_third(void *context);
static void test_stop(void);

/* The queue, unless it is made to refuse. */
int
__wrap_wb_job_queue(
	struct wb_job *job)
{
	int error;

	/* A program without threads. */
	if (test_refuse_queue)
		return ENOTSUP;

	/* The real one. */
	error = __real_wb_job_queue(job);
	return error;
}

int
main(void)
{
	int status;

	/* The engine's threads. */
	status = browser_threads_set(browser_threads_posix());
	if (status != 0) {
		printf("compile job: no threads\n");
		return 1;
	}

	/* Each group. */
	test_valid();
	test_wrong();
	test_many();
	test_drops();
	test_limit();
	test_without_threads();
	test_stop();

	/* The verdict. */
	if (failures != 0) {
		printf("compile job: %d failed\n", failures);
		return 1;
	}
	printf("compile job: all passed\n");
	return 0;
}

/* Reports one check. */
static void
check(
	int passed,
	const char *what)
{
	/* Only failures are listed. */
	if (passed)
		return;
	failures++;
	printf("FAIL: %s\n", what);
}

/* The host's wake: counted, and told to whoever waits. */
static void
test_wake(
	void *host)
{
	struct test_host *woken;

	pthread_mutex_lock(&test_lock);
	woken = host;
	woken->woken++;
	pthread_cond_broadcast(&test_woke);
	pthread_mutex_unlock(&test_lock);
}

/* Waits until a host was woken. */
static void
test_wait(
	struct test_host *host)
{
	pthread_mutex_lock(&test_lock);
	while (host->woken == 0)
		pthread_cond_wait(&test_woke, &test_lock);
	pthread_mutex_unlock(&test_lock);
}

/* Reports how often a host was woken. */
static int
test_woken(
	struct test_host *host)
{
	int woken;

	pthread_mutex_lock(&test_lock);
	woken = host->woken;
	pthread_mutex_unlock(&test_lock);

	return woken;
}

/* Puts bytes at a place and reports the place after them. */
static size_t
append(
	uint8_t *bytes,
	size_t at,
	const void *from,
	size_t length)
{
	memcpy(bytes + at, from, length);
	return at + length;
}

/* Puts an unsigned number, seven bits a byte. */
static size_t
append_number(
	uint8_t *bytes,
	size_t at,
	uint32_t number)
{
	uint8_t low;

	do {
		low = (uint8_t)(number & 0x7fU);
		number >>= 7;
		if (number != 0U)
			low |= 0x80U;
		bytes[at++] = low;
	} while (number != 0U);

	return at;
}

/* Makes a module of functions () -> i32 that answer 7; the last one is wrong when asked.  Never fails (the test ends). */
static uint8_t *
make_module(
	uint32_t functions,
	int wrong,
	size_t *length)
{
	static const uint8_t header[] = {0x00U, 0x61U, 0x73U, 0x6dU, 0x01U, 0x00U, 0x00U, 0x00U};
	static const uint8_t type[] = {0x01U, 0x05U, 0x01U, 0x60U, 0x00U, 0x01U, 0x7fU};
	uint8_t *bytes;
	uint8_t *body;
	uint8_t *declared;
	uint8_t *code;
	size_t body_length;
	size_t declared_length;
	size_t code_length;
	size_t at;
	uint32_t index;

	/* One body, with the end a good function has. */
	body = malloc(1U + BODY_PAIRS * 3U + 3U);
	if (body == NULL)
		exit(2);
	body[0] = 0x00U;
	for (index = 0U; index < BODY_PAIRS; index++) {
		body[1U + index * 3U] = 0x41U;
		body[2U + index * 3U] = 0x01U;
		body[3U + index * 3U] = 0x1aU;
	}
	body[1U + BODY_PAIRS * 3U] = 0x41U;
	body[2U + BODY_PAIRS * 3U] = 0x07U;
	body[3U + BODY_PAIRS * 3U] = 0x0bU;
	body_length = 1U + BODY_PAIRS * 3U + 3U;

	/* The function section: the count, then type 0 for each. */
	declared = calloc(1U, 8U + functions);
	code = malloc(8U + (size_t)functions * (body_length + 4U));
	bytes = malloc(64U + (size_t)functions * (body_length + 6U));
	if (declared == NULL || code == NULL || bytes == NULL)
		exit(2);
	declared_length = append_number(declared, 0U, functions);
	declared_length += functions;

	/* The code section: each body with its size; the last one gives an i64 when it is wrong. */
	code_length = append_number(code, 0U, functions);
	for (index = 0U; index < functions; index++) {
		code_length = append_number(code, code_length, (uint32_t)body_length);
		code_length = append(code, code_length, body, body_length);
	}
	if (wrong)
		code[code_length - 3U] = 0x42U;

	/* The module. */
	at = append(bytes, 0U, header, sizeof(header));
	at = append(bytes, at, type, sizeof(type));
	bytes[at++] = 0x03U;
	at = append_number(bytes, at, (uint32_t)declared_length);
	at = append(bytes, at, declared, declared_length);
	bytes[at++] = 0x0aU;
	at = append_number(bytes, at, (uint32_t)code_length);
	at = append(bytes, at, code, code_length);

	free(body);
	free(declared);
	free(code);
	*length = at;
	return bytes;
}

/* A valid module comes to a module of its functions, and one wake. */
static void
test_valid(void)
{
	struct test_host host;
	struct wasm_compiling *compiling;
	struct wasm_shared_module *shared;
	struct wasm_error error;
	uint8_t *bytes;
	size_t length;
	uint64_t done;
	int status;
	int woken;

	/* The compiling keeps a copy, so the bytes may go at once. */
	host.woken = 0;
	bytes = make_module(SMALL_FUNCTIONS, 0, &length);
	status = wasm_compiling_new(bytes, length, &compiling);
	check(status == 0, "valid: new");
	if (status != 0)
		return;
	memset(bytes, 0, length);
	free(bytes);
	wasm_compiling_start(compiling, test_wake, &host);
	test_wait(&host);

	/* Its end has a place, and the module is taken. */
	done = wasm_compiling_done(compiling);
	check(done != 0U, "valid: done");
	shared = NULL;
	status = wasm_compiling_take(compiling, &shared, &error);
	check(status == 0 && shared != NULL, "valid: take");
	if (shared != NULL)
		check(shared->module->function_count == SMALL_FUNCTIONS, "valid: functions");
	wasm_compiling_drop(compiling);
	wasm_shared_module_release(shared);
	woken = test_woken(&host);
	check(woken == 1, "valid: one wake");
}

/* A wrong module comes to the error the reading and checking at once give. */
static void
test_wrong(void)
{
	struct test_host host;
	struct wasm_compiling *compiling;
	struct wasm_shared_module *shared;
	struct wasm_module *module;
	struct wasm_error error;
	struct wasm_error expected;
	uint8_t *bytes;
	size_t length;
	int status;
	int same;

	/* What the check says of it at once. */
	bytes = make_module(SMALL_FUNCTIONS, 1, &length);
	status = wasm_module_read(bytes, length, &module, &expected);
	check(status == 0, "wrong: read at once");
	status = wasm_module_check(module, &expected);
	check(status == EINVAL, "wrong: refused at once");
	same = strncmp(expected.text, "Compiling function #511 failed: ", strlen("Compiling function #511 failed: "));
	check(same == 0, "wrong: the last function");
	wasm_module_free(module);

	/* The same from a thread. */
	host.woken = 0;
	status = wasm_compiling_new(bytes, length, &compiling);
	check(status == 0, "wrong: new");
	free(bytes);
	wasm_compiling_start(compiling, test_wake, &host);
	test_wait(&host);
	shared = NULL;
	status = wasm_compiling_take(compiling, &shared, &error);
	check(status == EINVAL && shared == NULL, "wrong: take");
	same = strcmp(error.text, expected.text);
	check(same == 0 && error.offset == expected.offset, "wrong: the same error");
	wasm_compiling_drop(compiling);
}

/* Several at once end each with a place of its own, and are dropped without being taken. */
static void
test_many(void)
{
	struct test_host hosts[8];
	struct wasm_compiling *compilings[8];
	uint8_t *bytes;
	size_t length;
	uint64_t places[8];
	unsigned index;
	unsigned other;
	int status;
	int distinct;

	/* Eight of the same bytes. */
	bytes = make_module(64U, 0, &length);
	for (index = 0; index < 8U; index++) {
		hosts[index].woken = 0;
		status = wasm_compiling_new(bytes, length, &compilings[index]);
		check(status == 0, "many: new");
		wasm_compiling_start(compilings[index], test_wake, &hosts[index]);
	}
	free(bytes);

	/* Each wakes its own host and has its own place. */
	distinct = 1;
	for (index = 0; index < 8U; index++) {
		test_wait(&hosts[index]);
		places[index] = wasm_compiling_done(compilings[index]);
		for (other = 0; other < index; other++) {
			if (places[other] == places[index])
				distinct = 0;
		}
		if (places[index] == 0U)
			distinct = 0;
	}
	check(distinct, "many: places of their own");

	/* A done one dropped untaken frees its module. */
	for (index = 0; index < 8U; index++)
		wasm_compiling_drop(compilings[index]);
}

/* Dropped before it starts, while it waits and while it runs: none wakes, and all bytes are given back. */
static void
test_drops(void)
{
	struct test_host hosts[4];
	struct wasm_compiling *compilings[4];
	uint8_t *bytes;
	size_t length;
	unsigned index;
	int status;
	int woken;
	int freed;

	bytes = make_module(LARGE_FUNCTIONS, 0, &length);

	/* One never started. */
	status = wasm_compiling_new(bytes, length, &compilings[0]);
	check(status == 0, "drop: new");
	wasm_compiling_drop(compilings[0]);

	/* Four started at once: two run, two wait (one processor: one runs); each dropped at once. */
	for (index = 0; index < 4U; index++) {
		hosts[index].woken = 0;
		status = wasm_compiling_new(bytes, length, &compilings[index]);
		check(status == 0, "drop: new again");
		wasm_compiling_start(compilings[index], test_wake, &hosts[index]);
	}
	usleep(20000);
	for (index = 0; index < 4U; index++)
		wasm_compiling_drop(compilings[index]);
	free(bytes);

	/* The threads free what they ran, and then all the bytes may wait again. */
	freed = test_free_of_all();
	check(freed, "drop: every byte given back");

	/* None was done when it was dropped (each takes far longer than the wait), so none tells anybody. */
	woken = 0;
	for (index = 0; index < 4U; index++) {
		status = test_woken(&hosts[index]);
		woken += status;
	}
	check(woken == 0, "drop: a dropped compiling wakes nobody");
}

/* Waits, at most ten seconds, until the whole bound may wait again: 4 of 64 MiB. */
static int
test_free_of_all(void)
{
	struct wasm_compiling *compilings[4];
	uint8_t *bytes;
	unsigned index;
	unsigned made;
	unsigned tries;
	int status;

	bytes = calloc(1U, 64U * 1024U * 1024U);
	if (bytes == NULL)
		exit(2);

	/* Tried again until the threads have freed theirs. */
	for (tries = 0; tries < 1000U; tries++) {
		made = 0U;
		for (index = 0; index < 4U; index++) {
			status = wasm_compiling_new(bytes, 64U * 1024U * 1024U, &compilings[index]);
			if (status != 0)
				break;
			made++;
		}
		for (index = 0; index < made; index++)
			wasm_compiling_drop(compilings[index]);
		if (made == 4U) {
			free(bytes);
			return 1;
		}
		usleep(10000);
	}
	free(bytes);

	return 0;
}

/* The bytes that wait are bounded at 256 MiB on a 64-bit machine. */
static void
test_limit(void)
{
	struct wasm_compiling *compilings[4];
	struct wasm_compiling *more;
	uint8_t *bytes;
	unsigned index;
	int status;

	bytes = calloc(1U, 64U * 1024U * 1024U);
	if (bytes == NULL)
		exit(2);

	/* Four of 64 MiB fill the bound. */
	for (index = 0; index < 4U; index++) {
		status = wasm_compiling_new(bytes, 64U * 1024U * 1024U, &compilings[index]);
		check(status == 0, "limit: four fit");
	}
	status = wasm_compiling_new(bytes, 1U, &more);
	check(status == E2BIG, "limit: one byte more is refused");

	/* One dropped makes room. */
	wasm_compiling_drop(compilings[0]);
	status = wasm_compiling_new(bytes, 64U * 1024U * 1024U, &compilings[0]);
	check(status == 0, "limit: room again");
	for (index = 0; index < 4U; index++)
		wasm_compiling_drop(compilings[index]);

	/* One larger than the bound is refused, whatever waits. */
	status = wasm_compiling_new(bytes, (size_t)WASM_COMPILING_MAX_64 + 1U, &more);
	check(status == E2BIG, "limit: larger than the bound");
	free(bytes);
}

/* Without parse threads the compiling is done where it is started, and wakes there. */
static void
test_without_threads(void)
{
	struct test_host host;
	struct wasm_compiling *compiling;
	struct wasm_shared_module *shared;
	struct wasm_error error;
	uint8_t *bytes;
	size_t length;
	uint64_t done;
	int status;
	int woken;

	host.woken = 0;
	bytes = make_module(SMALL_FUNCTIONS, 0, &length);
	status = wasm_compiling_new(bytes, length, &compiling);
	check(status == 0, "no threads: new");
	free(bytes);
	test_refuse_queue = 1;
	wasm_compiling_start(compiling, test_wake, &host);
	test_refuse_queue = 0;

	/* Done on return. */
	woken = test_woken(&host);
	done = wasm_compiling_done(compiling);
	check(woken == 1 && done != 0U, "no threads: done at once");
	shared = NULL;
	status = wasm_compiling_take(compiling, &shared, &error);
	check(status == 0 && shared != NULL, "no threads: take");
	wasm_compiling_drop(compiling);
	wasm_shared_module_release(shared);
}

/* Says to stop before the third function. */
static int
stop_at_third(
	void *context)
{
	unsigned *asked;

	asked = context;
	(*asked)++;
	return *asked >= 3U;
}

/* A check that is told to stop ends with ECANCELED, at the function asked about. */
static void
test_stop(void)
{
	struct wasm_module *module;
	struct wasm_error error;
	uint8_t *bytes;
	size_t length;
	unsigned asked;
	int status;

	bytes = make_module(SMALL_FUNCTIONS, 0, &length);
	status = wasm_module_read(bytes, length, &module, &error);
	check(status == 0, "stop: read");
	asked = 0U;
	status = wasm_module_check_until(module, stop_at_third, &asked, &error);
	check(status == ECANCELED && asked == 3U, "stop: ended at the third");
	wasm_module_free(module);
	free(bytes);
}
