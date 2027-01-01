/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of which telling a window's commit answers, and that each
 * frame callback is sent once (compose_tell, compose_tell_early,
 * compose_completed, compose_shown, kwl_compose_client_gone and
 * kwl_compose_answered in userland/desktop/wayland/compose.c), with made-up
 * times and two windows.
 *
 * At 60 Hz the interval is 16666 us, and every frame takes 5800 us.  A window
 * whose image still waits when a frame takes its callbacks keeps its earlier
 * telling: its answer is measured from there, once.  A telling that no answer
 * can be measured against is counted as lost.  An answer of 14000 us shown
 * two blanks after its telling is slow (14000 + 5800 + 3000 need two blanks,
 * the frame alone one), and one of 5000 us shown after one is on time.
 *
 * At the early pace a frame's callbacks go as it is given, and none when it is
 * shown, whatever the pace has become by then; a window whose image still waits
 * keeps its callbacks for the frame that shows it.
 *
 * A window out of sight (kwl_suspended_surface, faked from its mark) is not
 * told by a frame and is not awaited.
 */

#include "userland/desktop/wayland/compose.c"

#include <stdio.h>
#include <string.h>

/* The interval at 60 Hz and the frames' time, in microseconds. */
#define INTERVAL	16666U
#define COST		5800U

/* The callback objects the commits of a case take, one each. */
#define CALLBACKS	32U

/* The server, the compositor's state and the client with its two windows, the slow one and the fast one. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;
static struct kwl_client test_client;
static struct kwl_object test_slow;
static struct kwl_object test_fast;

/* The callback objects given out, and how many. */
static struct kwl_object test_callbacks[CALLBACKS];
static unsigned test_used;

/* The callbacks sent, and those retired with their client, by their place above. */
static unsigned test_sent[CALLBACKS];
static unsigned test_retired[CALLBACKS];

/* The time the faked clock says. */
static uint64_t test_now;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

static void check(unsigned long long got, unsigned long long want, const char *name);
static void start(void);
static void commit(struct kwl_object *surface);
static void adopt(struct kwl_object *surface);
static void draw(uint64_t number);
static void done(uint64_t number);
static void shown(uint64_t number);
static uint64_t both_told(void);
static void case_pending(void);
static void case_still_pending(void);
static void case_taken_before_telling(void);
static void case_replaced_before_telling(void);
static unsigned sent_once(void);
static void early_frames(void);
static void case_early(void);
static void case_early_image_waits(void);
static void case_early_ends_on_the_way(void);
static void case_early_begins_on_the_way(void);
static void case_early_client_gone(void);
static void case_resting(void);

/* The functions compose.c calls on these paths, faked. */
uint64_t kwl_microseconds(void) { return test_now; }
uint64_t kwl_milliseconds(void) { return test_now / 1000U; }
uint64_t kwl_cycles(void) { return test_now; }
int kwl_suspended_surface(struct kwl_object *surface) { return surface->suspended != 0U; }
struct kwl_object *kwl_desktop_surface(struct kwl_server *server) { (void)server; return NULL; }
int kwl_log_frames(struct kwl_server *server) { (void)server; return 0; }
void kwl_overlay_frame_shown(struct kwl_server *server, uint64_t number, unsigned judged) { (void)server; (void)number; (void)judged; }
void kwl_overlay_frame_done(struct kwl_server *server, struct kwl_frame_slot *slot, int result) { (void)server; (void)slot; (void)result; }
void kwl_buffers_returned(struct kwl_server *server) { (void)server; }
void kwl_layers_complete(struct kwl_server *server, uint64_t generation) { (void)server; (void)generation; }
void kwl_shot_complete(struct kwl_server *server) { (void)server; }
void kwl_screenshot_complete(struct kwl_server *server) { (void)server; }
void kwl_heads_presented(struct kwl_server *server, const struct kwl_render_outcome *outcome) { (void)server; (void)outcome; }

void kwl_buffers_client_gone(struct kwl_server *server, struct kwl_client *client) { (void)server; (void)client; }
void kwl_object_destroy(struct kwl_object *object) { test_retired[object - test_callbacks]++; }

/* Sends the callbacks: each is counted, and the list is emptied. */
void
kwl_callbacks_done(
	struct kwl_object **list)
{
	struct kwl_object *next;

	while (*list != NULL) {
		next = (*list)->callback_next;
		(*list)->callback_next = NULL;
		test_sent[*list - test_callbacks]++;
		*list = next;
	}
}

/* Runs every case and reports. */
int
main(void)
{
	case_pending();
	case_still_pending();
	case_taken_before_telling();
	case_replaced_before_telling();
	case_early();
	case_early_image_waits();
	case_early_ends_on_the_way();
	case_early_begins_on_the_way();
	case_early_client_gone();
	case_resting();

	if (failures != 0U) {
		printf("wayland-frame-pace-told-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}

	printf("wayland-frame-pace-told-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* One check of a value. */
static void
check(
	unsigned long long got,
	unsigned long long want,
	const char *name)
{
	checks++;
	if (got != want) {
		failures++;
		printf("FAIL %s: got %llu, want %llu\n", name, got, want);
	}
}

/* Starts a case: a 60 Hz output with present fences, and two windows never told. */
static void
start(void)
{
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_compose, 0, sizeof(test_compose));
	memset(&test_client, 0, sizeof(test_client));
	memset(&test_slow, 0, sizeof(test_slow));
	memset(&test_fast, 0, sizeof(test_fast));
	memset(test_callbacks, 0, sizeof(test_callbacks));
	memset(test_sent, 0, sizeof(test_sent));
	memset(test_retired, 0, sizeof(test_retired));
	test_used = 0U;
	test_now = 1000000U;
	test_server.compose = &test_compose;
	test_server.refresh = 60000U;
	test_server.clients = &test_client;
	test_client.objects = &test_slow;
	test_slow.next = &test_fast;
	test_slow.client = &test_client;
	test_fast.client = &test_client;
	test_slow.kind = KWL_SURFACE;
	test_fast.kind = KWL_SURFACE;
	test_compose.shown_started = 1U;
}

/* A window commits with a frame callback; its image waits to be taken. */
static void
commit(
	struct kwl_object *surface)
{
	surface->commit_us = test_now;
	surface->ready = 1U;
	test_callbacks[test_used].client = surface->client;
	test_callbacks[test_used].callback_next = surface->committed_callbacks;
	surface->committed_callbacks = &test_callbacks[test_used];
	test_used++;
}

/* A window's committed image is taken, as adopt_commit does. */
static void
adopt(
	struct kwl_object *surface)
{
	surface->ready = 0U;
	kwl_compose_answered(&test_server, surface);
}

/* A frame of both windows is given, as kwl_compose_draw does. */
static void
draw(
	uint64_t number)
{
	struct kwl_render_job job;
	struct kwl_object *windows[2];

	memset(&job, 0, sizeof(job));
	job.number = number;
	windows[0] = &test_slow;
	windows[1] = &test_fast;
	test_compose.slots[0].start_us = test_now;
	test_compose.slots[0].start_ms = test_now / 1000U;
	test_compose.in_flight = 1U;
	compose_tell(&test_server, windows, 2U, &job);
	compose_tell_early(&test_server);
}

/* A frame's drawing completes. */
static void
done(
	uint64_t number)
{
	struct kwl_render_message message;

	memset(&message, 0, sizeof(message));
	message.number = number;
	message.job.number = number;
	message.want_kind = KWL_RENDER_FRAME;
	compose_completed(&test_server, &message);
}

/* A frame is shown on the output. */
static void
shown(
	uint64_t number)
{
	struct kwl_render_message message;

	memset(&message, 0, sizeof(message));
	message.number = number;
	message.shown_key = KWL_RENDER_SHOWN_OUTPUT;
	compose_shown(&test_server, &message);
}

/* The first frame, with both windows: both are told when it is shown; returns that time. */
static uint64_t
both_told(void)
{
	start();
	commit(&test_slow);
	commit(&test_fast);
	adopt(&test_slow);
	adopt(&test_fast);
	draw(1U);
	test_now += COST;
	done(1U);
	test_now = 1000000U + INTERVAL;
	shown(1U);

	check(test_slow.pace_told_us, test_now, "slow told");
	check(test_fast.pace_told_us, test_now, "fast told");
	return test_now;
}

/*
 * A frame drawn for the fast window while the slow one's image waits keeps the
 * slow one's telling, and its answer is counted as slow.
 */
static void
case_pending(void)
{
	uint64_t told;

	told = both_told();
	test_now = told + 3000U;
	commit(&test_fast);
	test_now = told + 4000U;
	commit(&test_slow);
	test_now = told + 5000U;
	adopt(&test_fast);

	/* The fast window's frame takes the slow one's callbacks too. */
	test_now = told + 6000U;
	draw(2U);
	check(test_slow.pace_told_us, told, "pending keeps the telling");
	test_now += COST;
	done(2U);

	/* The slow window's image is taken: its answer is from its first telling. */
	test_now = told + 14000U;
	adopt(&test_slow);
	check(test_compose.pace.answer.told_us, told, "pending answer from");
	check(test_slow.pace_told_us, 0U, "pending answered");

	/* Told again when the frame is shown, the answer counted once. */
	test_now = told + INTERVAL;
	shown(2U);
	check(test_slow.pace_told_us, told + INTERVAL, "pending told again");
	test_now = told + 18000U;
	draw(3U);
	test_now += COST;
	done(3U);
	test_now = told + 2U * INTERVAL;
	shown(3U);

	check(test_server.perf.pace.samples, 2U, "pending samples");
	check(test_server.perf.pace.slow, 1U, "pending slow");
	check(test_server.perf.pace.queued, 0U, "pending queued");
	check(test_server.perf.pace.lost, 0U, "pending lost");
}

/* The frame that took the callbacks is shown before the image is taken: the new telling is lost. */
static void
case_still_pending(void)
{
	uint64_t told;

	told = both_told();
	test_now = told + 3000U;
	commit(&test_fast);
	test_now = told + 4000U;
	commit(&test_slow);
	test_now = told + 5000U;
	adopt(&test_fast);
	test_now = told + 6000U;
	draw(2U);
	test_now += COST;
	done(2U);
	test_now = told + INTERVAL;
	shown(2U);
	check(test_server.perf.pace.lost, 1U, "still pending lost");
	check(test_slow.pace_told_us, told, "still pending keeps the telling");

	/* Taken after: measured from the first telling, and only once. */
	test_now = told + 20000U;
	adopt(&test_slow);
	check(test_compose.pace.answer.told_us, told, "still pending answer from");
	check(test_compose.pace.answer.ready_us, told + 20000U, "still pending answer ready");
	test_now = told + 22000U;
	adopt(&test_slow);
	check(test_compose.pace.answer.ready_us, told + 20000U, "answered once");
	draw(3U);
	test_now += COST;
	done(3U);
	test_now = told + 2U * INTERVAL;
	shown(3U);

	check(test_server.perf.pace.samples, 2U, "still pending samples");
	check(test_server.perf.pace.slow, 1U, "still pending slow");
	check(test_server.perf.pace.lost, 1U, "still pending lost after");
}

/* Callbacks of a commit taken before the telling go with a later frame: the telling is lost. */
static void
case_taken_before_telling(void)
{
	start();
	commit(&test_slow);
	adopt(&test_slow);
	draw(1U);
	commit(&test_slow);
	adopt(&test_slow);
	test_now += COST;
	done(1U);
	test_now = 1000000U + INTERVAL;
	shown(1U);
	check(test_slow.pace_told_us, test_now, "before: told");

	draw(2U);
	check(test_server.perf.pace.lost, 1U, "before: lost");
	check(test_slow.pace_told_us, 0U, "before: forgotten");
	check(test_slow.pace_number, 2U, "before: told by the later frame");
}

/* Newer callbacks taken before the telling was made: the older frame's telling is lost. */
static void
case_replaced_before_telling(void)
{
	start();
	commit(&test_slow);
	adopt(&test_slow);
	draw(1U);
	commit(&test_slow);
	adopt(&test_slow);
	draw(2U);
	check(test_server.perf.pace.lost, 1U, "replaced: lost");
	test_now = 1000000U + INTERVAL;
	shown(1U);
	check(test_slow.pace_told_us, 0U, "replaced: not told by the older");
	test_now += INTERVAL;
	shown(2U);
	check(test_slow.pace_told_us, test_now, "replaced: told by the newer");
}

/* Counts the callbacks sent, and checks that none was sent twice. */
static unsigned
sent_once(void)
{
	unsigned index;
	unsigned count;

	count = 0U;
	for (index = 0U; index < CALLBACKS; index++) {
		if (test_sent[index] > 1U)
			check(test_sent[index], 1U, "a callback sent twice");
		count += test_sent[index];
	}

	return count;
}

/* Starts a case at the early pace, long before it is judged. */
static void
early_frames(void)
{
	start();
	test_compose.pace.refresh_mhz = 60000U;
	test_compose.pace.early = 1U;
	test_compose.pace.slow = ~0U;
	test_compose.pace.answered_us = test_now;
}

/* The callbacks go as the frame is given, once; the answer is measured from there. */
static void
case_early(void)
{
	uint64_t told;

	early_frames();
	commit(&test_slow);
	commit(&test_fast);
	adopt(&test_slow);
	adopt(&test_fast);
	told = test_now;
	draw(1U);
	check(sent_once(), 2U, "early: sent as given");
	check(test_slow.pace_told_us, told, "early: told as given");
	check(kwl_compose_holds(&test_server), 1U, "early: the next is held");
	test_now += COST;
	done(1U);

	/* The answer comes before the frame is shown. */
	test_now = told + 9000U;
	commit(&test_slow);
	adopt(&test_slow);
	test_now = told + INTERVAL;
	shown(1U);
	check(sent_once(), 2U, "early: none when shown");
	check(test_slow.pace_told_us, 0U, "early: not told again");
	check(kwl_compose_holds(&test_server), 0U, "early: not held");
	draw(2U);
	check(sent_once(), 3U, "early: the next frame's");
	test_now += COST;
	done(2U);
	test_now = told + 2U * INTERVAL;
	shown(2U);
	check(sent_once(), 3U, "early: the next frame's once");
	check(test_server.perf.pace.early, 1U, "early: counted");
	check(test_server.perf.pace.slow, 0U, "early: not slow");
	check(test_compose.showing, 0U, "early: all shown");
}

/* A window whose image still waits is told by the frame that shows it, not by the one before. */
static void
case_early_image_waits(void)
{
	early_frames();
	commit(&test_slow);
	commit(&test_fast);
	adopt(&test_fast);
	draw(1U);
	check(test_sent[0], 0U, "waits: not sent");
	check(test_sent[1], 1U, "waits: the other sent");
	check(test_slow.awaited, 1U, "waits: awaited");
	test_now += COST;
	done(1U);
	test_now += INTERVAL;
	shown(1U);
	check(test_sent[0], 0U, "waits: not sent when shown");

	/* Another commit takes its place, and both callbacks go with the image shown. */
	commit(&test_slow);
	adopt(&test_slow);
	draw(2U);
	check(test_sent[0], 1U, "waits: sent with its image");
	check(test_sent[2], 1U, "waits: and the later one");
	check(sent_once(), 3U, "waits: each once");
}

/* The pace ends (the output lost its refresh) between a frame's giving and its showing. */
static void
case_early_ends_on_the_way(void)
{
	early_frames();
	commit(&test_slow);
	adopt(&test_slow);
	commit(&test_fast);
	draw(1U);
	check(sent_once(), 1U, "ends: sent as given");
	test_server.refresh = 0U;
	test_now += COST;
	done(1U);
	check(test_compose.pace.early, 0U, "ends: ordinary");
	test_now += INTERVAL;
	shown(1U);
	check(sent_once(), 1U, "ends: none when shown");

	/* The window kept for its image is told at the ordinary pace: once shown. */
	adopt(&test_fast);
	draw(2U);
	check(sent_once(), 1U, "ends: not as given");
	shown(2U);
	check(sent_once(), 2U, "ends: once shown");
}

/* The pace becomes early between a frame's giving and its showing. */
static void
case_early_begins_on_the_way(void)
{
	start();
	commit(&test_slow);
	adopt(&test_slow);
	draw(1U);
	check(sent_once(), 0U, "begins: not as given");
	test_compose.pace.refresh_mhz = 60000U;
	test_compose.pace.early = 1U;
	test_compose.pace.answered_us = test_now;
	test_now += INTERVAL;
	shown(1U);
	check(sent_once(), 1U, "begins: once shown");
	commit(&test_slow);
	adopt(&test_slow);
	draw(2U);
	check(sent_once(), 2U, "begins: the next as given");

	/* The records go with the render thread: nothing is sent again. */
	compose_told_flush(&test_server);
	check(sent_once(), 2U, "begins: none at the end");
	check(test_compose.showing, 0U, "begins: none showing");
}

/* A client goes while a frame of its own is on the way: what was sent stays sent, what was not is retired. */
static void
case_early_client_gone(void)
{
	early_frames();
	commit(&test_slow);
	adopt(&test_slow);
	draw(1U);
	kwl_compose_client_gone(&test_server, &test_client);
	shown(1U);
	check(test_sent[0], 1U, "gone: sent");
	check(test_retired[0], 0U, "gone: not retired after");

	/* At the ordinary pace its callback is still in the record. */
	start();
	commit(&test_slow);
	adopt(&test_slow);
	draw(1U);
	kwl_compose_client_gone(&test_server, &test_client);
	shown(1U);
	check(test_sent[0], 0U, "gone: not sent");
	check(test_retired[0], 1U, "gone: retired");
}

/* A window out of sight is not in the frame: its callbacks stay and the pacing does not wait for it. */
static void
case_resting(void)
{
	/* The slow window was awaited before it rested. */
	start();
	commit(&test_slow);
	adopt(&test_slow);
	test_slow.suspended = 1U;
	test_slow.awaited = 1U;
	test_server.awaiting = 1U;
	draw(1U);
	check(test_server.awaiting, 0U, "resting: no window awaited");
	check(test_slow.awaited, 0U, "resting: not awaited");
	check(test_slow.committed_callbacks != NULL, 1U, "resting: callback kept");
	check(test_slow.pace_number, 0U, "resting: not told");
	test_now += COST;
	done(1U);
	test_now = 1000000U + INTERVAL;
	shown(1U);
	check(test_sent[0], 0U, "resting: not sent by the frame");

	/* A seen window beside it is told as before. */
	start();
	test_slow.suspended = 1U;
	commit(&test_slow);
	commit(&test_fast);
	adopt(&test_slow);
	adopt(&test_fast);
	draw(1U);
	check(test_server.awaiting, 1U, "resting: the seen window awaited");
	check(test_fast.awaited, 1U, "resting: seen one");
	test_now += COST;
	done(1U);
	test_now = 1000000U + INTERVAL;
	shown(1U);
	check(test_sent[0], 0U, "resting: beside: not sent");
	check(test_sent[1], 1U, "resting: beside: the seen one's sent");
}
