/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A media element's bytes fetched by ranges: the reader a media engine
 * reads a remote file through (its media_source's read_at, on the
 * engine's thread) answers from a cache of blocks of MEDIA_RANGE_BLOCK
 * bytes, and a block it lacks is asked of the page's thread, which
 * fetches it with an HTTP Range request (Range: bytes=first-last, and
 * If-Range with the resource's validator after the first answer) and
 * delivers the 206's body.  The reader waits for it on a condition,
 * looking every MEDIA_RANGE_WAIT_MS whether it was stopped.
 *
 * The cache holds at most its budget of blocks and lets the least
 * recently read go first, but never a block a waiting read still needs
 * (a read pins its blocks until it copied them).  Reading in the second
 * half of a block asks for the blocks after it (as many as the
 * read-ahead says, and no more than the budget holds beside the pinned
 * blocks), so that a file played straight through is fetched ahead of
 * the reading.
 *
 * The page's side (page/media.c) decides what to fetch first (the
 * preload), sends the requests, reads the answers' headers (the total
 * size from the first Content-Range, the validator, a 200 that means the
 * server ignored the range or the resource changed) and calls the
 * functions below; this module does no network itself, so that it can be
 * tested on its own.
 *
 * Threads: media_range_read_at runs on the engine's thread; every other
 * call on the page's thread.  A mutex of the engine's (base/thread.h)
 * guards the blocks and the requests; the ring function (the page's
 * wake) is called without it held.
 */

#ifndef KEILAND_BROWSER_PAGE_MEDIA_RANGE_H
#define KEILAND_BROWSER_PAGE_MEDIA_RANGE_H

#include <stddef.h>
#include <stdint.h>

/* The bytes of a block, the unit fetched and cached. */
#define MEDIA_RANGE_BLOCK		(512U * 1024U)

/* How often a waiting read looks whether it was stopped (ms). */
#define MEDIA_RANGE_WAIT_MS		10U

/* The blocks asked ahead of the reading: by default, and with preload=auto. */
#define MEDIA_RANGE_AHEAD		2U
#define MEDIA_RANGE_AHEAD_AUTO		4U

/* The cache's budget of an element (the memory profile SMALL's). */
#define MEDIA_RANGE_BUDGET		((size_t)8U * 1024U * 1024U)

/* The longest header text media_range_request_headers writes, with its NUL. */
#define MEDIA_RANGE_HEADERS_MAX		512U

struct media_range;

/*
 * Makes an empty reader with a budget of bytes (at least two blocks;
 * MEDIA_RANGE_BUDGET by default), a read-ahead of MEDIA_RANGE_AHEAD
 * blocks, no size known, and the function it calls (with context) when
 * a block is wanted: the page's wake, called from the engine's thread and
 * returning at once.
 *
 * Returns 0 with *range, EINVAL (range or ring NULL, or a budget under
 * two blocks), ENOTSUP (the program gave no threads, base/thread.h), or
 * ENOMEM.
 */
int media_range_create(size_t budget, void (*ring)(void *context), void *ring_context, struct media_range **range);

/*
 * Frees a reader and its blocks (NULL does nothing).
 *
 * Preconditions: the engine reading through it was closed (its thread
 * joined).
 */
void media_range_destroy(struct media_range *range);

/*
 * Sets the resource's whole size (the total of the first answer's
 * Content-Range), which bounds every read and every request.  Set once,
 * before the engine opens; a later call with another size is refused
 * (EINVAL), the same size is accepted (0).
 */
int media_range_set_size(struct media_range *range, uint64_t size);

/* Reports the size set (0 before it is). */
uint64_t media_range_size(const struct media_range *range);

/* Sets how many blocks are asked ahead of the reading (0 to 16; more is taken as 16). */
void media_range_set_ahead(struct media_range *range, unsigned blocks);

/*
 * Reads size bytes at offset (the media_source read_at of mediafile.h;
 * context is the reader): copies what the cache holds, asks for each
 * block it lacks (and the read-ahead) and rings, then waits for them,
 * copying each as it comes (a block is pinned while the read waits for
 * it and until it is copied).
 *
 * Returns 0 with the bytes; EINVAL when the size is not set or the bytes
 * run past it; EFBIG when the bytes span more blocks than the budget
 * holds; EIO when a block's fetch failed (media_range_fail); ECANCELED
 * once the reader was stopped (also for a read already waiting, within
 * MEDIA_RANGE_WAIT_MS).  data may be NULL only when size is 0.
 *
 * Thread: the engine's.
 */
int media_range_read_at(void *context, uint64_t offset, void *data, size_t size);

/*
 * Asks for the blocks that hold length bytes at offset (clipped to the
 * size, when set), as a read would but without waiting: the preload's
 * first block, a file's end where its index lies.  A block held or asked
 * already is not asked again.  Returns 0, or EINVAL when offset is past
 * a known size.
 */
int media_range_want(struct media_range *range, uint64_t offset, uint64_t length);

/*
 * Takes the next block to fetch, in the order they were asked (the
 * blocks a waiting read needs before the read-ahead), and marks it as
 * being fetched: *first and *last are the block's first and last byte
 * (the last block may be short; before the size is known, a full
 * block).  Returns 0, or ENOENT when none is wanted.
 */
int media_range_next(struct media_range *range, uint64_t *first, uint64_t *last);

/*
 * Delivers the body of a 206 answer whose bytes start at first (a block's
 * start): stores each whole block it holds (and a short last block that
 * ends at the size), lets older blocks go past the budget, and wakes the
 * reads that waited.  Bytes past the block asked are kept when they make
 * whole blocks; a short body (not ending at the size) stores nothing of
 * its incomplete block, which is asked again.
 *
 * Returns 0, EINVAL (first not at a block's start, or past the size), or
 * ENOMEM (the reads waiting for the block then fail with EIO).
 */
int media_range_deliver(struct media_range *range, uint64_t first, const unsigned char *bytes, size_t length);

/*
 * Tells that the fetch of the block at first failed: the reads waiting
 * for it end with EIO, and a later read asks for it again.
 */
void media_range_fail(struct media_range *range, uint64_t first);

/*
 * Stops the reader: every read waiting or made from now on returns
 * ECANCELED, and nothing more is asked.  Called before the engine is
 * closed, so that its thread does not wait for the network.
 */
void media_range_stop(struct media_range *range);

/* Reports the bytes the cache holds now (its blocks). */
size_t media_range_bytes(const struct media_range *range);

/*
 * Reads a Content-Range header's value ("bytes first-last/total"; length
 * bytes, no NUL needed; spaces around the parts are allowed): the range
 * and the total.  Returns 0, ENOENT for an unknown total (an asterisk), or
 * EINVAL for anything else that is not that form, a last before first,
 * or a last at or past the total.
 *
 * Spec: RFC 9110, 14.4 (Content-Range).
 * Untrusted input: reads only length bytes; numbers past 2^63 are EINVAL.
 */
int media_range_parse_content_range(const char *value, size_t length, uint64_t *first, uint64_t *last, uint64_t *total);

/*
 * Writes the header lines of a range request into out: "Range:
 * bytes=first-last", "Accept-Encoding: identity" (a range is of the
 * resource's own bytes, not of a coding of them) and, when validator is
 * not NULL, "If-Range: validator", each ending in CR LF, then a NUL (the
 * form of struct net_send's headers).  The validator is a strong entity
 * tag as the server sent it, or the Last-Modified date of an answer
 * whose Date is at least a second later (a strong date); the caller
 * passes no other (a weak tag, W/"...", is never one).
 *
 * Returns 0, EINVAL (last before first, or a validator holding CR or LF,
 * or starting with W/), or ENOBUFS when out of size bytes cannot hold it
 * (out then holds "").
 *
 * Spec: RFC 9110, 14.2 (Range), 13.1.5 (If-Range), 8.8.2.2 (strong
 * Last-Modified).
 */
int media_range_request_headers(uint64_t first, uint64_t last, const char *validator, char *out, size_t size);

#endif
