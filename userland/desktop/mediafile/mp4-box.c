/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of ISO base media file format boxes shared by the MP4
 * reader and the fragmented MP4 push parser (mp4-box.h).
 */

#include "mp4-box.h"
#include "mediafile-private.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/*
 * Reads the box header at the start of some bytes.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_box_header(
	const unsigned char *data,
	size_t length,
	char type[4],
	uint64_t *header_size,
	uint64_t *box_size)
{
	/* Nothing is read yet. */
	(void)data;
	(void)length;
	(void)type;
	(void)header_size;
	(void)box_size;
	return ENOSYS;
}

/*
 * Reads the box at an offset of a buffer and moves the offset past it.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_box_next(
	const unsigned char *data,
	size_t size,
	size_t *offset,
	struct mf_box *box)
{
	/* Nothing is read yet. */
	(void)data;
	(void)size;
	(void)offset;
	(void)box;
	return ENOSYS;
}

/*
 * Finds the first child of a type among the boxes of a payload.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_box_find(
	const unsigned char *data,
	size_t size,
	const char *type,
	struct mf_box *box)
{
	/* Nothing is read yet. */
	(void)data;
	(void)size;
	(void)type;
	(void)box;
	return ENOSYS;
}

/*
 * Reads a media box's timescale, length and kind.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_media_header(
	const struct mf_box *mdia,
	uint32_t *timescale,
	struct media_track *info)
{
	/* Nothing is read yet. */
	(void)mdia;
	(void)timescale;
	(void)info;
	return ENOSYS;
}

/*
 * Reads the first sample entry of a sample table into a track.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_sample_entry(
	const struct mf_box *stbl,
	struct media_track *info)
{
	/* Nothing is read yet. */
	(void)stbl;
	(void)info;
	return ENOSYS;
}

/*
 * Reads a track's ID from its header.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_track_id(
	const struct mf_box *trak,
	uint32_t *id)
{
	/* Nothing is read yet. */
	(void)trak;
	(void)id;
	return ENOSYS;
}

/*
 * Reads a track extends box's defaults.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_trex(
	const struct mf_box *trex,
	uint32_t *track_id,
	uint32_t *duration,
	uint32_t *size,
	uint32_t *flags)
{
	/* Nothing is read yet. */
	(void)trex;
	(void)track_id;
	(void)duration;
	(void)size;
	(void)flags;
	return ENOSYS;
}

/*
 * Reads a track fragment header.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_tfhd(
	const struct mf_box *tfhd,
	struct mf_tfhd *result)
{
	/* Nothing is read yet. */
	(void)tfhd;
	(void)result;
	return ENOSYS;
}

/*
 * Reads a track fragment decode time.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_tfdt(
	const struct mf_box *tfdt,
	uint64_t *time)
{
	/* Nothing is read yet. */
	(void)tfdt;
	(void)time;
	return ENOSYS;
}

/*
 * Reads a track run's own fields and finds its records.
 *
 * Not built yet: returns ENOSYS.
 */
int
mf_mp4_trun(
	const struct mf_box *trun,
	struct mf_trun *result)
{
	/* Nothing is read yet. */
	(void)trun;
	(void)result;
	return ENOSYS;
}

/*
 * Reads one sample of a run with the defaults applied.
 *
 * Not built yet: writes a sample of zeros.
 */
void
mf_mp4_trun_sample(
	const struct mf_trun *run,
	uint32_t index,
	uint32_t default_duration,
	uint32_t default_size,
	uint32_t default_flags,
	struct mf_trun_sample *sample)
{
	/* Nothing is read yet. */
	(void)run;
	(void)index;
	(void)default_duration;
	(void)default_size;
	(void)default_flags;
	memset(sample, 0, sizeof(*sample));
}
