/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Matroska and WebM reader of files (the elements' reading is in
 * matroska.c).  The EBML header names the document type; the
 * segment's Info, Tracks, Cues and SeekHead (the elements before the first
 * cluster, and the cues wherever the seek head says) are read whole; the
 * clusters are then read in order, their SimpleBlocks and BlockGroups giving
 * the packets.  A laced block (Xiph, fixed or EBML lacing) gives one packet a
 * frame.  Matroska stores presentation times only, so a packet's decoding
 * time is its presentation time.  A track's codec delay is taken from its
 * times (they may then be negative), and each frame of a laced block starts
 * after the ones before it.  Seeking uses the cues, or reads the clusters'
 * times when there are none.  A time past what 64 bits of microseconds hold
 * ends the reading.
 */

#include "matroska.h"
#include "mediafile-private.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* An element's header as read: its ID, its data's size and where its data starts. */
struct mkv_element {
	uint32_t id;
	uint64_t size;
	uint64_t data;
};

/* A cue point: a time (in the segment's ticks) and the cluster at it (an offset in the file). */
struct mkv_cue {
	int64_t time;
	uint64_t cluster;
};

/*
 * The reader's state: where the segment's data is, the length of a tick,
 * each track, the cues, where the first cluster is, where reading is, the
 * current cluster's time, the block being read with its next frame, the
 * time of its first one and how far the next one is after it, and which
 * tracks wait for a keyframe after a seek.  A track's private data is the
 * file's track table's, which holds the same copy.
 */
struct mkv_state {
	uint64_t segment_start;
	uint64_t segment_end;
	uint64_t timecode_scale;
	struct mf_mkv_track tracks[MF_TRACK_MAX];
	struct mkv_cue *cues;
	size_t cue_count;
	uint64_t cues_position;
	uint64_t first_cluster;
	uint64_t position;
	int64_t cluster_time;
	struct mf_mkv_block block;
	size_t lace_offset;
	unsigned lace_next;
	unsigned lace_track;
	int64_t lace_time_us;
	uint64_t lace_elapsed_ns;
	int lace_key;
	unsigned waiting[MF_TRACK_MAX];
};

static int mkv_open(struct media_file *file);
static int mkv_read(struct media_file *file, struct media_packet *packet);
static int mkv_seek(struct media_file *file, int64_t time_us);
static void mkv_close(struct media_file *file);
static int64_t seek_preroll_us(const struct media_file *file, const struct mkv_state *state);
static int element_at(struct media_file *file, uint64_t position, struct mkv_element *element);
static int read_whole(struct media_file *file, const struct mkv_element *element, unsigned char **data);
static int check_header(struct media_file *file, uint64_t *next);
static int read_top(struct media_file *file, struct mkv_state *state);
static int read_tracks(struct media_file *file, struct mkv_state *state, const unsigned char *data, size_t size);
static int read_track_entry(struct media_file *file, struct mkv_state *state, const unsigned char *data, size_t size);
static void read_seek_head(struct mkv_state *state, const unsigned char *data, size_t size);
static int read_cues(struct media_file *file, struct mkv_state *state, const unsigned char *data, size_t size);
static int cue_point(struct mkv_state *state, uint64_t lead, const unsigned char *data, size_t size);
static int take_block(struct media_file *file, struct mkv_state *state, const struct mkv_element *element);
static int open_block(struct media_file *file, struct mkv_state *state, size_t start, size_t size, int key);
static int next_lace(struct media_file *file, struct mkv_state *state, struct media_packet *packet);
static int block_time(const struct mkv_state *state, int relative, unsigned track, int64_t *time_us);
static int uint_at(struct media_file *file, uint64_t position, uint64_t size, int64_t *value);
static int cluster_time_at(struct media_file *file, uint64_t position, uint64_t end, int64_t *time);

/* The reader as mediafile.c calls it. */
const struct mf_format mf_mkv_format = {
	"matroska",
	mkv_open,
	mkv_read,
	mkv_seek,
	mkv_close,
};

/*
 * Reads the EBML header, finds the segment and reads its elements up to
 * the first cluster (and the cues).
 */
static int
mkv_open(
	struct media_file *file)
{
	struct mkv_state *state;
	struct mkv_element segment;
	uint64_t position;
	int error;

	/* The state; a tick is a millisecond unless Info says otherwise. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Kept in the file, so that media_file_close frees it on any failure. */
	file->state = state;
	state->timecode_scale = 1000000U;

	/* The EBML header, and the document type. */
	error = check_header(file, &position);
	if (error != 0)
		return error;

	/* The segment after it. */
	error = element_at(file, position, &segment);
	if (error != 0 || segment.id != MKV_SEGMENT)
		return EINVAL;

	/* Its data, to the end of the file when its size is unknown or too large. */
	state->segment_start = segment.data;
	state->segment_end = file->size;
	if (segment.size != MKV_UNKNOWN_SIZE && segment.size <= file->size - segment.data)
		state->segment_end = segment.data + segment.size;

	/* The elements before the first cluster. */
	error = read_top(file, state);
	if (error != 0)
		return error;

	/* Refuses a file without a track or a cluster. */
	if (file->track_count == 0 || state->first_cluster == 0)
		return EINVAL;

	/* Succeeded: reading starts at the first cluster. */
	state->position = state->first_cluster;
	return 0;
}

/*
 * Hands out the next frame: of the laced block being read, else of the
 * next block in the clusters.
 */
static int
mkv_read(
	struct media_file *file,
	struct media_packet *packet)
{
	struct mkv_state *state;
	struct mkv_element element;
	int error;

	/* Elements one after another until a packet. */
	state = file->state;
	for (;;) {
		/* A frame left of a laced block. */
		if (state->lace_next < state->block.count) {
			error = next_lace(file, state, packet);
			if (error == EAGAIN)
				continue;

			/* The frame, or why there is none. */
			return error;
		}

		/* The end of the segment. */
		if (state->position >= state->segment_end)
			return ENODATA;

		/* The next element (a damaged tail ends the reading as the end). */
		error = element_at(file, state->position, &element);
		if (error != 0)
			return ENODATA;

		/* A cluster: its children follow. */
		if (element.id == MKV_CLUSTER) {
			state->position = element.data;
			state->cluster_time = 0;
			continue;
		}

		/* Refuses any other element of unknown size, which cannot be stepped over. */
		if (element.size == MKV_UNKNOWN_SIZE || element.size > state->segment_end - element.data)
			return EINVAL;

		/* Reading goes on after this element, whatever it is. */
		state->position = element.data + element.size;

		/* The cluster's time. */
		if (element.id == MKV_TIMECODE) {
			error = uint_at(file, element.data, element.size, &state->cluster_time);
			if (error != 0)
				return error;

			continue;
		}

		/* A block or a block group: its frames. */
		if (element.id == MKV_SIMPLEBLOCK || element.id == MKV_BLOCKGROUP) {
			error = take_block(file, state, &element);
			if (error != 0)
				return error;
		}
	}
}

/*
 * Moves to the cluster at or before a time: the last cue point not after
 * it, else the last cluster whose time is not after it.  A file of sound
 * only is moved the sound tracks' seek pre-roll earlier.  The video tracks
 * then skip their packets until a keyframe.
 */
static int
mkv_seek(
	struct media_file *file,
	int64_t time_us)
{
	struct mkv_state *state;
	struct mkv_element element;
	uint64_t position;
	uint64_t end;
	uint64_t chosen;
	int64_t ticks;
	int64_t cluster;
	int64_t target;
	int64_t preroll;
	uint64_t scale;
	size_t i;
	unsigned t;
	int error;

	/* A decoder of sound needs its pre-roll before the time wanted. */
	state = file->state;
	preroll = seek_preroll_us(file, state);
	target = 0;
	if (time_us > preroll)
		target = time_us - preroll;

	/* A tick past the largest is taken for the largest. */
	scale = state->timecode_scale;
	if (scale > (uint64_t)INT64_MAX)
		scale = (uint64_t)INT64_MAX;

	/* The time wanted, in ticks. */
	ticks = mf_mkv_multiply(target, 1000U) / (int64_t)scale;
	chosen = state->first_cluster;
	cluster = 0;

	/* The last cue point not after the time. */
	if (state->cue_count != 0) {
		for (i = 0; i < state->cue_count; i++) {
			/* Kept while not after the time. */
			if (state->cues[i].time <= ticks)
				chosen = state->cues[i].cluster;
		}
	} else {
		/* No cues: the clusters' times, one cluster after another. */
		position = state->first_cluster;
		while (position < state->segment_end) {
			/* The next element; a cluster of unknown size ends the walk. */
			error = element_at(file, position, &element);
			if (error != 0 || element.size == MKV_UNKNOWN_SIZE)
				break;

			/* A cluster: its time, and kept while not after the time wanted. */
			if (element.id == MKV_CLUSTER) {
				end = element.data + element.size;
				error = cluster_time_at(file, element.data, end, &cluster);
				if (error == 0 && cluster > ticks)
					break;

				/* Kept while not after the time wanted. */
				if (error == 0)
					chosen = position;
			}

			/* The next top-level element. */
			position = element.data + element.size;
		}
	}

	/* Reading starts at the chosen cluster, with no laced block left. */
	state->position = chosen;
	state->block.count = 0;
	state->lace_next = 0;

	/* The video tracks wait for a keyframe. */
	for (t = 0; t < file->track_count; t++) {
		state->waiting[t] = 0;
		if (file->tracks[t].kind == MEDIA_TRACK_VIDEO)
			state->waiting[t] = 1U;
	}

	/* Succeeded: the next packet is from the cluster. */
	return 0;
}

/*
 * Lets the reader's state go.
 */
static void
mkv_close(
	struct media_file *file)
{
	struct mkv_state *state;

	/* The cues and the state. */
	state = file->state;
	free(state->cues);
	free(state);
	file->state = NULL;
}

/*
 * Tells how much earlier than the time wanted a seek starts: the largest
 * seek pre-roll of the sound tracks, or 0 when there is a picture, whose
 * keyframe the reading starts at.
 */
static int64_t
seek_preroll_us(
	const struct media_file *file,
	const struct mkv_state *state)
{
	int64_t preroll;
	unsigned t;

	/* The largest of the tracks, unless one is a picture. */
	preroll = 0;
	for (t = 0; t < file->track_count; t++) {
		/* A picture: the seek is as it was. */
		if (file->tracks[t].kind == MEDIA_TRACK_VIDEO)
			return 0;

		/* A sound track's pre-roll. */
		if (file->tracks[t].kind == MEDIA_TRACK_AUDIO && state->tracks[t].preroll_us > preroll)
			preroll = state->tracks[t].preroll_us;
	}

	/* The pre-roll. */
	return preroll;
}

/*
 * Reads an element's header at a position of the file: its ID (one to
 * four bytes, marker kept) and its size (one to eight bytes, all ones for
 * unknown).  Returns 0, or EINVAL for a header that is damaged or past the
 * end.
 */
static int
element_at(
	struct media_file *file,
	uint64_t position,
	struct mkv_element *element)
{
	unsigned char header[12];
	size_t length;
	size_t offset;
	uint64_t id;
	uint64_t size;
	int error;

	/* Up to twelve bytes, fewer near the end of the file. */
	if (position >= file->size)
		return EINVAL;

	/* Up to twelve bytes, fewer near the end of the file. */
	length = sizeof(header);
	if (file->size - position < length)
		length = (size_t)(file->size - position);

	/* The bytes. */
	error = mf_read_at(file, position, header, length);
	if (error != 0)
		return error;

	/* The ID, with its marker, at most four bytes. */
	offset = 0;
	error = mf_mkv_vint(header, length, &offset, &id, 1);
	if (error != 0 || offset > 4U)
		return EINVAL;

	/* The size. */
	error = mf_mkv_vint(header, length, &offset, &size, 0);
	if (error != 0)
		return EINVAL;

	/* Succeeded: the header. */
	element->id = (uint32_t)id;
	element->size = size;
	element->data = position + offset;
	return 0;
}

/*
 * Reads a top-level element's data whole into memory.  Returns 0 with
 * *data to free, or EINVAL for an element too large or of unknown size.
 */
static int
read_whole(
	struct media_file *file,
	const struct mkv_element *element,
	unsigned char **data)
{
	unsigned char *buffer;
	int error;

	/* Refuses an element no real file has so large. */
	*data = NULL;
	if (element->size == MKV_UNKNOWN_SIZE || element->size > MKV_ELEMENT_MAX)
		return EINVAL;

	/* The buffer (one byte at least). */
	buffer = malloc((size_t)element->size + 1U);
	if (buffer == NULL)
		return ENOMEM;

	/* Its bytes. */
	error = mf_read_at(file, element->data, buffer, (size_t)element->size);
	if (error != 0) {
		free(buffer);
		return error;
	}

	/* Succeeded: the data. */
	*data = buffer;
	return 0;
}

/*
 * Checks the EBML header at the start of the file: its document type must
 * be matroska or webm.  Returns 0 with where the next element starts.
 */
static int
check_header(
	struct media_file *file,
	uint64_t *next)
{
	struct mkv_element header;
	unsigned char *data;
	unsigned doctype;
	int error;

	/* The EBML header element, read whole. */
	error = element_at(file, 0, &header);
	if (error != 0 || header.id != MKV_EBML || header.size > 4096U)
		return EINVAL;

	/* Its data. */
	error = read_whole(file, &header, &data);
	if (error != 0)
		return error;

	/* Its document type. */
	doctype = mf_mkv_doctype(data, (size_t)header.size);

	/* The data is no longer needed. */
	free(data);

	/* Refuses another document type. */
	if (doctype == MKV_DOCTYPE_NONE)
		return EINVAL;

	/* Succeeded: the segment follows. */
	*next = header.data + header.size;
	return 0;
}

/*
 * Reads the segment's top-level elements until the first cluster: Info,
 * Tracks, SeekHead and Cues.  The cues are read where the seek head says
 * when they come after the clusters.
 */
static int
read_top(
	struct media_file *file,
	struct mkv_state *state)
{
	struct mkv_element element;
	unsigned char *data;
	uint64_t position;
	int error;

	/* Each element up to the first cluster. */
	position = state->segment_start;
	while (position < state->segment_end) {
		/* The next element. */
		error = element_at(file, position, &element);
		if (error != 0)
			return error;

		/* The first cluster ends the header. */
		if (element.id == MKV_CLUSTER) {
			state->first_cluster = position;
			break;
		}

		/* Refuses an element of unknown size before the clusters. */
		if (element.size == MKV_UNKNOWN_SIZE || element.size > state->segment_end - element.data)
			return EINVAL;

		/* The elements read whole. */
		position = element.data + element.size;
		if (element.id != MKV_INFO && element.id != MKV_TRACKS &&
		    element.id != MKV_SEEKHEAD && element.id != MKV_CUES)
			continue;

		/* Its data. */
		error = read_whole(file, &element, &data);
		if (error != 0)
			return error;

		/* Each kind to its reader. */
		if (element.id == MKV_INFO)
			error = mf_mkv_info(data, (size_t)element.size, &state->timecode_scale, &file->duration_us);
		else if (element.id == MKV_TRACKS)
			error = read_tracks(file, state, data, (size_t)element.size);
		else if (element.id == MKV_SEEKHEAD)
			read_seek_head(state, data, (size_t)element.size);
		else
			error = read_cues(file, state, data, (size_t)element.size);

		/* The data is no longer needed; a reader's failure ends the open. */
		free(data);
		if (error != 0)
			return error;
	}

	/* The cues after the clusters, where the seek head said. */
	if (state->cue_count == 0 && state->cues_position != 0) {
		error = element_at(file, state->cues_position, &element);
		if (error != 0 || element.id != MKV_CUES)
			return 0;

		/* Read whole; damaged cues leave the file without them. */
		error = read_whole(file, &element, &data);
		if (error != 0)
			return 0;

		/* Damaged cues leave the file without them. */
		(void)read_cues(file, state, data, (size_t)element.size);
		free(data);
	}

	/* Succeeded: the header is read. */
	return 0;
}

/*
 * Reads the Tracks element: each TrackEntry.
 */
static int
read_tracks(
	struct media_file *file,
	struct mkv_state *state,
	const unsigned char *data,
	size_t size)
{
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint32_t id;
	int error;

	/* Each entry, while there is room for more tracks. */
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (error == ENODATA)
			break;

		/* Refuses a damaged Tracks element. */
		if (error != 0)
			return error;

		/* A track entry. */
		if (id != MKV_TRACKENTRY || file->track_count == MF_TRACK_MAX)
			continue;

		/* The entry. */
		error = read_track_entry(file, state, value, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the tracks are read. */
	return 0;
}

/*
 * Reads one TrackEntry into the next slot of the state and the file's
 * track table.
 */
static int
read_track_entry(
	struct media_file *file,
	struct mkv_state *state,
	const unsigned char *data,
	size_t size)
{
	struct mf_mkv_track *track;
	int error;

	/* The entry, kept in the slot of the next track. */
	track = &state->tracks[file->track_count];
	error = mf_mkv_track_entry(data, size, track);
	if (error != 0)
		return error;

	/* A track without a number cannot be told apart in the blocks: left out. */
	if (track->number == 0)
		return 0;

	/* The file's table keeps the track and its private data. */
	file->tracks[file->track_count] = track->info;
	file->track_count++;

	/* Succeeded: the track is read. */
	return 0;
}

/*
 * Reads the SeekHead: where the cues are, when they are listed.
 */
static void
read_seek_head(
	struct mkv_state *state,
	const unsigned char *data,
	size_t size)
{
	const unsigned char *value;
	const unsigned char *inner;
	size_t offset;
	size_t inner_offset;
	size_t length;
	size_t inner_length;
	uint32_t id;
	uint32_t inner_id;
	uint64_t target;
	uint64_t position;
	int step;

	/* Each Seek: an element's ID and its position in the segment. */
	offset = 0;
	for (;;) {
		/* The next child; the end or a damaged one ends the walk. */
		step = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (step != 0)
			break;

		/* Only Seek entries. */
		if (id != MKV_SEEK)
			continue;

		/* Its ID (as written) and position. */
		target = 0;
		position = 0;
		inner_offset = 0;
		for (;;) {
			/* The next child; the end or a damaged one ends the walk. */
			step = mf_mkv_child(value, length, &inner_offset, &inner_id, &inner, &inner_length);
			if (step != 0)
				break;

			/* The element sought. */
			if (inner_id == MKV_SEEKID)
				target = mf_mkv_uint(inner, inner_length);

			/* Where it is, from the start of the segment's data. */
			if (inner_id == MKV_SEEKPOSITION)
				position = mf_mkv_uint(inner, inner_length);
		}

		/* The cues' place in the file. */
		if (target == MKV_CUES && position < state->segment_end - state->segment_start)
			state->cues_position = state->segment_start + position;
	}
}

/*
 * Reads the Cues: the cue points of the first video track (of every track
 * when there is no video), each a time and a cluster.
 */
static int
read_cues(
	struct media_file *file,
	struct mkv_state *state,
	const unsigned char *data,
	size_t size)
{
	const unsigned char *value;
	size_t offset;
	size_t length;
	uint64_t lead;
	uint32_t id;
	unsigned t;
	int error;

	/* The track whose cues are kept: the first video track (0 for any). */
	lead = 0;
	for (t = 0; t < file->track_count; t++) {
		/* The first video track. */
		if (file->tracks[t].kind == MEDIA_TRACK_VIDEO) {
			lead = state->tracks[t].number;
			break;
		}
	}

	/* Each cue point. */
	offset = 0;
	for (;;) {
		/* The next child. */
		error = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (error == ENODATA)
			break;

		/* Refuses damaged cues. */
		if (error != 0)
			return error;

		/* A cue point. */
		if (id != MKV_CUEPOINT)
			continue;

		/* The point. */
		error = cue_point(state, lead, value, length);
		if (error != 0)
			return error;
	}

	/* Succeeded: the cues are read. */
	return 0;
}

/*
 * Reads one CuePoint and keeps its time and cluster when it is the lead
 * track's (or any track's when lead is 0).
 */
static int
cue_point(
	struct mkv_state *state,
	uint64_t lead,
	const unsigned char *data,
	size_t size)
{
	struct mkv_cue *grown;
	const unsigned char *value;
	const unsigned char *inner;
	size_t offset;
	size_t inner_offset;
	size_t length;
	size_t inner_length;
	uint32_t id;
	uint32_t inner_id;
	uint64_t time;
	uint64_t track;
	uint64_t cluster;
	int found;
	int step;

	/* Its time and the first position of the lead track. */
	time = 0;
	cluster = 0;
	found = 0;
	offset = 0;
	for (;;) {
		/* The next child; the end or a damaged one ends the walk. */
		step = mf_mkv_child(data, size, &offset, &id, &value, &length);
		if (step != 0)
			break;

		/* The time. */
		if (id == MKV_CUETIME)
			time = mf_mkv_uint(value, length);

		/* A track's position; only the first matching one. */
		if (id != MKV_CUETRACKPOSITIONS || found)
			continue;

		/* The track and its cluster. */
		track = 0;
		inner_offset = 0;
		for (;;) {
			/* The next child; the end or a damaged one ends the walk. */
			step = mf_mkv_child(value, length, &inner_offset, &inner_id, &inner, &inner_length);
			if (step != 0)
				break;

			/* The track. */
			if (inner_id == MKV_CUETRACK)
				track = mf_mkv_uint(inner, inner_length);

			/* Its cluster, from the start of the segment's data. */
			if (inner_id == MKV_CUECLUSTERPOSITION)
				cluster = mf_mkv_uint(inner, inner_length);
		}

		/* Kept when it is the lead track's. */
		if (lead == 0 || track == lead)
			found = 1;
	}

	/* Not the lead track's, a cluster outside the segment, or too many cues: skipped. */
	if (!found || cluster >= state->segment_end - state->segment_start ||
	    state->cue_count >= MKV_CUES_MAX || time > (uint64_t)INT64_MAX)
		return 0;

	/* One more cue. */
	grown = realloc(state->cues, (state->cue_count + 1U) * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* Its time and cluster. */
	state->cues = grown;
	state->cues[state->cue_count].time = (int64_t)time;
	state->cues[state->cue_count].cluster = state->segment_start + cluster;
	state->cue_count++;

	/* Succeeded: the cue is kept. */
	return 0;
}

/*
 * Reads a SimpleBlock or a BlockGroup into the packet buffer and opens
 * its block: its frames are then handed out by next_lace.
 */
static int
take_block(
	struct media_file *file,
	struct mkv_state *state,
	const struct mkv_element *element)
{
	struct mf_mkv_group group;
	int error;

	/* The element's bytes in the packet buffer. */
	error = mf_packet_room(file, (size_t)element->size);
	if (error != 0)
		return error;

	/* Its bytes. */
	error = mf_read_at(file, element->data, file->buffer, (size_t)element->size);
	if (error != 0)
		return error;

	/* A SimpleBlock is the block; its keyframe flag is in its header. */
	if (element->id == MKV_SIMPLEBLOCK) {
		error = open_block(file, state, 0, (size_t)element->size, -1);
		return error;
	}

	/* A BlockGroup: its Block, a keyframe unless it references another. */
	mf_mkv_group(file->buffer, (size_t)element->size, &group);

	/* A group without a block gives nothing. */
	if (group.size == 0)
		return 0;

	/* The block. */
	error = open_block(file, state, group.start, group.size, group.key);
	return error;
}

/*
 * Opens a block in the packet buffer (at start, size bytes): its track, its
 * time, its keyframe flag (from the header when key is -1) and its frames.
 * A block of an unknown track is skipped; one whose time is past the end of
 * 64 bits gives ENODATA.
 */
static int
open_block(
	struct media_file *file,
	struct mkv_state *state,
	size_t start,
	size_t size,
	int key)
{
	struct mf_mkv_block *block;
	unsigned t;
	int64_t time_us;
	int error;

	/* The block's head and frames; a damaged one is skipped. */
	block = &state->block;
	error = mf_mkv_block(file->buffer + start, size, block);
	if (error != 0)
		return 0;

	/* The track it names; another track's block is skipped. */
	for (t = 0; t < file->track_count; t++) {
		/* The track with that number. */
		if (state->tracks[t].number == block->number)
			break;
	}

	/* A block of another track is skipped. */
	if (t == file->track_count) {
		block->count = 0;
		return 0;
	}

	/* A SimpleBlock's keyframe flag. */
	if (key < 0) {
		key = 0;
		if ((block->flags & MKV_FLAG_KEYFRAME) != 0U)
			key = 1;
	}

	/* The first frame's time; one past the end of 64 bits ends the reading. */
	error = block_time(state, block->relative, t, &time_us);
	if (error != 0) {
		block->count = 0;
		return error;
	}

	/* Succeeded: next_lace hands out the frames. */
	state->lace_offset = start + block->offset;
	state->lace_next = 0;
	state->lace_track = t;
	state->lace_time_us = time_us;
	state->lace_elapsed_ns = 0;
	state->lace_key = key;
	return 0;
}

/*
 * Hands out the next frame of the open block.  Returns EAGAIN for a frame
 * skipped (a video track waiting for a keyframe after a seek).
 */
static int
next_lace(
	struct media_file *file,
	struct mkv_state *state,
	struct media_packet *packet)
{
	size_t size;
	int64_t time_us;
	uint64_t step_ns;

	/* The frame's size, and the next one starts after it. */
	size = state->block.sizes[state->lace_next];
	state->lace_next++;
	packet->data = file->buffer + state->lace_offset;
	state->lace_offset += size;

	/* The frame's time, and how much later the next one of the block is (a skipped frame counts too). */
	time_us = mf_mkv_add(state->lace_time_us, (int64_t)(state->lace_elapsed_ns / 1000U));
	step_ns = mf_mkv_frame_ns(&state->tracks[state->lace_track], packet->data, size);
	state->lace_elapsed_ns += step_ns;

	/* A video track waiting for a keyframe skips the others. */
	if (state->waiting[state->lace_track] && !state->lace_key)
		return EAGAIN;

	/* A keyframe ends the waiting. */
	state->waiting[state->lace_track] = 0;

	/* The packet. */
	packet->track = state->lace_track;
	packet->pts_us = time_us;
	packet->dts_us = time_us;
	packet->keyframe = state->lace_key;
	packet->size = size;

	/* Succeeded: one packet. */
	return 0;
}

/*
 * Tells a block's time in microseconds, less the track's codec delay.
 * Returns 0, or ENODATA for a time past what 64 bits hold.
 */
static int
block_time(
	const struct mkv_state *state,
	int relative,
	unsigned track,
	int64_t *time_us)
{
	int64_t microseconds;
	int error;

	/* The container's time of the block. */
	error = mf_mkv_block_time(state->timecode_scale, state->cluster_time, relative, &microseconds);
	if (error != 0)
		return error;

	/* Succeeded: the codec's delay taken off, which may leave a time before the start. */
	*time_us = mf_mkv_add(microseconds, -state->tracks[track].delay_us);
	return 0;
}

/*
 * Reads an unsigned integer element's value (up to eight bytes) from the
 * file.
 */
static int
uint_at(
	struct media_file *file,
	uint64_t position,
	uint64_t size,
	int64_t *value)
{
	unsigned char bytes[8];
	uint64_t number;
	int error;

	/* Refuses a value longer than eight bytes. */
	if (size > sizeof(bytes))
		return EINVAL;

	/* Its bytes. */
	error = mf_read_at(file, position, bytes, (size_t)size);
	if (error != 0)
		return error;

	/* A value past what the signed time holds is held at its end. */
	number = mf_mkv_uint(bytes, (size_t)size);
	if (number > (uint64_t)INT64_MAX)
		number = (uint64_t)INT64_MAX;

	/* Succeeded: the value. */
	*value = (int64_t)number;
	return 0;
}

/*
 * Reads a cluster's time: the first Timecode among its children, from a
 * position up to end.
 */
static int
cluster_time_at(
	struct media_file *file,
	uint64_t position,
	uint64_t end,
	int64_t *time)
{
	struct mkv_element element;
	int error;

	/* Each child until the time. */
	while (position < end) {
		/* The next child. */
		error = element_at(file, position, &element);
		if (error != 0 || element.size == MKV_UNKNOWN_SIZE || element.size > end - element.data)
			return EINVAL;

		/* The time. */
		if (element.id == MKV_TIMECODE) {
			error = uint_at(file, element.data, element.size, time);
			return error;
		}

		/* The next child. */
		position = element.data + element.size;
	}

	/* A cluster without a time. */
	return EINVAL;
}
