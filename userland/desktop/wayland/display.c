/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Independent GPU import and the scheduling of window mode (WS035
 * compositing design, D0).
 *
 * The display is taken and shown only through Vulkan (the VK_KHR_display
 * swapchain of compose.c): the compositor that showed one surface directly
 * without composing (--direct, the compositor before WS035) was removed in
 * ws103-p002.  Every window, a fullscreen one too, is composed: the direct
 * scanout of a fullscreen window's image (fullscreen mode) was removed in
 * ws099-p015 (the 2026-09-30 user decision), so the edges' gestures and
 * their feedback draw over a fullscreen window as over any other.
 *
 * The compositor holds no GPU fd of its own (ws103-p006): client images come
 * in through Vulkan (import.c) and a client's acquire fence is only polled.
 */

#include "desktop.h"
#include "kwl.h"
#include "plain-bar-layout.h"
#include "popup.h"
#include "record-window.h"
#include "toplevel.h"
#include "extras.h"
#include <poll.h>
#include <unistd.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

static void adopt_commit(struct kwl_server *server, struct kwl_object *surface);
static void check_fences(struct kwl_server *server);
static int subsurface_hide_waits(const struct kwl_object *surface);
static void schedule_lost(struct kwl_server *server);
static void lost_release_shm(struct kwl_object *surface);
static void place_window(struct kwl_server *server, struct kwl_object *surface);
static int enter_window_mode(struct kwl_server *server);
static void window_mode_opened(struct kwl_server *server, int error, void *context);

/*
 * Reports whether a surface's queued image may be used: each of its acquire
 * fences is done.  Done fences are closed.  Nothing is waited for.
 *
 * A fence fd stands for its present alone (the WSI sends a new fence for each
 * present, ws103-p005) and becomes readable when the present's rendering is
 * done, or reports an error or a hang-up when it failed or cannot be read;
 * any of these is done, as a fence that can no longer be read is not waited
 * for.  The same holds for a sync_file on other systems.
 */
int
kwl_fence_ready(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int logged;
	struct pollfd check;
	unsigned index;
	unsigned kept;
	int ready;

	/* A commit without fences is ready at once. */
	if (surface->fence_count == 0)
		return 1;

	/* Each fence still pending is kept; the others are closed. */
	kept = 0;
	for (index = 0; index < surface->fence_count; index++) {
		/* The fence's readiness now, without waiting. */
		check.fd = surface->fences[index].fd;
		check.events = POLLIN;
		check.revents = 0;
		ready = poll(&check, 1U, 0);

		/* Still rendering: nothing to report yet (an interrupted poll is asked again on a later pass). */
		if (ready == 0 ||
		    (ready < 0 &&
		     errno == EINTR)) {
			surface->fences[kept] = surface->fences[index];
			kept++;
			continue;
		}

		/* Done, failed, or a fence that can no longer be read, which is not waited for. */
		close(surface->fences[index].fd);
	}

	/* The pending fences remain. */
	surface->fence_count = kept;

	/* Some image is still being drawn. */
	if (kept != 0) {
		surface->fence_waited = 1;
		return 0;
	}

	/* Succeeded: all done. */
	logged = kwl_log_frames(server);
	if (logged && surface->fence_waited)
		printf("KWL ACQUIRED surface=%u waited_ms=%llu\n", surface->id, (unsigned long long)(kwl_milliseconds() - surface->fence_ms));
	return 1;
}

/*
 * Applies the commits of this event-loop pass and shows the result: a
 * composed frame of window mode, fullscreen windows included.
 */
void
kwl_schedule(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *top;
	uint64_t now;
	uint64_t part;
	int direct;
	int waits;
	int held;
	int moving;
	int showing;
	int asked;
	int error;
	int had_other_dirty;
	int adopted_other;

	/* An OS-paused display cannot compose or present until authority returns. */
	if (server->os_paused != 0)
		return;

	/* A lost GPU draws nothing: the commits are taken and answered, and the pass after its return draws again (gpu-lost.c). */
	if (server->gpu_state != KWL_GPU_RUNNING) {
		schedule_lost(server);
		return;
	}

	/* The scheduler's parts are timed (KWL PERF main), its ticks first; whether a frame was asked for before them. */
	part = kwl_cycles();
	asked = server->dirty;

	/* The sleep's causes and its course (sleep.c, ws052-p012), before the lock screen's own tick. */
	kwl_sleep_tick(server);

	/* The light a session keeps once its first frame is up (displays-shell.c). */
	kwl_displays_tick(server);

	/* The glass look's clock turns over; the plain look's bar has its own (plain-bar.c). */
	if (server->glass)
		kwl_glass_tick(server);
	else
		kwl_plain_bar_tick(server);

	/* --open-home: App Home opens at the first tick after a frame was shown. */
	if (server->open_home && server->perf.compose_frames != 0U) {
		server->open_home = 0U;
		kwl_home_toggle(server, "start");
	}

	/* The desktop surface's program and place (desktop.c). */
	kwl_desktop_tick(server);
	server->perf.schedule_tick_cycles += kwl_cycles() - part;

	/*
	 * A frame only the ticks asked for (an animation's next step) while the
	 * output's last frame is not shown yet is drawn when it is: the
	 * animations step with the display's presents (compose.c's shown).
	 */
	showing = kwl_compose_showing(server);
	if (!asked && server->dirty && showing) {
		server->dirty = 0;
		server->step_after_shown = 1U;
	}

	/* Every committed surface takes its new image, by one look at the fences for the whole pass. */
	part = kwl_cycles();
	check_fences(server);
	had_other_dirty = (server->dirty || server->damaged);
	adopted_other = 0;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			/* Only a live surface with a commit. */
			if (surface->kind != KWL_SURFACE ||
			    !surface->ready ||
			    surface->dead)
				continue;

			/* A sub-surface taken away stays until its parent's image without it is drawn. */
			waits = subsurface_hide_waits(surface);
			if (waits)
				continue;

			/* A commit whose image is still being drawn waits for a later pass. */
			if (surface->fence_done) {
				int occluded_parent = server->overlay_active &&
					!server->overlay_below &&
					server->overlay_parent != NULL &&
					surface == server->overlay_parent &&
					server->overlay_parent->fullscreen &&
					server->overlay_dst_x == 0 &&
					server->overlay_dst_y == 0 &&
					server->compose != NULL &&
					server->overlay_dst_w == server->compose->mode_width &&
					server->overlay_dst_h == server->compose->mode_height;

				if (!(server->overlay_active && surface == server->overlay_surface) &&
				    !occluded_parent)
					adopted_other = 1;
				adopt_commit(server, surface);
			}
		}
	}

	/* Each client hears which outputs its surfaces came onto and left (surface-outputs.c, ws177-p001). */
	kwl_surface_outputs_sync(server);

	/* And the scale each surface is best drawn at, when it changed (surface-outputs.c). */
	kwl_fractional_scale_sync(server);
	server->perf.adopt_cycles += kwl_cycles() - part;

	/*
	 * While a sleep's request waits for its answer no frame is presented:
	 * the GPU driver parks the display, and a presentation in progress
	 * would hold it (ws052-p007 section 0.3).  The answer draws again.
	 */
	if (server->sleep_hold) {
		kwl_cursor_plane_hold(server);
		return;
	}

	/*
	 * A fullscreen video or game alone on the output is shown straight (the
	 * game mode, scanout.c); then nothing is composed, and the cursor plane
	 * is not presented (its thread parks, ws213-p004).
	 */
	top = kwl_top_window(server);
	direct = kwl_scanout_pass(server, top);
	if (direct) {
		kwl_cursor_plane_hold(server);
		return;
	}

	/* The first pass enters window mode, which the compositor stays in (and comes back to from the game mode). */
	if (!server->windowed) {
		error = enter_window_mode(server);
		if (error != 0) {
			/* A switch waiting for the frame in flight is tried again on a later pass; the cursor plane waits too. */
			if (error == EAGAIN) {
				kwl_cursor_plane_hold(server);
				return;
			}

			/* Any other failure ends the compositor. */
			printf("KWL MODE_ERROR errno=%d\n", error);
			kwl_fatal("KWL FAILED site=window_mode errno=%d", error);
			server->failed = 1;
			return;
		}
	}

	/* Input goes to the topmost window, or to the desktop pressed last (desktop.c). */
	server->front_surface = kwl_desktop_front(server, top);
	kwl_seat_focus(server);

	/* wl_shm images are copied, and their buffers released, while no frame is in flight. */
	part = kwl_cycles();
	(void)kwl_shm_upload(server);
	server->perf.shm_cycles += kwl_cycles() - part;

	/* The cursor plane shows the cursor's image at its place (cursor-plane.c). */
	part = kwl_cycles();
	kwl_cursor_plane_update(server);
	server->perf.cursor_cycles += kwl_cycles() - part;

	/* Route unoccluded NV12 video frames to DC8200 hardware overlay; skip primary redraw on fast path. */
	if (kwl_overlay_pass(server, top, (unsigned)(had_other_dirty || adopted_other)))
		return;

	/*
	 * An output turned to another size shows its old frame until its
	 * windows have drawn the new size (output-rotate.c, BUG-306); their
	 * frame callbacks are told meanwhile, so that they draw on.
	 */
	held = kwl_output_rotate_held(server);
	if (held)
		return;

	/*
	 * A frame to draw is wanted now, before the frame pacing's wait: the
	 * render thread acquires its images meanwhile (ws213-p004, design 4.1).
	 */
	if (server->dirty || server->damaged)
		kwl_compose_want_frame(server);

	/*
	 * The windows the last frame told get a moment to commit (frame
	 * pacing), unless the pointer moved and waits to be shown, or App Home
	 * or Wiseview was asked to open or close (ws099-p002), or the
	 * compositor's own animation moves: up to 50 ms after each of its
	 * frames on the Pi 4 was a third of App Home's opening (WS211 p001
	 * review-2 N3).
	 */
	now = kwl_milliseconds();
	moving = kwl_compositor_moving(server);
	if (server->awaiting != 0 &&
	    !server->pointer_moved &&
	    server->transition == NULL &&
	    !moving &&
	    !server->home_dragging &&
	    now - server->frame_done_ms < server->frame_wait_ms) {
		/* A commit ends the wait, or its time does, which the pacing's timer wakes the pass for. */
		if (server->dirty || server->damaged)
			kwl_timer_wake_at(server, &server->pace_timer, "frame-pace", server->frame_done_ms + server->frame_wait_ms);
		return;
	}

	/* Nothing to draw: a layer's stale picture may be drawn again in the quiet (layer-cache.c, ws211-p002). */
	if (!server->dirty && !server->damaged) {
		part = kwl_cycles();
		error = kwl_layers_tick(server);
		if (error < 0 && server->gpu_state == KWL_GPU_RUNNING) {
			kwl_fatal("KWL FAILED site=layers_tick errno=%d", -error);
			server->failed = 1;
		}

		/* The quiet picture's time, a failed one too. */
		server->perf.layers_cycles += kwl_cycles() - part;
		return;
	}

	/* Window mode draws when something changed (all of it, or a part) and no frame is in flight. */
	if (server->dirty || server->damaged) {
		part = kwl_cycles();
		error = kwl_compose_draw(server);
		if (error != 0 && server->gpu_state == KWL_GPU_RUNNING) {
			kwl_fatal("KWL FAILED site=compose_draw errno=%d", error);
			server->failed = 1;
		}

		/* The frame's time, a failed one too. */
		server->perf.draw_cycles += kwl_cycles() - part;
	}
}

/*
 * Looks once at the fences of every committed surface.  A fence may be done
 * at any time: the answers are kept, so that a surface and its parent, taken
 * in any order, go by the same ones for the whole pass.
 */
static void
check_fences(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;

	/* The surfaces the pass may take an image of. */
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind == KWL_SURFACE && surface->ready && !surface->dead)
				surface->fence_done = kwl_fence_ready(server, surface);
		}
	}
}

/*
 * Tells whether a sub-surface's commit that takes its image away has to wait
 * for its parent's.  The two are committed together, but the parent's image
 * may still be being drawn: until it is taken, the parent's earlier image is
 * shown, whose hole would have nothing under it.
 */
static int
subsurface_hide_waits(
	const struct kwl_object *surface)
{
	const struct kwl_object *parent;

	/* Only an image shown now that the commit takes away. */
	parent = surface->sub_parent;
	if (parent == NULL || surface->queued != NULL || surface->current == NULL)
		return 0;

	/* A parent with no commit waiting has its new image already. */
	if (!parent->ready || parent->dead)
		return 0;

	/* The parent's image is drawn: this pass takes both. */
	if (parent->fence_done)
		return 0;

	/* Succeeded: it waits, and the parent's fence wakes the pass that takes both. */
	return 1;
}

/*
 * Applies the commits of a pass while the GPU is lost: nothing is drawn.
 *
 * Each committed image becomes the surface's current one, a wl_shm buffer
 * is given back at once (its copy waits for the GPU's return) and the
 * frame callbacks are answered no faster than a frame at 60 Hz, so that a
 * client that draws on each callback goes on at a steady rate and
 * its buffers come back.  The frame owed is dropped: the whole output is
 * drawn when the GPU returns.
 */
static void
schedule_lost(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	uint64_t now;
	int ready;
	int answer;
	int waiting;

	/* The desktop's program goes on (it answers its callbacks while no output is open). */
	kwl_desktop_tick(server);

	/* Each committed surface whose image is ready takes it. */
	for (client = server->clients; client != NULL; client = client->next) {
		/* A failed client is retired by the loop. */
		if (client->fatal)
			continue;

		/* Each of its live surfaces with a commit. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || !surface->ready || surface->dead)
				continue;

			/* A commit whose image is still being drawn waits for a later pass. */
			ready = kwl_fence_ready(server, surface);
			if (ready)
				adopt_commit(server, surface);
		}
	}

	/* The callbacks are answered once in 16 ms, whatever the number of commits. */
	now = kwl_milliseconds();
	answer = 0;
	if (now - server->gpu_pace_ms >= 16U) {
		answer = 1;
		server->gpu_pace_ms = now;
	}

	/* Each surface's buffer is given back, and its callbacks answered when it is time. */
	waiting = 0;
	for (client = server->clients; client != NULL; client = client->next) {
		/* A failed client is retired by the loop. */
		if (client->fatal)
			continue;

		/* Each of its live surfaces. */
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead)
				continue;

			/* The wl_shm buffer taken is given back without its copy. */
			lost_release_shm(surface);

			/* The frame callbacks, when it is time; otherwise a timer brings the pass that answers them. */
			if (surface->committed_callbacks == NULL)
				continue;
			if (answer)
				kwl_callbacks_done(&surface->committed_callbacks);
			else
				waiting = 1;
		}
	}
	if (waiting)
		kwl_timer_wake_at(server, &server->gpu_pace_timer, "gpu-lost-pace", server->gpu_pace_ms + 16U);

	/* No frame is owed: a pass that finds the flags set would wake itself again at once. */
	server->dirty = 0;
	server->damaged = 0;
}

/*
 * Gives back a surface's committed wl_shm buffer without copying it, while
 * the GPU is lost; the surface keeps its copy owed (shm_upload).
 */
static void
lost_release_shm(
	struct kwl_object *surface)
{
	struct kwl_object *buffer;
	int error;

	/* Only a wl_shm buffer the client has not been given back. */
	buffer = surface->current;
	if (buffer == NULL || buffer->shm == NULL || !buffer->busy)
		return;

	/* The client may use it again now. */
	buffer->busy = 0;
	if (buffer->dead || buffer->client->fatal)
		return;
	error = kwl_emit(buffer->client, buffer->id, 0, NULL, 0);
	if (error != 0)
		kwl_client_fail(buffer->client);
}

/*
 * Tells whether the compositor's own animation moves (a window's, App
 * Home's or its pages', Wiseview's, the desktops sliding): each of its
 * frames is followed by another.
 */
int
kwl_compositor_moving(
	const struct kwl_server *server)
{
	/* Any of them. */
	if (server->anim != NULL)
		return 1;
	if (server->home_moving || server->home_page_moving)
		return 1;
	if (server->wiseview_moving || server->desktop_moving)
		return 1;

	/* Still. */
	return 0;
}

/*
 * Notes that App Home or Wiseview was asked to open or close: the next
 * frame is drawn without waiting for the windows (frame pacing), and the
 * time from the request to its submission is logged (ws099-p002, C5).
 */
void
kwl_transition_request(
	struct kwl_server *server,
	const char *what)
{
	/* The request, the latest one if two come before a frame. */
	server->transition = what;
	server->transition_ms = kwl_milliseconds();
	server->dirty = 1;
}

/*
 * Returns the topmost mapped window of a live client, or NULL.
 */
struct kwl_object *
kwl_top_window(
	struct kwl_server *server)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *top;
	int desktop_surface;

	/* The highest map order on the desktop shown wins. */
	top = NULL;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || !surface->mapped)
				continue;
			if (surface->desktop != server->desktop || surface->minimized)
				continue;

			/* The desktop's icons are never a window, so a closed last window does not give them the keyboard (desktop.c). */
			desktop_surface = kwl_desktop_is(surface);
			if (desktop_surface)
				continue;
			if (top == NULL || surface->map_order > top->map_order)
				top = surface;
		}
	}

	/* Succeeded: the window on top, if any. */
	return top;
}

/*
 * Returns the topmost mapped window of a live client that an output shows
 * (plane.h's slot, ws113-p015: a window, or a surface of a window, on it),
 * or NULL.
 */
struct kwl_object *
kwl_output_top_window(
	struct kwl_server *server,
	unsigned slot)
{
	struct kwl_client *client;
	struct kwl_object *surface;
	struct kwl_object *top;
	unsigned output;
	int desktop_surface;

	/* The highest map order on the desktop shown, of that output, wins. */
	top = NULL;
	for (client = server->clients; client != NULL; client = client->next) {
		if (client->fatal)
			continue;
		for (surface = client->objects; surface != NULL; surface = surface->next) {
			if (surface->kind != KWL_SURFACE || surface->dead || !surface->mapped)
				continue;
			if (surface->desktop != server->desktop || surface->minimized)
				continue;
			output = kwl_window_output(surface);
			if (output != slot)
				continue;

			/* The desktop's icons are never a window (desktop.c). */
			desktop_surface = kwl_desktop_is(surface);
			if (desktop_surface)
				continue;
			if (top == NULL || surface->map_order > top->map_order)
				top = surface;
		}
	}

	/* Succeeded: the window on top of the output, if any. */
	return top;
}

/*
 * Centres a window at its current size: in the glass look in the space
 * under the system bar and a title bar (kept inside it), otherwise on the
 * output (below the plain look's bar).
 */
void
kwl_window_centre(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int32_t space_width;
	int32_t space_height;
	uint32_t width;
	uint32_t height;

	/* Its size: its image's (a viewport's), else the output's. */
	width = server->width;
	height = server->height;
	if (surface->current != NULL)
		kwl_surface_size(surface, &width, &height);

	/* The glass look: the space's centre, the title bar under the system bar. */
	if (server->glass) {
		kwl_glass_space(server, &space_width, &space_height);
		surface->x = ((int32_t)server->width - (int32_t)width) / 2;
		surface->y = KWL_GLASS_TOP + (space_height - (int32_t)height) / 2;
		kwl_glass_fit(server, (int32_t)width, (int32_t)height, &surface->x, &surface->y);
		return;
	}

	/* Otherwise the centre of the output below the plain look's bar (the whole output without one), not above or left of it. */
	kwl_plain_place((int32_t)server->width, (int32_t)server->height, kwl_plain_bar_top(server), (int32_t)width, (int32_t)height, 0, &surface->x, &surface->y);
}

/*
 * Makes a surface's committed image its current one: a first image maps the
 * window, a null one unmaps it.  The image it replaces is released once no
 * frame holds it.
 */
static void
adopt_commit(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int logged;
	struct kwl_object *previous;
	uint32_t new_width;
	uint32_t new_height;

	/* The queued image becomes current; a wl_shm image is copied before the next frame; its window is drawn again (damage.c). */
	previous = surface->current;
	surface->current = surface->queued;
	surface->queued = NULL;
	surface->adoptions++;
	kwl_overlay_replaced(server, surface, previous);
	kwl_damage_commit(server, surface, previous);
	surface->ready = 0;
	surface->fresh = 1;

	/*
	 * A wl_shm image copies its damaged rows before the next frame, which
	 * then forgets the damage (shm.c); any other image's damage has served
	 * once it marked the output, and the next commit's starts anew.
	 */
	if (surface->current != NULL && surface->current->shm != NULL)
		surface->shm_upload = 1;
	else
		surface->committed_damaged = 0;

	/* The time the image was taken, when the per-frame lines were asked for (ws099-p015's pen latency). */
	logged = kwl_log_frames(server);
	if (logged)
		printf("KWL LAT adopt surface=%u at_us=%llu\n", surface->id, (unsigned long long)kwl_log_us());

	/* A window an output's turn waits for may have drawn the new size (output-rotate.c). */
	kwl_output_rotate_committed(server, surface);

	/* An awaited window has committed. */
	if (surface->awaited) {
		surface->awaited = 0;
		server->awaiting--;
	}

	/* The commit that answers the telling, for KWL PERF pace (awaited or not). */
	kwl_compose_answered(server, surface);

	/* A commit of anything but a cursor: its time, which Home's picture drawn in the quiet waits on (layer-cache.c). */
	if (!surface->cursor_role)
		server->commit_ms = kwl_milliseconds();

	/* A cursor, or a surface with no role, is not a window. */
	if (surface->cursor_role || surface->role == NULL) {
		kwl_buffer_put(previous);
		return;
	}

	/* Nor is a popup (popup.c): its first image shows it with its parent, a null one hides it. */
	if (surface->role->top != NULL && surface->role->top->kind == KWL_POPUP) {
		if (previous == NULL && surface->current != NULL)
			kwl_popup_mapped(server, surface);
		if (previous != NULL && surface->current == NULL)
			kwl_callbacks_done(&surface->committed_callbacks);
		kwl_buffer_put(previous);
		return;
	}

	/* A first image maps the window on top; a null one unmaps it. */
	if (surface->current != NULL && !surface->mapped) {
		surface->mapped = 1;
		server->map_order++;
		surface->map_order = server->map_order;
		surface->open_order = server->map_order;
		surface->desktop = server->desktop;
		place_window(server, surface);
		printf("KWL MAP client=%llu surface=%u x=%d y=%d\n", (unsigned long long)surface->client->number, surface->id, surface->x, surface->y);
		kwl_glass_mapped(server, surface);
		server->home_picture_stale = 1U;
	} else if (surface->current == NULL && surface->mapped) {
		/* A recording of the window ends as it unmaps (record-window.c). */
		kwl_record_window_gone(server, surface);
		surface->mapped = 0;
		server->home_picture_stale = 1U;
		kwl_callbacks_done(&surface->committed_callbacks);
		printf("KWL UNMAP client=%llu surface=%u\n", (unsigned long long)surface->client->number, surface->id);
	}

	/*
	 * A window that left a fullscreen it started in is centred at its first
	 * image of a size other than the output's (the client draws its window
	 * size after the configure; ws035-p138).
	 */
	if (surface->place_pending && surface->mapped && !surface->fullscreen && surface->current != NULL) {
		kwl_surface_size(surface, &new_width, &new_height);
		if (new_width != server->width || new_height != server->height) {
			surface->place_pending = 0;
			kwl_window_centre(server, surface);
			surface->placed = 1;
			printf("KWL WINDOW centred surface=%u x=%d y=%d width=%u height=%u client=%llu\n", surface->id, surface->x, surface->y, new_width, new_height, (unsigned long long)surface->client->number);
		}
	}

	/* A window resized from its left or top edge keeps its other edges where they were (toplevel.c). */
	kwl_toplevel_committed(server, surface);

	/* A window docked or brought back by the glass look waits for its image of the new size (shell.c). */
	if (server->glass)
		kwl_glass_committed(server, surface);

	/* The replaced image. */
	kwl_buffer_put(previous);
}

/*
 * Places a new window: a fullscreen one at the origin, others centred and
 * cascaded by KWL_CASCADE_STEP (design D6).
 */
static void
place_window(
	struct kwl_server *server,
	struct kwl_object *surface)
{
	int32_t step;
	int32_t width;
	int32_t height;
	uint32_t buffer_width;
	uint32_t buffer_height;

	/* A fullscreen window covers the output. */
	if (surface->fullscreen) {
		surface->x = 0;
		surface->y = 0;
		return;
	}

	/* A window that opened docked (ws099-p033) keeps the docked space; its floating place is its restore place. */
	if (surface->maximized) {
		surface->placed = 1;
		return;
	}

	/* Centred at its size (a viewport's, viewport.c), then moved down and right by the number of windows placed so far (in a cycle of eight). */
	width = (int32_t)server->width;
	height = (int32_t)server->height;
	if (surface->current != NULL) {
		kwl_surface_size(surface, &buffer_width, &buffer_height);
		width = (int32_t)buffer_width;
		height = (int32_t)buffer_height;
	}

	/* The cascade step of this window, which now has a place to come back to from fullscreen. */
	step = KWL_CASCADE_STEP * (int32_t)(server->windows % 8U);
	server->windows++;
	surface->placed = 1;

	/* The glass look keeps the space of the system bar and a title bar free. */
	if (server->glass) {
		kwl_glass_place(server, surface, width, height, step);
		return;
	}

	/* Centred on the output below the plain look's bar (the whole output without one). */
	kwl_plain_place((int32_t)server->width, (int32_t)server->height, kwl_plain_bar_top(server), width, height, step, &surface->x, &surface->y);
}

/*
 * Enters window mode, at the start and back from the game mode: the
 * swapchain is made over the display (once sessiond hands it over, the
 * first time) by a change of the display (display-thread.c), and the
 * passes go on meanwhile.  Returns EAGAIN while the change runs (the
 * cursor plane waits, and window mode is entered when it ends), or the
 * failure to begin it.
 */
static int
enter_window_mode(
	struct kwl_server *server)
{
	int busy;
	int error;

	/* A change running (this one, or another) is waited for by the later passes. */
	busy = kwl_display_busy(server);
	if (busy)
		return EAGAIN;

	/* The switch is timed from here (KWL MODE). */
	server->mode_start_ms = kwl_milliseconds();

	/*
	 * The display surface and the pipelines need no lease, so they are made
	 * while the display is still another's (ws035-p130); a failure is tried
	 * again by the open, after the hand-over.
	 */
	(void)kwl_compose_output_prepare(server);

	/* The first time, sessiond hands the display over (the greeter goes first). */
	kwl_handoff_wait(server);

	/* The swapchain over the display, made while the passes go on. */
	error = kwl_display_output_open(server, window_mode_opened, NULL);
	if (error != 0)
		return error;

	/* Window mode is entered when the open ends (at once where its steps run here). */
	if (!server->windowed)
		return EAGAIN;
	return 0;
}

/* Window mode's output opened (or failed to): the next pass draws a frame; a failure ends the compositor. */
static void
window_mode_opened(
	struct kwl_server *server,
	int error,
	void *context)
{
	/* Any failure ends the compositor. */
	(void)context;
	if (error != 0) {
		printf("KWL MODE_ERROR errno=%d\n", error);
		kwl_fatal("KWL FAILED site=window_mode errno=%d", error);
		server->failed = 1;
		return;
	}

	/* Window mode runs: the next pass draws a frame. */
	server->windowed = 1;
	server->dirty = 1;
	server->mode_switch_ms = kwl_milliseconds() - server->mode_start_ms;
	printf("KWL MODE window switch_ms=%llu at_ms=%llu\n", (unsigned long long)server->mode_switch_ms, (unsigned long long)kwl_milliseconds());

	/* Succeeded: a follow of the displays held back outside window mode (a hotplug, the first look) runs at the next pass. */
	kwl_output_follow_wake(server);
}
