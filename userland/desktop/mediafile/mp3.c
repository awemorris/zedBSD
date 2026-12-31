/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The MP3 reader: a stream of MPEG audio Layer III frames (ISO/IEC 11172-3
 * 2.4.1, ISO/IEC 13818-3 2.4.2), handed out one frame to a packet, each
 * timed by the frames before it.  ID3v2 tags at the start are passed over by
 * mediafile.c (file->begin); an ID3v1 and an APEv2 tag at the end are not
 * frames.  A first frame that holds a Xing, Info or VBRI record is not sound:
 * its counts give the length, and the LAME record's encoder delay and padding
 * make the first packet's time negative and the track end where the sound
 * did.  A damaged stretch is skipped to the next two frames in a row.  A seek
 * starts some frames before the time asked, for a frame's data may begin in the
 * frames before; a local file is walked frame by frame from the nearest mark,
 * and a source is jumped into where the record or the constant bit rate
 * tells.
 */

#include "mediafile-private.h"
#include "userland/desktop/libmedia/mp3/mp3-header.h"
#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The bytes of the stream read at once, so that walking the frames costs few reads. */
#define MP3_WINDOW		(64U * 1024U)

/* How far a damaged stretch, or the padding after the tags, is searched for the next frames. */
#define MP3_SEARCH		(64U * 1024U)

/* The samples the decoder itself delays the sound by (the filter bank and the transform's overlap). */
#define MP3_DECODER_DELAY	529U

/*
 * The frames read before a seek's target, so that the decoder has the main data kept from the frames before.  A frame's
 * main data may begin up to 255 bytes back at the low rates (511 at the MPEG-1 rates), and the smallest frame holds 9
 * bytes of main data (8 kbit/s at 24000 Hz with a CRC), so 29 frames may be needed; one or two more settle the overlap
 * of the transform and the synthesis filter.
 */
#define MP3_PREROLL		32U

/* The frames between two places whose offsets are remembered. */
#define MP3_MARK_FRAMES		256U

/* The first frames whose bit rates tell a constant stream from a variable one. */
#define MP3_RATE_PROBE		8U

/* The fewest bytes a frame has, so that no honest count of frames exceeds the file's size over it. */
#define MP3_FRAME_MIN		24U

/* The bytes of the table of contents of a Xing record. */
#define MP3_TOC_SIZE		100U

/* The most the file is taken to hold when a length is made of its size, so that no sum overflows. */
#define MP3_SIZE_LIMIT		((uint64_t)1U << 50)

/*
 * The reader's state: where the frames of sound are, the frame the next
 * packet is and its number, what the record said (the count of frames, the
 * delay as the samples to skip, the table of contents), the marks of every
 * MP3_MARK_FRAMES frames, and the window of bytes read.  exact says the
 * number was counted from the start, not computed by a jump.
 */
struct mp3_state {
	uint64_t first;
	uint64_t end;
	uint64_t position;
	uint64_t frame;
	uint64_t frames;
	uint32_t skip;
	uint32_t same;
	uint32_t rate;
	uint32_t bitrate;
	unsigned samples;
	int constant;
	int exact;
	int have_toc;
	uint64_t toc_start;
	uint64_t toc_bytes;
	unsigned char toc[MP3_TOC_SIZE];
	uint64_t *marks;
	size_t mark_count;
	size_t mark_room;
	uint64_t window_offset;
	size_t window_length;
	unsigned char window[MP3_WINDOW];
};

/* What the first frame's record says: whether there is one, the counts, and the encoder's delay and padding. */
struct mp3_record {
	int present;
	int constant;
	uint32_t frames;
	uint32_t bytes;
	int have_toc;
	unsigned char toc[MP3_TOC_SIZE];
	int have_delay;
	unsigned delay;
	unsigned padding;
};

static int mp3_open(struct media_file *file);
static int mp3_read(struct media_file *file, struct media_packet *packet);
static int mp3_seek(struct media_file *file, int64_t time_us);
static void mp3_close(struct media_file *file);
static int mp3_trim_end(struct media_file *file, struct mp3_state *state);
static int mp3_first_frame(struct media_file *file, struct mp3_state *state, struct mp3_header *header);
static int mp3_record_read(struct media_file *file, struct mp3_state *state, const struct mp3_header *header, struct mp3_record *record);
static void mp3_record_xing(const unsigned char *frame, size_t size, size_t at, struct mp3_record *record);
static int mp3_probe_constant(struct media_file *file, struct mp3_state *state, int *constant);
static int mp3_window(struct media_file *file, struct mp3_state *state, uint64_t offset, size_t size, const unsigned char **bytes);
static int mp3_header_at(struct media_file *file, struct mp3_state *state, uint64_t offset, uint32_t same, struct mp3_header *header, int *found);
static int mp3_search(struct media_file *file, struct mp3_state *state, uint64_t from, int ending, uint64_t *found_at, struct mp3_header *header);
static int mp3_next(struct media_file *file, struct mp3_state *state, struct mp3_header *header, int *skipped);
static int mp3_advance(struct mp3_state *state, const struct mp3_header *header);
static int mp3_mark(struct mp3_state *state);
static int mp3_walk(struct media_file *file, struct mp3_state *state, uint64_t target);
static int mp3_jump(struct media_file *file, struct mp3_state *state, uint64_t target, int *jumped);
static int64_t mp3_time(const struct mp3_state *state, uint64_t frame);
static uint32_t mp3_le32(const unsigned char *bytes);

/* The reader as mediafile.c calls it. */
const struct mf_format mf_mp3_format = {
	"mp3",
	mp3_open,
	mp3_read,
	mp3_seek,
	mp3_close,
};

/*
 * Tells whether a file's first bytes are a Layer III frame's header.
 */
int
mf_mp3_detect(
	const unsigned char *head,
	size_t length)
{
	struct mp3_header header;
	int error;

	/* A header needs its four bytes. */
	if (length < MP3_HEADER_SIZE)
		return 0;

	/* The bytes read as a header. */
	error = mp3_header_read(head, &header);
	if (error != 0)
		return 0;

	/* A frame's header. */
	return 1;
}

/*
 * Finds the first frames after the tags, reads the record of the first one and
 * makes the one track.  Returns 0, EINVAL when no two frames follow one
 * another, or a read's error.
 */
static int
mp3_open(
	struct media_file *file)
{
	struct mp3_state *state;
	struct mp3_header header;
	struct mp3_header audio;
	struct mp3_record record;
	struct media_track *track;
	uint64_t total;
	uint64_t bytes;
	int found;
	int error;

	/* The state, kept in the file so that media_file_close frees it on any failure. */
	state = calloc(1, sizeof(*state));
	if (state == NULL)
		return ENOMEM;

	/* Kept from here, so that closing the file frees it. */
	file->state = state;
	track = &file->tracks[0];

	/* The bytes that are not frames at the end. */
	error = mp3_trim_end(file, state);
	if (error != 0)
		return error;

	/* The first frame of the stream. */
	error = mp3_first_frame(file, state, &header);
	if (error != 0)
		return error;

	/* What that frame says about the stream, if it holds a record. */
	error = mp3_record_read(file, state, &header, &record);
	if (error != 0)
		return error;

	/* The first frame of sound: after the record, if there is one. */
	if (record.present)
		state->first = state->position + header.size;
	else
		state->first = state->position;

	/* Reads the header there. */
	error = mp3_header_at(file, state, state->first, state->same, &audio, &found);
	if (error != 0)
		return error;

	/* Without one, the first frame's header stands. */
	if (!found)
		audio = header;

	/* The stream's numbers. */
	state->rate = header.rate;
	state->samples = header.samples;
	state->bitrate = audio.bitrate;
	state->position = state->first;
	state->frame = 0U;
	state->exact = 1;

	/* The record's delay, when it has one, is before the first sample the encoder took. */
	if (record.have_delay)
		state->skip = record.delay + MP3_DECODER_DELAY;

	/* The table of contents, whose places are counted from the record's frame. */
	if (record.have_toc) {
		state->have_toc = 1;
		memcpy(state->toc, record.toc, sizeof(state->toc));
		state->toc_start = state->first - header.size;
		state->toc_bytes = record.bytes;
		if (state->toc_bytes == 0U)
			state->toc_bytes = state->end - state->toc_start;
	}

	/* Whether the bit rate is the same all along: the record says it, or the first frames. */
	state->constant = record.constant;
	if (!state->constant) {
		error = mp3_probe_constant(file, state, &state->constant);
		if (error != 0)
			return error;
	}

	/* The first mark is the first frame of sound. */
	error = mp3_mark(state);
	if (error != 0)
		return error;

	/* The track. */
	track->kind = MEDIA_TRACK_AUDIO;
	track->codec = MEDIA_CODEC_MP3;
	mf_set_codec_name(track, "mp3", 3U);
	track->sample_rate = header.rate;
	track->channels = header.channels;

	/* The record's count of frames, when the file can hold that many and they are more than the silence. */
	total = 0U;
	if (record.frames != 0U && record.frames <= file->size / MP3_FRAME_MIN) {
		total = (uint64_t)record.frames * state->samples;
		if (total > (uint64_t)record.delay + record.padding)
			total -= (uint64_t)record.delay + record.padding;
		else
			total = 0U;
	}

	/* The length: from the count, or else from the bytes of sound at the first frame's bit rate. */
	if (total != 0U) {
		state->frames = record.frames;
		track->duration_us = mf_scale_us((int64_t)total, state->rate);
		track->end_us = track->duration_us;
		track->packet_count = record.frames;
	} else {
		bytes = 0U;
		if (state->end > state->first)
			bytes = state->end - state->first;

		/* So that the sum does not overflow. */
		if (bytes > MP3_SIZE_LIMIT)
			bytes = MP3_SIZE_LIMIT;

		/* The bytes of sound over the bit rate. */
		track->duration_us = mf_scale_us((int64_t)(bytes * 8U), state->bitrate);
	}

	/* The one track. */
	file->track_count = 1;
	file->duration_us = track->duration_us;

	/* Succeeded: the frames are found. */
	return 0;
}

/*
 * Hands out the next frame as a packet.
 */
static int
mp3_read(
	struct media_file *file,
	struct media_packet *packet)
{
	struct mp3_state *state;
	struct mp3_header header;
	const unsigned char *bytes;
	int skipped;
	int error;

	/* The frame at the reading place, or the next one after a damaged stretch. */
	state = file->state;
	error = mp3_next(file, state, &header, &skipped);
	if (error != 0)
		return error;

	/* A stretch that was skipped counts as dropped. */
	if (skipped)
		file->tracks[0].dropped_count++;

	/* Its bytes, copied into the packet buffer. */
	error = mf_packet_room(file, header.size);
	if (error != 0)
		return error;

	/* Reads the frame's bytes. */
	error = mp3_window(file, state, state->position, header.size, &bytes);
	if (error != 0)
		return error;

	/* Copies them out of the window. */
	memcpy(file->buffer, bytes, header.size);

	/* The packet, timed by the frames before it. */
	packet->track = 0;
	packet->pts_us = mp3_time(state, state->frame);
	packet->dts_us = packet->pts_us;
	packet->keyframe = 1;
	packet->data = file->buffer;
	packet->size = header.size;

	/* The reading moves on to the next frame. */
	error = mp3_advance(state, &header);
	if (error != 0)
		return error;

	/* Succeeded: one packet. */
	return 0;
}

/*
 * Moves to some frames before the frame the time is in.  The time's whole
 * seconds and the rest are turned into samples apart, so that no time
 * overflows.
 */
static int
mp3_seek(
	struct media_file *file,
	int64_t time_us)
{
	struct mp3_state *state;
	uint64_t whole;
	uint64_t rest;
	uint64_t sample;
	uint64_t target;
	uint64_t limit;
	int jumped;
	int error;

	/* The frame the time is in, counting the samples before the first one. */
	state = file->state;
	whole = (uint64_t)time_us / 1000000U;
	rest = (uint64_t)time_us % 1000000U;
	sample = whole * state->rate + rest * state->rate / 1000000U + state->skip;
	target = sample / state->samples;

	/* No stream has more frames than its record counts, or than its bytes can hold. */
	limit = file->size / MP3_FRAME_MIN + 1U;
	if (state->frames != 0U && state->frames < limit)
		limit = state->frames;

	/* No target past the last possible frame. */
	if (target > limit)
		target = limit;

	/* The frames before it that fill the decoder's kept data. */
	if (target > MP3_PREROLL)
		target -= MP3_PREROLL;
	else
		target = 0U;

	/* A source is jumped into, so that the whole stream is not read over the network. */
	jumped = 0;
	if (file->file == NULL && target != 0U) {
		error = mp3_jump(file, state, target, &jumped);
		if (error != 0)
			return error;
	}

	/* Otherwise the frames are walked from the nearest mark. */
	if (!jumped) {
		error = mp3_walk(file, state, target);
		if (error != 0)
			return error;
	}

	/* Succeeded: the next packet is from there. */
	return 0;
}

/*
 * Lets the reader's state go.
 */
static void
mp3_close(
	struct media_file *file)
{
	struct mp3_state *state;

	/* The marks, then the state. */
	state = file->state;
	free(state->marks);
	free(state);
	file->state = NULL;
}

/* Sets where the frames end: before an ID3v1 tag, and before an APEv2 tag. */
static int
mp3_trim_end(
	struct media_file *file,
	struct mp3_state *state)
{
	unsigned char tag[32];
	uint64_t length;
	uint32_t flags;
	int compared;
	int error;

	/* The end of the file, to start with. */
	state->end = file->size;

	/* An ID3v1 tag is the last 128 bytes and begins with "TAG". */
	if (state->end - file->begin >= 128U) {
		error = mf_read_at(file, state->end - 128U, tag, 3U);
		if (error != 0)
			return error;

		/* A tag there is left out of the frames. */
		compared = memcmp(tag, "TAG", 3);
		if (compared == 0)
			state->end -= 128U;
	}

	/* An APEv2 tag ends with a footer that names its size; its header is counted when the flags say there is one. */
	if (state->end - file->begin >= 32U) {
		error = mf_read_at(file, state->end - 32U, tag, sizeof(tag));
		if (error != 0)
			return error;

		/* The footer names the tag. */
		compared = memcmp(tag, "APETAGEX", 8);
		if (compared == 0) {
			length = mp3_le32(tag + 12);
			flags = mp3_le32(tag + 20);
			if ((flags & 0x80000000U) != 0U)
				length += 32U;

			/* Only a size that fits the file is believed. */
			if (length >= 32U && length <= state->end - file->begin)
				state->end -= length;
		}
	}

	/* Succeeded: the frames end there. */
	return 0;
}

/*
 * Finds the first frame and leaves the reading place at it: after the tags the
 * padding is searched for two frames in a row; without tags the file must
 * start with one and the next must follow it.  Returns 0, EINVAL, or a read's
 * error.
 */
static int
mp3_first_frame(
	struct media_file *file,
	struct mp3_state *state,
	struct mp3_header *header)
{
	struct mp3_header next;
	uint64_t at;
	int found;
	int error;

	/* After tags: the first two frames in a row within the search's reach. */
	if (file->begin != 0U) {
		error = mp3_search(file, state, file->begin, 1, &at, header);
		if (error == ENODATA)
			return EINVAL;

		/* A read's error. */
		if (error != 0)
			return error;
	} else {
		/* Without them the first bytes are the frame, and the second header must be there too. */
		at = 0U;
		error = mp3_header_at(file, state, at, 0U, header, &found);
		if (error != 0)
			return error;

		/* Not two frames in a row: not MP3. */
		if (!found)
			return EINVAL;

		/* The second frame's header must follow. */
		error = mp3_header_at(file, state, at + header->size, header->word & MP3_HEADER_SAME, &next, &found);
		if (error != 0)
			return error;

		/* Not two frames in a row: not MP3. */
		if (!found)
			return EINVAL;
	}

	/* The stream's frames share these bits. */
	state->position = at;
	state->same = header->word & MP3_HEADER_SAME;

	/* Succeeded: the first frame is known. */
	return 0;
}

/*
 * Reads the record a first frame may hold in place of sound: Xing or Info
 * (with the LAME record after it), or VBRI.
 */
static int
mp3_record_read(
	struct media_file *file,
	struct mp3_state *state,
	const struct mp3_header *header,
	struct mp3_record *record)
{
	const unsigned char *frame;
	size_t at;
	size_t size;
	int compared;
	int error;

	/* Nothing found yet. */
	memset(record, 0, sizeof(*record));

	/* The first frame's bytes (the search made sure they are in the file). */
	size = header->size;
	if (state->position > file->size || size > file->size - state->position)
		return 0;

	/* Reads the first frame's bytes. */
	error = mp3_window(file, state, state->position, size, &frame);
	if (error != 0)
		return error;

	/* Xing and Info stand right after the side information (after the checksum too, where a writer puts it there). */
	at = MP3_HEADER_SIZE + header->side_size;
	mp3_record_xing(frame, size, at, record);
	if (!record->present && header->crc)
		mp3_record_xing(frame, size, at + 2U, record);

	/* A record found needs no further look. */
	if (record->present)
		return 0;

	/* VBRI stands 32 bytes after the header: its byte count at 10 and its frame count at 14. */
	at = MP3_HEADER_SIZE + 32U;
	if (size >= at + 18U) {
		compared = memcmp(frame + at, "VBRI", 4);
		if (compared == 0) {
			record->present = 1;
			record->bytes = mf_be32(frame + at + 10U);
			record->frames = mf_be32(frame + at + 14U);
		}
	}

	/* Succeeded: what the frame holds is known. */
	return 0;
}

/* Reads a Xing or Info record at a place of the first frame, as far as the frame holds it. */
static void
mp3_record_xing(
	const unsigned char *frame,
	size_t size,
	size_t at,
	struct mp3_record *record)
{
	uint32_t flags;
	const unsigned char *lame;
	int xing;
	int info;
	int lame_name;
	int lavf_name;
	int lavc_name;

	/* The name and the four bytes of flags. */
	if (size < at + 8U)
		return;

	/* The two names of the record. */
	xing = memcmp(frame + at, "Xing", 4);
	info = memcmp(frame + at, "Info", 4);
	if (xing != 0 && info != 0)
		return;

	/* A record is here; Info names a constant bit rate. */
	record->present = 1;
	if (info == 0)
		record->constant = 1;

	/* The flags say which fields follow. */
	flags = mf_be32(frame + at + 4U);
	at += 8U;

	/* The count of frames. */
	if ((flags & 1U) != 0U) {
		if (size < at + 4U)
			return;

		/* The frame count. */
		record->frames = mf_be32(frame + at);
		at += 4U;
	}

	/* The count of bytes. */
	if ((flags & 2U) != 0U) {
		if (size < at + 4U)
			return;

		/* The byte count. */
		record->bytes = mf_be32(frame + at);
		at += 4U;
	}

	/* The table of contents. */
	if ((flags & 4U) != 0U) {
		if (size < at + MP3_TOC_SIZE)
			return;

		/* The table. */
		memcpy(record->toc, frame + at, MP3_TOC_SIZE);
		record->have_toc = 1;
		at += MP3_TOC_SIZE;
	}

	/* The quality, which is not used. */
	if ((flags & 8U) != 0U)
		at += 4U;

	/* The encoder's name; only those that write the LAME record have the delay and the padding after it. */
	if (size < at + 24U)
		return;

	/* The encoder's name starts the LAME record. */
	lame = frame + at;
	lame_name = memcmp(lame, "LAME", 4);
	lavf_name = memcmp(lame, "Lavf", 4);
	lavc_name = memcmp(lame, "Lavc", 4);
	if (lame_name != 0 &&
	    lavf_name != 0 &&
	    lavc_name != 0)
		return;

	/* Twelve bits of delay and twelve of padding, 21 bytes after the name. */
	record->have_delay = 1;
	record->delay = ((unsigned)lame[21] << 4) | (lame[22] >> 4);
	record->padding = (((unsigned)lame[22] & 0x0fU) << 8) | lame[23];
}

/* Tells whether the first frames of sound share their bit rate. */
static int
mp3_probe_constant(
	struct media_file *file,
	struct mp3_state *state,
	int *constant)
{
	struct mp3_header header;
	uint64_t at;
	unsigned count;
	int found;
	int error;

	/* Each of the first frames. */
	*constant = 1;
	at = state->first;
	for (count = 0U; count < MP3_RATE_PROBE; count++) {
		error = mp3_header_at(file, state, at, state->same, &header, &found);
		if (error != 0)
			return error;

		/* No further frame: the answer stands. */
		if (!found)
			break;

		/* A different rate is a variable stream. */
		if (header.bitrate != state->bitrate) {
			*constant = 0;
			break;
		}

		/* On to the next frame. */
		at += header.size;
	}

	/* Succeeded: the answer is made. */
	return 0;
}

/*
 * Gives size bytes of the stream at an offset, which stay valid until the next
 * call.  The window is read again when the bytes are not in it.
 */
static int
mp3_window(
	struct media_file *file,
	struct mp3_state *state,
	uint64_t offset,
	size_t size,
	const unsigned char **bytes)
{
	uint64_t length;
	int inside;
	int error;

	/* Whether the window holds the bytes already. */
	inside = 0;
	if (offset >= state->window_offset && offset - state->window_offset <= state->window_length &&
	    size <= state->window_length - (offset - state->window_offset))
		inside = 1;

	/* Otherwise a window from the offset on. */
	if (!inside) {
		if (offset > file->size ||
		    size > file->size - offset ||
		    size > MP3_WINDOW)
			return EINVAL;

		/* A whole window, or what is left of the file. */
		length = file->size - offset;
		if (length > MP3_WINDOW)
			length = MP3_WINDOW;

		/* Nothing is in the window until the read succeeds. */
		state->window_length = 0U;
		error = mf_read_at(file, offset, state->window, (size_t)length);
		if (error != 0)
			return error;

		/* The window now holds those bytes. */
		state->window_offset = offset;
		state->window_length = (size_t)length;
	}

	/* Succeeded: the bytes. */
	*bytes = state->window + (offset - state->window_offset);
	return 0;
}

/*
 * Reads the header at an offset before the frames' end.  found is set when
 * there is one and, when same is not zero, it shares the stream's bits.
 */
static int
mp3_header_at(
	struct media_file *file,
	struct mp3_state *state,
	uint64_t offset,
	uint32_t same,
	struct mp3_header *header,
	int *found)
{
	const unsigned char *bytes;
	int error;

	/* Nothing past the end. */
	*found = 0;
	if (offset > state->end || state->end - offset < MP3_HEADER_SIZE)
		return 0;

	/* The four bytes. */
	error = mp3_window(file, state, offset, MP3_HEADER_SIZE, &bytes);
	if (error != 0)
		return error;

	/* A header of this stream. */
	error = mp3_header_read(bytes, header);
	if (error != 0)
		return 0;

	/* A header of another stream does not count. */
	if (same != 0U && (header->word & MP3_HEADER_SAME) != same)
		return 0;

	/* Succeeded: a header is there. */
	*found = 1;
	return 0;
}

/*
 * Looks from an offset for two frames in a row (or, with ending, one frame that
 * ends where the frames end).  Returns 0 with found_at and header of the first,
 * ENODATA when none is within MP3_SEARCH bytes, or a read's error.
 */
static int
mp3_search(
	struct media_file *file,
	struct mp3_state *state,
	uint64_t from,
	int ending,
	uint64_t *found_at,
	struct mp3_header *header)
{
	struct mp3_header next;
	uint64_t at;
	uint64_t rest;
	int found;
	int error;

	/* Every byte within reach. */
	for (at = from; at - from < MP3_SEARCH; at++) {
		if (at > state->end || state->end - at < MP3_HEADER_SIZE)
			break;

		/* A header of the stream (any one, before the stream is known). */
		error = mp3_header_at(file, state, at, state->same, header, &found);
		if (error != 0)
			return error;

		/* Another byte. */
		if (!found)
			continue;

		/* A frame that runs past the end is not one. */
		rest = state->end - at;
		if (header->size > rest)
			continue;

		/* One frame that ends at the end is enough then. */
		if (ending && header->size == rest) {
			*found_at = at;
			return 0;
		}

		/* The next header must follow it. */
		error = mp3_header_at(file, state, at + header->size, header->word & MP3_HEADER_SAME, &next, &found);
		if (error != 0)
			return error;

		/* Two in a row. */
		if (found) {
			*found_at = at;
			return 0;
		}
	}

	/* No frames within reach. */
	return ENODATA;
}

/*
 * Gives the header of the frame at the reading place.  Where the place holds no
 * frame of the stream, the next two in a row are found and skipped is set.
 * Returns 0, ENODATA at the end (also for a frame cut short), or a read's
 * error.
 */
static int
mp3_next(
	struct media_file *file,
	struct mp3_state *state,
	struct mp3_header *header,
	int *skipped)
{
	uint64_t at;
	int found;
	int error;

	/* The end. */
	*skipped = 0;
	if (state->position >= state->end || state->end - state->position < MP3_HEADER_SIZE)
		return ENODATA;

	/* The frame where the last one ended. */
	error = mp3_header_at(file, state, state->position, state->same, header, &found);
	if (error != 0)
		return error;

	/* A damaged stretch is passed over to the next frames. */
	if (!found) {
		error = mp3_search(file, state, state->position + 1U, 1, &at, header);
		if (error != 0)
			return error;

		/* The reading is at the frame found. */
		state->position = at;
		*skipped = 1;
	}

	/* A frame cut short by the end is not handed out. */
	if (header->size > state->end - state->position)
		return ENODATA;

	/* Succeeded: the frame is at the reading place. */
	return 0;
}

/* Moves the reading place past a frame and marks every MP3_MARK_FRAMES-th one of a counted walk. */
static int
mp3_advance(
	struct mp3_state *state,
	const struct mp3_header *header)
{
	int error;

	/* The next frame. */
	state->position += header->size;
	state->frame++;

	/* A new mark, only where the number was counted from the start. */
	if (state->exact && state->frame % MP3_MARK_FRAMES == 0U &&
	    state->frame / MP3_MARK_FRAMES == state->mark_count) {
		error = mp3_mark(state);
		if (error != 0)
			return error;
	}

	/* Succeeded: the reading is past the frame. */
	return 0;
}

/* Remembers the offset of the reading place as the next mark. */
static int
mp3_mark(
	struct mp3_state *state)
{
	uint64_t *marks;
	size_t room;

	/* More room, doubled. */
	if (state->mark_count == state->mark_room) {
		room = state->mark_room * 2U + 64U;
		marks = realloc(state->marks, room * sizeof(*marks));
		if (marks == NULL)
			return ENOMEM;

		/* The larger list is kept. */
		state->marks = marks;
		state->mark_room = room;
	}

	/* The mark. */
	state->marks[state->mark_count] = state->position;
	state->mark_count++;

	/* Succeeded: the place is remembered. */
	return 0;
}

/* Walks the frames from the nearest mark to a frame number (or the end). */
static int
mp3_walk(
	struct media_file *file,
	struct mp3_state *state,
	uint64_t target)
{
	struct mp3_header header;
	uint64_t mark;
	int skipped;
	int error;

	/* The mark at or before the target. */
	mark = target / MP3_MARK_FRAMES;
	if (mark >= state->mark_count)
		mark = state->mark_count - 1U;

	/* Starts at the mark. */
	state->position = state->marks[mark];
	state->frame = mark * MP3_MARK_FRAMES;
	state->exact = 1;

	/* Frame by frame to the target. */
	while (state->frame < target) {
		error = mp3_next(file, state, &header, &skipped);
		if (error == ENODATA)
			break;

		/* A read's error. */
		if (error != 0)
			return error;

		/* Passes the frame. */
		error = mp3_advance(state, &header);
		if (error != 0)
			return error;
	}

	/* Succeeded: the reading place is at the target, or at the end. */
	return 0;
}

/*
 * Jumps near a frame of a source without reading what is before it: by the
 * constant bit rate, or by the record's table of contents.  jumped is set when
 * two frames were found there; the number is then computed, not counted.
 */
static int
mp3_jump(
	struct media_file *file,
	struct mp3_state *state,
	uint64_t target,
	int *jumped)
{
	struct mp3_header header;
	uint64_t per_second;
	uint64_t offset;
	uint64_t at;
	uint64_t scaled;
	uint64_t index;
	double low;
	double high;
	double place;
	int error;

	/* Where the frame should be. */
	*jumped = 0;
	offset = 0U;
	if (state->constant) {
		/* The frames of a constant rate have the same bytes on average, padding and all. */
		per_second = (uint64_t)(state->samples / 8U) * state->bitrate;
		offset = state->first + target / state->rate * per_second + target % state->rate * per_second / state->rate;
	} else if (state->have_toc &&
	           state->frames != 0U &&
	           target < state->frames) {
		/* The table gives the place of each hundredth of the stream in 256ths of its bytes. */
		scaled = target * MP3_TOC_SIZE;
		index = scaled / state->frames;
		low = (double)state->toc[index];
		high = 256.0;
		if (index + 1U < MP3_TOC_SIZE)
			high = (double)state->toc[index + 1U];

		/* Between the two hundredths' places, and into bytes. */
		place = low + (high - low) * (double)(scaled % state->frames) / (double)state->frames;
		offset = state->toc_start + (uint64_t)(place / 256.0 * (double)state->toc_bytes);
	}

	/* Without either, or past the end, the frames are walked. */
	if (offset == 0U || offset >= state->end)
		return 0;

	/* A few bytes early, so that a rounded place does not pass the frame's start. */
	if (offset > state->first + 4U)
		offset -= 4U;
	else
		offset = state->first;

	/* Looks for frames there. */
	error = mp3_search(file, state, offset, 1, &at, &header);
	if (error == ENODATA)
		return 0;

	/* A read's error. */
	if (error != 0)
		return error;

	/* Succeeded: the reading is there, the number computed. */
	state->position = at;
	state->frame = target;
	state->exact = 0;
	*jumped = 1;
	return 0;
}

/* Gives a frame's presentation time: the samples before it, less those the decoder and the encoder put first. */
static int64_t
mp3_time(
	const struct mp3_state *state,
	uint64_t frame)
{
	int64_t sample;
	int64_t time_us;

	/* The frame's first sample on the presentation's clock. */
	sample = (int64_t)(frame * state->samples) - (int64_t)state->skip;
	time_us = mf_scale_us(sample, state->rate);

	/* The time of the sample. */
	return time_us;
}

/* Reads a little-endian 32-bit number. */
static uint32_t
mp3_le32(
	const unsigned char *bytes)
{
	/* Low byte first. */
	return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}
