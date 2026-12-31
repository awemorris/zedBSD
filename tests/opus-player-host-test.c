/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks libmedia's playing of Opus files made by ffmpeg's libopus
 * (tests/opus-player-host-test.sh), from the reader to the decoder:
 *
 *   opus-player-host-test voice DIR	writes the voice-like sound the script
 *					encodes with and without its error correction
 *   opus-player-host-test play DIR NAMES...	each file's sound: its tones,
 *					its sides, its length and its start
 *   opus-player-host-test extra DIR	the header's gain, refused headers, a
 *					seek and the error-correcting streams
 *   opus-player-host-test surround DIR	the streams of 3 to 8 channels mixed to
 *					two, hand-made packets of two streams,
 *					broken packets and refused headers
 *
 * NAMES are CHANNELS-BITRATE-APPLICATION.CONTAINER, of 2 s tones of 1 kHz
 * (left) and 3 kHz (right) starting at 0.1 s.  The seek is tried on sweeps
 * (sweep.ogg, .webm and .mp4), which do not repeat.
 *
 * The surround files hold 2 s of a tone of 400 + 300 i Hz on channel i:
 * surround-C.webm (C from 3 to 8, one mono stream a channel, mapping family
 * 255, so that the channels keep their order) and coupled-6.webm, .ogg and
 * .mp4 (5.1, mapping family 1, two stereo streams).
 */

#include "userland/desktop/libmedia/media.h"
#include "userland/desktop/libmedia/opus/opus-packet.h"
#include "userland/desktop/libmedia/opus/opus-range.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TEST_PI			3.14159265358979323846

/* The frames taken from a decoder at once, and the most packets of a file. */
#define TEST_BLOCK		4096U
#define TEST_PACKETS		4000U

/* The samples of the voice-like sound, 12 s, and of one 20 ms frame of it. */
#define TEST_VOICE		(12U * 48000U)
#define TEST_FRAME		960U

/* The bands the voice is compared in, 125 Hz each, and the least level counted, in dB. */
#define TEST_BANDS		32U
#define TEST_FLOOR		(-60.0)

/* The most the corrected streams may differ more than the plain ones, in dB, and the least packets carrying correction. */
#define TEST_WORSE		3.0
#define TEST_CARRIERS		50UL

/* The samples from which and over which the surround tones are measured. */
#define TEST_SURROUND_FROM	9600U
#define TEST_SURROUND_COUNT	48000U

/* The amplitude of the surround tones in 16 bits: half of full scale. */
#define TEST_SURROUND_PEAK	16384.0

/* The damaged packets sent in a row. */
#define TEST_DAMAGED		2000U

/* The packet of the joined stream that is broken. */
#define TEST_BROKEN		50U

/*
 * The gains into the two sides of each channel of 3 to 8 channels, as
 * 1 (left and right), 0.707 (centre, back and side) and 0.5 (back centre),
 * the LFE left out, divided by the larger sum of a side.
 */
static const double test_surround_gains[6][8][2] = {
	{{0.5858, 0.0}, {0.4142, 0.4142}, {0.0, 0.5858}},
	{{0.5858, 0.0}, {0.0, 0.5858}, {0.4142, 0.0}, {0.0, 0.4142}},
	{{0.4142, 0.0}, {0.2929, 0.2929}, {0.0, 0.4142}, {0.2929, 0.0}, {0.0, 0.2929}},
	{{0.4142, 0.0}, {0.2929, 0.2929}, {0.0, 0.4142}, {0.2929, 0.0}, {0.0, 0.2929}, {0.0, 0.0}},
	{{0.3431, 0.0}, {0.2426, 0.2426}, {0.0, 0.3431}, {0.2426, 0.0}, {0.0, 0.2426}, {0.1716, 0.1716}, {0.0, 0.0}},
	{{0.3204, 0.0}, {0.2265, 0.2265}, {0.0, 0.3204}, {0.2265, 0.0}, {0.0, 0.2265}, {0.2265, 0.0}, {0.0, 0.2265}, {0.0, 0.0}}
};

/*
 * The gains of coupled-6 by frequency: ffmpeg's input order is left, right,
 * centre, LFE, back left, back right.
 */
static const double test_coupled_gains[6][2] = {
	{0.4142, 0.0}, {0.0, 0.4142}, {0.2929, 0.2929}, {0.0, 0.0}, {0.2929, 0.0}, {0.0, 0.2929}
};

/* One way of pointing the three channels of a joined stream, and the sides it then gives. */
struct test_mapping {
	const char *name;
	unsigned char values[3];
	double gains[2][3];
};

/*
 * The mappings of a stream of one stereo stream A (values 0 and 1) and one
 * mono stream B (2): each side as gains of A's left, A's right and B.
 */
static const struct test_mapping test_mappings[5] = {
	{"0 2 1", {0, 2, 1}, {{0.58578644, 0.0, 0.41421356}, {0.0, 0.58578644, 0.41421356}}},
	{"1 2 0", {1, 2, 0}, {{0.0, 0.58578644, 0.41421356}, {0.58578644, 0.0, 0.41421356}}},
	{"0 255 1", {0, 255, 1}, {{0.58578644, 0.0, 0.0}, {0.0, 0.58578644, 0.0}}},
	{"0 0 1", {0, 0, 1}, {{1.0, 0.0, 0.0}, {0.41421356, 0.58578644, 0.0}}},
	{"255 255 255", {255, 255, 255}, {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}}}
};

/* One packet of a file, copied out of the reader. */
struct test_packet {
	unsigned char *data;
	size_t size;
	int64_t pts_us;
};

/* A file's track, its private data and its packets. */
struct test_stream {
	struct media_track track;
	unsigned char private_data[64];
	struct test_packet packets[TEST_PACKETS];
	size_t count;
};

/* A growing run of stereo samples, with the time of its first. */
struct test_sound {
	int16_t *samples;
	size_t frames;
	size_t room;
	int64_t first_us;
};

/* The checks made and failed. */
static unsigned long test_checks;
static unsigned long test_failures;

static void check(int passed, const char *text, const char *name);
static int stream_read(const char *path, struct test_stream *stream);
static void stream_free(struct test_stream *stream);
static void sound_take(struct media_decoder *decoder, struct test_sound *sound);
static void sound_play(struct media_decoder *decoder, const struct test_stream *stream, size_t from, struct test_sound *sound);
static int sound_decode(const struct test_stream *stream, const struct media_track *track, struct test_sound *sound);
static double tone_share(const struct test_sound *sound, unsigned channel, double frequency, size_t from, size_t count);
static double tone_level(const struct test_sound *sound, unsigned channel, size_t from, size_t count);
static long tone_onset(const struct test_sound *sound, unsigned channel);
static void play_file(const char *directory, const char *name);
static void extra_gain(const char *directory, const char *name);
static void extra_refused(const char *directory, const char *name);
static void extra_seek(const char *directory, const char *name);
static unsigned long carriers(const struct test_stream *stream);
static double voice_distance(const char *directory, const char *name, unsigned channels);
static void extra_correction(const char *directory);
static void voice_make(const char *directory);
static double tone_amplitude(const struct test_sound *sound, unsigned channel, double frequency);
static void surround_tones(const struct test_sound *sound, const double (*gains)[2], unsigned channels, const char *name);
static void surround_file(const char *directory, unsigned channels);
static void surround_coupled(const char *directory, const char *name);
static void surround_join(const struct test_stream *first, const struct test_stream *second, const unsigned char values[3], struct test_stream *joined);
static size_t surround_prefix(const unsigned char *packet);
static void surround_compare(const struct test_sound *mixed, const struct test_sound *first, const struct test_sound *second, const double (*gains)[3], const char *name);
static void surround_mix(const char *directory);
static void surround_broken(const char *directory);
static void surround_random(const char *directory);
static void surround_refused(const char *directory);
static void surround_mono(const char *directory);
static void surround_test(const char *directory);

int
main(
	int argc,
	char **argv)
{
	int index;
	int compared;
	int surround;

	/* Refuses a run without a command and a directory. */
	if (argc < 3) {
		fprintf(stderr, "usage: opus-player-host-test voice|play|extra|surround DIR [NAMES...]\n");
		return 2;
	}

	/* The sound the error-correcting streams are made of. */
	compared = strcmp(argv[1], "voice");
	if (compared == 0) {
		voice_make(argv[2]);
		return 0;
	}

	/* Plays the files, checks the surround ones, or checks the extra ones. */
	compared = strcmp(argv[1], "play");
	surround = strcmp(argv[1], "surround");
	if (compared == 0) {
		for (index = 3; index < argc; index++)
			play_file(argv[2], argv[index]);
	} else if (surround == 0) {
		surround_test(argv[2]);
	} else {
		extra_gain(argv[2], "2-96-audio.ogg");
		extra_gain(argv[2], "1-32-audio.webm");
		extra_refused(argv[2], "2-96-audio.ogg");
		extra_seek(argv[2], "sweep.ogg");
		extra_seek(argv[2], "sweep.webm");
		extra_seek(argv[2], "sweep.mp4");
		extra_correction(argv[2]);
	}

	/* Reports the checks. */
	printf("opus-player-host-test %s: %lu checks, %lu failed\n", argv[1], test_checks, test_failures);

	/* Fails when any check failed. */
	if (test_failures != 0UL)
		return 1;

	/* Succeeded: every check held. */
	return 0;
}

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

	/* Counts and shows the failure. */
	test_failures++;
	printf("FAIL: %s: %s\n", name, text);
}

/* Reads a file's first audio track, its private data and all its packets; returns the reader's error. */
static int
stream_read(
	const char *path,
	struct test_stream *stream)
{
	struct media_file *file;
	struct media_packet packet;
	const struct media_track *track;
	struct test_packet *kept;
	unsigned index;
	int status;

	/* Nothing is read yet. */
	stream->count = 0U;
	status = media_file_open(path, &file);
	if (status != 0)
		return status;

	/* The first sound track. */
	track = NULL;
	for (index = 0U; index < 8U; index++) {
		track = media_file_track(file, index);
		if (track == NULL || track->kind == MEDIA_TRACK_AUDIO)
			break;
	}

	/* Refuses a file without one. */
	if (track == NULL) {
		media_file_close(file);
		return EINVAL;
	}

	/* Keeps the track, with its private data in the stream's own room. */
	stream->track = *track;
	if (track->private_size > sizeof(stream->private_data)) {
		media_file_close(file);
		return EINVAL;
	}

	/* The private data goes away with the file, so it is copied. */
	if (track->private_size != 0U) {
		memcpy(stream->private_data, track->private_data, track->private_size);
		stream->track.private_data = stream->private_data;
	}

	/* Every packet of the sound track. */
	for (;;) {
		status = media_file_read(file, &packet);
		if (status != 0 || stream->count == TEST_PACKETS)
			break;

		/* Other tracks' packets are passed over. */
		if (packet.track != index)
			continue;

		/* Room for its bytes. */
		kept = &stream->packets[stream->count];
		kept->data = malloc(packet.size + 1U);
		if (kept->data == NULL)
			exit(2);

		/* The packet's bytes, size and time. */
		memcpy(kept->data, packet.data, packet.size);
		kept->size = packet.size;
		kept->pts_us = packet.pts_us;
		stream->count++;
	}

	/* Closes the file; its end is a success. */
	media_file_close(file);
	if (status == ENODATA)
		status = 0;


	/* Reports a read that failed. */
	if (status != 0)
		return status;

	/* Succeeded: the stream's packets are kept. */
	return 0;
}

/* Lets a stream's packets go. */
static void
stream_free(
	struct test_stream *stream)
{
	size_t index;

	/* Frees each packet's bytes. */
	for (index = 0U; index < stream->count; index++)
		free(stream->packets[index].data);

	/* None is left. */
	stream->count = 0U;
}

/* Takes every block the decoder has ready. */
static void
sound_take(
	struct media_decoder *decoder,
	struct test_sound *sound)
{
	int64_t time_us;
	size_t written;
	int16_t block[TEST_BLOCK * 2U];
	int received;

	/* Each frame the decoder has ready. */
	for (;;) {
		received = media_decoder_receive(decoder, &time_us);
		if (received <= 0)
			return;

		/* The first frame's time is the sound's. */
		if (sound->frames == 0U)
			sound->first_us = time_us;

		/* Its samples, block by block. */
		for (;;) {
			written = media_decoder_sound(decoder, block, TEST_BLOCK, 48000U);
			if (written == 0U)
				break;

			/* Makes room for more. */
			if (sound->frames + written > sound->room) {
				sound->room = 2U * (sound->frames + written);
				sound->samples = realloc(sound->samples, 2U * sound->room * sizeof(sound->samples[0]));
				if (sound->samples == NULL)
					exit(2);
			}

			/* Appends the block. */
			memcpy(sound->samples + 2U * sound->frames, block, 2U * written * sizeof(block[0]));
			sound->frames += written;
		}
	}
}

/* Sends the packets from one place on, and the end of the stream. */
static void
sound_play(
	struct media_decoder *decoder,
	const struct test_stream *stream,
	size_t from,
	struct test_sound *sound)
{
	struct media_packet packet;
	size_t index;
	int status;

	/* Sends each packet and takes the sound. */
	for (index = from; index < stream->count; index++) {
		memset(&packet, 0, sizeof(packet));
		packet.data = stream->packets[index].data;
		packet.size = stream->packets[index].size;
		packet.pts_us = stream->packets[index].pts_us;
		packet.keyframe = 1;
		status = media_decoder_send(decoder, &packet);
		if (status == EAGAIN) {
			sound_take(decoder, sound);
			status = media_decoder_send(decoder, &packet);
		}

		/* The packet has to be taken. */
		check(status == 0, "packet taken", "play");
		sound_take(decoder, sound);
	}

	/* The end of the stream, and its last sound. */
	status = media_decoder_send(decoder, NULL);
	check(status == 0, "end taken", "play");
	sound_take(decoder, sound);
}

/* Decodes a whole stream with a decoder for the track; returns the decoder's open status. */
static int
sound_decode(
	const struct test_stream *stream,
	const struct media_track *track,
	struct test_sound *sound)
{
	struct media_decoder *decoder;
	int status;

	/* An empty sound to fill. */
	memset(sound, 0, sizeof(*sound));
	status = media_decoder_open(track, &decoder);
	if (status != 0)
		return status;

	/* Plays the whole stream. */
	sound_play(decoder, stream, 0U, sound);
	media_decoder_close(decoder);

	/* Succeeded: the sound is decoded. */
	return 0;
}

/* Tells which share of a channel's energy from a place on is at one frequency. */
static double
tone_share(
	const struct test_sound *sound,
	unsigned channel,
	double frequency,
	size_t from,
	size_t count)
{
	double real;
	double imaginary;
	double energy;
	double sample;
	double angle;
	size_t index;

	/* Correlates the samples with a sine and a cosine at the frequency. */
	real = 0.0;
	imaginary = 0.0;
	energy = 1.0e-9;
	for (index = 0U; index < count && from + index < sound->frames; index++) {
		sample = sound->samples[2U * (from + index) + channel];
		angle = 2.0 * TEST_PI * frequency * (double)index / 48000.0;
		real += sample * cos(angle);
		imaginary += sample * sin(angle);
		energy += sample * sample;
	}

	/* The share of the energy at the frequency. */
	return 2.0 * (real * real + imaginary * imaginary) / ((double)count * energy);
}

/* Gives the root mean square of a channel from a place on. */
static double
tone_level(
	const struct test_sound *sound,
	unsigned channel,
	size_t from,
	size_t count)
{
	double energy;
	double sample;
	double level;
	size_t index;

	/* The sum of the squares. */
	energy = 0.0;
	for (index = 0U; index < count && from + index < sound->frames; index++) {
		sample = sound->samples[2U * (from + index) + channel];
		energy += sample * sample;
	}

	/* The root of their mean. */
	level = sqrt(energy / (double)count);

	/* Succeeded: the level. */
	return level;
}

/* Gives where the tone starts: the first place whose next 1 ms is half as loud as the tone. */
static long
tone_onset(
	const struct test_sound *sound,
	unsigned channel)
{
	double full;
	double near;
	size_t index;

	/* The tone's level in its middle. */
	full = tone_level(sound, channel, 24000U, 24000U);
	for (index = 0U; index + 48U < sound->frames; index++) {
		near = tone_level(sound, channel, index, 48U);
		if (near >= 0.5 * full)
			return (long)index + 24;
	}

	/* No onset. */
	return -1;
}

/* Plays one file of tones. */
static void
play_file(
	const char *directory,
	const char *name)
{
	static struct test_stream stream;
	struct test_sound sound;
	char path[1024];
	double share;
	double frequency;
	long onset;
	unsigned channels;
	unsigned channel;
	long difference;
	int status;

	/* Reads the file; its name starts with the channel count. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	channels = (unsigned)atoi(name);
	status = stream_read(path, &stream);
	check(status == 0, "file read", name);
	if (status != 0)
		return;

	/* An Opus track of that many channels. */
	check(stream.track.codec == MEDIA_CODEC_OPUS && stream.track.channels == channels, "an Opus track of its channels", name);
	status = sound_decode(&stream, &stream.track, &sound);
	check(status == 0, "decoder opens", name);
	stream_free(&stream);
	if (status != 0)
		return;

	/* The start is at 0, the length is the file's, within 20 ms. */
	check(sound.first_us >= -2000 && sound.first_us <= 2000, "starts at 0", name);
	difference = (long)sound.frames - 96000L;
	check(difference >= -960L && difference <= 960L, "length", name);
	if (!(difference >= -960L && difference <= 960L))
		printf("  %s: %zu samples\n", name, sound.frames);

	/* Each side its own tone, starting at 0.1 s; a mono stream the left one on both. */
	for (channel = 0U; channel < 2U; channel++) {
		frequency = 1000.0;
		if (channels == 2U && channel == 1U)
			frequency = 3000.0;

		/* The tone is on its side. */
		share = tone_share(&sound, channel, frequency, 14400U, 67200U);
		check(share > 0.8, "tone on its side", name);
		if (!(share > 0.8))
			printf("  %s: channel %u share %.3f\n", name, channel, share);

		/* And it starts at 0.1 s. */
		onset = tone_onset(&sound, channel);
		check(onset >= 4800L - 96L && onset <= 4800L + 96L, "tone starts at 0.1 s", name);
		if (!(onset >= 4800L - 96L && onset <= 4800L + 96L))
			printf("  %s: channel %u onset %ld\n", name, channel, onset);
	}

	/* Done with the file. */
	free(sound.samples);
}

/* The header's gain changes the level by its decibels. */
static void
extra_gain(
	const char *directory,
	const char *name)
{
	static struct test_stream stream;
	struct test_sound plain;
	struct test_sound quiet;
	struct media_track track;
	unsigned char head[64];
	char path[1024];
	double ratio;
	int status;

	/* Reads the file and its header. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0 && stream.track.private_size >= 19U, "file read", name);
	if (status != 0 || stream.track.private_size < 19U)
		return;

	/* Decodes it as it is. */
	status = sound_decode(&stream, &stream.track, &plain);
	check(status == 0, "decoder opens", name);

	/* -6 dB in Q7.8: -1536. */
	memcpy(head, stream.private_data, stream.track.private_size);
	head[16] = 0x00;
	head[17] = 0xfa;
	track = stream.track;
	track.private_data = head;
	status = sound_decode(&stream, &track, &quiet);
	check(status == 0, "decoder opens with gain", name);
	ratio = tone_level(&quiet, 0U, 14400U, 67200U) / tone_level(&plain, 0U, 14400U, 67200U);
	check(ratio > 0.4911 && ratio < 0.5111, "gain of -6 dB", name);
	if (!(ratio > 0.4911 && ratio < 0.5111))
		printf("  %s: ratio %.4f\n", name, ratio);

	/* Done with both. */
	free(plain.samples);
	free(quiet.samples);
	stream_free(&stream);
}

/* A header of another mapping family, of no or 3 channels, or a short one is refused. */
static void
extra_refused(
	const char *directory,
	const char *name)
{
	static struct test_stream stream;
	struct media_track track;
	struct media_decoder *decoder;
	unsigned char head[64];
	char path[1024];
	unsigned which;
	int status;

	/* Reads the file and its header. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0 && stream.track.private_size >= 19U, "file read", name);
	if (status != 0 || stream.track.private_size < 19U)
		return;

	/* Each way of spoiling the header. */
	for (which = 0U; which < 4U; which++) {
		memcpy(head, stream.private_data, stream.track.private_size);
		track = stream.track;
		track.private_data = head;

		/* A mapping family that is not served. */
		if (which == 0U)
			head[18] = 1U;

		/* No channels. */
		if (which == 1U)
			head[9] = 0U;

		/* Too many channels for family 0. */
		if (which == 2U)
			head[9] = 3U;

		/* A header cut short. */
		if (which == 3U)
			track.private_size = 18U;

		/* The decoder has to refuse it. */
		status = media_decoder_open(&track, &decoder);
		check(status == MEDIA_PROBLEM_FORMAT, "header refused", name);
		if (status == 0)
			media_decoder_close(decoder);
	}

	/* Done with the file. */
	stream_free(&stream);
}

/* A seek that starts 80 ms early gives, from its target, the sound of a whole decoding. */
static void
extra_seek(
	const char *directory,
	const char *name)
{
	static struct test_stream stream;
	struct test_sound whole;
	struct test_sound part;
	struct media_decoder *decoder;
	char path[1024];
	int64_t target;
	int64_t preroll;
	size_t from;
	size_t index;
	size_t count;
	size_t skip;
	double signal;
	double noise;
	double difference;
	double best;
	int best_shift;
	int shift;
	int reach;
	const char *webm;
	int status;

	/* Reads the file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0, "file read", name);
	if (status != 0)
		return;

	/* The whole decoding, to compare with. */
	status = sound_decode(&stream, &stream.track, &whole);
	check(status == 0, "decoder opens", name);

	/* A second decoder, for the seek. */
	status = media_decoder_open(&stream.track, &decoder);
	check(status == 0, "decoder opens", name);
	if (status != 0)
		return;

	/* It asks for 80 ms before a target. */
	preroll = media_decoder_frame_us(decoder);
	check(preroll == 80000, "80 ms before a target", name);
	target = 1000000;
	from = 0U;
	while (from + 1U < stream.count && stream.packets[from + 1U].pts_us <= target - preroll)
		from++;

	/* Drops what it held and trims to the target. */
	media_decoder_flush(decoder);
	status = media_decoder_trim(decoder, target);
	check(status == 0, "trim taken", name);
	memset(&part, 0, sizeof(part));
	sound_play(decoder, &stream, from, &part);
	media_decoder_close(decoder);

	/* The sound starts at the target. */
	check(part.first_us >= target - 2000 && part.first_us <= target + 2000, "starts at the target", name);

	/* Matroska keeps times in whole milliseconds, so a WebM's sound may be up to 1 ms off where it starts again. */
	reach = 0;
	webm = strstr(name, ".webm");
	if (webm != NULL)
		reach = 48;

	/* The target's first sample in the whole decoding. */
	skip = (size_t)(target * 48 / 1000);
	count = part.frames;
	if (skip + count + 48U > whole.frames) {
		/* As many as the whole decoding has after the target, less the reach. */
		count = 0U;
		if (whole.frames > skip + 48U)
			count = whole.frames - skip - 48U;
	}

	/* The shift that matches best, within the reach. */
	best = 1.0e30;
	best_shift = 0;
	signal = 1.0;
	for (shift = -reach; shift <= reach; shift++) {
		signal = 1.0;
		noise = 0.0;
		for (index = 0U; index < 2U * count; index++) {
			difference = (double)part.samples[index] - (double)whole.samples[(size_t)((long)(2U * skip + index) + 2L * shift)];
			signal += (double)part.samples[index] * (double)part.samples[index];
			noise += difference * difference;
		}

		/* Keeps the best shift. */
		if (noise < best) {
			best = noise;
			best_shift = shift;
		}
	}

	/* Enough samples, and as the whole decoding has them. */
	check(count > 40000U && best < signal / 1000.0, "the whole decoding's sound", name);
	printf("  %s: seek differs %.1f dB, %d samples off\n", name, 10.0 * log10((best + 1.0) / signal), best_shift);
	free(whole.samples);
	free(part.samples);
	stream_free(&stream);
}

/* Counts the SILK packets whose first frame's header says that error correction follows. */
static unsigned long
carriers(
	const struct test_stream *stream)
{
	struct media_opus_packet packet;
	struct media_opus_range coder;
	unsigned long count;
	unsigned frames;
	unsigned frame;
	unsigned channel;
	size_t index;
	int flag;
	int status;
	int carried;

	/* No packet is counted yet. */
	count = 0UL;
	for (index = 0U; index < stream->count; index++) {
		status = media_opus_packet_read(stream->packets[index].data, stream->packets[index].size, &packet);
		if (status != 0 ||
		    packet.mode != MEDIA_OPUS_SILK ||
		    packet.length[0] < 2U)
			continue;

		/* The first frame's header: a bit for each 20 ms, then the correction flag, per channel. */
		media_opus_range_start(&coder, stream->packets[index].data + packet.offset[0], packet.length[0]);
		frames = 1U;
		if (packet.samples > 960U)
			frames = packet.samples / 960U;

		/* Whether either channel says correction follows. */
		carried = 0;
		for (channel = 0U; channel < packet.channels; channel++) {
			for (frame = 0U; frame < frames; frame++)
				(void)media_opus_range_bit(&coder, 1U);

			/* And the flag that follows the frames' bits. */
			flag = media_opus_range_bit(&coder, 1U);
			if (flag != 0)
				carried = 1;
		}

		/* Counts the packet. */
		count += (unsigned long)carried;
	}

	/* The packets that carry correction. */
	return count;
}

/* Gives how far a file's sound is from the voice, in the levels of 32 bands of 0 to 4 kHz every 20 ms. */
static double
voice_distance(
	const char *directory,
	const char *name,
	unsigned channels)
{
	static struct test_stream stream;
	struct test_sound sound;
	char path[1024];
	float *voice;
	FILE *input;
	double window[TEST_FRAME];
	double weight;
	double level[2];
	double real;
	double imaginary;
	double power;
	double angle;
	double sum;
	double sample;
	double cosine[TEST_FRAME];
	double sine[TEST_FRAME];
	unsigned long counted;
	size_t frame;
	size_t index;
	unsigned band;
	unsigned bin;
	unsigned channel;
	unsigned which;
	size_t got;
	int status;

	/* The voice's samples. */
	snprintf(path, sizeof(path), "%s/voice-%u.f32", directory, channels);
	voice = malloc(TEST_VOICE * channels * sizeof(voice[0]));
	input = fopen(path, "rb");
	if (voice == NULL || input == NULL)
		exit(2);

	/* All of them have to be read. */
	got = fread(voice, sizeof(voice[0]), TEST_VOICE * channels, input);
	if (got != TEST_VOICE * channels)
		exit(2);

	/* Done with the voice's file. */
	fclose(input);

	/* The file under test. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0, "file read", name);
	if (status != 0) {
		free(voice);
		return 1000.0;
	}

	/* Its sound. */
	status = sound_decode(&stream, &stream.track, &sound);
	check(status == 0, "decoder opens", name);
	stream_free(&stream);
	if (status != 0) {
		free(voice);
		return 1000.0;
	}

	/* The window and the transform's tables. */
	weight = 0.0;
	for (index = 0U; index < TEST_FRAME; index++) {
		window[index] = 0.5 - 0.5 * cos(2.0 * TEST_PI * (double)index / (double)TEST_FRAME);
		weight += window[index];
		cosine[index] = cos(2.0 * TEST_PI * (double)index / (double)TEST_FRAME);
		sine[index] = sin(2.0 * TEST_PI * (double)index / (double)TEST_FRAME);
	}

	/* Bins of 50 Hz, gathered into bands of 125 Hz. */
	sum = 0.0;
	counted = 0UL;
	for (frame = 0U; frame + TEST_FRAME <= TEST_VOICE && frame + TEST_FRAME <= sound.frames; frame += TEST_FRAME) {
		for (channel = 0U; channel < channels; channel++) {
			for (band = 0U; band < TEST_BANDS; band++) {
				level[0] = 0.0;
				level[1] = 0.0;
				for (bin = 0U; bin < 80U; bin++) {
					if ((bin * 50U) / 125U != band)
						continue;

					/* The voice's bin, then the sound's. */
					for (which = 0U; which < 2U; which++) {
						real = 0.0;
						imaginary = 0.0;
						for (index = 0U; index < TEST_FRAME; index++) {
							if (which == 0U)
								sample = voice[(frame + index) * channels + channel];
							else
								sample = sound.samples[2U * (frame + index) + channel] / 32768.0;

							/* The transform at the bin. */
							angle = (double)((bin * index) % TEST_FRAME);
							real += window[index] * sample * cosine[(size_t)angle];
							imaginary += window[index] * sample * sine[(size_t)angle];
						}

						/* The bin's power goes to its band. */
						power = 4.0 * (real * real + imaginary * imaginary) / (weight * weight);
						level[which] += power;
					}
				}

				/* The levels in decibels, none below the floor. */
				for (which = 0U; which < 2U; which++) {
					level[which] = 10.0 * log10(level[which] + 1.0e-30);
					if (level[which] < TEST_FLOOR)
						level[which] = TEST_FLOOR;
				}

				/* The distance of the two levels. */
				sum += fabs(level[0] - level[1]);
				counted++;
			}
		}
	}

	/* Enough of the voice is compared. */
	check(counted > 500UL, "voice compared", name);
	free(voice);
	free(sound.samples);

	/* Nothing compared, which the check above reports, gives no division by zero. */
	if (counted == 0UL)
		counted = 1UL;

	/* The mean distance. */
	return sum / (double)counted;
}

/* The streams that carry error correction play their normal frames as the plain ones do. */
static void
extra_correction(
	const char *directory)
{
	static const struct {
		const char *name;
		unsigned channels;
	} files[4] = {
		{ "voice-1-40", 1U },
		{ "voice-1-60", 1U },
		{ "voice-2-40", 2U },
		{ "voice-2-60", 2U }
	};
	static struct test_stream stream;
	char path[1024];
	char name[64];
	unsigned long carried;
	double plain;
	double corrected;
	unsigned index;
	int status;

	/* Each pair of files. */
	for (index = 0U; index < 4U; index++) {
		snprintf(name, sizeof(name), "%s-fec1.ogg", files[index].name);
		snprintf(path, sizeof(path), "%s/%s", directory, name);
		status = stream_read(path, &stream);
		check(status == 0, "file read", name);
		if (status != 0)
			continue;

		/* Counts the packets that carry correction. */
		carried = carriers(&stream);
		stream_free(&stream);
		check(carried >= TEST_CARRIERS, "packets carry correction", name);
		corrected = voice_distance(directory, name, files[index].channels);
		snprintf(name, sizeof(name), "%s-fec0.ogg", files[index].name);
		plain = voice_distance(directory, name, files[index].channels);
		printf("  %s: %lu packets with correction, distance %.2f dB, plain %.2f dB\n", files[index].name, carried, corrected, plain);
		check(corrected <= plain + TEST_WORSE, "corrected no worse than plain", files[index].name);
	}
}

/*
 * Writes a voice-like sound, 12 s: a sawtooth whose pitch moves between 120
 * and 200 Hz through resonances at 500 and 1500 Hz, loud and soft three times
 * a second like syllables (the encoder corrects speech, not a steady tone),
 * one channel and two (the second a little quieter and later).
 */
static void
voice_make(
	const char *directory)
{
	static double source[TEST_VOICE];
	static float mono[TEST_VOICE];
	static float stereo[2U * TEST_VOICE];
	char path[1024];
	double phase;
	double pitch;
	double first[2];
	double second[2];
	double value;
	double peak;
	double radius;
	double turn;
	double magnitude;
	size_t written;
	FILE *output;
	size_t index;

	/* A sawtooth whose pitch moves. */
	phase = 0.0;
	for (index = 0U; index < TEST_VOICE; index++) {
		pitch = 160.0 + 40.0 * sin(2.0 * TEST_PI * 0.7 * (double)index / 48000.0);
		phase += pitch / 48000.0;
		phase -= floor(phase);
		source[index] = 2.0 * phase - 1.0;
	}

	/* Two resonances, one after the other: y = x + 2 r cos(w) y1 - r^2 y2. */
	radius = 0.99;
	first[0] = 0.0;
	first[1] = 0.0;
	second[0] = 0.0;
	second[1] = 0.0;
	peak = 0.0;
	for (index = 0U; index < TEST_VOICE; index++) {
		turn = 2.0 * TEST_PI * 500.0 / 48000.0;
		value = source[index] + 2.0 * radius * cos(turn) * first[0] - radius * radius * first[1];
		first[1] = first[0];
		first[0] = value;
		turn = 2.0 * TEST_PI * 1500.0 / 48000.0;
		value = value * 0.02 + 2.0 * radius * cos(turn) * second[0] - radius * radius * second[1];
		second[1] = second[0];
		second[0] = value;
		value *= 0.1 + 0.9 * fmax(0.0, sin(2.0 * TEST_PI * 3.0 * (double)index / 48000.0));
		source[index] = value;
		magnitude = fabs(value);
		if (magnitude > peak)
			peak = magnitude;
	}

	/* One channel, and two with the second quieter and later. */
	for (index = 0U; index < TEST_VOICE; index++) {
		mono[index] = (float)(0.5 * source[index] / peak);
		stereo[2U * index] = mono[index];
		stereo[2U * index + 1U] = 0.0f;
		if (index >= 24U)
			stereo[2U * index + 1U] = 0.7f * mono[index - 24U];
	}

	/* Writes the one channel. */
	snprintf(path, sizeof(path), "%s/voice-1.f32", directory);
	output = fopen(path, "wb");
	if (output == NULL)
		exit(2);

	/* All of it has to be written. */
	written = fwrite(mono, sizeof(mono[0]), TEST_VOICE, output);
	if (written != TEST_VOICE)
		exit(2);

	/* Done with it. */
	fclose(output);

	/* Writes the two channels. */
	snprintf(path, sizeof(path), "%s/voice-2.f32", directory);
	output = fopen(path, "wb");
	if (output == NULL)
		exit(2);

	/* All of it has to be written. */
	written = fwrite(stereo, sizeof(stereo[0]), 2U * TEST_VOICE, output);
	if (written != 2U * TEST_VOICE)
		exit(2);

	/* Done with it. */
	fclose(output);
}

/* Gives the amplitude of one frequency on a channel over the measured second. */
static double
tone_amplitude(
	const struct test_sound *sound,
	unsigned channel,
	double frequency)
{
	double real;
	double imaginary;
	double sample;
	double angle;
	double amplitude;
	size_t index;

	/* Correlates the samples with a sine and a cosine at the frequency. */
	real = 0.0;
	imaginary = 0.0;
	for (index = 0U; index < TEST_SURROUND_COUNT && TEST_SURROUND_FROM + index < sound->frames; index++) {
		sample = sound->samples[2U * (TEST_SURROUND_FROM + index) + channel];
		angle = 2.0 * TEST_PI * frequency * (double)index / 48000.0;
		real += sample * cos(angle);
		imaginary += sample * sin(angle);
	}

	/* The amplitude of a sine that gives that correlation. */
	amplitude = 2.0 * sqrt(real * real + imaginary * imaginary) / (double)TEST_SURROUND_COUNT;

	/* Succeeded: the amplitude. */
	return amplitude;
}

/*
 * Checks a sound of the surround tones: the tone of each channel at its gain
 * on each side, within 5 percent, or under 1 percent where the gain is none;
 * and the start and the length.
 */
static void
surround_tones(
	const struct test_sound *sound,
	const double (*gains)[2],
	unsigned channels,
	const char *name)
{
	double expected;
	double got;
	long difference;
	unsigned channel;
	unsigned side;
	int held;

	/* The start is at 0 and the length is the file's, within 20 ms. */
	check(sound->first_us >= -2000 && sound->first_us <= 2000, "starts at 0", name);
	difference = (long)sound->frames - 96000L;
	check(difference >= -960L && difference <= 960L, "length", name);

	/* Each channel's tone on each side. */
	for (channel = 0U; channel < channels; channel++) {
		for (side = 0U; side < 2U; side++) {
			got = tone_amplitude(sound, side, 400.0 + 300.0 * (double)channel);
			expected = TEST_SURROUND_PEAK * gains[channel][side];

			/* A tone that is to be heard, or one that is not. */
			held = 0;
			if (gains[channel][side] == 0.0) {
				if (got <= 0.01 * TEST_SURROUND_PEAK)
					held = 1;
			} else if (got >= 0.95 * expected && got <= 1.05 * expected) {
				held = 1;
			}

			/* Counts and tells a wrong one. */
			check(held, "a channel's tone on its side", name);
			if (!held)
				printf("  %s: channel %u side %u amplitude %.1f, expected %.1f\n", name, channel, side, got, expected);
		}
	}
}

/*
 * A file of one mono stream a channel, whose header is changed to mapping
 * family 1, so that each stream's tone is at its channel's place.
 */
static void
surround_file(
	const char *directory,
	unsigned channels)
{
	static struct test_stream stream;
	struct test_sound sound;
	struct media_track track;
	struct media_decoder *decoder;
	unsigned char head[64];
	char path[1024];
	char name[64];
	int status;

	/* Reads the file and its header. */
	snprintf(name, sizeof(name), "surround-%u.webm", channels);
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0 && stream.track.private_size >= 21U + channels, "file read", name);
	if (status != 0 || stream.track.private_size < 21U + channels)
		return;

	/* As written, of mapping family 255, it is refused. */
	check(stream.private_data[18] == 255U, "mapping family 255", name);
	if (channels == 6U) {
		status = media_decoder_open(&stream.track, &decoder);
		check(status == MEDIA_PROBLEM_FORMAT, "family 255 refused", name);
		if (status == 0)
			media_decoder_close(decoder);
	}

	/* As family 1, the channels are placed. */
	memcpy(head, stream.private_data, stream.track.private_size);
	head[18] = 1U;
	track = stream.track;
	track.private_data = head;
	status = sound_decode(&stream, &track, &sound);
	check(status == 0, "decoder opens", name);
	stream_free(&stream);
	if (status != 0)
		return;

	/* Each channel's tone at its gain. */
	surround_tones(&sound, test_surround_gains[channels - 3U], channels, name);
	free(sound.samples);
}

/* A 5.1 file of two stereo and two mono streams, as it is written. */
static void
surround_coupled(
	const char *directory,
	const char *name)
{
	static struct test_stream stream;
	struct test_sound sound;
	char path[1024];
	int status;

	/* Reads the file. */
	snprintf(path, sizeof(path), "%s/%s", directory, name);
	status = stream_read(path, &stream);
	check(status == 0, "file read", name);
	if (status != 0)
		return;

	/* Plays it as it is. */
	status = sound_decode(&stream, &stream.track, &sound);
	check(status == 0, "decoder opens", name);
	stream_free(&stream);
	if (status != 0)
		return;

	/* Each channel's tone at its gain. */
	surround_tones(&sound, test_coupled_gains, 6U, name);
	free(sound.samples);
}

/*
 * Gives the bytes of a joined packet's first stream before the second: the
 * first byte, the written length and the frame.
 */
static size_t
surround_prefix(
	const unsigned char *packet)
{
	size_t length;
	size_t prefix;

	/* A length below 252 takes one byte, else two. */
	length = packet[1];
	prefix = 2U;
	if (packet[1] >= 252U) {
		length += 4U * (size_t)packet[2];
		prefix = 3U;
	}

	/* Succeeded: the first stream ends after its frame. */
	return prefix + length;
}

/*
 * Makes a stream of one stereo stream (first) and one mono stream (second),
 * both of one frame a packet: each packet is the first's first byte, the
 * length of its frame, its frame and then the second's packet.  The header is
 * the first's, made into three channels of mapping family 1.
 */
static void
surround_join(
	const struct test_stream *first,
	const struct test_stream *second,
	const unsigned char values[3],
	struct test_stream *joined)
{
	const struct test_packet *one;
	const struct test_packet *other;
	struct test_packet *kept;
	size_t length;
	size_t prefix;
	size_t index;
	unsigned low;

	/* The first stream's track, times and header. */
	joined->track = first->track;
	memcpy(joined->private_data, first->private_data, 19U);
	joined->private_data[9] = 3U;
	joined->private_data[18] = 1U;
	joined->private_data[19] = 2U;
	joined->private_data[20] = 1U;
	memcpy(joined->private_data + 21U, values, 3U);
	joined->track.private_data = joined->private_data;
	joined->track.private_size = 24U;

	/* Each packet of the two, side by side. */
	joined->count = 0U;
	for (index = 0U; index < first->count && index < second->count; index++) {
		one = &first->packets[index];
		other = &second->packets[index];

		/* Both are one frame after their first byte. */
		check((one->data[0] & 3U) == 0U && (other->data[0] & 3U) == 0U, "packets of one frame", "joined");
		kept = &joined->packets[index];
		kept->data = malloc(one->size + other->size + 2U);
		if (kept->data == NULL)
			exit(2);

		/* The first byte, then the frame's length in one or two bytes. */
		length = one->size - 1U;
		kept->data[0] = one->data[0];
		if (length < 252U) {
			kept->data[1] = (unsigned char)length;
			prefix = 2U;
		} else {
			low = 252U + (unsigned)((length - 252U) & 3U);
			kept->data[1] = (unsigned char)low;
			kept->data[2] = (unsigned char)((length - low) / 4U);
			prefix = 3U;
		}

		/* The first's frame and the second's packet. */
		memcpy(kept->data + prefix, one->data + 1U, length);
		memcpy(kept->data + prefix + length, other->data, other->size);
		kept->size = prefix + length + other->size;
		kept->pts_us = one->pts_us;
		joined->count++;
	}
}

/* Compares a mixed sound with the sum of its two streams' sounds decoded alone. */
static void
surround_compare(
	const struct test_sound *mixed,
	const struct test_sound *first,
	const struct test_sound *second,
	const double (*gains)[3],
	const char *name)
{
	double expected;
	double difference;
	double most;
	size_t index;
	unsigned side;

	/* The same length. */
	check(mixed->frames == first->frames && second->frames == first->frames, "the same length", name);
	if (mixed->frames != first->frames || second->frames != first->frames)
		return;

	/* The largest difference of a sample; the second's two sides are the same. */
	most = 0.0;
	for (index = 0U; index < mixed->frames; index++) {
		for (side = 0U; side < 2U; side++) {
			expected = gains[side][0] * (double)first->samples[2U * index];
			expected += gains[side][1] * (double)first->samples[2U * index + 1U];
			expected += gains[side][2] * (double)second->samples[2U * index];
			difference = fabs((double)mixed->samples[2U * index + side] - expected);
			if (difference > most)
				most = difference;
		}
	}

	/* The rounding to 16 bits only. */
	check(most <= 2.0, "the streams' sounds mixed", name);
	if (!(most <= 2.0))
		printf("  %s: differs by %.1f\n", name, most);
}

/* Each way of mapping a stereo and a mono stream to three channels. */
static void
surround_mix(
	const char *directory)
{
	static struct test_stream stereo;
	static struct test_stream mono;
	static struct test_stream joined;
	struct test_sound first;
	struct test_sound second;
	struct test_sound mixed;
	char path[1024];
	size_t which;
	int status;

	/* The stereo stream and the mono one. */
	snprintf(path, sizeof(path), "%s/2-96-audio.ogg", directory);
	status = stream_read(path, &stereo);
	check(status == 0, "file read", "joined");
	if (status != 0)
		return;

	/* The mono one, of as many packets. */
	snprintf(path, sizeof(path), "%s/1-32-audio.ogg", directory);
	status = stream_read(path, &mono);
	check(status == 0 && mono.count == stereo.count, "file read", "joined");
	if (status != 0)
		return;

	/* Each alone, to compare with. */
	status = sound_decode(&stereo, &stereo.track, &first);
	check(status == 0, "decoder opens", "joined");
	status = sound_decode(&mono, &mono.track, &second);
	check(status == 0, "decoder opens", "joined");

	/* Each mapping of the two. */
	for (which = 0U; which < 5U; which++) {
		surround_join(&stereo, &mono, test_mappings[which].values, &joined);
		status = sound_decode(&joined, &joined.track, &mixed);
		check(status == 0, "decoder opens", test_mappings[which].name);
		if (status == 0) {
			surround_compare(&mixed, &first, &second, test_mappings[which].gains, test_mappings[which].name);
			free(mixed.samples);
		}

		/* Done with the joined packets. */
		stream_free(&joined);
	}

	/* Done with the streams. */
	free(first.samples);
	free(second.samples);
	stream_free(&stereo);
	stream_free(&mono);
}

/*
 * One broken packet of the joined stream: the sound keeps its length and is
 * itself again soon after; a break in a stream that no channel takes changes
 * nothing.
 */
static void
surround_broken(
	const char *directory)
{
	static struct test_stream stereo;
	static struct test_stream mono;
	static struct test_stream joined;
	static const double frequencies[3] = { 1000.0, 3000.0, 1000.0 };
	static const unsigned sides[3] = { 0U, 1U, 1U };
	static const char *names[3] = {
		"a first length past the end", "no second stream", "a second stream of another length"
	};
	struct test_sound whole;
	struct test_sound part;
	struct test_packet *packet;
	char path[1024];
	double whole_level;
	double part_level;
	size_t end;
	size_t index;
	unsigned which;
	unsigned tone;
	unsigned mapping;
	int status;
	int same;

	/* The two streams. */
	snprintf(path, sizeof(path), "%s/2-96-audio.ogg", directory);
	status = stream_read(path, &stereo);
	check(status == 0, "file read", "broken");
	if (status != 0)
		return;

	/* The mono one. */
	snprintf(path, sizeof(path), "%s/1-32-audio.ogg", directory);
	status = stream_read(path, &mono);
	check(status == 0 && mono.count > TEST_BROKEN, "file read", "broken");
	if (status != 0)
		return;

	/* Each way of breaking a packet, with every channel used. */
	for (which = 0U; which < 3U; which++) {
		surround_join(&stereo, &mono, test_mappings[0].values, &joined);
		status = sound_decode(&joined, &joined.track, &whole);
		check(status == 0, "decoder opens", names[which]);

		/* Spoils the packet: its length, or what follows the first stream. */
		packet = &joined.packets[TEST_BROKEN];
		end = surround_prefix(packet->data);
		if (which == 0U) {
			packet->data[1] = 255U;
			packet->data[2] = 255U;
		} else if (which == 1U) {
			packet->size = end;
		} else {
			/* Two empty frames: 40 ms where the first stream has 20 ms. */
			packet->data[end] = (unsigned char)(mono.packets[TEST_BROKEN].data[0] | 1U);
			packet->size = end + 1U;
		}

		/* The same length, and the tones again 0.4 s later. */
		status = sound_decode(&joined, &joined.track, &part);
		check(status == 0 && part.frames == whole.frames, "the same length", names[which]);
		for (tone = 0U; tone < 3U; tone++) {
			whole_level = tone_share(&whole, sides[tone], frequencies[tone], 67200U, 24000U) *
			    tone_level(&whole, sides[tone], 67200U, 24000U) * tone_level(&whole, sides[tone], 67200U, 24000U);
			part_level = tone_share(&part, sides[tone], frequencies[tone], 67200U, 24000U) *
			    tone_level(&part, sides[tone], 67200U, 24000U) * tone_level(&part, sides[tone], 67200U, 24000U);
			check(sqrt(part_level) >= 0.95 * sqrt(whole_level) && sqrt(part_level) <= 1.05 * sqrt(whole_level),
			    "the tone after the break", names[which]);
		}

		/* Done with this break. */
		free(whole.samples);
		free(part.samples);
		stream_free(&joined);
	}

	/* The second stream is missing where no channel takes it. */
	mapping = 2U;
	surround_join(&stereo, &mono, test_mappings[mapping].values, &joined);
	status = sound_decode(&joined, &joined.track, &whole);
	check(status == 0, "decoder opens", "an unused stream missing");
	packet = &joined.packets[TEST_BROKEN];
	packet->size = surround_prefix(packet->data);
	status = sound_decode(&joined, &joined.track, &part);
	check(status == 0, "decoder opens", "an unused stream missing");

	/* Not one sample differs. */
	same = 0;
	if (part.frames == whole.frames) {
		same = 1;
		for (index = 0U; index < 2U * whole.frames; index++) {
			if (part.samples[index] != whole.samples[index])
				same = 0;
		}
	}

	/* The sound as it was. */
	check(same, "not one sample differs", "an unused stream missing");
	free(whole.samples);
	free(part.samples);
	stream_free(&joined);
	stream_free(&stereo);
	stream_free(&mono);
}

/*
 * Damaged copies of the 5.1 packets, one after another, each in a buffer of
 * its size: the decoder takes every one.  The sanitizers watch the reads.
 */
static void
surround_random(
	const char *directory)
{
	static struct test_stream stream;
	struct media_decoder *decoder;
	struct media_packet packet;
	struct test_sound sound;
	const struct test_packet *source;
	unsigned char *copy;
	char path[1024];
	uint32_t seed;
	unsigned changes;
	unsigned change;
	size_t at;
	unsigned which;
	int status;
	int taken;

	/* Reads the file. */
	snprintf(path, sizeof(path), "%s/coupled-6.webm", directory);
	status = stream_read(path, &stream);
	check(status == 0 && stream.count != 0U, "file read", "random");
	if (status != 0 || stream.count == 0U)
		return;

	/* One decoder for all of them. */
	status = media_decoder_open(&stream.track, &decoder);
	check(status == 0, "decoder opens", "random");
	if (status != 0) {
		stream_free(&stream);
		return;
	}

	/* The same damage in every run. */
	seed = 12345U;
	taken = 1;
	memset(&sound, 0, sizeof(sound));
	for (which = 0U; which < TEST_DAMAGED; which++) {
		source = &stream.packets[which % stream.count];
		copy = malloc(source->size);
		if (copy == NULL)
			exit(2);

		/* One to four bytes of the copy are changed. */
		memcpy(copy, source->data, source->size);
		seed = seed * 1103515245U + 12345U;
		changes = 1U + (seed >> 16) % 4U;
		for (change = 0U; change < changes; change++) {
			seed = seed * 1103515245U + 12345U;
			at = (seed >> 8) % source->size;
			seed = seed * 1103515245U + 12345U;
			copy[at] = (unsigned char)(seed >> 16);
		}

		/* Sends it and takes its sound. */
		memset(&packet, 0, sizeof(packet));
		packet.data = copy;
		packet.size = source->size;
		packet.pts_us = (int64_t)which * 20000;
		packet.keyframe = 1;
		status = media_decoder_send(decoder, &packet);
		if (status != 0)
			taken = 0;

		/* Its sound is let go. */
		sound_take(decoder, &sound);
		sound.frames = 0U;
		free(copy);
	}

	/* Every packet is taken. */
	check(taken, "packets taken", "random");
	media_decoder_close(decoder);
	free(sound.samples);
	stream_free(&stream);
}

/* Broken and unserved channel mappings are refused; bytes after the header are not read. */
static void
surround_refused(
	const char *directory)
{
	static struct test_stream stream;
	struct media_track track;
	struct media_decoder *decoder;
	unsigned char head[64];
	char path[1024];
	unsigned which;
	size_t size;
	int expected;
	int status;

	/* Reads the 5.1 file and its header: 4 streams, 2 of them stereo. */
	snprintf(path, sizeof(path), "%s/coupled-6.webm", directory);
	status = stream_read(path, &stream);
	check(status == 0 && stream.track.private_size == 27U, "file read", "refused");
	if (status != 0 || stream.track.private_size != 27U)
		return;

	/* Each way of spoiling the header, and one that only adds bytes. */
	for (which = 0U; which < 8U; which++) {
		memset(head, 0, sizeof(head));
		memcpy(head, stream.private_data, 27U);
		size = 27U;
		expected = MEDIA_PROBLEM_FORMAT;

		/* No stream; more stereo streams than streams; more than 255 sides. */
		if (which == 0U)
			head[19] = 0U;
		if (which == 1U)
			head[20] = (unsigned char)(head[19] + 1U);
		if (which == 2U) {
			head[19] = 200U;
			head[20] = 100U;
		}

		/* A value past the streams' sides; a table cut short. */
		if (which == 3U)
			head[21] = (unsigned char)(head[19] + head[20]);
		if (which == 4U)
			size = 26U;

		/* Nine channels, their values all 0; mapping family 2. */
		if (which == 5U) {
			head[9] = 9U;
			memset(head + 27, 0, 3U);
			size = 30U;
		}
		if (which == 6U)
			head[18] = 2U;

		/* Three bytes after the table are not read. */
		if (which == 7U) {
			size = 30U;
			expected = 0;
		}

		/* The decoder's answer. */
		track = stream.track;
		track.private_data = head;
		track.private_size = size;
		status = media_decoder_open(&track, &decoder);
		check(status == expected, "header's answer", "refused");
		if (status != expected)
			printf("  refused: way %u answered %d\n", which, status);

		/* A decoder that opened is let go. */
		if (status == 0)
			media_decoder_close(decoder);
	}

	/* Done with the file. */
	stream_free(&stream);
}

/* A mono stream's header with stereo packets gives the mean of the two sides on both. */
static void
surround_mono(
	const char *directory)
{
	static struct test_stream stream;
	struct test_sound plain;
	struct test_sound mean;
	struct media_track track;
	unsigned char head[64];
	char path[1024];
	double expected;
	double difference;
	double most;
	size_t index;
	unsigned side;
	int status;

	/* Reads the stereo file. */
	snprintf(path, sizeof(path), "%s/2-96-audio.ogg", directory);
	status = stream_read(path, &stream);
	check(status == 0 && stream.track.private_size >= 19U, "file read", "mono");
	if (status != 0 || stream.track.private_size < 19U)
		return;

	/* As it is, and with a header of one channel. */
	status = sound_decode(&stream, &stream.track, &plain);
	check(status == 0, "decoder opens", "mono");
	memcpy(head, stream.private_data, stream.track.private_size);
	head[9] = 1U;
	track = stream.track;
	track.private_data = head;
	status = sound_decode(&stream, &track, &mean);
	check(status == 0 && mean.frames == plain.frames, "decoder opens", "mono");

	/* Both sides are the mean, within the rounding. */
	most = 0.0;
	for (index = 0U; index < mean.frames && index < plain.frames; index++) {
		expected = 0.5 * ((double)plain.samples[2U * index] + (double)plain.samples[2U * index + 1U]);
		for (side = 0U; side < 2U; side++) {
			difference = fabs((double)mean.samples[2U * index + side] - expected);
			if (difference > most)
				most = difference;
		}
	}

	/* Done with both. */
	check(most <= 2.0, "the mean on both sides", "mono");
	free(plain.samples);
	free(mean.samples);
	stream_free(&stream);
}

/* Every check of the streams of more channels than two. */
static void
surround_test(
	const char *directory)
{
	unsigned channels;

	/* Each count of channels at its places. */
	for (channels = 3U; channels <= 8U; channels++)
		surround_file(directory, channels);

	/* 5.1 as ffmpeg writes it, in the three containers. */
	surround_coupled(directory, "coupled-6.webm");
	surround_coupled(directory, "coupled-6.ogg");
	surround_coupled(directory, "coupled-6.mp4");

	/* Hand-made packets, a seek, broken and damaged packets, and headers. */
	surround_mix(directory);
	extra_seek(directory, "coupled-6.ogg");
	surround_broken(directory);
	surround_random(directory);
	surround_refused(directory);
	surround_mono(directory);
}
