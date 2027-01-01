/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading back a picture of every pixel (client.h): the child is followed
 * without waiting; once it has ended, the length and the header of what it
 * wrote are checked (view.h) before memory is taken for it, and the file is
 * copied into that memory a piece at a time.  The file is read only after its
 * writer was collected, and it has no name, so it does not change while it is
 * copied.  It is copied rather than mapped: a mapping of a file of zedBSD's
 * memory file system is a second set of pages, which would stay for as long
 * as the picture is shown.
 */

#include "spawn.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The bytes of one frame's delay, in the table after the header. */
#define VIEW_READ_DELAY_BYTES	4U

static int view_collect(struct preview_pending *pending, struct preview_view *view, int *error);
static int view_start(struct preview_view *view);
static int view_copy(struct preview_view *view);

/*
 * Empties a view: nothing read and no descriptor.  A view is emptied before
 * it is first followed or released.
 */
void
preview_view_init(
	struct preview_view *view)
{
	/* No memory, no size, and a descriptor that is none. */
	memset(view, 0, sizeof(*view));
	view->fd = -1;
}

/*
 * Follows a picture of every pixel without waiting, begun with
 * preview_picture_begin.  Returns 0 while the child runs or the copy is not
 * done; 1 when it has ended, with *error 0 and the view whole, or *error the
 * reason there is none and the view empty.  The child's exit status stays in
 * pending->job.status.  A view that reported 1 is not followed again.
 */
int
preview_view_follow(
	struct preview_pending *pending,
	struct preview_view *view,
	int *error)
{
	int collected;

	/* Nothing went wrong so far. */
	*error = 0;

	/* The child's stage, while no output is being copied. */
	if (view->fd < 0) {
		collected = view_collect(pending, view, error);
		if (!collected)
			return 0;
		if (*error != 0)
			return 1;
	}

	/* The next piece of the copy. */
	*error = view_copy(view);
	if (*error != 0) {
		preview_view_release(view);
		return 1;
	}

	/* More of it at the next look. */
	if (view->done < view->size)
		return 0;

	/* All of it is here: the file goes. */
	(void)close(view->fd);
	view->fd = -1;

	/* Succeeded: the view is whole. */
	return 1;
}

/*
 * Finds the pixels of one level of a still picture, or of one frame of an
 * animated one, and their size.  Returns NULL, with a size of 0, for a view
 * that is not whole or an index past its parts.  The pixels are the view's.
 */
const uint32_t *
preview_view_pixels(
	const struct preview_view *view,
	unsigned index,
	int *width,
	int *height)
{
	struct preview_view_part part;
	const void *place;
	int error;

	/* No size until there are pixels. */
	*width = 0;
	*height = 0;

	/* Only a view that is all here has pixels. */
	if (view->bytes == NULL || view->done != view->size)
		return NULL;

	/* Where the part is, worked out from the head that was checked. */
	error = preview_view_part(&view->head, index, &part);
	if (error != 0)
		return NULL;

	/* The part's size, and its place: a multiple of four into allocated memory. */
	*width = part.width;
	*height = part.height;
	place = view->bytes + part.offset;

	/* Succeeded: the pixels. */
	return place;
}

/*
 * Gives how long one frame of an animated picture is shown, in milliseconds,
 * held within PREVIEW_VIEW_DELAY_MIN and MAX whatever was written.  Returns 0
 * for a view that is not whole or an index past its frames.
 */
unsigned
preview_view_delay(
	const struct preview_view *view,
	unsigned index)
{
	const unsigned char *at;
	uint32_t delay;

	/* Only a view that is all here has a table. */
	if (view->bytes == NULL || view->done != view->size)
		return 0U;

	/* Only the frames there are (a still picture has none). */
	if (index >= view->head.frames)
		return 0U;

	/* The frame's four bytes, little endian. */
	at = view->bytes + PREVIEW_VIEW_HEADER + (size_t)index * VIEW_READ_DELAY_BYTES;
	delay = (uint32_t)at[0];
	delay |= (uint32_t)at[1] << 8;
	delay |= (uint32_t)at[2] << 16;
	delay |= (uint32_t)at[3] << 24;

	/* The writer's number is not trusted: kept within the delays a view has. */
	if (delay < PREVIEW_VIEW_DELAY_MIN) {
		delay = PREVIEW_VIEW_DELAY_MIN;
	} else if (delay > PREVIEW_VIEW_DELAY_MAX) {
		delay = PREVIEW_VIEW_DELAY_MAX;
	}

	/* The delay. */
	return delay;
}

/*
 * Frees a view, whole, half copied or empty, and leaves it as
 * preview_view_init does.  The child of a picture still being made is ended
 * with preview_picture_cancel.
 */
void
preview_view_release(
	struct preview_view *view)
{
	/* The pixels, and the file of a copy under way. */
	free(view->bytes);
	if (view->fd >= 0)
		(void)close(view->fd);

	/* Empty again, so a second release does nothing. */
	preview_view_init(view);
}

/*
 * The child's stage: 0 while it runs; 1 when it is collected, with its output
 * checked and the copy ready to start, or with *error the reason there is no
 * picture.
 */
static int
view_collect(
	struct preview_pending *pending,
	struct preview_view *view,
	int *error)
{
	int finished;
	int status;

	/* Nothing is being made: a look past the end, or after a start that failed. */
	if (pending->output == NULL) {
		*error = EINVAL;
		return 1;
	}

	/* A child still at work (one past its time is ended here). */
	finished = preview_poll(&pending->job);
	if (!finished)
		return 0;

	/* The output is the view's from here, which closes it. */
	view->fd = preview_output_take(pending);

	/* A child that made nothing: why, by its status. */
	status = pending->job.status;
	if (status != PREVIEW_OK) {
		preview_view_release(view);
		*error = preview_status_error(status);
		return 1;
	}

	/* What it wrote, checked, and the memory for it. */
	*error = view_start(view);
	if (*error != 0)
		preview_view_release(view);

	/* Succeeded: the child is collected. */
	return 1;
}

/*
 * Checks a child's output and takes the memory for its copy: its length
 * within a view's, its header a view's, and its length exactly the one the
 * header's numbers make.  Nothing is allocated by a number that was not
 * checked.  Returns 0, EPROTO, ENOMEM or an errno value.
 */
static int
view_start(
	struct preview_view *view)
{
	unsigned char header[PREVIEW_VIEW_HEADER];
	struct preview_view_head head;
	struct stat status;
	size_t bytes;
	ssize_t got;
	int error;

	/* The file's length. */
	error = fstat(view->fd, &status);
	if (error != 0)
		return errno;

	/* Room for a header, and no more than a view may have. */
	if (status.st_size < (off_t)PREVIEW_VIEW_HEADER)
		return EPROTO;
	if ((uint64_t)status.st_size > (uint64_t)PREVIEW_VIEW_FILE_MAX)
		return EPROTO;

	/* The header's bytes, read from the file's start. */
	do {
		got = pread(view->fd, header, sizeof(header), 0);
	} while (got < 0 && errno == EINTR);
	if (got < 0)
		return errno;
	if ((size_t)got != sizeof(header))
		return EPROTO;

	/* Its numbers, within the limits. */
	error = preview_view_decode(header, &head);
	if (error != 0)
		return error;

	/* The length those numbers make is the file's, no more and no less. */
	bytes = preview_view_bytes(&head);
	if ((uint64_t)status.st_size != (uint64_t)bytes)
		return EPROTO;

	/* The memory of the whole view. */
	view->bytes = malloc(bytes);
	if (view->bytes == NULL)
		return ENOMEM;

	/* The checked head is the one used; the copy starts at the file's start. */
	view->head = head;
	view->size = bytes;
	view->done = 0U;

	/* Succeeded: ready to copy. */
	return 0;
}

/*
 * Copies the next PREVIEW_VIEW_STEP of a view (or what is left of it).
 * Returns 0, EPROTO for a file shorter than it was, or an errno value.
 */
static int
view_copy(
	struct preview_view *view)
{
	size_t step;
	ssize_t got;

	/* This look's share of what remains. */
	step = view->size - view->done;
	if (step > PREVIEW_VIEW_STEP)
		step = PREVIEW_VIEW_STEP;

	/* Reads it at its place, as often as the system gives less than asked. */
	while (step > 0U) {
		got = pread(view->fd, view->bytes + view->done, step, (off_t)view->done);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return errno;
		if (got == 0)
			return EPROTO;
		view->done += (size_t)got;
		step -= (size_t)got;
	}

	/* Succeeded: this piece is here. */
	return 0;
}
