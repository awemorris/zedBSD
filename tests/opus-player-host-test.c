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
 *
 * NAMES are CHANNELS-BITRATE-APPLICATION.CONTAINER, of 2 s tones of 1 kHz
 * (left) and 3 kHz (right) starting at 0.1 s.  The seek is tried on sweeps
 * (sweep.ogg, .webm and .mp4), which do not repeat.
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

int
main(
	int argc,
	char **argv)
{
	int index;
	int compared;

	/* Refuses a run without a command and a directory. */
	if (argc < 3) {
		fprintf(stderr, "usage: opus-player-host-test voice|play|extra DIR [NAMES...]\n");
		return 2;
	}

	/* The sound the error-correcting streams are made of. */
	compared = strcmp(argv[1], "voice");
	if (compared == 0) {
		voice_make(argv[2]);
		return 0;
	}

	/* Plays the files, or checks the extra ones. */
	compared = strcmp(argv[1], "play");
	if (compared == 0) {
		for (index = 3; index < argc; index++)
			play_file(argv[2], argv[index]);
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
