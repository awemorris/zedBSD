/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what the WebM and MP4 readers say of Opus and VP9
 * (tests/webm-opus-reader-host-test.sh makes ffmpeg's files and ffprobe's
 * times of their packets in the folder named on the command line).  The test
 * builds its own WebM and MP4 bytes for the codec delay, the seek pre-roll,
 * the laced blocks, the colour numbers, the refused tracks, the Opus header
 * and the times at the ends of 64 bits, then damages and cuts them.  Every
 * expected number is worked out from RFC 9559, RFC 7845 and RFC 6716's
 * table-of-contents byte.
 */

#include "userland/desktop/mediafile/mediafile-private.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The most packets a built or made file has. */
#define TEST_PACKETS		2048U

/* The damaged and cut files tried. */
#define TEST_CASES		2000U

/* The largest file the test loads or builds. */
#define TEST_FILE_MAX		(4U * 1024U * 1024U)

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

/* A file held in memory and read as a source. */
struct test_memory {
	const unsigned char *data;
	size_t size;
};

/* The times of a file's packets of one track, in the order read. */
struct test_times {
	int64_t pts[TEST_PACKETS];
	size_t count;
	int error;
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
};

/* What a built WebM is made of. */
struct test_webm {
	struct test_track tracks[2];
	unsigned track_count;
	uint64_t scale;
	double duration;
	int cues;
	struct test_buffer clusters;
	uint64_t cluster_offset[TEST_PACKETS];
	uint64_t cluster_time[TEST_PACKETS];
	size_t cluster_count;
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The state of the random numbers, the same on every run. */
static uint32_t test_seed = 20261231U;

static void test_check(int ok, const char *what, long long got, long long want);
static uint32_t test_random(void);
static void put_bytes(struct test_buffer *buffer, const void *data, size_t size);
static void put_byte(struct test_buffer *buffer, unsigned value);
static void put_number(struct test_buffer *buffer, uint64_t value, unsigned count);
static void put_element(struct test_buffer *buffer, uint32_t id, const void *data, size_t size);
static void put_uint(struct test_buffer *buffer, uint32_t id, uint64_t value);
static void put_box(struct test_buffer *buffer, const char *type, const void *data, size_t size);
static void buffer_free(struct test_buffer *buffer);
static int memory_read(void *context, uint64_t offset, void *data, size_t size);
static int open_memory(struct test_memory *memory, const unsigned char *data, size_t size, struct media_file **file);
static void read_times(struct media_file *file, unsigned track, struct test_times *times);
static void webm_start(struct test_webm *webm);
static void webm_cluster(struct test_webm *webm, uint64_t time);
static void webm_size(struct test_webm *webm);
static void webm_block(struct test_webm *webm, unsigned track, int relative, unsigned flags, const unsigned char *payload, size_t size);
static void webm_frame(struct test_webm *webm, unsigned track, int relative, unsigned toc);
static void webm_laced(struct test_webm *webm, int relative, unsigned lacing, const unsigned char *tocs, size_t count);
static void webm_build(const struct test_webm *webm, struct test_buffer *file);
static void webm_entry(const struct test_track *track, struct test_buffer *tracks);
static void webm_free(struct test_webm *webm);
static void opus_track(struct test_webm *webm, uint64_t delay_ns, uint64_t preroll_ns, uint64_t default_ns);
static void check_times(const char *what, const struct test_buffer *built, const int64_t *want, size_t count);
static void test_delay(void);
static void test_preroll(void);
static void test_preroll_file(int cues, int video, uint64_t preroll_ns, int64_t seek_us, int64_t want_us);
static void test_laces(void);
static void test_lace_unknown(void);
static void test_samples(void);
static void test_colour(void);
static void test_colour_case(int has_matrix, unsigned matrix, int has_range, unsigned range, int want_present, unsigned want_matrix, int want_full);
static void test_encoded(void);
static void mp4_build(struct test_buffer *file, const char *handler, const char *entry, const struct test_buffer *entry_body);
static void test_dops(void);
static void test_dops_case(const char *what, const unsigned char *dops, size_t size, unsigned want_codec, const unsigned char *head, size_t head_size);
static void test_vpcc(void);
static void test_vpcc_case(const char *what, const char *colr, unsigned colr_size, int colr_first, unsigned vpcc_version, unsigned vpcc_matrix, unsigned vpcc_range, int want_present, unsigned want_matrix, int want_full);
static void test_edges(void);
static void test_edge_case(const char *what, uint64_t scale, uint64_t cluster_time, double duration, int64_t seek_us);
static unsigned char *load(const char *folder, const char *name, size_t *size);
static size_t load_probe(const char *folder, const char *name, int64_t *times);
static void test_made_times(const char *folder, const char *name, int64_t tolerance);
static void test_made_header(const char *folder);
static void test_made_seek(const char *folder);
static void test_made_colour(const char *folder, const char *name);
static void exercise(const unsigned char *data, size_t size);
static void test_damaged_file(const unsigned char *data, size_t size);
static void test_damaged(const char *folder);

/*
 * Runs every case; the folder named holds ffmpeg's files.
 */
int
main(
	int argc,
	char **argv)
{
	/* The folder of the files. */
	if (argc != 2)
		return 2;

	/* The built files. */
	test_delay();
	test_preroll();
	test_laces();
	test_lace_unknown();
	test_samples();
	test_colour();
	test_encoded();
	test_dops();
	test_vpcc();
	test_edges();

	/* ffmpeg's files. */
	test_made_times(argv[1], "opus.webm", 1000);
	test_made_times(argv[1], "opus.mp4", 2);
	test_made_times(argv[1], "opus.ogg", 1000);
	test_made_times(argv[1], "vp9.webm", 1000);
	test_made_times(argv[1], "vp9.mp4", 2);
	test_made_header(argv[1]);
	test_made_seek(argv[1]);
	test_made_colour(argv[1], "vp9.webm");
	test_made_colour(argv[1], "vp9.mp4");

	/* The damaged and cut files. */
	test_damaged(argv[1]);

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("webm-opus-reader-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}

	/* Every check passed. */
	printf("webm-opus-reader-host-test: PASS (%lu checks)\n", test_checks);
	return 0;
}

/* Counts one check and names it when it fails. */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	/* The count, and the failure's name and numbers. */
	test_checks++;
	if (!ok) {
		test_failures++;
		printf("FAIL: %s: got %lld, want %lld\n", what, got, want);
	}
}

/* The next random number (xorshift). */
static uint32_t
test_random(void)
{
	/* The three shifts. */
	test_seed ^= test_seed << 13;
	test_seed ^= test_seed >> 17;
	test_seed ^= test_seed << 5;
	return test_seed;
}

/* Appends bytes. */
static void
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
		buffer->data = grown;
	}

	/* The bytes. */
	if (size != 0U)
		memcpy(buffer->data + buffer->length, data, size);
	buffer->length += size;
}

/* Appends one byte. */
static void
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
static void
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
static void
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
static void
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
static void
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
static void
buffer_free(
	struct test_buffer *buffer)
{
	/* The bytes, and the buffer is empty. */
	free(buffer->data);
	memset(buffer, 0, sizeof(*buffer));
}

/* Reads bytes of a file in memory. */
static int
memory_read(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	struct test_memory *memory;

	/* Refuses a range past the end. */
	memory = context;
	if (offset > memory->size || size > memory->size - offset)
		return EINVAL;

	/* The bytes. */
	memcpy(data, memory->data + offset, size);
	return 0;
}

/* Opens a file in memory through a source. */
static int
open_memory(
	struct test_memory *memory,
	const unsigned char *data,
	size_t size,
	struct media_file **file)
{
	struct media_source source;
	int error;

	/* The source. */
	memory->data = data;
	memory->size = size;
	source.read_at = memory_read;
	source.size = size;
	source.context = memory;
	error = media_file_open_source(&source, file);
	return error;
}

/* Reads every packet and keeps the times of one track, and why reading stopped. */
static void
read_times(
	struct media_file *file,
	unsigned track,
	struct test_times *times)
{
	struct media_packet packet;
	int error;

	/* Packet by packet. */
	times->count = 0;
	for (;;) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;

		/* One packet of the track wanted. */
		if (packet.track == track && times->count < TEST_PACKETS) {
			times->pts[times->count] = packet.pts_us;
			times->count++;
		}
	}

	/* The reason the reading stopped. */
	times->error = error;
}

/* Starts a WebM of no track and no cluster. */
static void
webm_start(
	struct test_webm *webm)
{
	/* A millisecond a tick. */
	memset(webm, 0, sizeof(*webm));
	webm->scale = 1000000U;
}

/* Starts a cluster at a time (in ticks). */
static void
webm_cluster(
	struct test_webm *webm,
	uint64_t time)
{
	/* Where it starts, for its size and the cues. */
	webm->cluster_offset[webm->cluster_count] = webm->clusters.length;
	webm->cluster_time[webm->cluster_count] = time;
	webm->cluster_count++;

	/* The ID and an eight-byte size, filled as the blocks come, then the time. */
	put_number(&webm->clusters, ID_CLUSTER, 4U);
	put_byte(&webm->clusters, 0x01U);
	put_number(&webm->clusters, 0U, 7U);
	put_uint(&webm->clusters, ID_TIMECODE, time);
	webm_size(webm);
}

/* Writes the size of the cluster being built. */
static void
webm_size(
	struct test_webm *webm)
{
	uint64_t size;
	size_t start;
	unsigned i;

	/* What follows the ID's four bytes and the size's eight. */
	start = (size_t)webm->cluster_offset[webm->cluster_count - 1U];
	size = webm->clusters.length - start - 12U;
	for (i = 0; i < 7U; i++)
		webm->clusters.data[start + 5U + i] = (unsigned char)(size >> (8U * (6U - i)));
}

/* Appends a SimpleBlock of a track. */
static void
webm_block(
	struct test_webm *webm,
	unsigned track,
	int relative,
	unsigned flags,
	const unsigned char *payload,
	size_t size)
{
	struct test_buffer body;

	/* The track number, the time, the keyframe flag and lacing, and the frames. */
	memset(&body, 0, sizeof(body));
	put_byte(&body, 0x80U | track);
	put_number(&body, (uint64_t)(uint16_t)relative, 2U);
	put_byte(&body, 0x80U | flags);
	put_bytes(&body, payload, size);
	put_element(&webm->clusters, ID_SIMPLE, body.data, body.length);
	buffer_free(&body);
	webm_size(webm);
}

/* Appends a block of one Opus packet: its TOC byte and one byte. */
static void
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
static void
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
	if (track->preroll_ns != 0U)
		put_uint(&body, ID_PREROLL, track->preroll_ns);
	if (track->default_ns != 0U)
		put_uint(&body, ID_DEFAULT, track->default_ns);

	/* A content encoding (compression or encryption). */
	if (track->encoded) {
		memset(&encoding, 0, sizeof(encoding));
		put_element(&encoding, ID_ENCODING, "", 0U);
		put_element(&body, ID_ENCODINGS, encoding.data, encoding.length);
		buffer_free(&encoding);
	}

	/* A video track's size and colour. */
	if (track->type == 1U) {
		memset(&video, 0, sizeof(video));
		memset(&colour, 0, sizeof(colour));
		put_uint(&video, ID_WIDTH, 64U);
		put_uint(&video, ID_HEIGHT, 64U);
		if (track->has_matrix)
			put_uint(&colour, ID_MATRIX, track->matrix);
		if (track->has_range)
			put_uint(&colour, ID_RANGE, track->range);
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
static void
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
	put_element(&head, ID_INFO, info.data, info.length);

	/* The tracks. */
	for (t = 0; t < webm->track_count; t++)
		webm_entry(&webm->tracks[t], &tracks);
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
	put_bytes(&segment, webm->clusters.data, webm->clusters.length);
	put_element(file, ID_SEGMENT, segment.data, segment.length);

	/* The pieces. */
	buffer_free(&header);
	buffer_free(&info);
	buffer_free(&tracks);
	buffer_free(&cues);
	buffer_free(&segment);
	buffer_free(&head);
}

/* Lets a WebM's bytes go. */
static void
webm_free(
	struct test_webm *webm)
{
	/* The clusters. */
	buffer_free(&webm->clusters);
}

/* Adds an Opus sound track, number 1. */
static void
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

/* Opens a built file and checks the first track's packet times. */
static void
check_times(
	const char *what,
	const struct test_buffer *built,
	const int64_t *want,
	size_t count)
{
	struct test_memory memory;
	struct media_file *file;
	struct test_times times;
	size_t i;
	int error;

	/* The file. */
	error = open_memory(&memory, built->data, built->length, &file);
	test_check(error == 0, what, error, 0);
	if (error != 0)
		return;

	/* The packets' times. */
	read_times(file, 0U, &times);
	test_check(times.count == count, what, (long long)times.count, (long long)count);
	test_check(times.error == ENODATA, what, times.error, ENODATA);
	for (i = 0; i < count && i < times.count; i++)
		test_check(times.pts[i] == want[i], what, times.pts[i], want[i]);

	/* Closed. */
	media_file_close(file);
}

/* A codec delay is taken from every time. */
static void
test_delay(void)
{
	static const int64_t delayed[3] = { -6500, 13500, 33500 };
	static const int64_t plain[3] = { 0, 20000, 40000 };
	struct test_webm webm;
	struct test_buffer built;
	int i;
	uint64_t delays[2];
	const int64_t *want[2];

	/* A delay of 6.5 ms, and one of 11 s that is taken for none. */
	delays[0] = 6500000U;
	delays[1] = 11000000000ULL;
	want[0] = delayed;
	want[1] = plain;
	for (i = 0; i < 2; i++) {
		webm_start(&webm);
		opus_track(&webm, delays[i], 0U, 0U);
		webm_cluster(&webm, 0U);
		webm_frame(&webm, 1U, 0, 0xf8U);
		webm_frame(&webm, 1U, 20, 0xf8U);
		webm_frame(&webm, 1U, 40, 0xf8U);
		memset(&built, 0, sizeof(built));
		webm_build(&webm, &built);
		check_times("codec delay", &built, want[i], 3U);
		buffer_free(&built);
		webm_free(&webm);
	}
}

/*
 * One seek of a file of 100 ms clusters from 0 to 12 s: the first packet
 * after the seek.
 */
static void
test_preroll_file(
	int cues,
	int video,
	uint64_t preroll_ns,
	int64_t seek_us,
	int64_t want_us)
{
	struct test_webm webm;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	unsigned time;
	int error;

	/* Track 1 sound; a video track too when asked, its blocks keyframes. */
	webm_start(&webm);
	webm.cues = cues;
	opus_track(&webm, 0U, preroll_ns, 0U);
	if (video) {
		webm.tracks[webm.track_count].number = 2U;
		webm.tracks[webm.track_count].type = 1U;
		webm.tracks[webm.track_count].codec = "V_VP9";
		webm.track_count++;
	}

	/* A cluster every 100 ms. */
	for (time = 0; time < 12000U; time += 100U) {
		webm_cluster(&webm, time);
		if (video)
			webm_frame(&webm, 2U, 0, 0x00U);
		webm_frame(&webm, 1U, 0, 0xf8U);
	}

	/* Built, opened, sought, and the first sound packet after the seek. */
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	error = open_memory(&memory, built.data, built.length, &file);
	test_check(error == 0, "pre-roll open", error, 0);
	if (error == 0) {
		error = media_file_seek(file, seek_us);
		test_check(error == 0, "pre-roll seek", error, 0);
		for (;;) {
			error = media_file_read(file, &packet);
			if (error != 0 || packet.track == 0U)
				break;
		}
		test_check(error == 0, "pre-roll packet", error, 0);
		if (error == 0)
			test_check(packet.pts_us == want_us, "pre-roll time", packet.pts_us, want_us);
		media_file_close(file);
	}

	/* The bytes. */
	buffer_free(&built);
	webm_free(&webm);
}

/* The seek pre-roll moves a seek of sound earlier, and not of a picture. */
static void
test_preroll(void)
{
	int cues;

	/* With cues and without. */
	for (cues = 0; cues < 2; cues++) {
		/* 80 ms before 10 s is 9.92 s, in the cluster at 9.9 s. */
		test_preroll_file(cues, 0, 80000000U, 10000000, 9900000);

		/* No pre-roll: the cluster at 10 s. */
		test_preroll_file(cues, 0, 0U, 10000000, 10000000);

		/* A seek before the pre-roll's length stops at the start. */
		test_preroll_file(cues, 0, 80000000U, 50000, 0);
	}

	/* A file with a picture is sought as before. */
	test_preroll_file(0, 1, 80000000U, 10000000, 10000000);
}

/* Each laced packet starts after the ones before it. */
static void
test_laces(void)
{
	static const unsigned char tocs[3] = { 0xf0, 0xf8, 0xe0 };
	static const int64_t by_packet[4] = { 100000, 110000, 130000, 200000 };
	static const int64_t by_default[4] = { 100000, 120000, 140000, 200000 };
	static const int64_t delayed[4] = { 93500, 103500, 123500, 193500 };
	static const int64_t fraction[4] = { 100000, 102902, 105804, 108707 };
	static const unsigned char four[4] = { 0xf8, 0xf8, 0xf8, 0xf8 };
	static const unsigned char counted[2] = { 0xfb, 0xf8 };
	static const int64_t counts[2] = { 100000, 160000 };
	static const int64_t others[4] = { 100000, 100000, 100000, 200000 };
	struct test_webm webm;
	struct test_buffer built;
	unsigned char payload[8];
	unsigned lacing;
	int i;

	/* The packets' own lengths (10, 20 and 2.5 ms), in Xiph and in EBML lacing. */
	for (i = 0; i < 2; i++) {
		lacing = i == 0 ? LACE_XIPH : LACE_EBML;
		webm_start(&webm);
		opus_track(&webm, 0U, 0U, 0U);
		webm_cluster(&webm, 0U);
		webm_laced(&webm, 100, lacing, tocs, 3U);
		webm_frame(&webm, 1U, 200, 0xf8U);
		memset(&built, 0, sizeof(built));
		webm_build(&webm, &built);
		check_times("laced by the packets", &built, by_packet, 4U);
		buffer_free(&built);
		webm_free(&webm);
	}

	/* DefaultDuration 20 ms wins over the packets'. */
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 20000000U);
	webm_cluster(&webm, 0U);
	webm_laced(&webm, 100, LACE_XIPH, tocs, 3U);
	webm_frame(&webm, 1U, 200, 0xf8U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("laced by the default duration", &built, by_default, 4U);
	buffer_free(&built);
	webm_free(&webm);

	/* The codec delay is taken from each. */
	webm_start(&webm);
	opus_track(&webm, 6500000U, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_laced(&webm, 100, LACE_XIPH, tocs, 3U);
	webm_frame(&webm, 1U, 200, 0xf8U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("laced with a delay", &built, delayed, 4U);
	buffer_free(&built);
	webm_free(&webm);

	/* A duration with a fraction of a microsecond: summed in nanoseconds, then cut once. */
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 2902494U);
	webm_cluster(&webm, 0U);
	webm_laced(&webm, 100, LACE_XIPH, four, 4U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("laced with a fraction", &built, fraction, 4U);
	buffer_free(&built);
	webm_free(&webm);

	/* A packet of three 20 ms frames (code 3). */
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 0U);
	webm_cluster(&webm, 0U);
	payload[0] = 1;
	payload[1] = 3;
	payload[2] = counted[0];
	payload[3] = 3;
	payload[4] = 0;
	payload[5] = counted[1];
	payload[6] = 0;
	webm_block(&webm, 1U, 100, LACE_XIPH, payload, 7U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("laced, a counted packet", &built, counts, 2U);
	buffer_free(&built);
	webm_free(&webm);

	/* A codec other than Opus without DefaultDuration keeps one time for all. */
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 0U);
	webm.tracks[0].codec = "A_VORBIS";
	webm_cluster(&webm, 0U);
	webm_laced(&webm, 100, LACE_XIPH, tocs, 3U);
	webm_frame(&webm, 1U, 200, 0xf8U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("laced, another codec", &built, others, 4U);
	buffer_free(&built);
	webm_free(&webm);
}

/*
 * An EBML-laced block whose size difference is all ones (no value) is not
 * handed out: the block after it is the first packet.
 */
static void
test_lace_unknown(void)
{
	static const int64_t want[1] = { 200000 };
	struct test_webm webm;
	struct test_buffer built;
	unsigned char payload[143];

	/* Three frames: the first of 100 bytes, then a difference of 0xff (read as -64 it would make 36), and the rest. */
	memset(payload, 0xf8, sizeof(payload));
	payload[0] = 2;
	payload[1] = 0x80U | 100U;
	payload[2] = 0xffU;
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 0U);
	webm_cluster(&webm, 0U);
	webm_block(&webm, 1U, 100, LACE_EBML, payload, sizeof(payload));
	webm_frame(&webm, 1U, 200, 0xf8U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	check_times("lace with an unknown difference", &built, want, 1U);
	buffer_free(&built);
	webm_free(&webm);
}

/* The samples a TOC byte says (RFC 6716 section 3.1). */
static void
test_samples(void)
{
	struct test_case {
		unsigned char bytes[2];
		size_t size;
		int64_t samples;
	};
	static const struct test_case cases[] = {
		{ { 0x00, 0 }, 1, 480 }, { { 0x18, 0 }, 1, 2880 }, { { 0x60, 0 }, 1, 480 },
		{ { 0x68, 0 }, 1, 960 }, { { 0x80, 0 }, 1, 120 }, { { 0x98, 0 }, 1, 960 },
		{ { 0xe0, 0 }, 1, 120 }, { { 0xe8, 0 }, 1, 240 }, { { 0xf8, 0 }, 1, 960 },
		{ { 0xf9, 0 }, 1, 1920 }, { { 0xfa, 0 }, 1, 1920 }, { { 0xfb, 3 }, 2, 2880 },
		{ { 0xfb, 0 }, 2, 0 }, { { 0xfb, 0 }, 1, 0 }, { { 0x19, 0 }, 1, 5760 },
		{ { 0x1b, 3 }, 2, 0 }, { { 0xfb, 7 }, 2, 0 }, { { 0x00, 0 }, 0, 0 }
	};
	size_t i;
	int64_t samples;

	/* Each case. */
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		samples = mf_opus_samples(cases[i].bytes, cases[i].size);
		test_check(samples == cases[i].samples, "opus samples", samples, cases[i].samples);
	}
}

/* One WebM Colour element and what the track then says. */
static void
test_colour_case(
	int has_matrix,
	unsigned matrix,
	int has_range,
	unsigned range,
	int want_present,
	unsigned want_matrix,
	int want_full)
{
	struct test_webm webm;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	int error;

	/* A video track with the Colour element. */
	webm_start(&webm);
	webm.tracks[0].number = 1U;
	webm.tracks[0].type = 1U;
	webm.tracks[0].codec = "V_VP9";
	webm.tracks[0].has_matrix = has_matrix;
	webm.tracks[0].matrix = matrix;
	webm.tracks[0].has_range = has_range;
	webm.tracks[0].range = range;
	webm.track_count = 1U;
	webm_cluster(&webm, 0U);
	webm_frame(&webm, 1U, 0, 0U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);

	/* What the track says. */
	error = open_memory(&memory, built.data, built.length, &file);
	test_check(error == 0, "colour open", error, 0);
	if (error == 0) {
		track = media_file_track(file, 0U);
		test_check(track->colour_present == want_present, "colour present", track->colour_present, want_present);
		if (want_present)
			test_check(track->colour_matrix == want_matrix, "colour matrix", track->colour_matrix, want_matrix);
		test_check(track->full_range == want_full, "full range", track->full_range, want_full);
		media_file_close(file);
	}

	/* The bytes. */
	buffer_free(&built);
	webm_free(&webm);
}

/* The colour numbers of a WebM. */
static void
test_colour(void)
{
	/* Matrix 9 and full range; no matrix; matrix 2; matrix 1 without a range; ranges that say nothing. */
	test_colour_case(1, 9U, 1, 2U, 1, 9U, 1);
	test_colour_case(0, 0U, 1, 2U, 0, 0U, 1);
	test_colour_case(1, 2U, 1, 1U, 0, 0U, 0);
	test_colour_case(1, 1U, 0, 0U, 1, 1U, 0);
	test_colour_case(1, 0U, 1, 0U, 1, 0U, 0);
	test_colour_case(1, 5U, 1, 3U, 1, 5U, 0);
}

/* A track with a content encoding names its codec but cannot be decoded. */
static void
test_encoded(void)
{
	struct test_webm webm;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	struct test_times times;
	int compared;
	int error;

	/* An encoded sound track, then a plain picture track. */
	webm_start(&webm);
	opus_track(&webm, 0U, 0U, 0U);
	webm.tracks[0].encoded = 1;
	webm.tracks[1].number = 2U;
	webm.tracks[1].type = 1U;
	webm.tracks[1].codec = "V_VP9";
	webm.track_count = 2U;
	webm_cluster(&webm, 0U);
	webm_frame(&webm, 1U, 0, 0xf8U);
	webm_frame(&webm, 2U, 0, 0U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);

	/* The codecs and the packets. */
	error = open_memory(&memory, built.data, built.length, &file);
	test_check(error == 0, "encoded open", error, 0);
	if (error == 0) {
		track = media_file_track(file, 0U);
		test_check(track->codec == MEDIA_CODEC_UNKNOWN, "encoded codec", track->codec, MEDIA_CODEC_UNKNOWN);
		compared = strcmp(track->codec_name, "A_OPUS");
		test_check(compared == 0, "encoded name", compared, 0);
		track = media_file_track(file, 1U);
		test_check(track->codec == MEDIA_CODEC_VP9, "plain codec", track->codec, MEDIA_CODEC_VP9);
		read_times(file, 1U, &times);
		test_check(times.count == 1U, "plain packets", (long long)times.count, 1);
		media_file_close(file);
	}

	/* The bytes. */
	buffer_free(&built);
	webm_free(&webm);
}

/*
 * Builds an MP4 of one track: a sample entry of a type and body, and two
 * samples of one byte.
 */
static void
mp4_build(
	struct test_buffer *file,
	const char *handler,
	const char *entry,
	const struct test_buffer *entry_body)
{
	struct test_buffer mdat;
	struct test_buffer moov;
	struct test_buffer mvhd;
	struct test_buffer trak;
	struct test_buffer tkhd;
	struct test_buffer mdia;
	struct test_buffer mdhd;
	struct test_buffer hdlr;
	struct test_buffer minf;
	struct test_buffer stbl;
	struct test_buffer stsd;
	struct test_buffer stts;
	struct test_buffer stsc;
	struct test_buffer stsz;
	struct test_buffer stco;
	struct test_buffer ftyp;
	size_t mdat_at;

	/* Nothing built yet. */
	memset(&mdat, 0, sizeof(mdat));
	memset(&moov, 0, sizeof(moov));
	memset(&mvhd, 0, sizeof(mvhd));
	memset(&trak, 0, sizeof(trak));
	memset(&tkhd, 0, sizeof(tkhd));
	memset(&mdia, 0, sizeof(mdia));
	memset(&mdhd, 0, sizeof(mdhd));
	memset(&hdlr, 0, sizeof(hdlr));
	memset(&minf, 0, sizeof(minf));
	memset(&stbl, 0, sizeof(stbl));
	memset(&stsd, 0, sizeof(stsd));
	memset(&stts, 0, sizeof(stts));
	memset(&stsc, 0, sizeof(stsc));
	memset(&stsz, 0, sizeof(stsz));
	memset(&stco, 0, sizeof(stco));
	memset(&ftyp, 0, sizeof(ftyp));

	/* The file type, then the samples. */
	put_bytes(&ftyp, "isom\0\0\0\0isom", 12U);
	put_box(file, "ftyp", ftyp.data, ftyp.length);
	put_bytes(&mdat, "\xf8\xf8", 2U);
	mdat_at = file->length + 8U;
	put_box(file, "mdat", mdat.data, mdat.length);

	/* The movie header: version 0, timescale 1000. */
	put_number(&mvhd, 0U, 4U);
	put_number(&mvhd, 0U, 8U);
	put_number(&mvhd, 1000U, 4U);
	put_number(&mvhd, 40U, 4U);
	put_number(&mvhd, 0U, 4U);
	put_box(&moov, "mvhd", mvhd.data, mvhd.length);

	/* The track header: version 0, ID 1. */
	put_number(&tkhd, 0U, 4U);
	put_number(&tkhd, 0U, 8U);
	put_number(&tkhd, 1U, 4U);
	put_box(&trak, "tkhd", tkhd.data, tkhd.length);

	/* The media header: timescale 48000, and the handler. */
	put_number(&mdhd, 0U, 4U);
	put_number(&mdhd, 0U, 8U);
	put_number(&mdhd, 48000U, 4U);
	put_number(&mdhd, 1920U, 4U);
	put_number(&mdhd, 0U, 4U);
	put_box(&mdia, "mdhd", mdhd.data, mdhd.length);
	put_number(&hdlr, 0U, 8U);
	put_bytes(&hdlr, handler, 4U);
	put_number(&hdlr, 0U, 12U);
	put_box(&mdia, "hdlr", hdlr.data, hdlr.length);

	/* The sample description of one entry. */
	put_number(&stsd, 0U, 4U);
	put_number(&stsd, 1U, 4U);
	put_box(&stsd, entry, entry_body->data, entry_body->length);
	put_box(&stbl, "stsd", stsd.data, stsd.length);

	/* Two samples of 960 units, one chunk, one byte each. */
	put_number(&stts, 0U, 4U);
	put_number(&stts, 1U, 4U);
	put_number(&stts, 2U, 4U);
	put_number(&stts, 960U, 4U);
	put_box(&stbl, "stts", stts.data, stts.length);
	put_number(&stsc, 0U, 4U);
	put_number(&stsc, 1U, 4U);
	put_number(&stsc, 1U, 4U);
	put_number(&stsc, 2U, 4U);
	put_number(&stsc, 1U, 4U);
	put_box(&stbl, "stsc", stsc.data, stsc.length);
	put_number(&stsz, 0U, 4U);
	put_number(&stsz, 1U, 4U);
	put_number(&stsz, 2U, 4U);
	put_box(&stbl, "stsz", stsz.data, stsz.length);
	put_number(&stco, 0U, 4U);
	put_number(&stco, 1U, 4U);
	put_number(&stco, mdat_at, 4U);
	put_box(&stbl, "stco", stco.data, stco.length);

	/* The boxes around them. */
	put_box(&minf, "stbl", stbl.data, stbl.length);
	put_box(&mdia, "minf", minf.data, minf.length);
	put_box(&trak, "mdia", mdia.data, mdia.length);
	put_box(&moov, "trak", trak.data, trak.length);
	put_box(file, "moov", moov.data, moov.length);

	/* The pieces. */
	buffer_free(&mdat);
	buffer_free(&moov);
	buffer_free(&mvhd);
	buffer_free(&trak);
	buffer_free(&tkhd);
	buffer_free(&mdia);
	buffer_free(&mdhd);
	buffer_free(&hdlr);
	buffer_free(&minf);
	buffer_free(&stbl);
	buffer_free(&stsd);
	buffer_free(&stts);
	buffer_free(&stsc);
	buffer_free(&stsz);
	buffer_free(&stco);
	buffer_free(&ftyp);
}

/* One dOps box, the codec the track then has and the header it keeps (none for a damaged box). */
static void
test_dops_case(
	const char *what,
	const unsigned char *dops,
	size_t size,
	unsigned want_codec,
	const unsigned char *head,
	size_t head_size)
{
	struct test_buffer body;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	int compared;
	int error;

	/* The sound entry: 6 reserved, index, version 0, two channels, 48 kHz, then dOps. */
	memset(&body, 0, sizeof(body));
	put_number(&body, 0U, 6U);
	put_number(&body, 1U, 2U);
	put_number(&body, 0U, 8U);
	put_number(&body, 2U, 2U);
	put_number(&body, 16U, 2U);
	put_number(&body, 0U, 4U);
	put_number(&body, 48000U << 16, 4U);
	put_box(&body, "dOps", dops, size);
	memset(&built, 0, sizeof(built));
	mp4_build(&built, "soun", "Opus", &body);

	/* The file opens whatever the box holds. */
	error = open_memory(&memory, built.data, built.length, &file);
	test_check(error == 0, what, error, 0);
	if (error == 0) {
		track = media_file_track(file, 0U);
		test_check((unsigned)track->codec == want_codec, what, (long long)track->codec, (long long)want_codec);
		test_check(track->private_size == head_size, what, (long long)track->private_size, (long long)head_size);
		if (track->private_size == head_size && head_size != 0U) {
			compared = memcmp(track->private_data, head, head_size);
			test_check(compared == 0, what, compared, 0);
		}
		media_file_close(file);
	}

	/* The bytes. */
	buffer_free(&body);
	buffer_free(&built);
}

/* The Opus header made of a dOps box. */
static void
test_dops(void)
{
	static const unsigned char stereo[11] = { 0, 2, 0x01, 0x38, 0, 0, 0xbb, 0x80, 0x01, 0x00, 0 };
	static const unsigned char stereo_head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 2, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0x00, 0x01, 0 };
	static const unsigned char negative[11] = { 0, 1, 0, 0, 0, 0, 0xac, 0x44, 0xff, 0x00, 0 };
	static const unsigned char negative_head[19] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1, 0, 0, 0x44, 0xac, 0, 0, 0x00, 0xff, 0 };
	static const unsigned char six[19] = { 0, 6, 0x01, 0x38, 0, 0, 0xbb, 0x80, 0, 0, 1, 4, 2, 0, 4, 1, 2, 3, 5 };
	static const unsigned char six_head[27] = { 'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 6, 0x38, 0x01, 0x80, 0xbb, 0, 0, 0, 0, 1, 4, 2, 0, 4, 1, 2, 3, 5 };
	unsigned char bad[19];

	/* Mono or stereo of family 0, a negative gain, and six channels of family 1. */
	test_dops_case("dOps stereo", stereo, sizeof(stereo), MEDIA_CODEC_OPUS, stereo_head, sizeof(stereo_head));
	test_dops_case("dOps negative gain", negative, sizeof(negative), MEDIA_CODEC_OPUS, negative_head, sizeof(negative_head));
	test_dops_case("dOps six channels", six, sizeof(six), MEDIA_CODEC_OPUS, six_head, sizeof(six_head));

	/* A sound of no codec: a version, a count of channels, a short box, a short mapping. */
	memcpy(bad, stereo, sizeof(stereo));
	bad[0] = 1;
	test_dops_case("dOps version", bad, sizeof(stereo), MEDIA_CODEC_UNKNOWN, NULL, 0U);
	memcpy(bad, stereo, sizeof(stereo));
	bad[1] = 3;
	test_dops_case("dOps three channels of family 0", bad, sizeof(stereo), MEDIA_CODEC_UNKNOWN, NULL, 0U);
	memcpy(bad, stereo, sizeof(stereo));
	bad[1] = 0;
	test_dops_case("dOps no channels", bad, sizeof(stereo), MEDIA_CODEC_UNKNOWN, NULL, 0U);
	test_dops_case("dOps short", stereo, 10U, MEDIA_CODEC_UNKNOWN, NULL, 0U);
	test_dops_case("dOps short mapping", six, sizeof(six) - 1U, MEDIA_CODEC_UNKNOWN, NULL, 0U);
}

/* One VP9 sample entry and what the track then says of its colour. */
static void
test_vpcc_case(
	const char *what,
	const char *colr,
	unsigned colr_size,
	int colr_first,
	unsigned vpcc_version,
	unsigned vpcc_matrix,
	unsigned vpcc_range,
	int want_present,
	unsigned want_matrix,
	int want_full)
{
	struct test_buffer body;
	struct test_buffer vpcc;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	int error;
	int step;

	/* The vpcC box: version and flags, profile, level, depth and range, primaries, transfer, matrix, no data. */
	memset(&vpcc, 0, sizeof(vpcc));
	put_byte(&vpcc, vpcc_version);
	put_number(&vpcc, 0U, 3U);
	put_byte(&vpcc, 0U);
	put_byte(&vpcc, 10U);
	put_byte(&vpcc, 0x80U | 0x02U | vpcc_range);
	put_byte(&vpcc, 9U);
	put_byte(&vpcc, 16U);
	put_byte(&vpcc, vpcc_matrix);
	put_number(&vpcc, 0U, 2U);

	/* The visual entry: 78 fixed bytes with the size 64 x 64, then the boxes in order. */
	memset(&body, 0, sizeof(body));
	put_number(&body, 0U, 6U);
	put_number(&body, 1U, 2U);
	put_number(&body, 0U, 16U);
	put_number(&body, 64U, 2U);
	put_number(&body, 64U, 2U);
	put_number(&body, 0U, 50U);
	for (step = 0; step < 2; step++) {
		if (step == (colr_first ? 0 : 1)) {
			if (colr != NULL)
				put_box(&body, "colr", colr, colr_size);
		} else {
			put_box(&body, "vpcC", vpcc.data, vpcc.length);
		}
	}
	memset(&built, 0, sizeof(built));
	mp4_build(&built, "vide", "vp09", &body);

	/* What the track says. */
	error = open_memory(&memory, built.data, built.length, &file);
	test_check(error == 0, what, error, 0);
	if (error == 0) {
		track = media_file_track(file, 0U);
		test_check(track->colour_present == want_present, what, track->colour_present, want_present);
		if (want_present)
			test_check(track->colour_matrix == want_matrix, what, track->colour_matrix, want_matrix);
		test_check(track->full_range == want_full, what, track->full_range, want_full);
		media_file_close(file);
	}

	/* The bytes. */
	buffer_free(&vpcc);
	buffer_free(&body);
	buffer_free(&built);
}

/* The colour numbers of an MP4's VP9. */
static void
test_vpcc(void)
{
	static const char nclx[11] = { 'n', 'c', 'l', 'x', 0, 9, 0, 16, 0, 1, 0 };
	static const char nclc[10] = { 'n', 'c', 'l', 'c', 0, 1, 0, 1, 0, 6 };
	static const char profile[8] = { 'p', 'r', 'o', 'f', 0, 0, 0, 0 };
	int first;

	/* vpcC alone; a matrix of 2; a version 0 box. */
	test_vpcc_case("vpcC", NULL, 0U, 0, 1U, 9U, 1U, 1, 9U, 1);
	test_vpcc_case("vpcC matrix 2", NULL, 0U, 0, 1U, 2U, 1U, 0, 0U, 1);
	test_vpcc_case("vpcC version 0", NULL, 0U, 0, 0U, 9U, 1U, 0, 0U, 0);

	/* colr wins, before or after. */
	for (first = 0; first < 2; first++) {
		test_vpcc_case("vpcC and colr", nclx, sizeof(nclx), first, 1U, 9U, 1U, 1, 1U, 0);
		test_vpcc_case("vpcC and nclc", nclc, sizeof(nclc), first, 1U, 9U, 1U, 1, 6U, 0);
		test_vpcc_case("vpcC and an ICC colr", profile, sizeof(profile), first, 1U, 9U, 1U, 1, 9U, 1);
	}
}

/*
 * A file whose numbers are at the ends of 64 bits: it opens, a seek does
 * not fail, and reading ends.
 */
static void
test_edge_case(
	const char *what,
	uint64_t scale,
	uint64_t cluster_time,
	double duration,
	int64_t seek_us)
{
	struct test_webm webm;
	struct test_buffer built;
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	int cues;
	int error;

	/* Each with cues and without. */
	for (cues = 0; cues < 2; cues++) {
		webm_start(&webm);
		webm.scale = scale;
		webm.duration = duration;
		webm.cues = cues;
		opus_track(&webm, 6500000U, 80000000U, 0U);
		webm_cluster(&webm, cluster_time);
		webm_frame(&webm, 1U, 1, 0xf8U);
		memset(&built, 0, sizeof(built));
		webm_build(&webm, &built);

		/* Read from the start and after a seek. */
		error = open_memory(&memory, built.data, built.length, &file);
		test_check(error == 0, what, error, 0);
		if (error == 0) {
			error = media_file_read(file, &packet);
			test_check(error == ENODATA, what, error, ENODATA);
			error = media_file_seek(file, seek_us);
			test_check(error == 0, what, error, 0);
			error = media_file_read(file, &packet);
			test_check(error == ENODATA, what, error, ENODATA);
			media_file_close(file);
		}

		/* The bytes. */
		buffer_free(&built);
		webm_free(&webm);
	}
}

/* Clusters and seeks at the ends of 64 bits do not overflow. */
static void
test_edges(void)
{
	/* The largest times a tick of a millisecond can hold are past what microseconds can. */
	test_edge_case("cluster time all ones", 1000000U, UINT64_MAX, 0.0, INT64_MAX);
	test_edge_case("cluster time near the end", 1000000U, (uint64_t)INT64_MAX - 1U, 0.0, 10000000);
	test_edge_case("cluster time of microseconds past the end", 1000000U, (uint64_t)INT64_MAX / 1000U + 1U, 0.0, INT64_MAX);
	test_edge_case("tick of all ones", UINT64_MAX, 5U, 1.0e14, INT64_MAX);
	test_edge_case("tick of an odd length", 999999999999U, (uint64_t)INT64_MAX, 1.0e14, INT64_MAX);
	test_edge_case("tick of a nanosecond", 1U, (uint64_t)INT64_MAX, 0.0, INT64_MAX);
}

/* Loads a whole file of the folder. */
static unsigned char *
load(
	const char *folder,
	const char *name,
	size_t *size)
{
	char path[1024];
	unsigned char *data;
	FILE *file;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	file = fopen(path, "rb");
	if (file == NULL)
		exit(2);
	data = malloc(TEST_FILE_MAX);
	if (data == NULL)
		exit(2);
	*size = fread(data, 1U, TEST_FILE_MAX, file);
	fclose(file);
	return data;
}

/* Reads ffprobe's times (seconds) as microseconds. */
static size_t
load_probe(
	const char *folder,
	const char *name,
	int64_t *times)
{
	char path[1024];
	char line[128];
	FILE *file;
	double seconds;
	size_t count;
	char *end;

	/* The list beside the file. */
	snprintf(path, sizeof(path), "%s/%s.probe", folder, name);
	file = fopen(path, "r");
	if (file == NULL)
		exit(2);
	count = 0;
	while (count < TEST_PACKETS && fgets(line, sizeof(line), file) != NULL) {
		seconds = strtod(line, &end);
		if (end == line)
			continue;
		times[count] = (int64_t)(seconds * 1000000.0 + (seconds < 0.0 ? -0.5 : 0.5));
		count++;
	}
	fclose(file);
	return count;
}

/* The times of ffmpeg's files agree with ffprobe's. */
static void
test_made_times(
	const char *folder,
	const char *name,
	int64_t tolerance)
{
	static int64_t probed[TEST_PACKETS];
	static struct test_times times;
	struct test_memory memory;
	struct media_file *file;
	unsigned char *data;
	size_t size;
	size_t count;
	size_t i;
	int64_t difference;
	int error;

	/* The file and ffprobe's list. */
	data = load(folder, name, &size);
	count = load_probe(folder, name, probed);
	error = open_memory(&memory, data, size, &file);
	test_check(error == 0, name, error, 0);
	if (error == 0) {
		/* Every packet of the only track. */
		read_times(file, 0U, &times);
		test_check(times.count == count, name, (long long)times.count, (long long)count);
		for (i = 0; i < count && i < times.count; i++) {
			difference = times.pts[i] - probed[i];
			if (difference < 0)
				difference = -difference;
			if (difference > tolerance) {
				test_check(0, name, times.pts[i], probed[i]);
				break;
			}
		}
		media_file_close(file);
	}

	/* The bytes. */
	free(data);
}

/* Every container's Opus header starts with OpusHead. */
static void
test_made_header(
	const char *folder)
{
	static const char *const names[3] = { "opus.webm", "opus.mp4", "opus.ogg" };
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	unsigned char *data;
	size_t size;
	int compared;
	int error;
	int i;

	/* Each of the three. */
	for (i = 0; i < 3; i++) {
		data = load(folder, names[i], &size);
		error = open_memory(&memory, data, size, &file);
		test_check(error == 0, names[i], error, 0);
		if (error == 0) {
			track = media_file_track(file, 0U);
			compared = -1;
			if (track->private_size == 19U)
				compared = memcmp(track->private_data, "OpusHead\x01\x02", 10U);
			test_check(compared == 0, names[i], (long long)track->private_size, 19);
			media_file_close(file);
		}
		free(data);
	}
}

/* A seek to 10 s in ffmpeg's WebM starts at or before 9.92 s. */
static void
test_made_seek(
	const char *folder)
{
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	unsigned char *data;
	size_t size;
	int error;

	/* The long file. */
	data = load(folder, "opus.webm", &size);
	error = open_memory(&memory, data, size, &file);
	test_check(error == 0, "seek open", error, 0);
	if (error == 0) {
		error = media_file_seek(file, 10000000);
		test_check(error == 0, "seek", error, 0);
		error = media_file_read(file, &packet);
		test_check(error == 0, "seek read", error, 0);
		if (error == 0) {
			test_check(packet.pts_us <= 9920000, "seek is early enough", packet.pts_us, 9920000);
			test_check(packet.pts_us > 9700000, "seek is not too early", packet.pts_us, 9700000);
		}
		media_file_close(file);
	}

	/* The bytes. */
	free(data);
}

/* ffmpeg's VP9 says BT.2020 non-constant and full range. */
static void
test_made_colour(
	const char *folder,
	const char *name)
{
	struct test_memory memory;
	struct media_file *file;
	const struct media_track *track;
	unsigned char *data;
	size_t size;
	int error;

	/* The file's track. */
	data = load(folder, name, &size);
	error = open_memory(&memory, data, size, &file);
	test_check(error == 0, name, error, 0);
	if (error == 0) {
		track = media_file_track(file, 0U);
		test_check(track->colour_present == 1, name, track->colour_present, 1);
		test_check(track->colour_matrix == 9U, name, track->colour_matrix, 9);
		test_check(track->full_range == 1, name, track->full_range, 1);
		media_file_close(file);
	}

	/* The bytes. */
	free(data);
}

/* Opens, reads and seeks a file that may be damaged. */
static void
exercise(
	const unsigned char *data,
	size_t size)
{
	struct test_memory memory;
	struct media_file *file;
	struct media_packet packet;
	int64_t times[4];
	unsigned read;
	unsigned i;
	int error;

	/* Refused files are fine; an open one is read and sought. */
	error = open_memory(&memory, data, size, &file);
	if (error != 0)
		return;

	/* Every packet, then a few seeks. */
	for (read = 0; read < 4096U; read++) {
		error = media_file_read(file, &packet);
		if (error != 0)
			break;
	}
	times[0] = 0;
	times[1] = 1000000;
	times[2] = 10000000;
	times[3] = INT64_MAX;
	for (i = 0; i < 4U; i++) {
		(void)media_file_seek(file, times[i]);
		for (read = 0; read < 16U; read++) {
			error = media_file_read(file, &packet);
			if (error != 0)
				break;
		}
	}
	media_file_close(file);
}

/* One byte changed, or the file cut, many times over. */
static void
test_damaged_file(
	const unsigned char *data,
	size_t size)
{
	unsigned char *copy;
	size_t at;
	unsigned i;

	/* A copy to damage, of exactly the file's size so that ASan sees past its end. */
	copy = malloc(size);
	if (copy == NULL)
		exit(2);
	for (i = 0; i < TEST_CASES / 8U; i++) {
		/* One changed byte. */
		memcpy(copy, data, size);
		at = test_random() % size;
		copy[at] ^= (unsigned char)(1U + test_random() % 255U);
		exercise(copy, size);
	}

	/* Cut short (a smaller allocation each time). */
	for (i = 0; i < TEST_CASES / 8U; i++) {
		at = 1U + test_random() % size;
		free(copy);
		copy = malloc(at);
		if (copy == NULL)
			exit(2);
		memcpy(copy, data, at);
		exercise(copy, at);
	}
	free(copy);
	test_check(1, "damaged files", 0, 0);
}

/* The damaged and cut files: built ones and ffmpeg's. */
static void
test_damaged(
	const char *folder)
{
	static const unsigned char tocs[3] = { 0xf0, 0xf8, 0xe0 };
	static const unsigned char six[19] = { 0, 6, 0x01, 0x38, 0, 0, 0xbb, 0x80, 0, 0, 1, 4, 2, 0, 4, 1, 2, 3, 5 };
	struct test_webm webm;
	struct test_buffer built;
	struct test_buffer body;
	unsigned char *data;
	size_t size;

	/* A built WebM with cues, delay, laces and colour. */
	webm_start(&webm);
	webm.cues = 1;
	opus_track(&webm, 6500000U, 80000000U, 0U);
	webm.tracks[1].number = 2U;
	webm.tracks[1].type = 1U;
	webm.tracks[1].codec = "V_VP9";
	webm.tracks[1].has_matrix = 1;
	webm.tracks[1].matrix = 9U;
	webm.track_count = 2U;
	webm_cluster(&webm, 0U);
	webm_frame(&webm, 2U, 0, 0U);
	webm_laced(&webm, 0, LACE_EBML, tocs, 3U);
	webm_cluster(&webm, 100U);
	webm_frame(&webm, 2U, 0, 0U);
	webm_laced(&webm, 0, LACE_XIPH, tocs, 3U);
	memset(&built, 0, sizeof(built));
	webm_build(&webm, &built);
	test_damaged_file(built.data, built.length);
	buffer_free(&built);
	webm_free(&webm);

	/* A built MP4 with a dOps of six channels. */
	memset(&body, 0, sizeof(body));
	put_number(&body, 0U, 6U);
	put_number(&body, 1U, 2U);
	put_number(&body, 0U, 8U);
	put_number(&body, 6U, 2U);
	put_number(&body, 16U, 2U);
	put_number(&body, 0U, 4U);
	put_number(&body, 48000U << 16, 4U);
	put_box(&body, "dOps", six, sizeof(six));
	memset(&built, 0, sizeof(built));
	mp4_build(&built, "soun", "Opus", &body);
	test_damaged_file(built.data, built.length);
	buffer_free(&built);
	buffer_free(&body);

	/* ffmpeg's short Opus MP4 and VP9 WebM. */
	data = load(folder, "vp9.mp4", &size);
	test_damaged_file(data, size);
	free(data);
	data = load(folder, "vp9.webm", &size);
	test_damaged_file(data, size);
	free(data);
}
