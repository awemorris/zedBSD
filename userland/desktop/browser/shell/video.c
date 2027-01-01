/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video under the window: where the compositor can put a decoded picture
 * on a plane below the window, the view leaves a hole in its frame and hands
 * the shell the picture and the place of the hole (browser_view_video_*);
 * the shell shows the picture in the window's video of libkeiland's
 * (kl_video_*), a surface under the window's own.
 *
 * The GPU's way places the video on the drawing thread: after the frame the
 * view drew was submitted and before it is presented (shell_video_gpu_layers).
 * A present's commit is sent later, by a thread of the system's Vulkan, so a
 * new place first waits until the commit of the present before was sent: the
 * place is taken by the window's next commit, which must be the one of its own
 * frame.  The place then waits, in step with the window's commit, until the
 * present's fence says the commit was sent, when the video is told
 * (kl_video_placed) and shows each new picture at once.  A frame whose hole
 * is made needs a swapchain with premultiplied alpha, made when the first
 * picture waits for a hole and given back after a while without one.  The
 * CPU's way keeps the layers in the frame the drawing thread drew, and the
 * window's thread places them as it shows the frame (the commit is its own).
 *
 * The window's thread makes and closes the video and tells the view what the
 * compositor can show; the thread that places owns the rest.
 */

#include "shell/internal.h"
#include "userland/desktop/portable.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

/* How long the allowance of holes is kept without a layer shown, in microseconds. */
#define VIDEO_IDLE_US		5000000ULL

/* How long a picture that waits for the window's commit waits for the fence of it, in nanoseconds (two frames of a 60 Hz window). */
#define VIDEO_WAIT_NS		33000000ULL

/* How long a new place waits for the commit of the present before its own, in nanoseconds (the drawing thread looks at its stop as often). */
#define VIDEO_COMMIT_NS		100000000ULL

/* How many errors of the video are said. */
#define VIDEO_TOLD_MAX		4U

/* How much a hole's area changes before a video the compositor refused is made again: three halves. */
#define VIDEO_RESET_NUMERATOR	3U
#define VIDEO_RESET_DENOMINATOR	2U

static void video_give(void *context);
static int video_picture(struct browser_video_picture *picture, struct kl_video_picture *out);
static int video_place(struct shell_video *video, struct browser_video_layer *layers, size_t count);
static int video_same(const struct kl_video_place *left, const struct kl_video_place *right);
static void video_error(struct shell_video *video, int error);
static void video_placed(struct shell_video *video);
static void video_poll(struct shell_video *video);
static void video_commit_wait(struct shell_video *video);
static void video_show(struct shell_video *video, struct browser_video_layer *layer, int *redraw);

/*
 * Makes the video of a window, on the window's thread, when the compositor
 * has an overlay to show it with and (in the GPU's way) the presenter has
 * fences and a swapchain that takes premultiplied alpha: the view is then
 * told what the compositor can show and where to wake the drawing.  Nothing
 * is made, and no caps are told, otherwise.  present is the GPU's presenter,
 * NULL for the CPU's way; wake wakes the window's thread.
 */
void
shell_video_open(
	struct shell_video *video,
	struct shell_window *window,
	struct browser_view *view,
	struct shell_present *present,
	struct shell_render *render,
	void (*wake)(void *context),
	void *wake_context)
{
	int error;

	/* Nothing is made yet. */
	memset(video, 0, sizeof(*video));
	video->await = -1;
	video->sync = 1;

	/* The GPU's way shows holes only through present fences and premultiplied alpha. */
	if (present != NULL && (!present->fences_ok || !present->premultiply_ok))
		return;

	/* The window's video: the compositor may have none (ENOTSUP), and the window may not be of this system's Wayland. */
	error = kl_video_open(window->kui, &video->kl);
	if (error != 0) {
		video->kl = NULL;
		if (error != ENOTSUP && error != EINVAL) {
			printf("ZBROWSER ERROR video error=%d\n", error);
			fflush(stdout);
		}
		return;
	}

	/* What the video places and what wakes it. */
	video->kui = window->kui;
	video->view = view;
	video->present = present;
	video->render = render;
	video->wake = wake;
	video->wake_context = wake_context;
	render->video = video;
	window->video = video;
	browser_view_set_video_wake(view, shell_video_wake, video);

	/* The CPU's frames take holes from the start; the GPU's swapchain is made for them when a picture waits. */
	if (present == NULL) {
		video->allowed = 1;
		browser_view_video_allow(view, 1);
	}

	/* What the compositor can show now (it tells a change later). */
	shell_video_caps(video);
}

/*
 * Tells the view what the compositor can show, on the window's thread (when
 * the video is made, and at each news of it).  A compositor that tells none
 * leaves the view with none: a video shown under the window goes back into
 * the frame.
 */
void
shell_video_caps(
	struct shell_video *video)
{
	struct kl_video_caps told;
	struct browser_video_caps caps;
	int error;

	/* A window without a video. */
	if (video->kl == NULL)
		return;

	/* What the compositor told last. */
	error = kl_window_video_caps(video->kui, &told);
	if (error != 0) {
		browser_view_set_video_caps(video->view, NULL);
		return;
	}
	memset(&caps, 0, sizeof(caps));
	if ((told.formats & KL_VIDEO_NV12) != 0U)
		caps.formats = BROWSER_VIDEO_NV12;
	if ((told.flags & KL_VIDEO_BELOW) != 0U)
		caps.flags = BROWSER_VIDEO_BELOW;
	caps.max_src_width = told.max_src_width;
	caps.max_src_height = told.max_src_height;
	caps.max_dst_width = told.max_dst_width;
	caps.max_dst_height = told.max_dst_height;

	/* A format once told and told no more: a picture the compositor refused may need the video made again. */
	if (caps.formats != 0U) {
		video->seen = 1;
		portable_atomic_store(&video->lost, 0, PORTABLE_RELEASE);
	} else if (video->seen) {
		portable_atomic_store(&video->lost, 1, PORTABLE_RELEASE);
	}

	/* The view takes them from any thread. */
	browser_view_set_video_caps(video->view, &caps);
}

/*
 * Closes the video, on the window's thread, before the window and with the
 * drawing thread stopped: the view is told of no caps and no wake, and the
 * pictures the video holds are given back.
 */
void
shell_video_close(
	struct shell_video *video)
{
	/* A window without a video. */
	if (video->kl == NULL)
		return;

	/* The view shows no layer and does not wake the drawing from now on. */
	browser_view_set_video_wake(video->view, NULL, NULL);
	browser_view_set_video_caps(video->view, NULL);

	/* The video, with the pictures it holds. */
	kl_video_close(video->kl);
	video->kl = NULL;
}

/*
 * The view's video wake, on the view's threads: a picture came or a layer
 * ended.  The GPU's drawing thread looks at the video; the CPU's way wakes
 * the window's thread, which shows the picture.  It does not call into the
 * view.
 */
void
shell_video_wake(
	void *context)
{
	struct shell_video *video;
	struct shell_render *render;

	/* The video this wake belongs to. */
	video = context;
	if (video->present == NULL) {
		video->wake(video->wake_context);
		return;
	}

	/* The drawing thread's state, under its lock. */
	render = video->render;
	kl_mutex_lock(&render->lock);

	render->video_pending = 1;
	kl_cond_broadcast(&render->changed);

	kl_mutex_unlock(&render->lock);
}

/*
 * The GPU's way, on the drawing thread, after the frame the view drew was
 * submitted and before it is presented: takes the frame's layers, places the
 * video and returns nonzero when the present should carry a fence (from the
 * first place on: the next new place waits for this present's commit).
 */
int
shell_video_gpu_layers(
	struct shell_video *video)
{
	struct browser_video_layer layers[SHELL_VIDEO_LAYERS];
	size_t count;
	size_t index;
	int changed;

	/* A window without a video. */
	if (video->kl == NULL)
		return 0;

	/* What the frame drew. */
	count = 0;
	if (browser_view_video_layers(video->view, layers, SHELL_VIDEO_LAYERS, &count) != 0)
		count = 0;

	/* The page's places, in the window below the rows above the page. */
	for (index = 0; index < count; index++)
		layers[index].y += video->top;

	/* Placed; whether any place moved. */
	changed = video_place(video, layers, count);

	/* A new place is shown by the commit the fence reports, not by one that was reported before it. */
	if (changed)
		video->await = -1;

	/* Every present carries a fence once the video was placed. */
	return video->used;
}

/*
 * The GPU's way: the present that carried the fence (the presenter's
 * fence index) was queued, and whether it was.  A present that was queued
 * tells the commit's end with the fence, which the video waits for when its
 * last place goes with that commit.
 */
void
shell_video_gpu_sent(
	struct shell_video *video,
	int fence,
	int presented)
{
	/* Nothing waits, or an earlier present's commit has the place. */
	if (!presented || !video->sync || video->await >= 0)
		return;

	/* The commit the fence reports is the one the video waits for. */
	video->await = fence;
}

/*
 * The GPU's way, on the drawing thread: looks at the present's fence, takes
 * the pictures the view has for the layer shown (shown at once, once the
 * window's commit is known to be sent) and the layers that wait for a hole
 * (the swapchain is made premultiplied and holes are allowed, and *redraw
 * is set so the frame is drawn again), and gives the allowance back after a
 * while without a layer.  An allowance no layer has used yet is kept: its
 * video is out of sight, and would ask again at once, each time with a
 * swapchain made anew.  Returns 0, or 1 after saying why the swapchain
 * could not be made.
 */
int
shell_video_gpu_step(
	struct shell_video *video,
	int *redraw)
{
	struct browser_video_layer layer;
	VkResult result;
	uint64_t now;
	int status;

	/* A window without a video. */
	if (video->kl == NULL)
		return 0;

	/* The commit of the last place, when its fence signaled. */
	video_poll(video);

	/* What the view has for the video. */
	for (;;) {
		status = browser_view_video_next(video->view, &layer);
		if (status == 0)
			break;

		/* A new picture of the layer shown. */
		if (status == 1) {
			video_show(video, &layer, redraw);
			continue;
		}

		/* A layer that has a picture and no hole: holes are allowed from a swapchain with alpha, and the frame is drawn again. */
		if (!video->allowed) {
			result = shell_present_premultiply(video->present, video->view, 1);

			/* A swapchain that lacked memory is made again by the drawing thread (the allowance is given all the same). */
			if (result != VK_SUCCESS && !shell_present_memory_error(result)) {
				fprintf(stderr, "browser: cannot make the swapchain for the video: %s failed (%d)\n", video->present->operation, (int)result);
				return 1;
			}
			video->allowed = 1;
			video->fruitless = 1;
			video->seen_us = kl_clock_us();
			browser_view_video_allow(video->view, 1);
		}
		*redraw = 1;
	}

	/* The allowance given back once no layer was shown for a while (the frame drawn again in the swapchain without alpha). */
	if (video->allowed && !video->shown && !video->fruitless) {
		now = kl_clock_us();
		if (now - video->seen_us >= VIDEO_IDLE_US) {
			video->allowed = 0;
			browser_view_video_allow(video->view, 0);
			result = shell_present_premultiply(video->present, video->view, 0);

			/* A swapchain that lacked memory is made again by the drawing thread. */
			if (result != VK_SUCCESS && !shell_present_memory_error(result)) {
				fprintf(stderr, "browser: cannot make the swapchain after the video: %s failed (%d)\n", video->present->operation, (int)result);
				return 1;
			}
			*redraw = 1;
		}
	}

	/* Succeeded: the video is as the view has it. */
	return 0;
}

/*
 * The GPU's way: how long until the allowance of holes is given back, in
 * milliseconds (0 when it is due, -1 when no layer's absence is waited for).
 */
int
shell_video_gpu_deadline(
	const struct shell_video *video)
{
	uint64_t now;
	uint64_t due;

	/* Nothing is given back without a window's video, with no allowance, while a layer is shown, or before one was. */
	if (video->kl == NULL || !video->allowed || video->shown || video->fruitless)
		return -1;
	now = kl_clock_us();
	due = video->seen_us + VIDEO_IDLE_US;
	if (now >= due)
		return 0;
	return (int)((due - now + 999U) / 1000U);
}

/*
 * The CPU's way, on the drawing thread, after the view drew a frame:
 * the frame's layers, with their pictures, which the window's thread places
 * when it shows the frame.
 */
void
shell_video_cpu_layers(
	struct shell_video *video,
	struct shell_video_frame *frame)
{
	size_t count;
	size_t index;

	/* The frame has none until the view tells. */
	frame->count = 0;
	frame->placed = 0;
	if (video->kl == NULL)
		return;

	/* The layers of the frame just drawn. */
	count = 0;
	if (browser_view_video_layers(video->view, frame->layers, SHELL_VIDEO_LAYERS, &count) == 0)
		frame->count = count;

	/* The page's places, in the window below the rows above the page. */
	for (index = 0; index < frame->count; index++)
		frame->layers[index].y += video->top;
}

/*
 * The CPU's way: a frame that was not shown is replaced by a newer one; the
 * pictures of its layers go to the newer frame's layer when that has none,
 * and are given back when it has one of its own (the newer is shown), and
 * the older frame has no layer left.
 */
void
shell_video_cpu_merge(
	struct shell_video_frame *from,
	struct shell_video_frame *to)
{
	size_t index;
	size_t other;
	int moved;

	/* Each picture of the older frame. */
	for (index = 0; index < from->count; index++) {
		if (from->layers[index].picture == NULL)
			continue;

		/* The newer frame's layer of it, which takes it when it has none of its own. */
		moved = 0;
		for (other = 0; other < to->count; other++) {
			if (to->layers[other].id != from->layers[index].id || !to->layers[other].shown)
				continue;
			if (to->layers[other].picture == NULL) {
				to->layers[other].picture = from->layers[index].picture;
				from->layers[index].picture = NULL;
				moved = 1;
			}
			break;
		}

		/* Given back: the newer frame has a picture of its own or no layer. */
		if (!moved && from->layers[index].picture != NULL) {
			browser_video_picture_release(from->layers[index].picture);
			from->layers[index].picture = NULL;
		}
	}
	from->count = 0;
}

/*
 * The CPU's way, on the window's thread, before a frame is shown: the
 * frame's layers are placed (the picture is the video's from now on), once.
 */
void
shell_video_cpu_place(
	struct shell_video *video,
	struct shell_video_frame *frame)
{
	/* Placed already (the frame waited to be taken by the window). */
	if (frame->placed)
		return;
	frame->placed = 1;

	/* A window without a video gives the pictures back. */
	if (video == NULL || video->kl == NULL) {
		shell_video_frame_release(frame);
		return;
	}

	/* The layers, with their pictures. */
	(void)video_place(video, frame->layers, frame->count);
	frame->count = 0;
}

/*
 * The CPU's way, on the window's thread, after a frame was shown: the commit
 * of the window was sent, so the video shows its pictures by itself from now on.
 */
void
shell_video_cpu_placed(
	struct shell_video *video)
{
	/* A window without a video, or one never placed. */
	if (video == NULL || video->kl == NULL || !video->used || !video->sync)
		return;
	video_placed(video);
}

/*
 * The CPU's way, on the window's thread: shows the new pictures of the layer
 * shown.  Returns nonzero when the view has a layer that waits for a hole
 * (the frame is drawn again).
 */
int
shell_video_cpu_step(
	struct shell_video *video)
{
	struct browser_video_layer layer;
	int redraw;
	int status;

	/* A window without a video. */
	if (video->kl == NULL)
		return 0;

	/* What the view has for the video. */
	redraw = 0;
	for (;;) {
		status = browser_view_video_next(video->view, &layer);
		if (status == 0)
			break;
		if (status == 1) {
			video_show(video, &layer, &redraw);
			continue;
		}
		redraw = 1;
	}

	/* Succeeded. */
	return redraw;
}

/* Gives back the pictures a frame holds. */
void
shell_video_frame_release(
	struct shell_video_frame *frame)
{
	size_t index;

	/* Each picture, once. */
	for (index = 0; index < frame->count; index++) {
		if (frame->layers[index].picture != NULL)
			browser_video_picture_release(frame->layers[index].picture);
		frame->layers[index].picture = NULL;
	}
	frame->count = 0;
}

/* The video's release of a picture: the picture is given back to the view. */
static void
video_give(
	void *context)
{
	browser_video_picture_release(context);
}

/*
 * Describes a picture the view handed over for the video.  Returns 0, or an
 * error number (the picture is then the caller's to give back).
 */
static int
video_picture(
	struct browser_video_picture *picture,
	struct kl_video_picture *out)
{
	struct browser_video_scanout scanout;
	int error;

	/* What the system says of the picture's image. */
	error = browser_video_picture_scanout(picture, &scanout);
	if (error != 0)
		return error;

	/* The video's description of it; the picture is given back by the video. */
	memset(out, 0, sizeof(*out));
	out->fd = scanout.fd;
	out->description = scanout.description;
	out->description_size = scanout.description_size;
	out->image_width = scanout.image_width;
	out->image_height = scanout.image_height;
	out->x = scanout.x;
	out->y = scanout.y;
	out->width = scanout.width;
	out->height = scanout.height;
	out->identity = scanout.identity;
	out->slot = scanout.slot;
	out->release = video_give;
	out->context = picture;
	return 0;
}

/*
 * Places the video as a frame's layers say, on the thread that places: the
 * layer shown is placed with its picture (when it has a new one), a layer
 * that went is hidden.  Every picture of the layers is the video's or given
 * back.  Returns nonzero when the place changed (the video then waits for the
 * window's commit).
 */
static int
video_place(
	struct shell_video *video,
	struct browser_video_layer *layers,
	size_t count)
{
	struct kl_video_place place;
	struct kl_video_picture picture;
	struct browser_video_layer *layer;
	struct browser_video_picture *held;
	size_t index;
	size_t chosen;
	uint64_t area;
	uint64_t identity;
	int have;
	int changed;
	int error;

	/* The layer shown (the video has one), and the others' pictures given back. */
	chosen = count;
	for (index = 0; index < count; index++) {
		if (!layers[index].shown)
			continue;
		if (chosen == count) {
			chosen = index;
			continue;
		}
		if (layers[index].picture != NULL)
			browser_video_picture_release(layers[index].picture);
		layers[index].picture = NULL;
	}

	/* No layer shown: a video shown is hidden, once. */
	if (chosen == count) {
		for (index = 0; index < count; index++) {
			if (layers[index].picture != NULL)
				browser_video_picture_release(layers[index].picture);
			layers[index].picture = NULL;
		}
		if (count == 0 || !video->shown)
			return 0;

		/* It goes with the frame that has no hole. */
		video_commit_wait(video);
		memset(&place, 0, sizeof(place));
		error = kl_video_place(video->kl, &place, NULL);
		if (error != 0)
			video_error(video, error);
		video->shown = 0;
		video->used = 1;
		video->sync = 1;
		video->place = place;

		/* It was shown until now, however long ago a frame placed it: the allowance is kept from here. */
		video->seen_us = kl_clock_us();
		return 1;
	}

	/* The place of the hole, and the picture to show when the layer has a new one. */
	layer = &layers[chosen];
	memset(&place, 0, sizeof(place));
	place.shown = 1;
	place.x = layer->x;
	place.y = layer->y;
	place.width = layer->width;
	place.height = layer->height;
	place.src_x = layer->src_x;
	place.src_y = layer->src_y;
	place.src_width = layer->src_width;
	place.src_height = layer->src_height;
	held = layer->picture;
	layer->picture = NULL;
	have = 0;
	identity = video->identity;
	if (held != NULL) {
		error = video_picture(held, &picture);
		if (error == 0) {
			have = 1;
			identity = picture.identity;
		} else {
			browser_video_picture_release(held);
		}
	}

	/* A layer is shown now: the allowance is kept, and is of use. */
	video->fruitless = 0;
	video->seen_us = kl_clock_us();
	changed = !video->shown || !video_same(&place, &video->place);

	/* A compositor that told no format since it refused a picture: a picture for a hole of another size, or of another decoder, asks for a surface made again (without one the surface would stay empty). */
	area = (uint64_t)place.width * (uint64_t)place.height;
	if (have && video->used && video->area != 0U && portable_atomic_load(&video->lost, PORTABLE_ACQUIRE)) {
		if ((video->have_identity && identity != video->identity) ||
		    area * VIDEO_RESET_DENOMINATOR >= video->area * VIDEO_RESET_NUMERATOR ||
		    video->area * VIDEO_RESET_DENOMINATOR >= area * VIDEO_RESET_NUMERATOR) {
			error = kl_video_reset(video->kl);
			if (error != 0)
				video_error(video, error);
			changed = 1;
		}
	}
	if (have || area == 0U)
		video->area = area;
	if (have) {
		video->identity = identity;
		video->have_identity = 1;
	}

	/* Nothing to tell: the same place, and no new picture. */
	if (!changed && !have)
		return 0;

	/* A new place goes with this frame's commit, not with the one before it. */
	if (changed)
		video_commit_wait(video);

	/* The place, and the picture (the video's from the call on). */
	error = kl_video_place(video->kl, &place, have ? &picture : NULL);
	if (error != 0)
		video_error(video, error);
	video->used = 1;
	video->shown = 1;
	video->place = place;
	if (changed)
		video->sync = 1;
	return changed;
}

/* Whether two places are the same. */
static int
video_same(
	const struct kl_video_place *left,
	const struct kl_video_place *right)
{
	/* Each part of the place. */
	return left->shown == right->shown &&
	    left->x == right->x &&
	    left->y == right->y &&
	    left->width == right->width &&
	    left->height == right->height &&
	    left->src_x == right->src_x &&
	    left->src_y == right->src_y &&
	    left->src_width == right->src_width &&
	    left->src_height == right->src_height;
}

/*
 * Handles the video's refusal of a place or a picture: too many pictures in
 * use is only a picture lost; any other error says so (a few times) and
 * tells the view the compositor can show nothing, so the video is drawn into
 * the frame again.
 */
static void
video_error(
	struct shell_video *video,
	int error)
{
	/* Too many pictures in use: the picture was given back, and the layer stays. */
	if (error == ENOSPC)
		return;

	/* The first few are said. */
	if (video->told < VIDEO_TOLD_MAX) {
		video->told++;
		printf("ZBROWSER ERROR video error=%d\n", error);
		fflush(stdout);
	}

	/* The view takes the video back into its frame. */
	browser_view_set_video_caps(video->view, NULL);
}

/* The window's commit was sent: the video shows its commits by itself from now on. */
static void
video_placed(
	struct shell_video *video)
{
	/* The video, and what waited for the commit is done. */
	kl_video_placed(video->kl);
	video->sync = 0;
	video->await = -1;
}

/* The GPU's way: the commit the last place waited for was sent when its fence signaled. */
static void
video_poll(
	struct shell_video *video)
{
	int status;

	/* A place that waits for a fence: its present is done, or the fence was given up and the next frame carries another. */
	if (!video->sync || video->await < 0)
		return;
	status = shell_present_fence_signaled(video->present, video->await);
	if (status > 0)
		video_placed(video);
	else if (status < 0)
		video->await = -1;
}

/* The GPU's way: waits until the window's commits so far were sent, before the video is told a new place. */
static void
video_commit_wait(
	struct shell_video *video)
{
	/* The CPU's way commits the window on this thread: nothing is left to be sent. */
	if (video->present == NULL)
		return;

	/* The present before the one about to be made. */
	shell_present_commit_wait(video->present, VIDEO_COMMIT_NS);
}

/*
 * Shows a new picture of the layer shown, where it was placed.  In the GPU's
 * way a place that waits for the window's commit first waits a little for its
 * fence, and the picture is left for the commit when it does not come.  When
 * the video waits and no commit is awaited, *redraw is set: a frame's commit
 * shows the picture.
 */
static void
video_show(
	struct shell_video *video,
	struct browser_video_layer *layer,
	int *redraw)
{
	struct kl_video_picture picture;
	int status;
	int error;

	/* The picture's description (a picture the system does not describe is given back). */
	error = video_picture(layer->picture, &picture);
	if (error != 0) {
		browser_video_picture_release(layer->picture);
		layer->picture = NULL;
		return;
	}

	/* The commit of the place, when its fence is near. */
	if (video->present != NULL && video->sync && video->await >= 0) {
		status = shell_present_fence_wait(video->present, video->await, VIDEO_WAIT_NS);
		if (status > 0)
			video_placed(video);
		else if (status < 0)
			video->await = -1;
	}

	/* A place that no commit is awaited for needs one. */
	if (video->used && video->sync && video->await < 0)
		*redraw = 1;

	/* The picture, the video's from the call on. */
	video->identity = picture.identity;
	video->have_identity = 1;
	error = kl_video_show(video->kl, &picture);
	layer->picture = NULL;
	if (error != 0)
		video_error(video, error);
}
