/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The H.265 part of the executor's video decode (see vk-video-h265.h): the
 * wire's H.265 records, the checks of the decoder's limits, the slice
 * segment headers and the tiles and scaling matrices of a picture.
 *
 * XXX: every function is a placeholder until the parameter sets and the
 * slice segment headers are read; each reads nothing and decides nothing.
 */

#include "vk-video-h265.h"
#include "../../i915/vk/vk-codec.h"
#include "vk-internal.h"

#include <kern/kcrt.h>

#include <stddef.h>
#include <stdint.h>

/* What every placeholder answers when it is asked for a reason. */
static const char xe_video_h265_unimplemented[] = "not implemented";

/*
 * Reads one video parameter set from the wire and reports its id.
 * XXX: not implemented; the reader is marked failed and 0 is reported.
 */
uint32_t
drv_xe_video_h265_read_vps(
	struct i915_wire_reader *reader)
{
	/* Fails the stream: nothing of it is read. */
	reader->error = 1;
	return 0U;
}

/*
 * Reads one sequence parameter set from the wire.
 * XXX: not implemented; the reader is marked failed and the set cleared.
 */
void
drv_xe_video_h265_read_sps(
	struct i915_wire_reader *reader,
	struct xe_video_h265_sps *sps)
{
	/* Fails the stream and leaves an empty set. */
	reader->error = 1;
	kern_memset(sps, 0, sizeof(*sps));
}

/*
 * Reads one picture parameter set from the wire.
 * XXX: not implemented; the reader is marked failed and the set cleared.
 */
void
drv_xe_video_h265_read_pps(
	struct i915_wire_reader *reader,
	struct xe_video_h265_pps *pps)
{
	/* Fails the stream and leaves an empty set. */
	reader->error = 1;
	kern_memset(pps, 0, sizeof(*pps));
}

/*
 * Reads the H.265 information of a decode's picture from the wire.
 * XXX: not implemented; the reader is marked failed and the picture cleared.
 */
void
drv_xe_video_h265_read_picture(
	struct i915_wire_reader *reader,
	struct xe_video_h265_picture *picture)
{
	/* Fails the stream and leaves an empty picture. */
	reader->error = 1;
	kern_memset(picture, 0, sizeof(*picture));
}

/*
 * Checks that a sequence and picture parameter set pair is one the decoder
 * takes.  XXX: not implemented; no pair is taken.
 */
const char *
drv_xe_video_h265_check(
	const struct xe_video_h265_sps *sps,
	const struct xe_video_h265_pps *pps)
{
	UNUSED_PARAMETER(sps);
	UNUSED_PARAMETER(pps);

	/* Refuses every pair. */
	return xe_video_h265_unimplemented;
}

/*
 * Reads one slice segment's header from its bytes.
 * XXX: not implemented; no segment is decoded.
 */
const char *
drv_xe_video_h265_slice_read(
	const uint8_t *bytes,
	size_t length,
	const struct xe_video_h265_sps *sps,
	const struct xe_video_h265_pps *pps,
	const struct xe_video_h265_picture *picture,
	const struct xe_video_h265_slot *slots,
	const struct xe_video_h265_slice *independent,
	struct xe_video_h265_slice *slice)
{
	UNUSED_PARAMETER(bytes);
	UNUSED_PARAMETER(length);
	UNUSED_PARAMETER(sps);
	UNUSED_PARAMETER(pps);
	UNUSED_PARAMETER(picture);
	UNUSED_PARAMETER(slots);
	UNUSED_PARAMETER(independent);

	/* Leaves an empty slice and refuses the segment. */
	kern_memset(slice, 0, sizeof(*slice));
	return xe_video_h265_unimplemented;
}

/*
 * Makes a picture's CTB geometry and tile boundaries.
 * XXX: not implemented; the geometry is cleared.
 */
void
drv_xe_video_h265_geometry(
	const struct xe_video_h265_sps *sps,
	const struct xe_video_h265_pps *pps,
	struct xe_video_h265_geometry *geometry)
{
	UNUSED_PARAMETER(sps);
	UNUSED_PARAMETER(pps);

	/* Leaves an empty geometry. */
	kern_memset(geometry, 0, sizeof(*geometry));
}

/*
 * Reports a CTB's place in the tile scan from its raster address.
 * XXX: not implemented; the raster address is reported.
 */
uint32_t
drv_xe_video_h265_tile_scan(
	const struct xe_video_h265_geometry *geometry,
	uint32_t address)
{
	UNUSED_PARAMETER(geometry);

	/* The raster order. */
	return address;
}

/*
 * Makes the scaling matrices a picture decodes with.
 * XXX: not implemented; the matrices are cleared.
 */
void
drv_xe_video_h265_matrices(
	const struct xe_video_h265_sps *sps,
	const struct xe_video_h265_pps *pps,
	struct xe_video_h265_matrices *matrices)
{
	UNUSED_PARAMETER(sps);
	UNUSED_PARAMETER(pps);

	/* Leaves empty matrices. */
	kern_memset(matrices, 0, sizeof(*matrices));
}
