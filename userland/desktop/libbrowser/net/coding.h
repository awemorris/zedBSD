/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Decoding of a response's body as it comes, for the content codings whose
 * library decodes a stream (NET_HTTP_CODING_BR and NET_HTTP_CODING_ZSTD; gzip
 * and deflate have their own path over zlib).  One decoder is for one body and
 * one thread at a time.
 */

#ifndef KEILAND_BROWSER_NET_CODING_H
#define KEILAND_BROWSER_NET_CODING_H

#include "net/net.h"

#include <stddef.h>

struct net_decoder;

/* Makes a decoder for a NET_HTTP_CODING_*; NULL without memory or for a coding it does not know. */
struct net_decoder *net_decoder_new(int coding);

/* Tells whether net_decoder_new knows a coding. */
int net_decoder_knows(int coding);

/*
 * Decodes bytes and appends what they make to out, at most limit bytes in
 * this call.  Returns 0, ENOMEM, EILSEQ (the body is damaged, or a zstd
 * frame's window is past 8 MiB) or EFBIG (it makes more than limit).  Bytes
 * after the end of a brotli stream are dropped; after a zstd frame they are
 * the next frame.
 */
int net_decoder_feed(struct net_decoder *decoder, const unsigned char *bytes, size_t length, size_t limit, struct wb_buffer *out);

/* Tells whether the stream has ended (for zstd: whether the last frame begun has). */
int net_decoder_ended(const struct net_decoder *decoder);

/* Lets go of a decoder (NULL: nothing). */
void net_decoder_free(struct net_decoder *decoder);

#endif
