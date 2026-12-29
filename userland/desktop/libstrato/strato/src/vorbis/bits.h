/* -*- coding: utf-8; tab-width: 8; indent-tabs-mode: t; -*- */

/*
 * StratoHAL
 * Vorbis LSb bit reader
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

#ifndef STRATOHAL_VORBIS_BITS_H
#define STRATOHAL_VORBIS_BITS_H

#include <stddef.h>
#include <stdint.h>

/*
 * Sequential LSb-first bit reader over a fixed byte buffer.
 *
 * Once a read exceeds the available bytes or requests more than 32 bits,
 * overrun is set and every subsequent read returns 0.
 */
struct strato_vorbis_bits {
	const unsigned char *data;
	size_t size;
	size_t byte_pos;
	unsigned bit_pos;
	int overrun;
};

/*
 * Initializes a bit reader over data of size bytes.
 */
void
strato_vorbis_bits_init(
	struct strato_vorbis_bits *b,
	const unsigned char *data,
	size_t size);

/*
 * Reads count bits (0 to 32) from LSb to MSb.
 */
uint32_t
strato_vorbis_bits_read(
	struct strato_vorbis_bits *b,
	unsigned count);

/*
 * Returns non-zero if a read has exceeded the buffer or bit limit.
 */
int
strato_vorbis_bits_overrun(
	const struct strato_vorbis_bits *b);

/*
 * Returns the number of unread bits remaining, or 0 after overrun.
 */
size_t
strato_vorbis_bits_left(
	const struct strato_vorbis_bits *b);

#endif
