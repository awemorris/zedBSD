/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Ogg Vorbis internal declarations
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

#ifndef STRATOHAL_VORBIS_INTERNAL_H
#define STRATOHAL_VORBIS_INTERNAL_H

#include "vorbis.h"
#include "bits.h"
#include "ogg.h"

#include <stddef.h>
#include <stdint.h>

/* Maximum total memory allocated for a single Vorbis stream (8 MiB). */
#define STRATO_VORBIS_MAX_ALLOC		(8U * 1024U * 1024U)

/* Maximum size of a single assembled Ogg packet (1 MiB). */
#define STRATO_VORBIS_MAX_PACKET	(1024U * 1024U)

/* Maximum discarded bytes while searching for an Ogg capture pattern (64 KiB). */
#define STRATO_OGG_SYNC_LIMIT		(64U * 1024U)

/* Maximum consecutive empty Ogg pages before treating the stream as corrupt. */
#define STRATO_OGG_EMPTY_PAGE_LIMIT	1024U

/* Input chunk size passed to the read callback (4 KiB). */
#define STRATO_OGG_READ_CHUNK		4096U

/*
 * Decoder state for a single Vorbis stream.
 *
 * Tracks per-stream memory usage across all allocations so corrupt streams
 * cannot exceed STRATO_VORBIS_MAX_ALLOC.
 */
struct strato_vorbis {
	size_t mem_used;
	struct strato_ogg ogg;
	int error;
};

/*
 * Allocates zeroed memory for count elements of size bytes within the 8 MiB limit.
 *
 * Returns NULL on overflow, limit exceeded, or allocator failure.
 */
void *
strato_vorbis_alloc(
	struct strato_vorbis *v,
	size_t count,
	size_t size);

#endif
