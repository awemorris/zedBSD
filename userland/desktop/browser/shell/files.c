/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's requests for files (<input type=file>): the engine's
 * choose_file callback opens the desktop's file chooser over the window, for
 * a file or a folder, one request at a time, and the chooser's answer, taken in the main loop,
 * goes back to the view (browser_view_files_answer is called on the thread
 * that runs the view).  No path or file name is written to the log.
 */

#include "shell/internal.h"
#include "../../libbrowser/base/os-error.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * The folder that held what was chosen last, where the next chooser starts, for as
 * long as the program runs (NULL: none).  Only the main thread, which runs
 * every window, reads and writes it.
 */
static char *files_folder;

static void files_done(void *data, struct kl_file_chooser *chooser, unsigned result, const char *path, size_t filter);
static void files_answer(struct browser_view *view, uint64_t id, const char *path);
static void files_remember(const char *path);
static void files_close(struct shell_files *files);

/*
 * Opens the chooser for a request, or ends one the page gave up.  What cannot
 * be chosen now is answered with nothing: a tab not in front (parent NULL) and
 * a request while a chooser is open.
 */
void
shell_files_start(
	struct shell_files *files,
	struct wl_display *display,
	struct xdg_toplevel *parent,
	struct browser_view *view,
	const struct browser_file_request *request)
{
	static const struct kl_file_chooser_listener listener = { files_done };
	struct kl_file_chooser_options options;
	struct kl_file_filter filters[2];

	/* The page left: the chooser of its request goes, with no answer. */
	if (request->operation == BROWSER_FILE_CANCEL) {
		if (files->chooser != NULL && files->view == view && files->id == request->id)
			files_close(files);
		return;
	}

	/* Over a window whose tab asks, one chooser at a time. */
	if (parent == NULL ||
	    files->chooser != NULL) {
		files_answer(view, request->id, NULL);
		return;
	}

	/* A file to open or a whole folder, from the folder that held the last choice. */
	memset(&options, 0, sizeof(options));
	if (request->operation == BROWSER_FILE_FOLDER) {
		options.mode = KL_FILE_CHOOSER_FOLDER;
		options.title = kl_tr("Choose Folder");
		if (options.title == NULL)
			options.title = "Choose Folder";
	} else {
		options.mode = KL_FILE_CHOOSER_OPEN;
		options.title = kl_tr("Choose File");
		if (options.title == NULL)
			options.title = "Choose File";
	}
	options.application = SHELL_APPLICATION_ID;
	options.folder = files_folder;

	/* The page's extensions first, every file one choice away. */
	if (request->extensions != NULL) {
		filters[0].label = kl_tr("Files for this page");
		if (filters[0].label == NULL)
			filters[0].label = "Files for this page";
		filters[0].extensions = request->extensions;
		filters[1].label = kl_tr("All files");
		if (filters[1].label == NULL)
			filters[1].label = "All files";
		filters[1].extensions = NULL;
		options.filters = filters;
		options.filter_count = 2U;
		options.filter = 0U;
	}

	/* The request is kept before the chooser, which copies what it is given. */
	files->view = view;
	files->id = request->id;
	files->chooser = kl_file_chooser_open(display, parent, &options, &listener, files);
	if (files->chooser == NULL) {
		printf("ZBROWSER ERROR file-chooser errno=%d\n", errno);
		fflush(stdout);
		files->view = NULL;
		files_answer(view, request->id, NULL);
	}
}

/*
 * Answers the view once the chooser answered, and keeps the folder of what was
 * chosen.
 */
void
shell_files_round(
	struct shell_files *files)
{
	struct browser_view *view;
	uint64_t id;
	char *path;

	/* Only an answered chooser ends. */
	if (!files->answered)
		return;

	/* The chooser goes first, so that the page may ask again from inside the answer. */
	view = files->view;
	id = files->id;
	path = files->path;
	files->path = NULL;
	files_close(files);
	if (path != NULL)
		files_remember(path);
	files_answer(view, id, path);
	free(path);
}

/*
 * Closes the chooser of a view's request (NULL: any view's) and answers it
 * with nothing: its page is no longer shown, or the window is about to go.
 */
void
shell_files_abort(
	struct shell_files *files,
	const struct browser_view *view)
{
	struct browser_view *asker;
	uint64_t id;

	/* No chooser, or another view's. */
	if (files->chooser == NULL)
		return;
	if (view != NULL && files->view != view)
		return;

	/* Closed, then answered. */
	asker = files->view;
	id = files->id;
	files_close(files);
	files_answer(asker, id, NULL);
}

/*
 * Closes the chooser of a view's request with no answer: the view is going
 * away and the window stays.
 */
void
shell_files_drop(
	struct shell_files *files,
	const struct browser_view *view)
{
	/* No chooser, or another view's. */
	if (files->chooser == NULL || files->view != view)
		return;

	/* The chooser goes; the view hears no more of it. */
	files_close(files);
}

/*
 * Tells whether a chooser is open over the window.
 */
int
shell_files_open(
	const struct shell_files *files)
{
	/* No chooser. */
	if (files->chooser == NULL)
		return 0;

	/* Succeeded: one is open. */
	return 1;
}

/* Takes the chooser's answer, from inside its own call: the path is kept for the main loop. */
static void
files_done(
	void *data,
	struct kl_file_chooser *chooser,
	unsigned result,
	const char *path,
	size_t filter)
{
	struct shell_files *files;

	/* The path chosen, or none (also when it cannot be kept). */
	(void)chooser;
	(void)filter;
	files = data;
	if (result == KL_FILE_CHOOSER_CHOSEN && path != NULL && path[0] != '\0')
		files->path = strdup(path);
	files->answered = 1;
}

/* Answers the view with a path, or with nothing (NULL). */
static void
files_answer(
	struct browser_view *view,
	uint64_t id,
	const char *path)
{
	const char *paths[1];
	size_t count;
	int error;

	/* One path, or none. */
	paths[0] = path;
	count = 0U;
	if (path != NULL)
		count = 1U;

	/* A page that no longer waits hears nothing. */
	error = browser_view_files_answer(view, id, paths, count);
	if (error != 0 && error != ENOENT) {
		printf("ZBROWSER ERROR files-answer error=%s\n", wb_os_error_text(error));
		fflush(stdout);
	}
}

/* Keeps the folder of a chosen file, for the next chooser. */
static void
files_remember(
	const char *path)
{
	const char *slash;
	char *folder;
	size_t length;

	/* Everything before the last slash; the root keeps its own. */
	slash = strrchr(path, '/');
	if (slash == NULL)
		return;
	length = (size_t)(slash - path);
	if (length == 0U)
		length = 1U;

	/* The copy, in place of the one before. */
	folder = malloc(length + 1U);
	if (folder == NULL)
		return;
	memcpy(folder, path, length);
	folder[length] = '\0';
	free(files_folder);
	files_folder = folder;
}

/* Lets the chooser and the request go. */
static void
files_close(
	struct shell_files *files)
{
	/* A chooser still open closes without telling. */
	kl_file_chooser_destroy(files->chooser);
	free(files->path);
	memset(files, 0, sizeof(*files));
}
