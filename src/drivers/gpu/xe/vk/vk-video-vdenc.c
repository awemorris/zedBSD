/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The H.264 encoder of the media GT: the Xe2 VDEnc + MFX command builder,
 * the scratch layout and the H.264 header packers (vk-video-vdenc.h).
 */

#include "vk-video-vdenc.h"
#include "vk-batch.h"

#include <uapi/errno.h>

#include <stddef.h>
#include <stdint.h>

/*
 * Works out the 4x down-scaled surface of a picture.
 */
void
drv_xe_video_vdenc_ds_layout(
	uint32_t width,
	uint32_t height,
	struct xe_video_vdenc_ds_layout *ds)
{
	/* Not implemented yet: the layout is all zeros. */
	(void)width;
	(void)height;
	ds->width = 0U;
	ds->height = 0U;
	ds->pitch = 0U;
	ds->bytes = 0U;
}

/*
 * Lays out the scratch binding of an encode session.
 */
void
drv_xe_video_vdenc_scratch_layout(
	uint32_t width,
	uint32_t height,
	uint32_t slots,
	struct xe_video_vdenc_scratch *layout)
{
	/* Not implemented yet: the layout is all zeros. */
	(void)width;
	(void)height;
	(void)slots;
	layout->streamout_offset = 0U;
	layout->mb_status_offset = 0U;
	layout->row_store_offset = 0U;
	layout->row_store_bytes = 0U;
	layout->stats_offset = 0U;
	layout->ds_offset = 0U;
	layout->ds_slice_bytes = 0U;
	layout->ds_slots = 0U;
	layout->bytes = 0U;
}

/*
 * Checks a frame's sets against what the encoder takes.
 */
const char *
drv_xe_video_vdenc_check_sets(
	const struct xe_video_sps *sps,
	const struct xe_video_pps *pps)
{
	/* Not implemented yet: no set is taken. */
	(void)sps;
	(void)pps;
	return "the encoder is not implemented";
}

/*
 * Packs an SPS into one Annex-B NAL unit.
 */
int
drv_xe_video_vdenc_pack_sps(
	const struct xe_video_sps *sps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	/* Not implemented yet. */
	(void)sps;
	(void)out;
	(void)cap;
	*out_len = 0U;
	return ENOSYS;
}

/*
 * Packs a PPS into one Annex-B NAL unit.
 */
int
drv_xe_video_vdenc_pack_pps(
	const struct xe_video_pps *pps,
	uint8_t *out,
	size_t cap,
	size_t *out_len)
{
	/* Not implemented yet. */
	(void)pps;
	(void)out;
	(void)cap;
	*out_len = 0U;
	return ENOSYS;
}

/*
 * Packs the slice header the PAK inserts.
 */
int
drv_xe_video_vdenc_pack_slice_header(
	const struct xe_video_vdenc_encode *enc,
	uint8_t *out,
	size_t cap,
	size_t *out_bits)
{
	/* Not implemented yet. */
	(void)enc;
	(void)out;
	(void)cap;
	*out_bits = 0U;
	return ENOSYS;
}

/*
 * Writes the commands that encode one frame into a batch.
 */
int
drv_xe_video_vdenc_build(
	struct xe_gfx_batch *batch,
	const struct xe_video_vdenc_encode *enc)
{
	/* Not implemented yet: nothing is written. */
	(void)batch;
	(void)enc;
	return ENOSYS;
}
