/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The page's requests for files (<input type=file>).
 */

#include "shell/internal.h"

/*
 * Opens the chooser for a request, or ends one the page gave up.
 */
void
shell_files_start(
	struct shell_files *files,
	struct wl_display *display,
	struct xdg_toplevel *parent,
	struct browser_view *view,
	const struct browser_file_request *request)
{
	(void)files;
	(void)display;
	(void)parent;
	(void)view;
	(void)request;
}

/*
 * Answers the view once the chooser answered.
 */
void
shell_files_round(
	struct shell_files *files)
{
	(void)files;
}

/*
 * Closes the chooser of a view's request and answers it with nothing.
 */
void
shell_files_abort(
	struct shell_files *files,
	const struct browser_view *view)
{
	(void)files;
	(void)view;
}

/*
 * Closes the chooser of a view's request with no answer.
 */
void
shell_files_drop(
	struct shell_files *files,
	const struct browser_view *view)
{
	(void)files;
	(void)view;
}

/*
 * Tells whether a chooser is open.
 */
int
shell_files_open(
	const struct shell_files *files)
{
	(void)files;

	/* Succeeded: none. */
	return 0;
}
