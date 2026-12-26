/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The board of a view's video layers (view/video.c): where the page's
 * thread leaves the pictures a video decoded on the GPU and the drawing
 * thread takes them, with the caps and the wake the program gave.  The
 * page's media post and retire; the view's drawing asks which layers have
 * a picture (view_video_state_open), has the renderer record where the
 * holes were (view_video_state_close), and the program's calls
 * (browser_view_video_layers, _next) hand the pictures on.
 *
 * The board also holds the table of the engines the view's presenter thread
 * (view/presenter.h) takes pictures from: the page registers an engine with
 * the layer it shows in, how the pictures go (the route) and the size they
 * are wanted at, and the presenter claims the engines whose pictures are
 * due, one at a time, and posts what it took.  The table is guarded by the
 * board's lock.
 *
 * A picture in the CPU's memory is left for the drawing thread: the
 * presenter posts the newest of a layer (view_video_cpu_post), and the
 * drawing thread scales it to the size its item is drawn at, when it draws
 * (view_video_cpu_picture, which the drawing's state gives the renderers),
 * so that the picture changes with the program's redraw (the board's
 * redraw call, view_video_set_redraw) and not with the page's frames.  A
 * renderer may draw the picture from its planes instead
 * (view_video_cpu_planes).  A layer takes its newest picture once in a
 * drawing, so that a drawing shows one picture however often it asks.
 */

#ifndef KEILAND_BROWSER_VIEW_VIDEO_H
#define KEILAND_BROWSER_VIEW_VIDEO_H

#include <browser/browser.h>

#include "paint/paint.h"

#include <stddef.h>
#include <stdint.h>

struct view_video;
struct media_engine;
struct media_frame;
struct img_bitmap;

/* What the program can show, as the page's media read it: nothing, something that is not an NV12 layer below the frame, or that. */
#define VIEW_VIDEO_CAPS_NONE		0
#define VIEW_VIDEO_CAPS_OTHER		1
#define VIEW_VIDEO_CAPS_NV12_BELOW	2

/* What view_video_count counts. */
#define VIEW_VIDEO_COUNT_PROMOTION	0
#define VIEW_VIDEO_COUNT_DEMOTION	1
#define VIEW_VIDEO_COUNT_REFUSED	2
#define VIEW_VIDEO_COUNT_PRESENTED	3	/* a picture the presenter took and handed on */
#define VIEW_VIDEO_COUNT_UNWANTED	4	/* a picture the presenter took and had nowhere to give */

/* How the presenter hands the pictures of an engine on (the route of a registered engine). */
#define VIEW_VIDEO_ROUTE_LAYER	0	/* the pictures the GPU holds go to the engine's layer */
#define VIEW_VIDEO_ROUTE_CPU	1	/* the pictures in the CPU's memory are scaled to the wanted size */

/* The most engines the presenter's table holds at once. */
#define VIEW_VIDEO_SOURCES	32U

/* The board of a view, made with the view of its own threads and ended with it. */
int view_video_create(struct view_video **video);
void view_video_destroy(struct view_video *video);

/* The board of a view (view.c), NULL for a view of the caller's thread. */
struct view_video *view_video_of(const struct browser_view *view);

/* The pages' side: the view's page and its frames' pages, each on its own thread (a layer is used by the page that made it). */
uint32_t view_video_layer_new(struct view_video *video);
int view_video_caps(struct view_video *video, int width, int height);
int view_video_claim(struct view_video *video, uint32_t layer);
void view_video_unclaim(struct view_video *video, uint32_t layer);
struct browser_video_picture *view_video_picture_new(struct media_frame *frame);
void view_video_post(struct view_video *video, uint32_t layer, struct browser_video_picture *picture);
void view_video_retire(struct view_video *video, uint32_t layer);
void view_video_layer_release(struct view_video *video, uint32_t layer);
void view_video_gauges(struct view_video *video, unsigned hold, uint64_t waits, int readback);
void view_video_count(struct view_video *video, int what);

/*
 * The pictures in the CPU's memory.  view_video_cpu_post gives a layer its
 * newest picture (the one posted and not drawn before is let go); it
 * returns 0 with the picture the board's, ENOSPC when the board has no
 * room for another layer, or ECANCELED for a layer that ended (the
 * picture is still the caller's).  view_video_cpu_info tells whether the
 * layer has one and the size of the newest (the video's own, in pixels)
 * with how many were posted, 0 for a layer that has none or ended, for the
 * page to follow the video's size by.  A layer's pictures end with
 * view_video_retire.
 */
int view_video_cpu_post(struct view_video *video, uint32_t layer, struct media_frame *frame);
int view_video_cpu_info(struct view_video *video, uint32_t layer, int *width, int *height, uint64_t *posted);

/*
 * view_video_cpu_hold lends the page's thread the newest picture a layer has in the CPU's memory: 1 with *frame a
 * reference of the caller's (freed with media_frame_free, on any thread) and *serial the posting it came with, or 0 for
 * a layer that has none or ended.
 */
int view_video_cpu_hold(struct view_video *video, uint32_t layer, struct media_frame **frame, uint64_t *serial);

/* The call that asks the program to draw the latest committed frame again (its frame_wake), made when a picture came; any thread, no call into the view. */
void view_video_set_redraw(struct view_video *video, void (*redraw)(void *context), void *context);

/*
 * The drawing's own (paint_video_state.picture, the board as its context):
 * the layer's newest picture scaled to a width and height in pixels, drawn
 * again only when the picture or the size changed; one without pixels before
 * the first picture (nothing is drawn), NULL for none of the CPU's.
 */
const struct img_bitmap *view_video_cpu_picture(void *video, uint32_t layer, int width, int height);

/*
 * The drawing's own (paint_video_state.planes): the planes of the layer's
 * newest picture in the CPU's memory with its serial, 1; or 0 when the
 * renderer is to ask view_video_cpu_picture instead (no such picture, or one
 * that has no planes).  The pointers live until the drawing ends.
 */
int view_video_cpu_planes(void *video, uint32_t layer, struct paint_video_planes *planes);

/*
 * The presenter's table.  An engine is registered by the page's thread with
 * its layer, route and the size its pictures are wanted at; it is taken
 * from by the presenter's thread alone while it is registered, and a
 * removal returns only when no take or post of it is under way, so the
 * page may close the engine after it.
 */
struct view_video_work {
	struct media_engine *engine;
	uint32_t layer;
	int route;
	int width;
	int height;
};

int view_video_source_add(struct view_video *video, struct media_engine *engine, uint32_t layer, int route, int width, int height);
int view_video_source_update(struct view_video *video, struct media_engine *engine, int route, int width, int height);
void view_video_source_remove(struct view_video *video, struct media_engine *engine);

/*
 * What the presenter tells the page of a registered engine's pictures: a picture the GPU holds was posted to its layer, the
 * a picture in the CPU's memory came after one the GPU held (or while the engine's route is the CPU's, ending the layer's
 * side when it was shown), or a picture could not be shown by the layer.  The page asks for them (and forgets them) once in its round.
 */
#define VIEW_VIDEO_EVENT_GPU_SHOWN		1U
#define VIEW_VIDEO_EVENT_CPU			2U
#define VIEW_VIDEO_EVENT_REFUSED		4U

void view_video_source_note(struct view_video *video, struct media_engine *engine, unsigned event);
void view_video_source_cpu(struct view_video *video, struct media_engine *engine);
unsigned view_video_source_events(struct view_video *video, struct media_engine *engine);
int view_video_source_busy(struct view_video *video, struct media_engine *engine);

/* The engine's wake (a media_wake_function whose context is the board): every registered engine is looked at again at once. */
void view_video_source_wake(void *video);

/* The presenter's thread's side: claims the engine whose pictures are due next (waiting for one; 0 when ended), and gives it back with whether a picture was taken and when the next is due. */
int view_video_source_claim(struct view_video *video, struct view_video_work *work);
void view_video_source_done(struct view_video *video, struct media_engine *engine, int taken, double next);
void view_video_source_end(struct view_video *video, int ended);

/* The view's drawing: before the renderer (what has a picture) and after it (where the holes were). */
void view_video_state_open(struct view_video *video, uint64_t serial, struct paint_video_state *state);
void view_video_state_close(struct view_video *video, const struct paint_video_state *state, int drawn);

/* The counters of the board, for browser_view_stats. */
struct view_video_counts {
	int64_t layer_frames;
	int64_t posted;
	int64_t replaced;
	int64_t promotions;
	int64_t demotions;
	int64_t refused;
	int64_t gpu_hold;
	int64_t gpu_waits;
	int64_t gpu_readback;
	int64_t presented;
	int64_t unwanted;
	int64_t cpu_posted;
	int64_t cpu_replaced;
	int64_t cpu_scaled;
};

void view_video_counts(const struct view_video *video, struct view_video_counts *counts);

#endif
