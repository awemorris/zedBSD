/*
 * Checks the shared Web Audio context (webaudio/context.c) with its graph,
 * linked alone with the engine's threads over POSIX: its number and its
 * graph, the count of its holders, failed allocations, the news and the wake,
 * the request to close, two threads letting go the last holds at once and a
 * watcher taken away while another thread tells news.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate every context of the test runs at. */
#define RATE		48000.0

/* The rounds of each race between threads. */
#define ROUNDS		10000

/* The stack of a thread of a race. */
#define STACK		(256U * 1024U)

/* What a wake counts for, freed as soon as nobody watches. */
struct watcher {
	int woken;
};

/* The allocations of the engine left to succeed; -1 for all. */
static int allocations_left = -1;

/* The checks that failed. */
static int failures;

/* Set to end the thread that tells news. */
static int telling_over;

void *webaudio_test_malloc(size_t size);
void *webaudio_test_calloc(size_t count, size_t size);
void *webaudio_test_realloc(void *pointer, size_t size);

static int allocation_allowed(void);
static void check(int ok, const char *what);
static struct webaudio_context *context_new(void);
static void watcher_wake(void *owner);
static void release_one(void *argument);
static void tell_until_over(void *argument);
static void check_create(void);
static void check_refused(void);
static void check_memory(void);
static void check_holds(void);
static void check_news(void);
static void check_close(void);
static void check_last_holds(void);
static void check_watch_race(void);

/*
 * Runs every check.
 */
int
main(
	void)
{
	int error;

	/* The engine takes the program's threads before it makes a mutex. */
	error = browser_threads_set(browser_threads_posix());
	if (error != 0) {
		printf("FAIL threads table\n");
		return 1;
	}

	check_create();
	check_refused();
	check_memory();
	check_holds();
	check_news();
	check_close();
	check_last_holds();
	check_watch_race();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
}

/* Allocates for the engine unless a failure was asked. */
void *
webaudio_test_malloc(
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return malloc(size);
}

/* Allocates zeroed memory unless a failure was asked. */
void *
webaudio_test_calloc(
	size_t count,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return calloc(count, size);
}

/* Grows memory unless a failure was asked. */
void *
webaudio_test_realloc(
	void *pointer,
	size_t size)
{
	int allowed;

	allowed = allocation_allowed();
	if (!allowed)
		return NULL;
	return realloc(pointer, size);
}

/* Counts down to the failing allocation. */
static int
allocation_allowed(
	void)
{
	/* No failure was asked. */
	if (allocations_left < 0)
		return 1;

	/* The one that fails, and every one after it. */
	if (allocations_left == 0)
		return 0;

	allocations_left--;
	return 1;
}

/* Prints one check and counts a failure. */
static void
check(
	int ok,
	const char *what)
{
	if (ok) {
		printf("ok   %s\n", what);
	} else {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* Makes a stereo context, ending the test where that fails. */
static struct webaudio_context *
context_new(
	void)
{
	struct webaudio_context *context;
	int error;

	error = webaudio_context_create(RATE, 2, &context);
	if (error != 0) {
		printf("FAIL context create %d\n", error);
		exit(1);
	}
	return context;
}

/* Counts a wake of a watcher. */
static void
watcher_wake(
	void *owner)
{
	struct watcher *watcher;

	watcher = owner;
	watcher->woken++;
}

/* Lets one hold of a context go. */
static void
release_one(
	void *argument)
{
	webaudio_context_release(argument);
}

/* Tells news of a context until asked to end. */
static void
tell_until_over(
	void *argument)
{
	int over;

	over = 0;
	while (!over) {
		webaudio_context_tell(argument, WEBAUDIO_NEWS_ENDED);
		over = portable_atomic_load(&telling_over, PORTABLE_ACQUIRE);
	}
}

/* A new context has its number, its rate and a graph of its channels. */
static void
check_create(
	void)
{
	struct webaudio_context *first;
	struct webaudio_context *second;
	struct webaudio_node *destination;

	first = context_new();
	second = context_new();
	destination = webaudio_graph_destination(first->graph);
	check(first->number != 0 && second->number != 0 && first->number != second->number, "1: each context has its own number, never 0");
	check(first->rate == RATE && first->channels == 2 && destination->channel_count == 2, "1: its rate and channels");
	check(first->references == 1 && !webaudio_context_closing(first), "1: held once, not closing");
	webaudio_context_release(first);
	webaudio_context_release(second);
}

/* A context of a graph that cannot be made is not made. */
static void
check_refused(
	void)
{
	struct webaudio_context *context;
	int rate;
	int channels;

	rate = webaudio_context_create(0.0, 2, &context);
	check(rate == EINVAL && context == NULL, "2: a rate of 0 is refused");
	channels = webaudio_context_create(RATE, 0, &context);
	check(channels == ERANGE && context == NULL, "2: no channels are refused");
}

/* Each allocation that fails leaves nothing behind. */
static void
check_memory(
	void)
{
	struct webaudio_context *context;
	int allowed;
	int error;
	int failed;

	/* Every allocation in turn, until one context is made. */
	failed = 1;
	for (allowed = 0; allowed < 100; allowed++) {
		allocations_left = allowed;
		error = webaudio_context_create(RATE, 2, &context);
		allocations_left = -1;
		if (error == 0)
			break;
		if (error != ENOMEM || context != NULL) {
			failed = 0;
			break;
		}
	}
	check(failed && error == 0 && allowed > 1, "3: every failed allocation reports ENOMEM");
	webaudio_context_release(context);
}

/* The graph and its nodes stay while any holder does. */
static void
check_holds(
	void)
{
	struct webaudio_context *context;
	struct webaudio_context *again;
	struct webaudio_node *node;
	int error;

	/* A running source that nothing releases goes with the graph. */
	context = context_new();
	error = webaudio_node_create(context->graph, &webaudio_kind_constant, &node);
	check(error == 0, "4: a node of the graph");
	(void)webaudio_source_start(node, 0.0);
	again = webaudio_context_keep(context);
	webaudio_context_release(context);
	check(again == context && webaudio_graph_count(context->graph) == 2, "4: the graph stays while held");
	/* The sanitizer reports what the last release leaves; releasing nothing does nothing. */
	webaudio_context_release(context);
	webaudio_context_release(NULL);
}

/* News gathers, wakes the watcher and is taken once. */
static void
check_news(
	void)
{
	struct webaudio_context *context;
	struct watcher watcher;
	uint32_t news;
	uint32_t none;

	context = context_new();
	memset(&watcher, 0, sizeof(watcher));
	webaudio_context_tell(context, WEBAUDIO_NEWS_ENDED);
	webaudio_context_watch(context, watcher_wake, &watcher);
	check(watcher.woken == 0, "5: nobody watched yet, nobody woken");
	webaudio_context_tell(context, WEBAUDIO_NEWS_SUSPENDED);
	webaudio_context_tell(context, WEBAUDIO_NEWS_SUSPENDED);
	check(watcher.woken == 2, "5: each tell wakes the watcher");
	news = webaudio_context_take(context);
	none = webaudio_context_take(context);
	check(news == (WEBAUDIO_NEWS_ENDED | WEBAUDIO_NEWS_SUSPENDED) && none == 0, "5: the news add up and are taken once");
	webaudio_context_watch(context, NULL, NULL);
	webaudio_context_tell(context, WEBAUDIO_NEWS_COMPLETE);
	news = webaudio_context_take(context);
	check(watcher.woken == 2 && news == WEBAUDIO_NEWS_COMPLETE, "5: watching nobody, no wake but the news");
	webaudio_context_release(context);
}

/* A close is asked and seen. */
static void
check_close(
	void)
{
	struct webaudio_context *context;
	int before;
	int after;

	context = context_new();
	before = webaudio_context_closing(context);
	webaudio_context_close(context);
	after = webaudio_context_closing(context);
	check(before == 0 && after == 1, "6: closing once asked");
	webaudio_context_release(context);
}

/* Two threads let go the last two holds at once. */
static void
check_last_holds(
	void)
{
	struct webaudio_context *context;
	struct wb_thread first;
	struct wb_thread second;
	int round;
	int started;
	int error;

	/* The sanitizer reports a graph freed twice, used after it or left. */
	started = 0;
	for (round = 0; round < ROUNDS; round++) {
		context = context_new();
		(void)webaudio_context_keep(context);
		error = wb_thread_start("release", STACK, release_one, context, &first);
		if (error != 0)
			break;
		error = wb_thread_start("release", STACK, release_one, context, &second);
		if (error != 0) {
			wb_thread_join(&first);
			break;
		}
		wb_thread_join(&first);
		wb_thread_join(&second);
		started++;
	}
	check(started == ROUNDS, "7: two threads release the last holds, over and over");
}

/* A watcher is taken away and freed while another thread tells news. */
static void
check_watch_race(
	void)
{
	struct webaudio_context *context;
	struct wb_thread teller;
	struct watcher *watcher;
	int round;
	int woken;
	int error;

	context = context_new();
	portable_atomic_store(&telling_over, 0, PORTABLE_RELEASE);
	error = wb_thread_start("tell", STACK, tell_until_over, context, &teller);
	if (error != 0) {
		check(0, "8: a telling thread");
		webaudio_context_release(context);
		return;
	}

	/* A wake after the watcher was let go would use freed memory. */
	woken = 0;
	for (round = 0; round < ROUNDS; round++) {
		watcher = calloc(1, sizeof(*watcher));
		if (watcher == NULL)
			break;
		webaudio_context_watch(context, watcher_wake, watcher);
		webaudio_context_watch(context, NULL, NULL);
		woken += watcher->woken;
		free(watcher);
	}

	portable_atomic_store(&telling_over, 1, PORTABLE_RELEASE);
	wb_thread_join(&teller);
	check(round == ROUNDS, "8: watching nobody ends the wakes while news are told");
	printf("     %d wakes reached a watcher\n", woken);
	webaudio_context_release(context);
}
