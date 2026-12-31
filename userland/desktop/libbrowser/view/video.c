/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The board of a view's video layers, and the program's calls that read it
 * (browser_view_set_video_caps, _set_video_wake, _video_allow,
 * _video_layers, _video_next, browser_video_picture_*).
 *
 * A video the GPU decodes is not drawn into the page's frame: the page's
 * media post each picture they take from the engine to a layer of the
 * board (view_video_post), the frame's display list has a hole where the
 * layer's video is, and the drawing thread hands the program the picture
 * with the place of the hole to show under the window.  A layer keeps two
 * pictures: pending, the newest the page posted and the drawing thread did
 * not take yet, and last, the one it took last (which the program still
 * shows).  The pictures are counted (struct browser_video_picture), so
 * the page's thread, the drawing thread and the program's video each hold
 * the references they need and the last one gives the engine's picture
 * back.
 *
 * Which thread touches what: the pages' threads (the view's page's, and
 * the threads of its frames of other agents, each for the layers its page
 * made) post, retire, claim and read the caps; the program sets the caps and the wake from any thread;
 * the drawing thread alone opens and closes the renderer's state, allows
 * holes, and reads the layers and the next picture.  One lock guards the
 * layers, the caps, the wake and the allowance; the wake and the release
 * of a picture are always called outside it.
 *
 * A picture in the CPU's memory goes to a slot of the layer's in a table of
 * its own (struct video_cpu): the presenter's thread posts the newest, the
 * drawing thread takes it when it draws, scales it to the size the item is
 * drawn at (a bitmap it keeps with the picture and draws again only when
 * either changed) and hands that to the renderer, or hands the renderer the
 * picture's planes to draw them itself; the bitmap of a picture that was not
 * asked for in two drawings in a row is let go.  A layer takes the newest
 * picture once in a drawing, so that one drawing shows one picture however
 * often the renderer asks.  The posting side's
 * fields are guarded by the lock; the rest of a slot is the drawing
 * thread's alone, and only the drawing thread moves the slots (it drops
 * the ended ones when it opens a drawing), so that a slot it holds stays
 * where it is while it draws.  The picture the drawing thread took is
 * also read by the page's thread, which borrows a reference to it under
 * the lock (view_video_cpu_hold); it is written under the lock only.
 */

#include "view/video.h"
#include "base/os-time.h"
#include "base/thread.h"
#include "image/image.h"

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The most layers the board keeps at once (a video that has a picture, or is still shown, and has not ended). */
#define VIDEO_LAYERS		8U

/* The longest a take waits for its due time (milliseconds); a table without a due time waits for a wake alone. */
#define VIDEO_SOURCE_WAIT_MS	1000U

/* The most pictures one call lets go of after it drops its lock (a layer's two, for each layer). */
#define VIDEO_GARBAGE		(VIDEO_LAYERS * 2U + 2U)

/*
 * A decoded picture the GPU holds: the engine's frame (freed with the last
 * reference), what the system says of its image (the descriptor, the
 * scanout capability and the image's description), and the count of the
 * references to it.
 */
struct browser_video_picture {
	unsigned refs;
	struct media_frame *frame;
	struct media_gpu_picture gpu;
	struct media_gpu_scanout scanout;
	struct media_gpu_description image;
};

/*
 * One layer of the board: its number, the newest picture posted and not
 * taken, the picture taken last, whether the page ended it, whether the
 * frame drawn last had a hole for it (placed) and where, whether the
 * drawing thread was told that a picture waits for a hole (asked), and
 * whether a drawing had nothing to show for it as holes could not be made
 * (missed: a video that stands still posts no picture that would ask).
 */
struct video_layer {
	uint32_t id;
	struct browser_video_picture *pending;
	struct browser_video_picture *last;
	int retired;
	int placed;
	int asked;
	int missed;
	int32_t x;
	int32_t y;
	uint32_t width;
	uint32_t height;
	double src_x;
	double src_y;
	double src_width;
	double src_height;
};

/*
 * One layer's pictures in the CPU's memory: its number, the newest picture
 * posted and not taken, how many were posted and the video's own size in
 * the newest, whether the page ended the layer, whether a picture the GPU
 * holds was posted to the layer after the newest (passed) and whether one
 * such was shown, so that the newest is older than what was on the screen
 * and is not drawn any more (outdated; these are guarded by the
 * lock); and the drawing thread's own: the picture it took (written under
 * the lock, which the page's thread reads to borrow it), which posting that
 * was, the scaler and the bitmap it scaled the picture into, which
 * posting the bitmap shows, the drawing that last looked for a newer
 * picture (looked), the serial the taken picture has for the renderers
 * (serial) and the drawing that last asked for its bitmap (pictured).
 * absent (under the lock) is the drawing that found no picture here, or
 * made this slot: that drawing keeps answering none, so that it never shows
 * none and then a picture.
 */
struct video_cpu {
	uint32_t id;
	struct media_frame *pending;
	uint64_t posted;
	int width;
	int height;
	int retired;
	int passed;
	int outdated;
	struct media_frame *frame;
	uint64_t taken;
	struct media_scaler *scaler;
	struct img_bitmap bitmap;
	uint64_t scaled;
	uint64_t looked;
	uint64_t serial;
	uint64_t pictured;
	uint64_t absent;
};

/*
 * One engine of the presenter's table: what the page registered it with, the
 * time (monotonic nanoseconds) its next picture is due at, whether it has
 * one (a picture or a wake is awaited otherwise), whether the presenter
 * is taking from it now, and whether the page is removing it (it is not
 * claimed again, so that the removal gets its turn).  What the presenter
 * did that the page follows its route by is kept as events (view_video_source_events),
 * and live is 1 while a picture the GPU holds is posted to the layer and
 * the layer has not ended since.
 */
struct video_source {
	struct media_engine *engine;
	uint32_t layer;
	int route;
	int width;
	int height;
	uint64_t due_ns;
	int due_valid;
	int busy;
	int removing;
	int live;
	unsigned events;
};

/*
 * The pictures a call has let go of while it held the lock, released when
 * the lock is let go (a release can free the engine's picture).
 */
struct video_garbage {
	struct browser_video_picture *items[VIDEO_GARBAGE];
	size_t count;
};

/*
 * A view's board.  The layers, the presenter's table and the first fields are guarded by lock;
 * the drawing thread's own (scene_serial, ready, holes, hole_count and
 * holes_valid) only by being the drawing thread.  The counters are changed
 * atomically.
 */
struct view_video {
	struct wb_mutex lock;
	int has_caps;
	struct browser_video_caps caps;
	browser_wake wake;
	void *wake_context;
	int allow;
	uint32_t next_id;
	uint32_t owner;
	struct video_layer layers[VIDEO_LAYERS];
	size_t count;
	struct video_cpu cpus[VIDEO_LAYERS];
	size_t cpu_count;
	void (*redraw)(void *context);
	void *redraw_context;
	uint64_t scene_serial;
	/* The number of the drawing being made (view_video_state_open counts them from 1). */
	uint64_t drawing;
	uint32_t ready[VIDEO_LAYERS];
	struct paint_video_layer holes[VIDEO_LAYERS];
	size_t hole_count;
	int holes_valid;
	struct view_video_counts counts;
	struct video_source sources[VIEW_VIDEO_SOURCES];
	size_t source_count;
	int source_kick;
	int source_ended;
	struct wb_cond source_wake;
	struct wb_cond source_idle;
};

/*
 * What a video that no picture has come for is drawn as: a picture with no pixels, so that what is behind the video
 * shows (its box's background, or a thumbnail the page has there).  It never changes.
 */
static const struct img_bitmap video_nothing;

static struct video_layer *video_find(struct view_video *video, uint32_t id);
static struct video_layer *video_add(struct view_video *video, uint32_t id);
static void video_remove(struct view_video *video, struct video_layer *layer, struct video_garbage *garbage);
static void video_discard(struct video_garbage *garbage, struct browser_video_picture *picture);
static void video_empty(struct video_garbage *garbage);
static void video_call_wake(struct view_video *video);
static void video_set_last(struct view_video *video, struct video_layer *layer, struct browser_video_picture *picture, struct video_garbage *garbage);
static struct video_source *video_source_find(struct view_video *video, struct media_engine *engine);
static struct video_cpu *video_cpu_find(struct view_video *video, uint32_t id);
static void video_cpu_release(struct video_cpu *cpu);
static void video_cpu_take(struct view_video *video, struct video_cpu *cpu, struct media_frame **old);

/*
 * Makes the board of a view, with no layer and no caps.
 */
int
view_video_create(
	struct view_video **video)
{
	struct view_video *made;
	int error;

	/* The board, empty. */
	*video = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	error = wb_mutex_init(&made->lock);
	if (error == 0)
		error = wb_cond_init(&made->source_wake);
	if (error == 0)
		error = wb_cond_init(&made->source_idle);
	if (error != 0) {
		wb_cond_destroy(&made->source_idle);
		wb_cond_destroy(&made->source_wake);
		wb_mutex_destroy(&made->lock);
		free(made);
		return error;
	}

	/* The first layer is number 1: 0 is no layer. */
	made->next_id = 1U;

	/* No presenter runs yet: no engine is registered until one starts (view_presenter_start). */
	made->source_ended = 1;

	/* Succeeded: the board. */
	*video = made;
	return 0;
}

/*
 * Ends a board: the pictures its layers still hold are let go.  The page's
 * media and the drawing thread no longer use it.
 */
void
view_video_destroy(
	struct view_video *video)
{
	struct video_garbage garbage;
	size_t index;

	/* Nothing to end. */
	if (video == NULL)
		return;

	/* Each layer's pictures. */
	garbage.count = 0;
	for (index = 0; index < video->count; index++) {
		video_discard(&garbage, video->layers[index].pending);
		video_discard(&garbage, video->layers[index].last);
		video->layers[index].pending = NULL;
		video->layers[index].last = NULL;
	}
	video->count = 0;
	video_empty(&garbage);

	/* Each layer's pictures in the CPU's memory. */
	for (index = 0; index < video->cpu_count; index++)
		video_cpu_release(&video->cpus[index]);
	video->cpu_count = 0;

	/* The board. */
	wb_cond_destroy(&video->source_idle);
	wb_cond_destroy(&video->source_wake);
	wb_mutex_destroy(&video->lock);
	free(video);
}

/*
 * Makes the number of a layer, which no other layer of the view has.
 */
uint32_t
view_video_layer_new(
	struct view_video *video)
{
	uint32_t id;

	/* The next number (it only grows). */
	wb_mutex_lock(&video->lock);

	id = video->next_id++;

	wb_mutex_unlock(&video->lock);
	return id;
}

/*
 * Tells what the program can show of a video of a width and height (zero
 * or less while the size is not known): VIEW_VIDEO_CAPS_*.  A video wider
 * or higher than the largest the program told it can show has none: its
 * pictures would only be composed, and the GPU's memory they are held in is
 * taken for nothing.  A largest of zero is one the program did not tell.
 */
int
view_video_caps(
	struct view_video *video,
	int width,
	int height)
{
	int caps;

	/* The caps as the program last told them. */
	wb_mutex_lock(&video->lock);

	caps = VIEW_VIDEO_CAPS_NONE;
	if (video->has_caps) {
		caps = VIEW_VIDEO_CAPS_OTHER;
		if ((video->caps.formats & BROWSER_VIDEO_NV12) != 0U && (video->caps.flags & BROWSER_VIDEO_BELOW) != 0U)
			caps = VIEW_VIDEO_CAPS_NV12_BELOW;

		/* A video larger than what can be shown. */
		if (width > 0 && video->caps.max_src_width != 0U && (uint32_t)width > video->caps.max_src_width)
			caps = VIEW_VIDEO_CAPS_NONE;
		if (height > 0 && video->caps.max_src_height != 0U && (uint32_t)height > video->caps.max_src_height)
			caps = VIEW_VIDEO_CAPS_NONE;
	}

	wb_mutex_unlock(&video->lock);
	return caps;
}

/*
 * Lets a layer be the view's one layer: 1 when it is (or becomes) the
 * owner, 0 when another layer is.
 */
int
view_video_claim(
	struct view_video *video,
	uint32_t layer)
{
	int claimed;

	/* One layer at a time. */
	wb_mutex_lock(&video->lock);

	claimed = 0;
	if (video->owner == 0U || video->owner == layer) {
		video->owner = layer;
		claimed = 1;
	}

	wb_mutex_unlock(&video->lock);
	return claimed;
}

/*
 * Lets go of the claim of a layer that has it.
 */
void
view_video_unclaim(
	struct view_video *video,
	uint32_t layer)
{
	/* Only the owner gives it up. */
	wb_mutex_lock(&video->lock);

	if (video->owner == layer)
		video->owner = 0U;

	wb_mutex_unlock(&video->lock);
}

/*
 * Wraps a picture the engine gave (taken from it, the GPU's) in a counted
 * picture with a reference for the caller, asking the system for what the
 * program needs to import its image: the descriptor, the scanout
 * capability and the description.  Returns NULL, the frame still the
 * caller's, when the picture is not one a layer can show.
 */
struct browser_video_picture *
view_video_picture_new(
	struct media_frame *frame)
{
	struct browser_video_picture *picture;

	/* The record, then what the system says of the image. */
	picture = calloc(1, sizeof(*picture));
	if (picture == NULL)
		return NULL;
	if (media_frame_gpu(frame, &picture->gpu) != 0 ||
	    media_frame_gpu_scanout(frame, &picture->scanout) != 0 ||
	    media_frame_gpu_scanout_image(frame, &picture->image) != 0 ||
	    picture->scanout.scanout_fd < 0) {
		free(picture);
		return NULL;
	}

	/* A turned picture is not shown in a layer: the compositor would show its samples as they are stored. */
	if (picture->gpu.turn != 0U) {
		free(picture);
		return NULL;
	}

	/* The frame is the picture's from now on. */
	picture->frame = frame;
	picture->refs = 1U;
	return picture;
}

/*
 * Posts a picture to a layer for the drawing thread (the caller's
 * reference is the board's from now on): the one posted and not taken
 * before is let go.  A layer that ended takes nothing.
 */
void
view_video_post(
	struct view_video *video,
	uint32_t layer,
	struct browser_video_picture *picture)
{
	struct video_garbage garbage;
	struct video_layer *found;
	struct video_cpu *cpu;

	/* The layer, made at its first picture. */
	garbage.count = 0;
	wb_mutex_lock(&video->lock);

	found = video_find(video, layer);
	if (found == NULL)
		found = video_add(video, layer);

	/* A layer that cannot be had or has ended gives the picture back. */
	if (found == NULL || found->retired) {
		video_discard(&garbage, picture);
	} else {
		/* The picture before it that nobody took is replaced. */
		if (found->pending != NULL) {
			video_discard(&garbage, found->pending);
			portable_atomic_fetch_add(&video->counts.replaced, 1, PORTABLE_RELAXED);
		}
		found->pending = picture;
		portable_atomic_fetch_add(&video->counts.posted, 1, PORTABLE_RELAXED);

		/* It comes after the newest picture in the CPU's memory. */
		cpu = video_cpu_find(video, layer);
		if (cpu != NULL)
			cpu->passed = 1;
	}

	wb_mutex_unlock(&video->lock);

	/* What was let go, and the drawing thread's call. */
	video_empty(&garbage);
	video_call_wake(video);
}

/*
 * Ends a layer's side of the pictures the GPU holds, under the lock: the
 * claim goes, what the layer waits with is let go (into the garbage), and
 * the layer is removed when it was never shown (a shown one goes when it
 * was told hidden).
 */
static void
video_layer_retire(
	struct view_video *video,
	uint32_t layer,
	struct video_garbage *garbage)
{
	struct video_layer *found;

	if (video->owner == layer)
		video->owner = 0U;
	found = video_find(video, layer);
	if (found != NULL) {
		found->retired = 1;
		video_discard(garbage, found->pending);
		found->pending = NULL;

		/* One that was never shown goes now; a shown one goes when it was told hidden. */
		if (!found->placed)
			video_remove(video, found, garbage);
	}
}

/*
 * Ends a layer: what it waits with is let go, and a layer the last frame
 * showed is reported as hidden by the next browser_view_video_layers.
 */
void
view_video_retire(
	struct view_video *video,
	uint32_t layer)
{
	struct video_garbage garbage;
	struct video_cpu *cpu;
	struct media_frame *dropped;

	/* The layer, when it was ever posted to. */
	garbage.count = 0;
	dropped = NULL;
	wb_mutex_lock(&video->lock);

	/* Its pictures in the CPU's memory end too (the drawing thread drops the slot when it opens its next drawing). */
	cpu = video_cpu_find(video, layer);
	if (cpu != NULL) {
		cpu->retired = 1;
		dropped = cpu->pending;
		cpu->pending = NULL;
	}
	video_layer_retire(video, layer, &garbage);

	wb_mutex_unlock(&video->lock);

	/* What was let go, and the drawing thread's call. */
	video_empty(&garbage);
	media_frame_free(&dropped);
	video_call_wake(video);
}

/*
 * Ends only a layer's side of the pictures the GPU holds: the pictures in
 * the CPU's memory go on, which is what a layer given up for the CPU's
 * pictures leaves to show them.  Of a video whose engine ended the last of
 * them stays shown, unless the layer showed a later one the GPU held: then
 * nothing is drawn.
 */
void
view_video_layer_release(
	struct view_video *video,
	uint32_t layer)
{
	struct video_garbage garbage;

	/* The layer, when it was ever posted to. */
	garbage.count = 0;
	wb_mutex_lock(&video->lock);

	video_layer_retire(video, layer, &garbage);

	wb_mutex_unlock(&video->lock);

	/* What was let go, and the drawing thread's call. */
	video_empty(&garbage);
	video_call_wake(video);
}

/*
 * Keeps the numbers of the engine's pictures the GPU holds, for the
 * counters.
 */
void
view_video_gauges(
	struct view_video *video,
	unsigned hold,
	uint64_t waits,
	int readback)
{
	/* The latest values, read without a lock. */
	portable_atomic_store(&video->counts.gpu_hold, (int64_t)hold, PORTABLE_RELAXED);
	portable_atomic_store(&video->counts.gpu_waits, (int64_t)waits, PORTABLE_RELAXED);
	portable_atomic_store(&video->counts.gpu_readback, (int64_t)readback, PORTABLE_RELAXED);
}

/*
 * Counts a layer's start, end or refusal (VIEW_VIDEO_COUNT_*).
 */
void
view_video_count(
	struct view_video *video,
	int what)
{
	/* The counter of the event. */
	if (what == VIEW_VIDEO_COUNT_PROMOTION)
		portable_atomic_fetch_add(&video->counts.promotions, 1, PORTABLE_RELAXED);
	else if (what == VIEW_VIDEO_COUNT_DEMOTION)
		portable_atomic_fetch_add(&video->counts.demotions, 1, PORTABLE_RELAXED);
	else if (what == VIEW_VIDEO_COUNT_REFUSED)
		portable_atomic_fetch_add(&video->counts.refused, 1, PORTABLE_RELAXED);
	else if (what == VIEW_VIDEO_COUNT_PRESENTED)
		portable_atomic_fetch_add(&video->counts.presented, 1, PORTABLE_RELAXED);
	else if (what == VIEW_VIDEO_COUNT_UNWANTED)
		portable_atomic_fetch_add(&video->counts.unwanted, 1, PORTABLE_RELAXED);
}

/*
 * Reads the board's counters.
 */
void
view_video_counts(
	const struct view_video *video,
	struct view_video_counts *counts)
{
	/* Each is read on its own, without a lock. */
	counts->layer_frames = portable_atomic_load(&video->counts.layer_frames, PORTABLE_RELAXED);
	counts->posted = portable_atomic_load(&video->counts.posted, PORTABLE_RELAXED);
	counts->replaced = portable_atomic_load(&video->counts.replaced, PORTABLE_RELAXED);
	counts->promotions = portable_atomic_load(&video->counts.promotions, PORTABLE_RELAXED);
	counts->demotions = portable_atomic_load(&video->counts.demotions, PORTABLE_RELAXED);
	counts->refused = portable_atomic_load(&video->counts.refused, PORTABLE_RELAXED);
	counts->gpu_hold = portable_atomic_load(&video->counts.gpu_hold, PORTABLE_RELAXED);
	counts->gpu_waits = portable_atomic_load(&video->counts.gpu_waits, PORTABLE_RELAXED);
	counts->gpu_readback = portable_atomic_load(&video->counts.gpu_readback, PORTABLE_RELAXED);
	counts->presented = portable_atomic_load(&video->counts.presented, PORTABLE_RELAXED);
	counts->unwanted = portable_atomic_load(&video->counts.unwanted, PORTABLE_RELAXED);
	counts->cpu_posted = portable_atomic_load(&video->counts.cpu_posted, PORTABLE_RELAXED);
	counts->cpu_replaced = portable_atomic_load(&video->counts.cpu_replaced, PORTABLE_RELAXED);
	counts->cpu_scaled = portable_atomic_load(&video->counts.cpu_scaled, PORTABLE_RELAXED);
}

/*
 * Gives a layer its newest picture in the CPU's memory, for the drawing
 * thread (the program is asked to draw again).  Returns 0 with the picture
 * the board's from now on (the one before it that was not drawn is let
 * go), ENOSPC when the board has no room for another layer, or ECANCELED
 * for a layer that ended; the picture is the caller's still then.
 */
int
view_video_cpu_post(
	struct view_video *video,
	uint32_t layer,
	struct media_frame *frame)
{
	struct video_cpu *cpu;
	struct media_frame *replaced;
	void (*redraw)(void *context);
	void *context;
	int width;
	int height;
	int error;

	/* The video's own size, read before the picture is handed over. */
	media_frame_size(frame, &width, &height);

	/* The layer's slot, made at its first picture. */
	replaced = NULL;
	redraw = NULL;
	context = NULL;
	error = 0;
	wb_mutex_lock(&video->lock);

	cpu = video_cpu_find(video, layer);
	if (cpu == NULL) {
		if (video->cpu_count >= VIDEO_LAYERS) {
			error = ENOSPC;
		} else {
			cpu = &video->cpus[video->cpu_count++];
			memset(cpu, 0, sizeof(*cpu));
			cpu->id = layer;
			cpu->absent = video->drawing;
		}
	}
	if (error == 0 && cpu->retired)
		error = ECANCELED;

	/* The newest picture replaces the one that nobody drew. */
	if (error == 0) {
		replaced = cpu->pending;
		cpu->pending = frame;
		cpu->posted++;
		cpu->passed = 0;
		cpu->outdated = 0;
		cpu->width = width;
		cpu->height = height;
		redraw = video->redraw;
		context = video->redraw_context;
	}

	wb_mutex_unlock(&video->lock);
	if (error != 0)
		return error;

	/* What was replaced goes, and the program draws again (with nothing held). */
	if (replaced != NULL) {
		media_frame_free(&replaced);
		portable_atomic_fetch_add(&video->counts.cpu_replaced, 1, PORTABLE_RELAXED);
	}
	portable_atomic_fetch_add(&video->counts.cpu_posted, 1, PORTABLE_RELAXED);
	if (redraw != NULL)
		redraw(context);
	return 0;
}

/*
 * Tells whether a layer has had a picture in the CPU's memory posted and
 * not ended: 1 with the video's own size in the newest and how many were
 * posted, or 0.
 */
int
view_video_cpu_info(
	struct view_video *video,
	uint32_t layer,
	int *width,
	int *height,
	uint64_t *posted)
{
	struct video_cpu *cpu;
	int found;

	/* The slot. */
	found = 0;
	wb_mutex_lock(&video->lock);

	cpu = video_cpu_find(video, layer);
	if (cpu != NULL && !cpu->retired && cpu->posted != 0U) {
		found = 1;
		*width = cpu->width;
		*height = cpu->height;
		*posted = cpu->posted;
	}

	wb_mutex_unlock(&video->lock);
	return found;
}

/*
 * Lends the page's thread the newest picture in the CPU's memory a layer has (the one posted and not drawn yet, else the
 * one the drawing thread took last): 1 with *frame a reference of the caller's (freed with media_frame_free, on any
 * thread) and *serial the number of the posting it came with, or 0 when the layer has none or ended.
 */
int
view_video_cpu_hold(
	struct view_video *video,
	uint32_t layer,
	struct media_frame **frame,
	uint64_t *serial)
{
	struct video_cpu *cpu;
	int found;

	/* The slot, and a reference to the newest picture in it. */
	found = 0;
	wb_mutex_lock(&video->lock);

	cpu = video_cpu_find(video, layer);
	if (cpu != NULL && !cpu->retired) {
		if (cpu->pending != NULL) {
			*frame = media_frame_retain(cpu->pending);
			*serial = cpu->posted;
			found = 1;
		} else if (cpu->frame != NULL) {
			*frame = media_frame_retain(cpu->frame);
			*serial = cpu->taken;
			found = 1;
		}
	}

	wb_mutex_unlock(&video->lock);
	return found;
}

/*
 * Gives the board the call that asks the program to draw again when a
 * picture in the CPU's memory came (NULL for none).
 */
void
view_video_set_redraw(
	struct view_video *video,
	void (*redraw)(void *context),
	void *context)
{
	/* The call and its context, together. */
	wb_mutex_lock(&video->lock);

	video->redraw = redraw;
	video->redraw_context = context;

	wb_mutex_unlock(&video->lock);
}

/*
 * The drawing thread's picture of a layer at a size (the renderers ask for
 * it through the drawing's state): the newest picture posted is taken,
 * and scaled into the layer's bitmap when it or the size is not the one the
 * bitmap shows (a bitmap with a serial of its own, so that the GPU takes it
 * anew).  A layer no picture of any kind is posted to gives one without
 * pixels, which draws nothing.  NULL when only the GPU holds its picture or
 * the layer has shown a later one the GPU holds (a drawing without a hole
 * for the layer does not go back to the one before it), or the scaling
 * failed.
 */
const struct img_bitmap *
view_video_cpu_picture(
	void *context,
	uint32_t layer,
	int width,
	int height)
{
	struct view_video *video;
	struct video_cpu *cpu;
	struct video_layer *found;
	struct media_frame *old;
	int error;
	int posted;

	/* The slot, and the newest picture posted in place of the one taken before. */
	video = context;
	old = NULL;
	wb_mutex_lock(&video->lock);

	cpu = video_cpu_find(video, layer);
	if (cpu != NULL && cpu->outdated)
		cpu->absent = video->drawing;
	if (cpu == NULL || cpu->retired || cpu->absent == video->drawing) {
		found = video_find(video, layer);
		posted = found != NULL && !found->retired;
		if (posted && (!video->allow || !video->has_caps))
			found->missed = 1;
		wb_mutex_unlock(&video->lock);
		return posted ? NULL : &video_nothing;
	}
	video_cpu_take(video, cpu, &old);
	cpu->pictured = video->drawing;

	wb_mutex_unlock(&video->lock);

	/* The one before goes, with nothing held. */
	media_frame_free(&old);
	if (cpu->frame == NULL || width <= 0 || height <= 0)
		return NULL;

	/* A bitmap of the size asked for. */
	if (cpu->bitmap.pixels == NULL || cpu->bitmap.width != width || cpu->bitmap.height != height) {
		img_bitmap_release(&cpu->bitmap);
		error = img_bitmap_create(&cpu->bitmap, width, height);
		if (error != 0)
			return NULL;
		cpu->scaled = 0U;
	}

	/* The picture scaled into it, once for each picture. */
	if (cpu->scaled != cpu->taken) {
		error = media_frame_scale(cpu->frame, &cpu->scaler, cpu->bitmap.pixels, (size_t)width * sizeof(uint32_t), width, height);
		if (error != 0)
			return NULL;
		img_bitmap_renew(&cpu->bitmap);
		cpu->scaled = cpu->taken;
		portable_atomic_fetch_add(&video->counts.cpu_scaled, 1, PORTABLE_RELAXED);
	}
	return &cpu->bitmap;
}

/*
 * The drawing thread's planes of a layer's picture (the renderers ask for
 * them through the drawing's state), from the same newest picture as
 * view_video_cpu_picture takes.  A bitmap that neither this drawing nor the
 * one before asked for is let go, so that a picture drawn from its planes
 * does not keep one.  0 for a layer with no picture in the CPU's memory,
 * one that ended or shows a later one the GPU holds, and a picture without
 * planes: the renderer then asks view_video_cpu_picture.
 */
int
view_video_cpu_planes(
	void *context,
	uint32_t layer,
	struct paint_video_planes *planes)
{
	struct view_video *video;
	struct video_cpu *cpu;
	struct media_frame *old;
	struct media_frame_planes found;
	uint64_t drawing;
	int error;

	/* The slot, and the newest picture posted in place of the one taken before. */
	video = context;
	old = NULL;
	wb_mutex_lock(&video->lock);

	cpu = video_cpu_find(video, layer);
	if (cpu != NULL && cpu->outdated)
		cpu->absent = video->drawing;
	if (cpu == NULL || cpu->retired || cpu->absent == video->drawing) {
		wb_mutex_unlock(&video->lock);
		return 0;
	}
	video_cpu_take(video, cpu, &old);
	drawing = video->drawing;

	wb_mutex_unlock(&video->lock);

	/* The one before goes, with nothing held. */
	media_frame_free(&old);

	/* A slot with no picture taken has no planes. */
	if (cpu->frame == NULL)
		return 0;

	/* A bitmap no one asked for in this drawing or the one before: the drawing that had it has ended. */
	if (cpu->bitmap.pixels != NULL && cpu->pictured + 1U < drawing) {
		img_bitmap_release(&cpu->bitmap);
		cpu->scaled = 0U;
	}

	/* The planes of the picture; one without them is drawn from a bitmap. */
	error = media_frame_planes(cpu->frame, &found);
	if (error != 0)
		return 0;

	/* What the renderers are told of the picture. */
	planes->luma = found.luma;
	planes->chroma = found.chroma;
	planes->pitch = found.pitch;
	planes->width = found.width;
	planes->height = found.height;
	planes->full_range = found.full_range;
	planes->serial = cpu->serial;
	planes->turn = found.turn;

	/* The colour matrix in the renderers' numbers. */
	switch (found.colour) {
	case MEDIA_COLOUR_709:
		planes->colour = PAINT_VIDEO_709;
		break;
	case MEDIA_COLOUR_2020:
		planes->colour = PAINT_VIDEO_2020;
		break;
	default:
		planes->colour = PAINT_VIDEO_601;
		break;
	}

	/* Succeeded: the planes of the picture this drawing shows. */
	return 1;
}

/*
 * Registers an engine with the presenter: the layer its pictures go to, the
 * route and the size they are wanted at.  Its first picture is looked for
 * at once.  Returns 0, EEXIST for an engine that is registered already,
 * ENOSPC for a full table, or ENOTSUP when no presenter runs on the board
 * (the page then takes the pictures itself).
 */
int
view_video_source_add(
	struct view_video *video,
	struct media_engine *engine,
	uint32_t layer,
	int route,
	int width,
	int height)
{
	struct video_source *source;
	int error;

	/* One entry for an engine. */
	wb_mutex_lock(&video->lock);

	error = 0;
	if (video->source_ended) {
		error = ENOTSUP;
	} else if (video_source_find(video, engine) != NULL) {
		error = EEXIST;
	} else if (video->source_count >= VIEW_VIDEO_SOURCES) {
		error = ENOSPC;
	} else {
		source = &video->sources[video->source_count++];
		memset(source, 0, sizeof(*source));
		source->engine = engine;
		source->layer = layer;
		source->route = route;
		source->width = width;
		source->height = height;
		source->due_ns = 0U;
		source->due_valid = 1;

		/* The presenter looks at the new entry. */
		wb_cond_signal(&video->source_wake);
	}

	wb_mutex_unlock(&video->lock);
	return error;
}

/*
 * Changes the route and the wanted size of a registered engine, from the
 * next take on.  Returns 0, or ENOENT for an engine that is not registered.
 */
int
view_video_source_update(
	struct view_video *video,
	struct media_engine *engine,
	int route,
	int width,
	int height)
{
	struct video_source *source;
	int error;

	/* The entry. */
	wb_mutex_lock(&video->lock);

	error = ENOENT;
	source = video_source_find(video, engine);
	if (source != NULL) {
		source->route = route;
		source->width = width;
		source->height = height;
		error = 0;
	}

	wb_mutex_unlock(&video->lock);
	return error;
}

/*
 * Takes an engine out of the presenter's table.  When the presenter is
 * taking from it or posting what it took, this waits for that to end, so
 * that nothing of the engine is used after the call returns.  An engine
 * that is not registered is passed over.
 */
void
view_video_source_remove(
	struct view_video *video,
	struct media_engine *engine)
{
	struct video_source *source;
	size_t index;

	/* The take under way ends first (and none follows it). */
	wb_mutex_lock(&video->lock);

	source = video_source_find(video, engine);
	if (source != NULL)
		source->removing = 1;
	while (source != NULL && source->busy) {
		wb_cond_wait(&video->source_idle, &video->lock);
		source = video_source_find(video, engine);
	}

	/* The entry goes; the ones after it move up. */
	if (source != NULL) {
		index = (size_t)(source - video->sources);
		memmove(&video->sources[index], &video->sources[index + 1U], (video->source_count - index - 1U) * sizeof(video->sources[0]));
		video->source_count--;
	}

	wb_mutex_unlock(&video->lock);
}

/*
 * What the presenter tells the page of a registered engine's pictures
 * (VIEW_VIDEO_EVENT_*): a picture the GPU holds was posted to the layer, or
 * could not be shown by it.  Remembered until the page asks.
 */
void
view_video_source_note(
	struct view_video *video,
	struct media_engine *engine,
	unsigned event)
{
	struct video_source *source;

	/* The entry, which a removal waits to take away while the presenter is in it. */
	wb_mutex_lock(&video->lock);

	source = video_source_find(video, engine);
	if (source != NULL) {
		/* A picture in the CPU's memory from before one the GPU holds does not end the layer: only a later one is told with it. */
		if (event == VIEW_VIDEO_EVENT_GPU_SHOWN) {
			source->events &= ~VIEW_VIDEO_EVENT_CPU;
			source->live = 1;
		}
		source->events |= event;
	}

	wb_mutex_unlock(&video->lock);
}

/*
 * A picture in the CPU's memory was posted for the engine: when a picture
 * the GPU holds is still shown in the layer (the engine gives the CPU's
 * pictures again), the layer's side of it ends so that these show, and the
 * page is told.
 */
void
view_video_source_cpu(
	struct view_video *video,
	struct media_engine *engine)
{
	struct video_source *source;
	struct video_garbage garbage;
	uint32_t layer;
	int ended;

	/* The entry, and whether the layer was shown. */
	garbage.count = 0;
	ended = 0;
	layer = 0U;
	wb_mutex_lock(&video->lock);

	source = video_source_find(video, engine);
	if (source != NULL && (source->live || source->route == VIEW_VIDEO_ROUTE_CPU))
		source->events |= VIEW_VIDEO_EVENT_CPU;
	if (source != NULL && source->live) {
		source->live = 0;
		layer = source->layer;
		video_layer_retire(video, layer, &garbage);
		ended = 1;
	}

	wb_mutex_unlock(&video->lock);

	/* What was let go, and the drawing thread's call. */
	video_empty(&garbage);
	if (ended)
		video_call_wake(video);
}

/*
 * Gives the page what the presenter told of a registered engine since the
 * last call (VIEW_VIDEO_EVENT_*, 0 for nothing), and forgets it.  The page
 * reads it before the engine's state, so that a picture it tells of is
 * counted in the state.
 */
unsigned
view_video_source_events(
	struct view_video *video,
	struct media_engine *engine)
{
	struct video_source *source;
	unsigned events;

	/* The entry's events. */
	events = 0U;
	wb_mutex_lock(&video->lock);

	source = video_source_find(video, engine);
	if (source != NULL) {
		events = source->events;
		source->events = 0U;
	}

	wb_mutex_unlock(&video->lock);
	return events;
}

/*
 * Whether the presenter is working on a picture of the engine's source
 * (it was taken, and is not yet posted); 0 for an engine without a source.
 */
int
view_video_source_busy(
	struct view_video *video,
	struct media_engine *engine)
{
	struct video_source *source;
	int busy;

	busy = 0;
	wb_mutex_lock(&video->lock);
	source = video_source_find(video, engine);
	if (source != NULL)
		busy = source->busy;
	wb_mutex_unlock(&video->lock);
	return busy;
}

/*
 * An engine's wake (the function the engine is opened with, the board its
 * context): something changed or a picture came, so the presenter looks at
 * every registered engine at once.  Any thread; it takes the board's lock
 * for no longer than a flag.
 */
void
view_video_source_wake(
	void *context)
{
	struct view_video *video;

	/* The mark, and the presenter wakes. */
	video = context;
	wb_mutex_lock(&video->lock);

	video->source_kick = 1;
	wb_cond_signal(&video->source_wake);

	wb_mutex_unlock(&video->lock);
}

/*
 * The presenter's wait: gives the engine whose picture is due first and
 * marks it as being taken from, waiting until one is due (with none due,
 * until a wake, an engine registered or the end).  Returns 1 with
 * the engine's registration, or 0 once the presenter is ended.
 */
int
view_video_source_claim(
	struct view_video *video,
	struct view_video_work *work)
{
	struct video_source *source;
	struct video_source *found;
	uint64_t now;
	uint64_t soonest;
	uint64_t wait_ms;
	size_t index;
	int waiting;

	wb_mutex_lock(&video->lock);

	for (;;) {
		/* The end. */
		if (video->source_ended) {
			wb_mutex_unlock(&video->lock);
			return 0;
		}

		/* A wake: every engine is looked at now. */
		if (video->source_kick) {
			video->source_kick = 0;
			for (index = 0; index < video->source_count; index++) {
				video->sources[index].due_ns = 0U;
				video->sources[index].due_valid = 1;
			}
		}

		/* The engine due first (the earliest due time of those not being taken from). */
		now = wb_os_monotonic_ns();
		found = NULL;
		soonest = 0U;
		waiting = 0;
		for (index = 0; index < video->source_count; index++) {
			source = &video->sources[index];
			if (source->busy || source->removing || !source->due_valid)
				continue;
			if (!waiting || source->due_ns < soonest) {
				soonest = source->due_ns;
				waiting = 1;
				found = source;
			}
		}

		/* One is due: it is the presenter's now. */
		if (found != NULL && found->due_ns <= now) {
			found->busy = 1;
			work->engine = found->engine;
			work->layer = found->layer;
			work->route = found->route;
			work->width = found->width;
			work->height = found->height;
			wb_mutex_unlock(&video->lock);
			return 1;
		}

		/* No engine has a due time: only a wake, an engine registered or the end changes that. */
		if (found == NULL) {
			wb_cond_wait(&video->source_wake, &video->lock);
			continue;
		}

		/* Waits for the earliest due time (rounded up to a millisecond, a second at most), a wake or a change of the table. */
		wait_ms = (soonest - now + 999999U) / 1000000U;
		if (wait_ms > VIDEO_SOURCE_WAIT_MS)
			wait_ms = VIDEO_SOURCE_WAIT_MS;
		(void)wb_cond_wait_for(&video->source_wake, &video->lock, (uint32_t)wait_ms);
	}
}

/*
 * The presenter gives an engine back after a take: taken is 1 when a
 * picture was taken (the engine is looked at again at once, for the one
 * after it), otherwise next is the time in seconds until its next picture
 * is due (negative: none waits, a wake is awaited).
 */
void
view_video_source_done(
	struct view_video *video,
	struct media_engine *engine,
	int taken,
	double next)
{
	struct video_source *source;
	uint64_t now;

	/* The entry (still there: a removal waits for this). */
	now = wb_os_monotonic_ns();
	wb_mutex_lock(&video->lock);

	source = video_source_find(video, engine);
	if (source != NULL) {
		source->busy = 0;
		if (taken) {
			source->due_ns = now;
			source->due_valid = 1;
		} else if (next >= 0.0) {
			source->due_ns = now + (uint64_t)(next * 1000000000.0);
			source->due_valid = 1;
		} else {
			source->due_valid = 0;
		}
	}
	wb_cond_broadcast(&video->source_idle);

	wb_mutex_unlock(&video->lock);
}

/*
 * Ends the presenter's waiting (1: view_video_source_claim returns 0) or
 * lets it wait again (0).
 */
void
view_video_source_end(
	struct view_video *video,
	int ended)
{
	/* The mark, and the presenter wakes. */
	wb_mutex_lock(&video->lock);

	video->source_ended = ended;
	wb_cond_broadcast(&video->source_wake);

	wb_mutex_unlock(&video->lock);
}

/*
 * Starts a drawing's state: the layers that have a picture (when the
 * program has told its caps and allows holes) and room for the holes the
 * renderer makes.  A frame of a number the drawing did not see before asks
 * again for the layers that wait for a hole.
 */
void
view_video_state_open(
	struct view_video *video,
	uint64_t serial,
	struct paint_video_state *state)
{
	struct video_cpu ended[VIDEO_LAYERS];
	size_t ended_count;
	size_t index;
	size_t ready;

	/* The layers with a picture. */
	ended_count = 0;
	wb_mutex_lock(&video->lock);

	/* A new drawing: each layer takes its newest picture again, once. */
	video->drawing++;

	/* The slots of the pictures in the CPU's memory whose layers ended go (the drawing thread alone moves them). */
	index = 0;
	while (index < video->cpu_count) {
		if (video->cpus[index].retired) {
			ended[ended_count++] = video->cpus[index];
			memmove(&video->cpus[index], &video->cpus[index + 1U], (video->cpu_count - index - 1U) * sizeof(video->cpus[0]));
			video->cpu_count--;
		} else {
			index++;
		}
	}

	if (serial != video->scene_serial) {
		video->scene_serial = serial;
		for (index = 0; index < video->count; index++)
			video->layers[index].asked = 0;
	}
	ready = 0;
	if (video->allow && video->has_caps) {
		for (index = 0; index < video->count; index++) {
			if (video->layers[index].retired)
				continue;
			if (video->layers[index].pending == NULL && video->layers[index].last == NULL)
				continue;
			video->ready[ready++] = video->layers[index].id;
		}
	}

	wb_mutex_unlock(&video->lock);

	/* What the ended slots held goes, with nothing held. */
	for (index = 0; index < ended_count; index++)
		video_cpu_release(&ended[index]);

	/* The state the renderer is given; the holes are not valid until it is closed. */
	video->holes_valid = 0;
	video->hole_count = 0;
	state->ready = video->ready;
	state->ready_count = ready;
	state->layers = video->holes;
	state->capacity = VIDEO_LAYERS;
	state->count = 0;
	state->picture = view_video_cpu_picture;
	state->picture_context = video;
	state->planes = view_video_cpu_planes;
}

/*
 * Ends a drawing's state: the holes the renderer made are the ones the
 * next browser_view_video_layers reports, when the drawing succeeded.
 */
void
view_video_state_close(
	struct view_video *video,
	const struct paint_video_state *state,
	int drawn)
{
	/* The holes, valid for a drawing that was made. */
	video->hole_count = state->count;
	video->holes_valid = drawn != 0;
	if (drawn && state->count != 0)
		portable_atomic_fetch_add(&video->counts.layer_frames, 1, PORTABLE_RELAXED);
}

/*
 * Tells the board what the program can show (browser_view_set_video_caps):
 * NULL for nothing.
 */
void
browser_view_set_video_caps(
	struct browser_view *view,
	const struct browser_video_caps *caps)
{
	struct view_video *video;

	/* A view of the caller's thread shows no layer. */
	if (view == NULL)
		return;
	video = view_video_of(view);
	if (video == NULL)
		return;

	/* The caps, copied. */
	wb_mutex_lock(&video->lock);

	video->has_caps = caps != NULL;
	if (caps != NULL)
		video->caps = *caps;

	wb_mutex_unlock(&video->lock);

	/* The page's media read them at their next round. */
	video_call_wake(video);
}

/*
 * Gives the board the call that tells the drawing thread of news
 * (browser_view_set_video_wake).
 */
void
browser_view_set_video_wake(
	struct browser_view *view,
	browser_wake wake,
	void *context)
{
	struct view_video *video;

	/* A view of the caller's thread shows no layer. */
	if (view == NULL)
		return;
	video = view_video_of(view);
	if (video == NULL)
		return;

	/* The call and its context, together. */
	wb_mutex_lock(&video->lock);

	video->wake = wake;
	video->wake_context = context;

	wb_mutex_unlock(&video->lock);
}

/*
 * Says that holes may be drawn (browser_view_video_allow): a change asks
 * again for the layers that wait for a hole.
 */
void
browser_view_video_allow(
	struct browser_view *view,
	int allow)
{
	struct view_video *video;
	size_t index;

	/* A view of the caller's thread shows no layer. */
	if (view == NULL)
		return;
	video = view_video_of(view);
	if (video == NULL)
		return;

	/* The allowance; a change makes every layer ask again. */
	wb_mutex_lock(&video->lock);

	if ((video->allow != 0) != (allow != 0)) {
		video->allow = allow != 0;
		for (index = 0; index < video->count; index++)
			video->layers[index].asked = 0;
	}

	wb_mutex_unlock(&video->lock);
}

/*
 * Reports what the frame drawn last did for the layers
 * (browser_view_video_layers): the holes it made with the picture each
 * has to show, and the layers it hid.
 */
int
browser_view_video_layers(
	struct browser_view *view,
	struct browser_video_layer *layers,
	size_t capacity,
	size_t *count)
{
	struct view_video *video;
	struct video_garbage garbage;
	struct video_layer *layer;
	struct browser_video_layer *out;
	const struct paint_video_layer *hole;
	size_t written;
	size_t index;
	size_t other;
	int seen;

	/* A call that names no place for its answer. */
	if (view == NULL || count == NULL || (layers == NULL && capacity != 0))
		return EINVAL;

	/* A view of the caller's thread shows no layer; a drawing that made none has nothing to say. */
	*count = 0;
	video = view_video_of(view);
	if (video == NULL || !video->holes_valid)
		return 0;

	/* The frame is told once. */
	garbage.count = 0;
	written = 0;
	wb_mutex_lock(&video->lock);

	video->holes_valid = 0;

	/* A hole for each layer that has one: its place, and the picture it shows when that is new. */
	for (index = 0; index < video->hole_count && written < capacity; index++) {
		hole = &video->holes[index];
		layer = video_find(video, hole->id);
		if (layer == NULL || layer->retired)
			continue;
		out = &layers[written++];
		memset(out, 0, sizeof(*out));
		out->id = hole->id;
		out->shown = 1;
		out->x = hole->x;
		out->y = hole->y;
		out->width = (uint32_t)hole->width;
		out->height = (uint32_t)hole->height;
		out->src_x = hole->src_x;
		out->src_y = hole->src_y;
		out->src_width = hole->src_width;
		out->src_height = hole->src_height;

		/* The picture posted and not taken is the caller's; a layer shown again after it was hidden shows the one it showed last. */
		if (layer->pending != NULL) {
			out->picture = layer->pending;
			layer->pending = NULL;
			video_set_last(video, layer, out->picture, &garbage);
		} else if (!layer->placed && layer->last != NULL) {
			browser_video_picture_retain(layer->last);
			out->picture = layer->last;
		}

		/* Where it is shown, for a picture that comes later. */
		layer->placed = 1;
		layer->x = out->x;
		layer->y = out->y;
		layer->width = out->width;
		layer->height = out->height;
		layer->src_x = out->src_x;
		layer->src_y = out->src_y;
		layer->src_width = out->src_width;
		layer->src_height = out->src_height;
	}

	/* A layer that was shown and has no hole now is hidden. */
	for (index = 0; index < video->count && written < capacity; index++) {
		layer = &video->layers[index];
		if (!layer->placed)
			continue;
		seen = 0;
		for (other = 0; other < video->hole_count; other++) {
			if (video->holes[other].id == layer->id)
				seen = 1;
		}
		if (seen)
			continue;
		out = &layers[written++];
		memset(out, 0, sizeof(*out));
		out->id = layer->id;
		out->shown = 0;
		layer->placed = 0;
	}

	/* The layers that ended and were told hidden go. */
	index = 0;
	while (index < video->count) {
		layer = &video->layers[index];
		if (layer->retired && !layer->placed)
			video_remove(video, layer, &garbage);
		else
			index++;
	}

	wb_mutex_unlock(&video->lock);

	/* What was let go. */
	video_empty(&garbage);

	/* Succeeded: the frame's layers. */
	*count = written;
	return 0;
}

/*
 * Reports the next picture for the drawing thread (browser_view_video_next).
 */
int
browser_view_video_next(
	struct browser_view *view,
	struct browser_video_layer *out)
{
	struct view_video *video;
	struct video_garbage garbage;
	struct video_layer *layer;
	size_t index;
	int result;

	/* A call that names no place for its answer; a view of the caller's thread has nothing. */
	if (view == NULL || out == NULL)
		return 0;
	video = view_video_of(view);
	if (video == NULL)
		return 0;

	/* The first layer with a new picture. */
	garbage.count = 0;
	result = 0;
	wb_mutex_lock(&video->lock);

	for (index = 0; index < video->count && result == 0; index++) {
		layer = &video->layers[index];
		if (layer->retired || (layer->pending == NULL && (layer->placed || !layer->missed)))
			continue;

		/* A layer with a hole shows it where the hole is. */
		if (layer->placed) {
			memset(out, 0, sizeof(*out));
			out->id = layer->id;
			out->shown = 1;
			out->x = layer->x;
			out->y = layer->y;
			out->width = layer->width;
			out->height = layer->height;
			out->src_x = layer->src_x;
			out->src_y = layer->src_y;
			out->src_width = layer->src_width;
			out->src_height = layer->src_height;
			out->picture = layer->pending;
			layer->pending = NULL;
			video_set_last(video, layer, out->picture, &garbage);
			result = 1;
			continue;
		}

		/* One without a hole asks for a frame, once for each frame and each change of the allowance. */
		if (video->has_caps && !layer->asked) {
			layer->asked = 1;
			layer->missed = 0;
			result = 2;
		}
	}

	wb_mutex_unlock(&video->lock);

	/* What was let go. */
	video_empty(&garbage);
	return result;
}

/*
 * Describes a picture for the program's video: the descriptor of its
 * image, the system's description of it, and the picture's place and
 * colour in it.  The picture is not changed.
 */
int
browser_video_picture_scanout(
	const struct browser_video_picture *picture,
	struct browser_video_scanout *scanout)
{
	/* A call that names a picture and a place for the answer. */
	if (picture == NULL || scanout == NULL)
		return EINVAL;

	/* What the picture's image is. */
	memset(scanout, 0, sizeof(*scanout));
	scanout->fd = picture->scanout.scanout_fd;
	scanout->description = picture->image.data;
	scanout->description_size = picture->image.size;
	scanout->image_width = picture->gpu.image_width;
	scanout->image_height = picture->gpu.image_height;
	scanout->x = picture->gpu.x;
	scanout->y = picture->gpu.y;
	scanout->width = picture->gpu.width;
	scanout->height = picture->gpu.height;
	scanout->colour = picture->gpu.colour;
	scanout->full_range = picture->gpu.full_range;
	scanout->identity = picture->gpu.identity;
	scanout->slot = (uint32_t)picture->gpu.slot;
	return 0;
}

/*
 * Adds a reference to a picture.
 */
void
browser_video_picture_retain(
	struct browser_video_picture *picture)
{
	/* One more holder. */
	if (picture == NULL)
		return;
	portable_atomic_fetch_add(&picture->refs, 1U, PORTABLE_RELAXED);
}

/*
 * Ends a reference to a picture: the last gives the engine's picture back.
 */
void
browser_video_picture_release(
	struct browser_video_picture *picture)
{
	unsigned refs;

	/* Nothing held. */
	if (picture == NULL)
		return;

	/* One holder less; others still hold it. */
	refs = portable_atomic_sub_fetch(&picture->refs, 1U, PORTABLE_ACQ_REL);
	if (refs != 0U)
		return;

	/* The last: the engine's picture goes back, and the record goes. */
	media_frame_free(&picture->frame);
	free(picture);
}

/* Finds a layer of the board by its number (the lock held). */
static struct video_layer *
video_find(
	struct view_video *video,
	uint32_t id)
{
	size_t index;

	/* Each layer. */
	for (index = 0; index < video->count; index++) {
		if (video->layers[index].id == id)
			return &video->layers[index];
	}

	/* None. */
	return NULL;
}

/* Adds a layer to the board (the lock held); NULL when the board is full. */
static struct video_layer *
video_add(
	struct view_video *video,
	uint32_t id)
{
	struct video_layer *layer;

	/* A full board takes no more. */
	if (video->count >= VIDEO_LAYERS)
		return NULL;

	/* The layer, with nothing yet. */
	layer = &video->layers[video->count++];
	memset(layer, 0, sizeof(*layer));
	layer->id = id;
	return layer;
}

/* Takes a layer off the board (the lock held), its pictures going to the garbage. */
static void
video_remove(
	struct view_video *video,
	struct video_layer *layer,
	struct video_garbage *garbage)
{
	size_t index;

	/* Its pictures. */
	video_discard(garbage, layer->pending);
	video_discard(garbage, layer->last);

	/* The layers after it move up. */
	index = (size_t)(layer - video->layers);
	for (; index + 1U < video->count; index++)
		video->layers[index] = video->layers[index + 1U];
	video->count--;
}

/* Puts a picture to be released once the lock is let go (NULL is nothing). */
static void
video_discard(
	struct video_garbage *garbage,
	struct browser_video_picture *picture)
{
	/* Nothing to release. */
	if (picture == NULL)
		return;

	/* The garbage has room for every layer's two, and the one a call replaces. */
	if (garbage->count < VIDEO_GARBAGE) {
		garbage->items[garbage->count++] = picture;
		return;
	}

	/* No room: released at once, though the lock is held (the engine's frame's free does not call the board). */
	browser_video_picture_release(picture);
}

/* Releases what the garbage holds (the lock not held). */
static void
video_empty(
	struct video_garbage *garbage)
{
	size_t index;

	/* Each picture, one reference. */
	for (index = 0; index < garbage->count; index++)
		browser_video_picture_release(garbage->items[index]);
	garbage->count = 0;
}

/* Calls the program's wake, outside the lock. */
static void
video_call_wake(
	struct view_video *video)
{
	browser_wake wake;
	void *context;

	/* The call and its context, read together. */
	wb_mutex_lock(&video->lock);

	wake = video->wake;
	context = video->wake_context;

	wb_mutex_unlock(&video->lock);

	/* Called with nothing held. */
	if (wake != NULL)
		wake(context);
}

/* Makes a picture the layer's last one (it holds a reference of its own); the one before goes to the garbage. */
static void
video_set_last(
	struct view_video *video,
	struct video_layer *layer,
	struct browser_video_picture *picture,
	struct video_garbage *garbage)
{
	struct video_cpu *cpu;

	/* The picture's reference that was the layer's pending one goes to the caller; the layer takes one of its own. */
	browser_video_picture_retain(picture);
	video_discard(garbage, layer->last);
	layer->last = picture;

	/* A picture in the CPU's memory from before it is not drawn again. */
	cpu = video_cpu_find(video, layer->id);
	if (cpu != NULL && cpu->passed)
		cpu->outdated = 1;
}

/* Finds an engine's entry of the presenter's table (NULL when there is none); the board's lock is held. */
static struct video_source *
video_source_find(
	struct view_video *video,
	struct media_engine *engine)
{
	size_t index;

	/* Each entry. */
	for (index = 0; index < video->source_count; index++) {
		if (video->sources[index].engine == engine)
			return &video->sources[index];
	}

	/* Not registered. */
	return NULL;
}

/* Finds a layer's slot of the pictures in the CPU's memory (NULL when there is none); the board's lock is held. */
static struct video_cpu *
video_cpu_find(
	struct view_video *video,
	uint32_t id)
{
	size_t index;

	/* Each slot. */
	for (index = 0; index < video->cpu_count; index++) {
		if (video->cpus[index].id == id)
			return &video->cpus[index];
	}

	/* None. */
	return NULL;
}

/*
 * Takes the newest picture posted to a slot in place of the one taken before,
 * once in a drawing (the board's lock is held).  The one before is given to
 * the caller in old, to be freed once the lock is let go.
 */
static void
video_cpu_take(
	struct view_video *video,
	struct video_cpu *cpu,
	struct media_frame **old)
{
	/* This drawing has its picture already. */
	if (cpu->looked == video->drawing)
		return;
	cpu->looked = video->drawing;

	/* Nothing new was posted: the one taken before stays. */
	if (cpu->pending == NULL)
		return;

	/* The newest is the drawing's, with a serial of its own. */
	*old = cpu->frame;
	cpu->frame = cpu->pending;
	cpu->pending = NULL;
	cpu->taken = cpu->posted;
	cpu->serial = img_serial_next();
}

/* Lets go of what a slot holds: the picture posted and not taken, the one the drawing thread took, its scaler and its bitmap. */
static void
video_cpu_release(
	struct video_cpu *cpu)
{
	/* The picture, the scaler and the bitmap. */
	media_frame_free(&cpu->frame);
	media_frame_free(&cpu->pending);
	if (cpu->scaler != NULL)
		media_scaler_free(cpu->scaler);
	cpu->scaler = NULL;
	img_bitmap_release(&cpu->bitmap);
}
