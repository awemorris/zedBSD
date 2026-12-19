/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The presenter thread of a view of its own threads ("browser-present"),
 * shared by front.c and presenter.c and by nobody else.
 *
 * The presenter takes the pictures of the videos whose engines the page
 * registered on the view's board (view_video_source_add) when they are
 * due, and hands them on: a picture the GPU holds goes to its layer
 * (view_video_post).  It runs on its own, so a video goes on while the
 * page's thread is busy with a script; the page's thread only registers
 * and removes engines, and plays, pauses and seeks them.
 *
 * Which thread touches what: the engine's picture functions (take, and the
 * caller's own state of the engine, the scaler and the sizes) are the
 * presenter's alone while the engine is registered, one at a time; the
 * page's thread calls the engine's play, pause, seek, rate and status, and
 * removes the engine from the table (view_video_source_remove, which waits
 * for a take under way) before it closes it.
 */

#ifndef KEILAND_BROWSER_VIEW_PRESENTER_H
#define KEILAND_BROWSER_VIEW_PRESENTER_H

#include "view/video.h"

struct view_presenter;

/* The presenter thread of a board, started after the board is made, and ended (waiting for a take under way) before the board goes. */
int view_presenter_start(struct view_video *video, struct view_presenter **presenter);
void view_presenter_stop(struct view_presenter *presenter);

#endif
