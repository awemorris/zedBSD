/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reads a media file's container without FFmpeg: MP4 and MOV (ISO BMFF, also
 * fragmented), Matroska and WebM, MPEG-TS, Ogg, AVI, WAVE, FLAC and MP3.  It finds the tracks
 * and hands out their packets, the compressed frames, with their times, in
 * the order the file stores them; it does not decode.  The player chooses a
 * decoder from a track's codec and private data (the H.264 avcC, the AAC
 * AudioSpecificConfig and so on).
 *
 * A file is read with pread; the memory it takes grows with the number of
 * packets in an MP4's index, not with the file's size.  Times are in
 * microseconds from the start of the presentation.
 */

#ifndef MEDIAFILE_MEDIAFILE_H
#define MEDIAFILE_MEDIAFILE_H

#include <stddef.h>
#include <stdint.h>

/* The kinds of track. */
#define MEDIA_TRACK_OTHER		0U
#define MEDIA_TRACK_VIDEO		1U
#define MEDIA_TRACK_AUDIO		2U

/* The codecs a track can be known to carry. */
#define MEDIA_CODEC_UNKNOWN	0U
#define MEDIA_CODEC_H264		1U
#define MEDIA_CODEC_HEVC		2U
#define MEDIA_CODEC_AV1		3U
#define MEDIA_CODEC_VP9		4U
#define MEDIA_CODEC_VP8		5U
#define MEDIA_CODEC_MPEG4		6U
#define MEDIA_CODEC_AAC		7U
#define MEDIA_CODEC_OPUS		8U
#define MEDIA_CODEC_MP3		9U
#define MEDIA_CODEC_VORBIS		10U
#define MEDIA_CODEC_THEORA		11U
#define MEDIA_CODEC_MJPEG		12U
#define MEDIA_CODEC_PCM		13U
#define MEDIA_CODEC_FLAC		14U

/* The longest codec name a track keeps (an MP4 four-character code or a Matroska CodecID). */
#define MEDIA_CODEC_NAME_MAX	32U

/*
 * One track: its kind and codec (and the container's name for the codec), the
 * picture's size or the sound's rate and channels, the codec's private data
 * as the container holds it (an avcC, an esds's decoder-specific information,
 * a Matroska CodecPrivate; NULL when there is none), its length, how many
 * packets it has when the container says (an MP4's index; 0 when unknown),
 * and how many packets its index names that were left out because they lie
 * outside the file (a file cut short or a damaged index).
 */
struct media_track {
	unsigned kind;
	unsigned codec;
	char codec_name[MEDIA_CODEC_NAME_MAX];
	uint32_t width;
	uint32_t height;
	uint32_t sample_rate;
	uint32_t channels;
	const unsigned char *private_data;
	size_t private_size;
	int64_t duration_us;
	uint64_t packet_count;
	uint64_t dropped_count;

	/* Presentation metadata is optional; zero means unknown and decoder metadata takes precedence. */
	int64_t end_us;
	uint32_t aspect_num;
	uint32_t aspect_den;
	unsigned colour_matrix;
	int colour_present;
	int full_range;
	int decode_order_times;	/* No container composition times: assign this time sequence after picture reordering. */
	unsigned turn;	/* How many quarter turns clockwise the stored picture is turned to be shown (0 to 3); width, height and the aspect are the stored picture's. */
};

/*
 * One packet: its track's index, its presentation and decoding times, whether
 * a decoder can start at it, and its bytes, which stay valid until the
 * next media_file_read, media_file_seek or media_file_close.
 */
struct media_packet {
	unsigned track;
	int64_t pts_us;
	int64_t dts_us;
	int keyframe;
	const unsigned char *data;
	size_t size;
};

/*
 * A source of a file's bytes other than a file of the system (a page's media
 * read over the network): its reader of bytes at an offset (all of them; 0,
 * or ECANCELED when the reading was stopped, EIO when they cannot be had,
 * EINVAL past the end), the whole size, and the reader's context.  It is
 * called from the thread that reads the file.
 */
struct media_source {
	int (*read_at)(void *context, uint64_t offset, void *data, size_t size);
	uint64_t size;
	void *context;
};

struct media_file;

int media_file_open(const char *path, struct media_file **file);
int media_file_open_source(const struct media_source *source, struct media_file **file);
unsigned media_file_track_count(const struct media_file *file);
const struct media_track *media_file_track(const struct media_file *file, unsigned index);
int64_t media_file_duration_us(const struct media_file *file);
const char *media_file_format_name(const struct media_file *file);
uint64_t media_file_dropped(const struct media_file *file);
int media_file_read(struct media_file *file, struct media_packet *packet);
int media_file_seek(struct media_file *file, int64_t time_us);
void media_file_close(struct media_file *file);

/* Gives the size a track's picture is shown at: its own, its sides exchanged by a quarter turn or three. */
static inline void
media_track_shown_size(
	const struct media_track *track,
	uint32_t *width,
	uint32_t *height)
{
	/* The stored picture's sides, exchanged when it is turned on its side. */
	if ((track->turn & 1U) != 0U) {
		*width = track->height;
		*height = track->width;
	} else {
		*width = track->width;
		*height = track->height;
	}
}

#endif
