/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Ogg Vorbis decoder public interface
 */

/*-
 * SPDX-License-Identifier: Zlib
 *
 * Copyright (C) 2026 Awe Morris
 *
 * This software is provided 'as-is', without any express or implied
 * warranty. In no event will the authors be held liable for any damages
 * arising from the use of this software.
 *
 * Permission is granted to anyone to use this software for any purpose,
 * including commercial applications, and to alter it and redistribute it
 * freely, subject to the following restrictions:
 *
 * 1. The origin of this software must not be misrepresented; you must not
 *      claim that you wrote the original software. If you use this software
 *      in a product, an acknowledgment in the product documentation would be
 *      appreciated but is not required.
 * 2. Altered source versions must be plainly marked as such, and must not
 *      misrepresented as being the original software.
 * 3. This notice may not be removed or altered from any source distribution.
 */

#ifndef STRATOHAL_VORBIS_H
#define STRATOHAL_VORBIS_H

#include <stddef.h>

struct strato_vorbis;

/*
 * Input callback returning up to size bytes into buffer, or 0 at end of stream.
 */
typedef size_t (*strato_vorbis_read)(void *context, void *buffer, size_t size);

/*
 * Opens a Vorbis stream from a sequential read callback.
 *
 * Returns 0 on success or a negative value on failure.
 */
int
strato_vorbis_open(
	strato_vorbis_read read,
	void *context,
	struct strato_vorbis **out);

/*
 * Closes a Vorbis stream and releases all associated memory.
 */
void
strato_vorbis_close(
	struct strato_vorbis *v);

/*
 * Returns the number of audio channels in the stream.
 */
int
strato_vorbis_channels(
	const struct strato_vorbis *v);

/*
 * Returns the sampling rate of the stream in Hz.
 */
long
strato_vorbis_rate(
	const struct strato_vorbis *v);

/*
 * Returns the Vorbis comment string at index, or NULL at the end of the list.
 */
const char *
strato_vorbis_comment(
	const struct strato_vorbis *v,
	unsigned index);

/*
 * Decodes up to count interleaved 16-bit PCM frames into frames.
 *
 * Returns the number of decoded frames, 0 at end of stream, or a negative
 * value on error.
 */
long
strato_vorbis_read_s16(
	struct strato_vorbis *v,
	short *frames,
	long count);

#endif
