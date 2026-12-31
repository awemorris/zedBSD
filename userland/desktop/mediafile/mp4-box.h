/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The reading of ISO base media file format boxes that the whole-file MP4
 * reader (mp4.c) and the push parser of fragmented MP4 (fragments.c)
 * share: a box's header and its children inside a buffer, a track's media
 * header and first sample entry (the codec, the picture's size or the
 * sound's format, and the codec's configuration), a track's ID and turn, a
 * track extends box's defaults, and the fields of a track fragment's header,
 * decode time and runs.
 *
 * Every function reads only within the bytes it is given, whatever they
 * hold: a box whose size runs past them is refused (EINVAL), never read
 * past.  Numbers are big-endian (mf_be16, mf_be32, mf_be64 of
 * mediafile-private.h).  Nothing here allocates but mf_mp4_sample_entry,
 * which keeps the codec's configuration in the track (mf_keep_private).
 *
 * Private to mediafile: not part of mediafile.h.
 */

#ifndef MEDIAFILE_MP4_BOX_H
#define MEDIAFILE_MP4_BOX_H

#include "mediafile.h"

#include <stddef.h>
#include <stdint.h>

/*
 * The fields a track fragment header (tfhd) holds, by its tf_flags.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.7.1 (tf_flags).
 */
#define MF_TFHD_BASE_OFFSET	0x000001U	/* base-data-offset-present */
#define MF_TFHD_DESCRIPTION	0x000002U	/* sample-description-index-present */
#define MF_TFHD_DURATION	0x000008U	/* default-sample-duration-present */
#define MF_TFHD_SIZE		0x000010U	/* default-sample-size-present */
#define MF_TFHD_FLAGS		0x000020U	/* default-sample-flags-present */
#define MF_TFHD_EMPTY		0x010000U	/* duration-is-empty */
#define MF_TFHD_BASE_IS_MOOF	0x020000U	/* default-base-is-moof */

/*
 * The fields a track run (trun) holds, by its tr_flags.
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.8.1 (tr_flags).
 */
#define MF_TRUN_DATA_OFFSET	0x000001U	/* data-offset-present */
#define MF_TRUN_FIRST_FLAGS	0x000004U	/* first-sample-flags-present */
#define MF_TRUN_DURATION	0x000100U	/* sample-duration-present */
#define MF_TRUN_SIZE		0x000200U	/* sample-size-present */
#define MF_TRUN_FLAGS		0x000400U	/* sample-flags-present */
#define MF_TRUN_CTS		0x000800U	/* sample-composition-time-offsets-present */

/*
 * A sample's flags: set when a decoder cannot start at the sample
 * (sample_is_non_sync_sample).
 *
 * Values referenced: ISO/IEC 14496-12:2015, 8.8.3.1 (the sample flags'
 * layout: bit 16).
 */
#define MF_SAMPLE_NON_SYNC	0x00010000U

/*
 * One box inside a buffer: its four-character type, and its payload (the
 * bytes after its header) with the payload's length.  The payload points
 * into the buffer the box was read from and lives as long as it does.
 */
struct mf_box {
	char type[4];
	const unsigned char *payload;
	size_t size;
};

/*
 * What a track fragment header (tfhd) says: its tf_flags (the low 24
 * bits), the track it names, and each optional field, valid only when its
 * MF_TFHD_* flag is set in flags (0 otherwise).
 */
struct mf_tfhd {
	uint32_t flags;
	uint32_t track_id;
	uint64_t base_offset;
	uint32_t description;
	uint32_t duration;
	uint32_t size;
	uint32_t sample_flags;
};

/*
 * What a track run (trun) says before its samples: its tr_flags (the low
 * 24 bits), its version (1 makes the composition offsets signed; version
 * 0 offsets are read as signed too, as writers use both so), the number
 * of samples, the data offset (signed, from the base data offset; valid
 * when MF_TRUN_DATA_OFFSET is set), the first sample's flags (valid when
 * MF_TRUN_FIRST_FLAGS is set), and where the per-sample records start in
 * the box's payload with the bytes each takes (4 for each of the
 * duration, size, flags and composition offset flags that are set).
 */
struct mf_trun {
	uint32_t flags;
	unsigned version;
	uint32_t count;
	int32_t data_offset;
	uint32_t first_flags;
	const unsigned char *records;
	size_t record_size;
};

/*
 * One sample of a run, with the fragment's defaults applied where the
 * run gives none: its duration (in the track's timescale), its size in
 * bytes, its sample flags (MF_SAMPLE_NON_SYNC), and its composition
 * offset (signed, in the track's timescale).
 */
struct mf_trun_sample {
	uint32_t duration;
	uint32_t size;
	uint32_t flags;
	int32_t composition;
};

/*
 * Reads the box header at the start of some bytes: its type, the header's
 * length (8, or 16 for a 64-bit size) and the whole box's length (header
 * and payload; a size of 0, "to the end", is reported as 0 for the caller
 * to resolve).
 *
 * The bytes may be any prefix of a stream (the push parser reads headers
 * before the rest has come).  Returns 0, ENODATA when length is too short
 * for the header (fewer than 8 bytes, or fewer than 16 for a 64-bit
 * size), or EINVAL for a size smaller than the header (other than 0).
 * Nothing is written on an error.  data may be NULL only when length is 0.
 *
 * Spec: ISO/IEC 14496-12:2015, 4.2 (Box: size, largesize, type).
 * Untrusted input: reads at most 16 bytes, and only within length.
 */
int mf_box_header(const unsigned char *data, size_t length, char type[4], uint64_t *header_size, uint64_t *box_size);

/*
 * Reads the box at *offset of a buffer and moves *offset past it.  A size
 * of 0 runs to the end of the buffer.
 *
 * Returns 0 with the box, ENODATA at the end of the buffer (fewer than 8
 * bytes left: trailing bytes too few for a header are ignored), or EINVAL
 * for a box that does not fit in what is left; *offset and *box are not
 * changed on an error.  *offset must be at most size.
 *
 * Spec: ISO/IEC 14496-12:2015, 4.2.
 * Untrusted input: never reads at or past data + size.
 */
int mf_box_next(const unsigned char *data, size_t size, size_t *offset, struct mf_box *box);

/*
 * Finds the first child of a type among the boxes of a payload.  Returns
 * 0 with the box, ENODATA when there is none, or EINVAL when a damaged
 * child comes before one is found.
 *
 * Untrusted input: as mf_box_next.
 */
int mf_box_find(const unsigned char *data, size_t size, const char *type, struct mf_box *box);

/*
 * Reads a media box (mdia): the media header's timescale and length
 * (mdhd, versions 0 and 1) into *timescale and info->duration_us (left
 * as it was when the length is unknown: all ones), and the handler's kind
 * (hdlr: "vide" sets info->kind to MEDIA_TRACK_VIDEO, "soun" to
 * MEDIA_TRACK_AUDIO, another leaves it).
 *
 * Returns 0, or EINVAL when the media header is missing, too short for
 * its version, or has a timescale of 0.  A missing or short handler is
 * not an error (the kind is left).
 *
 * Spec: ISO/IEC 14496-12:2015, 8.4.2 (mdhd), 8.4.3 (hdlr).
 * Untrusted input: reads only within the box.
 */
int mf_mp4_media_header(const struct mf_box *mdia, uint32_t *timescale, struct media_track *info);

/*
 * Reads the first entry of a sample table's (stbl) sample description
 * (stsd) into a track whose kind is already known: the codec's name (the
 * entry's type, mf_set_codec_name) and codec (MEDIA_CODEC_*; an esds can
 * refine it), then for a video track the picture's size, the pixel aspect
 * (pasp), the colour (colr nclx or nclc, else a vpcC's) and the codec's
 * configuration (avcC, hvcC, av1C, vpcC kept whole, or an esds's
 * decoder-specific information), and for a sound track the channels and rate
 * (sound sample entry versions 0, 1 and 2) and the configuration (an esds's
 * decoder-specific information, or a dOps as an OpusHead).  The
 * configuration is copied into the track (mf_keep_private): the caller frees
 * info->private_data.
 *
 * An encrypted entry ("encv", "enca") is read like any other: its codec
 * stays MEDIA_CODEC_UNKNOWN, which the caller refuses.  An Opus track whose
 * dOps no OpusHead can be made of has MEDIA_CODEC_UNKNOWN too.
 *
 * Returns 0 (also when there is no description or the entry is too short:
 * the track then has only what was found), ENOMEM, or EINVAL for a
 * configuration larger than MF_PRIVATE_MAX.
 *
 * Spec: ISO/IEC 14496-12:2015, 8.5.2 (stsd), 12.1.3 (VisualSampleEntry),
 * 12.2.3 (AudioSampleEntry), 12.1.4 (pasp), 12.1.5 (colr); ISO/IEC
 * 14496-15 (avcC, hvcC); ISO/IEC 14496-14 and 14496-1 7.2.6 (esds and its
 * descriptors); Encapsulation of Opus in ISO Base Media File Format, 4.3.2
 * (dOps) and RFC 7845, 5.1 (OpusHead); VP Codec ISO Media File Format
 * Binding (vpcC).
 * Untrusted input: reads only within the box; a descriptor whose length
 * runs past it ends the reading.
 */
int mf_mp4_sample_entry(const struct mf_box *stbl, struct media_track *info);

/*
 * Reads a track box's (trak) track ID from its header (tkhd, versions 0
 * and 1).  Returns 0 with *id, or ENOENT when there is no header or it is
 * too short (*id is then 0, which no fragment names).
 *
 * Spec: ISO/IEC 14496-12:2015, 8.3.2.
 */
int mf_mp4_track_id(const struct mf_box *trak, uint32_t *id);

/*
 * Reads how a track's picture is turned from its header's matrix (tkhd,
 * versions 0 and 1): 0 to 3 quarter turns clockwise.  Only the matrices of
 * exactly these turns count, whatever their translation; any other matrix, a
 * missing header, one too short or of another version gives 0.
 *
 * Spec: ISO/IEC 14496-12:2015, 8.3.2 (tkhd), 6.2.2 (the matrix).
 * Untrusted input: reads only within the box.
 */
unsigned mf_mp4_track_turn(const struct mf_box *trak);

/*
 * Reads a track's edit list (its edts and elst; ISO/IEC 14496-12:2015
 * 8.6.5, 8.6.6): the shift of its presentation times in the track's
 * timescale (the media time of the first edit that is not empty, less
 * the length of the empty edits before it, from the movie's timescale)
 * and the end of its presentation (microseconds: the empty edits'
 * length plus that edit's segment duration).  Returns 1 with both
 * written, or 0 with neither for a track without an edit list, with a
 * damaged one or with only empty edits.
 * Untrusted input: reads only within trak's payload; always returns.
 */
int mf_mp4_edit_shift(const struct mf_box *trak, uint32_t movie_timescale, uint32_t track_timescale, int64_t *shift, int64_t *end_us);

/*
 * Reads a track extends box (trex): the track it is for and the defaults
 * of its fragments' samples (duration, size, flags; the sample
 * description index is not kept, the first entry is used).  Returns 0, or
 * EINVAL when the box is shorter than its 24 bytes.
 *
 * Spec: ISO/IEC 14496-12:2015, 8.8.3.
 */
int mf_mp4_trex(const struct mf_box *trex, uint32_t *track_id, uint32_t *duration, uint32_t *size, uint32_t *flags);

/*
 * Reads a track fragment header (tfhd): its flags, the track and each
 * optional field the flags announce, in their order.  Returns 0, or
 * EINVAL when the box is shorter than its version, flags, track ID and
 * the fields its flags announce (*tfhd is then undefined).
 *
 * Spec: ISO/IEC 14496-12:2015, 8.8.7.
 */
int mf_mp4_tfhd(const struct mf_box *tfhd, struct mf_tfhd *result);

/*
 * Reads a track fragment decode time (tfdt): the decode time of the
 * fragment's first sample, 64 bits in version 1 and 32 in version 0,
 * kept within INT64_MAX (the top bit of a 64-bit time is cleared).
 * Returns 0, or EINVAL for a box too short for its version or of another
 * version.
 *
 * Spec: ISO/IEC 14496-12:2015, 8.8.12.
 */
int mf_mp4_tfdt(const struct mf_box *tfdt, uint64_t *time);

/*
 * Reads a track run's (trun) own fields and finds its per-sample
 * records.  Returns 0, or EINVAL when the box is shorter than its fields,
 * or than count records of record_size bytes (the product is computed in
 * 64 bits, so a huge count cannot wrap), or when count is above
 * MF_TRUN_SAMPLES_MAX.
 *
 * Spec: ISO/IEC 14496-12:2015, 8.8.8.
 * Untrusted input: every record mf_mp4_trun_sample later reads lies
 * within the box once this returned 0.
 */
int mf_mp4_trun(const struct mf_box *trun, struct mf_trun *result);

/* The most samples one run may hold (a day of 120 fps video is about 10 million). */
#define MF_TRUN_SAMPLES_MAX	(16U * 1024U * 1024U)

/*
 * Reads sample index of a run that mf_mp4_trun read, with the defaults
 * for the fields the run does not hold: the duration, size and flags the
 * fragment gives (its tfhd's, else its track's trex), the first sample's
 * own flags when the run gives them, and a composition offset of 0.
 *
 * Preconditions: mf_mp4_trun returned 0 for run, and index < run->count.
 * Spec: ISO/IEC 14496-12:2015, 8.8.8 (the sample's fields in order:
 * duration, size, flags, composition offset).
 */
void mf_mp4_trun_sample(const struct mf_trun *run, uint32_t index, uint32_t default_duration, uint32_t default_size, uint32_t default_flags, struct mf_trun_sample *sample);

#endif
