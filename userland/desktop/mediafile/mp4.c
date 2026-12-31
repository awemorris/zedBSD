/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MP4 and MOV reader (ISO base media file format).  The movie box (moov)
 * is read whole; each track's sample table (stsd, stts, ctts, stsc, stsz or
 * stz2, stco or co64, stss) becomes one list of its samples with their
 * offsets, sizes, times and sync flags, and packets are handed out in the
 * order of their offsets in the file, but for a track that this order would
 * leave behind the others (mp4_read).  An edit list's first edit shifts the
 * presentation times (the delay B-frames bring, or an empty edit at the
 * start).
 *
 * A fragmented file (a movie box with mvex, then movie fragments, moof) is
 * read whole when it is opened: each fragment's track runs (traf: tfhd, tfdt,
 * trun) are added to the samples of the track whose tkhd has the same
 * track_ID, with the defaults of its trex.  A sample the index places outside
 * the file (a file cut short, a damaged table) is left out and counted
 * (media_file_track.dropped_count).
 */

#include "mediafile-private.h"
#include "mp4-box.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The largest movie box read into memory. */
#define MP4_MOOV_MAX		(64U * 1024U * 1024U)

/* The most samples a track may have (a day of 120 fps video is about 10 million). */
#define MP4_SAMPLES_MAX		(16U * 1024U * 1024U)

/* The largest movie fragment box read into memory. */
#define MP4_MOOF_MAX		(16U * 1024U * 1024U)

/*
 * The latest decoding time a fragment's sample may have, in seconds (about
 * 272 years): its time in microseconds, and the sums made of it, then fit
 * in 64 bits whatever the track's timescale.
 */
#define MP4_SECONDS_MAX		((int64_t)1 << 33)

/*
 * How far the sample the file's order gives may decode after the next one
 * of another track (us).  A player writes a sound packet only while it is
 * less than half a second ahead of what is heard (MEDIA_SOUND_AHEAD_MS in
 * media.h), and reads no picture meanwhile, so this is well under that.
 */
#define MP4_SPREAD_US		200000U

/* How far before a seek's time an Opus decoder reads: 80 milliseconds (RFC 7845 4.6). */
#define MP4_OPUS_PREROLL_US	80000

/* The samples a track's list first makes room for when fragments add to it. */
#define MP4_SAMPLES_FIRST	256U

/*
 * One sample of a track: where its bytes are, how many, its decoding time
 * and the offset of its presentation time (both in the track's timescale),
 * and whether a decoder can start at it.
 */
struct mp4_sample {
	uint64_t offset;
	int64_t dts;
	uint32_t size;
	int32_t cts;
	unsigned key;
};

/*
 * One track's samples (room for capacity of them; the movie fragments add
 * to the list), the next one to hand out, its timescale and how far its
 * presentation times are moved (the edit list: subtracted from each), the
 * decoding time after its last sample (where a fragment without a tfdt
 * goes on), its track_ID (tkhd), and the defaults its trex gives the
 * samples of its fragments (duration, size, flags).
 */
struct mp4_track {
	struct mp4_sample *samples;
	uint64_t count;
	uint64_t capacity;
	uint64_t next;
	uint32_t timescale;
	int64_t shift;
	int64_t end;
	uint32_t id;
	uint32_t default_duration;
	uint32_t default_size;
	uint32_t default_flags;
};

/*
 * The reader's state: the movie box, whether the movie is fragmented (its
 * mvex, which says moof boxes follow), and each track's samples.
 */
struct mp4_state {
	unsigned char *moov;
	size_t moov_size;
	uint32_t movie_timescale;
	unsigned fragmented;
	struct mp4_track tracks[MF_TRACK_MAX];
};

/*
 * What one track fragment (traf) says its samples are, before each run
 * (trun) gives its own: the track, where its data starts and goes on (the
 * end of the run before), its decoding time, and the defaults of its tfhd
 * (or the track's trex).
 */
struct mp4_fragment {
	struct mp4_track *track;
	uint64_t base;
	uint64_t cursor;
	int64_t time;
	uint32_t duration;
	uint32_t size;
	uint32_t flags;
};

/* The tables of one track's sample table box, found before they are combined. */
struct mp4_tables {
	struct mf_box stts;
	struct mf_box ctts;
	struct mf_box stsc;
	struct mf_box stsz;
	struct mf_box stco;
	struct mf_box stss;
	unsigned has_ctts;
	unsigned has_stss;
	unsigned compact_sizes;
	unsigned wide_offsets;
};

static int mp4_open(struct media_file *file);
static int mp4_read(struct media_file *file, struct media_packet *packet);
static int mp4_seek(struct media_file *file, int64_t time_us);
static void mp4_close(struct media_file *file);
static int find_moov(struct media_file *file, uint64_t *offset, uint64_t *size);
static int top_box(struct media_file *file, uint64_t position, char *type, uint64_t *header_size, uint64_t *box_size);
static int read_movie_header(struct mp4_state *state, struct media_file *file);
static int read_track(struct media_file *file, struct mp4_state *state, const struct mf_box *trak);
static void read_edit_list(const struct mf_box *trak, uint32_t movie_timescale, struct mp4_track *track, struct media_track *info);
static int find_tables(const struct mf_box *stbl, struct mp4_tables *tables);
static int build_samples(const struct mp4_tables *tables, struct mp4_track *track);
static int fill_sizes(const struct mp4_tables *tables, struct mp4_track *track);
static int fill_offsets(const struct mp4_tables *tables, struct mp4_track *track);
static int fill_times(const struct mp4_tables *tables, struct mp4_track *track);
static int fill_sync(const struct mp4_tables *tables, struct mp4_track *track);
static int64_t sample_pts_us(const struct mp4_track *track, const struct mp4_sample *sample);
static int64_t sample_dts_us(const struct mp4_track *track, const struct mp4_sample *sample);
static void read_extends(struct media_file *file, struct mp4_state *state);
static struct mp4_track *track_by_id(struct media_file *file, struct mp4_state *state, uint32_t id);
static int read_fragments(struct media_file *file, struct mp4_state *state);
static int read_moof(struct media_file *file, struct mp4_state *state, uint64_t moof_offset, uint64_t size);
static int read_traf(struct media_file *file, struct mp4_state *state, const struct mf_box *traf, uint64_t moof_offset, uint64_t *implicit);
static int read_tfhd(struct media_file *file, struct mp4_state *state, const struct mf_box *tfhd, uint64_t moof_offset, uint64_t implicit, struct mp4_fragment *fragment);
static void read_tfdt(const struct mf_box *tfdt, struct mp4_fragment *fragment);
static int read_trun(const struct mf_box *trun, struct mp4_fragment *fragment);
static int append_sample(struct mp4_track *track, const struct mp4_sample *sample);
static void drop_outside(const struct media_file *file, struct mp4_track *track, struct media_track *info);
static void finish_tracks(struct media_file *file, struct mp4_state *state);

/* The reader as mediafile.c calls it. */
const struct mf_format mf_mp4_format = {
	"mp4",
	mp4_open,
	mp4_read,
	mp4_seek,
	mp4_close,
};

/*
 * Reads the movie box and every track's sample table.
 */
static int
mp4_open(
	struct media_file *file)
{
	struct mp4_state *state;
	struct mf_box trak;
	struct mf_box mvex;
	uint64_t offset;
	uint64_t size;
	size_t cursor;
	int compared;
	int error;

	/* The state. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Kept in the file, so that media_file_close frees it on any failure. */
	file->state = state;

	/* Where the movie box is. */
	error = find_moov(file, &offset, &size);
	if (error != 0)
		return error;

	/* Refuses a movie box too large to be real. */
	if (size > MP4_MOOV_MAX)
		return EINVAL;

	/* The movie box, whole. */
	state->moov_size = (size_t)size;
	state->moov = malloc(state->moov_size);
	if (state->moov == NULL)
		return ENOMEM;

	/* Its bytes. */
	error = mf_read_at(file, offset, state->moov, state->moov_size);
	if (error != 0)
		return error;

	/* The movie's timescale and length. */
	error = read_movie_header(state, file);
	if (error != 0)
		return error;

	/* A movie extends box says the samples are (also) in movie fragments after the movie. */
	error = mf_box_find(state->moov, state->moov_size, "mvex", &mvex);
	if (error == 0)
		state->fragmented = 1U;

	/* Each track. */
	cursor = 0;
	for (;;) {
		/* The next box of the movie. */
		error = mf_box_next(state->moov, state->moov_size, &cursor, &trak);
		if (error == ENODATA)
			break;

		/* Refuses a damaged movie box. */
		if (error != 0)
			return error;

		/* Only the tracks, and no more than there is room for. */
		compared = memcmp(trak.type, "trak", 4);
		if (compared != 0 || file->track_count == MF_TRACK_MAX)
			continue;

		/* The track's media and samples. */
		error = read_track(file, state, &trak);
		if (error != 0)
			return error;
	}

	/* Refuses a movie without a track. */
	if (file->track_count == 0)
		return EINVAL;

	/* A fragmented movie: the trex defaults, then the samples of every fragment. */
	if (state->fragmented) {
		read_extends(file, state);
		error = read_fragments(file, state);
		if (error != 0)
			return error;
	}

	/* The samples outside the file left out, the counts and the lengths. */
	finish_tracks(file, state);

	/* Succeeded: the tracks are read. */
	return 0;
}

/*
 * Hands out the sample whose bytes come first in the file among the next
 * sample of each track, or the one that decodes first when the other
 * decodes more than MP4_SPREAD_US after it.  Some files hold the sound of a
 * time long before its pictures; read in the file's order alone, the
 * pictures would come later and later than the sound.
 */
static int
mp4_read(
	struct media_file *file,
	struct media_packet *packet)
{
	struct mp4_state *state;
	struct mp4_track *track;
	struct mp4_sample *sample;
	struct mp4_sample *best;
	struct mp4_sample *behind;
	int64_t best_us;
	int64_t behind_us;
	int64_t dts_us;
	unsigned best_track;
	unsigned behind_track;
	unsigned i;
	int error;

	/* The next sample that comes first in the file, and the one that decodes first. */
	state = file->state;
	best = NULL;
	best_us = 0;
	best_track = 0;
	behind = NULL;
	behind_us = 0;
	behind_track = 0;
	for (i = 0; i < file->track_count; i++) {
		/* A track with samples left. */
		track = &state->tracks[i];
		if (track->next >= track->count)
			continue;

		/* Kept when it comes before the best so far. */
		sample = &track->samples[track->next];
		dts_us = sample_dts_us(track, sample);
		if (best == NULL || sample->offset < best->offset) {
			best = sample;
			best_us = dts_us;
			best_track = i;
		}

		/* Kept when it decodes before the earliest so far. */
		if (behind == NULL || dts_us < behind_us) {
			behind = sample;
			behind_us = dts_us;
			behind_track = i;
		}
	}

	/* Every track is at its end. */
	if (best == NULL)
		return ENODATA;

	/* A track left too far behind goes first. */
	if ((uint64_t)best_us - (uint64_t)behind_us > MP4_SPREAD_US) {
		best = behind;
		best_track = behind_track;
	}

	/* Its bytes. */
	error = mf_packet_room(file, best->size);
	if (error != 0)
		return error;

	/* Read from the file. */
	error = mf_read_at(file, best->offset, file->buffer, best->size);
	if (error != 0)
		return error;

	/* The packet, and the track moves on. */
	track = &state->tracks[best_track];
	packet->track = best_track;
	packet->pts_us = sample_pts_us(track, best);
	packet->dts_us = sample_dts_us(track, best);
	packet->keyframe = (int)best->key;
	packet->data = file->buffer;
	packet->size = best->size;
	track->next++;

	/* Succeeded: one packet. */
	return 0;
}

/*
 * Moves the first video track to its last sync sample at or before the
 * time, and every other track to its last sample that decodes no later
 * than that sync sample.  An Opus track starts its pre-roll before that,
 * for its decoder to settle; what comes before the time is dropped after it.
 */
static int
mp4_seek(
	struct media_file *file,
	int64_t time_us)
{
	struct mp4_state *state;
	struct mp4_track *track;
	struct mp4_track *lead;
	unsigned lead_index;
	uint64_t i;
	uint64_t chosen;
	int64_t start_us;
	int64_t wanted_us;
	int64_t pts_us;
	int64_t dts_us;
	unsigned t;

	/* The track that decides: the first video track, else the first. */
	state = file->state;
	lead_index = 0;
	for (t = 0; t < file->track_count; t++) {
		/* The first video track with samples. */
		if (file->tracks[t].kind == MEDIA_TRACK_VIDEO && state->tracks[t].count != 0) {
			lead_index = t;
			break;
		}
	}

	/* Its last sync sample presented at or before the time (the first one when none is); Opus leading, its pre-roll before it. */
	lead = &state->tracks[lead_index];
	wanted_us = time_us;
	if (file->tracks[lead_index].codec == MEDIA_CODEC_OPUS)
		wanted_us = time_us - MP4_OPUS_PREROLL_US;

	/* The lead's sync sample to start from. */
	chosen = 0;
	for (i = 0; i < lead->count; i++) {
		/* A sync sample not after the time. */
		if (!lead->samples[i].key)
			continue;

		/* Kept while it is not after the time. */
		pts_us = sample_pts_us(lead, &lead->samples[i]);
		if (pts_us <= wanted_us)
			chosen = i;
	}

	/* The lead starts there; the others decode from the same time. */
	lead->next = chosen;
	start_us = 0;
	if (lead->count != 0)
		start_us = sample_dts_us(lead, &lead->samples[chosen]);

	/* Each other track: its last sample decoding at or before that time. */
	for (t = 0; t < file->track_count; t++) {
		/* Not the lead. */
		if (t == lead_index)
			continue;

		/* The last sample not after the start (the first when none is), Opus's pre-roll before it. */
		wanted_us = start_us;
		if (file->tracks[t].codec == MEDIA_CODEC_OPUS)
			wanted_us = start_us - MP4_OPUS_PREROLL_US;

		/* The track's samples, read from the first. */
		track = &state->tracks[t];
		track->next = 0;
		for (i = 0; i < track->count; i++) {
			/* Stops at the first sample past the start. */
			dts_us = sample_dts_us(track, &track->samples[i]);
			if (dts_us > wanted_us)
				break;

			/* Kept while it is not past the start. */
			track->next = i;
		}
	}

	/* Succeeded: the tracks are moved. */
	return 0;
}

/*
 * Lets the reader's state go.
 */
static void
mp4_close(
	struct media_file *file)
{
	struct mp4_state *state;
	unsigned i;

	/* Each track's samples, the movie box and the state. */
	state = file->state;
	for (i = 0; i < MF_TRACK_MAX; i++)
		free(state->tracks[i].samples);

	/* The movie box and the state. */
	free(state->moov);
	free(state);
	file->state = NULL;
}

/*
 * Finds the movie box among the file's top-level boxes.  Returns 0 with its
 * payload's offset and size, or EINVAL when there is none.
 */
static int
find_moov(
	struct media_file *file,
	uint64_t *offset,
	uint64_t *size)
{
	char type[4];
	uint64_t position;
	uint64_t header_size;
	uint64_t box_size;
	int compared;
	int error;

	/* Each top-level box in turn. */
	position = 0;
	for (;;) {
		/* Its header; the end of the file, or a damaged box, without a movie box. */
		error = top_box(file, position, type, &header_size, &box_size);
		if (error == ENODATA)
			return EINVAL;
		if (error != 0)
			return error;

		/* The movie box. */
		compared = memcmp(type, "moov", 4);
		if (compared == 0) {
			*offset = position + header_size;
			*size = box_size - header_size;
			return 0;
		}

		/* The next box. */
		position += box_size;
	}
}

/*
 * Reads the header of the top-level box at a position of the file: its
 * type, the header's size and the box's size.  Returns 0, ENODATA when too
 * few bytes are left for a header, EINVAL for a box smaller than its
 * header or running past the end of the file, or the reading's error.
 */
static int
top_box(
	struct media_file *file,
	uint64_t position,
	char *type,
	uint64_t *header_size,
	uint64_t *box_size)
{
	unsigned char header[16];
	int error;

	/* The end of the file (trailing bytes too few for a header are ignored). */
	if (position > file->size || file->size - position < 8U)
		return ENODATA;

	/* The 32-bit size and the type. */
	error = mf_read_at(file, position, header, 8U);
	if (error != 0)
		return error;

	/* The size: 32-bit, 64-bit after the type (1), or to the end of the file (0). */
	*header_size = 8U;
	*box_size = mf_be32(header);
	if (*box_size == 1U) {
		error = mf_read_at(file, position + 8U, header + 8, 8U);
		if (error != 0)
			return error;

		/* The 64-bit size. */
		*box_size = mf_be64(header + 8);
		*header_size = 16U;
	} else if (*box_size == 0U) {
		*box_size = file->size - position;
	}

	/* Refuses a box smaller than its header or past the end. */
	if (*box_size < *header_size || *box_size > file->size - position)
		return EINVAL;

	/* Succeeded: the box's type and sizes. */
	memcpy(type, header + 4, 4);
	return 0;
}

/*
 * Reads the movie header: the movie's timescale (for the edit lists) and
 * the presentation's length.
 */
static int
read_movie_header(
	struct mp4_state *state,
	struct media_file *file)
{
	struct mf_box mvhd;
	uint64_t duration;
	int error;

	/* The movie header. */
	error = mf_box_find(state->moov, state->moov_size, "mvhd", &mvhd);
	if (error != 0)
		return EINVAL;

	/* Version 1 has 64-bit times; version 0 32-bit ones. */
	if (mvhd.size >= 32U && mvhd.payload[0] == 1U) {
		state->movie_timescale = mf_be32(mvhd.payload + 20);
		duration = mf_be64(mvhd.payload + 24);
	} else if (mvhd.size >= 20U) {
		state->movie_timescale = mf_be32(mvhd.payload + 12);
		duration = mf_be32(mvhd.payload + 16);
	} else {
		return EINVAL;
	}

	/* The length in microseconds (an unknown length is all ones). */
	if (duration != UINT64_MAX && duration != UINT32_MAX && duration <= (uint64_t)INT64_MAX)
		file->duration_us = mf_scale_us((int64_t)duration, state->movie_timescale);

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads one track: its media header, handler, sample description, edit
 * list and sample table.  A track this reader cannot use (no sample table,
 * no samples) is left out.
 */
static int
read_track(
	struct media_file *file,
	struct mp4_state *state,
	const struct mf_box *trak)
{
	struct mp4_track *track;
	struct media_track *info;
	struct mp4_tables tables;
	struct mf_box mdia;
	struct mf_box minf;
	struct mf_box stbl;
	int error;

	/* The slot of the next track, emptied of a track left out before. */
	track = &state->tracks[file->track_count];
	info = &file->tracks[file->track_count];
	free((void *)info->private_data);
	free(track->samples);
	memset(track, 0, sizeof(*track));
	memset(info, 0, sizeof(*info));

	/* The media box; a track without one is left out. */
	error = mf_box_find(trak->payload, trak->size, "mdia", &mdia);
	if (error == ENODATA)
		return 0;

	/* Refuses a damaged media box. */
	if (error != 0)
		return error;

	/* Its timescale, length and kind. */
	error = mf_mp4_media_header(&mdia, &track->timescale, info);
	if (error != 0)
		return error;

	/* The media information and its sample table. */
	error = mf_box_find(mdia.payload, mdia.size, "minf", &minf);
	if (error == 0)
		error = mf_box_find(minf.payload, minf.size, "stbl", &stbl);

	/* A track without a sample table is left out. */
	if (error == ENODATA)
		return 0;

	/* Refuses a damaged media information box. */
	if (error != 0)
		return error;

	/* The codec and its private data. */
	error = mf_mp4_sample_entry(&stbl, info);
	if (error != 0)
		return error;

	/* The tables; a fragmented movie's track may have none, its samples all in the fragments. */
	error = find_tables(&stbl, &tables);
	if (error == ENODATA && !state->fragmented)
		return 0;

	/* Refuses a damaged sample table. */
	if (error != 0 && error != ENODATA)
		return error;

	/* The samples the tables describe. */
	if (error == 0) {
		/* Unfragmented video without composition offsets supplies a display clock sequence, not picture-specific PTS. */
		if (info->kind == MEDIA_TRACK_VIDEO && !tables.has_ctts && !state->fragmented)
			info->decode_order_times = 1;
		error = build_samples(&tables, track);
		if (error != 0)
			return error;
	}

	/* The track's ID (for its fragments), a picture's turn, the edit list's shift, and the track is counted. */
	mf_mp4_track_id(trak, &track->id);
	if (info->kind == MEDIA_TRACK_VIDEO)
		info->turn = mf_mp4_track_turn(trak);
	read_edit_list(trak, state->movie_timescale, track, info);
	file->track_count++;

	/* Succeeded: the track is read. */
	return 0;
}

/*
 * Reads the first edit of a track's edit list: an empty edit delays the
 * track (by its length in the movie's timescale), and the media time of the
 * first real edit is where the presentation starts (B-frames' delay).
 */
static void
read_edit_list(
	const struct mf_box *trak,
	uint32_t movie_timescale,
	struct mp4_track *track,
	struct media_track *info)
{
	int64_t shift;
	int64_t end_us;
	int found;

	/* The shift and the end of the presentation, when the list says them. */
	found = mf_mp4_edit_shift(trak, movie_timescale, track->timescale, &shift, &end_us);
	if (found == 0)
		return;

	/* The track keeps the shift (its timescale's units) and the file the end. */
	track->shift = shift;
	info->end_us = end_us;
}

/*
 * Finds the tables of a sample table box.  Returns 0, ENODATA when the
 * required ones (sizes, chunk offsets, sample-to-chunk, times) are not all
 * there, or EINVAL.
 */
static int
find_tables(
	const struct mf_box *stbl,
	struct mp4_tables *tables)
{
	int error;

	/* The times, the chunks and the sizes are required. */
	memset(tables, 0, sizeof(*tables));
	error = mf_box_find(stbl->payload, stbl->size, "stts", &tables->stts);
	if (error != 0)
		return error;

	/* The sample-to-chunk table. */
	error = mf_box_find(stbl->payload, stbl->size, "stsc", &tables->stsc);
	if (error != 0)
		return error;

	/* The sizes: stsz, or the compact stz2. */
	error = mf_box_find(stbl->payload, stbl->size, "stsz", &tables->stsz);
	if (error == ENODATA) {
		error = mf_box_find(stbl->payload, stbl->size, "stz2", &tables->stsz);
		tables->compact_sizes = 1U;
	}

	/* Neither size table. */
	if (error != 0)
		return error;

	/* The chunk offsets: stco, or the 64-bit co64. */
	error = mf_box_find(stbl->payload, stbl->size, "stco", &tables->stco);
	if (error == ENODATA) {
		error = mf_box_find(stbl->payload, stbl->size, "co64", &tables->stco);
		tables->wide_offsets = 1U;
	}

	/* Neither offset table. */
	if (error != 0)
		return error;

	/* The optional composition offsets and sync samples. */
	error = mf_box_find(stbl->payload, stbl->size, "ctts", &tables->ctts);
	if (error == 0)
		tables->has_ctts = 1U;

	/* No sync table means every sample is one. */
	error = mf_box_find(stbl->payload, stbl->size, "stss", &tables->stss);
	if (error == 0)
		tables->has_stss = 1U;

	/* Succeeded: the tables are found. */
	return 0;
}

/*
 * Turns a track's tables into its list of samples.
 */
static int
build_samples(
	const struct mp4_tables *tables,
	struct mp4_track *track)
{
	int error;

	/* The count and sizes first, which make the list. */
	error = fill_sizes(tables, track);
	if (error != 0)
		return error;

	/* Where each sample is. */
	error = fill_offsets(tables, track);
	if (error != 0)
		return error;

	/* When each is decoded and presented. */
	error = fill_times(tables, track);
	if (error != 0)
		return error;

	/* Where a decoder can start. */
	error = fill_sync(tables, track);
	if (error != 0)
		return error;

	/* Succeeded: the list is complete. */
	return 0;
}

/*
 * Reads the sample count and sizes (stsz, or stz2 with 4, 8 or 16 bits a
 * size) and makes the track's list.
 */
static int
fill_sizes(
	const struct mp4_tables *tables,
	struct mp4_track *track)
{
	const unsigned char *data;
	uint32_t fixed;
	uint32_t count;
	uint32_t i;
	unsigned field;
	uint64_t needed;

	/* The header: version and flags, then the fixed size (or the field width) and the count. */
	data = tables->stsz.payload;
	if (tables->stsz.size < 12U)
		return EINVAL;

	/* The fixed size, else the compact table's field width. */
	fixed = mf_be32(data + 4);
	field = 32U;
	if (tables->compact_sizes) {
		fixed = 0;
		field = data[7];
	}

	/* Refuses a count too large, or a compact width that is not 4, 8 or 16. */
	count = mf_be32(data + 8);
	if (count > MP4_SAMPLES_MAX || (tables->compact_sizes && field != 4U && field != 8U && field != 16U))
		return EINVAL;

	/* A track without samples is left with an empty list. */
	if (count == 0)
		return 0;

	/* The bytes the table needs: the header, and the sizes unless they are all the same. */
	needed = 12U;
	if (fixed == 0)
		needed += ((uint64_t)count * field + 7U) / 8U;

	/* Refuses a table shorter than its count says. */
	if (needed > tables->stsz.size)
		return EINVAL;

	/* The list. */
	track->samples = calloc(count, sizeof(*track->samples));
	if (track->samples == NULL)
		return ENOMEM;

	/* The count of samples listed, which is all the list has room for. */
	track->count = count;
	track->capacity = count;

	/* Each size: the fixed one, or its entry of the field's width. */
	for (i = 0; i < count; i++) {
		/* The fixed size. */
		if (fixed != 0) {
			track->samples[i].size = fixed;
			continue;
		}

		/* An entry of 32, 16, 8 or 4 bits. */
		if (field == 32U)
			track->samples[i].size = mf_be32(data + 12 + (size_t)i * 4U);
		else if (field == 16U)
			track->samples[i].size = mf_be16(data + 12 + (size_t)i * 2U);
		else if (field == 8U)
			track->samples[i].size = data[12 + i];
		else if (i % 2U == 0U)
			track->samples[i].size = (uint32_t)(data[12 + i / 2U] >> 4) & 0x0fU;
		else
			track->samples[i].size = (uint32_t)data[12 + i / 2U] & 0x0fU;
	}

	/* Succeeded: the sizes are in. */
	return 0;
}

/*
 * Places the samples in their chunks: the sample-to-chunk table says how
 * many samples each run of chunks holds, and the samples of a chunk follow
 * each other from the chunk's offset.
 */
static int
fill_offsets(
	const struct mp4_tables *tables,
	struct mp4_track *track)
{
	const unsigned char *stsc;
	const unsigned char *stco;
	uint32_t entries;
	uint32_t chunks;
	uint32_t entry;
	uint32_t first;
	uint32_t last;
	uint32_t per_chunk;
	uint32_t chunk;
	uint32_t i;
	uint64_t sample;
	uint64_t offset;
	size_t width;

	/* The tables' counts, and refuses tables shorter than them. */
	stsc = tables->stsc.payload;
	stco = tables->stco.payload;
	if (tables->stsc.size < 8U || tables->stco.size < 8U)
		return EINVAL;

	/* The counts of runs and chunks, and the offsets' width. */
	entries = mf_be32(stsc + 4);
	chunks = mf_be32(stco + 4);
	width = 4U;
	if (tables->wide_offsets)
		width = 8U;

	/* The tables hold what their counts say. */
	if ((uint64_t)entries * 12U > tables->stsc.size - 8U || (uint64_t)chunks * width > tables->stco.size - 8U)
		return EINVAL;

	/* Each run of chunks, each chunk of the run, each sample of the chunk. */
	sample = 0;
	for (entry = 0; entry < entries && sample < track->count; entry++) {
		/* The run's first chunk (1-based), its samples a chunk, and its last chunk. */
		first = mf_be32(stsc + 8 + (size_t)entry * 12U);
		per_chunk = mf_be32(stsc + 12 + (size_t)entry * 12U);
		last = chunks;
		if (entry + 1U < entries)
			last = mf_be32(stsc + 8 + ((size_t)entry + 1U) * 12U) - 1U;

		/* Refuses a run that starts at chunk 0 or past the chunks. */
		if (first == 0 || first > chunks || last > chunks)
			return EINVAL;

		/* Each chunk of the run. */
		for (chunk = first; chunk <= last && sample < track->count; chunk++) {
			/* The chunk's offset. */
			if (width == 8U)
				offset = mf_be64(stco + 8 + ((size_t)chunk - 1U) * 8U);
			else
				offset = mf_be32(stco + 8 + ((size_t)chunk - 1U) * 4U);

			/* Its samples, one after another. */
			for (i = 0; i < per_chunk && sample < track->count; i++) {
				/* Where this sample is, and the next starts after it. */
				track->samples[sample].offset = offset;
				offset += track->samples[sample].size;
				sample++;
			}
		}
	}

	/* Refuses a table that places fewer samples than there are. */
	if (sample != track->count)
		return EINVAL;

	/* Succeeded: every sample has its offset. */
	return 0;
}

/*
 * Gives each sample its decoding time (the running sum of the durations in
 * stts) and its composition offset (ctts, signed).
 */
static int
fill_times(
	const struct mp4_tables *tables,
	struct mp4_track *track)
{
	const unsigned char *data;
	uint32_t entries;
	uint32_t entry;
	uint32_t run;
	uint32_t i;
	uint32_t delta;
	int32_t cts;
	uint64_t sample;
	int64_t time;

	/* The time-to-sample table; refuses one shorter than its count. */
	data = tables->stts.payload;
	if (tables->stts.size < 8U)
		return EINVAL;

	/* The count of runs. */
	entries = mf_be32(data + 4);
	if ((uint64_t)entries * 8U > tables->stts.size - 8U)
		return EINVAL;

	/* Each run of samples with the same duration. */
	sample = 0;
	time = 0;
	for (entry = 0; entry < entries && sample < track->count; entry++) {
		/* The run's length and duration. */
		run = mf_be32(data + 8 + (size_t)entry * 8U);
		delta = mf_be32(data + 12 + (size_t)entry * 8U);
		for (i = 0; i < run && sample < track->count; i++) {
			/* This sample decodes at the running time. */
			track->samples[sample].dts = time;
			time += delta;
			sample++;
		}
	}

	/* A fragment without its own decoding time goes on after the last sample. */
	track->end = time;

	/* No composition offsets: presentation is decoding order. */
	if (!tables->has_ctts)
		return 0;

	/* The composition table; refuses one shorter than its count. */
	data = tables->ctts.payload;
	if (tables->ctts.size < 8U)
		return EINVAL;

	/* The count of runs. */
	entries = mf_be32(data + 4);
	if ((uint64_t)entries * 8U > tables->ctts.size - 8U)
		return EINVAL;

	/* Each run of samples with the same offset (read as signed, as writers use both versions so). */
	sample = 0;
	for (entry = 0; entry < entries && sample < track->count; entry++) {
		/* The run's length and offset. */
		run = mf_be32(data + 8 + (size_t)entry * 8U);
		cts = (int32_t)mf_be32(data + 12 + (size_t)entry * 8U);
		for (i = 0; i < run && sample < track->count; i++) {
			/* This sample's offset. */
			track->samples[sample].cts = cts;
			sample++;
		}
	}

	/* Succeeded: every sample has its times. */
	return 0;
}

/*
 * Marks the sync samples: those stss names (1-based), or every sample when
 * the track has no stss.
 */
static int
fill_sync(
	const struct mp4_tables *tables,
	struct mp4_track *track)
{
	const unsigned char *data;
	uint32_t entries;
	uint32_t entry;
	uint32_t number;
	uint64_t i;

	/* No sync table: every sample is one. */
	if (!tables->has_stss) {
		for (i = 0; i < track->count; i++)
			track->samples[i].key = 1U;

		/* Succeeded: every sample is a sync sample. */
		return 0;
	}

	/* The sync table; refuses one shorter than its count. */
	data = tables->stss.payload;
	if (tables->stss.size < 8U)
		return EINVAL;

	/* The count of sync samples. */
	entries = mf_be32(data + 4);
	if ((uint64_t)entries * 4U > tables->stss.size - 8U)
		return EINVAL;

	/* Each named sample (numbers past the last are ignored). */
	for (entry = 0; entry < entries; entry++) {
		/* The sample's number, from 1. */
		number = mf_be32(data + 8 + (size_t)entry * 4U);
		if (number >= 1U && number <= track->count)
			track->samples[number - 1U].key = 1U;
	}

	/* Succeeded: the sync samples are marked. */
	return 0;
}

/*
 * Reports a sample's presentation time in microseconds (after the edit
 * list's shift).
 */
static int64_t
sample_pts_us(
	const struct mp4_track *track,
	const struct mp4_sample *sample)
{
	/* Decoding time, plus the composition offset, less the shift. */
	return mf_scale_us(sample->dts + sample->cts - track->shift, track->timescale);
}

/*
 * Reports a sample's decoding time in microseconds (after the same shift).
 */
static int64_t
sample_dts_us(
	const struct mp4_track *track,
	const struct mp4_sample *sample)
{
	/* Decoding time less the shift. */
	return mf_scale_us(sample->dts - track->shift, track->timescale);
}

/*
 * Reads the movie extends box's track extends (trex): the defaults each
 * track's fragments use for a sample's duration, size and flags when
 * neither the fragment nor the run gives them.
 */
static void
read_extends(
	struct media_file *file,
	struct mp4_state *state)
{
	struct mf_box mvex;
	struct mf_box trex;
	struct mp4_track *track;
	uint32_t id;
	uint32_t duration;
	uint32_t size;
	uint32_t flags;
	size_t offset;
	int compared;
	int error;

	/* The movie extends box. */
	error = mf_box_find(state->moov, state->moov_size, "mvex", &mvex);
	if (error != 0)
		return;

	/* Each of its boxes. */
	offset = 0;
	for (;;) {
		/* The next one; the end or a damaged one ends the defaults. */
		error = mf_box_next(mvex.payload, mvex.size, &offset, &trex);
		if (error != 0)
			return;

		/* Only the track extends boxes. */
		compared = memcmp(trex.type, "trex", 4);
		if (compared != 0)
			continue;

		/* Only a whole one (version and flags, then five numbers). */
		error = mf_mp4_trex(&trex, &id, &duration, &size, &flags);
		if (error != 0)
			continue;

		/* The track it is for; one left out has no defaults to keep. */
		track = track_by_id(file, state, id);
		if (track == NULL)
			continue;

		/* Its defaults (the sample description index after the ID is not used: the first entry is). */
		track->default_duration = duration;
		track->default_size = size;
		track->default_flags = flags;
	}
}

/*
 * Finds the track whose track_ID is id, or NULL when no track read has it.
 */
static struct mp4_track *
track_by_id(
	struct media_file *file,
	struct mp4_state *state,
	uint32_t id)
{
	unsigned i;

	/* ID 0 names no track. */
	if (id == 0)
		return NULL;

	/* Each track read. */
	for (i = 0; i < file->track_count; i++) {
		/* The track with the ID. */
		if (state->tracks[i].id == id)
			return &state->tracks[i];
	}

	/* No track has it (or it was left out). */
	return NULL;
}

/*
 * Reads every movie fragment (moof) among the file's top-level boxes and
 * adds its samples to their tracks.  A box running past the end of the
 * file, or a damaged fragment, ends the fragments (a file cut short plays
 * to where it ends).  Returns 0, or ENOMEM.
 */
static int
read_fragments(
	struct media_file *file,
	struct mp4_state *state)
{
	char type[4];
	uint64_t position;
	uint64_t header_size;
	uint64_t box_size;
	int compared;
	int error;

	/* Each top-level box in turn. */
	position = 0;
	for (;;) {
		/* Its header; the end of the file or a box cut short ends the fragments. */
		error = top_box(file, position, type, &header_size, &box_size);
		if (error == ENODATA || error == EINVAL)
			return 0;
		if (error != 0)
			return error;

		/* A movie fragment, read whole (with its header, as offsets in it count from its start). */
		compared = memcmp(type, "moof", 4);
		if (compared == 0) {
			error = read_moof(file, state, position, box_size);
			if (error == ENOMEM)
				return error;

			/* A damaged fragment ends the fragments. */
			if (error != 0)
				return 0;
		}

		/* The next box. */
		position += box_size;
	}
}

/*
 * Reads one movie fragment at moof_offset of the file (size bytes with its
 * header) and adds the samples of each of its track fragments.  Returns 0,
 * EINVAL for a damaged fragment, ENOMEM, or the reading's error.
 */
static int
read_moof(
	struct media_file *file,
	struct mp4_state *state,
	uint64_t moof_offset,
	uint64_t size)
{
	unsigned char *moof;
	struct mf_box box;
	struct mf_box traf;
	uint64_t implicit;
	size_t offset;
	int compared;
	int error;

	/* Refuses a fragment too large to be real. */
	if (size > MP4_MOOF_MAX)
		return EINVAL;

	/* The fragment's bytes. */
	moof = malloc((size_t)size);
	if (moof == NULL)
		return ENOMEM;

	/* Read from the file. */
	error = mf_read_at(file, moof_offset, moof, (size_t)size);
	if (error != 0) {
		free(moof);
		return error;
	}

	/* The fragment itself, inside the box read (mf_box_next takes its header off). */
	offset = 0;
	error = mf_box_next(moof, (size_t)size, &offset, &box);
	if (error != 0) {
		free(moof);
		return EINVAL;
	}

	/* The first track fragment's data starts at the fragment, unless its header says where. */
	implicit = moof_offset;
	offset = 0;
	for (;;) {
		/* The next child of the fragment; its end ends the reading. */
		error = mf_box_next(box.payload, box.size, &offset, &traf);
		if (error == ENODATA)
			break;

		/* Refuses a damaged fragment. */
		if (error != 0) {
			free(moof);
			return EINVAL;
		}

		/* Only the track fragments. */
		compared = memcmp(traf.type, "traf", 4);
		if (compared != 0)
			continue;

		/* The track fragment's samples. */
		error = read_traf(file, state, &traf, moof_offset, &implicit);
		if (error != 0) {
			free(moof);
			return error;
		}
	}

	/* Succeeded: the fragment's samples are in their tracks. */
	free(moof);
	return 0;
}

/*
 * Reads one track fragment: its header (tfhd), its decoding time (tfdt)
 * and each of its runs (trun), whose samples are added to the track.
 * *implicit is where its data starts when the header does not say, and
 * becomes where its data ends (for the next track fragment).  A fragment of
 * a track that was left out is skipped.  Returns 0, EINVAL or ENOMEM.
 */
static int
read_traf(
	struct media_file *file,
	struct mp4_state *state,
	const struct mf_box *traf,
	uint64_t moof_offset,
	uint64_t *implicit)
{
	struct mp4_fragment fragment;
	struct mf_box tfhd;
	struct mf_box tfdt;
	struct mf_box trun;
	size_t offset;
	int compared;
	int error;

	/* The header, which names the track; a fragment without one is damaged. */
	error = mf_box_find(traf->payload, traf->size, "tfhd", &tfhd);
	if (error != 0)
		return EINVAL;

	/* The track, its defaults and where the data starts. */
	error = read_tfhd(file, state, &tfhd, moof_offset, *implicit, &fragment);
	if (error == ENOENT)
		return 0;
	if (error != 0)
		return error;

	/* The decoding time of its first sample: its tfdt's, else after the track's last sample. */
	error = mf_box_find(traf->payload, traf->size, "tfdt", &tfdt);
	if (error == 0)
		read_tfdt(&tfdt, &fragment);

	/* Each run of the fragment. */
	offset = 0;
	for (;;) {
		/* The next child; the end ends the fragment. */
		error = mf_box_next(traf->payload, traf->size, &offset, &trun);
		if (error == ENODATA)
			break;

		/* Refuses a damaged track fragment. */
		if (error != 0)
			return EINVAL;

		/* Only the runs. */
		compared = memcmp(trun.type, "trun", 4);
		if (compared != 0)
			continue;

		/* The run's samples. */
		error = read_trun(&trun, &fragment);
		if (error != 0)
			return error;
	}

	/* The next track fragment's data starts after this one's, and the track goes on from its time. */
	*implicit = fragment.cursor;
	fragment.track->end = fragment.time;

	/* Succeeded: the samples are in the track. */
	return 0;
}

/*
 * Reads a track fragment header: the track it is for, where its data
 * starts (its base data offset; else the fragment's start when it says so,
 * else implicit) and the defaults of its samples (else the track's trex).
 * Returns 0, ENOENT for a track that was left out, or EINVAL.
 */
static int
read_tfhd(
	struct media_file *file,
	struct mp4_state *state,
	const struct mf_box *tfhd,
	uint64_t moof_offset,
	uint64_t implicit,
	struct mp4_fragment *fragment)
{
	struct mf_tfhd header;
	struct mp4_track *named;
	int error;

	/* The flags, the track's ID and the fields the flags announce. */
	memset(fragment, 0, sizeof(*fragment));
	error = mf_mp4_tfhd(tfhd, &header);
	if (error != 0) {
		/* A header too short for its fields still names its track, when it has the room for the ID. */
		named = NULL;
		if (tfhd->size >= 8U)
			named = track_by_id(file, state, mf_be32(tfhd->payload + 4));

		/* A header that names a track left out is skipped, whatever else is wrong with it. */
		if (tfhd->size >= 8U && named == NULL)
			return ENOENT;

		/* Refuses a damaged header of a track that was read. */
		return error;
	}

	/* The track; a fragment of a track that was left out is skipped. */
	fragment->track = track_by_id(file, state, header.track_id);
	if (fragment->track == NULL)
		return ENOENT;

	/* The track's defaults and time, which the header's fields replace. */
	fragment->duration = fragment->track->default_duration;
	fragment->size = fragment->track->default_size;
	fragment->flags = fragment->track->default_flags;
	fragment->time = fragment->track->end;
	fragment->base = implicit;
	if ((header.flags & MF_TFHD_BASE_IS_MOOF) != 0U)
		fragment->base = moof_offset;

	/* The base data offset. */
	if ((header.flags & MF_TFHD_BASE_OFFSET) != 0U)
		fragment->base = header.base_offset;

	/* The default duration. */
	if ((header.flags & MF_TFHD_DURATION) != 0U)
		fragment->duration = header.duration;

	/* The default size. */
	if ((header.flags & MF_TFHD_SIZE) != 0U)
		fragment->size = header.size;

	/* The default flags. */
	if ((header.flags & MF_TFHD_FLAGS) != 0U)
		fragment->flags = header.sample_flags;

	/* Succeeded: the first run starts at the base. */
	fragment->cursor = fragment->base;
	return 0;
}

/*
 * Reads a track fragment's decoding time (tfdt): the decoding time of its
 * first sample.  A box of another version or too short for its own is
 * ignored.
 */
static void
read_tfdt(
	const struct mf_box *tfdt,
	struct mp4_fragment *fragment)
{
	uint64_t time;
	int error;

	/* The time, kept within what a signed time holds. */
	error = mf_mp4_tfdt(tfdt, &time);
	if (error != 0)
		return;

	/* The fragment starts at the box's time. */
	fragment->time = (int64_t)time;
}

/*
 * Reads one track run and adds its samples to the fragment's track: each
 * sample's duration, size, flags and composition offset (from the run, else
 * the fragment's defaults), its bytes one after another from the run's data
 * offset (from the fragment's base; else after the run before), and its
 * decoding time the running sum of the durations.  Returns 0, EINVAL or
 * ENOMEM.
 */
static int
read_trun(
	const struct mf_box *trun,
	struct mp4_fragment *fragment)
{
	struct mf_trun run;
	struct mf_trun_sample run_sample;
	struct mp4_sample sample;
	uint32_t i;
	int error;

	/* The run's own fields, and where its samples' records are (inside the box). */
	error = mf_mp4_trun(trun, &run);
	if (error != 0)
		return error;

	/* Refuses a run that would make the track too long. */
	if (fragment->track->count + run.count > MP4_SAMPLES_MAX)
		return EINVAL;

	/* The data offset, signed, from the fragment's base; without one the run goes on after the last. */
	if ((run.flags & MF_TRUN_DATA_OFFSET) != 0U)
		fragment->cursor = fragment->base + (uint64_t)(int64_t)run.data_offset;

	/* Each sample. */
	for (i = 0; i < run.count; i++) {
		/* The sample's fields, from the run or the fragment's defaults. */
		mf_mp4_trun_sample(&run, i, fragment->duration, fragment->size, fragment->flags, &run_sample);
		memset(&sample, 0, sizeof(sample));
		sample.size = run_sample.size;
		sample.cts = run_sample.composition;

		/* Refuses a time too late to be real (a damaged tfdt or durations). */
		if (fragment->time / (int64_t)fragment->track->timescale > MP4_SECONDS_MAX)
			return EINVAL;

		/* Where its bytes are, when it decodes, and whether a decoder can start at it. */
		sample.offset = fragment->cursor;
		sample.dts = fragment->time;
		sample.key = 1U;
		if ((run_sample.flags & MF_SAMPLE_NON_SYNC) != 0U)
			sample.key = 0;

		/* Added to the track's list. */
		error = append_sample(fragment->track, &sample);
		if (error != 0)
			return error;

		/* The next sample follows its bytes and its duration. */
		fragment->cursor += sample.size;
		fragment->time += run_sample.duration;
	}

	/* Succeeded: the run's samples are in the track. */
	return 0;
}

/*
 * Adds a sample at the end of a track's list, making room by doubling it.
 * Returns 0 or ENOMEM.
 */
static int
append_sample(
	struct mp4_track *track,
	const struct mp4_sample *sample)
{
	struct mp4_sample *samples;
	uint64_t capacity;

	/* Room for one more: twice the list (MP4_SAMPLES_FIRST at least). */
	if (track->count == track->capacity) {
		capacity = track->capacity * 2U;
		if (capacity < MP4_SAMPLES_FIRST)
			capacity = MP4_SAMPLES_FIRST;

		/* The larger list. */
		samples = realloc(track->samples, (size_t)capacity * sizeof(*samples));
		if (samples == NULL)
			return ENOMEM;

		/* The track keeps it. */
		track->samples = samples;
		track->capacity = capacity;
	}

	/* The sample. */
	track->samples[track->count] = *sample;
	track->count++;

	/* Succeeded: the list holds the sample. */
	return 0;
}

/*
 * Leaves out of a track the samples its index places outside the file
 * (or that are larger than any packet read), keeping the others in their
 * order, and counts them in the track's information.
 */
static void
drop_outside(
	const struct media_file *file,
	struct mp4_track *track,
	struct media_track *info)
{
	const struct mp4_sample *sample;
	uint64_t kept;
	uint64_t i;

	/* Each sample, moved down over the ones left out. */
	kept = 0;
	for (i = 0; i < track->count; i++) {
		/* A sample past the end of the file, running past it, or too large is left out. */
		sample = &track->samples[i];
		if (sample->offset > file->size ||
		    sample->size > file->size - sample->offset ||
		    sample->size > MF_PACKET_MAX) {
			info->dropped_count++;
			continue;
		}

		/* Kept, in its order. */
		track->samples[kept] = *sample;
		kept++;
	}

	/* The samples kept. */
	track->count = kept;
}

/*
 * Finishes each track once its samples are all known: leaves out the ones
 * outside the file, counts the packets, and gives a track (and the movie)
 * the length its samples make when its header has none or a shorter one
 * (a fragmented movie's header says 0, or the length before its fragments).
 */
static void
finish_tracks(
	struct media_file *file,
	struct mp4_state *state)
{
	struct mp4_track *track;
	struct media_track *info;
	int64_t length_us;
	unsigned from_tracks;
	unsigned i;

	/* The movie's length comes from its tracks when its header has none, or fragments add to it. */
	from_tracks = 0;
	if (file->duration_us == 0 || state->fragmented)
		from_tracks = 1U;

	/* Each track. */
	for (i = 0; i < file->track_count; i++) {
		/* The samples outside the file left out, and the count of the rest. */
		track = &state->tracks[i];
		info = &file->tracks[i];
		drop_outside(file, track, info);
		info->packet_count = track->count;

		/* The length the samples make: to the decoding time after the last one. */
		length_us = 0;
		if (track->count != 0 && track->end > track->shift)
			length_us = mf_scale_us(track->end - track->shift, track->timescale);

		/* The track's length, when its header has none or a shorter one. */
		if (length_us > info->duration_us)
			info->duration_us = length_us;

		/* The movie is as long as its longest track. */
		if (from_tracks && info->duration_us > file->duration_us)
			file->duration_us = info->duration_us;
	}
}
