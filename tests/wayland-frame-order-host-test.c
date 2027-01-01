/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The host check of when the compositor draws its next frame and how long it
 * waits for the windows, and when it tells them (kwl_schedule in
 * userland/desktop/wayland/display.c; compose_may_draw, compose_tell,
 * compose_tell_early, compose_completed, compose_shown and kwl_compose_holds
 * in compose.c; frame-pace.c).
 *
 * The real functions run against a made-up clock, one GPU that does its work
 * in the order it comes, and a 60 Hz output that shows one frame at a blank.
 * Each window draws when it is told, for its time on the CPU and then on the
 * GPU; its commit comes between the two, or after both with a driver whose
 * submission waits for the GPU.  A pass of the scheduler runs only when something happened, as in the
 * event loop, so a frame that nothing wakes the compositor for is never drawn.
 * The run lasts four seconds and the last two are counted: each window's
 * images taken, and the blanks from a frame's drawing to its showing.  No
 * window is told more often than frames are drawn, nor left untold.
 */

/* The walk and the recording of a frame are not looked at: the test draws in their place (kwl_compose_draw below). */
#define kwl_compose_draw	test_compose_draw_whole
#include "userland/desktop/wayland/compose.c"
#undef kwl_compose_draw

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* No window is out of sight here (suspended.c). */
int kwl_suspended_surface(struct kwl_object *surface) { (void)surface; return 0; }

/* One step of the clock, the interval at 60 Hz, the run and where its counting starts, in microseconds. */
#define STEP		100U
#define INTERVAL	16667U
#define RUN		4000000U
#define COUNTED		2000000U

/* The time the clock starts at, when a case's refresh is lost, and the usual time from a drawing's end to its flip being armed. */
#define START		1000000U
#define LOST		1000000U
#define ARM		200U

/* The windows of a case, the images of a window's callbacks, and the frames followed at a time. */
#define WINDOWS		2U
#define CALLBACKS	8U
#define FRAMES		4U

/* A window: its surface and its drawing's times, and where its drawing stands. */
struct window {
	struct kwl_object surface;
	struct kwl_object callbacks[CALLBACKS];
	uint64_t cpu_us;
	uint64_t gpu_us;
	uint64_t period_us;		/* 0: draws when told; else by itself at this period */
	uint64_t commit_at;		/* when the CPU's part ends, 0 for no drawing */
	uint64_t waited_at;		/* when a submission that waits for the GPU returns, 0 for none */
	uint64_t next_at;		/* when a window of its own period draws next */
	uint64_t fence_at;		/* when the committed image is drawn */
	int fence_end;			/* the end that holds the image's fence back, -1 for none */
	unsigned sent;			/* callbacks sent */
	unsigned asked;			/* callbacks asked for */
	unsigned counted;		/* the images taken before the counting started */
};

/* A frame given: when its drawing starts and ends (0 once the compositor heard), and when it is shown; number 0 for none. */
struct given {
	uint64_t number;
	uint64_t start;
	uint64_t done_at;
	uint64_t shown_at;
};

/* What a case gives and wants. */
struct wanted {
	const char *name;
	uint64_t cost;			/* the compositor's time of a frame */
	unsigned presents;		/* whether the presents are told as they are shown */
	uint64_t cpu[WINDOWS];
	uint64_t gpu[WINDOWS];
	uint64_t period[WINDOWS];	/* as the window's */
	unsigned least[WINDOWS];	/* images a second, at the least and the most */
	unsigned most[WINDOWS];
	unsigned blanks;		/* the most blanks from a drawing to its showing */
	uint64_t arm;			/* the time from a drawing's end to its flip being armed */
	unsigned lost;			/* whether the output says no refresh any more on the way */
	unsigned waits;			/* whether a window's submission waits for the GPU */
	unsigned early;			/* whether the windows are told early at the end */
};

static void check(int right, const char *name, const char *what, unsigned long long got);
static void run_case(const struct wanted *want);
static void start_case(const struct wanted *want);
static void gpu_add(uint64_t time_us);
static void window_begin(struct window *window);
static int window_step(struct window *window);
static void fence_new(struct window *window);
static int frames_step(void);
static void send_done(uint64_t number);
static void send_shown(uint64_t number);

/* The server, the compositor's state and the client with the windows. */
static struct kwl_server test_server;
static struct kwl_compose test_compose;
static struct kwl_client test_client;
static struct window test_windows[WINDOWS];

/* The frames given and not shown yet, the last number given and the last blank used. */
static struct given test_frames[FRAMES];
static uint64_t test_number;
static uint64_t test_blank;

/* The clock, when the GPU is free, and when the scheduler asked to be woken (0 for not). */
static uint64_t test_now;
static uint64_t test_gpu;
static uint64_t test_wake;

/* The case's time of a frame and of its flip's arming, whether submissions wait, and the most blanks a frame took since the counting started. */
static uint64_t test_cost;
static uint64_t test_arm;
static unsigned test_waits;
static unsigned test_blanks;

/* The checks that failed, and the checks made. */
static unsigned failures;
static unsigned checks;

/*
 * The cases: two windows that fit together, one alone, one that draws by
 * itself, the frames that leave no time or too little, and no refresh; then
 * windows that do not fit before the compositor's frame, which are told early,
 * among them the times measured on a laptop whose submissions wait, and a GPU
 * whose work in a round nearly fills the interval or is more.
 */
static const struct wanted cases[] = {
	{ "light and medium", 5800U, 1U, { 1000U, 3000U }, { 1000U, 3000U }, { 0U, 0U }, { 57U, 57U }, { 61U, 61U }, 1U, ARM, 0U, 0U, 0U },
	{ "one alone", 5800U, 1U, { 3000U, 0U }, { 3000U, 0U }, { 0U, 0U }, { 59U, 0U }, { 61U, 0U }, 1U, ARM, 0U, 0U, 0U },
	{ "medium and a video", 5800U, 1U, { 3000U, 500U }, { 3000U, 1500U }, { 0U, 33367U }, { 55U, 29U }, { 61U, 31U }, 1U, ARM, 0U, 0U, 1U },
	{ "no time left", 15000U, 1U, { 1000U, 1000U }, { 1000U, 1000U }, { 0U, 0U }, { 29U, 29U }, { 61U, 61U }, 2U, ARM, 0U, 0U, 1U },
	{ "presents not told", 5800U, 0U, { 1000U, 3000U }, { 1000U, 3000U }, { 0U, 0U }, { 60U, 60U }, { 68U, 68U }, 1U, ARM, 0U, 0U, 0U },
	{ "little time left", 12000U, 1U, { 3000U, 5700U }, { 8000U, 1900U }, { 0U, 0U }, { 28U, 27U }, { 61U, 61U }, 3U, ARM, 0U, 0U, 1U },
	{ "a slow present", 13500U, 1U, { 1000U, 1000U }, { 1000U, 1000U }, { 0U, 0U }, { 29U, 29U }, { 61U, 61U }, 2U, 2500U, 0U, 0U, 1U },
	{ "the refresh lost", 5800U, 1U, { 1000U, 3000U }, { 1000U, 3000U }, { 0U, 0U }, { 29U, 29U }, { 31U, 31U }, 2U, ARM, 1U, 0U, 0U },
	{ "light and heavy", 6600U, 1U, { 1000U, 5700U }, { 1600U, 1900U }, { 0U, 0U }, { 57U, 57U }, { 61U, 61U }, 1U, ARM, 0U, 0U, 1U },
	{ "heavy alone", 9100U, 1U, { 6000U, 0U }, { 4500U, 0U }, { 0U, 0U }, { 57U, 0U }, { 61U, 0U }, 1U, ARM, 0U, 0U, 1U },
	{ "heavy and a video", 9100U, 1U, { 6000U, 500U }, { 4500U, 1500U }, { 0U, 33367U }, { 55U, 29U }, { 61U, 31U }, 1U, ARM, 0U, 0U, 1U },
	{ "a laptop, over a still window", 8700U, 1U, { 6300U, 0U }, { 1900U, 0U }, { 0U, 0U }, { 57U, 0U }, { 61U, 0U }, 1U, ARM, 0U, 1U, 1U },
	{ "a laptop, over a moving window", 7000U, 1U, { 500U, 5700U }, { 1400U, 1900U }, { 0U, 0U }, { 57U, 57U }, { 61U, 61U }, 1U, ARM, 0U, 1U, 1U },
	{ "early, the refresh lost", 9100U, 1U, { 6000U, 0U }, { 4500U, 0U }, { 0U, 0U }, { 29U, 0U }, { 31U, 0U }, 2U, ARM, 1U, 0U, 0U },
	{ "a nearly full GPU", 5800U, 1U, { 3000U, 12000U }, { 8000U, 2000U }, { 0U, 0U }, { 30U, 30U }, { 61U, 61U }, 2U, ARM, 0U, 0U, 1U },
	{ "a full GPU beside a light window", 5800U, 1U, { 1000U, 5000U }, { 1000U, 9000U }, { 0U, 0U }, { 57U, 30U }, { 61U, 61U }, 2U, ARM, 0U, 0U, 1U },
	{ "a light window and too heavy a one", 4000U, 1U, { 1000U, 1000U }, { 1000U, 20000U }, { 0U, 0U }, { 30U, 25U }, { 61U, 61U }, 2U, ARM, 0U, 0U, 1U },
};

/* What the scheduler and the compositor call on these paths, faked. */
uint64_t kwl_microseconds(void) { return test_now; }
uint64_t kwl_milliseconds(void) { return test_now / 1000U; }
uint64_t kwl_cycles(void) { return test_now; }
int kwl_log_frames(struct kwl_server *server) { (void)server; return 0; }
void kwl_sleep_tick(struct kwl_server *server) { (void)server; }
void kwl_displays_tick(struct kwl_server *server) { (void)server; }
void kwl_plain_bar_tick(struct kwl_server *server) { (void)server; }
void kwl_desktop_tick(struct kwl_server *server) { (void)server; }
void kwl_surface_outputs_sync(struct kwl_server *server) { (void)server; }
void kwl_fractional_scale_sync(struct kwl_server *server) { (void)server; }
void kwl_suspended_sync(struct kwl_server *server) { (void)server; }
int kwl_scanout_pass(struct kwl_server *server, struct kwl_object *top) { (void)server; (void)top; return 0; }
struct kwl_object *kwl_desktop_front(struct kwl_server *server, struct kwl_object *top) { (void)server; return top; }
struct kwl_object *kwl_desktop_surface(struct kwl_server *server) { (void)server; return NULL; }
void kwl_seat_focus(struct kwl_server *server) { (void)server; }
int kwl_shm_upload(struct kwl_server *server) { (void)server; return 0; }
void kwl_cursor_plane_update(struct kwl_server *server) { (void)server; }
int kwl_overlay_pass(struct kwl_server *server, struct kwl_object *top, unsigned had_other_dirty) { (void)server; (void)top; (void)had_other_dirty; return 0; }
void kwl_overlay_replaced(struct kwl_server *server, struct kwl_object *surface, const struct kwl_object *previous) { (void)server; (void)surface; (void)previous; }
void kwl_overlay_frame_done(struct kwl_server *server, struct kwl_frame_slot *slot, int result) { (void)server; (void)slot; (void)result; }
void kwl_overlay_frame_shown(struct kwl_server *server, uint64_t number, unsigned judged) { (void)server; (void)number; (void)judged; }
int kwl_output_rotate_held(struct kwl_server *server) { (void)server; return 0; }
void kwl_output_rotate_committed(struct kwl_server *server, struct kwl_object *surface) { (void)server; (void)surface; }
void kwl_buffer_put(struct kwl_object *buffer) { (void)buffer; }
void kwl_buffers_returned(struct kwl_server *server) { (void)server; }
int kwl_layers_tick(struct kwl_server *server) { (void)server; return 0; }
void kwl_layers_complete(struct kwl_server *server, uint64_t generation) { (void)server; (void)generation; }
void kwl_shot_complete(struct kwl_server *server) { (void)server; }
void kwl_screenshot_complete(struct kwl_server *server) { (void)server; }
int kwl_shot_waiting(void) { return 0; }
int kwl_screenshot_waiting(void) { return 0; }
void kwl_heads_presented(struct kwl_server *server, const struct kwl_render_outcome *outcome) { (void)server; (void)outcome; }

/* Marks a commit's window to be drawn again. */
void
kwl_damage_commit(
	struct kwl_server *server,
	struct kwl_object *surface,
	struct kwl_object *previous)
{
	(void)surface;
	(void)previous;

	/* A frame is wanted. */
	server->dirty = 1;
}

/* Keeps the time the scheduler is to be woken at. */
void
kwl_timer_wake_at(
	struct kwl_server *server,
	struct kwl_timer *timer,
	const char *name,
	uint64_t at_ms)
{
	(void)server;
	(void)timer;
	(void)name;

	/* In the clock's microseconds. */
	test_wake = at_ms * 1000U;
}

/* Sends callbacks: each window told starts its next drawing. */
void
kwl_callbacks_done(
	struct kwl_object **list)
{
	struct kwl_object *callback;

	/* Each, in order; the list is emptied. */
	while (*list != NULL) {
		callback = *list;
		*list = callback->callback_next;
		callback->callback_next = NULL;
		test_windows[callback->id].sent++;

		/* A window that draws by itself does not wait for it. */
		if (test_windows[callback->id].period_us == 0U)
			window_begin(&test_windows[callback->id]);
	}
}

/* Draws a frame: the order of kwl_compose_draw, whose walk and recording are not looked at here. */
int
kwl_compose_draw(
	struct kwl_server *server)
{
	struct kwl_object *surfaces[WINDOWS];
	struct kwl_render_job job;
	struct kwl_frame_slot *slot;
	struct given *frame;
	int allowed;
	unsigned count;
	unsigned index;

	/* Whether a frame may be drawn now, by the compositor's own rule and by the output's three images. */
	allowed = compose_may_draw(server);
	if (!allowed || test_compose.showing >= 2U)
		return 0;

	/* The windows with an image. */
	count = 0U;
	for (index = 0U; index < WINDOWS; index++) {
		if (test_windows[index].surface.current == NULL)
			continue;

		/* It is in the frame. */
		surfaces[count] = &test_windows[index].surface;
		count++;
	}

	/* The frame's slot. */
	test_number++;
	slot = &test_compose.slots[test_number % KWL_FRAME_SLOTS];
	slot->flying = 1U;
	slot->start_us = test_now;
	slot->start_ms = test_now / 1000U;
	test_compose.in_flight++;
	gpu_add(test_cost);

	/* The frame followed to its showing, at the first blank after the last one used. */
	frame = &test_frames[test_number % FRAMES];
	frame->number = test_number;
	frame->start = test_now;
	frame->done_at = test_gpu;
	frame->shown_at = ((test_gpu + test_arm) / INTERVAL + 1U) * INTERVAL;
	if (frame->shown_at <= test_blank)
		frame->shown_at = test_blank + INTERVAL;

	/* That blank is taken. */
	test_blank = frame->shown_at;

	/* The windows are told of it, and nothing is left to draw. */
	memset(&job, 0, sizeof(job));
	job.number = test_number;
	compose_tell(server, surfaces, count, &job);
	server->dirty = 0;
	server->damaged = 0;
	server->frame++;
	compose_tell_early(server);
	return 0;
}

/* Runs every case and reports. */
int
main(void)
{
	unsigned index;

	/* Each case by itself. */
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++)
		run_case(&cases[index]);

	/* A failed check fails the test. */
	if (failures != 0U) {
		printf("wayland-frame-order-host-test: FAIL (%u of %u)\n", failures, checks);
		return 1;
	}

	/* Succeeded: every check passed. */
	printf("wayland-frame-order-host-test: PASS (%u checks)\n", checks);
	return 0;
}

/* One check, with the value it looked at. */
static void
check(
	int right,
	const char *name,
	const char *what,
	unsigned long long got)
{
	checks++;
	if (right)
		return;

	/* Wrong: told. */
	failures++;
	printf("FAIL %s: %s: %llu\n", name, what, got);
}

/* Runs one case for four seconds and checks what its last two gave. */
static void
run_case(
	const struct wanted *want)
{
	unsigned rate[WINDOWS];
	uint64_t before;
	unsigned index;
	int happened;
	int counting;

	/* From the start, each step what the windows, the GPU, the output and the timer did, then a pass. */
	start_case(want);
	before = test_number;
	counting = 0;
	while (test_now < START + RUN) {
		test_now += STEP;

		/* The output may stop saying its refresh. */
		if (want->lost && test_now >= START + LOST)
			test_server.refresh = 0U;

		/* What the output showed and the windows did. */
		happened = frames_step();
		for (index = 0U; index < WINDOWS; index++)
			happened |= window_step(&test_windows[index]);

		/* The time the scheduler asked to be woken at. */
		if (test_wake != 0U && test_wake <= test_now) {
			test_wake = 0U;
			happened = 1;
		}

		/* The scheduler runs only when something woke it. */
		if (happened)
			kwl_schedule(&test_server);

		/* The counting starts once the windows settled. */
		if (!counting && test_now >= START + COUNTED) {
			counting = 1;
			test_blanks = 0U;
			for (index = 0U; index < WINDOWS; index++)
				test_windows[index].counted = (unsigned)test_windows[index].surface.adoptions;
		}
	}

	/* The images taken a second of each window, and the callbacks: one sent for each asked, but the one still waited for. */
	for (index = 0U; index < WINDOWS; index++) {
		rate[index] = (unsigned)(((test_windows[index].surface.adoptions - test_windows[index].counted) * 1000000U + (RUN - COUNTED) / 2U) / (RUN - COUNTED));
		check(rate[index] >= want->least[index], want->name, "too few images a second", rate[index]);
		check(rate[index] <= want->most[index], want->name, "too many images a second", rate[index]);
		check(test_windows[index].sent <= test_windows[index].asked, want->name, "callbacks sent twice", test_windows[index].sent);
		check(test_windows[index].sent + 3U >= test_windows[index].asked, want->name, "callbacks not sent", test_windows[index].asked - test_windows[index].sent);
		check(test_windows[index].sent <= test_number - before, want->name, "told more often than frames were drawn", test_windows[index].sent);
	}

	/* The frames' way to the screen, the pace at the end, and what was seen. */
	check(test_blanks <= want->blanks, want->name, "blanks from a drawing to its showing", test_blanks);
	check(test_compose.pace.early == want->early, want->name, "the early pace", test_compose.pace.early);
	printf("%s: %u and %u images a second, %u blanks at most, %s\n", want->name, rate[0], rate[1], test_blanks, test_compose.pace.early ? "early" : "not early");
}

/* Starts a case: the output at 60 Hz, and the windows with their first drawing begun. */
static void
start_case(
	const struct wanted *want)
{
	unsigned index;

	/* Everything as at the compositor's start. */
	memset(&test_server, 0, sizeof(test_server));
	memset(&test_compose, 0, sizeof(test_compose));
	memset(&test_client, 0, sizeof(test_client));
	memset(test_windows, 0, sizeof(test_windows));
	memset(test_frames, 0, sizeof(test_frames));
	test_now = START;
	test_gpu = 0U;
	test_wake = 0U;
	test_blank = 0U;
	test_blanks = 0U;
	test_cost = want->cost;
	test_arm = want->arm;
	test_waits = want->waits;

	/* A windowed output whose presents are told as they are shown, or not. */
	test_server.compose = &test_compose;
	test_server.refresh = 60000U;
	test_server.windowed = 1;
	test_server.clients = &test_client;
	test_compose.shown_started = want->presents;

	/* The windows of the case, one after the other in the client's list. */
	for (index = WINDOWS; index > 0U; index--) {
		test_windows[index - 1U].surface.kind = KWL_SURFACE;
		test_windows[index - 1U].surface.id = index - 1U;
		test_windows[index - 1U].surface.client = &test_client;
		test_windows[index - 1U].surface.next = test_client.objects;
		test_client.objects = &test_windows[index - 1U].surface;
		test_windows[index - 1U].fence_end = -1;
		test_windows[index - 1U].cpu_us = want->cpu[index - 1U];
		test_windows[index - 1U].gpu_us = want->gpu[index - 1U];
		test_windows[index - 1U].period_us = want->period[index - 1U];
		if (want->cpu[index - 1U] != 0U)
			window_begin(&test_windows[index - 1U]);
	}
}

/* Gives the GPU work, done after what it was given before. */
static void
gpu_add(
	uint64_t time_us)
{
	/* An idle GPU starts now. */
	if (test_gpu < test_now)
		test_gpu = test_now;

	/* Busy until this is done too. */
	test_gpu += time_us;
}

/* Begins a window's drawing now. */
static void
window_begin(
	struct window *window)
{
	window->commit_at = test_now + window->cpu_us;
	window->next_at = test_now + window->period_us;
}

/* Moves a window on: its commit at the end of its CPU's part, its image's end, its own period; returns 1 when the compositor hears of it. */
static int
window_step(
	struct window *window)
{
	struct kwl_object *callback;
	int happened;

	/* The image goes to the GPU after what is there; the commit follows at once, or once it is drawn. */
	happened = 0;
	if (window->commit_at != 0U && window->commit_at <= test_now) {
		window->commit_at = 0U;
		gpu_add(window->gpu_us);
		window->fence_at = test_gpu;
		window->waited_at = test_waits ? test_gpu : test_now;
	}

	/* The commit, with a callback asked for. */
	if (window->waited_at != 0U && window->waited_at <= test_now) {
		window->waited_at = 0U;
		window->surface.queued = &window->callbacks[0];
		window->surface.ready = 1;
		window->surface.fence_done = 0;
		fence_new(window);
		window->surface.commit_us = test_now;
		callback = &window->callbacks[window->asked % CALLBACKS];
		window->asked++;
		callback->id = window->surface.id;
		callback->callback_next = window->surface.committed_callbacks;
		window->surface.committed_callbacks = callback;
		happened = 1;
	}

	/* The image is drawn: its fence wakes the compositor. */
	if (window->fence_end >= 0 && window->fence_at <= test_now) {
		close(window->fence_end);
		window->fence_end = -1;
		happened = 1;
	}

	/* A window of its own period draws again. */
	if (window->period_us != 0U && window->next_at <= test_now)
		window_begin(window);

	/* Whether anything was heard. */
	return happened;
}

/* Gives a window's commit a fence of its own, in the place of the one before: a pipe, done when its other end closes. */
static void
fence_new(
	struct window *window)
{
	int ends[2];
	int error;

	/* The fence of an image never taken is not waited for any more. */
	if (window->fence_end >= 0)
		close(window->fence_end);

	/* Its other end goes too, when the compositor still keeps it. */
	if (window->surface.fence_count != 0U)
		close(window->surface.fences[0].fd);

	/* The new one; without it the test cannot go on. */
	error = pipe(ends);
	if (error != 0)
		exit(1);

	/* The commit's, and the end that holds it back. */
	window->surface.fences[0].fd = ends[0];
	window->surface.fence_count = 1U;
	window->fence_end = ends[1];
}

/* Completes and shows the frames whose time came, in their order; returns 1 when the compositor hears of it. */
static int
frames_step(void)
{
	struct given *frame;
	uint64_t number;
	unsigned blanks;
	int happened;

	/* The frames that may be under way, oldest first. */
	happened = 0;
	for (number = test_number - (FRAMES - 1U); number != test_number + 1U; number++) {
		frame = &test_frames[number % FRAMES];
		if (frame->number != number || number == 0U)
			continue;

		/* Its drawing completes; without the presents' fences that is when it counts as shown. */
		if (frame->done_at != 0U && frame->done_at <= test_now) {
			frame->done_at = 0U;
			if (!test_compose.shown_started)
				frame->shown_at = test_now;

			/* The compositor hears of it. */
			send_done(number);
			happened = 1;
		}

		/* It is shown. */
		if (frame->done_at == 0U && frame->shown_at <= test_now) {
			blanks = (unsigned)((frame->shown_at - frame->start + INTERVAL - 1U) / INTERVAL);
			if (blanks > test_blanks)
				test_blanks = blanks;

			/* The compositor hears of it, and the frame is followed no more. */
			frame->number = 0U;
			send_shown(number);
			happened = 1;
		}
	}

	/* Whether anything was heard. */
	return happened;
}

/* Tells the compositor that a frame's drawing completed. */
static void
send_done(
	uint64_t number)
{
	struct kwl_render_message message;

	/* As the render thread's message. */
	memset(&message, 0, sizeof(message));
	message.number = number;
	message.job.number = number;
	message.job.slot = (unsigned)(number % KWL_FRAME_SLOTS);
	message.want_kind = KWL_RENDER_FRAME;
	compose_completed(&test_server, &message);
}

/* Tells the compositor that a frame is shown on the output. */
static void
send_shown(
	uint64_t number)
{
	struct kwl_render_message message;

	/* As the render thread's message. */
	memset(&message, 0, sizeof(message));
	message.number = number;
	message.shown_key = KWL_RENDER_SHOWN_OUTPUT;
	compose_shown(&test_server, &message);
}
