/*
 * Checks the computing of an offline context (webaudio/offline.c) with its
 * graph, linked alone with the engine's threads over POSIX: the frames of the
 * buffer, the stops and their errors, going on from them, closing while it
 * computes, waits or stands at a stop, more renderings than there are
 * threads, the news and the wake.
 *
 * Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
 */

#include "webaudio/context.h"
#include "webaudio/graph.h"
#include "webaudio/node.h"
#include "webaudio/offline.h"
#include "webaudio/param.h"
#include "webaudio/source.h"
#include "base/thread.h"
#include "userland/desktop/portable.h"
#include "userland/tests/browser-threads/threads-posix.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The rate every context of the test runs at. */
#define RATE		48000.0

/* The frames of a rendering long enough to be closed while it computes: ten minutes of sound. */
#define LONG_FRAMES	(48000U * 600U)

/* The longest wait for news, in milliseconds, before the check fails. */
#define WAIT_MS		20000U

/* The wakes a watcher counts, written on the computing threads. */
struct watcher {
	int woken;		/* atomic */
};

/* One context, the constant source that feeds it through a gain, and the buffer. */
struct rendering {
	struct webaudio_context *context;
	struct webaudio_node *source;
	struct webaudio_node *gain;
	struct webaudio_buffer *buffer;
	struct watcher watcher;
};

/* The checks that failed. */
static int failures;

static void check(int ok, const char *what);
static void rendering_make(struct rendering *rendering, uint32_t length);
static void rendering_let_go(struct rendering *rendering);
static void watcher_wake(void *owner);
static uint32_t wait_news(struct rendering *rendering, uint32_t wanted);
static int wait_alone(struct rendering *rendering);
static void pause_ms(void);
static int all_are(const struct rendering *rendering, uint32_t first, uint32_t last, float value);
static void check_length(void);
static void check_stops(void);
static void check_stop_errors(void);
static void check_close_running(void);
static void check_close_stopped(void);
static void check_close_queued(void);
static void check_three(void);
static void check_stopped_do_not_block(void);
static void check_ended(void);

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

	check_length();
	check_stops();
	check_stop_errors();
	check_close_running();
	check_close_stopped();
	check_close_queued();
	check_three();
	check_stopped_do_not_block();
	check_ended();

	/* Reports the outcome. */
	if (failures != 0) {
		printf("%d checks failed\n", failures);
		return 1;
	}

	/* Succeeded: every check passed. */
	return 0;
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

/* Makes a stereo context with a started constant source of 1 through a gain of 1, watched, and a buffer of length frames. */
static void
rendering_make(
	struct rendering *rendering,
	uint32_t length)
{
	struct webaudio_node *destination;
	int error;

	memset(rendering, 0, sizeof(*rendering));
	error = webaudio_context_create(RATE, 2, &rendering->context);
	if (error == 0)
		error = webaudio_node_create(rendering->context->graph, &webaudio_kind_constant, &rendering->source);
	if (error == 0)
		error = webaudio_node_create(rendering->context->graph, &webaudio_kind_gain, &rendering->gain);
	if (error == 0)
		error = webaudio_buffer_create(RATE, 2, length, &rendering->buffer);
	if (error != 0) {
		printf("FAIL rendering %d\n", error);
		exit(1);
	}
	destination = webaudio_graph_destination(rendering->context->graph);
	(void)webaudio_connect(rendering->source, 0, rendering->gain, 0);
	(void)webaudio_connect(rendering->gain, 0, destination, 0);
	(void)webaudio_source_start(rendering->source, 0.0);
	webaudio_context_watch(rendering->context, watcher_wake, &rendering->watcher);
}

/* Lets go of a rendering as a page that goes does, without a wait. */
static void
rendering_let_go(
	struct rendering *rendering)
{
	webaudio_context_watch(rendering->context, NULL, NULL);
	webaudio_context_close(rendering->context);
	webaudio_node_release(rendering->source);
	webaudio_node_release(rendering->gain);
	webaudio_buffer_release(rendering->buffer);
	webaudio_context_release(rendering->context);
}

/* Counts a wake. */
static void
watcher_wake(
	void *owner)
{
	struct watcher *watcher;

	watcher = owner;
	(void)portable_atomic_add_fetch(&watcher->woken, 1, PORTABLE_RELEASE);
}

/* Waits for news holding every bit wanted, takes all of it and gives it; 0 when they never came. */
static uint32_t
wait_news(
	struct rendering *rendering,
	uint32_t wanted)
{
	uint32_t gathered;
	uint32_t waited;

	gathered = 0;
	for (waited = 0; waited < WAIT_MS; waited++) {
		gathered |= webaudio_context_take(rendering->context);
		if ((gathered & wanted) == wanted)
			return gathered;
		pause_ms();
	}
	return 0;
}

/* Waits until no thread holds the context: the caller's hold is the only one. */
static int
wait_alone(
	struct rendering *rendering)
{
	uint32_t waited;
	int references;

	for (waited = 0; waited < WAIT_MS; waited++) {
		references = portable_atomic_load(&rendering->context->references, PORTABLE_ACQUIRE);
		if (references == 1)
			return 1;
		pause_ms();
	}
	return 0;
}

/* Sleeps about a millisecond. */
static void
pause_ms(
	void)
{
	struct timespec pause;

	pause.tv_sec = 0;
	pause.tv_nsec = 1000000;
	(void)nanosleep(&pause, NULL);
}

/* Whether the frames from first up to last of both channels are value. */
static int
all_are(
	const struct rendering *rendering,
	uint32_t first,
	uint32_t last,
	float value)
{
	uint32_t frame;
	uint32_t channel;

	for (channel = 0; channel < 2; channel++) {
		for (frame = first; frame < last; frame++) {
			if (rendering->buffer->samples[channel][frame] != value)
				return 0;
		}
	}
	return 1;
}

/* A length that is no multiple of the quantum, and one below a quantum, are filled exactly. */
static void
check_length(void)
{
	struct rendering rendering;
	uint32_t news;
	int error;
	int woken;

	rendering_make(&rendering, 1000);
	check(!webaudio_offline_busy(rendering.context), "1: not busy before the start");
	error = webaudio_offline_start(rendering.context, rendering.buffer);
	check(error == 0, "1: started");
	news = wait_news(&rendering, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0, "1: complete");
	check(all_are(&rendering, 0, 1000, 1.0f), "1: every frame of 1000 is 1");
	woken = portable_atomic_load(&rendering.watcher.woken, PORTABLE_ACQUIRE);
	check(woken >= 1, "1: woken");
	check(wait_alone(&rendering), "1: the thread let the context go");
	check(!webaudio_offline_busy(rendering.context), "1: not busy after the news were taken");
	check(webaudio_offline_start(rendering.context, rendering.buffer) == EALREADY, "1: a second start is refused");
	check(webaudio_offline_resume(rendering.context) == EINVAL, "1: nothing to resume after the end");
	rendering_let_go(&rendering);

	rendering_make(&rendering, 5);
	error = webaudio_offline_start(rendering.context, rendering.buffer);
	news = wait_news(&rendering, WEBAUDIO_NEWS_COMPLETE);
	check(error == 0 && news != 0 && all_are(&rendering, 0, 5, 1.0f), "1: a length below a quantum");
	rendering_let_go(&rendering);
}

/* Stops at 0 and 256; a change made at a stop holds from its frame on. */
static void
check_stops(void)
{
	struct rendering rendering;
	struct webaudio_param *gain;
	uint32_t news;
	int error;

	rendering_make(&rendering, 1000);
	check(webaudio_offline_suspend(rendering.context, 0) == 0, "2: a stop at 0 before the start");
	check(webaudio_offline_suspend(rendering.context, 256) == 0, "2: a stop at 256 before the start");
	check(webaudio_offline_resume(rendering.context) == EINVAL, "2: no resume before the start");
	error = webaudio_offline_start(rendering.context, rendering.buffer);
	check(error == 0, "2: started");

	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0, "2: stopped at 0");
	check(webaudio_offline_stopped(rendering.context), "2: says it stands");
	check(webaudio_graph_frame(rendering.context->graph) == 0, "2: nothing computed at 0");
	check(!webaudio_offline_busy(rendering.context), "2: a stopped one is not busy");
	gain = webaudio_node_param(rendering.gain, 0);
	(void)webaudio_param_write(gain, 0.5f);
	check(webaudio_offline_resume(rendering.context) == 0, "2: resumed at 0");

	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0 && webaudio_graph_frame(rendering.context->graph) == 256, "2: stopped at 256");
	(void)webaudio_param_write(gain, 0.25f);
	check(webaudio_offline_suspend(rendering.context, 128) == EINVAL, "2: a stop behind is refused");
	check(webaudio_offline_suspend(rendering.context, 256) == 0, "2: a stop at the frame reached is accepted");
	check(webaudio_offline_resume(rendering.context) == 0, "2: resumed at 256");
	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0 && webaudio_graph_frame(rendering.context->graph) == 256, "2: stands at 256 again");
	check(webaudio_offline_resume(rendering.context) == 0, "2: resumed again");

	news = wait_news(&rendering, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0, "2: complete");
	check(all_are(&rendering, 0, 256, 0.5f), "2: the first part has the gain of the first stop");
	check(all_are(&rendering, 256, 1000, 0.25f), "2: the rest has the gain of the second");
	check(!webaudio_offline_stopped(rendering.context), "2: not standing after the end");
	rendering_let_go(&rendering);
}

/* The stops that are refused. */
static void
check_stop_errors(void)
{
	struct rendering rendering;
	uint32_t news;
	int error;

	rendering_make(&rendering, 1000);
	check(webaudio_offline_suspend(rendering.context, 512) == 0, "3: a stop");
	check(webaudio_offline_suspend(rendering.context, 512) == EEXIST, "3: the same again");
	check(webaudio_offline_suspend(rendering.context, 128) == 0, "3: an earlier one after a later");
	error = webaudio_offline_start(rendering.context, rendering.buffer);
	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(error == 0 && news != 0 && webaudio_graph_frame(rendering.context->graph) == 128, "3: the earlier comes first");
	check(webaudio_offline_suspend(rendering.context, 1024) == EINVAL, "3: not before the end");
	check(webaudio_offline_suspend(rendering.context, 0) == EINVAL, "3: passed");
	check(webaudio_offline_resume(rendering.context) == 0, "3: resumed");
	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0 && webaudio_graph_frame(rendering.context->graph) == 512, "3: the later follows");
	check(webaudio_offline_resume(rendering.context) == 0, "3: resumed again");
	news = wait_news(&rendering, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0, "3: complete");
	check(webaudio_offline_suspend(rendering.context, 640) == EINVAL, "3: nothing after the end");
	rendering_let_go(&rendering);
}

/* Closing while it computes: it stops, lets go, and tells no end. */
static void
check_close_running(void)
{
	struct rendering rendering;
	uint32_t news;
	int error;

	rendering_make(&rendering, LONG_FRAMES);
	error = webaudio_offline_start(rendering.context, rendering.buffer);
	check(error == 0, "4: started a long one");
	check(webaudio_offline_busy(rendering.context), "4: busy while it computes");
	webaudio_context_watch(rendering.context, NULL, NULL);
	webaudio_context_close(rendering.context);
	check(wait_alone(&rendering), "4: the thread let go after the close");
	news = webaudio_context_take(rendering.context);
	check((news & WEBAUDIO_NEWS_COMPLETE) == 0, "4: no end is told");
	check(!webaudio_offline_busy(rendering.context), "4: not busy");
	rendering_let_go(&rendering);
}

/* Closing one that stands at a stop: the last release frees everything (the leak check sees it). */
static void
check_close_stopped(void)
{
	struct rendering rendering;
	uint32_t news;

	rendering_make(&rendering, 1000);
	(void)webaudio_offline_suspend(rendering.context, 128);
	(void)webaudio_offline_start(rendering.context, rendering.buffer);
	news = wait_news(&rendering, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0, "5: stopped");
	check(wait_alone(&rendering), "5: no thread holds a stopped one");
	rendering_let_go(&rendering);
}

/* Closing one that waits for a thread behind two long ones. */
static void
check_close_queued(void)
{
	struct rendering first;
	struct rendering second;
	struct rendering third;
	int error;

	rendering_make(&first, LONG_FRAMES);
	rendering_make(&second, LONG_FRAMES);
	rendering_make(&third, 1000);
	error = webaudio_offline_start(first.context, first.buffer);
	check(error == 0 && webaudio_offline_start(second.context, second.buffer) == 0, "6: two long ones");
	error = webaudio_offline_start(third.context, third.buffer);
	check(error == 0, "6: a third waits");
	check(webaudio_offline_busy(third.context), "6: a waiting one is busy");
	webaudio_context_watch(third.context, NULL, NULL);
	webaudio_context_close(third.context);
	webaudio_context_watch(first.context, NULL, NULL);
	webaudio_context_close(first.context);
	webaudio_context_watch(second.context, NULL, NULL);
	webaudio_context_close(second.context);
	check(wait_alone(&first) && wait_alone(&second) && wait_alone(&third), "6: all three let go");
	check(third.buffer->samples[0][0] == 0.0f, "6: the closed waiting one computed nothing");
	rendering_let_go(&first);
	rendering_let_go(&second);
	rendering_let_go(&third);
}

/* Three at once all finish, though two threads compute. */
static void
check_three(void)
{
	struct rendering many[3];
	uint32_t index;
	uint32_t news;
	int ok;

	for (index = 0; index < 3; index++)
		rendering_make(&many[index], 48000);
	ok = 1;
	for (index = 0; index < 3; index++) {
		if (webaudio_offline_start(many[index].context, many[index].buffer) != 0)
			ok = 0;
	}
	check(ok, "7: three started");
	for (index = 0; index < 3; index++) {
		news = wait_news(&many[index], WEBAUDIO_NEWS_COMPLETE);
		if (news == 0 || !all_are(&many[index], 0, 48000, 1.0f))
			ok = 0;
	}
	check(ok, "7: three complete");
	for (index = 0; index < 3; index++)
		rendering_let_go(&many[index]);
}

/* Two that stand at a stop keep no thread from a third. */
static void
check_stopped_do_not_block(void)
{
	struct rendering first;
	struct rendering second;
	struct rendering third;
	uint32_t news;

	rendering_make(&first, 1000);
	rendering_make(&second, 1000);
	rendering_make(&third, 1000);
	(void)webaudio_offline_suspend(first.context, 128);
	(void)webaudio_offline_suspend(second.context, 128);
	(void)webaudio_offline_start(first.context, first.buffer);
	(void)webaudio_offline_start(second.context, second.buffer);
	news = wait_news(&first, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0, "8: the first stands");
	news = wait_news(&second, WEBAUDIO_NEWS_SUSPENDED);
	check(news != 0, "8: the second stands");
	(void)webaudio_offline_start(third.context, third.buffer);
	news = wait_news(&third, WEBAUDIO_NEWS_COMPLETE);
	check(news != 0, "8: the third is computed past them");
	rendering_let_go(&first);
	rendering_let_go(&second);
	rendering_let_go(&third);
}

/* A source that ends is told of, before or with the end, and can be taken. */
static void
check_ended(void)
{
	struct rendering rendering;
	uint32_t news;

	rendering_make(&rendering, 1000);
	rendering.source->tag = 7;
	(void)webaudio_source_stop(rendering.source, 256.0 / RATE);
	(void)webaudio_offline_start(rendering.context, rendering.buffer);
	news = wait_news(&rendering, WEBAUDIO_NEWS_COMPLETE | WEBAUDIO_NEWS_ENDED);
	check(news != 0, "9: ended and complete told");
	check(webaudio_graph_ended(rendering.context->graph) == rendering.source, "9: the source is given");
	check(webaudio_graph_ended(rendering.context->graph) == NULL, "9: once");
	check(all_are(&rendering, 0, 256, 1.0f) && all_are(&rendering, 256, 1000, 0.0f), "9: silent after the stop");
	rendering_let_go(&rendering);
}
