/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Hardware NV12 overlay routing (DC8200 plane 1 alongside the Vulkan primary
 * swapchain) for unoccluded video subsurfaces and fullscreen video surfaces.
 *
 * The compositor decides what goes to the overlay plane (which surface, the
 * source and destination rectangles, when to hide it); the plane itself is
 * the backend's (kl_backend_gpu_overlay_* of keiland-backend-gpu.h).  On
 * zedBSD that is backend/zedbsd/overlay-zedbsd.c; Linux and FreeBSD have no
 * plane to drive, answer that no format is shown, and every video is
 * composed.  This file reads no kernel header and no system extension of
 * Vulkan, so it is the same source on every operating system.
 *
 * Which state the video is in is decided by the state machine of
 * overlay-state.c: UNAVAILABLE (the output takes no video), COMPOSED,
 * SETTLING (the video is watched until it keeps still), ENTERING (the
 * desktop has a hole and the first state is on its way), PLANE and BACKOFF
 * (a refused video waits).  Each pass gathers the facts, runs the machine
 * and does what its change asks; the hole is open only in ENTERING and
 * PLANE.  A state given to the output is answered later, at the notice of
 * the job that carried it or of a later one.
 */

#include "desktop.h"
#include "compose.h"
#include "extras.h"
#include "glass.h"
#include "menu.h"
#include "popup.h"
#include "record.h"
#include "titlebar.h"
#include "userland/desktop/portable.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define OVERLAY_VBLANK_PERIOD_MS	16U

/*
 * A state the output cannot take at once is asked again: after
 * OVERLAY_RETRY_SHORT_MS for the first OVERLAY_RETRY_SHORT_COUNT misses in a
 * row, then once a refresh, and every OVERLAY_RETRY_LONG_MS once the misses
 * went on for OVERLAY_RETRY_LONG_AFTER_MS.
 */
#define OVERLAY_RETRY_SHORT_MS		4U
#define OVERLAY_RETRY_SHORT_COUNT	8U
#define OVERLAY_RETRY_LONG_AFTER_MS	1000U
#define OVERLAY_RETRY_LONG_MS		100U

/*
 * A buffer the plane still reads is asked again once a refresh, and every
 * OVERLAY_RETRY_LONG_MS once none came back for OVERLAY_RETRY_LONG_AFTER_MS.
 */

/* The most videos compared for the plane; with more, the smallest are left out. */
#define OVERLAY_PICKS			16U

/* The most windows and surfaces over a video of a window under the top one that are judged. */
#define OVERLAY_COVERS			32U

/* A video's new pictures are counted per this long; a count older than twice this is stale. */
#define OVERLAY_RATE_MS			1000U

/* The most state lines a second; more are counted and said on the next line. */
#define OVERLAY_LOG_LINES		10U

/* What the state lines said is summed and said once in this long (KWL OVERLAY sum). */
#define OVERLAY_SUM_MS			10000U

/* Hiding the plane before the output is given away waits at most this long, asked again this often. */
#define OVERLAY_QUIESCE_MS		1000U
#define OVERLAY_QUIESCE_POLL_MS		100U

struct overlay_rect {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

/*
 * One video as the plane would show it: the surface and its current buffer,
 * where it is drawn (logical) and on the output (dst, physical), the part of
 * the picture taken (src), the side of the desktop and the state machine's key.
 * window is the window the video lies in.  dst and src are cut at the
 * output's edges; logical and the key are not.
 */
struct overlay_picture {
	struct kwl_object *window;
	struct kwl_object *surface;
	struct kwl_object *buffer;
	struct overlay_rect logical;
	int32_t dst_x;
	int32_t dst_y;
	uint32_t dst_w;
	uint32_t dst_h;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_w;
	uint32_t src_h;
	unsigned below;
	struct kwl_overlay_key key;
};

/*
 * The videos of one pass that may take the plane, as the choice takes them
 * and as they would be shown; occluded tells that the watched video was left
 * out only because something lies over it.  top is the window on top.
 */
struct overlay_candidates {
	struct kwl_object *top;
	struct kwl_overlay_pick picks[OVERLAY_PICKS];
	struct overlay_picture pictures[OVERLAY_PICKS];
	unsigned count;
	unsigned occluded;
};

/*
 * What the time since the last sum line held: when it started, the state and
 * since when, the time on the plane, whether there was a video, and the
 * counts of the ways into ENTERING, of the refusals and of each reason.
 */
struct overlay_sum {
	uint64_t start_ms;
	uint64_t since_ms;
	uint64_t plane_ms;
	enum kwl_overlay_state state;
	unsigned started;
	unsigned seen;
	uint32_t entering;
	uint32_t refused;
	/* The last change's reason: why the state is what it is now. */
	enum kwl_overlay_why last_why;
	uint32_t why[KWL_OVERLAY_WHY_REFUSED + 1];
};

/* The sum of the state since the last sum line; a process runs one compositor. */
static struct overlay_sum overlay_sum;

static void overlay_reap_waiting(struct kwl_server *server);
static unsigned overlay_perf_second(const struct kwl_server *server);
static void overlay_perf_waiting(struct kwl_server *server);
static int overlay_can_hold(struct kwl_server *server, const struct kwl_object *buffer);
static void overlay_hold_buffer(struct kwl_server *server, struct kwl_object *buffer);
static void overlay_release_held(struct kwl_server *server);
static void overlay_hole_close(struct kwl_server *server);
static void overlay_hide_schedule(struct kwl_server *server);
static void overlay_vblank_fired(void *context, struct kwl_timer *timer);
static enum kwl_overlay_why overlay_global_blocked(struct kwl_server *server);
static enum kwl_overlay_why overlay_ui_blocked(struct kwl_server *server, const struct overlay_picture *picture);
static enum kwl_overlay_why overlay_glass_blocked(struct kwl_server *server, const struct overlay_rect *video);
static int overlay_on_other_output(struct kwl_server *server, struct kwl_object *top, const struct overlay_rect *video);
static void overlay_window_transform(struct kwl_server *server, struct kwl_object *top, int32_t *win_x, int32_t *win_y, float *scale_x, float *scale_y);
static int overlay_rects_overlap(const struct overlay_rect *a, const struct overlay_rect *b);
static int overlay_subsurface_rect(struct kwl_server *server, struct kwl_object *top, struct kwl_object *target, struct overlay_rect *rect);
static int overlay_sibling_occluded(struct kwl_server *server, struct kwl_object *top, struct kwl_object *cand, const struct overlay_rect *cand_rect);
static int overlay_pickable(const struct kwl_object *surface);
static void overlay_collect(struct kwl_server *server, struct kwl_object *top, struct overlay_candidates *found, uint64_t now_ms);
static void overlay_collect_walk(struct kwl_server *server, struct kwl_object *top, struct kwl_object *parent, struct overlay_candidates *found, uint64_t now_ms, unsigned depth);
static void overlay_collect_one(struct kwl_server *server, struct kwl_object *top, struct kwl_object *surface, struct overlay_candidates *found, uint64_t now_ms);
static void overlay_collect_lower(struct kwl_server *server, struct kwl_object *top, struct overlay_candidates *found, uint64_t now_ms);
static int overlay_above_clear(struct kwl_server *server, struct kwl_object *window, const struct overlay_picture *picture);
static int overlay_above_children(struct kwl_server *server, struct kwl_object *window, struct kwl_object *parent, struct kwl_overlay_cover *covers, unsigned *count, unsigned depth);
static void overlay_window_cover(struct kwl_server *server, struct kwl_object *window, struct kwl_overlay_cover *cover);
static int overlay_picture_make(struct kwl_server *server, struct kwl_object *top, struct kwl_object *surface, struct overlay_picture *picture);
static enum kwl_overlay_why overlay_picture_blocked(struct kwl_server *server, struct kwl_object *top, const struct overlay_picture *picture);
static uint64_t overlay_picture_area(const struct kwl_server *server, const struct overlay_picture *picture);
static uint32_t overlay_rate_now(const struct kwl_object *surface, uint64_t now_ms);
static uint32_t overlay_surface_serial(struct kwl_server *server, struct kwl_object *surface);
static enum kwl_overlay_why overlay_output_state(const struct kwl_server *server);
static int overlay_output_usable(const struct kwl_server *server);
static void overlay_caps_query(struct kwl_server *server);
static void overlay_facts_take(struct kwl_server *server, struct kwl_object *top, struct kwl_overlay_facts *facts, struct overlay_picture *picture);
static void overlay_import(struct kwl_server *server, struct kwl_overlay_facts *facts, const struct overlay_picture *picture);
static void overlay_machine_run(struct kwl_server *server, const struct kwl_overlay_facts *facts);
static void overlay_apply(struct kwl_server *server, const struct kwl_overlay_change *change, VkResult result);
static int overlay_hole_present(struct kwl_server *server, struct kwl_object *top, const struct overlay_picture *picture, unsigned had_other_dirty);
static void overlay_callbacks_take(struct kwl_server *server, struct kwl_object *surface);
static void overlay_log(struct kwl_server *server, const struct kwl_overlay_change *change, VkResult result);
static void overlay_sum_account(struct kwl_server *server, uint64_t now);
static void overlay_sum_change(struct kwl_server *server, const struct kwl_overlay_change *change);
static void overlay_trace(struct kwl_server *server, const char *path, const struct kwl_object *surface, const struct kwl_object *buffer, uint64_t number);
static void overlay_sum_report(struct kwl_server *server);
static void overlay_answer_accept(struct kwl_server *server);
static void overlay_answer_refused(struct kwl_server *server, VkResult result);
static void overlay_forget(struct kwl_server *server, struct kwl_object *surface);
static void overlay_destroy_handles_in_list(VkSwapchainKHR swapchain, struct kwl_object *list, int retiring);
static void overlay_schedule(struct kwl_server *server, const struct kl_backend_gpu_overlay_state *present, struct kwl_object *buffer, uint32_t surface);
static void overlay_pending_drop(struct kwl_server *server);
static int overlay_state_unpresented(struct kwl_compose *compose);
static void overlay_caps_now(const struct kwl_server *server, unsigned available, struct kl_backend_gpu_overlay_caps *caps);
static void overlay_caps_tell(struct kwl_client *client, struct kwl_object *factory, const struct kl_backend_gpu_overlay_caps *told);
static void overlay_caps_tell_client(struct kwl_server *server, struct kwl_client *client);
static void overlay_caps_publish(struct kwl_server *server, unsigned available);
static uint64_t overlay_vblank_ms(const struct kwl_server *server);
static void overlay_retry_arm(struct kwl_server *server, uint64_t delay_ms);
static void overlay_retry_not_ready(struct kwl_server *server);
static uint64_t overlay_windows_wait(struct kwl_server *server);
static void overlay_answered_advance(struct kwl_server *server, uint64_t number);
static void overlay_answer_read(struct kwl_server *server, uint64_t number, unsigned judged);
static void overlay_retry_fired(void *context, struct kwl_timer *timer);
static void overlay_waiting_watch(struct kwl_server *server);
static int overlay_pass_run(struct kwl_server *server, struct kwl_object *top, unsigned had_other_dirty);

/* Clears stale waiting buffers whose hardware scanout reference has completed. */
static void
overlay_reap_waiting(
	struct kwl_server *server)
{
	VkSwapchainKHR swapchain;
	unsigned keep;
	unsigned index;

	swapchain = VK_NULL_HANDLE;
	if (server->compose != NULL)
		swapchain = server->compose->output.swapchain;

	keep = 0U;
	for (index = 0U; index < server->overlay_waiting_count; index++) {
		struct kwl_object *buf;

		buf = server->overlay_waiting_buffers[index];
		if (buf == NULL)
			continue;
		if (swapchain == VK_NULL_HANDLE ||
		    buf->overlay_handle == 0U ||
		    kl_backend_gpu_overlay_in_use(swapchain, buf->overlay_handle) == 0) {
			kwl_buffer_put(buf);
			continue;
		}
		server->overlay_waiting_buffers[keep] = buf;
		keep++;
	}

	/* A buffer came back: the wait for the others starts anew. */
	if (keep < server->overlay_waiting_count)
		server->overlay_waiting_since_ms = kwl_milliseconds();
	server->overlay_waiting_count = keep;
}

/* The second of the report window now falls in; a window running long counts in its last one. */
static unsigned
overlay_perf_second(
	const struct kwl_server *server)
{
	uint64_t second;

	/* Before the first window nothing is reported, so the first second will do. */
	if (server->perf.window_start_ms == 0U)
		return 0U;

	second = (kwl_milliseconds() - server->perf.window_start_ms) / 1000U;
	if (second >= KWL_PERF_SECONDS)
		second = KWL_PERF_SECONDS - 1U;

	/* Succeeded: the second. */
	return (unsigned)second;
}

/* Keeps the most buffers that waited for the plane in this second (KWL PERF overlay). */
static void
overlay_perf_waiting(
	struct kwl_server *server)
{
	unsigned second;

	second = overlay_perf_second(server);
	if (server->overlay_waiting_count > server->perf.overlay_waiting_max[second])
		server->perf.overlay_waiting_max[second] = server->overlay_waiting_count;
}

/*
 * Has a pass ask again about the buffers the plane still reads: a buffer
 * asked while a present or a commit was in flight is reported in use, and
 * no other event may come (a decoder waiting for its buffer back).
 */
static void
overlay_waiting_watch(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t delay;

	/* The buffer the plane shows is not waited for. */
	if (server->overlay_waiting_count == 0U)
		return;

	/* Once a refresh, seldom once nothing comes back. */
	now = kwl_milliseconds();
	delay = overlay_vblank_ms(server);
	if (now - server->overlay_waiting_since_ms > OVERLAY_RETRY_LONG_AFTER_MS)
		delay = OVERLAY_RETRY_LONG_MS;
	overlay_retry_arm(server, delay);
}

/* Lets go of the buffers the plane no longer reads, and waits for the rest. */
static void
overlay_retry_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;

	/* The pass this firing wakes commits the newest picture and asks the answer. */
	(void)timer;
	server = context;
	overlay_reap_waiting(server);
	overlay_waiting_watch(server);
}

/*
 * Tells whether a new buffer can take the plane's hold: the list of buffers
 * still read has room for the one it replaces, or that one is read no more.
 */
static int
overlay_can_hold(
	struct kwl_server *server,
	const struct kwl_object *buffer)
{
	struct kwl_object *old;
	int read;

	/* The same buffer, or none to replace. */
	old = server->overlay_held_buffer;
	if (old == NULL || old == buffer)
		return 1;

	/* Room for the old one, once those read no more are gone. */
	overlay_reap_waiting(server);
	if (server->overlay_waiting_count < KWL_OVERLAY_WAIT_MAX)
		return 1;

	/* The old one is read no more. */
	read = 0;
	if (server->compose != NULL &&
	    server->compose->output.swapchain != VK_NULL_HANDLE &&
	    old->overlay_handle != 0U)
		read = kl_backend_gpu_overlay_in_use(server->compose->output.swapchain, old->overlay_handle);
	if (read == 0)
		return 1;

	/* Succeeded: it has to wait. */
	return 0;
}

/* Acquires an overlay scanout hold on the newly presented buffer. */
static void
overlay_hold_buffer(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	struct kwl_object *old;

	if (buffer == server->overlay_held_buffer)
		return;

	old = server->overlay_held_buffer;
	server->overlay_held_buffer = NULL;

	if (old != NULL) {
		overlay_reap_waiting(server);
		if (server->overlay_waiting_count < KWL_OVERLAY_WAIT_MAX) {
			if (server->overlay_waiting_count == 0U)
				server->overlay_waiting_since_ms = kwl_milliseconds();
			server->overlay_waiting_buffers[server->overlay_waiting_count] = old;
			server->overlay_waiting_count++;
		} else {
			kwl_buffer_put(old);
		}
	}

	if (buffer != NULL) {
		buffer->holds++;
		server->overlay_held_buffer = buffer;
		if (buffer->overlay_handed_cycles == 0U)
			buffer->overlay_handed_cycles = kwl_cycles();
	}

	/* The buffer replaced is asked again until it comes back. */
	overlay_perf_waiting(server);
	overlay_waiting_watch(server);
}

/*
 * Releases the current and waiting overlay buffer holds.  A buffer the plane
 * still reads waits in the list; with no room there it stays held, to be let
 * go on a later pass.
 */
static void
overlay_release_held(
	struct kwl_server *server)
{
	struct kwl_object *old;
	unsigned index;
	int read;

	/* The buffer the plane shows. */
	old = server->overlay_held_buffer;
	if (old != NULL) {
		overlay_reap_waiting(server);

		/* Whether the plane still reads it. */
		read = 0;
		if (server->compose != NULL &&
		    server->compose->output.swapchain != VK_NULL_HANDLE &&
		    old->overlay_handle != 0U)
			read = kl_backend_gpu_overlay_in_use(server->compose->output.swapchain, old->overlay_handle);

		/* Given back, kept waiting, or held on while there is no room. */
		if (read == 0) {
			server->overlay_held_buffer = NULL;
			kwl_buffer_put(old);
		} else if (server->overlay_waiting_count < KWL_OVERLAY_WAIT_MAX) {
			server->overlay_held_buffer = NULL;
			if (server->overlay_waiting_count == 0U)
				server->overlay_waiting_since_ms = kwl_milliseconds();
			server->overlay_waiting_buffers[server->overlay_waiting_count] = old;
			server->overlay_waiting_count++;
		} else {
			overlay_retry_not_ready(server);
		}
	}

	/* Without an output nothing is read any more. */
	overlay_reap_waiting(server);
	if (server->compose == NULL || server->compose->output.swapchain == VK_NULL_HANDLE) {
		for (index = 0U; index < server->overlay_waiting_count; index++)
			kwl_buffer_put(server->overlay_waiting_buffers[index]);
		server->overlay_waiting_count = 0U;
	}

	/* What the plane still reads is asked again. */
	overlay_perf_waiting(server);
	overlay_waiting_watch(server);
}

/*
 * Keeps a hiding of the plane for the next frame drawn, when there is an
 * output to hide it on.
 */
static void
overlay_hide_schedule(
	struct kwl_server *server)
{
	struct kl_backend_gpu_overlay_state hide;

	/* Without an output nothing is shown. */
	if (server->compose == NULL ||
	    !server->compose->output_open ||
	    server->compose->headless ||
	    server->compose->output.swapchain == VK_NULL_HANDLE)
		return;

	/* The hiding, carried by the next frame. */
	memset(&hide, 0, sizeof(hide));
	hide.shown = 0U;
	hide.acquire_fence_fd = -1;
	overlay_schedule(server, &hide, NULL, 0U);
}

/*
 * Closes the desktop's hole: hides the plane with the next frame drawn, which
 * is drawn whole with the video composed, and lets go of what the shown
 * video held.
 */
static void
overlay_hole_close(
	struct kwl_server *server)
{
	/* The hiding goes with the frame that draws the video. */
	overlay_hide_schedule(server);

	/* Nothing is on the plane from here on. */
	server->overlay_active = 0U;
	server->overlay_below = 0U;
	server->overlay_primary_skip_done = 0U;
	server->overlay_surface = NULL;
	server->overlay_parent = NULL;
	server->overlay_last_handle = 0U;
	server->overlay_enter_number = 0U;

	/* The next overlay's first miss is asked again soon, not at the pace of the last row of misses. */
	server->overlay_retry_count = 0U;
	server->overlay_retry_since_ms = 0U;

	/* The buffers, the callbacks waiting for a refresh, and the whole output drawn again. */
	overlay_release_held(server);
	kwl_timer_disarm(&server->timers, &server->overlay_vblank_timer);
	kwl_callbacks_done(&server->overlay_pending_callbacks);
	server->dirty = 1;
}

/* Reaps retired overlay buffers and completes frame callbacks on vblank cadence. */
static void
overlay_vblank_fired(
	void *context,
	struct kwl_timer *timer)
{
	struct kwl_server *server;

	(void)timer;
	server = context;
	overlay_reap_waiting(server);
	overlay_waiting_watch(server);
	if (server->overlay_pending_callbacks != NULL)
		kwl_callbacks_done(&server->overlay_pending_callbacks);
}

/* Schedules vblank completion for callbacks collected on standalone overlay flips. */
static void
overlay_schedule_vblank(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t due;
	uint64_t period;

	if (server->overlay_vblank_timer.fire == NULL)
		kwl_timer_init(&server->overlay_vblank_timer, "overlay-vblank", overlay_vblank_fired);

	/* One refresh of the output. */
	period = overlay_vblank_ms(server);

	now = kwl_milliseconds();
	due = server->overlay_last_cb_ms + period;
	if (due <= now)
		due = now + 1U;
	server->overlay_last_cb_ms = due;
	kwl_timer_set(server, &server->overlay_vblank_timer, due);
}

/* Gives one refresh period of the output, in milliseconds (at least one). */
static uint64_t
overlay_vblank_ms(
	const struct kwl_server *server)
{
	uint64_t period;

	/* An output whose rate is not known refreshes about 60 times a second. */
	if (server->refresh < 1000U)
		return OVERLAY_VBLANK_PERIOD_MS;

	/* The rate is in millihertz. */
	period = 1000000U / server->refresh;
	if (period == 0U)
		return 1U;

	/* Succeeded: the period. */
	return period;
}

/* Has a pass come delay_ms from now, unless one is to come sooner already. */
static void
overlay_retry_arm(
	struct kwl_server *server,
	uint64_t delay_ms)
{
	uint64_t due;
	int armed;

	/* An earlier pass asks again for both. */
	due = kwl_milliseconds() + delay_ms;
	armed = kwl_timer_armed(&server->overlay_retry_timer);
	if (armed && server->overlay_retry_timer.due_ms <= due)
		return;

	/* The firing asks again about the buffers; the pass it wakes does the rest. */
	if (server->overlay_retry_timer.fire == NULL)
		kwl_timer_init(&server->overlay_retry_timer, "overlay-retry", overlay_retry_fired);
	kwl_timer_set(server, &server->overlay_retry_timer, due);
}

/*
 * Arms the retry after the output could not take a state at once, the
 * interval growing while the misses go on.
 */
static void
overlay_retry_not_ready(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t delay;

	/* The first miss of a row starts its time. */
	now = kwl_milliseconds();
	if (server->overlay_retry_count == 0U)
		server->overlay_retry_since_ms = now;
	if (server->overlay_retry_count <= OVERLAY_RETRY_SHORT_COUNT)
		server->overlay_retry_count++;

	/* Short at first, then once a refresh, then seldom. */
	delay = OVERLAY_RETRY_SHORT_MS;
	if (server->overlay_retry_count > OVERLAY_RETRY_SHORT_COUNT)
		delay = overlay_vblank_ms(server);
	if (now - server->overlay_retry_since_ms > OVERLAY_RETRY_LONG_AFTER_MS)
		delay = OVERLAY_RETRY_LONG_MS;

	/* The pass that asks again. */
	overlay_retry_arm(server, delay);
}

/*
 * Tells how long a picture of the video alone waits for the windows the last
 * frame told, in milliseconds (0: not at all).
 *
 * The output takes one change a refresh, whichever of its planes change: a
 * picture given alone just before a window's answer would take the blank the
 * answer's frame is for, and a page that moves over a video would come out at
 * two blanks of three.  The picture goes with that frame instead.  While the
 * last frame is not shown yet the notice of its showing makes the next pass.
 * Once it is shown the wait is the frame pacing's, and half a refresh at the
 * most, so that the picture alone still makes the next blank.
 */
static uint64_t
overlay_windows_wait(
	struct kwl_server *server)
{
	uint64_t refresh;
	uint64_t wait;
	uint64_t elapsed;
	int showing;

	/* No window is awaited. */
	if (server->awaiting == 0U)
		return 0U;

	/* The frame that tells them is still to be shown. */
	refresh = overlay_vblank_ms(server);
	showing = kwl_compose_showing(server);
	if (showing)
		return refresh;

	/* The pacing's wait, which the time since the frame was shown uses up. */
	wait = server->frame_wait_ms;
	if (wait > refresh / 2U)
		wait = refresh / 2U;
	elapsed = kwl_milliseconds() - server->frame_done_ms;
	if (elapsed >= wait)
		return 0U;

	/* What is left of it. */
	return wait - elapsed;
}

/*
 * Moves the last job whose overlay state was answered up to number, never
 * past the last job that carried one and never back.
 */
static void
overlay_answered_advance(
	struct kwl_server *server,
	uint64_t number)
{
	/* A later job than the last carrier answers for the carrier. */
	if (number > server->overlay_carried_number)
		number = server->overlay_carried_number;
	if (number <= server->overlay_answered_number)
		return;

	/* The answer came, so the next miss starts a new row. */
	server->overlay_answered_number = number;
	server->overlay_retry_count = 0U;

	/* The frame that hid the plane is on the screen: nothing is on it, and no wait for that is left. */
	if (server->overlay_hidden_number != 0U && number >= server->overlay_hidden_number) {
		server->overlay_hidden_number = 0U;
		server->overlay_lit = 0U;
		server->overlay_quiescing = 0U;
	}
}

/*
 * Reads whether the states carried up to the job numbered number were taken.
 * judged says that the job's present is known to be done, so its state and
 * every earlier one are decided.
 */
static void
overlay_answer_read(
	struct kwl_server *server,
	uint64_t number,
	unsigned judged)
{
	struct kwl_compose *compose;
	VkResult result;

	/* Nothing carried is left unanswered, or there is no output to ask. */
	if (server->overlay_answered_number >= server->overlay_carried_number)
		return;
	compose = server->compose;
	if (compose == NULL || compose->output.swapchain == VK_NULL_HANDLE)
		return;

	/* What the output decided about the states scheduled so far. */
	result = kl_backend_gpu_overlay_answer(compose->output.swapchain);

	/* A refused state dropped its frame: the video is composed.  It is not also accepted. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		if (judged) {
			overlay_answered_advance(server, number);
		} else if (number >= server->overlay_carried_number) {
			server->overlay_ask_number = number;
			overlay_retry_not_ready(server);
		}
		overlay_answer_refused(server, result);
		return;
	}

	/* Every state scheduled was taken. */
	if (result == VK_SUCCESS) {
		overlay_answered_advance(server, number);
		overlay_answer_accept(server);
		return;
	}
	if (result != VK_NOT_READY)
		return;

	/* A done job's states are taken; only a later frame's is still waiting. */
	if (judged) {
		overlay_answered_advance(server, number);
		overlay_answer_accept(server);
		return;
	}

	/* A later carrier's notice will answer for this one. */
	if (number < server->overlay_carried_number)
		return;

	/* The last carrier's state is not decided yet: ask again. */
	server->overlay_ask_number = number;
	overlay_retry_not_ready(server);
}

/* Tells the machine that the first shown state of its video was taken, once. */
static void
overlay_answer_accept(
	struct kwl_server *server)
{
	struct kwl_overlay_change change;
	uint64_t now;

	/* Only once the job that carried it is answered. */
	if (server->overlay_enter_number == 0U)
		return;
	if (server->overlay_answered_number < server->overlay_enter_number)
		return;

	/* The plane has the video. */
	server->overlay_enter_number = 0U;
	now = kwl_milliseconds();
	kwl_overlay_machine_answer(&server->overlay_machine, now, KWL_OVERLAY_ANSWER_ACCEPTED, &change);
	if (change.changed)
		overlay_apply(server, &change, VK_SUCCESS);
}

/*
 * Tells the machine of a refusal of a state of the watched video, and draws
 * again the frame it dropped.  The output's answer carries no job number and
 * is told once, so a refusal read with an earlier job's notice counts too.
 * One read while the states given last were another video's is left out.
 */
static void
overlay_answer_refused(
	struct kwl_server *server,
	VkResult result)
{
	struct kwl_overlay_change change;
	uint64_t now;

	/* No state of this video is awaited any more. */
	server->overlay_enter_number = 0U;
	server->dirty = 1;

	/* The video whose states went must be the one watched. */
	if (server->overlay_machine.surface == 0U)
		return;
	if (server->overlay_shown_surface != server->overlay_machine.surface)
		return;

	/* The machine waits it out. */
	now = kwl_milliseconds();
	kwl_overlay_machine_answer(&server->overlay_machine, now, KWL_OVERLAY_ANSWER_REFUSED, &change);
	if (change.changed)
		overlay_apply(server, &change, result);
}

/*
 * Reads the answer for the overlay states carried up to a job whose output
 * present is done.  judged says that the present's worker finished the job.
 */
void
kwl_overlay_frame_shown(
	struct kwl_server *server,
	uint64_t number,
	unsigned judged)
{
	/* The answer of that job and of every one before it. */
	overlay_answer_read(server, number, judged);
}

/*
 * Grows a box of the desktop (logical pixels) to hold a rectangle and, with
 * a margin, the shadow it casts: the rectangle moved down by drop and grown
 * by margin on each side.  An empty box (no width) becomes what is added.
 */
void
kwl_overlay_box_add_shadowed(
	struct kwl_overlay_box *box,
	int32_t x,
	int32_t y,
	uint32_t width,
	uint32_t height,
	int32_t drop,
	int32_t margin)
{
	int64_t left;
	int64_t top;
	int64_t right;
	int64_t bottom;

	/* The rectangle, stretched to where its shadow falls. */
	left = (int64_t)x - margin;
	top = (int64_t)y + drop - margin;
	right = (int64_t)x + width + margin;
	bottom = (int64_t)y + height + drop + margin;
	if (top > y)
		top = y;
	if (bottom < (int64_t)y + height)
		bottom = (int64_t)y + height;

	/* And what the box already holds. */
	if (box->width != 0U) {
		if (box->x < left)
			left = box->x;
		if (box->y < top)
			top = box->y;
		if ((int64_t)box->x + box->width > right)
			right = (int64_t)box->x + box->width;
		if ((int64_t)box->y + box->height > bottom)
			bottom = (int64_t)box->y + box->height;
	}
	box->x = (int32_t)left;
	box->y = (int32_t)top;
	box->width = (uint32_t)(right - left);
	box->height = (uint32_t)(bottom - top);
}

/* Tells what the compositor draws over every video, or reads of the desktop, that keeps it composed. */
static enum kwl_overlay_why
overlay_global_blocked(
	struct kwl_server *server)
{
	int open;

	/* The lock screen is what the user sees. */
	if (server->locked)
		return KWL_OVERLAY_WHY_LOCKED;

	/* The glass look's gestures (App Home, a corner's hint, the keyboard). */
	open = kwl_glass_overlay(server);
	if (open)
		return KWL_OVERLAY_WHY_GLASS;

	/* The compositor's dialogs, which dim the whole screen. */
	open = kwl_bluetooth_ask_showing();
	if (!open)
		open = kwl_power_dialog_showing(server);
	if (!open)
		open = kwl_system_dialog_showing();
	if (open)
		return KWL_OVERLAY_WHY_MENU;

	/* A display showing a copy of the desktop: the plane is not in the copy. */
	open = kwl_overlay_mirrored(server);
	if (open)
		return KWL_OVERLAY_WHY_MIRROR;

	/* The switcher, or a window on its way. */
	if (server->switcher.on || server->anim != NULL || server->transition != NULL)
		return KWL_OVERLAY_WHY_ANIMATION;

	/* A picture of the desktop being taken, or the screen being recorded (the video is in the frames then). */
	open = kwl_shot_waiting();
	if (!open)
		open = kwl_screenshot_waiting();
	if (!open)
		open = kwl_record_wants_frames();
	if (open)
		return KWL_OVERLAY_WHY_CAPTURE;

	/* Succeeded: nothing keeps every video composed. */
	return KWL_OVERLAY_WHY_NONE;
}

/*
 * Tells which of the compositor's menus and panels, the input method's
 * candidates, the clients' popups and what the frames draw at the pointer (a
 * drag's icon and mark, and the cursor when no plane shows it) keep a video
 * composed by lying over it.
 * A video on the plane above the desktop would cover whatever draws over it,
 * so any of them there keeps it composed.  One below the desktop shows
 * through the hole in the desktop, and what draws over it blends as over the
 * composed video, unless it reads the desktop under itself.
 */
static enum kwl_overlay_why
overlay_ui_blocked(
	struct kwl_server *server,
	const struct overlay_picture *picture)
{
	static const struct {
		int (*box)(struct kwl_server *server, struct kwl_overlay_box *box);
		enum kwl_overlay_why why;
	} uis[] = {
		{ kwl_menu_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_network_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_bluetooth_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_cloud_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_power_menu_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_volume_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_status_panel_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_record_panel_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_arrange_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_apps_bar_popup_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_titlebar_suggestions_box, KWL_OVERLAY_WHY_MENU },
		{ kwl_ime_popup_box, KWL_OVERLAY_WHY_IME },
		{ kwl_popup_box, KWL_OVERLAY_WHY_POPUP },
		{ kwl_compose_cursor_box, KWL_OVERLAY_WHY_CURSOR }
	};
	struct kwl_overlay_box box;
	struct overlay_rect rect;
	size_t index;
	int shown;
	int overlap;

	/* Below the desktop only the glass that reads it counts. */
	if (picture->below)
		return overlay_glass_blocked(server, &picture->logical);

	/* Above it, anything that draws over the video's place. */
	for (index = 0U; index < sizeof(uis) / sizeof(uis[0]); index++) {
		shown = uis[index].box(server, &box);
		if (!shown)
			continue;
		rect.x = box.x;
		rect.y = box.y;
		rect.width = box.width;
		rect.height = box.height;
		overlap = overlay_rects_overlap(&picture->logical, &rect);
		if (overlap)
			return uis[index].why;
	}

	/* Succeeded: nothing lies over the video. */
	return KWL_OVERLAY_WHY_NONE;
}

/*
 * Tells whether glass that reads the desktop under itself reaches a video
 * below the desktop: the arrangement menu's, which samples the scene under
 * it blurred, the hole and all, as far as the blur carries.  (The on-screen
 * keyboard of --keyboard-blur reads it too, but it keeps every video
 * composed while it shows.)  The glass of a window that asked for a blur
 * (set_blur), or centred in the docked space, reads the scene too, but only
 * the windows below it: a video of a window under such a one takes the
 * plane only when that glass does not reach it (overlay_above_clear).  The
 * rest samples the blurred wallpaper.
 */
static enum kwl_overlay_why
overlay_glass_blocked(
	struct kwl_server *server,
	const struct overlay_rect *video)
{
	struct kwl_overlay_box box;
	struct overlay_rect rect;
	uint32_t scale;
	uint32_t reach;
	int solid;
	int shown;
	int overlap;

	/* Solid panels, the solid look and the plain look blur nothing. */
	if (!server->glass || server->panels_opaque != 0U)
		return KWL_OVERLAY_WHY_NONE;
	solid = kwl_glass_solid(server);
	if (solid)
		return KWL_OVERLAY_WHY_NONE;
	shown = kwl_arrange_box(server, &box);
	if (!shown)
		return KWL_OVERLAY_WHY_NONE;

	/* The menu, grown by the blur's reach in the desktop's units. */
	scale = KWL_SCALE_ONE;
	if (server->scale120 != 0U)
		scale = server->scale120;
	reach = (kwl_backdrop_reach() * KWL_SCALE_ONE + scale - 1U) / scale;
	rect.x = box.x - (int32_t)reach;
	rect.y = box.y - (int32_t)reach;
	rect.width = box.width + 2U * reach;
	rect.height = box.height + 2U * reach;
	overlap = overlay_rects_overlap(video, &rect);
	if (overlap)
		return KWL_OVERLAY_WHY_MENU;

	/* Succeeded: the glass does not see the video. */
	return KWL_OVERLAY_WHY_NONE;
}

/*
 * Tells whether the video, or the window it lies in, reaches another
 * output of the extended desktop: that output draws its own picture of the
 * window, which the anchor's plane is not part of.
 */
static int
overlay_on_other_output(
	struct kwl_server *server,
	struct kwl_object *top,
	const struct overlay_rect *video)
{
	struct kwl_plane_rect outputs[KWL_PLANE_SLOTS];
	struct overlay_rect window;
	struct overlay_rect output;
	int32_t x;
	int32_t y;
	float scale_x;
	float scale_y;
	uint32_t width;
	uint32_t height;
	unsigned count;
	unsigned slot;
	int over_video;
	int over_window;

	/* The window as it is shown. */
	overlay_window_transform(server, top, &x, &y, &scale_x, &scale_y);
	kwl_surface_size(top, &width, &height);
	window.x = x;
	window.y = y;
	window.width = (uint32_t)((float)width * scale_x + 0.5f);
	window.height = (uint32_t)((float)height * scale_y + 0.5f);

	/* Every other output shown (those not shown have no size). */
	count = kwl_outputs(server, outputs);
	for (slot = 0U; slot < count; slot++) {
		if (slot == KWL_PLANE_ANCHOR || outputs[slot].width == 0U)
			continue;
		output.x = outputs[slot].x;
		output.y = outputs[slot].y;
		output.width = outputs[slot].width;
		output.height = outputs[slot].height;
		over_video = overlay_rects_overlap(video, &output);
		over_window = overlay_rects_overlap(&window, &output);
		if (over_video || over_window)
			return 1;
	}

	/* Succeeded: only the anchor shows it. */
	return 0;
}

static int
overlay_rects_overlap(
	const struct overlay_rect *a,
	const struct overlay_rect *b)
{
	int64_t ax2;
	int64_t ay2;
	int64_t bx2;
	int64_t by2;

	ax2 = (int64_t)a->x + (int64_t)a->width;
	ay2 = (int64_t)a->y + (int64_t)a->height;
	bx2 = (int64_t)b->x + (int64_t)b->width;
	by2 = (int64_t)b->y + (int64_t)b->height;
	if (ax2 <= (int64_t)b->x || bx2 <= (int64_t)a->x)
		return 0;
	if (ay2 <= (int64_t)b->y || by2 <= (int64_t)a->y)
		return 0;
	return 1;
}

static void
overlay_window_transform(
	struct kwl_server *server,
	struct kwl_object *top,
	int32_t *win_x,
	int32_t *win_y,
	float *scale_x,
	float *scale_y)
{
	uint32_t body_w;
	uint32_t body_h;
	uint32_t top_w;
	uint32_t top_h;

	if (!server->glass) {
		*win_x = top->x;
		*win_y = top->y;
		*scale_x = 1.0f;
		*scale_y = 1.0f;
		return;
	}

	kwl_glass_body_rect(server, top, win_x, win_y, &body_w, &body_h);
	kwl_surface_size(top, &top_w, &top_h);
	if (top_w == 0U || top_h == 0U || body_w == 0U || body_h == 0U) {
		*scale_x = 1.0f;
		*scale_y = 1.0f;
		return;
	}
	*scale_x = (float)body_w / (float)top_w;
	*scale_y = (float)body_h / (float)top_h;
}

static int
overlay_subsurface_rect(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *target,
	struct overlay_rect *rect)
{
	struct kwl_object *chain[16];
	struct kwl_object *cur;
	int32_t win_x;
	int32_t win_y;
	float scale_x;
	float scale_y;
	float fx;
	float fy;
	uint32_t w;
	uint32_t h;
	unsigned depth;
	unsigned i;

	overlay_window_transform(server, top, &win_x, &win_y, &scale_x, &scale_y);
	fx = (float)win_x;
	fy = (float)win_y;

	if (target != top) {
		depth = 0U;
		cur = target;
		while (cur != NULL && cur != top) {
			if (depth >= 16U || cur->sub_parent == NULL)
				return 0;
			chain[depth++] = cur;
			cur = cur->sub_parent;
		}
		if (cur != top)
			return 0;
		for (i = depth; i > 0U; i--) {
			cur = chain[i - 1U];
			fx += (float)kwl_units_from_client(cur, cur->sub_x) * scale_x;
			fy += (float)kwl_units_from_client(cur, cur->sub_y) * scale_y;
		}
	}

	kwl_surface_size(target, &w, &h);
	if (w == 0U || h == 0U) {
		if (target->current == NULL || target->current->import == NULL)
			return 0;
		w = target->current->import->width;
		h = target->current->import->height;
	}
	if (w == 0U || h == 0U)
		return 0;

	rect->x = (int32_t)(fx + (fx >= 0.0f ? 0.5f : -0.5f));
	rect->y = (int32_t)(fy + (fy >= 0.0f ? 0.5f : -0.5f));
	rect->width = (uint32_t)((float)w * scale_x + 0.5f);
	rect->height = (uint32_t)((float)h * scale_y + 0.5f);
	if (rect->width == 0U || rect->height == 0U)
		return 0;
	return 1;
}

static int
overlay_sibling_occluded_walk(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *parent,
	struct kwl_object *cand,
	const struct overlay_rect *cand_rect,
	int *seen_cand,
	unsigned depth)
{
	struct kwl_object *child;

	if (depth >= 16U)
		return 1;

	for (child = parent->sub_children; child != NULL; child = child->sub_next) {
		if (child->dead)
			continue;
		if (child == cand) {
			*seen_cand = 1;
			/* Children stacked above cand itself also occlude it. */
			if (overlay_sibling_occluded_walk(server, top, child, cand, cand_rect, seen_cand, depth + 1U))
				return 1;
			continue;
		}
		if (child->sub_above != 0U) {
			if (*seen_cand && child->current != NULL) {
				struct overlay_rect sib_rect;

				if (!overlay_subsurface_rect(server, top, child, &sib_rect))
					return 1;
				if (overlay_rects_overlap(cand_rect, &sib_rect))
					return 1;
			}
			if (overlay_sibling_occluded_walk(server, top, child, cand, cand_rect, seen_cand, depth + 1U))
				return 1;
		}
	}
	return 0;
}

static int
overlay_sibling_occluded(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *cand,
	const struct overlay_rect *cand_rect)
{
	int seen;

	if (cand == top) {
		struct kwl_object *child;

		for (child = top->sub_children; child != NULL; child = child->sub_next) {
			if (!child->dead && child->sub_above != 0U && child->current != NULL)
				return 1;
		}
		return 0;
	}

	if (cand != top && cand->sub_above == 0U)
		return 0;

	seen = 0;
	return overlay_sibling_occluded_walk(server, top, top, cand, cand_rect, &seen, 0U);
}

/* Tells whether a surface holds a picture the plane can show. */
static int
overlay_pickable(
	const struct kwl_object *surface)
{
	/* A current NV12 image the display can scan out. */
	if (surface->dead || surface->current == NULL || surface->current->import == NULL)
		return 0;
	if (!surface->current->import->nv12)
		return 0;
	if (!surface->current->has_scanout_desc || surface->current->scanout_fd < 0)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/*
 * Collects the videos of the window on top: its sub-surfaces at every depth,
 * those above their parent first, or else the window itself when it is
 * fullscreen.  Then those below the windows under it that show through
 * everything drawn over them.
 */
static void
overlay_collect(
	struct kwl_server *server,
	struct kwl_object *top,
	struct overlay_candidates *found,
	uint64_t now_ms)
{
	int pickable;

	/* Only a window on screen. */
	found->top = top;
	found->count = 0U;
	found->occluded = 0U;
	if (top == NULL || top->dead || !top->mapped || top->minimized)
		return;

	/* The sub-surfaces. */
	overlay_collect_walk(server, top, top, found, now_ms, 0U);

	/* A fullscreen video window with no sub-surface video. */
	pickable = overlay_pickable(top);
	if (found->count == 0U && found->occluded == 0U && top->fullscreen && pickable)
		overlay_collect_one(server, top, top, found, now_ms);

	/*
	 * A window under a fullscreen one is not drawn, and only a plane below
	 * the desktop can show a video of one.
	 */
	if (top->fullscreen || !server->overlay_below_ok)
		return;
	overlay_collect_lower(server, top, found, now_ms);
}

/* Collects the videos below one surface, those above it first. */
static void
overlay_collect_walk(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *parent,
	struct overlay_candidates *found,
	uint64_t now_ms,
	unsigned depth)
{
	struct kwl_object *child;
	unsigned side;
	unsigned above;
	int pickable;

	/* A tree deeper than any client makes is not followed. */
	if (depth >= 16U)
		return;

	/* The children above their parent, then those below. */
	for (side = 0U; side < 2U; side++) {
		for (child = parent->sub_children; child != NULL; child = child->sub_next) {
			above = 0U;
			if (child->sub_above != 0U)
				above = 1U;
			if (child->dead || above == side)
				continue;
			pickable = overlay_pickable(child);
			if (pickable)
				overlay_collect_one(server, top, child, found, now_ms);
			overlay_collect_walk(server, top, child, found, now_ms, depth + 1U);
		}
	}
}

/* Collects the videos of the windows of the anchor's desktop that lie under the window on top. */
static void
overlay_collect_lower(
	struct kwl_server *server,
	struct kwl_object *top,
	struct overlay_candidates *found,
	uint64_t now_ms)
{
	struct kwl_client *client;
	struct kwl_object *window;
	unsigned output;
	int desktop_surface;

	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (window = client->objects; window != NULL; window = window->next) {
			if (window == top || window->kind != KWL_SURFACE || window->dead || !window->mapped)
				continue;
			if (window->desktop != server->desktop || window->minimized || window->map_order >= top->map_order)
				continue;
			output = kwl_window_output(window);
			desktop_surface = kwl_desktop_is(window);
			if (output != KWL_PLANE_ANCHOR || desktop_surface)
				continue;
			overlay_collect_walk(server, window, window, found, now_ms, 0U);
		}
	}
}

/* Adds one video, unless it cannot be placed or something lies over it; the smallest makes room for a larger one. */
static void
overlay_collect_one(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *surface,
	struct overlay_candidates *found,
	uint64_t now_ms)
{
	struct overlay_picture picture;
	uint64_t area;
	uint32_t serial;
	unsigned index;
	unsigned smallest;
	int made;
	int occluded;
	int clear;
	int waiting;

	/* Where the plane would show it. */
	made = overlay_picture_make(server, top, surface, &picture);
	if (!made)
		return;

	/* A sibling over it would be hidden by the plane. */
	serial = overlay_surface_serial(server, surface);
	occluded = overlay_sibling_occluded(server, top, surface, &picture.logical);
	if (occluded) {
		if (serial == server->overlay_machine.surface)
			found->occluded = 1U;
		return;
	}

	/* A video of a window under the top one must show through all that is drawn over it. */
	if (top != found->top) {
		if (!picture.below)
			return;
		clear = overlay_above_clear(server, top, &picture);
		if (!clear) {
			if (serial == server->overlay_machine.surface)
				found->occluded = 1U;
			return;
		}
	}

	/* The place in the list: the next one, or the smallest video's when the list is full. */
	area = overlay_picture_area(server, &picture);
	index = found->count;
	if (index == OVERLAY_PICKS) {
		smallest = 0U;
		for (index = 1U; index < OVERLAY_PICKS; index++) {
			if (found->picks[index].area < found->picks[smallest].area)
				smallest = index;
		}
		if (area <= found->picks[smallest].area)
			return;
		index = smallest;
	} else {
		found->count++;
	}

	/* What the choice compares, and what would be shown. */
	waiting = kwl_overlay_memory_waiting(&surface->overlay_memory, &picture.key, now_ms);
	found->picks[index].surface = serial;
	found->picks[index].area = area;
	found->picks[index].updates = overlay_rate_now(surface, now_ms);
	found->picks[index].waiting = (unsigned)waiting;
	found->pictures[index] = picture;
}

/*
 * Tells whether everything drawn over a video of a window lets it show
 * through the hole: every window higher on the desktop, with its
 * sub-surfaces.
 */
static int
overlay_above_clear(
	struct kwl_server *server,
	struct kwl_object *window,
	const struct overlay_picture *picture)
{
	struct kwl_overlay_cover covers[OVERLAY_COVERS];
	struct kwl_overlay_box video;
	struct kwl_client *client;
	struct kwl_object *above;
	unsigned count;
	int desktop_surface;
	int fits;
	int clear;

	count = 0U;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (above = client->objects; above != NULL; above = above->next) {
			if (above->kind != KWL_SURFACE || above->dead || !above->mapped)
				continue;
			if (above->desktop != server->desktop || above->minimized || above->map_order <= window->map_order)
				continue;
			desktop_surface = kwl_desktop_is(above);
			if (desktop_surface)
				continue;

			/* More than the list holds cannot be judged. */
			if (count == OVERLAY_COVERS)
				return 0;
			overlay_window_cover(server, above, &covers[count]);
			count++;
			fits = overlay_above_children(server, above, above, covers, &count, 0U);
			if (!fits)
				return 0;
		}
	}

	video.x = picture->logical.x;
	video.y = picture->logical.y;
	video.width = picture->logical.width;
	video.height = picture->logical.height;
	clear = kwl_overlay_covers_clear(&video, picture->below, covers, count);

	/* Succeeded: whether it shows through. */
	return clear;
}

/* Adds the sub-surfaces of a window above to the list.  Returns 0 when one cannot be judged. */
static int
overlay_above_children(
	struct kwl_server *server,
	struct kwl_object *window,
	struct kwl_object *parent,
	struct kwl_overlay_cover *covers,
	unsigned *count,
	unsigned depth)
{
	const struct kwl_import *image;
	struct kwl_overlay_cover *cover;
	struct kwl_object *child;
	struct overlay_rect rect;
	int placed;
	int fits;

	if (depth >= 16U)
		return 0;
	for (child = parent->sub_children; child != NULL; child = child->sub_next) {
		if (child->dead || child->current == NULL)
			continue;
		placed = overlay_subsurface_rect(server, window, child, &rect);
		if (!placed || *count == OVERLAY_COVERS)
			return 0;

		/* A surface under a window has no glass; its picture hides what is under it when it has no alpha. */
		cover = &covers[*count];
		memset(cover, 0, sizeof(*cover));
		cover->box.x = rect.x;
		cover->box.y = rect.y;
		cover->box.width = rect.width;
		cover->box.height = rect.height;
		image = kwl_compose_surface_image(child);
		if (image != NULL && (image->nv12 || image->draw == KWL_DRAW_OPAQUE))
			cover->opaque = cover->box;
		(*count)++;

		fits = overlay_above_children(server, window, child, covers, count, depth + 1U);
		if (!fits)
			return 0;
	}

	/* Succeeded: all listed. */
	return 1;
}

/*
 * Says how a window is drawn over what lies under it: where it is, the part
 * its picture is opaque over, and in the glass look its glass and whether it
 * moves.
 */
static void
overlay_window_cover(
	struct kwl_server *server,
	struct kwl_object *window,
	struct kwl_overlay_cover *cover)
{
	const struct kwl_import *image;
	int32_t x;
	int32_t y;
	float scale_x;
	float scale_y;
	float left;
	float top;
	float right;
	float bottom;
	uint32_t width;
	uint32_t height;

	/* Where it is shown. */
	memset(cover, 0, sizeof(*cover));
	overlay_window_transform(server, window, &x, &y, &scale_x, &scale_y);
	kwl_surface_size(window, &width, &height);
	image = kwl_compose_surface_image(window);
	if (image != NULL && (width == 0U || height == 0U)) {
		width = image->width;
		height = image->height;
	}
	cover->box.x = x;
	cover->box.y = y;
	cover->box.width = (uint32_t)((float)width * scale_x + 0.5f);
	cover->box.height = (uint32_t)((float)height * scale_y + 0.5f);

	/* A picture without alpha is opaque all over, one with it where its client says, rounded inwards. */
	if (image != NULL && image->draw == KWL_DRAW_OPAQUE) {
		cover->opaque = cover->box;
	} else if (image != NULL && window->opaque_valid) {
		left = ceilf((float)kwl_units_from_client(window, window->opaque[0]) * scale_x);
		top = ceilf((float)kwl_units_from_client(window, window->opaque[1]) * scale_y);
		right = floorf((float)kwl_units_from_client(window, window->opaque[2]) * scale_x);
		bottom = floorf((float)kwl_units_from_client(window, window->opaque[3]) * scale_y);
		if (left < 0.0f)
			left = 0.0f;
		if (top < 0.0f)
			top = 0.0f;
		if (right > (float)cover->box.width)
			right = (float)cover->box.width;
		if (bottom > (float)cover->box.height)
			bottom = (float)cover->box.height;
		if (right > left && bottom > top) {
			cover->opaque.x = x + (int32_t)left;
			cover->opaque.y = y + (int32_t)top;
			cover->opaque.width = (uint32_t)(right - left);
			cover->opaque.height = (uint32_t)(bottom - top);
		}
	}

	/* The glass look's panels, blur, centring, see-through bodies and motion. */
	if (server->glass)
		kwl_glass_window_over(server, window, cover);
}

/*
 * Tells whether a window's opaque picture and the videos below it cover all
 * of area (the window's place, in the desktop's units), with every such video
 * within it: what is under them is then never seen.
 */
int
kwl_overlay_window_covered(
	struct kwl_server *server,
	struct kwl_object *top,
	const struct kwl_overlay_box *area)
{
	struct kwl_overlay_box parts[KWL_OVERLAY_COVERED_PARTS];
	struct kwl_overlay_cover cover;
	const struct kwl_import *image;
	struct kwl_object *child;
	struct overlay_rect rect;
	unsigned count;
	int placed;
	int covered;

	/* The window's own opaque part. */
	count = 0U;
	overlay_window_cover(server, top, &cover);
	if (cover.opaque.width != 0U)
		parts[count++] = cover.opaque;

	/*
	 * The pictures without alpha under it, the videos, shown composed or
	 * through the hole; one that reaches out of the window leaves the
	 * question open.
	 */
	for (child = top->sub_children; child != NULL; child = child->sub_next) {
		if (child->dead || child->sub_above != 0U || child->current == NULL)
			continue;
		image = kwl_compose_surface_image(child);
		if (image == NULL || (!image->nv12 && image->draw != KWL_DRAW_OPAQUE))
			continue;
		placed = overlay_subsurface_rect(server, top, child, &rect);
		if (!placed || count == KWL_OVERLAY_COVERED_PARTS)
			return 0;
		if (rect.x < area->x || rect.y < area->y ||
		    (int64_t)rect.x + rect.width > (int64_t)area->x + area->width ||
		    (int64_t)rect.y + rect.height > (int64_t)area->y + area->height)
			return 0;
		parts[count].x = rect.x;
		parts[count].y = rect.y;
		parts[count].width = rect.width;
		parts[count].height = rect.height;
		count++;
	}

	covered = kwl_overlay_covered(area, parts, count);

	/* Succeeded: whether nothing under it is seen. */
	return covered;
}

/*
 * Works out where and how the plane would show a video: its place on the
 * output, the part of its picture and the key.  Returns 0 when it has no
 * place.
 */
static int
overlay_picture_make(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *surface,
	struct overlay_picture *picture)
{
	struct kwl_object *buffer;
	struct kwl_overlay_box source;
	struct kwl_overlay_box destination;
	int placed;

	/* The logical place, through the window's and the sub-surfaces' transforms. */
	memset(picture, 0, sizeof(*picture));
	placed = overlay_subsurface_rect(server, top, surface, &picture->logical);
	if (!placed)
		return 0;

	/* A video below its window needs the plane below the desktop. */
	picture->window = top;
	picture->surface = surface;
	picture->buffer = surface->current;
	if (surface != top && surface->sub_above == 0U)
		picture->below = 1U;

	/* The part of the picture and the place on the output, as the composed video draws them too. */
	placed = kwl_overlay_video_boxes(server, top, surface, &source, &destination);
	if (!placed)
		return 0;
	buffer = picture->buffer;

	/* What makes it be watched again when it changes, before any cut at the output's edges. */
	picture->key.src_x = (uint32_t)source.x;
	picture->key.src_y = (uint32_t)source.y;
	picture->key.src_width = source.width;
	picture->key.src_height = source.height;
	picture->key.dst_width = destination.width;
	picture->key.dst_height = destination.height;

	/* A place partly off the output is cut; one the cut would shift stays whole and composed. */
	if (server->compose != NULL)
		(void)kwl_overlay_clip(&source, &destination, server->compose->mode_width, server->compose->mode_height);
	picture->dst_x = destination.x;
	picture->dst_y = destination.y;
	picture->dst_w = destination.width;
	picture->dst_h = destination.height;
	picture->src_x = (uint32_t)source.x;
	picture->src_y = (uint32_t)source.y;
	picture->src_w = source.width;
	picture->src_h = source.height;
	picture->key.format = KL_BACKEND_GPU_OVERLAY_FORMAT_NV12;
	picture->key.below = picture->below;
	picture->key.layout = kl_backend_gpu_overlay_layout(buffer->scanout_desc, buffer->scanout_size);
	picture->key.output_generation = server->overlay_output_generation;

	/* Succeeded: it has a place. */
	return 1;
}

/* Tells what keeps this video composed: the output's limits, the system bar, its window and its colour. */
static enum kwl_overlay_why
overlay_picture_blocked(
	struct kwl_server *server,
	struct kwl_object *top,
	const struct overlay_picture *picture)
{
	struct kwl_compose *compose;
	struct kwl_object *parent;
	struct kwl_object *buffer;
	int32_t bar_band;
	uint32_t buf_w;
	uint32_t buf_h;
	int colour;
	int other;

	/* A video below its window needs an output that stacks the overlay below the primary. */
	if (picture->below && !server->overlay_below_ok)
		return KWL_OVERLAY_WHY_NO_UNDERLAY;

	/* The height of the system bar's band that an overlay may not go under: the glass look's, or the plain look's while it keeps one. */
	bar_band = kwl_plain_bar_top(server);
	if (server->glass)
		bar_band = KWL_GLASS_TOP;

	/* An overlay is a plane above the bar: a video that reaches into the band stays composed. */
	if (!picture->below && bar_band > 0 && !server->bar_hidden && !top->fullscreen && picture->logical.y < bar_band)
		return KWL_OVERLAY_WHY_WINDOW;

	/* A window another output shows too is composed for it. */
	other = overlay_on_other_output(server, top, &picture->logical);
	if (other)
		return KWL_OVERLAY_WHY_OTHER_OUTPUT;

	/* The whole rectangle on the output, within the plane's sizes. */
	compose = server->compose;
	if (picture->dst_x < 0 || picture->dst_y < 0 ||
	    picture->dst_w < 2U || picture->dst_h < 2U ||
	    (uint32_t)picture->dst_x + picture->dst_w > compose->mode_width ||
	    (uint32_t)picture->dst_y + picture->dst_h > compose->mode_height ||
	    picture->dst_w > server->overlay_max_dst_w ||
	    picture->dst_h > server->overlay_max_dst_h)
		return KWL_OVERLAY_WHY_DST_BOUNDS;

	/*
	 * The buffer the output showed when it took the overlay off by itself
	 * is composed (kwl_overlay_lost): a paused video stays on screen
	 * without trying the overlay again; a new buffer goes to the overlay.
	 */
	buffer = picture->buffer;
	if (server->overlay_lost_handle != 0U) {
		if (buffer->overlay_handle == server->overlay_lost_handle)
			return KWL_OVERLAY_WHY_LOST;
		server->overlay_lost_handle = 0U;
	}

	/*
	 * The part of the picture and the scaling the plane takes.  The plane
	 * reads NV12's chroma a pair of columns and rows at a time, so a part
	 * of an odd place or size cannot be shown.
	 */
	buf_w = buffer->import->width;
	buf_h = buffer->import->height;
	if (picture->src_w < 2U || picture->src_h < 2U ||
	    ((picture->src_x | picture->src_y | picture->src_w | picture->src_h) & 1U) != 0U ||
	    picture->src_x + picture->src_w > buf_w ||
	    picture->src_y + picture->src_h > buf_h ||
	    picture->src_w > server->overlay_max_src_w ||
	    picture->src_h > server->overlay_max_src_h ||
	    picture->dst_w * 3U < picture->src_w || picture->dst_w > picture->src_w * 10U ||
	    picture->dst_h * 3U < picture->src_h || picture->dst_h > picture->src_h * 10U)
		return KWL_OVERLAY_WHY_SRC_SCALE;

	/* A video below a window whose image is opaque would never show through it. */
	parent = picture->surface->sub_parent;
	if (picture->below && parent != NULL && parent->current != NULL && parent->current->import != NULL &&
	    parent->current->import->draw == KWL_DRAW_OPAQUE)
		return KWL_OVERLAY_WHY_OPAQUE_PARENT;

	/* A colour the plane shows differently from the desktop's shader. */
	colour = kl_backend_gpu_overlay_colour(buffer->scanout_desc, buffer->scanout_size);
	if (!colour)
		return KWL_OVERLAY_WHY_COLOUR;

	/* Succeeded: the plane can show it. */
	return KWL_OVERLAY_WHY_NONE;
}

/* The part of a video's place on the output, in physical pixels. */
static uint64_t
overlay_picture_area(
	const struct kwl_server *server,
	const struct overlay_picture *picture)
{
	int64_t x0;
	int64_t y0;
	int64_t x1;
	int64_t y1;

	/* The place cut at the output's edges. */
	x0 = picture->dst_x;
	y0 = picture->dst_y;
	x1 = x0 + (int64_t)picture->dst_w;
	y1 = y0 + (int64_t)picture->dst_h;
	if (x0 < 0)
		x0 = 0;
	if (y0 < 0)
		y0 = 0;
	if (server->compose != NULL && x1 > (int64_t)server->compose->mode_width)
		x1 = (int64_t)server->compose->mode_width;
	if (server->compose != NULL && y1 > (int64_t)server->compose->mode_height)
		y1 = (int64_t)server->compose->mode_height;
	if (x1 <= x0 || y1 <= y0)
		return 0U;

	/* Succeeded: the visible pixels. */
	return (uint64_t)(x1 - x0) * (uint64_t)(y1 - y0);
}

/* The new pictures a surface had in the last second, 0 once it stopped. */
static uint32_t
overlay_rate_now(
	const struct kwl_object *surface,
	uint64_t now_ms)
{
	/* A count older than two periods is stale. */
	if (now_ms - surface->overlay_rate_ms >= 2U * OVERLAY_RATE_MS)
		return 0U;

	/* Succeeded: the last full period's count. */
	return surface->overlay_rate;
}

/*
 * Gives the part of a video's picture the plane takes (on even pixels) and
 * its place on the output in physical pixels, as the video lies in top's
 * window now.  The composed video is drawn at the same ones, so that it does
 * not move when the plane takes it or gives it back.  Returns 0 when it has
 * no place or no picture.
 */
int
kwl_overlay_video_boxes(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_object *surface,
	struct kwl_overlay_box *source,
	struct kwl_overlay_box *destination)
{
	struct overlay_rect logical;
	const struct kwl_import *import;
	unsigned phys_scale;
	uint32_t width;
	uint32_t height;
	uint32_t taken;
	float uv[4];
	int placed;

	/* A picture to take a part of. */
	if (surface->current == NULL || surface->current->import == NULL)
		return 0;
	import = surface->current->import;

	/* The logical place, through the window's and the sub-surfaces' transforms. */
	placed = overlay_subsurface_rect(server, top, surface, &logical);
	if (!placed)
		return 0;

	/* The place on the output, in physical pixels. */
	phys_scale = KWL_SCALE_ONE;
	if (server->scale120 != 0U)
		phys_scale = server->scale120;
	destination->x = kwl_scale_snap(logical.x, phys_scale);
	destination->y = kwl_scale_snap(logical.y, phys_scale);
	destination->width = (uint32_t)(((uint64_t)logical.width * (uint64_t)phys_scale + (uint64_t)(KWL_SCALE_ONE / 2U)) / (uint64_t)KWL_SCALE_ONE);
	destination->height = (uint32_t)(((uint64_t)logical.height * (uint64_t)phys_scale + (uint64_t)(KWL_SCALE_ONE / 2U)) / (uint64_t)KWL_SCALE_ONE);

	/* The part of the picture its viewport takes, on even pixels. */
	width = import->width;
	height = import->height;
	kwl_viewport_source(surface, uv);
	source->x = (int32_t)(((uint32_t)(uv[0] * (float)width + 0.5f)) & ~1U);
	source->y = (int32_t)(((uint32_t)(uv[1] * (float)height + 0.5f)) & ~1U);
	taken = ((uint32_t)((uv[2] - uv[0]) * (float)width + 0.5f)) & ~1U;
	source->width = taken != 0U ? taken : width;
	taken = ((uint32_t)((uv[3] - uv[1]) * (float)height + 0.5f)) & ~1U;
	source->height = taken != 0U ? taken : height;

	/* Succeeded: both rectangles. */
	return 1;
}

/* The surface's name for the choice and the machine, unique on this server (protocol ids repeat across clients). */
static uint32_t
overlay_surface_serial(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	/* Given once, never 0. */
	if (surface->overlay_serial == 0U) {
		server->overlay_serial_last++;
		if (server->overlay_serial_last == 0U)
			server->overlay_serial_last++;
		surface->overlay_serial = server->overlay_serial_last;
	}

	/* Succeeded: its name. */
	return surface->overlay_serial;
}

int
kwl_overlay_pass(
	struct kwl_server *server,
	struct kwl_object *top,
	unsigned had_other_dirty)
{
	uint64_t start;
	uint64_t spent;
	int handled;

	/* What the last ten seconds held, said before this pass adds to the next. */
	overlay_sum_report(server);

	/* The pass, timed (KWL PERF overlay). */
	start = kwl_cycles();
	handled = overlay_pass_run(server, top, had_other_dirty);
	spent = kwl_cycles() - start;
	server->perf.overlay_pass_cycles += spent;
	if (spent > server->perf.overlay_pass_max_cycles)
		server->perf.overlay_pass_max_cycles = spent;
	overlay_perf_waiting(server);

	/* Reports whether the overlay took the frame. */
	return handled;
}

/*
 * Counts a surface's new picture, for the choice of the video and for the
 * overlay's measurements: a picture of the surface on the plane that a newer
 * one replaced before the plane took it is counted (KWL PERF overlay).
 */
void
kwl_overlay_replaced(
	struct kwl_server *server,
	struct kwl_object *surface,
	const struct kwl_object *previous)
{
	uint64_t now;

	/* The new pictures of each second. */
	if (surface->current != NULL) {
		now = kwl_milliseconds();
		if (now - surface->overlay_rate_ms >= OVERLAY_RATE_MS) {
			surface->overlay_rate = surface->overlay_rate_count;
			surface->overlay_rate_count = 0U;
			surface->overlay_rate_ms = now;
		}
		surface->overlay_rate_count++;
		surface->overlay_pictures++;
	}

	/* A sub-surface's picture taken, or taken away. */
	if (surface->sub_parent != NULL)
		overlay_trace(server, "taken", surface, surface->current, 0U);

	/* Only the surface on the plane, whose hole is drawn, loses a picture. */
	if (!server->overlay_active || surface != server->overlay_surface)
		return;
	if (previous == NULL || previous == surface->current)
		return;

	/* The plane took this one. */
	if (previous->overlay_handle != 0U && previous->overlay_handle == server->overlay_last_handle)
		return;

	server->perf.overlay_replaced++;
}

/*
 * Writes a line of the video's way when the environment has KWL_VIDEO_TRACE:
 * a sub-surface's picture taken (buffer 0: taken away), a picture given to
 * the plane alone, or a frame given with the buffer its plane state shows
 * (0: none); without a hole a frame draws each surface's picture taken last.
 */
static void
overlay_trace(
	struct kwl_server *server,
	const char *path,
	const struct kwl_object *surface,
	const struct kwl_object *buffer,
	uint64_t number)
{
	static int known;
	static const char *asked;
	int quiet;

	/* The environment, read once by the event loop's thread. */
	if (!known)
		asked = getenv("KWL_VIDEO_TRACE");
	known = 1;
	if (asked == NULL)
		return;

	/* A secret is being typed, whose presses the frames' times would tell. */
	quiet = kwl_log_quiet(server);
	if (quiet)
		return;

	/* The line. */
	printf("KWL VIDEO t_us=%llu %s frame=%llu surface=%u buffer=%u picture=%u hole=%u state=%s\n",
	       (unsigned long long)kwl_log_us(), path, (unsigned long long)number, surface != NULL ? surface->id : 0U, buffer != NULL ? buffer->id : 0U,
	       surface != NULL ? surface->overlay_pictures : 0U, server->overlay_active, kwl_overlay_state_name(server->overlay_machine.state));
}

/*
 * A buffer handed to the overlay plane lost its last hold: the time from the
 * handing to the release its client gets now is measured (KWL PERF overlay).
 * A buffer with no release to give, destroyed or with its client failed, is
 * only forgotten.
 */
void
kwl_overlay_buffer_returned(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	uint64_t spent;
	unsigned second;

	spent = kwl_cycles() - buffer->overlay_handed_cycles;
	buffer->overlay_handed_cycles = 0U;
	if (!buffer->busy || buffer->dead || buffer->client->fatal)
		return;

	second = overlay_perf_second(server);
	if (spent > server->perf.overlay_return_max_cycles[second])
		server->perf.overlay_return_max_cycles[second] = spent;
}

/*
 * Routes a video to the overlay plane (kwl_overlay_pass): gathers the pass's
 * facts, lets the state machine (overlay-state.c) take its transitions, and
 * shows the video while the desktop has a hole for it.  Returns 1 when the
 * pass needs no frame of its own.
 */
static int
overlay_pass_run(
	struct kwl_server *server,
	struct kwl_object *top,
	unsigned had_other_dirty)
{
	struct kwl_overlay_facts facts;
	struct overlay_picture picture;
	uint64_t ask;
	int usable;
	int hole;
	int handled;

	/* The buffers the plane no longer reads. */
	overlay_reap_waiting(server);
	overlay_waiting_watch(server);

	/* A job whose answer was not known when it was shown is asked again. */
	ask = server->overlay_ask_number;
	if (ask != 0U) {
		server->overlay_ask_number = 0U;
		overlay_answer_read(server, ask, 0U);
	}

	/* What the output can show, asked once for each output and again after long refusals, and told to the clients. */
	usable = overlay_output_usable(server);
	if (usable) {
		if (!server->overlay_caps_valid || server->overlay_caps_ask)
			overlay_caps_query(server);
		overlay_caps_publish(server, 1U);
	} else {
		overlay_caps_publish(server, 0U);
	}

	/* The facts, the picture imported, and the transitions. */
	overlay_facts_take(server, top, &facts, &picture);
	if (facts.surface != 0U)
		overlay_sum.seen = 1U;
	overlay_import(server, &facts, &picture);
	overlay_machine_run(server, &facts);

	/* The video shown while the desktop has a hole for it. */
	hole = kwl_overlay_machine_hole(&server->overlay_machine);
	if (hole && picture.surface != NULL) {
		handled = overlay_hole_present(server, top, &picture, had_other_dirty);
		return handled;
	}

	/* A buffer still held after the hole closed. */
	if (server->overlay_held_buffer != NULL)
		overlay_release_held(server);

	/* Succeeded: the video is composed. */
	return 0;
}

/* Tells why the output cannot take any video now, KWL_OVERLAY_WHY_NONE when it can. */
static enum kwl_overlay_why
overlay_output_state(
	const struct kwl_server *server)
{
	int usable;

	/* An open output in window mode, not turned. */
	usable = overlay_output_usable(server);
	if (!usable) {
		if (server->sleep_hold)
			return KWL_OVERLAY_WHY_SLEEP;
		if (server->compose != NULL && server->compose->rotation != 0U)
			return KWL_OVERLAY_WHY_ROTATED;
		return KWL_OVERLAY_WHY_OUTPUT_CLOSED;
	}

	/* The screen is black, or a window is shown straight. */
	if (server->screen_off)
		return KWL_OVERLAY_WHY_SCREEN_OFF;
	if (server->scanout != NULL || server->scanout_entering != NULL)
		return KWL_OVERLAY_WHY_SCANOUT;

	/* An output with no NV12 overlay. */
	if (!server->overlay_caps_valid || !server->overlay_supported)
		return KWL_OVERLAY_WHY_NO_UNDERLAY;
	if ((server->overlay_formats & KL_BACKEND_GPU_OVERLAY_FORMAT_NV12) == 0U)
		return KWL_OVERLAY_WHY_NO_UNDERLAY;

	/* Succeeded: it can. */
	return KWL_OVERLAY_WHY_NONE;
}

/* Tells whether the output can be asked about, and told to the clients as having, an overlay. */
static int
overlay_output_usable(
	const struct kwl_server *server)
{
	const struct kwl_compose *compose;

	/* An open output with a swapchain, in window mode, not asleep and not turned. */
	compose = server->compose;
	if (compose == NULL || !compose->output_open || compose->headless)
		return 0;
	if (compose->output.swapchain == VK_NULL_HANDLE)
		return 0;
	if (!server->windowed || server->sleep_hold || compose->rotation != 0U)
		return 0;

	/*
	 * An opening not proven yet composes every frame: the output may
	 * refuse a plane's state, leave the frame out and still say it took it,
	 * so only a composed frame proves the opening.
	 */
	if (compose->switch_proving != 0U || compose->resolution_proving != 0U)
		return 0;

	/* Succeeded: it can. */
	return 1;
}

/*
 * Asks what the output's overlay plane can show.  An answer that waits on a
 * state not decided yet, or that brings a refusal, keeps what was known and
 * asks again on a later pass.
 */
static void
overlay_caps_query(
	struct kwl_server *server)
{
	struct kl_backend_gpu_overlay_caps caps;
	VkResult result;

	/* The query. */
	memset(&caps, 0, sizeof(caps));
	result = kl_backend_gpu_overlay_query(server->compose->output.swapchain, &caps);

	/* A state not decided yet, or refused, is answered first. */
	if (result == VK_NOT_READY)
		return;
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		overlay_answer_refused(server, result);
		return;
	}

	/* The answer replaces what was known; a failure means no overlay. */
	server->overlay_caps_ask = 0U;
	server->overlay_caps_valid = 1U;
	server->overlay_supported = 0U;
	if (result != VK_SUCCESS || server->overlay_off != 0U)
		return;
	if (caps.formats != 0U)
		server->overlay_supported = 1U;
	server->overlay_formats = caps.formats;
	server->overlay_max_src_w = caps.max_src_width;
	server->overlay_max_src_h = caps.max_src_height;
	server->overlay_max_dst_w = caps.max_dst_width;
	server->overlay_max_dst_h = caps.max_dst_height;
	server->overlay_below_ok = 0U;
	if ((caps.flags & KL_BACKEND_GPU_OVERLAY_BELOW) != 0U)
		server->overlay_below_ok = 1U;
}

/* Finds out what this pass knows: the output, what keeps videos composed, and the chosen video. */
static void
overlay_facts_take(
	struct kwl_server *server,
	struct kwl_object *top,
	struct kwl_overlay_facts *facts,
	struct overlay_picture *picture)
{
	struct overlay_candidates found;
	struct kwl_object *surface;
	uint32_t chosen;
	unsigned index;
	int imported;

	/* The clock, the output and the answers still to come. */
	memset(facts, 0, sizeof(*facts));
	memset(picture, 0, sizeof(*picture));
	facts->now_ms = kwl_milliseconds();
	facts->unavailable = overlay_output_state(server);

	/* A video being taken off for the output's next use is not put back meanwhile. */
	if (facts->unavailable == KWL_OVERLAY_WHY_NONE &&
	    server->overlay_quiescing &&
	    facts->now_ms - server->overlay_quiesce_ms < OVERLAY_QUIESCE_MS)
		facts->unavailable = server->overlay_quiesce_why;

	if (server->overlay_answered_number < server->overlay_carried_number)
		facts->answers_pending = 1U;

	/* Without an output there is no place for a video. */
	if (server->compose == NULL || !server->compose->output_open || server->compose->output.swapchain == VK_NULL_HANDLE)
		return;

	/* The videos of the window on top, and the one chosen. */
	overlay_collect(server, top, &found, facts->now_ms);
	chosen = kwl_overlay_choose(&server->overlay_choice, found.picks, found.count, facts->now_ms);
	if (chosen == 0U) {
		/* The watched video left only because something lies over it. */
		if (found.occluded) {
			facts->surface = server->overlay_machine.surface;
			facts->memory = server->overlay_machine.memory;
			facts->key = server->overlay_machine.key;
			facts->blocked = KWL_OVERLAY_WHY_WINDOW;
		}
		return;
	}

	/* Its picture as the plane would show it. */
	for (index = 0U; index < found.count; index++) {
		if (found.picks[index].surface == chosen)
			break;
	}
	*picture = found.pictures[index];
	surface = picture->surface;
	facts->surface = chosen;
	facts->memory = &surface->overlay_memory;
	facts->key = picture->key;
	facts->dst_x = picture->dst_x;
	facts->dst_y = picture->dst_y;

	/* A new picture since the last pass. */
	if (server->overlay_seen_surface != chosen || server->overlay_seen_pictures != surface->overlay_pictures)
		facts->fresh = 1U;
	server->overlay_seen_surface = chosen;
	server->overlay_seen_pictures = surface->overlay_pictures;

	/* What keeps it composed, and whether the plane has its picture. */
	facts->blocked = overlay_global_blocked(server);
	if (facts->blocked == KWL_OVERLAY_WHY_NONE)
		facts->blocked = overlay_ui_blocked(server, picture);
	if (facts->blocked == KWL_OVERLAY_WHY_NONE)
		facts->blocked = overlay_picture_blocked(server, picture->window, picture);
	imported = 0;
	if (picture->buffer->overlay_handle != 0U)
		imported = 1;
	facts->imported = (unsigned)imported;

	/* What the log says of it. */
	server->overlay_subject.serial = chosen;
	server->overlay_subject.id = surface->id;
	server->overlay_subject.below = picture->below;
	server->overlay_subject.src.x = (int32_t)picture->src_x;
	server->overlay_subject.src.y = (int32_t)picture->src_y;
	server->overlay_subject.src.width = picture->src_w;
	server->overlay_subject.src.height = picture->src_h;
	server->overlay_subject.dst.x = picture->dst_x;
	server->overlay_subject.dst.y = picture->dst_y;
	server->overlay_subject.dst.width = picture->dst_w;
	server->overlay_subject.dst.height = picture->dst_h;
}

/* Imports the watched video's picture for the plane, before the machine decides on it. */
static void
overlay_import(
	struct kwl_server *server,
	struct kwl_overlay_facts *facts,
	const struct overlay_picture *picture)
{
	struct kwl_object *buffer;
	enum kwl_overlay_state state;
	VkResult result;
	uint64_t started;
	uint64_t spent;

	/* Only a watched video that stays watched, not yet imported. */
	state = server->overlay_machine.state;
	if (state != KWL_OVERLAY_SETTLING && state != KWL_OVERLAY_ENTERING && state != KWL_OVERLAY_PLANE)
		return;
	if (picture->surface == NULL || facts->surface != server->overlay_machine.surface)
		return;
	if (facts->unavailable != KWL_OVERLAY_WHY_NONE || facts->blocked != KWL_OVERLAY_WHY_NONE)
		return;
	buffer = picture->buffer;
	if (buffer->overlay_handle != 0U)
		return;

	/* The import, timed. */
	started = kwl_cycles();
	result = kl_backend_gpu_overlay_import(server->compose->device, server->compose->output.swapchain, buffer->scanout_fd, buffer->scanout_desc, buffer->scanout_size, &buffer->overlay_handle);
	spent = kwl_cycles() - started;
	if (spent > server->perf.overlay_import_max_cycles)
		server->perf.overlay_import_max_cycles = spent;

	/* A buffer the display cannot take composes the video, as a refusal does. */
	if (result != VK_SUCCESS || buffer->overlay_handle == 0U) {
		facts->import_failed = 1U;
		return;
	}

	/* Succeeded: the plane has the picture. */
	facts->imported = 1U;
}

/* Lets the state machine take its transitions for one pass, doing what each asks. */
static void
overlay_machine_run(
	struct kwl_server *server,
	const struct kwl_overlay_facts *facts)
{
	struct kwl_overlay_change change;
	unsigned step;

	/* At most four transitions a pass. */
	for (step = 0U; step < 4U; step++) {
		kwl_overlay_machine_step(&server->overlay_machine, facts, &change);
		if (!change.changed)
			break;
		overlay_apply(server, &change, VK_SUCCESS);
	}
}

/*
 * Does what a transition asks: the one place that opens and closes the
 * desktop's hole (server->overlay_active).
 */
static void
overlay_apply(
	struct kwl_server *server,
	const struct kwl_overlay_change *change,
	VkResult result)
{
	int hole;

	/* A wait at its limit asks the output's capability again. */
	if (change->query_caps)
		server->overlay_caps_ask = 1U;

	/* The log's account of the watched video. */
	if (change->surface != 0U && change->surface == server->overlay_subject.serial)
		server->overlay_watched = server->overlay_subject;

	/* The first shown state is still to be given. */
	if (change->to == KWL_OVERLAY_ENTERING)
		server->overlay_enter_number = 0U;

	/* The hole opens with ENTERING and closes when the machine leaves PLANE's states. */
	hole = kwl_overlay_machine_hole(&server->overlay_machine);
	if (hole) {
		server->overlay_active = 1U;
	} else if (server->overlay_active) {
		overlay_hole_close(server);
	}

	/* One line for it, and its place in the sum. */
	overlay_log(server, change, result);
	overlay_sum_change(server, change);
}

/*
 * Shows the video while the desktop has a hole for it: commits a new picture
 * alone when nothing else changed, or gives the plane's state to the next
 * frame drawn.  Returns 1 when the pass needs no frame of its own.
 */
static int
overlay_hole_present(
	struct kwl_server *server,
	struct kwl_object *top,
	const struct overlay_picture *picture,
	unsigned had_other_dirty)
{
	struct kwl_compose *compose;
	struct kwl_object *cand;
	struct kwl_object *buf;
	struct kl_backend_gpu_overlay_state present;
	VkResult res;
	int same_geom;
	int video_only;
	int unpresented;
	int keep_partial;
	int held_back;
	int covers;
	int room;
	uint64_t wait;
	uint64_t started;
	uint64_t spent;

	/* The plane's surface and its newest picture, which the import gave a handle. */
	compose = server->compose;
	cand = picture->surface;
	buf = picture->buffer;
	if (buf->overlay_handle == 0U)
		return 0;

	/* A new buffer waits while the list of buffers still read is full. */
	held_back = 0;
	room = overlay_can_hold(server, buf);
	if (!room)
		held_back = 1;

	/* Whether the plane's place is the one shown. */
	same_geom = 0;
	if (server->overlay_primary_skip_done &&
	    server->overlay_surface == cand &&
	    picture->below == server->overlay_below &&
	    picture->dst_x == server->overlay_dst_x &&
	    picture->dst_y == server->overlay_dst_y &&
	    picture->dst_w == server->overlay_dst_w &&
	    picture->dst_h == server->overlay_dst_h &&
	    picture->src_x == server->overlay_src_x &&
	    picture->src_y == server->overlay_src_y &&
	    picture->src_w == server->overlay_src_w &&
	    picture->src_h == server->overlay_src_h)
		same_geom = 1;

	/* Whether the video covers a fullscreen window that waits for its callbacks. */
	covers = 0;
	if (!picture->below && cand != top && top->fullscreen &&
	    picture->dst_x == 0 && picture->dst_y == 0 &&
	    picture->dst_w == compose->mode_width && picture->dst_h == compose->mode_height &&
	    top->committed_callbacks != NULL)
		covers = 1;

	/* Nothing changed for the overlay or desktop. */
	if (!server->dirty && !server->damaged && same_geom &&
	    buf->overlay_handle == server->overlay_last_handle &&
	    cand->committed_callbacks == NULL &&
	    !covers)
		return 0;

	/*
	 * Only the video's frame changed: nothing else asked for a frame, now
	 * as well as before the commits were taken (a step after them, such as
	 * the cursor plane's, may have asked for one, which clearing the
	 * request lost), and the overlay's place is the one shown.
	 */
	video_only = same_geom &&
		     !had_other_dirty &&
		     !server->dirty &&
		     !server->damaged;

	/*
	 * A video frame that comes while a frame carrying an overlay state is
	 * not presented yet waits, rather than drawing a frame of its own: a
	 * commit now would reach the output before that state, which would then
	 * show its older picture over it.  The retry asks again.  Once the
	 * present is made, the output's library gives the newer picture to the
	 * state or orders the commit after it.
	 */
	unpresented = overlay_state_unpresented(compose);
	if (video_only && unpresented) {
		server->perf.overlay_held++;
		overlay_retry_not_ready(server);
		return 1;
	}

	/* A new picture alone lets the windows the last frame told answer first: it goes with their frame. */
	if (video_only && buf->overlay_handle != server->overlay_last_handle) {
		wait = overlay_windows_wait(server);
		if (wait != 0U) {
			server->perf.overlay_held++;
			overlay_retry_arm(server, wait);
			return 1;
		}
	}

	/* The new buffer is not taken while the list is full: the video alone is tried later, a frame shows the held one. */
	if (held_back) {
		if (video_only) {
			overlay_retry_not_ready(server);
			return 1;
		}
		buf = server->overlay_held_buffer;
	}

	/* The plane's state. */
	memset(&present, 0, sizeof(present));
	present.handle = buf->overlay_handle;
	present.shown = 1U;
	present.src_x = picture->src_x;
	present.src_y = picture->src_y;
	present.src_width = picture->src_w;
	present.src_height = picture->src_h;
	present.dst_x = (uint32_t)picture->dst_x;
	present.dst_y = (uint32_t)picture->dst_y;
	present.dst_width = picture->dst_w;
	present.dst_height = picture->dst_h;
	present.acquire_fence_fd = -1;
	present.below_primary = picture->below;

	/* The fast path commits the overlay alone and draws nothing. */
	if (video_only) {
		if (buf->overlay_handle != server->overlay_last_handle) {
			/* The commit, counted and timed. */
			started = kwl_cycles();
			res = kl_backend_gpu_overlay_commit(compose->output.swapchain, &present);
			spent = kwl_cycles() - started;
			server->perf.overlay_offers++;
			server->perf.overlay_commits++;
			server->perf.overlay_commit_cycles += spent;
			if (spent > server->perf.overlay_commit_max_cycles)
				server->perf.overlay_commit_max_cycles = spent;

			/*
			 * A frame still being written, or an output still busy with an
			 * earlier state, has the newest picture committed on a later pass.
			 */
			if (res == VK_NOT_READY) {
				server->perf.overlay_not_ready++;
				server->perf.overlay_not_ready_cycles += spent;
				overlay_retry_not_ready(server);
				return 1;
			}
			server->overlay_retry_count = 0U;

			/* VK_SUBOPTIMAL_KHR: the output had taken the overlay off, and this commit shows it again. */
			if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
				overlay_answer_refused(server, res);
				return 0;
			}
			server->overlay_last_handle = buf->overlay_handle;
			overlay_trace(server, "alone", cand, buf, 0U);
		}
		overlay_hold_buffer(server, buf);

		/* The callbacks of the video, and of the window it covers, at the next refresh. */
		overlay_callbacks_take(server, cand);
		if (covers)
			overlay_callbacks_take(server, top);
		return 1;
	}

	/*
	 * The state goes with the next frame drawn, whose hole it matches
	 * (overlay_schedule); a refusal of it comes back with that frame's
	 * completion (kwl_overlay_frame_done).
	 */
	overlay_schedule(server, &present, buf, cand->overlay_serial);
	server->perf.overlay_offers++;

	/* A frame of the same place keeps its partial damage. */
	keep_partial = 0;
	if (same_geom && server->damaged && !server->dirty)
		keep_partial = 1;
	overlay_hold_buffer(server, buf);

	/* What the plane shows now, which the drawing and the next pass read. */
	server->overlay_below = picture->below;
	server->overlay_primary_skip_done = 1U;
	server->overlay_surface = cand;
	server->overlay_parent = NULL;
	if (cand != top)
		server->overlay_parent = cand->sub_parent;
	server->overlay_log_x = picture->logical.x;
	server->overlay_log_y = picture->logical.y;
	server->overlay_log_w = picture->logical.width;
	server->overlay_log_h = picture->logical.height;
	server->overlay_dst_x = picture->dst_x;
	server->overlay_dst_y = picture->dst_y;
	server->overlay_dst_w = picture->dst_w;
	server->overlay_dst_h = picture->dst_h;
	server->overlay_src_x = picture->src_x;
	server->overlay_src_y = picture->src_y;
	server->overlay_src_w = picture->src_w;
	server->overlay_src_h = picture->src_h;
	server->overlay_last_handle = buf->overlay_handle;
	if (!keep_partial)
		server->dirty = 1;

	/* Succeeded: a frame is drawn. */
	return 0;
}

/* Moves a surface's committed callbacks to those answered at the next refresh. */
static void
overlay_callbacks_take(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	struct kwl_object **tail;

	/* None to take. */
	if (surface->committed_callbacks == NULL)
		return;

	/* After those already waiting. */
	tail = &server->overlay_pending_callbacks;
	while (*tail != NULL)
		tail = &(*tail)->callback_next;
	*tail = surface->committed_callbacks;
	surface->committed_callbacks = NULL;
	overlay_schedule_vblank(server);
}

/*
 * Prints one line for a transition or a new reason, at most
 * OVERLAY_LOG_LINES a second; those left out are counted on the next line.
 */
static void
overlay_log(
	struct kwl_server *server,
	const struct kwl_overlay_change *change,
	VkResult result)
{
	const struct kwl_overlay_subject *subject;
	char state[48];
	char extra[96];
	size_t used;
	uint64_t now;

	/* A change that is about no video says nothing. */
	if (change->surface == 0U)
		return;
	subject = NULL;
	if (change->surface == server->overlay_watched.serial)
		subject = &server->overlay_watched;
	else if (change->surface == server->overlay_subject.serial)
		subject = &server->overlay_subject;
	if (subject == NULL)
		return;

	/* At most so many lines a second. */
	now = kwl_milliseconds();
	if (now - server->overlay_log_second_ms >= 1000U) {
		server->overlay_log_second_ms = now;
		server->overlay_log_lines = 0U;
	}
	if (server->overlay_log_lines >= OVERLAY_LOG_LINES) {
		server->overlay_log_skipped++;
		return;
	}
	server->overlay_log_lines++;

	/* The state, or "composed" for a video that never left it. */
	if (change->from == change->to)
		snprintf(state, sizeof(state), "composed");
	else
		snprintf(state, sizeof(state), "%s->%s", kwl_overlay_state_name(change->from), kwl_overlay_state_name(change->to));

	/* The answer's value, the wait and the lines left out. */
	extra[0] = '\0';
	used = 0U;
	if (result != VK_SUCCESS)
		used += (size_t)snprintf(extra + used, sizeof(extra) - used, " result=%d", (int)result);
	if (change->retry_ms != 0U)
		used += (size_t)snprintf(extra + used, sizeof(extra) - used, " retry_ms=%u", change->retry_ms);
	if (server->overlay_log_skipped != 0U) {
		(void)snprintf(extra + used, sizeof(extra) - used, " skipped=%u", server->overlay_log_skipped);
		server->overlay_log_skipped = 0U;
	}

	/* The line. */
	printf("KWL OVERLAY t=%llu surface=%u state=%s why=%s src=%ux%u+%d+%d dst=%ux%u%+d%+d below=%u%s\n",
	       (unsigned long long)now, subject->id, state, kwl_overlay_why_name(change->why),
	       subject->src.width, subject->src.height, subject->src.x, subject->src.y,
	       subject->dst.width, subject->dst.height, subject->dst.x, subject->dst.y,
	       subject->below, extra);
}

/* Adds the time since the last account to the state it was in, and takes the machine's state now. */
static void
overlay_sum_account(
	struct kwl_server *server,
	uint64_t now)
{
	/* The first account starts the first sum. */
	if (!overlay_sum.started) {
		overlay_sum.started = 1U;
		overlay_sum.start_ms = now;
		overlay_sum.since_ms = now;
	}

	/* The time on the plane. */
	if (overlay_sum.state == KWL_OVERLAY_PLANE)
		overlay_sum.plane_ms += now - overlay_sum.since_ms;

	overlay_sum.since_ms = now;
	overlay_sum.state = server->overlay_machine.state;
}

/* Counts one transition, or one new reason, of a video for the sum line. */
static void
overlay_sum_change(
	struct kwl_server *server,
	const struct kwl_overlay_change *change)
{
	uint64_t now;

	/* The time until now belongs to the state left. */
	now = kwl_milliseconds();
	overlay_sum_account(server, now);

	/* Why the state is as it is now, for the sum line. */
	overlay_sum.last_why = change->why;

	/* A change that is about no video counts nothing. */
	if (change->surface == 0U)
		return;
	overlay_sum.seen = 1U;

	/* The ways into ENTERING, the refusals and the reasons. */
	if (change->to == KWL_OVERLAY_ENTERING && change->from != KWL_OVERLAY_ENTERING)
		overlay_sum.entering++;
	if (change->why == KWL_OVERLAY_WHY_REFUSED)
		overlay_sum.refused++;
	if (change->why != KWL_OVERLAY_WHY_NONE && (unsigned)change->why <= (unsigned)KWL_OVERLAY_WHY_REFUSED)
		overlay_sum.why[change->why]++;
}

/*
 * Says once every OVERLAY_SUM_MS what the time since the last line held
 * (KWL OVERLAY sum): how long it was (longer while no pass ran), the state
 * and the reason it has now, the share of it on the plane, the ways into
 * ENTERING, the refusals and each reason's count.  The line is one printf,
 * so that no other thread's line comes into it.  A time with neither a video
 * nor the plane says nothing.
 */
static void
overlay_sum_report(
	struct kwl_server *server)
{
	uint64_t now;
	uint64_t elapsed;
	char reasons[1024];
	size_t length;
	int written;
	unsigned why;

	/* Not yet ten seconds. */
	now = kwl_milliseconds();
	overlay_sum_account(server, now);
	elapsed = now - overlay_sum.start_ms;
	if (elapsed < OVERLAY_SUM_MS)
		return;

	/* One line, the reasons that came with their counts. */
	if (overlay_sum.seen || overlay_sum.plane_ms != 0U) {
		/* The counts of the reasons that came, one after another. */
		reasons[0] = '\0';
		length = 0U;
		for (why = 1U; why <= (unsigned)KWL_OVERLAY_WHY_REFUSED; why++) {
			if (overlay_sum.why[why] == 0U)
				continue;
			written = snprintf(reasons + length, sizeof(reasons) - length, " why.%s=%u",
			    kwl_overlay_why_name((enum kwl_overlay_why)why), overlay_sum.why[why]);
			if (written < 0 || (size_t)written >= sizeof(reasons) - length)
				break;
			length += (size_t)written;
		}

		printf("KWL OVERLAY sum t=%llu ms=%llu state=%s why=%s plane_pct=%u entering=%u refused=%u%s\n",
		       (unsigned long long)now, (unsigned long long)elapsed,
		       kwl_overlay_state_name(server->overlay_machine.state),
		       kwl_overlay_why_name(overlay_sum.last_why),
		       (unsigned)(overlay_sum.plane_ms * 100U / elapsed),
		       overlay_sum.entering, overlay_sum.refused, reasons);
	}

	/* The next sum starts now, in the same state. */
	overlay_sum.start_ms = now;
	overlay_sum.plane_ms = 0U;
	overlay_sum.seen = 0U;
	overlay_sum.entering = 0U;
	overlay_sum.refused = 0U;
	memset(overlay_sum.why, 0, sizeof(overlay_sum.why));
}

void
kwl_overlay_init_buffer(
	struct kwl_object *object)
{
	if (object == NULL)
		return;
	object->scanout_fd = -1;
	object->has_scanout_desc = 0U;
	object->scanout_size = 0U;
	object->overlay_handle = 0U;
}

/*
 * Takes a destroyed buffer off the plane: the video is composed, and the
 * next picture of its surface may take the plane again.
 */
void
kwl_overlay_buffer_gone(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	struct kwl_overlay_change change;
	uint64_t now;
	unsigned index;

	if (server == NULL || buffer == NULL)
		return;

	/* The buffer the plane shows goes: the hole closes. */
	if (server->overlay_held_buffer == buffer) {
		server->overlay_held_buffer = NULL;
		now = kwl_milliseconds();
		kwl_overlay_machine_forget(&server->overlay_machine, server->overlay_machine.surface, now, &change);
		if (change.changed)
			overlay_apply(server, &change, VK_SUCCESS);
	}

	/* One waiting to be given back is forgotten. */
	for (index = 0U; index < server->overlay_waiting_count; index++) {
		if (server->overlay_waiting_buffers[index] == buffer)
			server->overlay_waiting_buffers[index] = NULL;
	}
}

void
kwl_overlay_buffer_release(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	if (buffer == NULL)
		return;

	if (buffer->overlay_handle != 0U &&
	    server != NULL &&
	    server->compose != NULL &&
	    server->compose->output.swapchain != VK_NULL_HANDLE) {
		kl_backend_gpu_overlay_destroy(server->compose->output.swapchain, buffer->overlay_handle);
		buffer->overlay_handle = 0U;
	}

	if (buffer->has_scanout_desc && buffer->scanout_fd >= 0) {
		close(buffer->scanout_fd);
		buffer->scanout_fd = -1;
	}
	buffer->has_scanout_desc = 0U;
	buffer->scanout_size = 0U;
}

/* Lets go of a surface that is going away: the machine, the choice and the log drop it before its memory goes. */
static void
overlay_forget(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	struct kwl_overlay_change change;
	uint32_t serial;
	uint64_t now;

	/* A surface never looked at. */
	serial = surface->overlay_serial;
	if (serial == 0U)
		return;

	/* The machine, then everything that names it. */
	now = kwl_milliseconds();
	kwl_overlay_machine_forget(&server->overlay_machine, serial, now, &change);
	if (change.changed)
		overlay_apply(server, &change, VK_SUCCESS);
	if (server->overlay_choice.surface == serial)
		server->overlay_choice.surface = 0U;
	if (server->overlay_choice.rival == serial)
		server->overlay_choice.rival = 0U;
	if (server->overlay_shown_surface == serial)
		server->overlay_shown_surface = 0U;
	if (server->overlay_seen_surface == serial)
		server->overlay_seen_surface = 0U;
	if (server->overlay_subject.serial == serial)
		server->overlay_subject.serial = 0U;
	if (server->overlay_watched.serial == serial)
		server->overlay_watched.serial = 0U;
}

/*
 * Lets go of a destroyed surface that the plane or its choice knew.
 */
void
kwl_overlay_surface_gone(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	if (server == NULL || surface == NULL)
		return;

	/* The machine lets go of it. */
	overlay_forget(server, surface);
}

static void
overlay_destroy_handles_in_list(
	VkSwapchainKHR swapchain,
	struct kwl_object *list,
	int retiring)
{
	struct kwl_object *cur;

	cur = list;
	while (cur != NULL) {
		if (cur->overlay_handle != 0U) {
			if (swapchain != VK_NULL_HANDLE)
				kl_backend_gpu_overlay_destroy(swapchain, cur->overlay_handle);
			cur->overlay_handle = 0U;
		}
		cur = retiring ? cur->retire_next : cur->next;
	}
}

/* Releases overlay surface state and unlinks client frame callbacks on disconnect. */
void
kwl_overlay_client_gone(
	struct kwl_server *server,
	struct kwl_client *client)
{
	struct kwl_object **link;
	struct kwl_object *callback;
	struct kwl_object *object;
	struct kwl_frame_slot *slot;
	unsigned index;

	if (server == NULL || client == NULL)
		return;

	/* The machine lets go of the client's surfaces. */
	for (object = client->objects; object != NULL; object = object->next) {
		if (object->kind == KWL_SURFACE)
			overlay_forget(server, object);
	}

	/*
	 * Its buffers' holds that the overlay states waiting for or carried by
	 * a frame have are put now, as a gone client's buffers are freed
	 * without waiting for the holds; the frame still schedules its state,
	 * whose handle lives until the frames in flight are done (the gone
	 * client's imports retire only then).
	 */
	if (server->compose != NULL) {
		if (server->compose->overlay_pending_valid &&
		    server->compose->overlay_pending_buffer != NULL &&
		    server->compose->overlay_pending_buffer->client == client)
			overlay_pending_drop(server);
		for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
			slot = &server->compose->slots[index];
			if (!slot->overlay_valid || slot->overlay_buffer == NULL || slot->overlay_buffer->client != client)
				continue;
			kwl_buffer_put(slot->overlay_buffer);
			slot->overlay_buffer = NULL;
		}
	}
	link = &server->overlay_pending_callbacks;
	while (*link != NULL) {
		callback = *link;
		if (callback->client != client) {
			link = &callback->callback_next;
			continue;
		}
		*link = callback->callback_next;
		callback->callback_next = NULL;
		kwl_object_destroy(callback);
	}
}

/*
 * Makes the plane unavailable as the output closes, lets go of the handles
 * made for it, and starts the next output's numbers and generation.
 */
void
kwl_overlay_output_closed(
	struct kwl_server *server)
{
	struct kwl_overlay_facts facts;
	struct kwl_client *client;
	VkSwapchainKHR swapchain;

	if (server == NULL)
		return;

	swapchain = VK_NULL_HANDLE;
	if (server->compose != NULL)
		swapchain = server->compose->output.swapchain;

	/* The machine hears there is no output. */
	memset(&facts, 0, sizeof(facts));
	facts.now_ms = kwl_milliseconds();
	facts.unavailable = KWL_OVERLAY_WHY_OUTPUT_CLOSED;
	overlay_machine_run(server, &facts);
	overlay_release_held(server);
	overlay_pending_drop(server);
	server->overlay_lost_handle = 0U;
	server->overlay_caps_valid = 0U;
	server->overlay_caps_ask = 0U;
	server->overlay_supported = 0U;

	/* The next output's jobs are numbered afresh, so no answer of these is awaited. */
	server->overlay_carried_number = 0U;
	server->overlay_answered_number = 0U;
	server->overlay_ask_number = 0U;
	server->overlay_retry_count = 0U;
	server->overlay_enter_number = 0U;
	server->overlay_shown_surface = 0U;

	/* The closed output shows nothing. */
	server->overlay_lit = 0U;
	server->overlay_hidden_number = 0U;
	server->overlay_quiescing = 0U;

	/* A video is tried afresh on the next output. */
	server->overlay_output_generation++;

	/* Until the next output's capabilities are known, the clients know no overlay. */
	overlay_caps_publish(server, 0U);

	for (client = server->clients; client != NULL; client = client->next)
		overlay_destroy_handles_in_list(swapchain, client->objects, 0);
	overlay_destroy_handles_in_list(swapchain, server->retiring, 1);
}

/*
 * Takes the video off the plane before the output is given to another use (a
 * window shown straight, a sleep): the video is composed and the hiding goes
 * with the next frame.  Returns 1 once the plane shows nothing, or after
 * OVERLAY_QUIESCE_MS when it was not seen to (the plane counts as off from
 * then on); 0 to ask again on a later pass, which is woken meanwhile.
 */
int
kwl_overlay_quiesce(
	struct kwl_server *server,
	enum kwl_overlay_why why,
	uint64_t now_ms)
{
	struct kwl_overlay_facts facts;
	int hole;

	/* A wait not asked about for its whole time was left by its caller: a new one begins. */
	if (server->overlay_quiescing && now_ms - server->overlay_quiesce_seen_ms >= OVERLAY_QUIESCE_MS)
		server->overlay_quiescing = 0U;
	server->overlay_quiesce_seen_ms = now_ms;

	/* The first call of a wait composes the video and hides the plane. */
	if (!server->overlay_quiescing) {
		hole = kwl_overlay_machine_hole(&server->overlay_machine);
		if (!hole && !server->overlay_lit)
			return 1;
		server->overlay_quiescing = 1U;
		server->overlay_quiesce_ms = now_ms;
		server->overlay_quiesce_why = why;
		memset(&facts, 0, sizeof(facts));
		facts.now_ms = now_ms;
		facts.unavailable = why;
		overlay_machine_run(server, &facts);

		/* A plane still lit with no hiding on its way gets one. */
		if (server->overlay_lit && server->overlay_hidden_number == 0U)
			overlay_hide_schedule(server);
		server->dirty = 1;
	}

	/* Nothing is on the plane any more. */
	if (!server->overlay_lit) {
		server->overlay_quiescing = 0U;
		return 1;
	}

	/* Given up on: the output's next use goes on, and no later one waits for the same hiding. */
	if (now_ms - server->overlay_quiesce_ms >= OVERLAY_QUIESCE_MS) {
		server->overlay_quiescing = 0U;
		server->overlay_lit = 0U;
		server->overlay_hidden_number = 0U;
		printf("KWL OVERLAY t=%llu why=%s timeout=1\n",
		       (unsigned long long)now_ms, kwl_overlay_why_name(server->overlay_quiesce_why));
		return 1;
	}

	/* Asked again soon. */
	overlay_retry_arm(server, OVERLAY_QUIESCE_POLL_MS);
	return 0;
}

/*
 * Keeps an overlay state for the next frame drawn, replacing an older one
 * that no frame took, with a hold on its video buffer (none for a hidden
 * plane).
 *
 * Scheduling it at once tied it to whichever primary present came next,
 * which while a frame was in flight was the frame before: the hole and the
 * video moved a frame apart, and a video meant below the UI covered it for
 * a frame.  The frame drawn after this pass carries it instead
 * (kwl_overlay_frame_take), and the render thread schedules it right
 * before that frame's present.
 */
static void
overlay_schedule(
	struct kwl_server *server,
	const struct kl_backend_gpu_overlay_state *present,
	struct kwl_object *buffer,
	uint32_t surface)
{
	struct kwl_compose *compose;

	/* Replaces the state no frame took, letting its buffer go. */
	compose = server->compose;
	overlay_pending_drop(server);

	/* The state and the hold that keeps its handle alive until the frame completes. */
	kwl_buffer_get(buffer);
	compose->overlay_pending = *present;
	compose->overlay_pending_buffer = buffer;
	compose->overlay_pending_surface = surface;
	compose->overlay_pending_valid = 1U;
}

/* Lets go of the overlay state no frame took, and of its buffer's hold. */
static void
overlay_pending_drop(
	struct kwl_server *server)
{
	struct kwl_compose *compose;

	/* Nothing waits without an output. */
	compose = server->compose;
	if (compose == NULL || !compose->overlay_pending_valid)
		return;

	compose->overlay_pending_valid = 0U;
	kwl_buffer_put(compose->overlay_pending_buffer);
	compose->overlay_pending_buffer = NULL;
}

/*
 * Gives a frame being given the overlay state waiting for it, with its
 * buffer's hold; a frame without one carries none.
 */
void
kwl_overlay_frame_take(
	struct kwl_server *server,
	struct kwl_frame_slot *slot)
{
	struct kwl_compose *compose;
	uint64_t number;
	uint32_t surface;

	/* No state waits. */
	compose = server->compose;
	slot->overlay_valid = 0U;
	slot->overlay_buffer = NULL;
	slot->overlay_surface = 0U;
	slot->overlay_presented = 0U;
	overlay_trace(server, "frame", NULL, compose->overlay_pending_valid ? compose->overlay_pending_buffer : NULL, compose->ready.number);
	if (!compose->overlay_pending_valid)
		return;

	/* The state and the hold move to the frame. */
	slot->overlay = compose->overlay_pending;
	slot->overlay_buffer = compose->overlay_pending_buffer;
	slot->overlay_surface = compose->overlay_pending_surface;
	slot->overlay_valid = 1U;
	compose->overlay_pending_valid = 0U;
	compose->overlay_pending_buffer = NULL;

	/* The job about to be given is the last that carries a state. */
	number = compose->ready.number;
	server->overlay_carried_number = number;

	/* A hiding ends the shown video's run of states; the plane is off once it is answered. */
	surface = slot->overlay_surface;
	if (!slot->overlay.shown) {
		server->overlay_shown_surface = 0U;
		server->overlay_hidden_number = number;
		return;
	}

	/* The plane shows a picture once this job is on screen; an earlier wait to hide it is over. */
	server->overlay_lit = 1U;
	server->overlay_hidden_number = 0U;
	server->overlay_quiescing = 0U;

	/* The video the states are of, and the job its entering waits for. */
	server->overlay_shown_surface = surface;
	if (server->overlay_enter_number == 0U &&
	    server->overlay_machine.state == KWL_OVERLAY_ENTERING &&
	    server->overlay_machine.surface == surface)
		server->overlay_enter_number = number;
}

/*
 * Ends a completed frame's overlay state: its buffer's hold goes, and a
 * state the output refused (or a refusal of the one before) makes the
 * machine wait it out.
 */
void
kwl_overlay_frame_done(
	struct kwl_server *server,
	struct kwl_frame_slot *slot,
	int result)
{
	/* A frame that carried no state. */
	if (!slot->overlay_valid)
		return;

	/* The hold that kept the handle alive through the schedule. */
	slot->overlay_valid = 0U;
	kwl_buffer_put(slot->overlay_buffer);
	slot->overlay_buffer = NULL;

	/* Taken, not decided yet, or shown again after the output took the plane off (no refusal). */
	if (result == VK_SUCCESS || result == VK_NOT_READY || result == VK_SUBOPTIMAL_KHR)
		return;

	/* A refusal of the watched video's state; any other only draws the dropped frame again. */
	if (slot->overlay_surface != 0U && slot->overlay_surface == server->overlay_machine.surface) {
		overlay_answer_refused(server, (VkResult)result);
		return;
	}
	server->dirty = 1;
}

/*
 * Composes again what the overlay showed, after the output took it off by
 * itself (the device's overlay-lost event): the primary's hole would show
 * nothing until a state shows the overlay again, which a paused video
 * never asks for.
 *
 * The overlay's state goes (a hiding is scheduled with the next frame) and
 * the whole output is drawn, with the video composed; no refusal is counted,
 * so the video goes to the overlay again once stable, while the buffer that
 * was shown stays composed (overlay_lost_handle).
 */
void
kwl_overlay_lost(
	struct kwl_server *server)
{
	struct kwl_overlay_change change;
	uint64_t now;

	/* Nothing was shown on the overlay: nothing to compose again. */
	if (!server->overlay_active)
		return;

	/* The shown buffer is composed from now on, and the output drawn whole. */
	server->overlay_lost_handle = server->overlay_last_handle;
	now = kwl_milliseconds();
	kwl_overlay_machine_answer(&server->overlay_machine, now, KWL_OVERLAY_ANSWER_LOST, &change);
	if (change.changed)
		overlay_apply(server, &change, VK_SUCCESS);
	server->dirty = 1;
	kwl_thread_wake(server->wake[1]);
}

/*
 * Reports whether an overlay state waits for a frame, or goes with a frame
 * in flight whose present the render thread has not made yet (its schedule
 * may still be to come).
 */
static int
overlay_state_unpresented(
	struct kwl_compose *compose)
{
	struct kwl_frame_slot *slot;
	uint32_t presented;
	unsigned index;

	/* A state no frame took yet. */
	if (compose->overlay_pending_valid)
		return 1;

	/* A frame in flight that carries one and is not presented. */
	for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
		slot = &compose->slots[index];
		if (!slot->flying || !slot->overlay_valid)
			continue;
		presented = portable_atomic_load(&slot->overlay_presented, PORTABLE_ACQUIRE);
		if (presented == 0U)
			return 1;
	}

	/* Succeeded: every state is the output's library's. */
	return 0;
}

/*
 * Tells a newly bound kl_gpu_buffer_v1 what the overlay can show, as the
 * clients bound before it were last told (nothing, until the output's
 * capabilities are known).
 */
void
kwl_overlay_caps_bind(
	struct kwl_server *server,
	struct kwl_object *factory)
{
	struct kl_backend_gpu_overlay_caps told;

	/* What the others were told, or nothing yet. */
	memset(&told, 0, sizeof(told));
	if (server->overlay_told_valid)
		told = server->overlay_told;

	/* The new factory alone. */
	overlay_caps_tell(factory->client, factory, &told);
}

/*
 * Tells whether a display (another screen, or a network display) shows a
 * copy of the desktop's picture.  What a plane shows over or under the
 * desktop, a video or the cursor (cursor-plane.c), is not part of the copy,
 * and neither is the cursor the bridge lays (bridge.c).
 */
int
kwl_overlay_mirrored(
	const struct kwl_server *server)
{
	const struct kwl_compose *compose;
	const struct kwl_head *head;
	unsigned index;

	/* Only the mirror copies the desktop. */
	compose = server->compose;
	if (compose == NULL || compose->display_mode != KWL_DISPLAYS_MIRROR)
		return 0;

	/* A display that shows it now. */
	for (index = 0U; index < KWL_HEADS; index++) {
		head = &compose->heads[index];
		if (head->open && !head->lost)
			return 1;
	}

	/* Succeeded: no display copies the desktop. */
	return 0;
}

/*
 * Works out what the output's overlay can show for the clients: nothing
 * unless the output is usable for it now (available) and has an NV12
 * overlay.
 */
static void
overlay_caps_now(
	const struct kwl_server *server,
	unsigned available,
	struct kl_backend_gpu_overlay_caps *caps)
{
	/* Nothing, unless the checks below find an NV12 overlay. */
	memset(caps, 0, sizeof(*caps));
	if (!available || !server->overlay_caps_valid || !server->overlay_supported)
		return;
	if ((server->overlay_formats & KL_BACKEND_GPU_OVERLAY_FORMAT_NV12) == 0U)
		return;

	/* The output's overlay as kl_backend_gpu_overlay_query reported it. */
	caps->formats = server->overlay_formats;
	if (server->overlay_below_ok)
		caps->flags |= KL_BACKEND_GPU_OVERLAY_BELOW;
	caps->max_src_width = server->overlay_max_src_w;
	caps->max_src_height = server->overlay_max_src_h;
	caps->max_dst_width = server->overlay_max_dst_w;
	caps->max_dst_height = server->overlay_max_dst_h;
}

/* Sends the overlay's capabilities to one factory; a client that cannot take the event is failed. */
static void
overlay_caps_tell(
	struct kwl_client *client,
	struct kwl_object *factory,
	const struct kl_backend_gpu_overlay_caps *told)
{
	int error;

	/* The backend encodes the event for the factory's version (none before revision four). */
	error = kl_backend_gpu_overlay_caps(kwl_gpu_host(), kwl_gpu_resource(factory), told);
	if (error != 0)
		kwl_client_fail(client);
}

/* Tells every kl_gpu_buffer_v1 of a client what the overlay can show for it. */
static void
overlay_caps_tell_client(
	struct kwl_server *server,
	struct kwl_client *client)
{
	struct kl_backend_gpu_overlay_caps told;
	struct kwl_object *object;

	/* What the output can show. */
	memset(&told, 0, sizeof(told));
	if (server->overlay_told_valid)
		told = server->overlay_told;

	/* Each factory the client bound. */
	for (object = client->objects; object != NULL; object = object->next) {
		if (object->kind == KWL_FACTORY)
			overlay_caps_tell(client, object, &told);
	}
}

/*
 * Tells the clients what the overlay can show when it changed (the
 * output's capabilities became known, the output became unusable for the
 * overlay or usable again, or it closed).
 */
static void
overlay_caps_publish(
	struct kwl_server *server,
	unsigned available)
{
	struct kl_backend_gpu_overlay_caps caps;
	struct kwl_client *client;
	int same;

	/* Nothing to tell when the clients already know it. */
	overlay_caps_now(server, available, &caps);
	same = memcmp(&caps, &server->overlay_told, sizeof(caps));
	if (server->overlay_told_valid && same == 0)
		return;

	/* The new capabilities, as the next bound factory is told too. */
	server->overlay_told = caps;
	server->overlay_told_valid = 1U;
	printf("KWL OVERLAY caps formats=%u below=%u\n", caps.formats, caps.flags & KL_BACKEND_GPU_OVERLAY_BELOW);

	/* Every client that is still connected. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (!client->fatal)
			overlay_caps_tell_client(server, client);
	}
}
