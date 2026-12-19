/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A video shown under a window (KL_VERSION 119): a surface of its own, a
 * sub-surface placed below the window's, whose buffers are the decoded
 * pictures of the GPU (the compositor's kl_gpu_buffer_v1 makes a buffer of a
 * picture's descriptor).  The window's frame has a hole where the video is,
 * so the compositor's overlay can put the picture on a plane under it.
 *
 * Calls may come from the window's drawing thread and the thread that runs
 * the window's events; one lock guards the video's state and the requests it
 * sends.  A buffer is made once for each picture's image (identity and
 * slot) and kept while the compositor may read it: it is destroyed only by
 * the thread that runs the window's events, after the compositor has given
 * it back, so that a proxy is never destroyed under a thread that looks one
 * up.  A picture is given back, by the call it came with, exactly once and
 * with the lock not held.
 */

#include "window.h"
#include "video-place.h"

#include "userland/desktop/libwayland/keiland-gpu-buffer-v1-client-protocol.h"
#include "userland/desktop/libwayland/viewporter-client-protocol.h"

#include <keiland/keiland.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most buffers a video keeps made (the compositor's overlay holds a few more than it shows). */
#define VIDEO_LIVE_MAX		20U

/* The most pictures one call gives back: the one it was given, the one it replaces, and each kept when the video closes. */
#define VIDEO_GIVES_MAX		(VIDEO_LIVE_MAX + 2U)

/* How many places that no hole fits are told on stderr (the first few of a video). */
#define VIDEO_TOLD_MAX		8U

/*
 * One buffer the video made, for the image of a decoder's picture: the
 * image (identity and slot), the buffer, whether the compositor may be
 * reading it for a picture that is still held, and whether its decoder's
 * images were replaced (it is destroyed once the compositor gives it
 * back).  The picture held is given back when the compositor gives the
 * buffer back or the same buffer is attached again.
 */
struct video_record {
	struct video_record *next;
	uint64_t identity;
	uint32_t slot;
	struct wl_buffer *buffer;
	int attached;
	int retired;
	void (*release)(void *context);
	void *context;
};

/* The pictures one call gives back once the lock is let go. */
struct video_gives {
	unsigned count;
	void (*release[VIDEO_GIVES_MAX])(void *context);
	void *context[VIDEO_GIVES_MAX];
};

/*
 * One window's video, from kl_video_open to kl_video_close: the window,
 * its child surface with the sub-surface and viewport that place it, the
 * buffers made, and what was sent last (so that only a change is sent).
 */
struct kl_video {
	struct kl_window *window;
	struct keiui_lock lock;
	struct wl_surface *surface;
	struct wl_subsurface *subsurface;
	struct wp_viewport *viewport;

	/* The buffers made, how many, and the decoder whose images they are. */
	struct video_record *records;
	unsigned live;
	uint64_t identity;
	int identity_set;

	/* Whether the sub-surface shows its own commits at once (desynchronized), and whether it holds a buffer. */
	int desync;
	int has_buffer;

	/* The picture's part last shown, in the image's pixels. */
	int have_visible;
	uint32_t visible_x;
	uint32_t visible_y;
	uint32_t visible_width;
	uint32_t visible_height;

	/* The geometry of the last place that was shown, if there is one. */
	int have_geometry;
	struct keiui_video_geometry geometry;

	/* What was sent last: whether the video is shown, its place and size, and its source. */
	int sent_shown;
	int32_t sent_x;
	int32_t sent_y;
	uint32_t sent_width;
	uint32_t sent_height;
	wl_fixed_t sent_source[4];

	/* How many places that no hole fits were told. */
	unsigned told;
};

static void video_release_call(void (*release)(void *context), void *context);
static void video_give_add(struct video_gives *gives, void (*release)(void *context), void *context);
static void video_give_run(struct video_gives *gives);
static int video_surface_make(struct kl_video *video);
static void video_surface_free(struct kl_video *video);
static struct video_record *video_record_find(struct kl_video *video, uint64_t identity, uint32_t slot);
static struct video_record *video_record_buffer(struct kl_video *video, struct wl_buffer *buffer);
static void video_record_free(struct kl_video *video, struct video_record *record);
static void video_sweep(struct kl_video *video);
static int video_ever(struct kl_video *video);
static int video_picture_check(const struct kl_video_picture *picture);
static int video_take(struct kl_video *video, const struct kl_video_picture *picture, struct video_record **record, struct video_gives *gives);
static void video_buffer_released(void *data, struct wl_buffer *buffer);
static void video_source(struct kl_video *video, const struct keiui_video_geometry *geometry, wl_fixed_t *source);
static void video_apply(struct kl_video *video, const struct keiui_video_geometry *geometry, struct video_record *record, int resync);
static void video_hide(struct kl_video *video);
static int video_show_locked(struct kl_video *video, const struct kl_video_picture *picture, int resync, const struct keiui_video_geometry *geometry, struct video_gives *gives);

/* The buffers' release: the compositor no longer reads the picture's image. */
static const struct wl_buffer_listener video_buffer_listener = {
	video_buffer_released
};

/*
 * Makes the video of a window (the thread that runs the window's events
 * calls it).  Returns 0, or EINVAL, ENOTSUP (the window has none: the
 * compositor shows no overlay, or the window is not on this system's
 * Wayland), ENOMEM.
 */
int
kl_video_open(
	struct kl_window *window,
	struct kl_video **video)
{
	struct kl_video *made;
	int error;

	/* Refuses a call without a window or somewhere to put the video. */
	if (window == NULL || video == NULL)
		return EINVAL;

	/* A compositor that tells the overlay, and the objects that place a surface under the window's. */
	if (window->video_factory == NULL || window->subcompositor == NULL || window->viewporter == NULL)
		return ENOTSUP;
	if (window->compositor == NULL || window->surface == NULL)
		return ENOTSUP;

	/* Allocates the video. */
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;

	/* Makes the lock that guards its state. */
	made->window = window;
	error = keiui_lock_open(&made->lock);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Makes the surface, in step with the window's commits until the first frame says otherwise. */
	error = video_surface_make(made);
	if (error != 0) {
		keiui_lock_close(&made->lock);
		free(made);
		return error;
	}

	/* Succeeded: the video is the caller's. */
	*video = made;
	return 0;
}

/*
 * Places the video and shows a picture in it: the picture may be NULL, which
 * keeps the one shown.  The place takes effect with the window's next commit
 * (the video stays in step with the window's frame until kl_video_placed),
 * so a window calls it before the frame whose hole it matches is shown.  A
 * picture is the video's from the call on, also when it fails.  Returns 0,
 * EINVAL, ENOMEM, ENOSPC (too many pictures are in use: the picture was
 * given back), or EPROTO.
 */
int
kl_video_place(
	struct kl_video *video,
	const struct kl_video_place *place,
	const struct kl_video_picture *picture)
{
	struct keiui_video_geometry geometry;
	struct video_gives gives;
	int error;

	/* Refuses a call without a video or a place; its picture is given back. */
	if (video == NULL || place == NULL) {
		if (picture != NULL)
			video_release_call(picture->release, picture->context);
		return EINVAL;
	}

	/* The video's state, which the window's threads share. */
	gives.count = 0U;
	error = 0;
	keiui_lock_take(&video->lock);

	if (!place->shown) {
		/* A video that is not shown takes no picture: the one given goes back, and the surface is emptied. */
		if (picture != NULL)
			video_give_add(&gives, picture->release, picture->context);
		video->have_geometry = 0;
		video_hide(video);
	} else {
		/* Finds the surface the compositor's rounding turns into pixels that cover the hole. */
		error = keiui_video_geometry(video->window->scale120, video->window->pixel_width, video->window->pixel_height, place, &geometry);
		if (error != 0) {
			if (picture != NULL)
				video_give_add(&gives, picture->release, picture->context);
		} else {
			video->geometry = geometry;
			video->have_geometry = 1;

			/* A hole no place fits is covered all the same; a few of the first are told. */
			if (!geometry.exact && video->told < VIDEO_TOLD_MAX) {
				video->told++;
				(void)fprintf(stderr, "KEILAND VIDEO_PLACE hole=%d,%d+%ux%u surface=%d,%d+%ux%u scale=%u window=%ux%u\n", place->x, place->y, place->width, place->height, geometry.x, geometry.y, geometry.width, geometry.height, video->window->scale120, video->window->pixel_width, video->window->pixel_height);
			}

			error = video_show_locked(video, picture, 1, &geometry, &gives);
		}
	}

	keiui_lock_give(&video->lock);

	/* Gives the pictures back, with the lock let go. */
	video_give_run(&gives);

	/* Reports whether the place was made. */
	if (error != 0)
		return error;

	/* Succeeded: the place and the picture are the video's. */
	return 0;
}

/*
 * Tells that the commit of the window's frame has been sent: the video is
 * shown by itself from now on, and kl_video_show shows a picture at once.
 */
void
kl_video_placed(
	struct kl_video *video)
{
	/* A call without a video does nothing. */
	if (video == NULL)
		return;

	/* The sub-surface shows its commits at once from now on, and what it holds is applied. */
	keiui_lock_take(&video->lock);

	if (!video->desync && video->subsurface != NULL) {
		wl_subsurface_set_desync(video->subsurface);
		video->desync = 1;
		(void)wl_display_flush(video->window->display);
	}

	keiui_lock_give(&video->lock);
}

/*
 * Shows a picture in the place of the last kl_video_place, with the same
 * results (a picture is the video's from the call on).
 */
int
kl_video_show(
	struct kl_video *video,
	const struct kl_video_picture *picture)
{
	struct video_gives gives;
	int error;

	/* Refuses a call without a video or a picture; a picture given is given back. */
	if (video == NULL || picture == NULL) {
		if (picture != NULL)
			video_release_call(picture->release, picture->context);
		return EINVAL;
	}

	/* The video's state, which the window's threads share. */
	gives.count = 0U;
	keiui_lock_take(&video->lock);

	if (!video->have_geometry) {
		/* The video is not placed: nothing shows a picture. */
		video_give_add(&gives, picture->release, picture->context);
		error = 0;
	} else {
		/* Shows the picture where the video was placed, without waiting for the window's commit. */
		error = video_show_locked(video, picture, 0, &video->geometry, &gives);
	}

	keiui_lock_give(&video->lock);

	/* Gives the pictures back, with the lock let go. */
	video_give_run(&gives);

	/* Reports whether the picture was shown. */
	if (error != 0)
		return error;

	/* Succeeded: the picture is the video's. */
	return 0;
}

/*
 * Makes the video's surface again, which the compositor may have lost track
 * of when it refused a picture (the pictures stay valid).  The place is the
 * next kl_video_place's.  Returns 0, ENOTSUP or ENOMEM.
 */
int
kl_video_reset(
	struct kl_video *video)
{
	int error;

	/* Refuses a call without a video. */
	if (video == NULL)
		return EINVAL;

	/* Makes the surface again; nothing of the old one was sent to the new. */
	keiui_lock_take(&video->lock);

	video_surface_free(video);
	video->have_geometry = 0;
	error = video_surface_make(video);

	keiui_lock_give(&video->lock);

	/* Reports whether the surface could be made. */
	if (error != 0)
		return error;

	/* Succeeded: a surface the compositor has not seen. */
	return 0;
}

/*
 * Closes the video (the thread that runs the window's events calls it,
 * before the window is closed): the pictures not given back are given back.
 */
void
kl_video_close(
	struct kl_video *video)
{
	struct video_gives gives;
	struct video_record *record;

	/* A call without a video does nothing. */
	if (video == NULL)
		return;

	/* Destroys the surface first, so the compositor reads none of the buffers, then each buffer. */
	gives.count = 0U;
	keiui_lock_take(&video->lock);

	video_surface_free(video);
	for (record = video->records;
	     record != NULL;
	     record = video->records) {
		if (record->attached)
			video_give_add(&gives, record->release, record->context);
		record->attached = 0;
		video_record_free(video, record);
	}

	keiui_lock_give(&video->lock);

	/* Gives the pictures back, with the lock let go, and lets the video go. */
	video_give_run(&gives);
	keiui_lock_close(&video->lock);
	free(video);
}

/* Calls a picture's release, which a picture may not have. */
static void
video_release_call(
	void (*release)(void *context),
	void *context)
{
	/* A picture whose owner needs no word. */
	if (release == NULL)
		return;

	/* Gives the picture back to its owner. */
	release(context);
}

/* Notes a picture to give back once the lock is let go. */
static void
video_give_add(
	struct video_gives *gives,
	void (*release)(void *context),
	void *context)
{
	/* The list is as long as the pictures one call can hold. */
	if (gives->count >= VIDEO_GIVES_MAX)
		return;

	/* Keeps the picture's release and its context. */
	gives->release[gives->count] = release;
	gives->context[gives->count] = context;
	gives->count++;
}

/* Gives the noted pictures back. */
static void
video_give_run(
	struct video_gives *gives)
{
	unsigned index;

	/* Calls each release, in the order the pictures were noted. */
	for (index = 0U;
	     index < gives->count;
	     index++)
		video_release_call(gives->release[index], gives->context[index]);
	gives->count = 0U;
}

/*
 * Makes the child surface, its sub-surface below the window's, the
 * viewport that scales and crops it, and an empty input region (the
 * pointer goes to the window).  The sub-surface starts synchronized with
 * the window.  Returns 0, or ENOMEM.
 */
static int
video_surface_make(
	struct kl_video *video)
{
	struct kl_window *window;
	struct wl_region *region;

	/* Makes the surface and gives it the sub-surface role under the window's surface. */
	window = video->window;
	video->surface = wl_compositor_create_surface(window->compositor);
	if (video->surface == NULL)
		return ENOMEM;
	video->subsurface = wl_subcompositor_get_subsurface(window->subcompositor, video->surface, window->surface);
	if (video->subsurface == NULL) {
		video_surface_free(video);
		return ENOMEM;
	}

	/* Puts the surface below the window's own, which has the hole the video shows through. */
	wl_subsurface_place_below(video->subsurface, window->surface);

	/* Makes the viewport that sets the surface's size and the part of the picture it shows. */
	video->viewport = wp_viewporter_get_viewport(window->viewporter, video->surface);
	if (video->viewport == NULL) {
		video_surface_free(video);
		return ENOMEM;
	}

	/* Takes no input: the surface's region is empty, so the pointer and touch go to the window. */
	region = wl_compositor_create_region(window->compositor);
	if (region == NULL) {
		video_surface_free(video);
		return ENOMEM;
	}
	wl_surface_set_input_region(video->surface, region);
	wl_region_destroy(region);

	/* Succeeded: a surface in step with the window, with nothing shown yet. */
	return 0;
}

/*
 * Destroys the child surface and what places it, and forgets what was sent
 * to them.  The buffers stay: the compositor gives each back.
 */
static void
video_surface_free(
	struct kl_video *video)
{
	/* The viewport and the role go before the surface they belong to. */
	if (video->viewport != NULL)
		wp_viewport_destroy(video->viewport);
	video->viewport = NULL;
	if (video->subsurface != NULL)
		wl_subsurface_destroy(video->subsurface);
	video->subsurface = NULL;
	if (video->surface != NULL)
		wl_surface_destroy(video->surface);
	video->surface = NULL;

	/* A new surface is synchronized, empty, and has been sent nothing. */
	video->desync = 0;
	video->has_buffer = 0;
	video->sent_shown = 0;
	video->sent_x = 0;
	video->sent_y = 0;
	video->sent_width = 0U;
	video->sent_height = 0U;
	memset(video->sent_source, 0, sizeof(video->sent_source));
}

/* Reports the buffer made for an image, or NULL. */
static struct video_record *
video_record_find(
	struct kl_video *video,
	uint64_t identity,
	uint32_t slot)
{
	struct video_record *record;

	/* Looks at each buffer made. */
	for (record = video->records;
	     record != NULL;
	     record = record->next) {
		if (record->identity == identity && record->slot == slot)
			return record;
	}

	/* Succeeded: there is none for the image. */
	return NULL;
}

/* Reports the record of a buffer the compositor named, or NULL. */
static struct video_record *
video_record_buffer(
	struct kl_video *video,
	struct wl_buffer *buffer)
{
	struct video_record *record;

	/* Looks at each buffer made. */
	for (record = video->records;
	     record != NULL;
	     record = record->next) {
		if (record->buffer == buffer)
			return record;
	}

	/* Succeeded: it is none of this video's. */
	return NULL;
}

/* Destroys a record's buffer and takes the record out of the video; only the thread that runs the window's events does. */
static void
video_record_free(
	struct kl_video *video,
	struct video_record *record)
{
	struct video_record **link;

	/* Takes the record out of the list. */
	for (link = &video->records;
	     *link != NULL;
	     link = &(*link)->next) {
		if (*link == record) {
			*link = record->next;
			break;
		}
	}

	/* Destroys the buffer, which the compositor no longer reads, and the record. */
	if (record->buffer != NULL)
		wl_buffer_destroy(record->buffer);
	free(record);
	video->live--;
}

/* Destroys the buffers whose decoder's images were replaced and that the compositor has given back. */
static void
video_sweep(
	struct kl_video *video)
{
	struct video_record *record;
	struct video_record *next;

	/* Looks at each buffer made. */
	for (record = video->records;
	     record != NULL;
	     record = next) {
		next = record->next;
		if (record->retired && !record->attached)
			video_record_free(video, record);
	}
}

/* Reports whether the compositor ever told an NV12 overlay: its pictures are offered only after that. */
static int
video_ever(
	struct kl_video *video)
{
	struct kl_window *window;
	int ever;

	/* Reads what the window's thread keeps. */
	window = video->window;
	keiui_lock_take(&window->video_lock);

	ever = window->video_ever_nv12;

	keiui_lock_give(&window->video_lock);

	/* Succeeded: whether an NV12 overlay was told. */
	return ever;
}

/* Refuses a picture that does not describe an image and a part of it. */
static int
video_picture_check(
	const struct kl_video_picture *picture)
{
	/* An image to import: its descriptor and description. */
	if (picture->fd < 0 || picture->description == NULL || picture->description_size == 0U)
		return EINVAL;

	/* A part of the image to show. */
	if (picture->width == 0U || picture->height == 0U)
		return EINVAL;
	if (picture->x > picture->image_width || picture->width > picture->image_width - picture->x)
		return EINVAL;
	if (picture->y > picture->image_height || picture->height > picture->image_height - picture->y)
		return EINVAL;

	/* Succeeded: the picture is as it should be. */
	return 0;
}

/*
 * Takes a picture: finds or makes the buffer of its image, keeps the picture
 * until the compositor gives the buffer back (a picture the same buffer held
 * is given back), and takes the part of the image it shows.  A picture that
 * cannot be taken is given back.  Returns 0, EINVAL, ENOTSUP (no NV12
 * overlay was ever told), ENOSPC (too many buffers are made), ENOMEM.
 */
static int
video_take(
	struct kl_video *video,
	const struct kl_video_picture *picture,
	struct video_record **taken,
	struct video_gives *gives)
{
	struct video_record *record;
	struct wl_array metadata;
	int error;
	int ever;

	/* Refuses a picture that is not one, and one before the compositor told an NV12 overlay. */
	error = video_picture_check(picture);
	if (error != 0) {
		video_give_add(gives, picture->release, picture->context);
		return error;
	}
	ever = video_ever(video);
	if (!ever) {
		video_give_add(gives, picture->release, picture->context);
		return ENOTSUP;
	}

	/* The images of another decoder replace the ones made: those buffers go once the compositor gives them back. */
	if (!video->identity_set || video->identity != picture->identity) {
		for (record = video->records;
		     record != NULL;
		     record = record->next) {
			if (record->identity != picture->identity)
				record->retired = 1;
		}
		video->identity = picture->identity;
		video->identity_set = 1;
	}

	/* Makes a buffer of the image when none was made. */
	record = video_record_find(video, picture->identity, picture->slot);
	if (record == NULL) {
		if (video->live >= VIDEO_LIVE_MAX) {
			video_give_add(gives, picture->release, picture->context);
			return ENOSPC;
		}
		record = calloc(1, sizeof(*record));
		if (record == NULL) {
			video_give_add(gives, picture->release, picture->context);
			return ENOMEM;
		}

		/* The compositor makes the buffer of the image and its description, which it takes as they are. */
		metadata.size = picture->description_size;
		metadata.alloc = picture->description_size;
		memcpy(&metadata.data, &picture->description, sizeof(metadata.data));
		record->buffer = kl_gpu_buffer_v1_create_buffer(video->window->video_factory, picture->fd, &metadata);
		if (record->buffer == NULL) {
			free(record);
			video_give_add(gives, picture->release, picture->context);
			return ENOMEM;
		}
		error = wl_buffer_add_listener(record->buffer, &video_buffer_listener, video);
		if (error != 0) {
			wl_buffer_destroy(record->buffer);
			free(record);
			video_give_add(gives, picture->release, picture->context);
			return ENOMEM;
		}

		/* Keeps the buffer for the image's next pictures. */
		record->identity = picture->identity;
		record->slot = picture->slot;
		record->next = video->records;
		video->records = record;
		video->live++;
	}

	/* The buffer is in use again; the picture it held, if it still held one, is given back. */
	record->retired = 0;
	if (record->attached)
		video_give_add(gives, record->release, record->context);
	record->attached = 1;
	record->release = picture->release;
	record->context = picture->context;

	/* The part of the image the picture is. */
	video->visible_x = picture->x;
	video->visible_y = picture->y;
	video->visible_width = picture->width;
	video->visible_height = picture->height;
	video->have_visible = 1;

	/* Succeeded: the buffer holds the picture until the compositor gives it back. */
	*taken = record;
	return 0;
}

/*
 * The compositor gives a buffer back: it no longer reads the picture, which
 * is given back, and the buffers of replaced decoders that it has given back
 * are destroyed.  The thread that runs the window's events runs it.
 */
static void
video_buffer_released(
	void *data,
	struct wl_buffer *buffer)
{
	struct video_gives gives;
	struct video_record *record;
	struct kl_video *video;

	/* Finds the buffer's record, and notes its picture. */
	video = data;
	gives.count = 0U;
	keiui_lock_take(&video->lock);

	record = video_record_buffer(video, buffer);
	if (record != NULL && record->attached) {
		video_give_add(&gives, record->release, record->context);
		record->attached = 0;
		record->release = NULL;
		record->context = NULL;
	}
	video_sweep(video);

	keiui_lock_give(&video->lock);

	/* Gives the picture back, with the lock let go. */
	video_give_run(&gives);
}

/*
 * Makes the viewport's source, in the image's pixels, from the part of the
 * picture the geometry shows.  A side is never less than one 256th of a
 * pixel, which the protocol would refuse as empty.
 */
static void
video_source(
	struct kl_video *video,
	const struct keiui_video_geometry *geometry,
	wl_fixed_t *source)
{
	double values[4];
	int index;

	/* The part of the picture, from the shares of its width and height. */
	values[0] = (double)video->visible_x + geometry->src_x * (double)video->visible_width;
	values[1] = (double)video->visible_y + geometry->src_y * (double)video->visible_height;
	values[2] = geometry->src_width * (double)video->visible_width;
	values[3] = geometry->src_height * (double)video->visible_height;

	/* As the protocol's fixed numbers, a side at least a step long. */
	for (index = 0;
	     index < 4;
	     index++) {
		source[index] = wl_fixed_from_double(values[index]);
		if (index >= 2 && source[index] < 1)
			source[index] = 1;
	}
}

/*
 * Sends the video's place, source and picture to the compositor, and
 * commits the child surface: what changed from the last send is sent, and
 * a change of the place or the source puts the sub-surface back in step
 * with the window first, when the caller says so (the window's next commit
 * shows both).  A picture's buffer is attached; nothing is sent when
 * nothing changed and there is no picture.
 */
static void
video_apply(
	struct kl_video *video,
	const struct keiui_video_geometry *geometry,
	struct video_record *record,
	int resync)
{
	wl_fixed_t source[4];
	int different;
	int moved;
	int source_changed;

	/* Finds what changed from the last send. */
	video_source(video, geometry, source);
	moved = 0;
	if (!video->sent_shown || video->sent_x != geometry->x || video->sent_y != geometry->y)
		moved = 1;
	if (video->sent_width != geometry->width || video->sent_height != geometry->height)
		moved = 1;
	different = memcmp(video->sent_source, source, sizeof(source));
	source_changed = 0;
	if (!video->sent_shown || different != 0)
		source_changed = 1;

	/* Nothing changed and no picture came: the surface shows what it did. */
	if (!moved && !source_changed && record == NULL)
		return;

	/* A change of place or source shows with the window's commit, not before it. */
	if (resync && (moved || source_changed) && video->desync) {
		wl_subsurface_set_sync(video->subsurface);
		video->desync = 0;
	}

	/* The surface's place and size. */
	if (moved) {
		wl_subsurface_set_position(video->subsurface, geometry->x, geometry->y);
		wp_viewport_set_destination(video->viewport, (int32_t)geometry->width, (int32_t)geometry->height);
		video->sent_x = geometry->x;
		video->sent_y = geometry->y;
		video->sent_width = geometry->width;
		video->sent_height = geometry->height;
	}

	/* The part of the picture it shows. */
	if (source_changed) {
		wp_viewport_set_source(video->viewport, source[0], source[1], source[2], source[3]);
		memcpy(video->sent_source, source, sizeof(source));
	}
	video->sent_shown = 1;

	/* The picture, which the compositor shows with the commit. */
	if (record != NULL) {
		wl_surface_attach(video->surface, record->buffer, 0, 0);
		video->has_buffer = 1;
	}

	/* Commits the surface (applied at once, or with the window's commit while in step with it) and sends it. */
	wl_surface_damage(video->surface, 0, 0, (int32_t)geometry->width, (int32_t)geometry->height);
	wl_surface_commit(video->surface);
	(void)wl_display_flush(video->window->display);
}

/*
 * Takes the picture off the surface: the sub-surface is put in step with
 * the window and shows no buffer from the window's next commit.
 */
static void
video_hide(
	struct kl_video *video)
{
	/* Nothing is shown: nothing to take off. */
	if (video->surface == NULL || (!video->sent_shown && !video->has_buffer))
		return;

	/* The window's next commit hides the video together with the frame that has no hole. */
	if (video->desync) {
		wl_subsurface_set_sync(video->subsurface);
		video->desync = 0;
	}
	wl_surface_attach(video->surface, NULL, 0, 0);
	wl_surface_commit(video->surface);
	(void)wl_display_flush(video->window->display);
	video->has_buffer = 0;
	video->sent_shown = 0;
}

/*
 * Shows a picture (or the one held, when there is none) where the geometry
 * says, with the lock held.  A picture that cannot be shown is noted to be
 * given back.  Returns 0, or what video_take reports.
 */
static int
video_show_locked(
	struct kl_video *video,
	const struct kl_video_picture *picture,
	int resync,
	const struct keiui_video_geometry *geometry,
	struct video_gives *gives)
{
	struct video_record *record;
	int error;

	/* A video whose surface could not be made again shows nothing. */
	if (video->surface == NULL) {
		if (picture != NULL)
			video_give_add(gives, picture->release, picture->context);
		return ENOMEM;
	}

	/* Takes the picture; with none, there is a buffer to keep showing or nothing to show yet. */
	record = NULL;
	if (picture != NULL) {
		error = video_take(video, picture, &record, gives);
		if (error != 0)
			return error;
	} else if (!video->has_buffer) {
		return 0;
	}

	/* Sends the place, the source and the picture. */
	video_apply(video, geometry, record, resync);

	/* Succeeded: the video is shown where the geometry says. */
	return 0;
}
