/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writer of an MP4 file of H.264 pictures and AAC-LC sound (mp4-write.h).
 */

#include "mp4-write.h"

#include <errno.h>

/* Nothing is written yet. */
int
media_writer_open(
	const struct media_writer_sink *sink,
	const struct media_writer_config *config,
	struct media_writer **writer)
{
	(void)sink;
	(void)config;
	(void)writer;
	return ENOTSUP;
}

int
media_writer_picture(
	struct media_writer *writer,
	const void *data,
	size_t size,
	int64_t time_us,
	int key)
{
	(void)writer;
	(void)data;
	(void)size;
	(void)time_us;
	(void)key;
	return ENOTSUP;
}

int
media_writer_sound(
	struct media_writer *writer,
	const void *data,
	size_t size)
{
	(void)writer;
	(void)data;
	(void)size;
	return ENOTSUP;
}

int
media_writer_finish(
	struct media_writer *writer,
	int64_t end_us)
{
	(void)writer;
	(void)end_us;
	return ENOTSUP;
}

uint64_t
media_writer_size(
	const struct media_writer *writer)
{
	(void)writer;
	return 0;
}

void
media_writer_close(
	struct media_writer *writer)
{
	(void)writer;
}
