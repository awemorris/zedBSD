/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The library's own data sources: a stdio stream, and bytes in memory.
 *
 * Both deliver their bytes through the public struct jpeg_source_mgr.  Input that
 * ends early is an image that ends early: after a warning the source delivers an
 * end-of-image marker, as often as it is asked, so that what has arrived can be
 * shown.  Input without a single byte is an error.
 */

#ifndef ZJPEG_BYTE_SOURCE_H
#define ZJPEG_BYTE_SOURCE_H

#include <stddef.h>
#include <stdio.h>

#include <jpeglib.h>

/* The number of bytes read from a stream at once. */
#define ZJPEG_BYTE_SOURCE_BUFFER 16384

/* The state of a source, kept by the object from one image to the next. */
struct zjpeg_byte_source;

/*
 * Makes a stream, or bytes in memory, the source of an object.
 *
 * `kept` is what an earlier call of either function returned for this object, or
 * a null pointer the first time.  The caller remembers the returned pointer, and
 * passes it again whatever cinfo->src has become in between.
 *
 * Storage comes from cinfo->mem in the pool JPOOL_PERMANENT, and only when the
 * object has none yet, so that switching sources does not make it grow.
 *
 * The functions set cinfo->src and every member of it.  resync_to_restart becomes
 * the public jpeg_resync_to_restart(), which the library defines.  The data starts at the
 * stream's present position, or at data[0]; bytes at hand from before are
 * forgotten.  Nothing is read before the first request.  The stream stays the
 * caller's: it is neither closed nor moved back.  The bytes in memory are used
 * where they are and must stay there until the image is finished.  A null `data`
 * counts as no bytes.
 */
struct zjpeg_byte_source *zjpeg_byte_source_stream(j_decompress_ptr cinfo, struct zjpeg_byte_source *kept, FILE *stream);
struct zjpeg_byte_source *zjpeg_byte_source_memory(j_decompress_ptr cinfo, struct zjpeg_byte_source *kept,
	const unsigned char *data, size_t size);

/*
 * Finds a way on when another marker stands where a restart marker is due.
 *
 * `marker` is the one that was found, `expected` the number of the restart
 * marker that is due, 0..7.  `find_following` finds the marker after the present
 * one and returns it, 1..254; at the end of the input that is an end-of-image
 * marker.
 *
 * Returns 0 when decoding goes on right behind the last marker found.  Returns
 * that marker when it is kept and the interval has no data.
 */
int zjpeg_byte_source_resync(int marker, int expected, int (*find_following)(void *owner), void *owner);

#endif
