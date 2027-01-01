/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The drawing thread of the browser's window ("browser-render", a thread
 * of libkeiland's): the view runs its pages on threads of its own and
 * commits a frame whenever the page changed (its frame_wake wakes this
 * thread); this thread draws the latest committed frame at the size the
 * window gives it, so that neither a long script nor a layout keeps the
 * window from being drawn, and the window's thread only takes the window's
 * events.
 *
 * With the GPU it owns the presenter (present.c) from the start to the
 * stop: it makes the swapchain fit a new size, draws, presents and tells
 * the view of each present (browser_view_presented, which runs the page's
 * animation frames).  A new size of a Wayland window is acknowledged just
 * before the first frame of that size is presented: the window's thread
 * takes the configure (kl_window_configure_take) and hands it here; this
 * thread asks the window's thread to acknowledge it (SHELL_POST_ACK, a
 * kl_window_post), waits for the answer, and only then presents, so that
 * no frame of the old size reaches the compositor after the
 * acknowledgement.  With the CPU it draws into frames the window's thread
 * shows (libkeiland's shared memory is the window's thread's).
 *
 * While the fingers or a glide move the page, the page's scroll is a matter
 * of time, and it is set once for each frame: just before it draws one, this
 * thread asks the window's thread for the scroll (shell_render_scroll_ask),
 * which places it (shell_touch_round), and waits a little for the page's
 * frame with it.  Set at any other time, it would be drawn late, or be
 * replaced before it was drawn.
 *
 * The window's thread stops it before the presenter, the window and the
 * view go, and goes on taking the window's events while it waits for the
 * stop (a present may need the window's thread on some systems).
 */

#include "shell/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The name of the drawing thread. */
#define RENDER_THREAD_NAME	"browser-render"

/* How long a wait for the window's thread lasts before the stop is looked at again, in milliseconds. */
#define RENDER_WAIT_MS		100U

/* How long after a swapchain could not be made the next try is, at first and at most, in milliseconds (doubled in between). */
#define RENDER_GPU_RETRY_MIN_MS	100U
#define RENDER_GPU_RETRY_MAX_MS	2000U

/* How long the window's thread waits for the drawing thread's end between takings of the window's events, in milliseconds. */
#define RENDER_STOP_MS		10U

/* How long after a frame's wake its present is late, in microseconds (two frames of a 60 Hz window). */
#define RENDER_LATE_US		33000U

/*
 * How long a frame waits for its scroll and the page's frame with it, in
 * microseconds: many times what the two threads take, and a quarter of a
 * frame of a 60 Hz window when one of them is busy.
 */
#define RENDER_SCROLL_US	4000U

/* The states of the question for a frame's scroll. */
enum render_scroll {
	RENDER_SCROLL_NONE,		/* nothing is asked, or the scroll stays */
	RENDER_SCROLL_ASKED,		/* the window's thread has not answered */
	RENDER_SCROLL_PLACED		/* the scroll was placed: the page's frame with it comes */
};

/* The states of an acknowledgement asked of the window's thread. */
enum render_ack {
	RENDER_ACK_NONE,
	RENDER_ACK_ASKED,
	RENDER_ACK_DONE
};

/*
 * What one round of the drawing thread does, taken from the shared state
 * under the lock: whether to end, the size to draw at, the configure to
 * acknowledge before it (configure, serial), whether anything was
 * committed yet, and whether a frame is drawn (without one, the round is
 * the video's alone: it has news, or an allowance to give back).
 */
struct render_round {
	int stop;
	uint32_t width;
	uint32_t height;
	int configure;
	uint32_t serial;
	int has_commit;
	int frame;
};

static void render_run(void *argument);
static void render_wait(struct shell_render *render, int retry, struct render_round *round);
static int render_gpu(struct shell_render *render, const struct render_round *round, int *retry);
static int render_video(struct shell_render *render, int *retry);
static void render_gpu_lost(struct shell_render *render, const struct shell_present *present, const struct render_round *round, VkResult result);
static void render_gpu_found(struct shell_render *render);
static int render_cpu(struct shell_render *render, const struct render_round *round);
static int render_ask_ack(struct shell_render *render, uint32_t serial);
static void render_requeue(struct shell_render *render, uint32_t serial);
static void render_tell(struct shell_render *render);
static int render_frame_fit(struct shell_cpu_frame *frame, uint32_t width, uint32_t height);
static void render_take_overlay(struct shell_render *render);
static void render_picture_give(struct shell_render *render, struct shell_overlay *picture, int *changed, const uint32_t *pixels, uint32_t width, uint32_t height);
static void render_picture_take(struct shell_overlay *mine, const struct shell_overlay *theirs, int *changed);
static void render_strip_blit(const struct shell_overlay *strip, struct shell_cpu_frame *frame);
static int render_overlay_fit(struct shell_overlay *overlay, uint32_t width, uint32_t height);
static void render_overlay_blit(const struct shell_overlay *overlay, struct shell_cpu_frame *frame);

/*
 * Makes the drawing thread's lock and condition (before the view, whose
 * frame_wake uses them).  Returns 0, or ENOMEM.
 */
int
shell_render_init(
	struct shell_render *render)
{
	int error;

	/* Nothing is held yet; the CPU's frames are each in their place. */
	memset(render, 0, sizeof(*render));
	render->back = 0U;
	render->ready = 1U;
	render->front = 2U;

	/* The lock. */
	error = kl_mutex_init(&render->lock);
	if (error != 0)
		return ENOMEM;

	/* The condition its waits are told of. */
	error = kl_cond_init(&render->changed);
	if (error != 0) {
		kl_mutex_destroy(&render->lock);
		return ENOMEM;
	}

	/* Succeeded: the view may wake it. */
	render->made = 1;
	return 0;
}

/*
 * Takes the tab whose view's frames are drawn from now on (NULL for none),
 * on the window's thread: a frame_wake of any other tab is dropped.  What
 * was said of another tab's frames is forgotten: nothing is committed until
 * the new tab's view commits, and no frame of the other waits to be shown.
 */
void
shell_render_select(
	struct shell_render *render,
	const struct shell_tab *tab)
{
	/* Under the lock the views' wakes compare it with. */
	kl_mutex_lock(&render->lock);

	render->tab = tab;
	render->committed = 0;
	render->has_commit = 0;
	render->wake_us = 0U;
	render->fresh = 0;

	kl_mutex_unlock(&render->lock);
}

/*
 * A tab's view woke the drawing thread, on the view's thread or the
 * program's: the page committed a new frame, or the program placed a scroll.
 * The frame of the tab shown is drawn; another tab's is not.  It does not
 * call into the view.
 */
void
shell_render_frame_wake(
	struct shell_render *render,
	const struct shell_tab *tab)
{
	uint64_t now;

	/* When the frame was committed, by the clock the present's wait is measured with. */
	now = kl_clock_us();

	/* The drawing thread's state. */
	kl_mutex_lock(&render->lock);

	/* A frame to draw (there is one from now on), of the tab shown. */
	if (render->tab == tab) {
		render->committed = 1;
		render->has_commit = 1;
		render->commits++;
		kl_cond_broadcast(&render->changed);

		/* The oldest frame that has not been presented is the one whose wait counts. */
		if (render->wake_us == 0U)
			render->wake_us = now;
	}

	kl_mutex_unlock(&render->lock);
}

/*
 * Starts the drawing thread for a view in a window: with the presenter's
 * GPU (present), or with the CPU (present NULL), at the size given last
 * (shell_render_resize).  wake (with wake_context) wakes the window's
 * thread when a frame was drawn or the drawing failed.  Returns 0, or the
 * error of the thread's start.
 */
int
shell_render_start(
	struct shell_render *render,
	struct browser_view *view,
	struct kl_window *kui,
	struct shell_present *present,
	void (*wake)(void *context),
	void *wake_context)
{
	struct kl_thread_options options;
	int error;

	/* What the thread draws with, fixed from now on. */
	render->view = view;
	render->kui = kui;
	render->present = present;
	if (present != NULL)
		present->render = render;
	render->wake = wake;
	render->wake_context = wake_context;

	/* A thread started again (for another view) begins neither stopped nor ended. */
	render->stop = 0;
	render->ended = 0;

	/* The thread. */
	memset(&options, 0, sizeof(options));
	options.name = RENDER_THREAD_NAME;
	options.run = render_run;
	options.argument = render;
	options.priority = KL_THREAD_PRIORITY_NORMAL;
	error = kl_thread_start(&options, &render->thread);
	if (error != 0) {
		render->thread = NULL;
		return error;
	}

	/* Succeeded: the window is drawn from now on. */
	return 0;
}

/*
 * Gives the drawing thread the window's size, and the configure that
 * waits to be acknowledged before the first frame of it (configure
 * nonzero, its serial), on the window's thread.  A later size replaces
 * one not drawn yet.
 */
void
shell_render_resize(
	struct shell_render *render,
	uint32_t width,
	uint32_t height,
	int configure,
	uint32_t serial)
{
	/* The size, and the drawing thread told. */
	kl_mutex_lock(&render->lock);

	render->width = width;
	render->height = height;
	render->sized = 1;
	if (configure) {
		render->configure = 1;
		render->configure_serial = serial;
	}

	/* Wakes the render thread to take the new size. */
	kl_cond_broadcast(&render->changed);

	kl_mutex_unlock(&render->lock);
}

/*
 * Carries out the acknowledgement the drawing thread asked for
 * (SHELL_POST_ACK), on the window's thread, and gives it the answer.
 */
void
shell_render_ack(
	struct shell_render *render)
{
	uint32_t serial;
	int asked;
	int error;

	/* The serial asked for, if an acknowledgement is waited for. */
	kl_mutex_lock(&render->lock);

	asked = 0;
	serial = 0U;
	if (render->ack_state == RENDER_ACK_ASKED) {
		asked = 1;
		serial = render->ack_serial;
	}

	kl_mutex_unlock(&render->lock);
	if (!asked)
		return;

	/* The acknowledgement (EINVAL when a newer configure was taken since; the drawing thread then draws for that one). */
	error = kl_window_configure_ack(render->kui, serial);

	/* The answer, to the drawing thread. */
	kl_mutex_lock(&render->lock);

	if (render->ack_state == RENDER_ACK_ASKED && render->ack_serial == serial) {
		render->ack_error = error;
		render->ack_state = RENDER_ACK_DONE;
		kl_cond_broadcast(&render->changed);
	}

	kl_mutex_unlock(&render->lock);
}

/*
 * Says whether the fingers or a glide move the page (follows), on the
 * window's thread, before it places their scroll: from then on each frame
 * asks for its scroll (shell_render_scroll_ask).
 */
void
shell_render_scroll_follow(
	struct shell_render *render,
	int follows)
{
	/* A window whose drawing was not made has no frames. */
	if (!render->made)
		return;

	/* The drawing thread reads it before its next frame. */
	kl_mutex_lock(&render->lock);

	render->scroll_follows = follows;

	kl_mutex_unlock(&render->lock);
}

/* Tells whether a frame waits for its scroll, on the window's thread. */
int
shell_render_scroll_asked(
	struct shell_render *render)
{
	int asked;

	/* A window whose drawing was not made has no frames. */
	if (!render->made)
		return 0;

	/* The question the drawing thread has open. */
	kl_mutex_lock(&render->lock);

	asked = 0;
	if (render->scroll_state == RENDER_SCROLL_ASKED)
		asked = 1;

	kl_mutex_unlock(&render->lock);

	/* Succeeded: whether the scroll is to be placed now. */
	return asked;
}

/*
 * Reports how many frames the page committed so far, on the window's thread:
 * read before a scroll is placed, it tells the page's frame with the scroll
 * from those before it (shell_render_scroll_answer).
 */
unsigned long
shell_render_commits(
	struct shell_render *render)
{
	unsigned long commits;

	/* A window whose drawing was not made has no frames. */
	if (!render->made)
		return 0UL;

	/* The count the view's wakes move. */
	kl_mutex_lock(&render->lock);

	commits = render->commits;

	kl_mutex_unlock(&render->lock);

	/* Succeeded: the frames committed until now. */
	return commits;
}

/*
 * Answers the frame that waits for its scroll, if one does, on the window's
 * thread: the scroll was placed (moved) when the page had committed commits
 * frames, or it stays where it is.
 */
void
shell_render_scroll_answer(
	struct shell_render *render,
	unsigned long commits,
	int moved)
{
	/* A window whose drawing was not made has no frames. */
	if (!render->made)
		return;

	/* The answer, to the drawing thread. */
	kl_mutex_lock(&render->lock);

	if (render->scroll_state == RENDER_SCROLL_ASKED) {
		render->scroll_state = RENDER_SCROLL_NONE;
		if (moved) {
			render->scroll_state = RENDER_SCROLL_PLACED;
			render->scroll_commits = commits;
		}
		kl_cond_broadcast(&render->changed);
	}

	kl_mutex_unlock(&render->lock);
}

/*
 * Asks the window's thread for the scroll of the frame about to be drawn, on
 * the drawing thread, and waits until the page committed a frame with it (or
 * the scroll stays).  Nothing is asked while nothing moves the page, and a
 * thread that is busy is waited for only a little: the frame is then drawn at
 * the scroll there is.
 */
void
shell_render_scroll_ask(
	struct shell_render *render)
{
	uint64_t now;
	uint64_t end;
	int asked;

	/* The question, while something moves the page. */
	kl_mutex_lock(&render->lock);

	asked = 0;
	if (render->scroll_follows && !render->stop) {
		asked = 1;
		render->scroll_state = RENDER_SCROLL_ASKED;
	}

	kl_mutex_unlock(&render->lock);
	if (!asked)
		return;

	/* The window's thread looks at it in its next round. */
	render_tell(render);

	/* Waits for the answer and the page's frame, the stop, or the end of its time. */
	end = kl_clock_us() + RENDER_SCROLL_US;
	kl_mutex_lock(&render->lock);

	while (!render->stop && render->scroll_state != RENDER_SCROLL_NONE) {
		if (render->scroll_state == RENDER_SCROLL_PLACED && render->commits != render->scroll_commits)
			break;

		/* The time left, rounded up to the wait's milliseconds. */
		now = kl_clock_us();
		if (now >= end)
			break;
		(void)kl_cond_wait_for(&render->changed, &render->lock, (unsigned)((end - now + 999U) / 1000U));
	}

	/* A late answer is no one's. */
	render->scroll_state = RENDER_SCROLL_NONE;

	kl_mutex_unlock(&render->lock);
}

/*
 * Gives the drawing thread a picture to copy over every frame from now on
 * (pixels NULL or a size 0: none), across the frame's middle, in its middle
 * (SHELL_OVERLAY_MIDDLE) or top rows below its top, on the window's thread;
 * it is copied, and the window is drawn again with it.  Memory that runs out
 * leaves the picture as it was (a line says so).
 */
void
shell_render_overlay(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int top)
{
	/* The same, across the middle. */
	shell_render_overlay_right(render, pixels, width, height, top, -1);
}

/*
 * Gives the drawing thread a picture as shell_render_overlay does, right
 * columns left of the frame's right edge (negative: across the middle).
 */
void
shell_render_overlay_right(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height,
	int top,
	int right)
{
	/* A picture in the middle after none, or after one elsewhere, is a new card's, which no frame has shown yet. */
	kl_mutex_lock(&render->lock);

	if (pixels != NULL && top == SHELL_OVERLAY_MIDDLE &&
	    (render->overlay.width == 0U || render->overlay.top != SHELL_OVERLAY_MIDDLE)) {
		render->card++;
		render->card_us = 0U;
	}
	render->overlay.top = top;
	render->overlay.right = right;

	kl_mutex_unlock(&render->lock);

	/* The card's picture. */
	render_picture_give(render, &render->overlay, &render->overlay_changed, pixels, width, height);
}

/*
 * Reports when the card given last was first in a frame the window showed,
 * by the clock of libkeiland, or 0 when none with it was presented yet.
 */
uint64_t
shell_render_card_us(
	struct shell_render *render)
{
	uint64_t shown_us;

	/* The drawing thread's word, or this one's (shell_render_presented). */
	kl_mutex_lock(&render->lock);

	shown_us = render->card_us;

	kl_mutex_unlock(&render->lock);

	/* Succeeded: since when it shows. */
	return shown_us;
}

/*
 * Gives the drawing thread the row of tabs to draw along the top of every
 * frame from now on, the page drawn below it (pixels NULL or a size 0:
 * none, and the page is drawn over the whole frame), on the window's thread,
 * the same way as shell_render_overlay.
 */
void
shell_render_strip(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	/* The row's picture. */
	render_picture_give(render, &render->strip, &render->strip_changed, pixels, width, height);
}

/*
 * Gives the drawing thread a picture to draw at the frame's right edge just
 * below the row of tabs from now on, over the page and under the card
 * (pixels NULL or a size 0: none), on the window's thread, the same way as
 * shell_render_overlay.
 */
void
shell_render_bar(
	struct shell_render *render,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	/* Held to the right edge; the drawing thread puts it below the row. */
	kl_mutex_lock(&render->lock);

	render->bar.right = 0;
	render->bar.top = 0;

	kl_mutex_unlock(&render->lock);

	/* The bar's picture. */
	render_picture_give(render, &render->bar, &render->bar_changed, pixels, width, height);
}

/*
 * Places a picture copied over a frame of a size: in its middle, or its
 * top rows below the frame's top (as high as it fits), and across the middle
 * or its right columns left of the frame's right edge, cut to the frame (the
 * part of the picture left of and above the frame's edge when it is larger).
 * A frame without room gets a place of size 0.
 */
void
shell_render_place_overlay(
	const struct shell_overlay *overlay,
	uint32_t width,
	uint32_t height,
	struct kl_rect *place)
{
	/* The picture's size, cut to the frame. */
	place->width = (int)overlay->width;
	place->height = (int)overlay->height;
	if (place->width > (int)width)
		place->width = (int)width;
	if (place->height > (int)height)
		place->height = (int)height;

	/* Across the middle, and in the middle or at its rows from the top. */
	place->x = ((int)width - place->width) / 2;
	place->y = ((int)height - place->height) / 2;
	if (overlay->top >= 0) {
		place->y = overlay->top;
		if (place->y > (int)height - place->height)
			place->y = (int)height - place->height;
	}

	/* One held to the right edge, as far right as it fits. */
	if (overlay->right >= 0) {
		place->x = (int)width - place->width - overlay->right;
		if (place->x < 0)
			place->x = 0;
	}
}

/*
 * Takes the CPU's frame the window's thread shows, on the window's
 * thread: the frame drawn last when a new one was drawn (*fresh 1; the
 * frame shown before goes back to the drawing thread), else the one taken
 * before (*fresh 0).  The frame is the window's until the next call.
 */
struct shell_cpu_frame *
shell_render_cpu_frame(
	struct shell_render *render,
	int *fresh)
{
	struct shell_cpu_frame *frame;
	unsigned shown;

	/* The window's thread reads the state from here on: a later frame wakes it again. */
	portable_atomic_store(&render->told, 0, PORTABLE_RELEASE);

	/* The frame drawn last, swapped with the one shown. */
	kl_mutex_lock(&render->lock);

	*fresh = 0;
	if (render->fresh) {
		shown = render->front;
		render->front = render->ready;
		render->ready = shown;
		render->fresh = 0;
		*fresh = 1;
	}

	/* Takes the frame to draw. */
	frame = &render->frames[render->front];

	kl_mutex_unlock(&render->lock);

	/* Succeeded: the frame to show. */
	return frame;
}

/*
 * Reports how the drawing goes, on the window's thread: how many frames
 * the GPU's way presented and the size of the last.  Returns nonzero when
 * the drawing failed (the window closes).
 */
int
shell_render_status(
	struct shell_render *render,
	unsigned long *shown,
	uint32_t *width,
	uint32_t *height,
	double *drawn,
	uint64_t *shown_us)
{
	int failed;

	/* The window's thread reads the state from here on: a later frame wakes it again. */
	portable_atomic_store(&render->told, 0, PORTABLE_RELEASE);

	/* The counts. */
	kl_mutex_lock(&render->lock);

	*shown = render->shown;
	*width = render->shown_width;
	*height = render->shown_height;
	*drawn = render->shown_drawn;
	*shown_us = render->shown_us;
	failed = render->failed;

	kl_mutex_unlock(&render->lock);

	/* Succeeded: the window's thread knows. */
	return failed;
}

/*
 * Stops the drawing thread and waits for its end, on the window's thread,
 * running the program's pump meanwhile (which takes the application's events:
 * an acknowledgement asked, or a present that needs the window's thread).
 * Nothing when it never started.
 */
void
shell_render_stop(
	struct shell_render *render,
	void (*pump)(void *context),
	void *context)
{
	int ended;

	/* A thread that never started. */
	if (render->thread == NULL)
		return;

	/* The stop, told. */
	kl_mutex_lock(&render->lock);

	render->stop = 1;
	kl_cond_broadcast(&render->changed);

	kl_mutex_unlock(&render->lock);

	/* Its end, the window's events taken between short waits. */
	for (;;) {
		kl_mutex_lock(&render->lock);

		if (!render->ended)
			(void)kl_cond_wait_for(&render->changed, &render->lock, RENDER_STOP_MS);
		ended = render->ended;

		kl_mutex_unlock(&render->lock);
		if (ended)
			break;
		pump(context);
	}

	/* The thread, given back. */
	(void)kl_thread_join(render->thread);
	render->thread = NULL;
}

/*
 * Releases what the drawing thread kept (once it is stopped and the view
 * that woke it is gone).
 */
void
shell_render_close(
	struct shell_render *render)
{
	unsigned index;

	/* Never made. */
	if (!render->made)
		return;

	/* The CPU's frames, and the pictures of the video they still hold. */
	for (index = 0U; index < SHELL_CPU_FRAMES; index++) {
		shell_video_frame_release(&render->frames[index].video);
		free(render->frames[index].pixels);
	}

	/* The pictures copied over the frames. */
	free(render->overlay.pixels);
	free(render->drawn_overlay.pixels);
	free(render->strip.pixels);
	free(render->drawn_strip.pixels);
	free(render->bar.pixels);
	free(render->drawn_bar.pixels);

	/* The condition and the lock, and nothing is held any more. */
	kl_cond_destroy(&render->changed);
	kl_mutex_destroy(&render->lock);
	memset(render, 0, sizeof(*render));
}

/*
 * Asks for the frame to be drawn again (on the window's thread, when the
 * video has a layer that waits for a hole in it).
 */
void
shell_render_redraw(
	struct shell_render *render)
{
	/* The drawing thread told. */
	kl_mutex_lock(&render->lock);

	render->committed = 1;
	kl_cond_broadcast(&render->changed);

	kl_mutex_unlock(&render->lock);
}

/*
 * Gives back the pictures of the video the CPU's frames hold (the drawing
 * thread stopped).
 */
void
shell_render_video_release(
	struct shell_render *render)
{
	unsigned index;

	/* Each frame's layers. */
	for (index = 0U; index < SHELL_CPU_FRAMES; index++)
		shell_video_frame_release(&render->frames[index].video);
}

/*
 * Counts a frame presented for the statistics: how many were presented, how
 * long the oldest frame the view committed since the last present waited
 * for this one (late when it was more than 33 ms), and how many bytes
 * the present copied into the window's shared memory (0 for the GPU's way).
 * For the drawing thread (the GPU's way) and the window's thread (the CPU's).
 */
void
shell_render_presented(
	struct shell_render *render,
	uint64_t copied_bytes)
{
	uint64_t now;
	uint64_t waited;
	unsigned long card;

	/* When the frame was presented. */
	now = kl_clock_us();

	/* The counters, under the lock the view's wake writes the wake's time with. */
	kl_mutex_lock(&render->lock);

	render->presents++;
	render->copy_shm_bytes += copied_bytes;

	/* How long the frame waited, when the view told of one. */
	if (render->wake_us != 0U) {
		waited = 0U;
		if (now > render->wake_us)
			waited = now - render->wake_us;
		if (waited > RENDER_LATE_US)
			render->late++;
		if (waited > render->wait_max_us)
			render->wait_max_us = waited;
	}

	/* The next frame the view commits starts a wait of its own. */
	render->wake_us = 0U;

	/* The card this frame shows: the GPU's images may take no copy of one, and the CPU's frame is the one the window took. */
	card = 0U;
	if (render->present == NULL)
		card = render->frames[render->front].card;
	else if (render->present->copy)
		card = render->drawn_card;

	/* The first frame of the card given last says since when it shows. */
	if (card != 0U && card == render->card && render->card_us == 0U)
		render->card_us = now;

	kl_mutex_unlock(&render->lock);
}

/* The drawing thread: waits for something to draw, draws it, until it is stopped or the drawing fails. */
static void
render_run(
	void *argument)
{
	struct shell_render *render;
	struct render_round round;
	int retry;
	int error;

	/* Draws whenever there is something new to draw. */
	render = argument;
	retry = 0;
	for (;;) {
		render_wait(render, retry, &round);
		if (round.stop)
			break;

		/* The round, with the GPU or the CPU. */
		retry = 0;
		if (render->present != NULL) {
			error = render_gpu(render, &round, &retry);
		} else {
			error = render_cpu(render, &round);
		}

		/* A failure ends the drawing, and the window's thread closes the window. */
		if (error != 0) {
			kl_mutex_lock(&render->lock);

			render->failed = 1;

			kl_mutex_unlock(&render->lock);
			render_tell(render);
			break;
		}
	}

	/* The end, for the window's thread's stop. */
	kl_mutex_lock(&render->lock);

	render->ended = 1;
	kl_cond_broadcast(&render->changed);

	kl_mutex_unlock(&render->lock);
}

/*
 * Waits until there is something to draw (a committed frame, a new size
 * or a configure, with a frame committed) or the stop, and takes it.  With
 * retry, a round that could not draw is tried again without waiting.
 */
static void
render_wait(
	struct shell_render *render,
	int retry,
	struct render_round *round)
{
	uint64_t now;
	int frame;
	int wait;
	int left;
	int due;

	/* The state, once there is work. */
	kl_mutex_lock(&render->lock);

	/* Waits for the stop or the work. */
	frame = 0;
	for (;;) {
		if (render->stop)
			break;
		due = 0;
		if (render->committed || render->sized || render->overlay_changed || render->strip_changed || render->bar_changed || retry)
			due = 1;
		if (!render->has_commit)
			due = 0;
		if (render->configure)
			due = 1;
		frame = due;

		/* A swapchain that could not be made is tried again once its time is up (the page keeps running meanwhile). */
		left = -1;
		if (render->gpu_retry_us != 0U) {
			now = kl_clock_us();
			if (now >= render->gpu_retry_us) {
				due = 1;
				frame = 1;
			} else {
				left = (int)((render->gpu_retry_us - now + 999U) / 1000U);
			}
		}

		/* The video under the window: news from the view. */
		if (render->video_pending && render->has_commit)
			due = 1;
		if (due)
			break;

		/* The GPU's allowance of holes is given back after a while without a layer. */
		wait = -1;
		if (render->present != NULL && render->video != NULL)
			wait = shell_video_gpu_deadline(render->video);
		if (left >= 0 && (wait < 0 || left < wait))
			wait = left;
		if (wait < 0) {
			kl_cond_wait(&render->changed, &render->lock);
			continue;
		}
		if (wait == 0)
			break;
		(void)kl_cond_wait_for(&render->changed, &render->lock, (unsigned)wait);
	}

	/* What the round does: the size, the configure, and nothing new left behind. */
	round->stop = render->stop;
	round->width = render->width;
	round->height = render->height;
	round->configure = render->configure;
	round->serial = render->configure_serial;
	round->has_commit = render->has_commit;
	round->frame = frame;
	render->committed = 0;
	render->sized = 0;
	render->configure = 0;
	render->video_pending = 0;

	kl_mutex_unlock(&render->lock);

	/* The picture over the frames, as it is now. */
	render_take_overlay(render);
}

/*
 * One round with the GPU: the swapchain at the size, the configure
 * acknowledged, and the latest committed frame drawn and presented.
 * *retry asks for another round at once (the compositor gave no image in
 * time, or the swapchain went out of date).  A swapchain that cannot be
 * made for lack of memory is not the end: the window keeps its last frame,
 * the page runs on, and the swapchain is tried again later (render_wait).
 * Returns 0, or 1 after saying why the drawing failed.
 */
static int
render_gpu(
	struct shell_render *render,
	const struct render_round *round,
	int *retry)
{
	struct shell_present *present;
	uint64_t serial;
	VkResult result;
	int remade;
	int need;
	int frame;
	int error;

	/* A window minimized is not drawn; its configure needs no frame, and no swapchain is waited for. */
	present = render->present;
	if (round->width == 0U || round->height == 0U) {
		render->gpu_retry_us = 0U;
		if (round->configure)
			(void)render_ask_ack(render, round->serial);
		return 0;
	}

	/* A swapchain at the size: made when there is none (not before its time is up, unless the window's size changed) or when its size is not the window's. */
	need = present->swapchain == VK_NULL_HANDLE
	    || round->width != present->extent.width || round->height != present->extent.height;
	if (present->swapchain == VK_NULL_HANDLE && round->width == render->gpu_lost_width && round->height == render->gpu_lost_height
	    && kl_clock_us() < render->gpu_retry_us)
		need = 0;
	remade = 0;
	if (need) {
		result = shell_present_resize(present, render->view, round->width, round->height);
		if (result == VK_SUCCESS) {
			render->gpu_retry_us = 0U;
			remade = 1;
		} else if (shell_present_memory_error(result)) {
			render_gpu_lost(render, present, round, result);
		} else {
			fprintf(stderr, "browser: cannot resize: %s failed (%d)\n", present->operation, (int)result);
			return 1;
		}
	}

	/* The configure acknowledged before the first frame of its size; a newer one taken meanwhile is the next round's. */
	if (round->configure) {
		error = render_ask_ack(render, round->serial);
		if (error == EINVAL)
			return 0;

		/* Stopped before the answer: the configure waits for the thread started next. */
		if (error == ECANCELED) {
			render_requeue(render, round->serial);
			return 0;
		}

		/* A failed frame is drawn again. */
		if (error != 0) {
			render_requeue(render, round->serial);
			*retry = 1;
			return 0;
		}
	}

	/* No swapchain: the window keeps its last frame, and the next try is at its time. */
	if (present->swapchain == VK_NULL_HANDLE)
		return 0;

	/* Nothing to draw before the page committed a frame. */
	if (!round->has_commit)
		return 0;

	/* News of the video alone draws no frame (a swapchain just made is drawn into). */
	frame = round->frame || remade;
	if (render->video != NULL && !frame) {
		error = render_video(render, retry);
		return error;
	}

	/* The frame, with the video placed before it is presented. */
	result = shell_present_frame(present, render->view, &render->drawn_strip, &render->drawn_bar, &render->drawn_overlay, render->video,
	    &serial);

	/* The waits for an image are counted whether or not one came, so the statistics hear of them now. */
	kl_mutex_lock(&render->lock);

	render->acquire_wait_us = present->acquire_wait_us;
	render->acquire_wait_max_us = present->acquire_wait_max_us;

	kl_mutex_unlock(&render->lock);

	/* The compositor gave no image back in time: once more (the stop is looked at between). */
	if (result == VK_TIMEOUT || result == VK_NOT_READY) {
		*retry = 1;
		return 0;
	}

	/* A swapchain that no longer fits the window is replaced, and the frame drawn in the next round. */
	if (result == VK_ERROR_OUT_OF_DATE_KHR) {
		result = shell_present_resize(present, render->view, round->width, round->height);
		if (result != VK_SUCCESS && shell_present_memory_error(result)) {
			render_gpu_lost(render, present, round, result);
			return 0;
		}
		if (result != VK_SUCCESS) {
			fprintf(stderr, "browser: cannot resize: %s failed (%d)\n", present->operation, (int)result);
			return 1;
		}

		/* Asks for the frame to be drawn again at the new size. */
		*retry = 1;
		return 0;
	}

	/* A frame that ran out of memory: the swapchain's memory goes back and the swapchain is made again later. */
	if (shell_present_memory_error(result)) {
		shell_present_drop(present, render->view);
		render_gpu_lost(render, present, round, result);
		return 0;
	}

	/* Says what failed. */
	if (result != VK_SUCCESS) {
		fprintf(stderr, "browser: cannot draw a frame: %s failed (%d)\n", present->operation, (int)result);
		return 1;
	}

	/* The page's animation frames run on the present. */
	browser_view_presented(render->view, serial);

	/* The memory lasted for a whole frame: the wait before a swapchain's next try starts over. */
	render_gpu_found(render);

	/* The frame is counted for the statistics, with the time the fences cost. */
	shell_render_presented(render, 0U);

	/* The window's thread hears of the frame (its FRAME line and its text input). */
	kl_mutex_lock(&render->lock);

	render->fence_wait_us = present->fence_wait_us;
	render->fence_scroll_us = present->fence_scroll_us;
	render->fence_scroll_count = present->fence_scroll_count;
	render->fence_still_us = present->fence_still_us;
	render->fence_still_count = present->fence_still_count;
	render->present_copy_bytes = present->copy_bytes;
	render->shown++;
	render->shown_width = present->extent.width;
	render->shown_height = present->extent.height;
	render->shown_drawn = browser_view_drawn_scroll_y(render->view);
	render->shown_us = kl_clock_us();

	kl_mutex_unlock(&render->lock);
	render_tell(render);

	/* The video's news since: the pictures to show, the layers that wait for a hole. */
	if (render->video != NULL)
		return render_video(render, retry);

	/* Succeeded: the frame is in the window. */
	return 0;
}

/*
 * The swapchain could not be made (or was let go) for lack of memory: says
 * why once, and sets when to try again, 100 ms after, doubled each time up
 * to 2 s.  The size it was tried for is kept, so that only a window of
 * another size tries before that time.
 */
static void
render_gpu_lost(
	struct shell_render *render,
	const struct shell_present *present,
	const struct render_round *round,
	VkResult result)
{
	/* The wait before the next try. */
	if (render->gpu_wait_ms == 0U) {
		render->gpu_wait_ms = RENDER_GPU_RETRY_MIN_MS;
	} else {
		render->gpu_wait_ms *= 2U;
		if (render->gpu_wait_ms > RENDER_GPU_RETRY_MAX_MS)
			render->gpu_wait_ms = RENDER_GPU_RETRY_MAX_MS;
	}
	render->gpu_retry_us = kl_clock_us() + (uint64_t)render->gpu_wait_ms * 1000U;
	render->gpu_lost_width = round->width;
	render->gpu_lost_height = round->height;

	/* Why, once until a swapchain is made again. */
	if (!render->gpu_said) {
		render->gpu_said = 1;
		fprintf(stderr, "browser: no swapchain for lack of memory: %s failed (%d): the window keeps its last frame and the swapchain is tried again\n",
		    present->operation, (int)result);
	}
}

/* A frame was presented: the wait and the one line start over (a swapchain alone may have no memory left to draw into it). */
static void
render_gpu_found(
	struct shell_render *render)
{
	/* Nothing waits any more. */
	render->gpu_wait_ms = 0U;
	render->gpu_retry_us = 0U;

	/* The line that said why, answered once. */
	if (render->gpu_said) {
		render->gpu_said = 0;
		fprintf(stderr, "browser: the swapchain is made again\n");
	}
}

/*
 * The video under the window, with the GPU, on the drawing thread: shows what
 * the view has for it.  *retry asks for the frame to be drawn again (a layer
 * waits for its hole, the swapchain was made again, or the window's commit
 * of a place is not awaited).  Returns 0, or 1 after saying why the drawing
 * failed.
 */
static int
render_video(
	struct shell_render *render,
	int *retry)
{
	int redraw;
	int error;

	/* The video's step. */
	redraw = 0;
	error = shell_video_gpu_step(render->video, &redraw);
	if (error != 0)
		return 1;
	if (redraw)
		*retry = 1;

	/* Succeeded. */
	return 0;
}

/*
 * One round with the CPU: the latest committed frame drawn into the
 * drawing thread's frame at the size, which becomes the one drawn last for
 * the window's thread to show.  Returns 0, or 1 after saying why the
 * drawing failed.
 */
static int
render_cpu(
	struct shell_render *render,
	const struct render_round *round)
{
	struct shell_video_frame stolen;
	struct shell_cpu_frame *frame;
	uint32_t top;
	unsigned drawn;
	int older;
	int error;

	/* Nothing to draw before the page committed a frame, nor in a window minimized. */
	if (!round->has_commit)
		return 0;
	if (round->width == 0U || round->height == 0U)
		return 0;

	/* The drawing thread's frame at the size. */
	frame = &render->frames[render->back];
	error = render_frame_fit(frame, round->width, round->height);
	if (error != 0) {
		fprintf(stderr, "browser: cannot draw a frame: %s\n", strerror(error));
		return 1;
	}

	/* The rows the row of tabs takes above the page (none where it would leave the page no rows). */
	top = 0U;
	if (render->drawn_strip.width != 0U && render->drawn_strip.height < frame->height)
		top = render->drawn_strip.height;

	/* The scroll the fingers or a glide have now: this frame is drawn at it. */
	shell_render_scroll_ask(render);

	/* The page's latest committed frame, below them (none yet is no frame). */
	error = browser_view_render_pixels(render->view, frame->pixels + (size_t)top * frame->width, frame->width, frame->height - top,
	    (size_t)frame->width * sizeof(uint32_t));
	if (error == ENOENT)
		return 0;
	if (error != 0) {
		fprintf(stderr, "browser: cannot draw a frame: %s\n", strerror(error));
		return 1;
	}

	/* The scroll the frame was drawn at, and when, for the FRAME line; and the card copied over it below. */
	frame->drawn = browser_view_drawn_scroll_y(render->view);
	frame->drawn_us = kl_clock_us();
	frame->card = render->drawn_card;

	/* The video's layers this frame drew, which the window's thread places as it shows the frame. */
	if (render->video != NULL) {
		render->video->top = (int)top;
		shell_video_cpu_layers(render->video, &frame->video);

		/* A frame that was not shown is replaced by this one: its pictures come along unless this has newer ones. */
		kl_mutex_lock(&render->lock);

		older = render->fresh;
		if (older) {
			stolen = render->frames[render->ready].video;
			render->frames[render->ready].video.count = 0;
		}

		kl_mutex_unlock(&render->lock);
		if (older)
			shell_video_cpu_merge(&stolen, &frame->video);
	}

	/* The row of tabs above the page. */
	if (top != 0U)
		render_strip_blit(&render->drawn_strip, frame);

	/* The bar at the top right, then the picture over them (the question's card), when there are any. */
	render_overlay_blit(&render->drawn_bar, frame);
	render_overlay_blit(&render->drawn_overlay, frame);

	/* The frame becomes the one drawn last; the one it replaces, not shown, is drawn into next. */
	kl_mutex_lock(&render->lock);

	drawn = render->back;
	render->back = render->ready;
	render->ready = drawn;
	render->fresh = 1;

	kl_mutex_unlock(&render->lock);
	render_tell(render);

	/* Succeeded: the window's thread shows it. */
	return 0;
}

/*
 * Asks the window's thread to acknowledge a configure and waits for its
 * answer.  Returns 0 once acknowledged (or acknowledged before),
 * EINVAL when a newer configure was taken meanwhile, ECANCELED when the
 * drawing thread is stopped, or the post's error.
 */
static int
render_ask_ack(
	struct shell_render *render,
	uint32_t serial)
{
	int error;

	/* What is asked. */
	kl_mutex_lock(&render->lock);

	render->ack_serial = serial;
	render->ack_error = 0;
	render->ack_state = RENDER_ACK_ASKED;

	kl_mutex_unlock(&render->lock);

	/* The request, among the window's inputs. */
	error = kl_window_post(render->kui, SHELL_POST_ACK, NULL);
	if (error != 0) {
		kl_mutex_lock(&render->lock);

		render->ack_state = RENDER_ACK_NONE;

		kl_mutex_unlock(&render->lock);
		return error;
	}

	/* The answer, or the stop. */
	kl_mutex_lock(&render->lock);

	/* Waits for the window's thread, looking at the stop between. */
	while (render->ack_state == RENDER_ACK_ASKED && !render->stop)
		(void)kl_cond_wait_for(&render->changed, &render->lock, RENDER_WAIT_MS);
	error = ECANCELED;
	if (render->ack_state == RENDER_ACK_DONE)
		error = render->ack_error;
	render->ack_state = RENDER_ACK_NONE;

	kl_mutex_unlock(&render->lock);

	/* A configure acknowledged before is acknowledged. */
	if (error == EALREADY)
		error = 0;
	if (error != 0)
		return error;

	/* Succeeded: the frames of its size may be presented. */
	return 0;
}

/* Puts back a configure whose acknowledgement could not be asked for, unless a newer one came. */
static void
render_requeue(
	struct shell_render *render,
	uint32_t serial)
{
	/* The configure, waiting again. */
	kl_mutex_lock(&render->lock);

	if (!render->configure) {
		render->configure = 1;
		render->configure_serial = serial;
	}

	kl_mutex_unlock(&render->lock);
}

/* Wakes the window's thread, once for a run of frames (it clears told before it reads the state). */
static void
render_tell(
	struct shell_render *render)
{
	int told;

	/* Already told and not yet read. */
	told = portable_atomic_exchange(&render->told, 1, PORTABLE_ACQ_REL);
	if (told)
		return;

	/* The window's thread's wake. */
	render->wake(render->wake_context);
}

/* Makes a CPU's frame's memory the size; 0, or ENOMEM. */
static int
render_frame_fit(
	struct shell_cpu_frame *frame,
	uint32_t width,
	uint32_t height)
{
	uint32_t *pixels;
	size_t count;

	/* The size it has already. */
	if (frame->pixels != NULL && frame->width == width && frame->height == height)
		return 0;

	/* Memory for the new size (a size too large to count is refused). */
	if ((size_t)width > SIZE_MAX / (size_t)height / sizeof(uint32_t))
		return ENOMEM;
	count = (size_t)width * (size_t)height;
	pixels = calloc(count, sizeof(uint32_t));
	if (pixels == NULL)
		return ENOMEM;

	/* The new memory replaces the old. */
	free(frame->pixels);
	frame->pixels = pixels;
	frame->width = width;
	frame->height = height;

	/* Succeeded: the frame is the size. */
	return 0;
}

/* Takes the window's pictures over the frames into the drawing thread's own copies, when they changed. */
static void
render_take_overlay(
	struct shell_render *render)
{
	/* The card, the row and the bar, copied under the lock. */
	kl_mutex_lock(&render->lock);

	render_picture_take(&render->drawn_overlay, &render->overlay, &render->overlay_changed);
	render->drawn_card = 0U;
	if (render->drawn_overlay.width != 0U && render->drawn_overlay.top == SHELL_OVERLAY_MIDDLE)
		render->drawn_card = render->card;
	render_picture_take(&render->drawn_strip, &render->strip, &render->strip_changed);
	render_picture_take(&render->drawn_bar, &render->bar, &render->bar_changed);

	kl_mutex_unlock(&render->lock);

	/* The bar is just below the row of tabs, whose height the window's thread need not know. */
	render->drawn_bar.top = 0;
	if (render->drawn_strip.width != 0U)
		render->drawn_bar.top = (int)render->drawn_strip.height;
}

/* Copies a picture of the window's into the drawing thread's own, when it changed (under the lock). */
static void
render_picture_take(
	struct shell_overlay *mine,
	const struct shell_overlay *theirs,
	int *changed)
{
	int error;

	/* The same picture as before. */
	if (!*changed)
		return;
	mine->top = theirs->top;
	mine->right = theirs->right;

	/* Taken. */
	*changed = 0;

	/* Its memory and its words; memory that ran out leaves no picture. */
	error = render_overlay_fit(mine, theirs->width, theirs->height);
	if (error != 0) {
		mine->width = 0U;
		return;
	}

	/* Its pixels, where it has any. */
	if (mine->width != 0U)
		memcpy(mine->pixels, theirs->pixels, (size_t)mine->width * (size_t)mine->height * sizeof(uint32_t));
}

/* Copies a picture for the drawing thread and tells it, on the window's thread. */
static void
render_picture_give(
	struct shell_render *render,
	struct shell_overlay *picture,
	int *changed,
	const uint32_t *pixels,
	uint32_t width,
	uint32_t height)
{
	int error;

	/* None is a size 0. */
	if (pixels == NULL || width == 0U || height == 0U) {
		width = 0U;
		height = 0U;
	}

	/* The picture, copied under the lock, and the drawing thread told. */
	kl_mutex_lock(&render->lock);

	error = render_overlay_fit(picture, width, height);
	if (error == 0) {
		if (width != 0U)
			memcpy(picture->pixels, pixels, (size_t)width * (size_t)height * sizeof(uint32_t));

		/* The drawing thread has a new picture. */
		*changed = 1;
		kl_cond_broadcast(&render->changed);
	}

	kl_mutex_unlock(&render->lock);

	/* Memory that ran out. */
	if (error != 0) {
		printf("ZBROWSER ERROR overlay error=%d\n", error);
		fflush(stdout);
	}
}

/* Makes a picture's memory hold a size (0: none, the memory kept); 0, or ENOMEM. */
static int
render_overlay_fit(
	struct shell_overlay *overlay,
	uint32_t width,
	uint32_t height)
{
	uint32_t *pixels;
	size_t count;

	/* None. */
	overlay->width = 0U;
	overlay->height = 0U;
	if (width == 0U || height == 0U)
		return 0;

	/* Memory for more words when it holds too few (a size too large to count is refused). */
	if ((size_t)width > SIZE_MAX / (size_t)height / sizeof(uint32_t))
		return ENOMEM;
	count = (size_t)width * (size_t)height;
	if (count > overlay->capacity) {
		pixels = realloc(overlay->pixels, count * sizeof(uint32_t));
		if (pixels == NULL)
			return ENOMEM;
		overlay->pixels = pixels;
		overlay->capacity = count;
	}

	/* Succeeded: the memory holds the size. */
	overlay->width = width;
	overlay->height = height;
	return 0;
}

/* Copies a picture over a CPU's frame, where it goes. */
static void
render_overlay_blit(
	const struct shell_overlay *overlay,
	struct shell_cpu_frame *frame)
{
	struct kl_rect place;
	int row;

	/* No picture, or no room. */
	if (overlay->width == 0U)
		return;
	shell_render_place_overlay(overlay, frame->width, frame->height, &place);

	/* Each row of the picture that fits. */
	for (row = 0; row < place.height; row++) {
		memcpy(frame->pixels + (size_t)(place.y + row) * frame->width + (size_t)place.x,
		    overlay->pixels + (size_t)row * overlay->width, (size_t)place.width * sizeof(uint32_t));
	}
}

/*
 * Copies the row of tabs over the top rows of a CPU's frame.  A row
 * narrower than the frame (one not drawn again yet after a resize) is
 * carried on with each line's last word.
 */
static void
render_strip_blit(
	const struct shell_overlay *strip,
	struct shell_cpu_frame *frame)
{
	uint32_t *line;
	uint32_t width;
	uint32_t row;
	uint32_t column;

	/* The part of the row's width that the frame has. */
	width = strip->width;
	if (width > frame->width)
		width = frame->width;

	/* Each line of it. */
	for (row = 0U; row < strip->height && row < frame->height; row++) {
		line = frame->pixels + (size_t)row * frame->width;
		memcpy(line, strip->pixels + (size_t)row * strip->width, (size_t)width * sizeof(uint32_t));
		for (column = width; column < frame->width; column++)
			line[column] = line[width - 1U];
	}
}
