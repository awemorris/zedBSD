/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Writes an MP4 file of H.264 pictures and AAC-LC sound as they are made.
 *
 * The file starts as a fragmented MP4: a movie box without samples, then a
 * movie fragment (moof) and its bytes (mdat) about every two seconds, so
 * that a file cut anywhere (the program or the power gone) still plays up to
 * its last complete fragment.  media_writer_finish appends the movie box of
 * the whole file and turns the file into an ordinary MP4 with one write of
 * 16 bytes near its head.
 *
 * The writer does not open a file: it hands the bytes to the caller's sink,
 * which writes them where it likes and makes them durable.  The caller takes
 * the H.264 pictures from an encoder with 4-byte lengths
 * (MEDIA_ENCODER_LENGTH_PREFIXED), and their avcC from
 * media_encoder_codec_data (MEDIA_CODEC_DATA_AVCC).
 *
 * One writer is used by one thread at a time.  Once a write, a sync or an
 * allocation fails, every later call answers the same error: the file ends
 * at media_writer_size, and only media_writer_close remains.
 *
 * Internal to the desktop's programs; not a part of any SDK.
 */

#ifndef MEDIAFILE_MP4_WRITE_H
#define MEDIAFILE_MP4_WRITE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Where the bytes of a file being written go.  write_at writes size bytes at
 * offset (all of them, or an errno value); sync returns once everything
 * written so far would survive a loss of power.  Both are called by the
 * thread that calls the writer.
 */
struct media_writer_sink {
	int (*write_at)(void *context, uint64_t offset, const void *data, size_t size);
	int (*sync)(void *context);
	void *context;
};

/*
 * What a file holds: the H.264 pictures' size and avcC, and the AAC-LC sound
 * (channels 0: the file has no sound) with its rate, its
 * AudioSpecificConfig, its bit rate and the samples the encoder delays it by
 * (left out of what is heard).  created is the time of the recording in
 * seconds since 1970 (0: unknown).  The bytes are copied by
 * media_writer_open.
 */
struct media_writer_config {
	uint32_t width;
	uint32_t height;
	const uint8_t *avcc;
	size_t avcc_size;
	uint32_t channels;
	uint32_t sample_rate;
	const uint8_t *sound_config;
	size_t sound_config_size;
	uint32_t sound_bitrate;
	uint32_t sound_delay;
	int64_t created;
};

/* One file being written. */
struct media_writer;

/*
 * Starts a file: writes its head (the file type, the movie box without
 * samples) to the sink.  Returns 0 and *writer; EINVAL for a size of 0 or
 * above 65535, an avcC shorter than 7 or longer than 1024 bytes, more than
 * two channels, sound without a rate or with an AudioSpecificConfig of other
 * than 1 to 64 bytes; ENOMEM; the sink's error.
 */
int media_writer_open(const struct media_writer_sink *sink, const struct media_writer_config *config, struct media_writer **writer);

/*
 * Adds a picture shown at time_us, key when a decoder can start at it: size
 * bytes (1 to 64 MiB) of NAL units, each after its 4-byte length.  The first
 * picture is at time 0 and a key; each later one is after the one before.
 * The pictures are written with the sound received so far once a fragment
 * is full.  Returns 0; EINVAL; ENOMEM; the sink's error.
 */
int media_writer_picture(struct media_writer *writer, const void *data, size_t size, int64_t time_us, int key);

/*
 * Adds one AAC access unit (1024 samples, the first at time 0; the caller
 * fills gaps with silent units).  Returns 0; EINVAL (also for a file without
 * sound); ENOMEM; the sink's error.
 */
int media_writer_sound(struct media_writer *writer, const void *data, size_t size);

/*
 * Ends the file, the last picture lasting until end_us (1/30 s when end_us
 * is not after it): writes what is left, the movie box of the whole file, and
 * the 16 bytes that make it an ordinary MP4.  Returns 0 (every later picture,
 * sound and finish answers EINVAL); ENODATA when there is no picture
 * (nothing is added); EINVAL; ENOMEM; the sink's error.  A file whose movie
 * box would exceed 64 MiB stays fragmented, and 0 is returned.
 */
int media_writer_finish(struct media_writer *writer, int64_t end_us);

/*
 * The end of the last complete fragment (after a finish, the whole file): a
 * file cut there after an error reads.  Once the movie box of the whole file
 * is durable, it is the whole file even when the last writes fail.
 */
uint64_t media_writer_size(const struct media_writer *writer);

/* Frees a writer (NULL is ignored); writes nothing. */
void media_writer_close(struct media_writer *writer);

#endif
