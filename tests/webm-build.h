/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The WebM and MP4 bytes the container host tests build: an appending
 * buffer, EBML elements and MP4 boxes, and a WebM of tracks and clusters.
 */

#ifndef TESTS_WEBM_BUILD_H
#define TESTS_WEBM_BUILD_H

#include <stddef.h>
#include <stdint.h>

/* The most packets a built or made file has, and so the most clusters. */
#define TEST_PACKETS		2048U

/* The EBML IDs the test writes. */
#define ID_EBML			0x1a45dfa3U
#define ID_DOCTYPE		0x4282U
#define ID_SEGMENT		0x18538067U
#define ID_INFO			0x1549a966U
#define ID_SCALE		0x2ad7b1U
#define ID_DURATION		0x4489U
#define ID_TRACKS		0x1654ae6bU
#define ID_ENTRY		0xaeU
#define ID_NUMBER		0xd7U
#define ID_TYPE			0x83U
#define ID_CODEC		0x86U
#define ID_PRIVATE		0x63a2U
#define ID_DELAY		0x56aaU
#define ID_PREROLL		0x56bbU
#define ID_DEFAULT		0x23e383U
#define ID_ENCODINGS		0x6d80U
#define ID_ENCODING		0x6240U
#define ID_VIDEO		0xe0U
#define ID_WIDTH		0xb0U
#define ID_HEIGHT		0xbaU
#define ID_COLOUR		0x55b0U
#define ID_MATRIX		0x55b1U
#define ID_RANGE		0x55b9U
#define ID_CUES			0x1c53bb6bU
#define ID_CUEPOINT		0xbbU
#define ID_CUETIME		0xb3U
#define ID_CUEPOSITIONS		0xb7U
#define ID_CUETRACK		0xf7U
#define ID_CUECLUSTER		0xf1U
#define ID_CLUSTER		0x1f43b675U
#define ID_TIMECODE		0xe7U
#define ID_SIMPLE		0xa3U
#define ID_BLOCKGROUP		0xa0U
#define ID_BLOCK		0xa1U
#define ID_BLOCKDURATION	0x9bU
#define ID_REFERENCE		0xfbU
#define ID_AUDIO		0xe1U
#define ID_RATE			0xb5U
#define ID_CHANNELS		0x9fU
#define ID_SEEKHEAD		0x114d9b74U
#define ID_CHAPTERS		0x1043a770U
#define ID_TAGS			0x1254c367U
#define ID_ATTACHMENTS		0x1941a469U
#define ID_VOID			0xecU

/* The lacings of a block's flags. */
#define LACE_NONE		0x00U
#define LACE_XIPH		0x02U
#define LACE_EBML		0x06U

/* Bytes being built. */
struct test_buffer {
	unsigned char *data;
	size_t length;
	size_t room;
};

/* What one track of a built WebM says. */
struct test_track {
	unsigned number;
	unsigned type;
	const char *codec;
	uint64_t delay_ns;
	uint64_t preroll_ns;
	uint64_t default_ns;
	int encoded;
	int has_matrix;
	unsigned matrix;
	int has_range;
	unsigned range;
	unsigned channels;	/* 0 for no Audio element */
	double rate;		/* the SamplingFrequency, written when channels is set */
	unsigned width;		/* a video track's size; 0 for the 64 by 64 of the others */
	unsigned height;
};

/* What a built WebM is made of. */
struct test_webm {
	struct test_track tracks[6];
	unsigned track_count;
	uint64_t scale;
	double duration;
	int cues;
	struct test_buffer clusters;
	uint64_t cluster_offset[TEST_PACKETS];
	uint64_t cluster_time[TEST_PACKETS];
	size_t cluster_count;
	int unknown_cluster;	/* the cluster being built has no size */
	int unknown_segment;	/* the Segment is written without a size */
};

void put_bytes(struct test_buffer *buffer, const void *data, size_t size);
void put_byte(struct test_buffer *buffer, unsigned value);
void put_number(struct test_buffer *buffer, uint64_t value, unsigned count);
void put_element(struct test_buffer *buffer, uint32_t id, const void *data, size_t size);
void put_uint(struct test_buffer *buffer, uint32_t id, uint64_t value);
void put_box(struct test_buffer *buffer, const char *type, const void *data, size_t size);
void buffer_free(struct test_buffer *buffer);
void webm_start(struct test_webm *webm);
void webm_cluster(struct test_webm *webm, uint64_t time);
void webm_block(struct test_webm *webm, unsigned track, int relative, unsigned flags, const unsigned char *payload, size_t size);
void webm_frame(struct test_webm *webm, unsigned track, int relative, unsigned toc);
void webm_cluster_unknown(struct test_webm *webm, uint64_t time);
void webm_delta(struct test_webm *webm, unsigned track, int relative, const unsigned char *payload, size_t size);
void webm_group(struct test_webm *webm, unsigned track, int relative, const unsigned char *payload, size_t size, int64_t duration, int referenced);
void webm_child(struct test_webm *webm, uint32_t id, const void *data, size_t size);
void webm_laced(struct test_webm *webm, int relative, unsigned lacing, const unsigned char *tocs, size_t count);
void webm_build(const struct test_webm *webm, struct test_buffer *file);
void webm_free(struct test_webm *webm);
void opus_track(struct test_webm *webm, uint64_t delay_ns, uint64_t preroll_ns, uint64_t default_ns);
void vp9_track(struct test_webm *webm, unsigned number, unsigned width, unsigned height, uint64_t default_ns);

#endif
