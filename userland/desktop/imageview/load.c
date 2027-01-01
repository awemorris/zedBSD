/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The one image of Image Viewer being read ahead of being shown.  The helper
 * that decodes it runs apart (iv_image_begin), so the window's thread only
 * looks at it: a look never waits, and copies at most a piece of the pixels.
 * Only one image is read at a time; starting another ends the first.
 *
 * When it is read, an image opened replaces the one shown with the folder
 * read for it, one read to be shown is shown, and a neighbour read ahead is
 * held (view.c).
 */

#include "imageview.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

static int load_look(struct iv_app *app);
static void load_place(struct iv_app *app);

/*
 * Starts reading the image in a file for a use, ending whatever is being
 * read.  For IV_LOAD_OPEN the caller has put the folder read for the file in
 * app->load.folder first (iv_load_cancel before that, which frees it).
 *
 * Returns 0 with the image being read, or ENOMEM.  An image refused at its
 * start is read as well: the next look finds it done, with its reason.
 */
int
iv_load_begin(
	struct iv_app *app,
	enum iv_load_use use,
	const char *path)
{
	struct iv_image *image;

	/* Only one is read at a time. */
	if (app->load.use != IV_LOAD_NONE)
		iv_load_cancel(app);

	/* Room for the image. */
	image = calloc(1, sizeof(*image));
	if (image == NULL)
		return ENOMEM;

	/* Starts the helper; a refusal is kept in the image, which the next look takes. */
	(void)iv_image_begin(image, path, app->max_dimension, &app->load.pending);
	app->load.use = use;
	app->load.image = image;
	app->load.started = iv_clock();
	app->load.slow = 0;

	/* Succeeded: the image is being read. */
	return 0;
}

/*
 * Gives up the image being read: the helper is ended and collected without
 * waiting for it, and what was copied of it is freed with the folder read
 * for it.  With nothing being read, only the folder goes.
 */
void
iv_load_cancel(
	struct iv_app *app)
{
	/* The helper, then the image and what was copied of it. */
	if (app->load.image != NULL) {
		preview_picture_cancel(&app->load.pending);
		iv_image_free(app->load.image);
		free(app->load.image);
	}

	/* The folder read for an opened file. */
	iv_folder_release(&app->load.folder);

	/* Nothing is being read. */
	app->load.image = NULL;
	app->load.use = IV_LOAD_NONE;
	app->load.slow = 0;
}

/*
 * Moves the image being read on, at the viewer's time: places it when it is
 * done, says that an opening takes long (or has the view move on from one to
 * be shown that does), and lowers *due (-1 for nothing) to the time until
 * what is then being read should be looked at again.
 */
void
iv_load_tick(
	struct iv_app *app,
	uint64_t now,
	int *due)
{
	uint64_t elapsed;
	int done;
	int wait;

	/* Nothing is being read. */
	if (app->load.use == IV_LOAD_NONE)
		return;

	/* A finished image is shown or held; that may start reading the one wanted next. */
	done = load_look(app);
	if (done) {
		load_place(app);
		if (app->load.use == IV_LOAD_NONE)
			return;
	}

	/* How long it has been read; one begun after the tick's time was taken has just begun. */
	elapsed = 0U;
	if (now > app->load.started)
		elapsed = now - app->load.started;

	/* An opening that takes long is said once. */
	if (app->load.use == IV_LOAD_OPEN &&
	    !app->load.slow &&
	    elapsed >= IV_LOADING_MS) {
		app->load.slow = 1;
		app->ui_dirty = 1;
		app->dirty = 1;
	}

	/* One to be shown that takes long may give way to the one wanted now. */
	if (app->load.use == IV_LOAD_SHOW) {
		iv_view_overdue(app, elapsed);
		if (app->load.use == IV_LOAD_NONE)
			return;
	}

	/* The helper is looked at again soon; a copy under way goes on at once. */
	wait = IV_LOAD_LOOK_MS;
	if (app->load.image->view.bytes != NULL)
		wait = 0;
	if (*due < 0 || wait < *due)
		*due = wait;
}

/* Looks at the image being read without waiting: 1 when it is done. */
static int
load_look(
	struct iv_app *app)
{
	int done;

	/* One refused at its start has no helper, and following it would replace its reason. */
	if (app->load.image->error != 0)
		return 1;

	/* The helper, then the copy of what it wrote. */
	done = iv_image_follow(app->load.image, &app->load.pending);

	/* Reports whether it is done. */
	return done;
}

/* Gives a read image its place: the one shown, with its folder when it was opened, or a neighbour held. */
static void
load_place(
	struct iv_app *app)
{
	struct iv_image *image;
	enum iv_load_use use;

	/* The image leaves the load, which has no helper left to end. */
	image = app->load.image;
	use = app->load.use;
	app->load.image = NULL;
	app->load.use = IV_LOAD_NONE;
	app->load.slow = 0;

	/* Each use to its place. */
	switch (use) {
	case IV_LOAD_OPEN:
		/* The folder read for the file replaces the viewer's, and the image is shown. */
		iv_folder_release(&app->folder);
		app->folder = app->load.folder;
		memset(&app->load.folder, 0, sizeof(app->load.folder));
		iv_view_show(app, image, 0);
		break;
	case IV_LOAD_NEXT:
		app->next = image;
		break;
	case IV_LOAD_PREVIOUS:
		app->previous = image;
		break;
	case IV_LOAD_SHOW:
		iv_view_arrive(app, image);
		break;
	case IV_LOAD_NONE:
		break;
	}
}
