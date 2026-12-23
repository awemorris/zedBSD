/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The presenter thread of a view of its own threads (view/presenter.h): its
 * loop and what it does with a picture it took.
 *
 * The loop claims, from the board's table, the engine whose next picture is
 * due first (waiting for its due time, or for an engine's wake), takes the
 * picture the engine has for now (media_engine_take: the latest whose time
 * has come), hands it on by the engine's route, and gives the engine back
 * with the time its next picture is due.
 */

#include "view/presenter.h"
#include "base/stats.h"
#include "base/thread.h"
#include "base/watch.h"

#include "userland/desktop/libmedia/media.h"

#include <errno.h>
#include <stdlib.h>

/* The stack of the presenter thread: a take, a wrapping of a picture and a post. */
#define PRESENTER_STACK		(512U * 1024U)

/*
 * The presenter thread of one board: the thread and the board it serves.
 * Made by view_presenter_start and ended by view_presenter_stop.
 */
struct view_presenter {
	struct wb_thread thread;
	struct view_video *video;
};

static void presenter_run(void *argument);
static void presenter_deliver(struct view_video *video, const struct view_video_work *work, struct media_frame *frame);
static void presenter_told(uint32_t layer, const char *way);

/*
 * Starts the presenter thread of a board; reports 0 with *presenter,
 * ENOMEM, or the thread's error (ENOTSUP when the program gave no threads).
 */
int
view_presenter_start(
	struct view_video *video,
	struct view_presenter **presenter)
{
	struct view_presenter *made;
	int error;

	/* The record. */
	*presenter = NULL;
	made = calloc(1, sizeof(*made));
	if (made == NULL)
		return ENOMEM;
	made->video = video;

	/* The board waits for engines again, the thread starts. */
	view_video_source_end(video, 0);
	error = wb_thread_start("browser-present", PRESENTER_STACK, presenter_run, made, &made->thread);
	if (error != 0) {
		free(made);
		return error;
	}

	/* Succeeded: the engines registered are taken from. */
	*presenter = made;
	return 0;
}

/*
 * Ends the presenter thread: a take under way is finished first, then the
 * thread ends and is joined.  The engines still registered stay in the
 * table, and nothing is taken from them any more.
 */
void
view_presenter_stop(
	struct view_presenter *presenter)
{
	/* A presenter that never started has nothing to end. */
	if (presenter == NULL)
		return;

	/* The thread leaves its wait, then goes. */
	view_video_source_end(presenter->video, 1);
	wb_thread_join(&presenter->thread);
	free(presenter);
}

/*
 * The presenter thread's loop: claim an engine, take its picture, hand it
 * on, give the engine back; until the board ends it.
 */
static void
presenter_run(
	void *argument)
{
	struct view_presenter *presenter;
	struct view_video_work work;
	struct media_status status;
	struct media_frame *frame;
	double next;
	int taken;

	/* Each engine whose picture is due. */
	presenter = argument;
	while (view_video_source_claim(presenter->video, &work)) {
		/* The picture whose time has come, when there is one. */
		frame = NULL;
		next = -1.0;
		taken = media_engine_take(work.engine, &frame, &next);

		/* It goes on by the route. */
		if (taken > 0 && frame != NULL)
			presenter_deliver(presenter->video, &work, frame);

		/* An engine that does not play has no next picture to wait for (its clock stands still): a wake is awaited. */
		if (next >= 0.0 && !(taken > 0 && frame != NULL)) {
			media_engine_status(work.engine, &status);
			if (status.state != MEDIA_PLAYING)
				next = -1.0;
		}

		/* The engine is the page's again (a removal may be waiting), with when to look at it next. */
		view_video_source_done(presenter->video, work.engine, taken > 0 && frame != NULL, next);
	}
}

/*
 * Hands a picture the presenter took on, by the engine's route.  A picture
 * the GPU holds on the layer route is posted to the layer; one that cannot
 * be shown there is given back and counted as refused.  A picture in the
 * CPU's memory is left for the drawing thread, which scales it when it
 * draws (the board's slot of the layer), and the program is asked to draw.
 * A picture that has nowhere to go (the GPU's picture on the CPU route,
 * which cannot be scaled, or a layer the board has no room for or that
 * ended) is given back and counted as unwanted.
 */
static void
presenter_deliver(
	struct view_video *video,
	const struct view_video_work *work,
	struct media_frame *frame)
{
	struct media_gpu_picture described;
	struct browser_video_picture *picture;

	/* Only a picture the GPU holds goes to the layer. */
	if (work->route == VIEW_VIDEO_ROUTE_LAYER && media_frame_gpu(frame, &described) == 0) {
		picture = view_video_picture_new(frame);
		if (picture == NULL) {
			media_frame_free(&frame);
			view_video_count(video, VIEW_VIDEO_COUNT_REFUSED);
			view_video_source_note(video, work->engine, VIEW_VIDEO_EVENT_REFUSED);
			return;
		}
		view_video_post(video, work->layer, picture);
		view_video_source_note(video, work->engine, VIEW_VIDEO_EVENT_GPU_SHOWN);
		view_video_count(video, VIEW_VIDEO_COUNT_PRESENTED);
		presenter_told(work->layer, "layer");
		return;
	}

	/* A picture in the CPU's memory is the drawing thread's to scale and draw; it ends the layer's picture the GPU held. */
	if (media_frame_gpu(frame, &described) != 0) {
		if (view_video_cpu_post(video, work->layer, frame) == 0) {
			view_video_source_cpu(video, work->engine);
			view_video_count(video, VIEW_VIDEO_COUNT_PRESENTED);
			presenter_told(work->layer, "window");
			return;
		}
	}

	/* Anything else has nowhere to go. */
	media_frame_free(&frame);
	view_video_count(video, VIEW_VIDEO_COUNT_UNWANTED);
}

/* Writes the line of a picture that was handed on, when the lines of the times of a page's loading are asked for. */
static void
presenter_told(
	uint32_t layer,
	const char *way)
{
	int64_t now;
	int asked;

	/* Nothing unless asked for. */
	asked = wb_watch_on();
	if (!asked)
		return;

	/* The line. */
	now = wb_stats_now_us();
	wb_watch_line("frame at=%lld layer=%u way=%s", (long long)now, (unsigned)layer, way);
}
