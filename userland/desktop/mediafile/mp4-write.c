/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The writer of an MP4 file of H.264 pictures and AAC-LC sound (mp4-write.h).
 *
 * The file is laid out so that it reads at every moment:
 *
 *	0   ftyp
 *	32  free (16 bytes, which the finish turns into the head of an mdat)
 *	48  moov without samples, with the track extends (mvex)
 *	    moof mdat, moof mdat, ...	one fragment about every two seconds
 *	    moov of the whole file	appended by the finish
 *
 * The finish appends the second movie box, makes it durable, and then turns
 * the free box into an mdat that covers everything before that movie box, so
 * that a reader sees only the second one.  Until that one write (16 bytes
 * inside one sector) the file is the fragmented one; after it, an ordinary
 * MP4.  Readers take the first movie box and stop at a box cut short.
 *
 * Pictures and sound are kept in memory until their fragment is written.  A
 * picture's duration is known only when the next one comes (or the finish),
 * so a fragment is written when the picture that starts the next one arrives.
 * The samples' sizes, durations and keys, and each fragment's chunks, are
 * kept for the whole file's movie box.
 *
 * Numbers are big-endian.  The boxes are those of the ISO base media file
 * format (ISO/IEC 14496-12:2015).
 */

#include "mp4-write.h"
#include "mp4-box.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The timescale of the movie and of the pictures (ticks a second), and a last picture's duration when none is given. */
#define WRITER_TIMESCALE	90000U
#define WRITER_LAST_TICKS	3000U

/* A fragment is written once it spans two seconds or holds 8 MiB. */
#define WRITER_FRAGMENT_TICKS	180000
#define WRITER_FRAGMENT_BYTES	(8U * 1024U * 1024U)

/* The most bytes of one sample, and the largest movie box appended (the most the reader takes). */
#define WRITER_SAMPLE_MAX	(64U * 1024U * 1024U)
#define WRITER_MOOV_MAX		(64U * 1024U * 1024U)

/* The PCM samples of one AAC access unit. */
#define WRITER_SOUND_SAMPLES	1024U

/* The lengths of the codec configurations taken. */
#define WRITER_AVCC_MIN		7U
#define WRITER_AVCC_MAX		1024U
#define WRITER_CONFIG_MAX	64U

/* The free box that becomes the head of an mdat at the finish: its place and length. */
#define WRITER_HEAD_AT		32U
#define WRITER_HEAD_BYTES	16U

/* The track IDs. */
#define WRITER_PICTURE_ID	1U
#define WRITER_SOUND_ID		2U

/*
 * The seconds from 1904-01-01 (the file's times) to 1970-01-01.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.2.2.3 (creation_time counts
 * seconds since midnight, Jan. 1, 1904, in UTC).
 */
#define WRITER_EPOCH		2082844800ULL

/*
 * The language code of an undetermined language ("und", three 5-bit
 * letters).
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.4.2.3 (mdhd's language).
 */
#define WRITER_LANGUAGE		0x55c4U

/*
 * A sample's flags: a key picture depends on no other sample; any other
 * picture depends on others and is not a sync sample.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.3.1 (sample_depends_on in
 * bits 24 and 25, sample_is_non_sync_sample in bit 16).
 */
#define WRITER_KEY_FLAGS	0x02000000U
#define WRITER_OTHER_FLAGS	(0x01000000U | MF_SAMPLE_NON_SYNC)

/*
 * A growing buffer of bytes.  One growth that fails keeps the error, and
 * every later put does nothing.
 */
struct writer_bytes {
	uint8_t *data;
	size_t size;
	size_t room;
	int error;
};

/* One sample: its bytes, its duration (in its track's timescale) and whether a decoder can start at it. */
struct writer_sample {
	uint32_t size;
	uint32_t duration;
	uint32_t key;
};

/* The samples of one track in one fragment: where they start in the file and how many they are. */
struct writer_chunk {
	uint64_t offset;
	uint32_t samples;
};

/*
 * One track.  samples and chunks describe the whole file; the last
 * open_samples of the samples are not written yet, and data holds their
 * bytes.  base is the decoding time of the first of them (pictures: ticks;
 * sound: the PCM samples before them).
 */
struct writer_track {
	struct writer_sample *samples;
	size_t count;
	size_t room;
	struct writer_chunk *chunks;
	size_t chunk_count;
	size_t chunk_room;
	uint32_t open_samples;
	uint64_t base;
	struct writer_bytes data;
};

/*
 * A file being written.  config is the caller's, its pointers into avcc and
 * sound_config.  offset is the end of the file's complete part.  sequence
 * counts the fragments written.  picture_time and picture_ticks are the last
 * picture's time in microseconds and in ticks, once started.  error is the
 * first failure, answered from then on; finished is set by the finish.
 */
struct media_writer {
	struct media_writer_sink sink;
	struct media_writer_config config;
	uint8_t avcc[WRITER_AVCC_MAX];
	uint8_t sound_config[WRITER_CONFIG_MAX];
	struct writer_track picture;
	struct writer_track sound;
	uint64_t offset;
	uint32_t sequence;
	int64_t picture_time;
	int64_t picture_ticks;
	int started;
	int error;
	int finished;
};

static int writer_config_check(const struct media_writer_config *config);
static void bytes_reserve(struct writer_bytes *bytes, size_t more);
static void bytes_put(struct writer_bytes *bytes, const void *data, size_t size);
static void bytes_zero(struct writer_bytes *bytes, size_t size);
static void bytes_put8(struct writer_bytes *bytes, unsigned value);
static void bytes_put16(struct writer_bytes *bytes, unsigned value);
static void bytes_put32(struct writer_bytes *bytes, uint32_t value);
static void bytes_put64(struct writer_bytes *bytes, uint64_t value);
static void bytes_patch32(struct writer_bytes *bytes, size_t at, uint32_t value);
static size_t box_begin(struct writer_bytes *bytes, const char *type);
static size_t full_box_begin(struct writer_bytes *bytes, const char *type, unsigned version, uint32_t flags);
static void box_end(struct writer_bytes *bytes, size_t start);
static int track_sample_room(struct writer_track *track);
static int track_chunk_room(struct writer_track *track);
static int track_add(struct writer_track *track, const void *data, size_t size, uint32_t duration, int key);
static uint64_t track_duration(const struct writer_track *track);
static void track_free(struct writer_track *track);
static void put_matrix(struct writer_bytes *bytes);
static void put_movie(const struct media_writer *writer, struct writer_bytes *bytes, int whole);
static void put_track(const struct media_writer *writer, struct writer_bytes *bytes, unsigned id, uint64_t media, uint64_t shown, int whole);
static void put_sample_table(const struct media_writer *writer, struct writer_bytes *bytes, unsigned id, int whole);
static void put_times(struct writer_bytes *bytes, const struct writer_track *track);
static void put_keys(struct writer_bytes *bytes, const struct writer_track *track);
static void put_chunks(struct writer_bytes *bytes, const struct writer_track *track);
static void put_picture_entry(const struct media_writer *writer, struct writer_bytes *bytes);
static void put_sound_entry(const struct media_writer *writer, struct writer_bytes *bytes);
static size_t put_fragment_track(struct writer_bytes *bytes, const struct writer_track *track, unsigned id);
static int write_header(struct media_writer *writer);
static int write_fragment(struct media_writer *writer);
static int write_index(struct media_writer *writer);

/*
 * Starts a file: writes its head to the sink.
 */
int
media_writer_open(
	const struct media_writer_sink *sink,
	const struct media_writer_config *config,
	struct media_writer **writer)
{
	struct media_writer *opened;
	int status;

	/* Refuses missing arguments. */
	if (writer == NULL)
		return EINVAL;

	/* Nothing is handed out on a failure. */
	*writer = NULL;
	if (sink == NULL ||
	    config == NULL ||
	    sink->write_at == NULL ||
	    sink->sync == NULL)
		return EINVAL;

	/* Refuses a configuration a file cannot hold. */
	status = writer_config_check(config);
	if (status != 0)
		return status;

	/* The writer, with a copy of the configuration and its bytes. */
	opened = calloc(1, sizeof(*opened));
	if (opened == NULL)
		return ENOMEM;

	/* Its copies of the sink and the configuration. */
	opened->sink = *sink;
	opened->config = *config;
	memcpy(opened->avcc, config->avcc, config->avcc_size);
	opened->config.avcc = opened->avcc;
	if (config->channels != 0U) {
		memcpy(opened->sound_config, config->sound_config, config->sound_config_size);
		opened->config.sound_config = opened->sound_config;
	}

	/* The head of the file. */
	status = write_header(opened);
	if (status != 0) {
		media_writer_close(opened);
		return status;
	}

	/* Succeeded: the file reads, with no samples yet. */
	*writer = opened;
	return 0;
}

/*
 * Adds a picture, writing the fragment before it once that one is full.
 */
int
media_writer_picture(
	struct media_writer *writer,
	const void *data,
	size_t size,
	int64_t time_us,
	int key)
{
	struct writer_track *track;
	uint64_t buffered;
	int64_t ticks;
	int64_t duration;
	int status;

	/* Refuses missing or impossible arguments. */
	if (writer == NULL ||
	    data == NULL ||
	    size == 0 ||
	    size > WRITER_SAMPLE_MAX)
		return EINVAL;

	/* A writer that failed answers the same; a finished one takes nothing. */
	if (writer->error != 0)
		return writer->error;

	/* Finished files take nothing more. */
	if (writer->finished)
		return EINVAL;

	/* The first picture starts the file at time 0 with a key; later ones move on. */
	if (time_us > INT64_MAX / 9)
		return EINVAL;

	/* The first picture is at time 0 and a key. */
	if (!writer->started &&
	    (time_us != 0 ||
	     !key))
		return EINVAL;
	if (writer->started && time_us <= writer->picture_time)
		return EINVAL;

	/* The time in ticks, from the time itself so that no rounding adds up. */
	ticks = time_us * 9 / 100;
	track = &writer->picture;
	if (writer->started) {
		/* The last picture lasts until this one. */
		duration = ticks - writer->picture_ticks;
		if (duration > (int64_t)UINT32_MAX)
			return EINVAL;

		/* The one before lasts up to this one. */
		track->samples[track->count - 1U].duration = (uint32_t)duration;

		/* A full fragment is written before this picture is kept. */
		buffered = (uint64_t)track->data.size + writer->sound.data.size;
		if (ticks - (int64_t)track->base >= WRITER_FRAGMENT_TICKS || buffered >= WRITER_FRAGMENT_BYTES) {
			status = write_fragment(writer);
			if (status != 0) {
				writer->error = status;
				return status;
			}
		}
	}

	/* Keeps the picture; a picture lost would damage those after it, so a failure stays. */
	status = track_add(track, data, size, 0, key);
	if (status != 0) {
		writer->error = status;
		return status;
	}

	/* The fragment's time starts at its first picture. */
	if (track->open_samples == 1U)
		track->base = (uint64_t)ticks;

	/* The times of the next duration. */
	writer->picture_time = time_us;
	writer->picture_ticks = ticks;
	writer->started = 1;

	/* Succeeded: the picture is kept for its fragment. */
	return 0;
}

/*
 * Adds one AAC access unit.
 */
int
media_writer_sound(
	struct media_writer *writer,
	const void *data,
	size_t size)
{
	int status;

	/* Refuses missing or impossible arguments, and a file without sound. */
	if (writer == NULL ||
	    data == NULL ||
	    size == 0 ||
	    size > WRITER_SAMPLE_MAX)
		return EINVAL;
	if (writer->config.channels == 0U)
		return EINVAL;

	/* A writer that failed answers the same; a finished one takes nothing. */
	if (writer->error != 0)
		return writer->error;

	/* Finished files take nothing more. */
	if (writer->finished)
		return EINVAL;

	/* Keeps the unit; it goes out with the next fragment. */
	status = track_add(&writer->sound, data, size, WRITER_SOUND_SAMPLES, 1);
	if (status != 0) {
		writer->error = status;
		return status;
	}

	/* Succeeded: the unit is kept for its fragment. */
	return 0;
}

/*
 * Ends the file: the last fragment, the whole file's movie box, and the head
 * that makes it an ordinary MP4.
 */
int
media_writer_finish(
	struct media_writer *writer,
	int64_t end_us)
{
	struct writer_track *track;
	int64_t duration;
	int status;

	/* Refuses a missing writer, a failed or a finished one, and a file of no pictures. */
	if (writer == NULL)
		return EINVAL;

	/* A failed writer's error. */
	if (writer->error != 0)
		return writer->error;

	/* A file finished once. */
	if (writer->finished)
		return EINVAL;

	/* A file of no picture is none. */
	if (!writer->started)
		return ENODATA;

	/* The last picture lasts until the end given, or 1/30 s. */
	duration = 0;
	if (end_us > writer->picture_time && end_us <= INT64_MAX / 9)
		duration = end_us * 9 / 100 - writer->picture_ticks;

	/* Without an end, the last lasts a set time. */
	if (duration <= 0)
		duration = WRITER_LAST_TICKS;

	/* What the box can hold. */
	if (duration > (int64_t)UINT32_MAX)
		duration = UINT32_MAX;

	/* The last picture's duration. */
	track = &writer->picture;
	track->samples[track->count - 1U].duration = (uint32_t)duration;

	/* What is still kept goes out as the last fragment. */
	status = write_fragment(writer);
	if (status != 0) {
		writer->error = status;
		return status;
	}

	/* The movie box of the whole file, and the head. */
	status = write_index(writer);
	if (status != 0) {
		writer->error = status;
		return status;
	}

	/* Nothing more is taken. */
	writer->finished = 1;

	/* Succeeded: the file is complete. */
	return 0;
}

/*
 * The end of the file's complete part.
 */
uint64_t
media_writer_size(
	const struct media_writer *writer)
{
	/* No writer has no file. */
	if (writer == NULL)
		return 0;

	/* Succeeded: the end of the last complete fragment, or of the file. */
	return writer->offset;
}

/*
 * Frees a writer.
 */
void
media_writer_close(
	struct media_writer *writer)
{
	/* NULL is ignored. */
	if (writer == NULL)
		return;

	/* The tracks' memory, then the writer. */
	track_free(&writer->picture);
	track_free(&writer->sound);
	free(writer);
}

/* Refuses a configuration a file cannot hold (EINVAL). */
static int
writer_config_check(
	const struct media_writer_config *config)
{
	/* The picture's size fits its 16-bit fields. */
	if (config->width == 0U || config->width > UINT16_MAX)
		return EINVAL;

	/* The height likewise. */
	if (config->height == 0U || config->height > UINT16_MAX)
		return EINVAL;

	/* The avcC. */
	if (config->avcc == NULL ||
	    config->avcc_size < WRITER_AVCC_MIN ||
	    config->avcc_size > WRITER_AVCC_MAX)
		return EINVAL;

	/* A file without sound needs no more. */
	if (config->channels == 0U)
		return 0;

	/* One or two channels, a rate (the sound's timescale) and the AudioSpecificConfig. */
	if (config->channels > 2U || config->sample_rate == 0U)
		return EINVAL;

	/* The sound's configuration must be there. */
	if (config->sound_config == NULL ||
	    config->sound_config_size == 0U ||
	    config->sound_config_size > WRITER_CONFIG_MAX)
		return EINVAL;

	/* Succeeded: the file holds it. */
	return 0;
}

/* Makes room for more bytes, doubling the buffer. */
static void
bytes_reserve(
	struct writer_bytes *bytes,
	size_t more)
{
	uint8_t *grown;
	size_t needed;
	size_t room;

	/* A failed buffer stays failed, and one with the room is done. */
	if (bytes->error != 0)
		return;

	/* The room is there. */
	if (more <= bytes->room - bytes->size)
		return;

	/* The size needed, which must fit a size_t. */
	if (more > SIZE_MAX - bytes->size) {
		bytes->error = ENOMEM;
		return;
	}

	/* The size it must take. */
	needed = bytes->size + more;

	/* Doubles until it fits. */
	room = bytes->room;
	if (room == 0U)
		room = 256;

	/* Doubled until it holds it. */
	while (room < needed) {
		if (room > SIZE_MAX / 2U) {
			room = needed;
			break;
		}

		/* Twice the room. */
		room *= 2U;
	}

	/* Grows it. */
	grown = realloc(bytes->data, room);
	if (grown == NULL) {
		bytes->error = ENOMEM;
		return;
	}

	/* The grown buffer. */
	bytes->data = grown;
	bytes->room = room;
}

/* Appends bytes. */
static void
bytes_put(
	struct writer_bytes *bytes,
	const void *data,
	size_t size)
{
	/* Room, then the bytes. */
	bytes_reserve(bytes, size);
	if (bytes->error != 0 || size == 0U)
		return;

	/* After what is there. */
	memcpy(bytes->data + bytes->size, data, size);
	bytes->size += size;
}

/* Appends zero bytes. */
static void
bytes_zero(
	struct writer_bytes *bytes,
	size_t size)
{
	/* Room, then the zeros. */
	bytes_reserve(bytes, size);
	if (bytes->error != 0 || size == 0U)
		return;

	/* Zeros after what is there. */
	memset(bytes->data + bytes->size, 0, size);
	bytes->size += size;
}

/* Appends one byte. */
static void
bytes_put8(
	struct writer_bytes *bytes,
	unsigned value)
{
	uint8_t byte;

	/* The low 8 bits. */
	byte = (uint8_t)value;
	bytes_put(bytes, &byte, 1);
}

/* Appends a 16-bit number, big-endian. */
static void
bytes_put16(
	struct writer_bytes *bytes,
	unsigned value)
{
	uint8_t data[2];

	/* High byte first. */
	data[0] = (uint8_t)(value >> 8);
	data[1] = (uint8_t)value;
	bytes_put(bytes, data, sizeof(data));
}

/* Appends a 32-bit number, big-endian. */
static void
bytes_put32(
	struct writer_bytes *bytes,
	uint32_t value)
{
	uint8_t data[4];

	/* High byte first. */
	data[0] = (uint8_t)(value >> 24);
	data[1] = (uint8_t)(value >> 16);
	data[2] = (uint8_t)(value >> 8);
	data[3] = (uint8_t)value;
	bytes_put(bytes, data, sizeof(data));
}

/* Appends a 64-bit number, big-endian. */
static void
bytes_put64(
	struct writer_bytes *bytes,
	uint64_t value)
{
	/* The high half, then the low half. */
	bytes_put32(bytes, (uint32_t)(value >> 32));
	bytes_put32(bytes, (uint32_t)value);
}

/* Writes a 32-bit number over bytes already appended. */
static void
bytes_patch32(
	struct writer_bytes *bytes,
	size_t at,
	uint32_t value)
{
	/* A failed buffer may not hold the place. */
	if (bytes->error != 0)
		return;

	/* High byte first. */
	bytes->data[at] = (uint8_t)(value >> 24);
	bytes->data[at + 1U] = (uint8_t)(value >> 16);
	bytes->data[at + 2U] = (uint8_t)(value >> 8);
	bytes->data[at + 3U] = (uint8_t)value;
}

/* Starts a box: its size (filled in by box_end) and type.  Returns where it starts. */
static size_t
box_begin(
	struct writer_bytes *bytes,
	const char *type)
{
	size_t start;

	/* ISO/IEC 14496-12:2015, 4.2: a 32-bit size and a four-character type. */
	start = bytes->size;
	bytes_put32(bytes, 0);
	bytes_put(bytes, type, 4);

	/* Succeeded: the box's start. */
	return start;
}

/* Starts a full box: a box with a version and 24 bits of flags.  Returns where it starts. */
static size_t
full_box_begin(
	struct writer_bytes *bytes,
	const char *type,
	unsigned version,
	uint32_t flags)
{
	size_t start;

	/* The box, then the version in the top byte over the flags. */
	start = box_begin(bytes, type);
	bytes_put32(bytes, ((uint32_t)version << 24) | flags);

	/* Succeeded: the box's start. */
	return start;
}

/* Ends a box: fills in its size. */
static void
box_end(
	struct writer_bytes *bytes,
	size_t start)
{
	size_t size;

	/* A failed buffer has no box to finish. */
	if (bytes->error != 0)
		return;

	/* Every box here is well under 4 GiB. */
	size = bytes->size - start;
	if (size > UINT32_MAX) {
		bytes->error = EFBIG;
		return;
	}

	/* The box's size, now that it is known. */
	bytes_patch32(bytes, start, (uint32_t)size);
}

/* Makes room for one more sample. */
static int
track_sample_room(
	struct writer_track *track)
{
	struct writer_sample *grown;
	size_t room;

	/* Room already. */
	if (track->count < track->room)
		return 0;

	/* Doubles the list. */
	room = track->room * 2U;
	if (room == 0U)
		room = 256;

	/* A size the address space holds. */
	if (room > SIZE_MAX / sizeof(*grown))
		return ENOMEM;

	/* The table of samples, larger. */
	grown = realloc(track->samples, room * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* The grown table. */
	track->samples = grown;
	track->room = room;

	/* Succeeded: one more fits. */
	return 0;
}

/* Makes room for one more chunk. */
static int
track_chunk_room(
	struct writer_track *track)
{
	struct writer_chunk *grown;
	size_t room;

	/* Room already. */
	if (track->chunk_count < track->chunk_room)
		return 0;

	/* Doubles the list. */
	room = track->chunk_room * 2U;
	if (room == 0U)
		room = 64;

	/* A size the address space holds. */
	if (room > SIZE_MAX / sizeof(*grown))
		return ENOMEM;

	/* The table of chunks, larger. */
	grown = realloc(track->chunks, room * sizeof(*grown));
	if (grown == NULL)
		return ENOMEM;

	/* The grown table. */
	track->chunks = grown;
	track->chunk_room = room;

	/* Succeeded: one more fits. */
	return 0;
}

/* Keeps a sample and its bytes for the next fragment. */
static int
track_add(
	struct writer_track *track,
	const void *data,
	size_t size,
	uint32_t duration,
	int key)
{
	struct writer_sample *sample;
	int status;

	/* The sample's place and its bytes. */
	status = track_sample_room(track);
	if (status != 0)
		return status;

	/* The sample's bytes. */
	bytes_put(&track->data, data, size);
	if (track->data.error != 0)
		return track->data.error;

	/* The sample. */
	sample = &track->samples[track->count];
	sample->size = (uint32_t)size;
	sample->duration = duration;
	sample->key = 0;
	if (key)
		sample->key = 1;

	/* One more sample. */
	track->count++;
	track->open_samples++;

	/* Succeeded: the sample waits for its fragment. */
	return 0;
}

/* The durations of a track's samples together. */
static uint64_t
track_duration(
	const struct writer_track *track)
{
	uint64_t duration;
	size_t i;

	/* Each sample's duration. */
	duration = 0;
	for (i = 0; i < track->count; i++)
		duration += track->samples[i].duration;

	/* Succeeded: the track's length in its timescale. */
	return duration;
}

/* Frees a track's memory. */
static void
track_free(
	struct writer_track *track)
{
	/* The lists and the kept bytes. */
	free(track->samples);
	free(track->chunks);
	free(track->data.data);
}

/* Appends the unity transformation matrix (ISO/IEC 14496-12:2015, 8.2.2.2). */
static void
put_matrix(
	struct writer_bytes *bytes)
{
	/* The identity, in 16.16 and 2.30 fixed point. */
	bytes_put32(bytes, 0x00010000U);
	bytes_zero(bytes, 12);
	bytes_put32(bytes, 0x00010000U);
	bytes_zero(bytes, 12);
	bytes_put32(bytes, 0x40000000U);
}

/*
 * Appends the movie box.  The head's (whole 0) has no samples and no
 * durations, and the track extends that say movie fragments follow; the
 * finish's (whole 1) has every sample.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.2 (moov, mvhd) and 8.8 (mvex,
 * trex).
 */
static void
put_movie(
	const struct media_writer *writer,
	struct writer_bytes *bytes,
	int whole)
{
	uint64_t created;
	uint64_t picture_media;
	uint64_t sound_media;
	uint64_t sound_shown;
	uint64_t longest;
	size_t movie;
	size_t box;
	size_t extends;
	unsigned tracks;
	unsigned id;

	/* The creation time, in the file's seconds since 1904. */
	created = 0;
	if (writer->config.created > 0)
		created = (uint64_t)writer->config.created + WRITER_EPOCH;

	/* The tracks' lengths; the sound's shown length leaves the encoder's delay out. */
	picture_media = 0;
	sound_media = 0;
	sound_shown = 0;
	if (whole) {
		picture_media = track_duration(&writer->picture);
		sound_media = track_duration(&writer->sound);
	}

	/* The sound shown, past its delay. */
	if (sound_media > writer->config.sound_delay)
		sound_shown = (sound_media - writer->config.sound_delay) * WRITER_TIMESCALE / writer->config.sample_rate;

	/* The movie lasts as long as its longest track. */
	longest = picture_media;
	if (sound_shown > longest)
		longest = sound_shown;

	/* The picture, and the sound when there is one. */
	tracks = 1;
	if (writer->config.channels != 0U)
		tracks = 2;

	/* The movie header: version 1, rate 1.0, volume 1.0. */
	movie = box_begin(bytes, "moov");
	box = full_box_begin(bytes, "mvhd", 1, 0);
	bytes_put64(bytes, created);
	bytes_put64(bytes, created);
	bytes_put32(bytes, WRITER_TIMESCALE);
	bytes_put64(bytes, longest);
	bytes_put32(bytes, 0x00010000U);
	bytes_put16(bytes, 0x0100U);
	bytes_zero(bytes, 10);
	put_matrix(bytes);
	bytes_zero(bytes, 24);
	bytes_put32(bytes, tracks + 1U);
	box_end(bytes, box);

	/* The tracks. */
	put_track(writer, bytes, WRITER_PICTURE_ID, picture_media, picture_media, whole);
	if (writer->config.channels != 0U)
		put_track(writer, bytes, WRITER_SOUND_ID, sound_media, sound_shown, whole);

	/* The head's movie box names each track's fragment defaults. */
	if (!whole) {
		extends = box_begin(bytes, "mvex");
		for (id = 1; id <= tracks; id++) {
			box = full_box_begin(bytes, "trex", 0, 0);
			bytes_put32(bytes, id);
			bytes_put32(bytes, 1);
			bytes_zero(bytes, 12);
			box_end(bytes, box);
		}

		/* The fragments' defaults. */
		box_end(bytes, extends);
	}

	/* Succeeded: the movie box is closed. */
	box_end(bytes, movie);
}

/*
 * Appends a track box: media is its length in its own timescale, shown the
 * length presented, in the movie's.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.3 (trak, tkhd: flags 3 is
 * enabled and in the movie), 8.6.6 (elst: the sound starts its
 * presentation past the encoder's delay), 8.4 (mdia, mdhd, hdlr, minf),
 * 8.7.1 and 8.7.2 (dinf, dref: the data is in this file), 12.1.2 (vmhd) and
 * 12.2.2 (smhd).
 */
static void
put_track(
	const struct media_writer *writer,
	struct writer_bytes *bytes,
	unsigned id,
	uint64_t media,
	uint64_t shown,
	int whole)
{
	const char *handler;
	const char *name;
	uint64_t created;
	uint32_t timescale;
	uint32_t width;
	uint32_t height;
	unsigned group;
	unsigned volume;
	size_t track;
	size_t media_box;
	size_t information;
	size_t data;
	size_t box;
	size_t inner;
	int sound;

	/* The creation time, as in the movie header. */
	created = 0;
	if (writer->config.created > 0)
		created = (uint64_t)writer->config.created + WRITER_EPOCH;

	/* What differs between the picture's track and the sound's. */
	sound = 0;
	if (id == WRITER_SOUND_ID)
		sound = 1;

	/* The picture's handler, name, timescale and size, or the sound's. */
	handler = "vide";
	name = "Video";
	timescale = WRITER_TIMESCALE;
	width = writer->config.width;
	height = writer->config.height;
	group = 0;
	volume = 0;
	if (sound) {
		handler = "soun";
		name = "Sound";
		timescale = writer->config.sample_rate;
		width = 0;
		height = 0;
		group = 1;
		volume = 0x0100U;
	}

	/* The track header: version 1. */
	track = box_begin(bytes, "trak");
	box = full_box_begin(bytes, "tkhd", 1, 3);
	bytes_put64(bytes, created);
	bytes_put64(bytes, created);
	bytes_put32(bytes, id);
	bytes_put32(bytes, 0);
	bytes_put64(bytes, shown);
	bytes_zero(bytes, 8);
	bytes_put16(bytes, 0);
	bytes_put16(bytes, group);
	bytes_put16(bytes, volume);
	bytes_put16(bytes, 0);
	put_matrix(bytes);
	bytes_put32(bytes, width << 16);
	bytes_put32(bytes, height << 16);
	box_end(bytes, box);

	/* The sound's edit: the presentation starts past the encoder's delay. */
	if (sound && writer->config.sound_delay != 0U) {
		inner = box_begin(bytes, "edts");
		box = full_box_begin(bytes, "elst", 1, 0);
		bytes_put32(bytes, 1);
		bytes_put64(bytes, shown);
		bytes_put64(bytes, writer->config.sound_delay);
		bytes_put16(bytes, 1);
		bytes_put16(bytes, 0);
		box_end(bytes, box);
		box_end(bytes, inner);
	}

	/* The media header and handler. */
	media_box = box_begin(bytes, "mdia");
	box = full_box_begin(bytes, "mdhd", 1, 0);
	bytes_put64(bytes, created);
	bytes_put64(bytes, created);
	bytes_put32(bytes, timescale);
	bytes_put64(bytes, media);
	bytes_put16(bytes, WRITER_LANGUAGE);
	bytes_put16(bytes, 0);
	box_end(bytes, box);
	box = full_box_begin(bytes, "hdlr", 0, 0);
	bytes_put32(bytes, 0);
	bytes_put(bytes, handler, 4);
	bytes_zero(bytes, 12);
	bytes_put(bytes, name, 6);
	box_end(bytes, box);

	/* The media information: the kind's header, then where the data is (in this file). */
	information = box_begin(bytes, "minf");
	if (sound) {
		box = full_box_begin(bytes, "smhd", 0, 0);
		bytes_zero(bytes, 4);
	} else {
		box = full_box_begin(bytes, "vmhd", 0, 1);
		bytes_zero(bytes, 8);
	}

	/* The media's header. */
	box_end(bytes, box);
	data = box_begin(bytes, "dinf");
	box = full_box_begin(bytes, "dref", 0, 0);
	bytes_put32(bytes, 1);
	inner = full_box_begin(bytes, "url ", 0, 1);
	box_end(bytes, inner);
	box_end(bytes, box);
	box_end(bytes, data);

	/* The sample table. */
	put_sample_table(writer, bytes, id, whole);
	box_end(bytes, information);
	box_end(bytes, media_box);
	box_end(bytes, track);
}

/*
 * Appends a track's sample table: its sample entry, and empty tables in the
 * head's movie box or the tables of every sample in the finish's.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.5.2 (stsd), 8.6.1.2 (stts),
 * 8.6.2 (stss), 8.7.3 (stsz), 8.7.4 (stsc), 8.7.5 (stco, co64).
 */
static void
put_sample_table(
	const struct media_writer *writer,
	struct writer_bytes *bytes,
	unsigned id,
	int whole)
{
	const struct writer_track *track;
	size_t table;
	size_t box;
	size_t i;

	/* The sample entry, the one of the file. */
	table = box_begin(bytes, "stbl");
	box = full_box_begin(bytes, "stsd", 0, 0);
	bytes_put32(bytes, 1);
	track = &writer->picture;
	if (id == WRITER_SOUND_ID) {
		track = &writer->sound;
		put_sound_entry(writer, bytes);
	} else {
		put_picture_entry(writer, bytes);
	}

	/* The descriptions. */
	box_end(bytes, box);

	/* The head's movie box lists no samples. */
	if (!whole) {
		box = full_box_begin(bytes, "stts", 0, 0);
		bytes_put32(bytes, 0);
		box_end(bytes, box);
		box = full_box_begin(bytes, "stsc", 0, 0);
		bytes_put32(bytes, 0);
		box_end(bytes, box);
		box = full_box_begin(bytes, "stsz", 0, 0);
		bytes_put32(bytes, 0);
		bytes_put32(bytes, 0);
		box_end(bytes, box);
		box = full_box_begin(bytes, "stco", 0, 0);
		bytes_put32(bytes, 0);
		box_end(bytes, box);
		box_end(bytes, table);
		return;
	}

	/* The durations and, for the pictures, the keys (sound units are all keys, which no table means). */
	put_times(bytes, track);
	if (id == WRITER_PICTURE_ID)
		put_keys(bytes, track);

	/* The samples of each chunk, then each sample's size. */
	put_chunks(bytes, track);
	box = full_box_begin(bytes, "stsz", 0, 0);
	bytes_put32(bytes, 0);
	bytes_put32(bytes, (uint32_t)track->count);
	for (i = 0; i < track->count; i++)
		bytes_put32(bytes, track->samples[i].size);

	/* Each sample's size. */
	box_end(bytes, box);

	/* Where each chunk starts, in 64 bits whatever the file's size. */
	box = full_box_begin(bytes, "co64", 0, 0);
	bytes_put32(bytes, (uint32_t)track->chunk_count);
	for (i = 0; i < track->chunk_count; i++)
		bytes_put64(bytes, track->chunks[i].offset);

	/* Each chunk's place. */
	box_end(bytes, box);
	box_end(bytes, table);
}

/* Appends the time-to-sample table: a row for each run of samples of one duration. */
static void
put_times(
	struct writer_bytes *bytes,
	const struct writer_track *track)
{
	size_t box;
	size_t entries;
	size_t first;
	size_t i;
	uint32_t count;

	/* The count of rows is filled in at the end. */
	box = full_box_begin(bytes, "stts", 0, 0);
	entries = bytes->size;
	bytes_put32(bytes, 0);

	/* Each run. */
	count = 0;
	first = 0;
	for (i = 1; i <= track->count; i++) {
		if (i < track->count && track->samples[i].duration == track->samples[first].duration)
			continue;

		/* A run of one duration. */
		bytes_put32(bytes, (uint32_t)(i - first));
		bytes_put32(bytes, track->samples[first].duration);
		count++;
		first = i;
	}

	/* The number of runs. */
	bytes_patch32(bytes, entries, count);
	box_end(bytes, box);
}

/* Appends the sync sample table: the numbers (from 1) of the samples a decoder can start at. */
static void
put_keys(
	struct writer_bytes *bytes,
	const struct writer_track *track)
{
	size_t box;
	size_t entries;
	size_t i;
	uint32_t count;

	/* The count of rows is filled in at the end. */
	box = full_box_begin(bytes, "stss", 0, 0);
	entries = bytes->size;
	bytes_put32(bytes, 0);

	/* Each key sample. */
	count = 0;
	for (i = 0; i < track->count; i++) {
		if (track->samples[i].key == 0U)
			continue;

		/* A key picture's number. */
		bytes_put32(bytes, (uint32_t)i + 1U);
		count++;
	}

	/* How many there are. */
	bytes_patch32(bytes, entries, count);
	box_end(bytes, box);
}

/* Appends the sample-to-chunk table: a row where the samples a chunk change (chunks count from 1). */
static void
put_chunks(
	struct writer_bytes *bytes,
	const struct writer_track *track)
{
	size_t box;
	size_t entries;
	size_t i;
	uint32_t count;

	/* The count of rows is filled in at the end. */
	box = full_box_begin(bytes, "stsc", 0, 0);
	entries = bytes->size;
	bytes_put32(bytes, 0);

	/* Each chunk that holds another number of samples than the one before; the one sample entry. */
	count = 0;
	for (i = 0; i < track->chunk_count; i++) {
		if (i != 0U && track->chunks[i].samples == track->chunks[i - 1U].samples)
			continue;

		/* A run of chunks of one count. */
		bytes_put32(bytes, (uint32_t)i + 1U);
		bytes_put32(bytes, track->chunks[i].samples);
		bytes_put32(bytes, 1);
		count++;
	}

	/* The number of runs. */
	bytes_patch32(bytes, entries, count);
	box_end(bytes, box);
}

/*
 * Appends the pictures' sample entry: avc1 with the avcC and the colour of
 * the stream (BT.709, limited range).
 *
 * Values referenced: ISO/IEC 14496-12:2015, 12.1.3 (VisualSampleEntry: 72
 * dots per inch, one frame a sample, depth 24) and 12.1.5 (colr "nclx");
 * ISO/IEC 14496-15, 5.3.3.1 (avcC); ITU-T H.273 (code point 1: BT.709).
 */
static void
put_picture_entry(
	const struct media_writer *writer,
	struct writer_bytes *bytes)
{
	size_t entry;
	size_t box;

	/* The visual sample entry. */
	entry = box_begin(bytes, "avc1");
	bytes_zero(bytes, 6);
	bytes_put16(bytes, 1);
	bytes_zero(bytes, 16);
	bytes_put16(bytes, writer->config.width);
	bytes_put16(bytes, writer->config.height);
	bytes_put32(bytes, 0x00480000U);
	bytes_put32(bytes, 0x00480000U);
	bytes_put32(bytes, 0);
	bytes_put16(bytes, 1);
	bytes_zero(bytes, 32);
	bytes_put16(bytes, 24);
	bytes_put16(bytes, 0xffffU);

	/* The decoder's configuration. */
	box = box_begin(bytes, "avcC");
	bytes_put(bytes, writer->config.avcc, writer->config.avcc_size);
	box_end(bytes, box);

	/* The colour: primaries, transfer and matrix BT.709, limited range. */
	box = box_begin(bytes, "colr");
	bytes_put(bytes, "nclx", 4);
	bytes_put16(bytes, 1);
	bytes_put16(bytes, 1);
	bytes_put16(bytes, 1);
	bytes_put8(bytes, 0);
	box_end(bytes, box);
	box_end(bytes, entry);
}

/*
 * Appends the sound's sample entry: mp4a with the elementary stream
 * descriptor that holds the AudioSpecificConfig.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 12.2.3 (AudioSampleEntry: 16
 * bits a sample, the rate in 16.16, which holds rates up to 65535);
 * ISO/IEC 14496-1, 7.2.6 (the descriptors: tag 3 ES, tag 4 decoder
 * configuration with object type 0x40 MPEG-4 audio and stream type 5 audio,
 * tag 5 decoder specific information, tag 6 SL configuration, predefined 2
 * for MP4).
 */
static void
put_sound_entry(
	const struct media_writer *writer,
	struct writer_bytes *bytes)
{
	unsigned length;
	uint32_t rate;
	size_t entry;
	size_t box;

	/* The audio sample entry. */
	rate = writer->config.sample_rate;
	if (rate > UINT16_MAX)
		rate = 0;

	/* The sound's sample entry. */
	entry = box_begin(bytes, "mp4a");
	bytes_zero(bytes, 6);
	bytes_put16(bytes, 1);
	bytes_zero(bytes, 8);
	bytes_put16(bytes, writer->config.channels);
	bytes_put16(bytes, 16);
	bytes_put16(bytes, 0);
	bytes_put16(bytes, 0);
	bytes_put32(bytes, rate << 16);

	/* The descriptors; each length fits one byte with a configuration of at most 64 bytes. */
	length = (unsigned)writer->config.sound_config_size;
	box = full_box_begin(bytes, "esds", 0, 0);
	bytes_put8(bytes, 3);
	bytes_put8(bytes, length + 23U);
	bytes_put16(bytes, 0);
	bytes_put8(bytes, 0);
	bytes_put8(bytes, 4);
	bytes_put8(bytes, length + 15U);
	bytes_put8(bytes, 0x40);
	bytes_put8(bytes, 0x15);
	bytes_zero(bytes, 3);
	bytes_put32(bytes, writer->config.sound_bitrate);
	bytes_put32(bytes, writer->config.sound_bitrate);
	bytes_put8(bytes, 5);
	bytes_put8(bytes, length);
	bytes_put(bytes, writer->config.sound_config, length);
	bytes_put8(bytes, 6);
	bytes_put8(bytes, 1);
	bytes_put8(bytes, 2);
	box_end(bytes, box);
	box_end(bytes, entry);
}

/*
 * Appends the fragment of a track: its kept samples' header, decoding time
 * and run.  Returns where the run's data offset is, to fill in once the
 * movie fragment's size is known.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.6 (traf), 8.8.7 (tfhd),
 * 8.8.12 (tfdt) and 8.8.8 (trun).
 */
static size_t
put_fragment_track(
	struct writer_bytes *bytes,
	const struct writer_track *track,
	unsigned id)
{
	const struct writer_sample *sample;
	size_t fragment;
	size_t box;
	size_t offset_at;
	size_t i;
	uint32_t flags;

	/* The header: offsets count from the movie fragment; the sound's samples all share their duration and flags. */
	fragment = box_begin(bytes, "traf");
	if (id == WRITER_SOUND_ID) {
		box = full_box_begin(bytes, "tfhd", 0, MF_TFHD_BASE_IS_MOOF | MF_TFHD_DURATION | MF_TFHD_FLAGS);
		bytes_put32(bytes, id);
		bytes_put32(bytes, WRITER_SOUND_SAMPLES);
		bytes_put32(bytes, WRITER_KEY_FLAGS);
	} else {
		box = full_box_begin(bytes, "tfhd", 0, MF_TFHD_BASE_IS_MOOF);
		bytes_put32(bytes, id);
	}

	/* The track's header of the fragment. */
	box_end(bytes, box);

	/* The decoding time of the first of them. */
	box = full_box_begin(bytes, "tfdt", 1, 0);
	bytes_put64(bytes, track->base);
	box_end(bytes, box);

	/* The run: each picture's duration, size and flags; each sound unit's size. */
	if (id == WRITER_SOUND_ID)
		box = full_box_begin(bytes, "trun", 0, MF_TRUN_DATA_OFFSET | MF_TRUN_SIZE);
	else
		box = full_box_begin(bytes, "trun", 0, MF_TRUN_DATA_OFFSET | MF_TRUN_DURATION | MF_TRUN_SIZE | MF_TRUN_FLAGS);

	/* How many samples, and where they lie. */
	bytes_put32(bytes, track->open_samples);
	offset_at = bytes->size;
	bytes_put32(bytes, 0);
	for (i = track->count - track->open_samples; i < track->count; i++) {
		sample = &track->samples[i];
		if (id == WRITER_SOUND_ID) {
			bytes_put32(bytes, sample->size);
			continue;
		}

		/* A key picture or another. */
		flags = WRITER_OTHER_FLAGS;
		if (sample->key != 0U)
			flags = WRITER_KEY_FLAGS;

		/* Its time, size and flags. */
		bytes_put32(bytes, sample->duration);
		bytes_put32(bytes, sample->size);
		bytes_put32(bytes, flags);
	}

	/* Succeeded: the run is written. */
	box_end(bytes, box);
	box_end(bytes, fragment);

	/* Succeeded: where the data offset goes. */
	return offset_at;
}

/* Writes the head of the file: the file type, the free box and the movie box without samples. */
static int
write_header(
	struct media_writer *writer)
{
	struct writer_bytes bytes;
	size_t box;
	int status;

	/* The file type: isom, with iso5 for offsets counted from a movie fragment (ISO/IEC 14496-12:2015, 4.3). */
	memset(&bytes, 0, sizeof(bytes));
	box = box_begin(&bytes, "ftyp");
	bytes_put(&bytes, "isom", 4);
	bytes_put32(&bytes, 0x200);
	bytes_put(&bytes, "isomiso5avc1mp41", 16);
	box_end(&bytes, box);

	/* The free box (8.1.2) of 16 bytes, the head of the finish's mdat. */
	box = box_begin(&bytes, "free");
	bytes_zero(&bytes, 8);
	box_end(&bytes, box);

	/* The movie box. */
	put_movie(writer, &bytes, 0);
	if (bytes.error != 0) {
		status = bytes.error;
		free(bytes.data);
		return status;
	}

	/* Written as one. */
	status = writer->sink.write_at(writer->sink.context, 0, bytes.data, bytes.size);
	free(bytes.data);
	if (status != 0)
		return status;

	/* Succeeded: the file ends after the head. */
	writer->offset = bytes.size;
	return 0;
}

/*
 * Writes the kept samples as a fragment: a movie fragment box and an mdat
 * with all the pictures' bytes, then all the sound's.  The file's end moves
 * only once every write succeeded.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.4 (moof), 8.8.5 (mfhd) and
 * 8.1.1 (mdat).
 */
static int
write_fragment(
	struct media_writer *writer)
{
	struct writer_track *picture;
	struct writer_track *sound;
	struct writer_bytes head;
	uint64_t at;
	uint64_t length;
	size_t movie;
	size_t box;
	size_t picture_offset_at;
	size_t sound_offset_at;
	size_t fragment_size;
	int status;

	/* Room for the chunks first, so that nothing fails after the writes. */
	picture = &writer->picture;
	sound = &writer->sound;
	status = track_chunk_room(picture);
	if (status != 0)
		return status;

	/* The sound's table too. */
	status = track_chunk_room(sound);
	if (status != 0)
		return status;

	/* The movie fragment: its number and each track's run. */
	memset(&head, 0, sizeof(head));
	movie = box_begin(&head, "moof");
	box = full_box_begin(&head, "mfhd", 0, 0);
	bytes_put32(&head, writer->sequence + 1U);
	box_end(&head, box);
	picture_offset_at = put_fragment_track(&head, picture, WRITER_PICTURE_ID);
	sound_offset_at = 0;
	if (sound->open_samples != 0U)
		sound_offset_at = put_fragment_track(&head, sound, WRITER_SOUND_ID);

	/* The movie fragment box is whole. */
	box_end(&head, movie);
	fragment_size = head.size;

	/* The head of the mdat, and each run's data offset from the movie fragment's start. */
	length = (uint64_t)picture->data.size + sound->data.size;
	if (length > UINT32_MAX - 8U) {
		free(head.data);
		return EFBIG;
	}

	/* The mdat's header and where each track's bytes lie. */
	bytes_put32(&head, (uint32_t)length + 8U);
	bytes_put(&head, "mdat", 4);
	bytes_patch32(&head, picture_offset_at, (uint32_t)fragment_size + 8U);
	if (sound->open_samples != 0U)
		bytes_patch32(&head, sound_offset_at, (uint32_t)(fragment_size + 8U + picture->data.size));

	/* A header that did not fit fails the fragment. */
	if (head.error != 0) {
		status = head.error;
		free(head.data);
		return status;
	}

	/* The boxes, the pictures' bytes, then the sound's. */
	at = writer->offset;
	status = writer->sink.write_at(writer->sink.context, at, head.data, head.size);
	at += head.size;
	free(head.data);
	if (status != 0)
		return status;

	/* The pictures' bytes. */
	status = writer->sink.write_at(writer->sink.context, at, picture->data.data, picture->data.size);
	if (status != 0)
		return status;

	/* Then the sound's. */
	at += picture->data.size;
	if (sound->data.size != 0U) {
		status = writer->sink.write_at(writer->sink.context, at, sound->data.data, sound->data.size);
		if (status != 0)
			return status;
	}

	/* Every write succeeded: the chunks, the file's end, and empty buffers for the next fragment. */
	picture->chunks[picture->chunk_count].offset = at - picture->data.size;
	picture->chunks[picture->chunk_count].samples = picture->open_samples;
	picture->chunk_count++;
	if (sound->open_samples != 0U) {
		sound->chunks[sound->chunk_count].offset = at;
		sound->chunks[sound->chunk_count].samples = sound->open_samples;
		sound->chunk_count++;
	}

	/* The end of the file, and the next fragment's number. */
	writer->offset = at + sound->data.size;
	writer->sequence++;
	sound->base += (uint64_t)sound->open_samples * WRITER_SOUND_SAMPLES;
	picture->open_samples = 0;
	sound->open_samples = 0;
	picture->data.size = 0;
	sound->data.size = 0;

	/* Succeeded: the file reads to here. */
	return 0;
}

/*
 * Writes the finish: the whole file's movie box, made durable, then the 16
 * bytes that make the free box the head of an mdat over all before it.
 */
static int
write_index(
	struct media_writer *writer)
{
	struct writer_bytes movie;
	struct writer_bytes head;
	uint64_t index;
	int status;

	/* The movie box of every sample. */
	memset(&movie, 0, sizeof(movie));
	put_movie(writer, &movie, 1);
	if (movie.error != 0) {
		status = movie.error;
		free(movie.data);
		return status;
	}

	/* One too large for readers is left out: the fragmented file stays. */
	if (movie.size > WRITER_MOOV_MAX) {
		free(movie.data);
		status = writer->sink.sync(writer->sink.context);
		return status;
	}

	/* Appended and durable before the head points past the fragments. */
	index = writer->offset;
	status = writer->sink.write_at(writer->sink.context, index, movie.data, movie.size);
	if (status == 0)
		status = writer->sink.sync(writer->sink.context);

	/* The file's end with it. */
	if (status == 0)
		writer->offset = index + movie.size;

	/* The movie box is in the file or not; its bytes go. */
	free(movie.data);
	if (status != 0)
		return status;

	/* The head of the mdat: size 1, its type, and its 64-bit length (8.1.1), in one write. */
	memset(&head, 0, sizeof(head));
	bytes_put32(&head, 1);
	bytes_put(&head, "mdat", 4);
	bytes_put64(&head, index - WRITER_HEAD_AT);
	if (head.error != 0) {
		status = head.error;
		free(head.data);
		return status;
	}

	/* The head, in one write. */
	status = writer->sink.write_at(writer->sink.context, WRITER_HEAD_AT, head.data, WRITER_HEAD_BYTES);
	free(head.data);
	if (status != 0)
		return status;

	/* Durable as an ordinary MP4. */
	status = writer->sink.sync(writer->sink.context);
	if (status != 0)
		return status;

	/* Succeeded: the file is finished. */
	return 0;
}
