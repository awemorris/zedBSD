/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The decoding of one FLAC frame into the samples of its channels (RFC 9639
 * section 9), from bits to bit the same as what was coded.
 */

#ifndef LIBMEDIA_FLAC_FRAME_H
#define LIBMEDIA_FLAC_FRAME_H

#include "flac-header.h"

/*
 * Decodes one whole frame into channels' samples, one channel after another
 * (samples has room for block_max values for each of the stream's channels;
 * channel c begins at header->samples times c).  Returns 0, EBADMSG for a
 * damaged frame, ENOMEM, or what flac_header_read returns.
 */
int flac_frame_decode(const struct flac_stream *stream, const unsigned char *data, size_t size, struct flac_header *header, int32_t *samples);

#endif
