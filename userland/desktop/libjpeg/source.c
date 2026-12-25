/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The public data sources (jpeg_stdio_src and jpeg_mem_src) and the default
 * recovery at a wrong restart marker (jpeg_resync_to_restart), over
 * parts/byte_source.c.  An object keeps one source state, in the permanent
 * pool, for all of its images.
 */

#include "internal.h"

static int jpeg_compat_resync_marker(void *owner);

/*
 * Reads the JPEG data from a stdio stream the program opened (and closes).
 */
void
jpeg_stdio_src(
	j_decompress_ptr cinfo,
	FILE *stream)
{
	struct jpeg_decomp_master *master;

	/* The object's source state, reading the stream. */
	master = cinfo->master;
	master->byte_source = zjpeg_byte_source_stream(cinfo, master->byte_source, stream);
}

/*
 * Reads the JPEG data from data_length bytes in memory (which must stay
 * until the image is done with).
 */
void
jpeg_mem_src(
	j_decompress_ptr cinfo,
	const unsigned char *data,
	unsigned long data_length)
{
	struct jpeg_decomp_master *master;

	/* The object's source state, reading the memory. */
	master = cinfo->master;
	master->byte_source = zjpeg_byte_source_memory(cinfo, master->byte_source, data, (size_t)data_length);
}

/*
 * The default recovery when the marker at a restart is not the one
 * expected: it is reported, then markers are dropped until one can be used
 * as the expected one or is kept for later (leaving an interval without
 * data).
 */
boolean
jpeg_resync_to_restart(
	j_decompress_ptr cinfo,
	int expected_number)
{
	struct jpeg_decomp_master *master;
	int marker;

	/* A mismatch is reported once. */
	master = cinfo->master;
	marker = master->marker;
	if (marker != JPEG_RST0 + expected_number) {
		cinfo->err->msg_parm.i[0] = marker;
		cinfo->err->msg_parm.i[1] = expected_number;
		jpeg_compat_warn((j_common_ptr)cinfo, ZJPEG_NOTICE_RESTART_MISMATCH);
	}

	/* The marker kept (0 when decoding goes on in the data). */
	master->marker = zjpeg_byte_source_resync(marker, expected_number, jpeg_compat_resync_marker, cinfo);
	return TRUE;
}

/* Finds the next marker for the recovery (owner is the decompression object). */
static int
jpeg_compat_resync_marker(
	void *owner)
{
	int marker;

	/* The next marker of the source. */
	marker = jpeg_compat_advance_to_marker(owner);
	return marker;
}
