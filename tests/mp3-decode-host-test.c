/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks libmedia's MP3 decoder and the engine's playing of MP3
 * (tests/mp3-decode-host-test.sh makes the files and ffmpeg's reading of
 * them in the folder named on the command line):
 *
 *   mp3-decode-host-test decode DIR NAMES...	against ffmpeg's samples, and
 *						the seeks, cut packets and damage
 *   mp3-decode-host-test refuse DIR		Layer II and the free format
 *   mp3-decode-host-test change DIR		channels and rate changing
 *   mp3-decode-host-test fuzz DIR COUNT	broken and cut files
 *   mp3-decode-host-test engine DIR		the engine's feed of MP3 packets
 *   mp3-decode-host-test dump IN OUT		the samples of IN's frames, raw
 */

#include "userland/desktop/libmedia/media.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* The frames taken from a decoder at once. */
#define TEST_BLOCK		4096U

/* The most frames a test file gives. */
#define TEST_PACKETS		60000U

/* The samples compared after a seek. */
#define TEST_SEEK_SAMPLES	3000U

/* The seek times tried. */
#define TEST_SEEKS		50U

/* The frames the reader starts before a seek's target. */
#define TEST_PREROLL		32U

/* One packet of a file, copied out of the reader. */
struct test_packet {
	unsigned char *data;
	size_t size;
	int64_t pts_us;
};

/* A file's packets and its track. */
struct test_stream {
	struct media_track track;
	struct test_packet packets[TEST_PACKETS];
	size_t count;
};

/* A growing run of stereo samples. */
struct test_sound {
	int16_t *samples;
	size_t frames;
	size_t room;
};

/* The checks made and failed. */
static unsigned long test_checks;
static unsigned long test_failures;

/* The engine's sink and feed. */
static pthread_mutex_t test_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t test_written;
static unsigned long test_gaps;
static const struct test_stream *test_feed_stream;
static size_t test_feed_next;

/* Counts one check and tells a failed one. */
static void
check(
	int passed,
	const char *text,
	const char *name)
{
	test_checks++;
	if (passed)
		return;
	test_failures++;
	printf("FAIL: %s: %s\n", name, text);
}

/* Reads a whole file; returns NULL when it cannot. */
static void *
read_whole(
	const char *path,
	size_t *size)
{
	FILE *input;
	void *bytes;
	long length;

	*size = 0U;
	input = fopen(path, "rb");
	if (input == NULL)
		return NULL;
	fseek(input, 0L, SEEK_END);
	length = ftell(input);
	rewind(input);
	bytes = malloc((size_t)length + 1U);
	if (bytes != NULL && fread(bytes, 1U, (size_t)length, input) == (size_t)length)
		*size = (size_t)length;
	fclose(input);
	return bytes;
}

/* Writes bytes to a file. */
static void
write_whole(
	const char *path,
	const void *bytes,
	size_t size)
{
	FILE *output;

	output = fopen(path, "wb");
	if (output == NULL) {
		printf("cannot write %s\n", path);
		exit(2);
	}
	fwrite(bytes, 1U, size, output);
	fclose(output);
}

/* Lets a stream's packets go. */
static void
stream_free(
	struct test_stream *stream)
{
	size_t i;

	for (i = 0U; i < stream->count; i++)
		free(stream->packets[i].data);
	stream->count = 0U;
}

/* Adds a copy of a packet to a stream. */
static void
stream_add(
	struct test_stream *stream,
	const unsigned char *data,
	size_t size,
	int64_t pts_us)
{
	struct test_packet *packet;

	if (stream->count >= TEST_PACKETS)
		return;
	packet = &stream->packets[stream->count];
	packet->data = malloc(size + 1U);
	if (packet->data == NULL)
		exit(2);
	memcpy(packet->data, data, size);
	packet->size = size;
	packet->pts_us = pts_us;
	stream->count++;
}

/* Reads a file's first audio track and all its packets; returns the reader's error. */
static int
stream_read(
	const char *path,
	struct test_stream *stream)
{
	struct media_file *file;
	struct media_packet packet;
	const struct media_track *track;
	int status;

	stream->count = 0U;
	memset(&stream->track, 0, sizeof(stream->track));
	status = media_file_open(path, &file);
	if (status != 0)
		return status;
	track = media_file_track(file, 0U);
	if (track == NULL) {
		media_file_close(file);
		return EINVAL;
	}
	stream->track = *track;
	stream->track.private_data = NULL;
	stream->track.private_size = 0U;
	for (;;) {
		status = media_file_read(file, &packet);
		if (status != 0)
			break;
		stream_add(stream, packet.data, packet.size, packet.pts_us);
	}
	media_file_close(file);
	if (status == ENODATA)
		status = 0;
	return status;
}

/* Makes room for more frames. */
static void
sound_room(
	struct test_sound *sound,
	size_t frames)
{
	if (sound->frames + frames <= sound->room)
		return;
	sound->room = (sound->frames + frames) * 2U;
	sound->samples = realloc(sound->samples, sound->room * 2U * sizeof(int16_t));
	if (sound->samples == NULL)
		exit(2);
}

/* Takes every block the decoder has ready; returns a negative errno value on its failure. */
static int
sound_drain(
	struct media_decoder *decoder,
	uint32_t rate,
	struct test_sound *sound)
{
	int64_t time_us;
	size_t frames;
	int ready;

	for (;;) {
		ready = media_decoder_receive(decoder, &time_us);
		if (ready <= 0)
			return ready;
		for (;;) {
			sound_room(sound, TEST_BLOCK);
			frames = media_decoder_sound(decoder, sound->samples + sound->frames * 2U, TEST_BLOCK, rate);
			if (frames == 0U)
				break;
			sound->frames += frames;
		}
	}
}

/* Sends one packet, taking sound while the decoder is full. */
static int
send_packet(
	struct media_decoder *decoder,
	const struct media_packet *packet,
	uint32_t rate,
	struct test_sound *sound)
{
	int status;
	int ready;
	unsigned round;

	for (round = 0U; round < 100000U; round++) {
		status = media_decoder_send(decoder, packet);
		if (status != EAGAIN)
			return status;
		ready = sound_drain(decoder, rate, sound);
		if (ready < 0)
			return -ready;
	}
	return EDEADLK;
}

/* Sends a stream's packets from first, then the end, and collects the sound (at most limit frames, 0 for all). */
static int
decode_from(
	struct media_decoder *decoder,
	const struct test_stream *stream,
	size_t first,
	uint32_t rate,
	size_t limit,
	struct test_sound *sound)
{
	struct media_packet packet;
	size_t i;
	int status;
	int ready;

	for (i = first; i < stream->count; i++) {
		memset(&packet, 0, sizeof(packet));
		packet.data = stream->packets[i].data;
		packet.size = stream->packets[i].size;
		packet.pts_us = stream->packets[i].pts_us;
		packet.keyframe = 1;
		status = send_packet(decoder, &packet, rate, sound);
		if (status != 0)
			return status;
		ready = sound_drain(decoder, rate, sound);
		if (ready < 0)
			return -ready;
		if (limit != 0U && sound->frames >= limit)
			return 0;
	}
	status = send_packet(decoder, NULL, rate, sound);
	if (status != 0)
		return status;
	ready = sound_drain(decoder, rate, sound);
	if (ready < 0)
		return -ready;
	return 0;
}

/* Decodes a whole stream with a fresh decoder; raw leaves the container's trim and times out (every frame's samples). */
static int
decode_all(
	const struct test_stream *stream,
	int raw,
	uint32_t rate,
	struct test_sound *sound)
{
	struct media_decoder *decoder;
	struct media_track track;
	struct test_stream *shifted;
	size_t i;
	int status;

	sound->frames = 0U;
	track = stream->track;
	if (raw)
		track.end_us = 0;
	status = media_decoder_open(&track, &decoder);
	if (status != 0)
		return status;
	shifted = malloc(sizeof(*shifted));
	if (shifted == NULL)
		exit(2);
	*shifted = *stream;
	if (raw && stream->count != 0U) {
		for (i = 0U; i < shifted->count; i++)
			shifted->packets[i].pts_us -= stream->packets[0].pts_us;
	}
	status = media_decoder_trim(decoder, 0);
	if (status == 0)
		status = decode_from(decoder, shifted, 0U, rate, 0U, sound);
	media_decoder_close(decoder);
	free(shifted);
	return status;
}

/* ffmpeg's float samples as the decoder rounds its own. */
static int16_t
reference_sample(
	float value)
{
	long result;

	if (value >= 1.0f)
		return 32767;
	if (value <= -1.0f)
		return -32768;
	result = (long)floor((double)value * 32768.0 + 0.5);
	if (result > 32767)
		result = 32767;
	return (int16_t)result;
}

/* Compares the sound with ffmpeg's float samples of the named channels; returns the largest difference, or -1 on the counts. */
static long
compare_reference(
	const struct test_sound *sound,
	const char *path,
	unsigned channels,
	double *rms,
	size_t *reference_frames)
{
	float *reference;
	size_t size;
	size_t frames;
	size_t common;
	size_t i;
	unsigned side;
	long difference;
	long most;
	double sum;

	reference = read_whole(path, &size);
	frames = size / (channels * sizeof(float));
	*reference_frames = frames;
	common = frames;
	if (sound->frames < common)
		common = sound->frames;
	most = 0;
	sum = 0.0;
	for (i = 0U; i < common; i++) {
		for (side = 0U; side < 2U; side++) {
			difference = (long)sound->samples[i * 2U + side] -
				     (long)reference_sample(reference[i * channels + (side % channels)]);
			sum += (double)difference * (double)difference;
			if (difference < 0)
				difference = -difference;
			if (difference > most)
				most = difference;
		}
	}
	free(reference);
	*rms = 0.0;
	if (common != 0U)
		*rms = sqrt(sum / (double)(common * 2U));
	return most;
}

/* The full decoded sound against what a seek to each of many times gives. */
static void
check_seeks(
	const char *path,
	const char *name,
	const struct test_stream *stream,
	const struct test_sound *full,
	uint32_t rate)
{
	struct media_file *file;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound part = { NULL, 0U, 0U };
	struct media_track track;
	unsigned attempt;
	size_t at;
	size_t offset;
	size_t i;
	size_t count;
	int64_t time_us;
	int64_t length_us;
	int status;
	int shift;
	int matched;
	int ready;
	unsigned failed;

	status = media_file_open(path, &file);
	check(status == 0, "seek: the file opens", name);
	if (status != 0)
		return;
	track = stream->track;
	length_us = (int64_t)full->frames * 1000000 / (int64_t)rate;
	srand(17U);
	failed = 0U;
	for (attempt = 0U; attempt < TEST_SEEKS; attempt++) {
		time_us = (int64_t)((double)rand() / ((double)RAND_MAX + 1.0) * (double)(length_us - 100000));
		status = media_decoder_open(&track, &decoder);
		if (status != 0)
			break;
		status = media_file_seek(file, time_us);
		if (status != 0) {
			failed++;
			media_decoder_close(decoder);
			continue;
		}
		media_decoder_flush(decoder);
		media_decoder_trim(decoder, time_us);
		part.frames = 0U;
		for (;;) {
			status = media_file_read(file, &packet);
			if (status != 0)
				break;
			status = send_packet(decoder, &packet, rate, &part);
			ready = sound_drain(decoder, rate, &part);
			if (status != 0 || ready < 0 || part.frames >= TEST_SEEK_SAMPLES)
				break;
		}
		if (status == ENODATA) {
			send_packet(decoder, NULL, rate, &part);
			sound_drain(decoder, rate, &part);
		}
		media_decoder_close(decoder);

		/* The sound after the seek is the full sound's from that time, within a sample of rounding. */
		offset = (size_t)((time_us * (int64_t)rate + 999999) / 1000000);
		count = part.frames;
		if (count > TEST_SEEK_SAMPLES)
			count = TEST_SEEK_SAMPLES;
		matched = 0;
		for (shift = -2; shift <= 2 && !matched; shift++) {
			if ((int64_t)offset + shift < 0 || offset + (size_t)(shift + 2) > full->frames)
				continue;
			at = (size_t)((int64_t)offset + shift);
			matched = count != 0U;
			for (i = 0U; i < count * 2U && at * 2U + i < full->frames * 2U; i++) {
				long difference;

				difference = (long)part.samples[i] - (long)full->samples[at * 2U + i];
				if (difference > 1 || difference < -1) {
					matched = 0;
					break;
				}
			}
		}
		if (!matched) {
			failed++;
			printf("  %s: seek to %lld us: %zu frames, no match\n", name, (long long)time_us, part.frames);
		}
	}
	check(failed == 0U, "seek: the sound from 50 times", name);
	media_file_close(file);
	free(part.samples);
}

/*
 * A decode started at each frame comes to the full sound within TEST_PREROLL frames (the reader starts that many
 * before a seek's target), and the frames without their main data do not stop it.
 */
static void
check_preroll(
	const char *name,
	const struct test_stream *stream,
	const struct test_sound *raw,
	uint32_t rate)
{
	struct media_decoder *decoder;
	struct media_track track;
	struct test_stream *shifted;
	struct test_sound part = { NULL, 0U, 0U };
	size_t samples;
	size_t start;
	size_t window;
	size_t needed;
	size_t most;
	size_t i;
	long difference;
	int status;
	int failed;

	samples = raw->frames / stream->count;
	track = stream->track;
	track.end_us = 0;
	most = 0U;
	failed = 0;
	shifted = malloc(sizeof(*shifted));
	if (shifted == NULL)
		exit(2);
	*shifted = *stream;
	for (i = 0U; i < shifted->count; i++)
		shifted->packets[i].pts_us -= stream->packets[0].pts_us;
	for (start = 1U; start + 2U < stream->count; start++) {
		status = media_decoder_open(&track, &decoder);
		if (status != 0)
			break;
		window = (TEST_PREROLL + 8U) * samples;
		part.frames = 0U;
		status = decode_from(decoder, shifted, start, rate, window, &part);
		media_decoder_close(decoder);
		if (status != 0) {
			failed = 1;
			break;
		}
		if (window > part.frames)
			window = part.frames;
		if (window > raw->frames - start * samples)
			window = raw->frames - start * samples;

		/* The first sample from which every later one is the full decode's (the packets' times start at 0 here). */
		needed = 0U;
		for (i = 0U; i < window * 2U; i++) {
			difference = (long)part.samples[i] - (long)raw->samples[start * samples * 2U + i];
			if (difference > 1 || difference < -1)
				needed = i / 2U / samples + 1U;
		}
		if (needed > most)
			most = needed;
	}
	check(!failed, "a start at any frame decodes", name);
	check(most <= TEST_PREROLL, "a start comes to the full sound within the preroll", name);
	printf("  %s: at most %zu frames before the sound is the full one\n", name, most);
	free(shifted);
	free(part.samples);
}

/* The same samples from a stream's bytes cut into pieces of a size. */
static void
check_pieces(
	const char *name,
	const struct test_stream *stream,
	const struct test_sound *raw,
	uint32_t rate,
	size_t piece)
{
	struct test_stream *cut;
	struct test_sound part = { NULL, 0U, 0U };
	unsigned char *bytes;
	size_t size;
	size_t at;
	size_t take;
	size_t i;
	int status;

	size = 0U;
	for (i = 0U; i < stream->count; i++)
		size += stream->packets[i].size;
	bytes = malloc(size + 1U);
	cut = calloc(1U, sizeof(*cut));
	if (bytes == NULL || cut == NULL)
		exit(2);
	at = 0U;
	for (i = 0U; i < stream->count; i++) {
		memcpy(bytes + at, stream->packets[i].data, stream->packets[i].size);
		at += stream->packets[i].size;
	}
	cut->track = stream->track;
	for (at = 0U; at < size; at += take) {
		take = piece;
		if (take > size - at || cut->count + 1U == TEST_PACKETS)
			take = size - at;
		stream_add(cut, bytes + at, take, (int64_t)at);
	}
	cut->packets[0].pts_us = 0;
	status = decode_all(cut, 1, rate, &part);
	check(status == 0 && part.frames == raw->frames &&
	      memcmp(part.samples, raw->samples, raw->frames * 4U) == 0,
	      "cut packets give the same samples", name);
	if (status != 0 || part.frames != raw->frames)
		printf("  pieces of %zu: status %d, %zu frames for %zu\n", piece, status, part.frames, raw->frames);
	stream_free(cut);
	free(cut);
	free(bytes);
	free(part.samples);
}

/* Damaged frames and a start in the middle give silence and keep the count; the sound comes back. */
static void
check_damage(
	const char *name,
	const struct test_stream *stream,
	const struct test_sound *raw,
	uint32_t rate)
{
	struct test_stream *damaged;
	struct test_sound part = { NULL, 0U, 0U };
	size_t samples;
	size_t middle;
	size_t after;
	size_t at;
	size_t i;
	unsigned zero;
	long difference;
	int same;
	int status;

	samples = raw->frames / stream->count;
	middle = stream->count / 2U;
	damaged = calloc(1U, sizeof(*damaged));
	if (damaged == NULL)
		exit(2);
	damaged->track = stream->track;
	for (i = 0U; i < stream->count; i++)
		stream_add(damaged, stream->packets[i].data, stream->packets[i].size, stream->packets[i].pts_us);

	/*
	 * The side information of one frame made impossible (every bit set); the header and the main data stay.  A
	 * CRC, when there, comes before it.  9 bytes are the shortest side information.
	 */
	at = 4U;
	if ((damaged->packets[middle].data[1] & 1U) == 0U)
		at += 2U;
	memset(damaged->packets[middle].data + at, 0xff, 9U);
	status = decode_all(damaged, 1, rate, &part);
	check(status == 0 && part.frames == raw->frames, "a damaged frame keeps the count", name);
	if (part.frames == raw->frames) {
		zero = 1U;
		for (i = middle * samples * 2U; i < (middle + 1U) * samples * 2U; i++) {
			if (part.samples[i] != 0)
				zero = 0U;
		}
		check(zero != 0U, "a damaged frame is silence", name);
		check(memcmp(part.samples, raw->samples, middle * samples * 4U) == 0, "the sound before the damage is the same", name);
		after = (middle + 4U) * samples * 2U;
		same = 1;
		for (i = after; i < raw->frames * 2U; i++) {
			difference = (long)part.samples[i] - (long)raw->samples[i];
			if (difference > 1 || difference < -1)
				same = 0;
		}
		check(same, "the sound comes back after the damage", name);
	}

	/* A start in the middle: the frames whose bytes are behind are silence, the count and the later sound kept. */
	damaged->track = stream->track;
	damaged->track.end_us = 0;
	{
		struct media_decoder *decoder;

		status = media_decoder_open(&damaged->track, &decoder);
		part.frames = 0U;
		if (status == 0) {
			status = decode_from(decoder, stream, middle, rate, 0U, &part);
			media_decoder_close(decoder);
		}
	}
	check(status == 0 && part.frames == (stream->count - middle) * samples, "a start in the middle keeps the count", name);
	if (part.frames == (stream->count - middle) * samples) {
		same = 1;
		for (i = TEST_PREROLL * samples * 2U; i < part.frames * 2U; i++) {
			difference = (long)part.samples[i] - (long)raw->samples[middle * samples * 2U + i];
			if (difference > 1 || difference < -1)
				same = 0;
		}
		check(same, "the sound from the middle comes to the full sound", name);
	}
	stream_free(damaged);
	free(damaged);
	free(part.samples);
}

/* Every check of one file: NAME.mp3 with ffmpeg's NAME.raw.f32 and NAME.gapless.f32; its rate and channels from the name. */
static void
check_file(
	const char *folder,
	const char *name)
{
	static struct test_stream stream;
	struct test_sound raw = { NULL, 0U, 0U };
	struct test_sound gapless = { NULL, 0U, 0U };
	char path[1024];
	char reference[1024];
	unsigned rate;
	unsigned channels;
	size_t reference_frames;
	size_t expected;
	long most;
	double rms;
	double seconds;
	int status;
	struct media_decoder *decoder;

	if (sscanf(name, "%u-%u-%lf-", &rate, &channels, &seconds) != 3) {
		check(0, "the name gives rate, channels and seconds", name);
		return;
	}
	snprintf(path, sizeof(path), "%s/%s.mp3", folder, name);
	status = stream_read(path, &stream);
	check(status == 0 && stream.count != 0U, "the reader reads it", name);
	if (status != 0 || stream.count == 0U)
		return;

	/* The decoder's name. */
	status = media_decoder_open(&stream.track, &decoder);
	check(status == 0 && strcmp(media_decoder_name(decoder), "mp3") == 0, "the decoder is mp3", name);
	if (status == 0)
		media_decoder_close(decoder);

	/* Every frame's samples against ffmpeg's untrimmed ones. */
	status = decode_all(&stream, 1, rate, &raw);
	check(status == 0, "raw decode", name);
	snprintf(reference, sizeof(reference), "%s/%s.raw.f32", folder, name);
	most = compare_reference(&raw, reference, channels, &rms, &reference_frames);
	check(raw.frames == reference_frames, "raw: as many samples as ffmpeg", name);
	check(most <= 1, "raw: every sample within 1", name);
	if (raw.frames != reference_frames || most > 1)
		printf("  raw: %zu frames for %zu, largest difference %ld, rms %.3f\n", raw.frames, reference_frames, most, rms);

	/* The gapless sound against the original length and ffmpeg's trimmed samples. */
	status = decode_all(&stream, 0, rate, &gapless);
	check(status == 0, "gapless decode", name);
	expected = (size_t)((double)rate * seconds + 0.5);
	check(gapless.frames + 1U >= expected && gapless.frames <= expected + 1U, "gapless: the original length within 1", name);
	snprintf(reference, sizeof(reference), "%s/%s.gapless.f32", folder, name);
	most = compare_reference(&gapless, reference, channels, &rms, &reference_frames);
	check(gapless.frames + 1U >= reference_frames && gapless.frames <= reference_frames + 1U, "gapless: as many as ffmpeg within 1", name);
	check(most <= 1, "gapless: every sample within 1", name);
	if (gapless.frames + 1U < expected || gapless.frames > expected + 1U || most > 1 ||
	    gapless.frames + 1U < reference_frames || gapless.frames > reference_frames + 1U)
		printf("  gapless: %zu frames for %zu (ffmpeg %zu), largest difference %ld\n",
		       gapless.frames, expected, reference_frames, most);

	/* The seeks, the cut packets and the damage. */
	check_seeks(path, name, &stream, &gapless, rate);
	check_preroll(name, &stream, &raw, rate);
	check_pieces(name, &stream, &raw, rate, 1U);
	check_pieces(name, &stream, &raw, rate, 7U);
	check_pieces(name, &stream, &raw, rate, 4096U);
	check_damage(name, &stream, &raw, rate);
	stream_free(&stream);
	free(raw.samples);
	free(gapless.samples);
}

/* Layer II and the free format are refused at the first packet, before any sound. */
static void
check_refuse(
	const char *folder)
{
	static const unsigned char free_format[64] = { 0xff, 0xfb, 0x00, 0x00 };
	struct media_decoder *decoder;
	struct media_track track;
	struct media_packet packet;
	char path[1024];
	unsigned char *bytes;
	size_t size;
	int status;

	memset(&track, 0, sizeof(track));
	track.kind = MEDIA_TRACK_AUDIO;
	track.codec = MEDIA_CODEC_MP3;
	track.sample_rate = 44100U;
	track.channels = 2U;
	snprintf(path, sizeof(path), "%s/layer2.mp2", folder);
	bytes = read_whole(path, &size);
	check(size > 1000U, "the Layer II file is there", "layer2");
	status = media_decoder_open(&track, &decoder);
	check(status == 0, "open", "layer2");
	if (status == 0 && size > 1000U) {
		memset(&packet, 0, sizeof(packet));
		packet.data = bytes;
		packet.size = 418U;
		status = media_decoder_send(decoder, &packet);
		check(status == ENOTSUP, "Layer II is ENOTSUP", "layer2");
		media_decoder_close(decoder);
	}
	free(bytes);
	status = media_decoder_open(&track, &decoder);
	check(status == 0, "open", "free");
	if (status == 0) {
		memset(&packet, 0, sizeof(packet));
		packet.data = free_format;
		packet.size = sizeof(free_format);
		status = media_decoder_send(decoder, &packet);
		check(status == ENOTSUP, "the free format is ENOTSUP", "free");
		media_decoder_close(decoder);
	}
}

/* A stream whose channels, then rate, change in the middle. */
static void
check_change(
	const char *folder)
{
	static struct test_stream first;
	static struct test_stream second;
	static struct test_stream joined;
	struct test_sound sound = { NULL, 0U, 0U };
	char path[1024];
	size_t i;
	size_t j;
	size_t expected;
	int status;
	int mono;
	int zero;
	static const char *const pairs[2][2] = {
		{ "change-44100-2.mp3", "change-44100-1.mp3" },
		{ "change-44100-2.mp3", "change-48000-2.mp3" }
	};

	for (j = 0U; j < 2U; j++) {
		snprintf(path, sizeof(path), "%s/%s", folder, pairs[j][0]);
		status = stream_read(path, &first);
		snprintf(path, sizeof(path), "%s/%s", folder, pairs[j][1]);
		if (status == 0)
			status = stream_read(path, &second);
		check(status == 0, "read", pairs[j][1]);
		if (status != 0)
			continue;
		joined.track = first.track;
		joined.track.end_us = 0;
		for (i = 0U; i < first.count; i++)
			stream_add(&joined, first.packets[i].data, first.packets[i].size, first.packets[i].pts_us);
		for (i = 0U; i < second.count; i++)
			stream_add(&joined, second.packets[i].data, second.packets[i].size, 0);
		status = decode_all(&joined, 1, 44100U, &sound);
		expected = first.count * 1152U;
		if (j == 0U)
			expected += second.count * 1152U;
		else
			expected += second.count * (1152U * 44100U / 48000U);
		check(status == 0 && sound.frames == expected, "the count over the change", pairs[j][1]);
		if (sound.frames != expected)
			printf("  status %d, %zu frames for %zu\n", status, sound.frames, expected);
		if (sound.frames == expected) {
			mono = 1;
			zero = 1;
			for (i = (first.count + 4U) * 1152U; i < expected; i++) {
				if (sound.samples[i * 2U] != sound.samples[i * 2U + 1U])
					mono = 0;
				if (sound.samples[i * 2U] != 0)
					zero = 0;
			}
			if (j == 0U)
				check(mono && !zero, "one channel is heard on both sides", pairs[j][1]);
			else
				check(zero, "another rate is silence", pairs[j][1]);
		}
		stream_free(&first);
		stream_free(&second);
		stream_free(&joined);
	}
	free(sound.samples);
}

/* The time now, in seconds. */
static double
now(
	void)
{
	struct timespec time;

	clock_gettime(CLOCK_MONOTONIC, &time);
	return (double)time.tv_sec + (double)time.tv_nsec / 1e9;
}

/* Broken and cut files through the reader and the decoder: no bad memory, each within 2 seconds. */
static void
check_fuzz(
	const char *folder,
	unsigned count)
{
	static const char *const names[] = { "fuzz-44100", "fuzz-22050", "fuzz-8000", "fuzz-mono" };
	static struct test_stream stream;
	struct test_sound sound = { NULL, 0U, 0U };
	unsigned char *bytes[4];
	unsigned char *copy;
	size_t sizes[4];
	size_t size;
	char path[1024];
	unsigned i;
	unsigned n;
	unsigned change;
	unsigned changes;
	double started;
	double longest;
	int status;

	for (i = 0U; i < 4U; i++) {
		snprintf(path, sizeof(path), "%s/%s.mp3", folder, names[i]);
		bytes[i] = read_whole(path, &sizes[i]);
		check(sizes[i] > 1000U, "the base file is there", names[i]);
		if (sizes[i] <= 1000U)
			return;
	}
	snprintf(path, sizeof(path), "%s/broken.mp3", folder);
	srand(1234U);
	longest = 0.0;
	for (n = 0U; n < count; n++) {
		i = n % 4U;
		size = sizes[i];
		copy = malloc(size);
		if (copy == NULL)
			exit(2);
		memcpy(copy, bytes[i], size);
		changes = 1U + (unsigned)rand() % 4U;
		for (change = 0U; change < changes; change++)
			copy[(size_t)rand() % size] ^= (unsigned char)(1 + rand() % 255);
		if (n % 5U == 4U)
			size = (size_t)rand() % size;
		write_whole(path, copy, size);
		started = now();
		status = stream_read(path, &stream);
		if (status == 0)
			(void)decode_all(&stream, (int)(n & 1U), 48000U, &sound);
		stream_free(&stream);

		/* The same bytes straight into the decoder, past the reader's checks. */
		memset(&stream.track, 0, sizeof(stream.track));
		stream.track.kind = MEDIA_TRACK_AUDIO;
		stream.track.codec = MEDIA_CODEC_MP3;
		stream.track.sample_rate = 44100U;
		if (size != 0U)
			stream_add(&stream, copy, size, 0);
		(void)decode_all(&stream, 1, 44100U, &sound);
		stream_free(&stream);
		if (now() - started > longest)
			longest = now() - started;
		free(copy);
	}
	printf("fuzz: %u files, longest %.3f s\n", count, longest);
	check(longest <= 2.0, "each broken file within 2 seconds", "fuzz");
	for (i = 0U; i < 4U; i++)
		free(bytes[i]);
	free(sound.samples);
}

/* The engine's sink takes every frame at once. */
static size_t
sink_write(
	void *context,
	const int16_t *frames,
	size_t count)
{
	(void)context;
	(void)frames;
	pthread_mutex_lock(&test_lock);
	test_written += count;
	pthread_mutex_unlock(&test_lock);
	return count;
}

/* And has heard all of them. */
static uint64_t
sink_heard(
	void *context)
{
	uint64_t heard;

	(void)context;
	pthread_mutex_lock(&test_lock);
	heard = test_written;
	pthread_mutex_unlock(&test_lock);
	return heard;
}

/* Nothing is held to drop or to start. */
static void
sink_nothing(
	void *context)
{
	(void)context;
}

/* The feed's only track is the sound. */
static int
feed_track(
	void *context,
	unsigned kind,
	uint64_t generation,
	uint64_t *actual,
	struct media_track *track)
{
	(void)context;
	(void)generation;
	if (kind != MEDIA_TRACK_AUDIO)
		return ENOENT;
	*track = test_feed_stream->track;
	*actual = 1U;
	return 0;
}

/* The next packet of the sound. */
static int
feed_read(
	void *context,
	unsigned kind,
	struct media_packet *packet,
	uint64_t *generation,
	void **hold)
{
	const struct test_packet *item;

	(void)context;
	if (kind != MEDIA_TRACK_AUDIO || test_feed_next >= test_feed_stream->count)
		return ENODATA;
	item = &test_feed_stream->packets[test_feed_next];
	test_feed_next++;
	memset(packet, 0, sizeof(*packet));
	packet->data = item->data;
	packet->size = item->size;
	packet->pts_us = item->pts_us;
	packet->dts_us = item->pts_us;
	packet->keyframe = 1;
	*generation = 1U;
	*hold = NULL;
	return 0;
}

/* The packets stay; nothing to let go. */
static void
feed_release(
	void *context,
	void *hold)
{
	(void)context;
	(void)hold;
}

/* No seeks are made. */
static int
feed_seek(
	void *context,
	int64_t time_us,
	int64_t *start_us)
{
	(void)context;
	*start_us = time_us;
	return 0;
}

/* The engine's log: its gap lines are counted. */
static void
log_line(
	void *context,
	const char *line)
{
	(void)context;
	if (strstr(line, "MEDIA sound gap") != NULL) {
		pthread_mutex_lock(&test_lock);
		test_gaps++;
		pthread_mutex_unlock(&test_lock);
	}
}

/* Nothing waits on the engine's wake. */
static void
wake(
	void *context)
{
	(void)context;
}

/* A feed of 3 seconds of MP3 packets: every frame written once, no silence added, nothing passed over. */
static void
check_engine(
	const char *folder)
{
	static struct test_stream stream;
	struct media_feed feed;
	struct media_sound sink;
	struct media_engine *engine;
	struct media_status state;
	struct timespec pause;
	char path[1024];
	unsigned round;
	unsigned long long written;
	int status;

	snprintf(path, sizeof(path), "%s/engine.mp3", folder);
	status = stream_read(path, &stream);
	check(status == 0 && stream.count != 0U, "read", "engine");
	if (status != 0)
		return;
	test_feed_stream = &stream;
	test_feed_next = 0U;
	memset(&feed, 0, sizeof(feed));
	feed.track = feed_track;
	feed.read = feed_read;
	feed.release = feed_release;
	feed.seek = feed_seek;
	memset(&sink, 0, sizeof(sink));
	sink.rate = 44100U;
	sink.write = sink_write;
	sink.heard = sink_heard;
	sink.flush = sink_nothing;
	sink.start = sink_nothing;
	sink.stop = sink_nothing;
	media_set_log(log_line, NULL);
	status = media_engine_open_feed(&feed, &sink, MEDIA_SOUND, NULL, wake, NULL, &engine);
	check(status == 0, "open", "engine");
	if (status != 0)
		return;
	pause.tv_sec = 0;
	pause.tv_nsec = 5000000L;
	for (round = 0U; round < 4000U; round++) {
		media_engine_status(engine, &state);
		if (state.state != MEDIA_OPENING)
			break;
		nanosleep(&pause, NULL);
	}
	check(state.state == MEDIA_PAUSED, "the feed opens", "engine");
	media_engine_play(engine);
	for (round = 0U; round < 4000U; round++) {
		media_engine_status(engine, &state);
		if (state.state == MEDIA_ENDED || state.state == MEDIA_FAILED)
			break;
		nanosleep(&pause, NULL);
	}
	check(state.state == MEDIA_ENDED, "played to the end", "engine");
	media_engine_close(engine);
	media_set_log(NULL, NULL);
	pthread_mutex_lock(&test_lock);
	written = (unsigned long long)test_written;
	pthread_mutex_unlock(&test_lock);
	printf("engine: %llu frames written, %lu gap lines\n", written, test_gaps);
	check(written + 1U >= 132300U && written <= 132301U, "3 seconds written", "engine");
	check(test_gaps == 0U, "no gap lines", "engine");
	stream_free(&stream);
}

/* Writes the samples of every frame as 16-bit stereo; for comparing by hand. */
static int
dump(
	const char *input,
	const char *output)
{
	static struct test_stream stream;
	struct test_sound sound = { NULL, 0U, 0U };
	double started;
	int status;
	unsigned rate;

	status = stream_read(input, &stream);
	if (status != 0) {
		printf("read: %d\n", status);
		return 1;
	}
	rate = stream.track.sample_rate;
	started = now();
	status = decode_all(&stream, 1, rate, &sound);
	printf("dump: status %d, %zu frames at %u, decoded in %.3f s\n", status, sound.frames, rate, now() - started);
	write_whole(output, sound.samples, sound.frames * 4U);
	stream_free(&stream);
	free(sound.samples);
	return status != 0;
}

/* Runs the checks named on the command line. */
int
main(
	int argc,
	char **argv)
{
	int i;

	setvbuf(stdout, NULL, _IOLBF, 0U);
	if (argc >= 4 && strcmp(argv[1], "dump") == 0)
		return dump(argv[2], argv[3]);
	if (argc < 3)
		return 2;
	if (strcmp(argv[1], "decode") == 0) {
		for (i = 3; i < argc; i++)
			check_file(argv[2], argv[i]);
	} else if (strcmp(argv[1], "refuse") == 0) {
		check_refuse(argv[2]);
	} else if (strcmp(argv[1], "change") == 0) {
		check_change(argv[2]);
	} else if (strcmp(argv[1], "fuzz") == 0 && argc >= 4) {
		check_fuzz(argv[2], (unsigned)atoi(argv[3]));
	} else if (strcmp(argv[1], "engine") == 0) {
		check_engine(argv[2]);
	} else {
		return 2;
	}
	printf("%s: %lu checks, %lu failed\n", argv[1], test_checks, test_failures);
	return test_failures != 0UL;
}
