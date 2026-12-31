/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebM and MP4 bytes the container host tests build (webm-build.h).
 */

#include "tests/webm-build.h"

#include <stdlib.h>
#include <string.h>

static void webm_size(struct test_webm *webm);
static void webm_open_cluster(struct test_webm *webm, uint64_t time, int unknown);
static void webm_put_block(struct test_webm *webm, unsigned track, int relative, unsigned flags, const unsigned char *payload, size_t size);
static void webm_entry(const struct test_track *track, struct test_buffer *tracks);

/* Appends bytes. */
void
put_bytes(
	struct test_buffer *buffer,
	const void *data,
	size_t size)
{
	unsigned char *grown;

	/* Room, doubled. */
	if (buffer->length + size > buffer->room) {
		buffer->room = (buffer->length + size) * 2U + 64U;
		grown = realloc(buffer->data, buffer->room);
		if (grown == NULL)
			exit(2);

		/* Takes the larger room. */
		buffer->data = grown;
	}

	/* The bytes. */
	if (size != 0U)
		memcpy(buffer->data + buffer->length, data, size);

	/* Counts them. */
	buffer->length += size;
}

/* Appends one byte. */
void
put_byte(
	struct test_buffer *buffer,
	unsigned value)
{
	unsigned char byte;

	/* The byte. */
	byte = (unsigned char)value;
	put_bytes(buffer, &byte, 1U);
}

/* Appends a big-endian number of count bytes. */
void
put_number(
	struct test_buffer *buffer,
	uint64_t value,
	unsigned count)
{
	unsigned i;

	/* High byte first; a byte above the value's eight is zero. */
	for (i = 0; i < count; i++) {
		if (count - 1U - i >= 8U)
			put_byte(buffer, 0U);
		else
			put_byte(buffer, (unsigned)(value >> (8U * (count - 1U - i))) & 0xffU);
	}
}

/* Appends an EBML element: its ID, an eight-byte size and its data. */
void
put_element(
	struct test_buffer *buffer,
	uint32_t id,
	const void *data,
	size_t size)
{
	/* The ID as written, with no leading zero bytes. */
	if (id > 0xffffffU)
		put_number(buffer, id, 4U);
	else if (id > 0xffffU)
		put_number(buffer, id, 3U);
	else if (id > 0xffU)
		put_number(buffer, id, 2U);
	else
		put_number(buffer, id, 1U);

	/* The size, always eight bytes, and the data. */
	put_byte(buffer, 0x01U);
	put_number(buffer, size, 7U);
	put_bytes(buffer, data, size);
}

/* Appends an unsigned integer element of eight bytes. */
void
put_uint(
	struct test_buffer *buffer,
	uint32_t id,
	uint64_t value)
{
	struct test_buffer body;

	/* The value's bytes. */
	memset(&body, 0, sizeof(body));
	put_number(&body, value, 8U);
	put_element(buffer, id, body.data, body.length);
	buffer_free(&body);
}

/* Appends an MP4 box: its size, type and data. */
void
put_box(
	struct test_buffer *buffer,
	const char *type,
	const void *data,
	size_t size)
{
	/* The size with the header, the type and the payload. */
	put_number(buffer, size + 8U, 4U);
	put_bytes(buffer, type, 4U);
	put_bytes(buffer, data, size);
}

/* Lets a buffer's bytes go. */
void
buffer_free(
	struct test_buffer *buffer)
{
	/* The bytes, and the buffer is empty. */
	free(buffer->data);
	memset(buffer, 0, sizeof(*buffer));
}

/* Starts a WebM of no track and no cluster. */
void
webm_start(
	struct test_webm *webm)
{
	/* A millisecond a tick. */
	memset(webm, 0, sizeof(*webm));
	webm->scale = 1000000U;
}

/* Starts a cluster at a time (in ticks). */
void
webm_cluster(
	struct test_webm *webm,
	uint64_t time)
{
	/* One of a known size. */
	webm_open_cluster(webm, time, 0);
}

/* Starts a cluster of unknown size at a time (in ticks). */
void
webm_cluster_unknown(
	struct test_webm *webm,
	uint64_t time)
{
	/* One whose size is all ones. */
	webm_open_cluster(webm, time, 1);
}

/* Starts a cluster, of a known size (filled as the blocks come) or unknown. */
static void
webm_open_cluster(
	struct test_webm *webm,
	uint64_t time,
	int unknown)
{
	/* Where it starts, for its size and the cues. */
	webm->cluster_offset[webm->cluster_count] = webm->clusters.length;
	webm->cluster_time[webm->cluster_count] = time;
	webm->cluster_count++;
	webm->unknown_cluster = unknown;

	/* The ID and an eight-byte size, all ones for unknown, then the time. */
	put_number(&webm->clusters, ID_CLUSTER, 4U);
	put_byte(&webm->clusters, 0x01U);
	if (unknown)
		put_number(&webm->clusters, 0x00ffffffffffffffULL, 7U);
	else
		put_number(&webm->clusters, 0U, 7U);

	/* The cluster's time. */
	put_uint(&webm->clusters, ID_TIMECODE, time);
	webm_size(webm);
}

/* Writes the size of the cluster being built, when it has one. */
static void
webm_size(
	struct test_webm *webm)
{
	uint64_t size;
	size_t start;
	unsigned i;

	/* A cluster of unknown size keeps its ones. */
	if (webm->unknown_cluster)
		return;

	/* What follows the ID's four bytes and the size's eight. */
	start = (size_t)webm->cluster_offset[webm->cluster_count - 1U];
	size = webm->clusters.length - start - 12U;
	for (i = 0; i < 7U; i++)
		webm->clusters.data[start + 5U + i] = (unsigned char)(size >> (8U * (6U - i)));
}

/* Appends any element to the cluster being built. */
void
webm_child(
	struct test_webm *webm,
	uint32_t id,
	const void *data,
	size_t size)
{
	/* The element, and the cluster's size. */
	put_element(&webm->clusters, id, data, size);
	webm_size(webm);
}

/* Appends a SimpleBlock of a track, a keyframe. */
void
webm_block(
	struct test_webm *webm,
	unsigned track,
	int relative,
	unsigned flags,
	const unsigned char *payload,
	size_t size)
{
	/* With the keyframe flag. */
	webm_put_block(webm, track, relative, 0x80U | flags, payload, size);
}

/* Appends a SimpleBlock of a track that is not a keyframe. */
void
webm_delta(
	struct test_webm *webm,
	unsigned track,
	int relative,
	const unsigned char *payload,
	size_t size)
{
	/* Without a flag. */
	webm_put_block(webm, track, relative, 0U, payload, size);
}

/* Appends a SimpleBlock with the flags as given. */
static void
webm_put_block(
	struct test_webm *webm,
	unsigned track,
	int relative,
	unsigned flags,
	const unsigned char *payload,
	size_t size)
{
	struct test_buffer body;

	/* The track number, the time, the flags and the frames. */
	memset(&body, 0, sizeof(body));
	put_byte(&body, 0x80U | track);
	put_number(&body, (uint64_t)(uint16_t)relative, 2U);
	put_byte(&body, flags);
	put_bytes(&body, payload, size);
	webm_child(webm, ID_SIMPLE, body.data, body.length);
	buffer_free(&body);
}

/*
 * Appends a BlockGroup of one Block: its BlockDuration in ticks (none when
 * negative) and a ReferenceBlock when the block is not a keyframe.
 */
void
webm_group(
	struct test_webm *webm,
	unsigned track,
	int relative,
	const unsigned char *payload,
	size_t size,
	int64_t duration,
	int referenced)
{
	struct test_buffer body;
	struct test_buffer group;

	/* The Block: the track, the time, no flags and the frame. */
	memset(&body, 0, sizeof(body));
	memset(&group, 0, sizeof(group));
	put_byte(&body, 0x80U | track);
	put_number(&body, (uint64_t)(uint16_t)relative, 2U);
	put_byte(&body, 0U);
	put_bytes(&body, payload, size);
	put_element(&group, ID_BLOCK, body.data, body.length);

	/* Its duration and reference. */
	if (duration >= 0)
		put_uint(&group, ID_BLOCKDURATION, (uint64_t)duration);

	/* A reference makes it no keyframe. */
	if (referenced)
		put_uint(&group, ID_REFERENCE, 1U);

	/* Appends the group to the cluster. */
	webm_child(webm, ID_BLOCKGROUP, group.data, group.length);
	buffer_free(&body);
	buffer_free(&group);
}

/* Appends a block of one Opus packet: its TOC byte and one byte. */
void
webm_frame(
	struct test_webm *webm,
	unsigned track,
	int relative,
	unsigned toc)
{
	unsigned char payload[2];

	/* The TOC byte and a byte of data. */
	payload[0] = (unsigned char)toc;
	payload[1] = 0;
	webm_block(webm, track, relative, LACE_NONE, payload, 2U);
}

/* Appends a laced block of Opus packets, each two bytes long. */
void
webm_laced(
	struct test_webm *webm,
	int relative,
	unsigned lacing,
	const unsigned char *tocs,
	size_t count)
{
	struct test_buffer body;
	size_t i;

	/* The count less one, then the sizes of all frames but the last (2 bytes each). */
	memset(&body, 0, sizeof(body));
	put_byte(&body, (unsigned)count - 1U);
	if (lacing == LACE_XIPH) {
		for (i = 0; i + 1U < count; i++)
			put_byte(&body, 2U);
	}

	/* EBML lacing: the first size, then differences of 0 (biased by 63). */
	if (lacing == LACE_EBML) {
		put_byte(&body, 0x82U);
		for (i = 1; i + 1U < count; i++)
			put_byte(&body, 0x80U | 63U);
	}

	/* The frames. */
	for (i = 0; i < count; i++) {
		put_byte(&body, tocs[i]);
		put_byte(&body, 0U);
	}

	/* The block. */
	webm_block(webm, 1U, relative, lacing, body.data, body.length);
	buffer_free(&body);
}

/* Appends one track entry. */
static void
webm_entry(
	const struct test_track *track,
	struct test_buffer *tracks)
{
	static const unsigned char head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0, 0, 0 };
	struct test_buffer body;
	struct test_buffer video;
	struct test_buffer colour;
	struct test_buffer encoding;
	uint64_t bits;
	unsigned width;
	unsigned height;

	/* The number, kind and codec. */
	memset(&body, 0, sizeof(body));
	put_uint(&body, ID_NUMBER, track->number);
	put_uint(&body, ID_TYPE, track->type);
	put_element(&body, ID_CODEC, track->codec, strlen(track->codec));
	if (track->type == 2U)
		put_element(&body, ID_PRIVATE, head, sizeof(head));

	/* The times' settings. */
	if (track->delay_ns != 0U)
		put_uint(&body, ID_DELAY, track->delay_ns);

	/* How much the decoder needs after a jump. */
	if (track->preroll_ns != 0U)
		put_uint(&body, ID_PREROLL, track->preroll_ns);

	/* A frame's length. */
	if (track->default_ns != 0U)
		put_uint(&body, ID_DEFAULT, track->default_ns);

	/* A content encoding (compression or encryption). */
	if (track->encoded) {
		memset(&encoding, 0, sizeof(encoding));
		put_element(&encoding, ID_ENCODING, "", 0U);
		put_element(&body, ID_ENCODINGS, encoding.data, encoding.length);
		buffer_free(&encoding);
	}

	/* A sound track's rate and channels. */
	if (track->channels != 0U) {
		memset(&video, 0, sizeof(video));
		memcpy(&bits, &track->rate, sizeof(bits));
		put_uint(&video, ID_RATE, bits);
		put_uint(&video, ID_CHANNELS, track->channels);
		put_element(&body, ID_AUDIO, video.data, video.length);
		buffer_free(&video);
	}

	/* A video track's size and colour. */
	if (track->type == 1U) {
		memset(&video, 0, sizeof(video));
		memset(&colour, 0, sizeof(colour));
		width = track->width;
		height = track->height;
		if (width == 0U || height == 0U) {
			width = 64U;
			height = 64U;
		}
		put_uint(&video, ID_WIDTH, width);
		put_uint(&video, ID_HEIGHT, height);
		if (track->has_matrix)
			put_uint(&colour, ID_MATRIX, track->matrix);

		/* The range. */
		if (track->has_range)
			put_uint(&colour, ID_RANGE, track->range);

		/* The colour, within the video settings. */
		put_element(&video, ID_COLOUR, colour.data, colour.length);
		put_element(&body, ID_VIDEO, video.data, video.length);
		buffer_free(&video);
		buffer_free(&colour);
	}

	/* The entry. */
	put_element(tracks, ID_ENTRY, body.data, body.length);
	buffer_free(&body);
}

/* Puts the whole file together: header, info, tracks, cues and clusters. */
void
webm_build(
	const struct test_webm *webm,
	struct test_buffer *file)
{
	struct test_buffer header;
	struct test_buffer info;
	struct test_buffer tracks;
	struct test_buffer cues;
	struct test_buffer segment;
	struct test_buffer head;
	struct test_buffer point;
	struct test_buffer positions;
	uint64_t clusters_at;
	uint64_t bits;
	size_t i;
	unsigned t;
	int pass;

	/* The EBML header. */
	memset(&header, 0, sizeof(header));
	memset(&info, 0, sizeof(info));
	memset(&tracks, 0, sizeof(tracks));
	memset(&cues, 0, sizeof(cues));
	memset(&segment, 0, sizeof(segment));
	memset(&head, 0, sizeof(head));
	put_element(&header, ID_DOCTYPE, "webm", 4U);
	put_element(file, ID_EBML, header.data, header.length);

	/* The tick's length and the duration, when one is given. */
	put_uint(&info, ID_SCALE, webm->scale);
	if (webm->duration > 0.0) {
		memcpy(&bits, &webm->duration, sizeof(bits));
		put_uint(&info, ID_DURATION, bits);
	}

	/* The Info, complete. */
	put_element(&head, ID_INFO, info.data, info.length);

	/* The tracks. */
	for (t = 0; t < webm->track_count; t++)
		webm_entry(&webm->tracks[t], &tracks);

	/* The Tracks, complete. */
	put_element(&head, ID_TRACKS, tracks.data, tracks.length);

	/* The cues: their length does not depend on the offsets, so a first pass finds it. */
	clusters_at = 0;
	for (pass = 0; webm->cues && pass < 2; pass++) {
		buffer_free(&cues);
		for (i = 0; i < webm->cluster_count; i++) {
			memset(&point, 0, sizeof(point));
			memset(&positions, 0, sizeof(positions));
			put_uint(&point, ID_CUETIME, webm->cluster_time[i]);
			put_uint(&positions, ID_CUETRACK, 1U);
			put_uint(&positions, ID_CUECLUSTER, clusters_at + webm->cluster_offset[i]);
			put_element(&point, ID_CUEPOSITIONS, positions.data, positions.length);
			put_element(&cues, ID_CUEPOINT, point.data, point.length);
			buffer_free(&point);
			buffer_free(&positions);
		}

		/* Where the clusters start in the segment's data: after info, tracks and the cues element. */
		clusters_at = head.length + cues.length + 4U + 8U;
	}

	/* The segment: info, tracks, cues and the clusters. */
	put_bytes(&segment, head.data, head.length);
	if (webm->cues)
		put_element(&segment, ID_CUES, cues.data, cues.length);

	/* The clusters. */
	put_bytes(&segment, webm->clusters.data, webm->clusters.length);
	if (webm->unknown_segment) {
		put_number(file, ID_SEGMENT, 4U);
		put_byte(file, 0x01U);
		put_number(file, 0x00ffffffffffffffULL, 7U);
		put_bytes(file, segment.data, segment.length);
	} else {
		put_element(file, ID_SEGMENT, segment.data, segment.length);
	}

	/* The pieces. */
	buffer_free(&header);
	buffer_free(&info);
	buffer_free(&tracks);
	buffer_free(&cues);
	buffer_free(&segment);
	buffer_free(&head);
}

/* Lets a WebM's bytes go. */
void
webm_free(
	struct test_webm *webm)
{
	/* The clusters. */
	buffer_free(&webm->clusters);
}

/* Adds an Opus sound track, number 1. */
void
opus_track(
	struct test_webm *webm,
	uint64_t delay_ns,
	uint64_t preroll_ns,
	uint64_t default_ns)
{
	struct test_track *track;

	/* The next slot. */
	track = &webm->tracks[webm->track_count];
	track->number = 1U;
	track->type = 2U;
	track->codec = "A_OPUS";
	track->delay_ns = delay_ns;
	track->preroll_ns = preroll_ns;
	track->default_ns = default_ns;
	webm->track_count++;
}

/* Adds a VP9 video track of a size, with a frame's length (0 none). */
void
vp9_track(
	struct test_webm *webm,
	unsigned number,
	unsigned width,
	unsigned height,
	uint64_t default_ns)
{
	struct test_track *track;

	/* The next slot. */
	track = &webm->tracks[webm->track_count];
	track->number = number;
	track->type = 1U;
	track->codec = "V_VP9";
	track->width = width;
	track->height = height;
	track->default_ns = default_ns;
	webm->track_count++;
}
