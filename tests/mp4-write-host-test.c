/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the MP4 writer (mediafile/mp4-write.c) with pictures of libmedia's
 * software H.264 encoder and sound of its AAC encoder: the files before and
 * after the finish against the container reader, ffprobe and ffmpeg, files
 * cut anywhere, a sink that fails at every write and at the syncs, the order
 * of the finish, a file above 4 GiB, the refusals and the avcC.
 *
 * tests/mp4-write-host-test.sh builds it and names a folder for the files it
 * makes on the command line.
 */

#include "userland/desktop/mediafile/mp4-write.h"
#include "userland/desktop/mediafile/mediafile.h"
#include "userland/desktop/libmedia/media-aac-encoder.h"
#include "media-private.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* The picture, the frame rate, the pictures (90 at 30 fps, then one a second) and the sound units (8.5 s). */
#define TEST_WIDTH		640U
#define TEST_HEIGHT		360U
#define TEST_PICTURES		96U
#define TEST_UNITS		399U
#define TEST_END_US		8500000LL

/* The sound: rate, channels, bit rate, and the encoder's delay in samples. */
#define TEST_RATE		48000U
#define TEST_CHANNELS		2U
#define TEST_BITRATE		128000U
#define TEST_DELAY		1024U

/* The time of the recording (2025-01-01T00:00:00Z). */
#define TEST_CREATED		1735689600LL

/* How far a read time may be from the given one (us), and the step between the lengths a file is cut to. */
#define TEST_TIME_SLACK		12LL
#define TEST_CUT_STEP		997U

/* The large file: its pictures and their bytes. */
#define TEST_LARGE_PICTURES	90U
#define TEST_LARGE_BYTES	(60U * 1024U * 1024U)

/* The most writes a sink records. */
#define TEST_CALLS		256U

/* One encoded picture or sound unit. */
struct test_sample {
	uint8_t *data;
	size_t size;
	int64_t time_us;
	int key;
};

/* One call of a sink: a write (its place and first 8 bytes) or a sync. */
struct test_call {
	int sync;
	uint64_t offset;
	size_t size;
	uint8_t first[8];
};

/*
 * A file in memory: its bytes, the calls made, the 16 bytes a write at 32
 * replaced, and the write or sync that fails (0: none).
 */
struct test_sink {
	uint8_t *data;
	size_t size;
	size_t room;
	struct test_call calls[TEST_CALLS];
	unsigned call_count;
	unsigned writes;
	unsigned syncs;
	unsigned fail_write;
	unsigned fail_sync;
	unsigned after_failure;
	int failed;
	size_t head_size;
	uint8_t old_head[16];
};

/* The checks made and the ones that failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The recording every case writes. */
static struct test_sample test_pictures[TEST_PICTURES];
static struct test_sample test_units[TEST_UNITS];
static uint8_t test_avcc[1024];
static size_t test_avcc_size;
static uint8_t test_sound_config[MEDIA_AAC_CONFIG_BYTES];

static void test_check(int ok, const char *what, long long got, long long want);
static int test_vkvideo_query(unsigned codec, struct media_encoder_info *infos, unsigned capacity, unsigned *count);
static int test_vkvideo_open(const struct media_encoder_config *config, void **state);
static int test_hevc_open(const struct media_encoder_config *config, void **state);
static void test_hevc_close(void *state);
static void test_encoder_config(struct media_encoder_config *config);
static void test_make_pictures(void);
static void test_picture_plane(uint8_t *luma, uint8_t *chroma, unsigned number);
static void test_make_sound(void);
static void test_check_avcc(const struct media_encoder *encoder);
static int test_write_at(void *context, uint64_t offset, const void *data, size_t size);
static int test_sync(void *context);
static void test_sink_init(struct test_sink *sink);
static void test_sink_free(struct test_sink *sink);
static void test_config(struct media_writer_config *config, unsigned channels);
static int test_record(struct test_sink *sink, unsigned channels, struct media_writer **writer);
static void test_compare(const uint8_t *data, size_t size, unsigned pictures, unsigned units, int whole, const char *what);
static int test_memory_read(void *context, uint64_t offset, void *data, size_t size);
static void test_cut(const uint8_t *data, size_t size, size_t head, const char *what);
static int test_save(const char *folder, const char *name, const uint8_t *data, size_t size);
static void test_tools(const char *folder, const char *name, unsigned pictures, unsigned units);
static void test_command(const char *folder, const char *command, char *output, size_t output_room);
static void test_main_case(const char *folder);
static void test_failing_writes(unsigned writes);
static void test_failing_syncs(void);
static int test_large_write(void *context, uint64_t offset, const void *data, size_t size);
static int test_large_sync(void *context);
static void test_large(const char *folder);
static void test_small(const char *folder);
static void test_refusals(void);

/* libmedia's Vulkan Video encoder is not in the test: it has no device. */
const struct media_encoder_ops media_vkvideo_encoder_ops = {
	"test-none",
	MEDIA_ENCODER_HARDWARE,
	test_vkvideo_query,
	test_vkvideo_open,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
};

/*
 * Runs every case, the files in the named folder.
 */
int
main(
	int argc,
	char **argv)
{
	/* The folder of the files. */
	if (argc != 2)
		return 2;

	/* The recording every case writes. */
	test_make_pictures();
	test_make_sound();

	/* The whole recording, then the failures, the large file, the small ones and the refusals. */
	test_main_case(argv[1]);
	test_failing_syncs();
	test_large(argv[1]);
	test_small(argv[1]);
	test_refusals();

	/* The verdict. */
	if (test_failures != 0UL) {
		printf("mp4-write-host-test: FAIL (%lu of %lu checks)\n", test_failures, test_checks);
		return 1;
	}
	printf("mp4-write-host-test: PASS (%lu checks)\n", test_checks);
	return 0;
}

/* The library's log is not needed here. */
void
media_log(
	const char *format,
	...)
{
	va_list arguments;

	/* Prints it, so that a failure says why. */
	va_start(arguments, format);
	vfprintf(stderr, format, arguments);
	va_end(arguments);
	fputc('\n', stderr);
}

/* Counts a check and prints a failed one. */
static void
test_check(
	int ok,
	const char *what,
	long long got,
	long long want)
{
	/* One more check. */
	test_checks++;
	if (ok)
		return;

	/* The first failures say what differed. */
	test_failures++;
	if (test_failures < 40UL)
		printf("FAIL: %s (got %lld, want %lld)\n", what, got, want);
}

/* The absent hardware encoder lists nothing. */
static int
test_vkvideo_query(
	unsigned codec,
	struct media_encoder_info *infos,
	unsigned capacity,
	unsigned *count)
{
	(void)codec;
	(void)infos;
	(void)capacity;

	/* No rows. */
	*count = 0;
	return 0;
}

/* And opens nothing. */
static int
test_vkvideo_open(
	const struct media_encoder_config *config,
	void **state)
{
	(void)config;
	(void)state;

	/* No device. */
	return MEDIA_PROBLEM_DEVICE;
}

/* A back end that takes an H.265 configuration and makes nothing, for the codec data's refusal. */
static int
test_hevc_open(
	const struct media_encoder_config *config,
	void **state)
{
	static int token;

	(void)config;

	/* Any state does. */
	*state = &token;
	return 0;
}

/* Its close has nothing to free. */
static void
test_hevc_close(
	void *state)
{
	(void)state;
}

/* The configuration of the test's software H.264 encoder. */
static void
test_encoder_config(
	struct media_encoder_config *config)
{
	/* 640x360 NV12 at 30 frames a second, a key frame every 60, packets with lengths. */
	memset(config, 0, sizeof(*config));
	config->codec = MEDIA_CODEC_H264;
	config->width = TEST_WIDTH;
	config->height = TEST_HEIGHT;
	config->rate_num = 30;
	config->rate_den = 1;
	config->key_interval = 60;
	config->input = MEDIA_ENCODER_INPUT_NV12;
	config->output = MEDIA_ENCODER_LENGTH_PREFIXED;
	config->allow = MEDIA_ENCODER_SOFTWARE;
}

/* Draws picture number: a ramp with a square that moves. */
static void
test_picture_plane(
	uint8_t *luma,
	uint8_t *chroma,
	unsigned number)
{
	unsigned x;
	unsigned y;
	unsigned left;

	/* The square's left edge. */
	left = (number * 6U) % (TEST_WIDTH - 64U);

	/* The luma: a coarse ramp and the square. */
	for (y = 0; y < TEST_HEIGHT; y++) {
		for (x = 0; x < TEST_WIDTH; x++) {
			luma[y * TEST_WIDTH + x] = (uint8_t)(32U + (x / 80U) * 16U);
			if (x >= left && x < left + 64U && y >= 100U && y < 164U)
				luma[y * TEST_WIDTH + x] = 220U;
		}
	}

	/* Grey chroma. */
	memset(chroma, 128, TEST_WIDTH * TEST_HEIGHT / 2U);
}

/* Encodes the pictures, their times, and takes the encoder's avcC. */
static void
test_make_pictures(void)
{
	struct media_encoder_config config;
	struct media_encoder *encoder;
	struct media_encoder_picture picture;
	struct media_encoded packet;
	uint8_t *luma;
	uint8_t *chroma;
	unsigned number;
	int64_t time_us;
	int status;

	/* The software encoder. */
	test_encoder_config(&config);
	encoder = NULL;
	status = media_encoder_create(&config, &encoder);
	test_check(status == 0, "encoder create", status, 0);
	if (status != 0)
		exit(1);

	/* 90 pictures at 30 a second, then one a second, as a still screen gives. */
	luma = malloc(TEST_WIDTH * TEST_HEIGHT);
	chroma = malloc(TEST_WIDTH * TEST_HEIGHT / 2U);
	if (luma == NULL || chroma == NULL)
		exit(1);
	for (number = 0; number < TEST_PICTURES; number++) {
		time_us = (int64_t)number * 1000000LL / 30LL;
		if (number >= 90U)
			time_us = 3000000LL + (int64_t)(number - 90U) * 1000000LL;
		test_picture_plane(luma, chroma, number);
		memset(&picture, 0, sizeof(picture));
		picture.plane[0] = luma;
		picture.plane[1] = chroma;
		picture.stride[0] = TEST_WIDTH;
		picture.stride[1] = TEST_WIDTH;
		status = media_encoder_send(encoder, &picture, time_us, 0);
		test_check(status == 0, "encoder send", status, 0);

		/* Its packet, copied. */
		status = media_encoder_receive(encoder, 0, &packet);
		test_check(status == 0, "encoder receive", status, 0);
		if (status != 0)
			exit(1);
		test_pictures[number].data = malloc(packet.size);
		if (test_pictures[number].data == NULL)
			exit(1);
		memcpy(test_pictures[number].data, packet.data, packet.size);
		test_pictures[number].size = packet.size;
		test_pictures[number].time_us = time_us;
		test_pictures[number].key = (packet.flags & MEDIA_ENCODED_KEY) != 0;
	}

	/* The codec data for the container. */
	test_check_avcc(encoder);
	media_encoder_close(encoder);
	free(luma);
	free(chroma);
}

/* Takes the avcC and checks it against the encoder's parameter sets. */
static void
test_check_avcc(
	const struct media_encoder *encoder)
{
	uint8_t sets[512];
	uint8_t want[1024];
	const uint8_t *sps;
	const uint8_t *pps;
	size_t sets_size;
	size_t length;
	size_t sps_size;
	size_t pps_size;
	size_t want_size;
	size_t i;
	int status;

	/* The parameter sets in Annex B: an SPS, then a PPS, each after a start code. */
	status = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_PARAMETER_SETS, sets, sizeof(sets), &sets_size);
	test_check(status == 0, "parameter sets", status, 0);

	/* A size too small answers the size needed, and nothing else. */
	length = 0;
	status = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_AVCC, test_avcc, 3, &length);
	test_check(status == ENOBUFS && length > 3U, "avcC ENOBUFS", status, ENOBUFS);

	/* The record. */
	status = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_AVCC, test_avcc, sizeof(test_avcc), &test_avcc_size);
	test_check(status == 0, "avcC", status, 0);
	if (status != 0)
		exit(1);
	test_check(test_avcc_size == length, "avcC size", (long long)test_avcc_size, (long long)length);

	/* Splits the two parameter sets (00 00 00 01 before each). */
	sps = sets + 4;
	pps = NULL;
	for (i = 4; i + 4U <= sets_size; i++) {
		if (sets[i] == 0 && sets[i + 1U] == 0 && sets[i + 2U] == 0 && sets[i + 3U] == 1) {
			pps = sets + i + 4U;
			break;
		}
	}
	test_check(pps != NULL, "two parameter sets", 0, 1);
	if (pps == NULL)
		exit(1);
	sps_size = (size_t)(pps - 4 - sps);
	pps_size = sets_size - (size_t)(pps - sets);

	/* The record made of them, byte by byte (ISO/IEC 14496-15, 5.3.3.1; a Constrained Baseline SPS has no extension). */
	want[0] = 1;
	want[1] = sps[1];
	want[2] = sps[2];
	want[3] = sps[3];
	want[4] = 0xff;
	want[5] = 0xe1;
	want[6] = (uint8_t)(sps_size >> 8);
	want[7] = (uint8_t)sps_size;
	memcpy(want + 8, sps, sps_size);
	want_size = 8U + sps_size;
	want[want_size++] = 1;
	want[want_size++] = (uint8_t)(pps_size >> 8);
	want[want_size++] = (uint8_t)pps_size;
	memcpy(want + want_size, pps, pps_size);
	want_size += pps_size;
	test_check(test_avcc_size == want_size, "avcC length", (long long)test_avcc_size, (long long)want_size);
	test_check(test_avcc_size == want_size && memcmp(test_avcc, want, want_size) == 0, "avcC bytes", 0, 0);
}

/* Encodes the sound: a tone, one unit of 1024 samples at a time. */
static void
test_make_sound(void)
{
	struct media_aac_encoder *encoder;
	int16_t pcm[MEDIA_AAC_FRAME_SAMPLES * TEST_CHANNELS];
	uint8_t unit[MEDIA_AAC_UNIT_MAX];
	size_t length;
	unsigned number;
	unsigned i;
	int status;

	/* The encoder and its AudioSpecificConfig. */
	encoder = NULL;
	status = media_aac_encoder_create(TEST_RATE, TEST_CHANNELS, TEST_BITRATE, &encoder);
	test_check(status == 0, "AAC create", status, 0);
	if (status != 0)
		exit(1);
	status = media_aac_audio_specific_config(encoder, test_sound_config);
	test_check(status == 0, "AAC config", status, 0);

	/* A triangle wave of about 440 Hz on both channels. */
	for (number = 0; number < TEST_UNITS; number++) {
		for (i = 0; i < MEDIA_AAC_FRAME_SAMPLES; i++) {
			pcm[i * 2U] = (int16_t)(abs((int)((number * MEDIA_AAC_FRAME_SAMPLES + i) % 109U) - 54) * 200 - 5400);
			pcm[i * 2U + 1U] = pcm[i * 2U];
		}
		status = media_aac_encode(encoder, pcm, unit, sizeof(unit), &length);
		test_check(status == 0 && length != 0U, "AAC encode", status, 0);
		test_units[number].data = malloc(length);
		if (test_units[number].data == NULL)
			exit(1);
		memcpy(test_units[number].data, unit, length);
		test_units[number].size = length;
		test_units[number].time_us = ((int64_t)number * 1024LL - (int64_t)TEST_DELAY) * 1000000LL / (int64_t)TEST_RATE;
		test_units[number].key = 1;
	}
	media_aac_encoder_destroy(encoder);
}

/* The sink's write: grows the file, records the call, and fails when told to. */
static int
test_write_at(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	struct test_sink *sink;
	struct test_call *call;
	size_t end;
	size_t room;
	uint8_t *grown;
	size_t taken;
	size_t kept;
	int fail;

	/* A writer must not write after a failure. */
	sink = context;
	if (sink->failed)
		sink->after_failure++;
	sink->writes++;
	fail = sink->writes == sink->fail_write;

	/* Records the call. */
	if (sink->call_count < TEST_CALLS) {
		call = &sink->calls[sink->call_count++];
		memset(call, 0, sizeof(*call));
		call->offset = offset;
		call->size = size;
		kept = size;
		if (kept > sizeof(call->first))
			kept = sizeof(call->first);
		memcpy(call->first, data, kept);
	}

	/* A failing write leaves half its bytes, but for the 16 bytes inside one sector. */
	taken = size;
	if (fail) {
		sink->failed = 1;
		taken = size / 2U;
		if (size == 16U)
			return ENOSPC;
	}

	/* Keeps the 16 bytes at 32 before they are replaced. */
	if (offset == 32U && size == 16U && sink->size >= 48U)
		memcpy(sink->old_head, sink->data + 32, 16);

	/* Grows the file. */
	end = (size_t)offset + taken;
	if (end > sink->room) {
		room = end * 2U + 4096U;
		grown = realloc(sink->data, room);
		if (grown == NULL)
			exit(1);
		sink->data = grown;
		sink->room = room;
	}
	if (end > sink->size) {
		if (offset > sink->size)
			memset(sink->data + sink->size, 0, (size_t)offset - sink->size);
		sink->size = end;
	}
	memcpy(sink->data + offset, data, taken);
	if (sink->writes == 1U)
		sink->head_size = size;
	if (fail)
		return ENOSPC;
	return 0;
}

/* The sink's sync: records the call, and fails when told to. */
static int
test_sync(
	void *context)
{
	struct test_sink *sink;
	struct test_call *call;

	/* Records it. */
	sink = context;
	sink->syncs++;
	if (sink->call_count < TEST_CALLS) {
		call = &sink->calls[sink->call_count++];
		memset(call, 0, sizeof(*call));
		call->sync = 1;
	}

	/* Fails when told to. */
	if (sink->syncs == sink->fail_sync) {
		sink->failed = 1;
		return EIO;
	}
	return 0;
}

/* An empty file in memory. */
static void
test_sink_init(
	struct test_sink *sink)
{
	memset(sink, 0, sizeof(*sink));
}

/* Frees the file. */
static void
test_sink_free(
	struct test_sink *sink)
{
	free(sink->data);
}

/* The configuration of the test's writer. */
static void
test_config(
	struct media_writer_config *config,
	unsigned channels)
{
	/* The pictures, and the sound when there is one. */
	memset(config, 0, sizeof(*config));
	config->width = TEST_WIDTH;
	config->height = TEST_HEIGHT;
	config->avcc = test_avcc;
	config->avcc_size = test_avcc_size;
	config->channels = channels;
	config->created = TEST_CREATED;
	if (channels == 0U)
		return;
	config->sample_rate = TEST_RATE;
	config->sound_config = test_sound_config;
	config->sound_config_size = sizeof(test_sound_config);
	config->sound_bitrate = TEST_BITRATE;
	config->sound_delay = TEST_DELAY;
}

/*
 * Writes the whole recording to a sink, the sound of each picture's time
 * before the picture, and finishes it.  Returns the first error; after one,
 * checks that every call answers it.
 */
static int
test_record(
	struct test_sink *sink,
	unsigned channels,
	struct media_writer **writer)
{
	struct media_writer_sink calls;
	struct media_writer_config config;
	unsigned picture;
	unsigned unit;
	unsigned units;
	int first;
	int status;

	/* Opens the file. */
	calls.write_at = test_write_at;
	calls.sync = test_sync;
	calls.context = sink;
	test_config(&config, channels);
	*writer = NULL;
	status = media_writer_open(&calls, &config, writer);
	if (status != 0)
		return status;

	/* Each picture, after the sound up to its time. */
	first = 0;
	unit = 0;
	units = TEST_UNITS;
	if (channels == 0U)
		units = 0;
	for (picture = 0; picture < TEST_PICTURES; picture++) {
		while (unit < units && (int64_t)unit * 1024LL * 1000000LL / (int64_t)TEST_RATE <= test_pictures[picture].time_us) {
			status = media_writer_sound(*writer, test_units[unit].data, test_units[unit].size);
			if (first != 0)
				test_check(status == first, "sound after a failure", status, first);
			if (status != 0 && first == 0)
				first = status;
			unit++;
		}
		status = media_writer_picture(*writer, test_pictures[picture].data, test_pictures[picture].size,
		    test_pictures[picture].time_us, test_pictures[picture].key);
		if (first != 0)
			test_check(status == first, "picture after a failure", status, first);
		if (status != 0 && first == 0)
			first = status;
	}

	/* The sound after the last picture. */
	while (unit < units) {
		status = media_writer_sound(*writer, test_units[unit].data, test_units[unit].size);
		if (first != 0)
			test_check(status == first, "sound after a failure", status, first);
		if (status != 0 && first == 0)
			first = status;
		unit++;
	}

	/* The finish. */
	status = media_writer_finish(*writer, TEST_END_US);
	if (first != 0)
		test_check(status == first, "finish after a failure", status, first);
	if (first == 0)
		first = status;
	return first;
}

/* A file held in memory, as a source of the reader. */
struct test_memory {
	const uint8_t *data;
	size_t size;
};

/* Reads bytes of it. */
static int
test_memory_read(
	void *context,
	uint64_t offset,
	void *data,
	size_t size)
{
	const struct test_memory *memory;

	/* Past the end. */
	memory = context;
	if (offset > memory->size || size > memory->size - offset)
		return EINVAL;

	/* The bytes. */
	memcpy(data, memory->data + offset, size);
	return 0;
}

/*
 * Reads a file and compares its samples with the recording's first ones; a
 * whole comparison wants every one of them and the codecs' private data.
 */
static void
test_compare(
	const uint8_t *data,
	size_t size,
	unsigned pictures,
	unsigned units,
	int whole,
	const char *what)
{
	struct test_memory memory;
	struct media_source source;
	struct media_file *file;
	struct media_packet packet;
	const struct media_track *track;
	const struct test_sample *want;
	unsigned counts[2];
	unsigned limits[2];
	unsigned tracks;
	unsigned want_tracks;
	int64_t difference;
	int status;

	/* Opens it. */
	memory.data = data;
	memory.size = size;
	source.read_at = test_memory_read;
	source.context = &memory;
	source.size = size;
	file = NULL;
	status = media_file_open_source(&source, &file);
	test_check(status == 0, what, status, 0);
	if (status != 0)
		return;

	/* The tracks. */
	tracks = media_file_track_count(file);
	want_tracks = 1;
	if (units != 0U)
		want_tracks = 2;
	test_check(tracks == want_tracks, "tracks", tracks, want_tracks);
	if (whole && tracks != 0U) {
		track = media_file_track(file, 0);
		test_check(track->codec == MEDIA_CODEC_H264 && track->width == TEST_WIDTH && track->height == TEST_HEIGHT,
		    "picture track", track->codec, MEDIA_CODEC_H264);
		test_check(track->private_size == test_avcc_size &&
		    memcmp(track->private_data, test_avcc, test_avcc_size) == 0, "picture private data", 0, 0);
	}
	if (whole && tracks > 1U) {
		track = media_file_track(file, 1);
		test_check(track->codec == MEDIA_CODEC_AAC && track->sample_rate == TEST_RATE && track->channels == TEST_CHANNELS,
		    "sound track", track->codec, MEDIA_CODEC_AAC);
		test_check(track->private_size == sizeof(test_sound_config) &&
		    memcmp(track->private_data, test_sound_config, sizeof(test_sound_config)) == 0, "sound private data", 0, 0);
	}

	/* Every packet, against the recording's sample of the same number of its track. */
	counts[0] = 0;
	counts[1] = 0;
	limits[0] = pictures;
	limits[1] = units;
	for (;;) {
		status = media_file_read(file, &packet);
		if (status != 0)
			break;
		if (packet.track > 1U || counts[packet.track] >= limits[packet.track]) {
			test_check(0, "a packet too many", packet.track, 0);
			break;
		}
		if (packet.track == 1U)
			want = &test_units[counts[1]];
		else
			want = &test_pictures[counts[0]];
		test_check(packet.size == want->size && memcmp(packet.data, want->data, want->size) == 0,
		    "packet bytes", (long long)packet.size, (long long)want->size);
		difference = packet.pts_us - want->time_us;
		test_check(difference <= TEST_TIME_SLACK && difference >= -TEST_TIME_SLACK, "packet time", packet.pts_us, want->time_us);
		test_check((packet.keyframe != 0) == (want->key != 0), "packet key", packet.keyframe, want->key);
		counts[packet.track]++;
	}

	/* A whole file has every sample. */
	if (whole) {
		test_check(counts[0] == pictures, "pictures read", counts[0], pictures);
		test_check(counts[1] == units, "units read", counts[1], units);
	}
	media_file_close(file);
}

/* Cuts a file to every length a step apart: each with its whole head opens, with samples that are the first ones given. */
static void
test_cut(
	const uint8_t *data,
	size_t size,
	size_t head,
	const char *what)
{
	struct test_memory memory;
	struct media_source source;
	struct media_file *file;
	size_t length;
	int status;

	/* Every length, and the whole. */
	length = 0;
	for (;;) {
		memory.data = data;
		memory.size = length;
		source.read_at = test_memory_read;
		source.context = &memory;
		source.size = length;
		file = NULL;
		status = media_file_open_source(&source, &file);
		if (status == 0)
			media_file_close(file);
		if (length >= head) {
			test_check(status == 0, what, status, 0);
			if (status == 0)
				test_compare(data, length, TEST_PICTURES, TEST_UNITS, 0, what);
		}
		if (length == size)
			break;
		length += TEST_CUT_STEP;
		if (length > size)
			length = size;
	}
}

/* Writes a file of the test into the folder. */
static int
test_save(
	const char *folder,
	const char *name,
	const uint8_t *data,
	size_t size)
{
	char path[1024];
	FILE *out;
	size_t written;

	/* The file. */
	snprintf(path, sizeof(path), "%s/%s", folder, name);
	out = fopen(path, "wb");
	if (out == NULL)
		return errno;
	written = fwrite(data, 1, size, out);
	fclose(out);
	if (written != size)
		return EIO;
	return 0;
}

/* Runs a command in the folder, keeping its output; its error output must be empty. */
static void
test_command(
	const char *folder,
	const char *command,
	char *output,
	size_t output_room)
{
	char line[2048];
	char path[1024];
	struct stat information;
	FILE *pipe_file;
	long long errors;
	size_t length;
	int status;

	/* The command, its errors into a file. */
	snprintf(line, sizeof(line), "cd '%s' && %s 2>errors.txt", folder, command);
	pipe_file = popen(line, "r");
	test_check(pipe_file != NULL, "popen", 0, 0);
	if (pipe_file == NULL)
		return;
	length = fread(output, 1, output_room - 1U, pipe_file);
	output[length] = '\0';
	status = pclose(pipe_file);
	test_check(status == 0, "command", status, 0);

	/* Nothing on the error output. */
	snprintf(path, sizeof(path), "%s/errors.txt", folder);
	errors = -1;
	status = stat(path, &information);
	if (status == 0)
		errors = (long long)information.st_size;
	test_check(errors == 0, command, errors, 0);
}

/* ffprobe reads a file without a warning, with every sample, in BT.709; ffmpeg decodes it without an error. */
static void
test_tools(
	const char *folder,
	const char *name,
	unsigned pictures,
	unsigned units)
{
	char command[1024];
	char output[4096];
	char want[128];

	/* The streams as ffprobe counts them. */
	snprintf(command, sizeof(command),
	    "ffprobe -v warning -count_packets -show_entries stream=codec_type,nb_frames,nb_read_packets,color_space"
	    " -show_entries format_tags=creation_time -of compact %s", name);
	test_command(folder, command, output, sizeof(output));
	snprintf(want, sizeof(want), "codec_type=video|color_space=bt709|nb_frames=%u|nb_read_packets=%u", pictures, pictures);
	test_check(strstr(output, want) != NULL, "ffprobe's picture stream", 0, pictures);
	if (units != 0U) {
		snprintf(want, sizeof(want), "nb_frames=%u|nb_read_packets=%u", units, units);
		test_check(strstr(output, "codec_type=audio") != NULL && strstr(output, want) != NULL, "ffprobe's sound stream", 0, units);
	}
	test_check(strstr(output, "tag:creation_time=2025-01-01T00:00:00.000000Z") != NULL, "creation time", 0, 1);
	if (strstr(output, "codec_type=video") == NULL)
		printf("%s", output);

	/* Every frame decodes. */
	snprintf(command, sizeof(command), "ffmpeg -v error -nostdin -i %s -f null -", name);
	test_command(folder, command, output, sizeof(output));
}

/* The whole recording: the finish's order, the files before and after it, cuts, and failing writes. */
static void
test_main_case(
	const char *folder)
{
	struct test_sink sink;
	struct media_writer *writer;
	const struct test_call *calls;
	uint8_t *appended;
	size_t index_at;
	unsigned count;
	int status;

	/* The recording. */
	test_sink_init(&sink);
	writer = NULL;
	status = test_record(&sink, TEST_CHANNELS, &writer);
	test_check(status == 0, "record", status, 0);
	if (status != 0)
		return;
	test_check(media_writer_size(writer) == sink.size, "size after the finish", (long long)media_writer_size(writer), (long long)sink.size);

	/* After the finish nothing more is taken. */
	status = media_writer_picture(writer, test_pictures[0].data, test_pictures[0].size, 20000000, 1);
	test_check(status == EINVAL, "picture after the finish", status, EINVAL);
	status = media_writer_sound(writer, test_units[0].data, test_units[0].size);
	test_check(status == EINVAL, "sound after the finish", status, EINVAL);
	status = media_writer_finish(writer, TEST_END_US);
	test_check(status == EINVAL, "finish after the finish", status, EINVAL);
	media_writer_close(writer);

	/* The finish ends with: the movie box, a sync, the 16 bytes at 32, a sync. */
	count = sink.call_count;
	test_check(count >= 4U && count < TEST_CALLS, "calls", count, 4);
	if (count < 4U)
		return;
	calls = sink.calls + count - 4U;
	test_check(!calls[0].sync && memcmp(calls[0].first + 4, "moov", 4) == 0, "movie box write", calls[0].sync, 0);
	test_check(calls[1].sync, "first sync", calls[1].sync, 1);
	test_check(!calls[2].sync && calls[2].offset == 32U && calls[2].size == 16U, "head write", (long long)calls[2].offset, 32);
	test_check(memcmp(calls[2].first, "\0\0\0\1mdat", 8) == 0, "head bytes", 0, 0);
	test_check(calls[3].sync, "last sync", calls[3].sync, 1);
	index_at = (size_t)calls[0].offset;

	/* The file before the head was rewritten: the fragments and the appended movie box. */
	appended = malloc(sink.size);
	if (appended == NULL)
		return;
	memcpy(appended, sink.data, sink.size);
	memcpy(appended + 32, sink.old_head, 16);

	/* The files before and after the finish have every sample. */
	test_compare(appended, index_at, TEST_PICTURES, TEST_UNITS, 1, "fragmented file");
	test_compare(sink.data, sink.size, TEST_PICTURES, TEST_UNITS, 1, "finished file");

	/* The finished file with ffprobe and ffmpeg. */
	status = test_save(folder, "whole.mp4", sink.data, sink.size);
	test_check(status == 0, "save", status, 0);
	status = test_save(folder, "fragments.mp4", appended, index_at);
	test_check(status == 0, "save", status, 0);
	test_tools(folder, "whole.mp4", TEST_PICTURES, TEST_UNITS);

	/* Cut anywhere, before and after the movie box of the whole file. */
	test_cut(appended, index_at, sink.head_size, "cut fragments");
	test_cut(appended, sink.size, sink.head_size, "cut before the head");

	/* A failure at each write. */
	test_failing_writes(sink.writes);
	free(appended);
	test_sink_free(&sink);
}

/* Each write fails in turn: the error stays, and the file cut at the size reads. */
static void
test_failing_writes(
	unsigned writes)
{
	struct test_sink sink;
	struct media_writer *writer;
	uint64_t size;
	unsigned number;
	int status;

	/* Write number fails. */
	for (number = 1; number <= writes; number++) {
		test_sink_init(&sink);
		sink.fail_write = number;
		writer = NULL;
		status = test_record(&sink, TEST_CHANNELS, &writer);
		test_check(status == ENOSPC, "failing write", status, ENOSPC);
		test_check(sink.after_failure == 0U, "writes after a failure", sink.after_failure, 0);
		if (writer == NULL) {
			test_check(number == 1U, "failing open", number, 1);
			test_sink_free(&sink);
			continue;
		}

		/* The file up to the size answered. */
		size = media_writer_size(writer);
		test_check(size >= sink.head_size && size <= sink.size, "size after a failure", (long long)size, (long long)sink.size);
		if (size <= sink.size)
			test_compare(sink.data, (size_t)size, TEST_PICTURES, TEST_UNITS, 0, "file cut at the size");
		media_writer_close(writer);
		test_sink_free(&sink);
	}
}

/* Each sync of the finish fails in turn: the file cut at the size has every sample. */
static void
test_failing_syncs(void)
{
	struct test_sink sink;
	struct media_writer *writer;
	uint64_t size;
	unsigned number;
	int status;

	/* The first and the last sync. */
	for (number = 1; number <= 2U; number++) {
		test_sink_init(&sink);
		sink.fail_sync = number;
		writer = NULL;
		status = test_record(&sink, TEST_CHANNELS, &writer);
		test_check(status == EIO, "failing sync", status, EIO);
		if (writer != NULL) {
			size = media_writer_size(writer);
			test_check(size <= sink.size, "size after a failed sync", (long long)size, (long long)sink.size);
			if (number == 2U)
				test_check(size == sink.size, "whole file after the head", (long long)size, (long long)sink.size);
			if (size <= sink.size)
				test_compare(sink.data, (size_t)size, TEST_PICTURES, TEST_UNITS, 1, "file after a failed sync");
			media_writer_close(writer);
		}
		test_sink_free(&sink);
	}
}

/* A sparse file's write: blocks of zeros are left as holes. */
static int
test_large_write(
	void *context,
	uint64_t offset,
	const void *data,
	size_t size)
{
	static const uint8_t zeros[65536];
	const uint8_t *bytes;
	struct stat information;
	size_t done;
	size_t block;
	ssize_t written;
	int descriptor;
	int compared;
	int status;

	/* Each block with a byte of its own is written. */
	descriptor = *(int *)context;
	bytes = data;
	done = 0;
	while (done < size) {
		block = size - done;
		if (block > sizeof(zeros))
			block = sizeof(zeros);
		compared = memcmp(bytes + done, zeros, block);
		if (compared != 0) {
			written = pwrite(descriptor, bytes + done, block, (off_t)(offset + done));
			if (written != (ssize_t)block)
				return EIO;
		}
		done += block;
	}

	/* The file reaches the write's end. */
	status = fstat(descriptor, &information);
	if (status != 0)
		return errno;
	if ((uint64_t)information.st_size >= offset + size)
		return 0;
	status = ftruncate(descriptor, (off_t)(offset + size));
	if (status != 0)
		return errno;
	return 0;
}

/* Nothing to make durable in the test. */
static int
test_large_sync(
	void *context)
{
	(void)context;
	return 0;
}

/* A file above 4 GiB: its last sample is read at its place. */
static void
test_large(
	const char *folder)
{
	struct media_writer_sink calls;
	struct media_writer_config config;
	struct media_writer *writer;
	struct media_file *file;
	struct media_packet packet;
	char path[1024];
	uint8_t *picture;
	unsigned number;
	unsigned count;
	int descriptor;
	int status;
	int key;

	/* The sparse file. */
	snprintf(path, sizeof(path), "%s/large.mp4", folder);
	descriptor = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	test_check(descriptor >= 0, "large file", errno, 0);
	picture = calloc(1, TEST_LARGE_BYTES);
	if (descriptor < 0 || picture == NULL)
		return;
	calls.write_at = test_large_write;
	calls.sync = test_large_sync;
	calls.context = &descriptor;
	test_config(&config, 0);
	writer = NULL;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == 0, "large open", status, 0);

	/* The pictures, the last with bytes of its own at both ends. */
	for (number = 0; number < TEST_LARGE_PICTURES && status == 0; number++) {
		key = number == 0U || number == TEST_LARGE_PICTURES - 1U;
		if (number == TEST_LARGE_PICTURES - 1U) {
			memcpy(picture, "first bytes of the last", 23);
			memcpy(picture + TEST_LARGE_BYTES - 22U, "last bytes of the last", 22);
		}
		status = media_writer_picture(writer, picture, TEST_LARGE_BYTES, (int64_t)number * 1000000LL / 30LL, key);
	}
	test_check(status == 0, "large pictures", status, 0);
	status = media_writer_finish(writer, 3000000);
	test_check(status == 0, "large finish", status, 0);
	test_check(media_writer_size(writer) > 4294967296ULL, "above 4 GiB", (long long)media_writer_size(writer), 4294967296LL);
	media_writer_close(writer);
	close(descriptor);

	/* Read back: every picture, the last one the bytes given. */
	file = NULL;
	status = media_file_open(path, &file);
	test_check(status == 0, "large read", status, 0);
	if (status == 0) {
		count = 0;
		for (;;) {
			status = media_file_read(file, &packet);
			if (status != 0)
				break;
			test_check(packet.size == TEST_LARGE_BYTES, "large packet", (long long)packet.size, TEST_LARGE_BYTES);
			count++;
			if (count == TEST_LARGE_PICTURES && packet.size == TEST_LARGE_BYTES)
				test_check(memcmp(packet.data, picture, TEST_LARGE_BYTES) == 0, "last picture's bytes", 0, 0);
		}
		test_check(count == TEST_LARGE_PICTURES, "large pictures read", count, TEST_LARGE_PICTURES);
		media_file_close(file);
	}
	free(picture);
}

/* A file without sound, a file of one picture, and a file of none. */
static void
test_small(
	const char *folder)
{
	struct media_writer_sink calls;
	struct media_writer_config config;
	struct media_writer *writer;
	struct test_sink sink;
	char output[256];
	size_t head;
	int status;

	/* Without sound: the pictures alone. */
	test_sink_init(&sink);
	writer = NULL;
	status = test_record(&sink, 0, &writer);
	test_check(status == 0, "record without sound", status, 0);
	if (status == 0) {
		status = media_writer_sound(writer, test_units[0].data, test_units[0].size);
		test_check(status == EINVAL, "sound in a file without sound", status, EINVAL);
		test_compare(sink.data, sink.size, TEST_PICTURES, 0, 1, "file without sound");
		status = test_save(folder, "silent.mp4", sink.data, sink.size);
		test_check(status == 0, "save", status, 0);
		test_tools(folder, "silent.mp4", TEST_PICTURES, 0);
	}
	media_writer_close(writer);
	test_sink_free(&sink);

	/* One picture, ended at its own time: it lasts 1/30 s. */
	calls.write_at = test_write_at;
	calls.sync = test_sync;
	calls.context = &sink;
	test_sink_init(&sink);
	test_config(&config, TEST_CHANNELS);
	writer = NULL;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == 0, "open", status, 0);
	status = media_writer_picture(writer, test_pictures[0].data, test_pictures[0].size, 0, 1);
	test_check(status == 0, "one picture", status, 0);
	status = media_writer_sound(writer, test_units[0].data, test_units[0].size);
	test_check(status == 0, "one unit", status, 0);
	status = media_writer_finish(writer, 0);
	test_check(status == 0, "finish one picture", status, 0);
	media_writer_close(writer);
	status = test_save(folder, "one.mp4", sink.data, sink.size);
	test_check(status == 0, "save", status, 0);

	/* The picture lasts 3000 of 90000. */
	test_command(folder, "ffprobe -v warning -select_streams v -show_entries stream=duration_ts -of csv=p=0 one.mp4",
	    output, sizeof(output));
	test_check(strcmp(output, "3000\n") == 0, "one picture's length", atoi(output), 3000);
	test_compare(sink.data, sink.size, 1, 1, 1, "one picture");
	test_sink_free(&sink);

	/* No picture: ENODATA, and nothing added. */
	test_sink_init(&sink);
	writer = NULL;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == 0, "open", status, 0);
	head = sink.size;
	status = media_writer_sound(writer, test_units[0].data, test_units[0].size);
	test_check(status == 0, "sound alone", status, 0);
	status = media_writer_finish(writer, TEST_END_US);
	test_check(status == ENODATA, "finish without pictures", status, ENODATA);
	test_check(sink.size == head && sink.syncs == 0U, "nothing added", (long long)sink.size, (long long)head);
	test_check(media_writer_size(writer) == head, "size without pictures", (long long)media_writer_size(writer), (long long)head);
	media_writer_close(writer);
	test_sink_free(&sink);
}

/* The arguments the writer refuses, and the codec data of an H.265 encoder. */
static void
test_refusals(void)
{
	static const struct media_encoder_ops hevc_ops = {
		"test-hevc", MEDIA_ENCODER_SOFTWARE, test_vkvideo_query, test_hevc_open,
		NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, test_hevc_close,
	};
	static const struct media_encoder_ops *const hevc_table[] = {&hevc_ops, NULL};
	struct media_writer_sink calls;
	struct media_writer_config config;
	struct media_writer *writer;
	struct media_encoder_config encoder_config;
	struct media_encoder *encoder;
	struct test_sink sink;
	uint8_t record[16];
	size_t length;
	int status;

	/* The configurations refused. */
	test_sink_init(&sink);
	calls.write_at = test_write_at;
	calls.sync = test_sync;
	calls.context = &sink;
	writer = NULL;
	test_config(&config, TEST_CHANNELS);
	config.width = 0;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "width 0", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.height = 65536;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "height 65536", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.avcc_size = 6;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "avcC of 6", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.avcc_size = 1025;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "avcC of 1025", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.channels = 3;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "3 channels", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.sound_config_size = 65;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "sound configuration of 65", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.sound_config_size = 0;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "sound configuration of 0", status, EINVAL);
	test_config(&config, TEST_CHANNELS);
	config.sample_rate = 0;
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == EINVAL, "rate 0", status, EINVAL);
	test_check(sink.writes == 0U && writer == NULL, "nothing written", sink.writes, 0);

	/* The first picture: at time 0 and a key; then later times only. */
	test_config(&config, TEST_CHANNELS);
	status = media_writer_open(&calls, &config, &writer);
	test_check(status == 0, "open", status, 0);
	status = media_writer_picture(writer, test_pictures[0].data, test_pictures[0].size, 1000, 1);
	test_check(status == EINVAL, "first picture not at 0", status, EINVAL);
	status = media_writer_picture(writer, test_pictures[0].data, test_pictures[0].size, 0, 0);
	test_check(status == EINVAL, "first picture not a key", status, EINVAL);
	status = media_writer_picture(writer, test_pictures[0].data, 0, 0, 1);
	test_check(status == EINVAL, "picture of 0 bytes", status, EINVAL);
	status = media_writer_picture(writer, test_pictures[0].data, test_pictures[0].size, 0, 1);
	test_check(status == 0, "first picture", status, 0);
	status = media_writer_picture(writer, test_pictures[1].data, test_pictures[1].size, 0, 0);
	test_check(status == EINVAL, "same time", status, EINVAL);
	status = media_writer_picture(writer, test_pictures[1].data, test_pictures[1].size, 66667, 0);
	test_check(status == 0, "later picture", status, 0);
	status = media_writer_picture(writer, test_pictures[2].data, test_pictures[2].size, 33333, 0);
	test_check(status == EINVAL, "time going back", status, EINVAL);
	status = media_writer_sound(writer, test_units[0].data, 0);
	test_check(status == EINVAL, "sound of 0 bytes", status, EINVAL);
	media_writer_close(writer);
	media_writer_close(NULL);
	test_sink_free(&sink);

	/* An H.265 encoder has no avcC. */
	test_encoder_config(&encoder_config);
	encoder_config.codec = MEDIA_CODEC_HEVC;
	encoder = NULL;
	status = media_encoding_create(hevc_table, &encoder_config, &encoder);
	test_check(status == 0, "H.265 encoder", status, 0);
	if (status == 0) {
		status = media_encoder_codec_data(encoder, MEDIA_CODEC_DATA_AVCC, record, sizeof(record), &length);
		test_check(status == ENOTSUP, "avcC of H.265", status, ENOTSUP);
		media_encoder_close(encoder);
	}
}
