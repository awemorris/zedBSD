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
 */

#include "desktop.h"
#include "compose.h"
#include "extras.h"
#include "menu.h"

#include <stdio.h>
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

struct overlay_rect {
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
};

static void overlay_reap_waiting(struct kwl_server *server);
static void overlay_hold_buffer(struct kwl_server *server, struct kwl_object *buffer);
static void overlay_release_held(struct kwl_server *server);
static void overlay_disable(struct kwl_server *server, const char *reason);
static void overlay_vblank_fired(void *context, struct kwl_timer *timer);
static int overlay_global_blocked(struct kwl_server *server, struct kwl_object *top);
static int overlay_rects_overlap(const struct overlay_rect *a, const struct overlay_rect *b);
static int overlay_subsurface_rect(struct kwl_server *server, struct kwl_object *top, struct kwl_object *target, struct overlay_rect *rect);
static int overlay_sibling_occluded(struct kwl_server *server, struct kwl_object *top, struct kwl_object *cand, const struct overlay_rect *cand_rect);
static struct kwl_object *overlay_find_candidate(struct kwl_server *server, struct kwl_object *top, struct overlay_rect *rect_out);
static void overlay_destroy_handles_in_list(VkSwapchainKHR swapchain, struct kwl_object *list, int retiring);
static void overlay_schedule(struct kwl_server *server, const struct kl_backend_gpu_overlay_state *present, struct kwl_object *buffer);
static void overlay_pending_drop(struct kwl_server *server);
static int overlay_state_carried(const struct kwl_compose *compose);
static void overlay_caps_now(const struct kwl_server *server, unsigned available, struct kl_backend_gpu_overlay_caps *caps);
static int overlay_client_refused(const struct kwl_client *client);
static void overlay_caps_tell(struct kwl_client *client, struct kwl_object *factory, const struct kl_backend_gpu_overlay_caps *told);
static void overlay_caps_tell_client(struct kwl_server *server, struct kwl_client *client);
static void overlay_caps_publish(struct kwl_server *server, unsigned available);
static void overlay_refuse(struct kwl_server *server, struct kwl_object *surface, const char *reason);
static uint64_t overlay_vblank_ms(const struct kwl_server *server);
static void overlay_retry_arm(struct kwl_server *server, uint64_t delay_ms);
static void overlay_retry_not_ready(struct kwl_server *server);
static void overlay_answered_advance(struct kwl_server *server, uint64_t number);
static void overlay_answer_read(struct kwl_server *server, uint64_t number, unsigned judged);
static void overlay_refused_answer(struct kwl_server *server);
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
	}

	/* The buffer replaced is asked again until it comes back. */
	overlay_waiting_watch(server);
}

/* Releases the current and waiting overlay buffer holds. */
static void
overlay_release_held(
	struct kwl_server *server)
{
	unsigned index;

	if (server->overlay_held_buffer != NULL) {
		struct kwl_object *old;

		old = server->overlay_held_buffer;
		server->overlay_held_buffer = NULL;
		overlay_reap_waiting(server);
		if (server->overlay_waiting_count < KWL_OVERLAY_WAIT_MAX &&
		    server->compose != NULL &&
		    server->compose->output.swapchain != VK_NULL_HANDLE &&
		    old->overlay_handle != 0U &&
		    kl_backend_gpu_overlay_in_use(server->compose->output.swapchain, old->overlay_handle) != 0) {
			if (server->overlay_waiting_count == 0U)
				server->overlay_waiting_since_ms = kwl_milliseconds();
			server->overlay_waiting_buffers[server->overlay_waiting_count] = old;
			server->overlay_waiting_count++;
		} else {
			kwl_buffer_put(old);
		}
	}

	overlay_reap_waiting(server);
	if (server->compose == NULL || server->compose->output.swapchain == VK_NULL_HANDLE) {
		for (index = 0U; index < server->overlay_waiting_count; index++)
			kwl_buffer_put(server->overlay_waiting_buffers[index]);
		server->overlay_waiting_count = 0U;
	}

	/* What the plane still reads is asked again. */
	overlay_waiting_watch(server);
}

/* Hides the hardware overlay plane and asks for a primary redraw. */
static void
overlay_disable(
	struct kwl_server *server,
	const char *reason)
{
	struct kl_backend_gpu_overlay_state hide;

	if (!server->overlay_active && server->overlay_surface == NULL) {
		overlay_release_held(server);
		kwl_timer_disarm(&server->timers, &server->overlay_vblank_timer);
		kwl_callbacks_done(&server->overlay_pending_callbacks);
		return;
	}

	if (server->compose != NULL &&
	    server->compose->output_open &&
	    !server->compose->headless &&
	    server->compose->output.swapchain != VK_NULL_HANDLE) {
		memset(&hide, 0, sizeof(hide));
		hide.shown = 0U;
		hide.acquire_fence_fd = -1;
		overlay_schedule(server, &hide, NULL);
	}

	if (server->overlay_active && reason != NULL)
		printf("KWL OVERLAY active=0 reason=%s\n", reason);

	server->overlay_active = 0U;
	server->overlay_below = 0U;
	server->overlay_primary_skip_done = 0U;
	server->overlay_surface = NULL;
	server->overlay_parent = NULL;
	server->overlay_last_handle = 0U;

	/* The next overlay's first miss is asked again soon, not at the pace of the last row of misses. */
	server->overlay_retry_count = 0U;
	server->overlay_retry_since_ms = 0U;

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

	/* A refused state dropped its frame: the video is composed. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		if (judged) {
			overlay_answered_advance(server, number);
		} else if (number >= server->overlay_carried_number) {
			server->overlay_ask_number = number;
			overlay_retry_not_ready(server);
		}
		overlay_refused_answer(server);
		return;
	}

	/* Every state scheduled was taken. */
	if (result == VK_SUCCESS) {
		overlay_answered_advance(server, number);
		return;
	}
	if (result != VK_NOT_READY)
		return;

	/* A done job's states are taken; only a later frame's is still waiting. */
	if (judged) {
		overlay_answered_advance(server, number);
		return;
	}

	/* A later carrier's notice will answer for this one. */
	if (number < server->overlay_carried_number)
		return;

	/* The last carrier's state is not decided yet: ask again. */
	server->overlay_ask_number = number;
	overlay_retry_not_ready(server);
}

/*
 * Composes the video after the output refused a scheduled state, and draws
 * again the frame the refusal dropped.
 */
static void
overlay_refused_answer(
	struct kwl_server *server)
{
	/* The surface shown on the overlay is composed from now on. */
	if (server->overlay_surface != NULL)
		overlay_refuse(server, server->overlay_surface, "refused");

	/* The dropped frame is drawn again, with or without an overlay surface now. */
	server->dirty = 1;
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

/* Checks compositor UI overlays, popups, and active transitions that occlude overlay planes. */
static int
overlay_global_blocked(
	struct kwl_server *server,
	struct kwl_object *top)
{
	struct kwl_client *client;
	struct kwl_object *surface;

	if (server->scanout != NULL || server->scanout_entering != NULL)
		return 1;
	if (kwl_glass_overlay(server))
		return 1;
	if (kwl_menu_is_open() ||
	    kwl_network_is_open() ||
	    kwl_bluetooth_is_open() ||
	    kwl_power_menu_is_open() ||
	    kwl_bluetooth_ask_showing() ||
	    kwl_volume_is_open() ||
	    kwl_status_panel_is_open() ||
	    kwl_power_dialog_showing(server) ||
	    kwl_admin_ask_showing())
		return 1;
	if (kwl_ime_popup_showing(server))
		return 1;
	if (server->switcher.on || server->locked || server->anim != NULL || server->transition != NULL)
		return 1;
	if (kwl_shot_waiting() || kwl_screenshot_waiting())
		return 1;

	/* Any active client popup sits above toplevels and requires shader composition. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || surface->current == NULL)
				continue;
			if (surface->role != NULL && surface->role->top != NULL && surface->role->top->kind == KWL_POPUP)
				return 1;
			(void)top;
		}
	}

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
			fx += (float)cur->sub_x * scale_x;
			fy += (float)cur->sub_y * scale_y;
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

static struct kwl_object *
overlay_find_nv12_subsurface_pass(
	struct kwl_object *parent,
	unsigned want_above,
	unsigned depth)
{
	struct kwl_object *child;
	struct kwl_object *found;

	if (depth >= 16U)
		return NULL;

	for (child = parent->sub_children; child != NULL; child = child->sub_next) {
		if (child->dead)
			continue;
		if ((want_above != 0U) ? (child->sub_above == 0U) : (child->sub_above != 0U))
			continue;
		if (child->overlay_refused)
			continue;
		if (child->current != NULL &&
		    child->current->import != NULL &&
		    child->current->import->nv12 &&
		    child->current->has_scanout_desc &&
		    child->current->scanout_fd >= 0)
			return child;
		found = overlay_find_nv12_subsurface_pass(child, want_above, depth + 1U);
		if (found != NULL)
			return found;
	}
	return NULL;
}

static struct kwl_object *
overlay_find_nv12_subsurface(
	struct kwl_object *parent,
	unsigned depth)
{
	struct kwl_object *found;

	(void)depth;
	found = overlay_find_nv12_subsurface_pass(parent, 1U, 0U);
	if (found != NULL)
		return found;
	return overlay_find_nv12_subsurface_pass(parent, 0U, 0U);
}

static struct kwl_object *
overlay_find_candidate(
	struct kwl_server *server,
	struct kwl_object *top,
	struct overlay_rect *rect_out)
{
	struct kwl_object *cand;

	if (top == NULL || top->dead || !top->mapped || top->minimized)
		return NULL;

	cand = overlay_find_nv12_subsurface(top, 0U);
	if (cand == NULL &&
	    !top->overlay_refused &&
	    top->fullscreen &&
	    top->current != NULL &&
	    top->current->import != NULL &&
	    top->current->import->nv12 &&
	    top->current->has_scanout_desc &&
	    top->current->scanout_fd >= 0)
		cand = top;

	if (cand == NULL)
		return NULL;

	if (!overlay_subsurface_rect(server, top, cand, rect_out))
		return NULL;

	if (overlay_sibling_occluded(server, top, cand, rect_out))
		return NULL;

	return cand;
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

	/* The pass, timed (KWL PERF overlay). */
	start = kwl_cycles();
	handled = overlay_pass_run(server, top, had_other_dirty);
	spent = kwl_cycles() - start;
	server->perf.overlay_pass_cycles += spent;
	if (spent > server->perf.overlay_pass_max_cycles)
		server->perf.overlay_pass_max_cycles = spent;

	/* Reports whether the overlay took the frame. */
	return handled;
}

/*
 * Counts a picture of the overlay's surface that a newer one replaced
 * before the plane took it (KWL PERF overlay).
 */
void
kwl_overlay_replaced(
	struct kwl_server *server,
	const struct kwl_object *surface,
	const struct kwl_object *previous)
{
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
 * Routes an unoccluded video to the overlay plane (kwl_overlay_pass):
 * returns 1 when the pass needs no frame of its own.
 */
static int
overlay_pass_run(
	struct kwl_server *server,
	struct kwl_object *top,
	unsigned had_other_dirty)
{
	struct kwl_compose *compose;
	struct kwl_object *cand;
	struct kwl_object *buf;
	struct overlay_rect logical_rect;
	struct kl_backend_gpu_overlay_caps caps;
	struct kl_backend_gpu_overlay_state present;
	VkSwapchainKHR swapchain;
	VkResult res;
	unsigned phys_scale;
	int32_t dst_x;
	int32_t dst_y;
	uint32_t dst_w;
	uint32_t dst_h;
	uint32_t buf_w;
	uint32_t buf_h;
	uint32_t src_x;
	uint32_t src_y;
	uint32_t src_w;
	uint32_t src_h;
	float uv[4];
	int same_geom;
	int video_only;
	int carried;
	int fast_path;
	int keep_partial;
	unsigned below;
	int32_t bar_band;
	uint64_t ask;
	uint64_t started;
	uint64_t spent;

	overlay_reap_waiting(server);
	overlay_waiting_watch(server);

	/* A job whose answer was not known when it was shown is asked again. */
	ask = server->overlay_ask_number;
	if (ask != 0U) {
		server->overlay_ask_number = 0U;
		overlay_answer_read(server, ask, 0U);
	}

	compose = server->compose;
	if (compose == NULL ||
	    !compose->output_open ||
	    compose->headless ||
	    compose->output.swapchain == VK_NULL_HANDLE ||
	    !server->windowed ||
	    server->sleep_hold ||
	    compose->rotation != 0U) {
		overlay_caps_publish(server, 0U);
		overlay_disable(server, "output-unavailable");
		return 0;
	}

	swapchain = compose->output.swapchain;
	if (!server->overlay_caps_valid) {
		memset(&caps, 0, sizeof(caps));
		res = kl_backend_gpu_overlay_query(swapchain, &caps);

		/*
		 * A state not decided yet, or refused, is answered first: the
		 * capabilities are asked again on a later pass.
		 */
		if (res == VK_NOT_READY || res == VK_ERROR_OUT_OF_DATE_KHR) {
			if (res == VK_ERROR_OUT_OF_DATE_KHR)
				overlay_refused_answer(server);
			server->overlay_supported = 0U;
		} else if (res == VK_SUCCESS) {
			server->overlay_caps_valid = 1U;
			server->overlay_supported = (caps.formats != 0U) ? 1U : 0U;
			server->overlay_formats = caps.formats;
			server->overlay_max_src_w = caps.max_src_width;
			server->overlay_max_src_h = caps.max_src_height;
			server->overlay_max_dst_w = caps.max_dst_width;
			server->overlay_max_dst_h = caps.max_dst_height;
			server->overlay_below_ok = (caps.flags & KL_BACKEND_GPU_OVERLAY_BELOW) ? 1U : 0U;
		} else {
			server->overlay_caps_valid = 1U;
			server->overlay_supported = 0U;
		}
	}

	/* The clients learn what the output can show, when it changed. */
	overlay_caps_publish(server, 1U);

	if (!server->overlay_supported || (server->overlay_formats & KL_BACKEND_GPU_OVERLAY_FORMAT_NV12) == 0U)
		return 0;

	if (overlay_global_blocked(server, top)) {
		overlay_disable(server, "occluded");
		return 0;
	}

	cand = overlay_find_candidate(server, top, &logical_rect);
	if (cand == NULL) {
		overlay_disable(server, "no-candidate");
		return 0;
	}

	below = (cand != top && cand->sub_above == 0U) ? 1U : 0U;

	/* A video below its window needs an output that stacks the overlay below the primary. */
	if (below && !server->overlay_below_ok) {
		overlay_disable(server, "no-below");
		return 0;
	}

	/* The height of the system bar's band that an overlay may not go under: the glass look's, or the plain look's while it keeps one. */
	bar_band = kwl_plain_bar_top(server);
	if (server->glass)
		bar_band = KWL_GLASS_TOP;

	/* An overlay is a plane above the bar: a video that reaches into the band stays composed. */
	if (!below && bar_band > 0 && !server->bar_hidden && !top->fullscreen && logical_rect.y < bar_band) {
		overlay_disable(server, "top-bar");
		return 0;
	}

	phys_scale = (server->scale120 != 0U) ? server->scale120 : KWL_SCALE_ONE;
	dst_x = (int32_t)(((int64_t)logical_rect.x * (int64_t)phys_scale + (int64_t)(KWL_SCALE_ONE / 2U)) / (int64_t)KWL_SCALE_ONE);
	dst_y = (int32_t)(((int64_t)logical_rect.y * (int64_t)phys_scale + (int64_t)(KWL_SCALE_ONE / 2U)) / (int64_t)KWL_SCALE_ONE);
	dst_w = (uint32_t)(((uint64_t)logical_rect.width * (uint64_t)phys_scale + (uint64_t)(KWL_SCALE_ONE / 2U)) / (uint64_t)KWL_SCALE_ONE);
	dst_h = (uint32_t)(((uint64_t)logical_rect.height * (uint64_t)phys_scale + (uint64_t)(KWL_SCALE_ONE / 2U)) / (uint64_t)KWL_SCALE_ONE);

	if (dst_x < 0 || dst_y < 0 ||
	    dst_w < 2U || dst_h < 2U ||
	    (uint32_t)dst_x + dst_w > compose->mode_width ||
	    (uint32_t)dst_y + dst_h > compose->mode_height ||
	    dst_w > server->overlay_max_dst_w ||
	    dst_h > server->overlay_max_dst_h) {
		overlay_disable(server, "dst-bounds");
		return 0;
	}

	/*
	 * The buffer the output showed when it took the overlay off by itself
	 * is composed (kwl_overlay_lost): a paused video stays on screen
	 * without trying the overlay again; a new buffer goes to the overlay.
	 */
	buf = cand->current;
	if (server->overlay_lost_handle != 0U) {
		if (buf->overlay_handle == server->overlay_lost_handle)
			return 0;
		server->overlay_lost_handle = 0U;
	}
	buf_w = buf->import->width;
	buf_h = buf->import->height;
	kwl_viewport_source(cand, uv);
	src_x = ((uint32_t)(uv[0] * (float)buf_w + 0.5f)) & ~1U;
	src_y = ((uint32_t)(uv[1] * (float)buf_h + 0.5f)) & ~1U;
	src_w = ((uint32_t)((uv[2] - uv[0]) * (float)buf_w + 0.5f)) & ~1U;
	src_h = ((uint32_t)((uv[3] - uv[1]) * (float)buf_h + 0.5f)) & ~1U;
	if (src_w == 0U)
		src_w = buf_w;
	if (src_h == 0U)
		src_h = buf_h;

	if (src_w < 2U || src_h < 2U ||
	    src_x + src_w > buf_w ||
	    src_y + src_h > buf_h ||
	    src_w > server->overlay_max_src_w ||
	    src_h > server->overlay_max_src_h ||
	    dst_w * 3U < src_w || dst_w > src_w * 10U ||
	    dst_h * 3U < src_h || dst_h > src_h * 10U) {
		overlay_disable(server, "src-scale");
		return 0;
	}

	/* Nothing changed for the overlay or desktop. */
	same_geom = server->overlay_active &&
		    server->overlay_surface == cand &&
		    below == server->overlay_below &&
		    dst_x == server->overlay_dst_x &&
		    dst_y == server->overlay_dst_y &&
		    dst_w == server->overlay_dst_w &&
		    dst_h == server->overlay_dst_h &&
		    src_x == server->overlay_src_x &&
		    src_y == server->overlay_src_y &&
		    src_w == server->overlay_src_w &&
		    src_h == server->overlay_src_h;

	/*
	 * A buffer the display cannot import (its limit on imports, or a
	 * buffer it cannot scan) makes its surface composed from then on:
	 * trying every frame swapped the overlay and the composition frame by
	 * frame when only some of a video's buffers could be imported.
	 */
	if (buf->overlay_handle == 0U) {
		started = kwl_cycles();
		res = kl_backend_gpu_overlay_import(compose->device, swapchain, buf->scanout_fd, buf->scanout_desc, buf->scanout_size, &buf->overlay_handle);
		spent = kwl_cycles() - started;
		if (spent > server->perf.overlay_import_max_cycles)
			server->perf.overlay_import_max_cycles = spent;
		if (res != VK_SUCCESS || buf->overlay_handle == 0U) {
			overlay_refuse(server, cand, "import-failed");
			return 0;
		}
	}

	if (!server->dirty && !server->damaged && same_geom &&
	    buf->overlay_handle == server->overlay_last_handle &&
	    cand->committed_callbacks == NULL &&
	    !( !below && top->fullscreen && dst_x == 0 && dst_y == 0 &&
	       dst_w == compose->mode_width && dst_h == compose->mode_height &&
	       top->committed_callbacks != NULL ))
		return 0;

	memset(&present, 0, sizeof(present));
	present.handle = buf->overlay_handle;
	present.shown = 1U;
	present.src_x = src_x;
	present.src_y = src_y;
	present.src_width = src_w;
	present.src_height = src_h;
	present.dst_x = (uint32_t)dst_x;
	present.dst_y = (uint32_t)dst_y;
	present.dst_width = dst_w;
	present.dst_height = dst_h;
	present.acquire_fence_fd = -1;
	present.below_primary = below ? 1U : 0U;

	/*
	 * Only the video's frame changed: nothing else asked for a frame, now
	 * as well as before the commits were taken (a step after them, such as
	 * the cursor plane's, may have asked for one, which clearing the
	 * request lost), and the overlay's place is the one shown.
	 */
	video_only = same_geom &&
		     !had_other_dirty &&
		     !server->dirty &&
		     !server->damaged &&
		     server->overlay_primary_skip_done;

	/*
	 * The fast path commits the overlay alone and draws nothing.  A frame
	 * in flight is no obstacle unless it carries an overlay state of its
	 * own, which its present schedules later and which would then replace
	 * this newer video frame.
	 */
	carried = overlay_state_carried(compose);
	fast_path = video_only && !carried;

	/*
	 * A video frame that comes while a frame carrying an overlay state is
	 * in flight waits for it, rather than drawing a frame of its own: each
	 * such frame was still in flight when the next video frame came, so a
	 * 60 fps video kept the compositor composing every frame.  The pass
	 * after that frame's completion commits the newest video frame alone.
	 */
	if (video_only && carried)
		return 1;

	if (fast_path) {
		if (buf->overlay_handle != server->overlay_last_handle) {
			/* The commit, counted and timed. */
			started = kwl_cycles();
			res = kl_backend_gpu_overlay_commit(swapchain, &present);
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
				overlay_retry_not_ready(server);
				return 1;
			}
			server->overlay_retry_count = 0U;

			/* The output had taken the overlay off by itself: this commit shows it again. */
			if (res == VK_SUBOPTIMAL_KHR) {
				printf("KWL OVERLAY lost told=commit\n");
				res = VK_SUCCESS;
			}
			if (res != VK_SUCCESS) {
				overlay_refuse(server, cand, "commit-failed");
				return 0;
			}
			server->overlay_last_handle = buf->overlay_handle;
		}
		overlay_hold_buffer(server, buf);

		if (cand->committed_callbacks != NULL) {
			struct kwl_object **tail;

			tail = &server->overlay_pending_callbacks;
			while (*tail != NULL)
				tail = &(*tail)->callback_next;
			*tail = cand->committed_callbacks;
			cand->committed_callbacks = NULL;
			overlay_schedule_vblank(server);
		}
		if (!below && cand != top && top->fullscreen &&
		    dst_x == 0 && dst_y == 0 &&
		    dst_w == compose->mode_width && dst_h == compose->mode_height &&
		    top->committed_callbacks != NULL) {
			struct kwl_object **tail;

			tail = &server->overlay_pending_callbacks;
			while (*tail != NULL)
				tail = &(*tail)->callback_next;
			*tail = top->committed_callbacks;
			top->committed_callbacks = NULL;
			overlay_schedule_vblank(server);
		}

		server->overlay_active = 1U;
		server->overlay_below = below;
		server->overlay_surface = cand;
		server->overlay_parent = (cand != top) ? cand->sub_parent : NULL;
		return 1;
	}

	/*
	 * The state goes with the next frame drawn, whose hole it matches
	 * (overlay_schedule); a refusal of it comes back with that frame's
	 * completion (kwl_overlay_frame_done).
	 */
	overlay_schedule(server, &present, buf);
	server->perf.overlay_offers++;

	if (!same_geom || !server->overlay_active) {
		printf("KWL OVERLAY active=1 surface=%u below=%u src=%ux%u+%u+%u dst=%ux%u%+d%+d\n",
		       cand->id, below, src_w, src_h, src_x, src_y, dst_w, dst_h, dst_x, dst_y);
	}

	keep_partial = (same_geom &&
			server->overlay_active &&
			server->overlay_primary_skip_done &&
			server->damaged &&
			!server->dirty);
	overlay_hold_buffer(server, buf);
	server->overlay_active = 1U;
	server->overlay_below = below;
	server->overlay_primary_skip_done = 1U;
	server->overlay_surface = cand;
	server->overlay_parent = (cand != top) ? cand->sub_parent : NULL;
	server->overlay_log_x = logical_rect.x;
	server->overlay_log_y = logical_rect.y;
	server->overlay_log_w = logical_rect.width;
	server->overlay_log_h = logical_rect.height;
	server->overlay_dst_x = dst_x;
	server->overlay_dst_y = dst_y;
	server->overlay_dst_w = dst_w;
	server->overlay_dst_h = dst_h;
	server->overlay_src_x = src_x;
	server->overlay_src_y = src_y;
	server->overlay_src_w = src_w;
	server->overlay_src_h = src_h;
	server->overlay_last_handle = buf->overlay_handle;
	if (!keep_partial)
		server->dirty = 1;
	return 0;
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

void
kwl_overlay_buffer_gone(
	struct kwl_server *server,
	struct kwl_object *buffer)
{
	unsigned index;

	if (server == NULL || buffer == NULL)
		return;

	if (server->overlay_held_buffer == buffer) {
		server->overlay_held_buffer = NULL;
		overlay_disable(server, "buffer-gone");
	}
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

void
kwl_overlay_surface_gone(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	if (server == NULL || surface == NULL)
		return;

	if (server->overlay_surface == surface)
		overlay_disable(server, "surface-gone");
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
	struct kwl_frame_slot *slot;
	unsigned index;

	if (server == NULL || client == NULL)
		return;
	if (server->overlay_surface != NULL && server->overlay_surface->client == client)
		overlay_disable(server, "client-gone");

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

void
kwl_overlay_output_closed(
	struct kwl_server *server)
{
	struct kwl_client *client;
	VkSwapchainKHR swapchain;

	if (server == NULL)
		return;

	swapchain = VK_NULL_HANDLE;
	if (server->compose != NULL)
		swapchain = server->compose->output.swapchain;

	overlay_disable(server, "output-closed");
	overlay_pending_drop(server);
	server->overlay_lost_handle = 0U;
	server->overlay_caps_valid = 0U;
	server->overlay_supported = 0U;

	/* The next output's jobs are numbered afresh, so no answer of these is awaited. */
	server->overlay_carried_number = 0U;
	server->overlay_answered_number = 0U;
	server->overlay_ask_number = 0U;
	server->overlay_retry_count = 0U;

	/* Until the next output's capabilities are known, the clients know no overlay. */
	overlay_caps_publish(server, 0U);

	for (client = server->clients; client != NULL; client = client->next)
		overlay_destroy_handles_in_list(swapchain, client->objects, 0);
	overlay_destroy_handles_in_list(swapchain, server->retiring, 1);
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
	struct kwl_object *buffer)
{
	struct kwl_compose *compose;

	/* Replaces the state no frame took, letting its buffer go. */
	compose = server->compose;
	overlay_pending_drop(server);

	/* The state and the hold that keeps its handle alive until the frame completes. */
	kwl_buffer_get(buffer);
	compose->overlay_pending = *present;
	compose->overlay_pending_buffer = buffer;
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

	/* No state waits. */
	compose = server->compose;
	slot->overlay_valid = 0U;
	slot->overlay_buffer = NULL;
	if (!compose->overlay_pending_valid)
		return;

	/* The state and the hold move to the frame. */
	slot->overlay = compose->overlay_pending;
	slot->overlay_buffer = compose->overlay_pending_buffer;
	slot->overlay_valid = 1U;
	compose->overlay_pending_valid = 0U;
	compose->overlay_pending_buffer = NULL;

	/* The job about to be given is the last that carries a state. */
	server->overlay_carried_number = compose->ready.number;
}

/*
 * Ends a completed frame's overlay state: its buffer's hold goes, and a
 * state the output refused (or a refusal of the one before) makes the
 * overlay's surface composed from then on.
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

	/* The output had taken the overlay off by itself: this state shows it again, which is no refusal. */
	if (result == VK_SUBOPTIMAL_KHR) {
		printf("KWL OVERLAY lost told=schedule\n");
		return;
	}

	/* A refusal: the video is composed, or the dropped frame drawn again without a surface. */
	if (result != VK_SUCCESS && result != VK_NOT_READY) {
		if (server->overlay_surface != NULL) {
			overlay_refuse(server, server->overlay_surface, "schedule-failed");
		} else {
			server->dirty = 1;
		}
	}
}

/*
 * Composes again what the overlay showed, after the output took it off by
 * itself (the device's overlay-lost event): the primary's hole would show
 * nothing until a state shows the overlay again, which a paused video
 * never asks for.
 *
 * The overlay's state goes (a hiding is scheduled with the next frame) and
 * the whole output is drawn, with the video composed; the surface is not
 * refused, so its next buffer goes to the overlay again, while the buffer
 * that was shown stays composed (overlay_lost_handle).
 */
void
kwl_overlay_lost(
	struct kwl_server *server)
{
	/* Nothing was shown on the overlay: nothing to compose again. */
	if (!server->overlay_active) {
		printf("KWL OVERLAY lost active=0\n");
		return;
	}

	/* The shown buffer is composed from now on, and the output drawn whole. */
	printf("KWL OVERLAY lost active=1 surface=%u\n", server->overlay_surface != NULL ? server->overlay_surface->id : 0U);
	server->overlay_lost_handle = server->overlay_last_handle;
	overlay_disable(server, "lost");
	server->dirty = 1;
	kwl_thread_wake(server->wake[1]);
}

/*
 * Reports whether an overlay state waits for a frame or goes with a frame
 * in flight (its schedule is still to come).
 */
static int
overlay_state_carried(
	const struct kwl_compose *compose)
{
	unsigned index;

	/* A state no frame took yet. */
	if (compose->overlay_pending_valid)
		return 1;

	/* A frame in flight that carries one. */
	for (index = 0U; index < KWL_FRAME_SLOTS; index++) {
		if (compose->slots[index].flying && compose->slots[index].overlay_valid)
			return 1;
	}

	/* Succeeded: no state is still to be scheduled. */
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
	int refused;

	/* What the others were told, or nothing yet. */
	memset(&told, 0, sizeof(told));
	if (server->overlay_told_valid)
		told = server->overlay_told;

	/* A client with a refused surface is told nothing can be shown. */
	refused = overlay_client_refused(factory->client);
	if (refused)
		memset(&told, 0, sizeof(told));

	/* The new factory alone. */
	overlay_caps_tell(factory->client, factory, &told);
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

/* Reports whether a client has a surface refused the overlay (composed from then on). */
static int
overlay_client_refused(
	const struct kwl_client *client)
{
	const struct kwl_object *object;

	/* Each of the client's objects, for a refused surface. */
	for (object = client->objects; object != NULL; object = object->next) {
		if (object->kind == KWL_SURFACE && object->overlay_refused)
			return 1;
	}

	/* None refused. */
	return 0;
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
	int refused;

	/* What the output can show, or nothing for a client with a refused surface. */
	memset(&told, 0, sizeof(told));
	if (server->overlay_told_valid)
		told = server->overlay_told;
	refused = overlay_client_refused(client);
	if (refused)
		memset(&told, 0, sizeof(told));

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

/*
 * Has a surface composed from then on, as the overlay refused it, and
 * tells its client the overlay shows nothing for it, so that it stops
 * offering its video for the overlay and cutting a hole for it.
 */
static void
overlay_refuse(
	struct kwl_server *server,
	struct kwl_object *surface,
	const char *reason)
{
	struct kwl_client *client;

	/* The latch, and the overlay's state gone. */
	client = surface->client;
	surface->overlay_refused = 1U;
	overlay_disable(server, reason);

	/* The client learns it (overlay_caps_tell_client sends nothing for a refused one). */
	if (client != NULL && !client->fatal)
		overlay_caps_tell_client(server, client);
}
