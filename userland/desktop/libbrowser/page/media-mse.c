/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MediaSource stores of the page's media elements (bind_host.mse):
 * attaching a MediaSource to an element, its SourceBuffers, the appends,
 * the engine over the stores, the duration and the end of the stream.
 *
 * Not written yet: every call answers ENOSYS, so no MediaSource attaches.
 */

#include "page/page.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

static int mse_attach(void *context, struct dom_element *element, uint32_t *source);
static int mse_add(void *context, uint32_t source, unsigned kinds, uint32_t *buffer);
static int mse_remove(void *context, uint32_t source, uint32_t buffer);
static int mse_append(void *context, uint32_t source, uint32_t buffer, const unsigned char *bytes, size_t length, struct bind_mse_append *append);
static int mse_buffered(void *context, uint32_t source, uint32_t buffer, struct wb_vector *ranges);
static int mse_duration(void *context, uint32_t source, int set, double *value);
static int mse_end(void *context, uint32_t source, int error);

/*
 * The calls the window makes for the page's MediaSources.
 *
 * Constant for the program's life; script.c hands it to every window.
 */
const struct bind_mse_calls page_mse_calls = {
	mse_attach,
	mse_add,
	mse_remove,
	mse_append,
	mse_buffered,
	mse_duration,
	mse_end,
};

/* Attaches a MediaSource to an element (not written yet). */
static int
mse_attach(
	void *context,
	struct dom_element *element,
	uint32_t *source)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(element);
	UNUSED_PARAMETER(source);
	return ENOSYS;
}

/* Adds a SourceBuffer to a MediaSource (not written yet). */
static int
mse_add(
	void *context,
	uint32_t source,
	unsigned kinds,
	uint32_t *buffer)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(kinds);
	UNUSED_PARAMETER(buffer);
	return ENOSYS;
}

/* Removes a SourceBuffer from its MediaSource (not written yet). */
static int
mse_remove(
	void *context,
	uint32_t source,
	uint32_t buffer)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(buffer);
	return ENOSYS;
}

/* Appends bytes to a SourceBuffer (not written yet). */
static int
mse_append(
	void *context,
	uint32_t source,
	uint32_t buffer,
	const unsigned char *bytes,
	size_t length,
	struct bind_mse_append *append)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(append);
	return ENOSYS;
}

/* Gives a SourceBuffer's buffered ranges (not written yet). */
static int
mse_buffered(
	void *context,
	uint32_t source,
	uint32_t buffer,
	struct wb_vector *ranges)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(buffer);
	UNUSED_PARAMETER(ranges);
	return ENOSYS;
}

/* Reads or sets a MediaSource's duration (not written yet). */
static int
mse_duration(
	void *context,
	uint32_t source,
	int set,
	double *value)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(set);
	UNUSED_PARAMETER(value);
	return ENOSYS;
}

/* Ends a MediaSource's stream (not written yet). */
static int
mse_end(
	void *context,
	uint32_t source,
	int error)
{
	UNUSED_PARAMETER(context);
	UNUSED_PARAMETER(source);
	UNUSED_PARAMETER(error);
	return ENOSYS;
}
