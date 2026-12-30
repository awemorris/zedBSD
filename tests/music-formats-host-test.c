/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks what Music makes of WAVE files (tests/music-formats-host-test.sh
 * makes the files in the folder named on the command line): the
 * collection's list and lengths, the broken and cut files left out, a file
 * from outside the folder added, the sound libmedia decodes against what
 * ffmpeg reads of each file, the seeks, a rate not decoded, and the
 * browser's answers for the WAVE media types.
 */

#include "userland/desktop/music/music.h"
#include "userland/desktop/libbrowser/base/media-type.h"
#include "userland/desktop/libmedia/media.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The rate the sound is asked for, unless a check asks another. */
#define TEST_RATE		48000U

/* The frames taken from a decoder at once. */
#define TEST_BLOCK		4096U

/* The frames left out at each end when the rate was changed (the converter's window). */
#define TEST_EDGE		1024U

/* The root mean square of a difference a changed rate may leave, of full scale. */
#define TEST_RMS_MAX		1.0e-3

/* The most channels a file has. */
#define TEST_CHANNELS		8U

/*
 * The gains of each channel into the left and the right side, in the order
 * WAVE files give the channels; a single channel is heard on both sides.
 */
static const double test_gains[TEST_CHANNELS][2] = {
	{1.0, 0.0},
	{0.0, 1.0},
	{0.70710678, 0.70710678},
	{0.0, 0.0},
	{0.70710678, 0.0},
	{0.0, 0.70710678},
	{0.70710678, 0.0},
	{0.0, 0.70710678}
};

/*
 * One good file: its name, channels, rate, whether its samples are exact in
 * 16 bits (8- and 16-bit ones), and whether it is decoded.
 */
struct test_file {
	const char *name;
	unsigned channels;
	unsigned rate;
	int exact;
	int decoded;
};

static const struct test_file test_files[] = {
	{"take1.wav", 2U, 48000U, 1, 1},
	{"UPPER.WAV", 1U, 8000U, 1, 1},
	{"u8-mono.wav", 1U, 44100U, 1, 1},
	{"s24-96k.wav", 2U, 96000U, 0, 1},
	{"s32-22k.wav", 2U, 22050U, 0, 1},
	{"f32-176k.wav", 2U, 176400U, 0, 1},
	{"s16-192k.wav", 2U, 192000U, 1, 1},
	{"ch3.wav", 3U, 48000U, 0, 1},
	{"ch4.wav", 4U, 48000U, 0, 1},
	{"ch5.wav", 5U, 48000U, 0, 1},
	{"ch6.wav", 6U, 48000U, 0, 1},
	{"ch7.wav", 7U, 48000U, 0, 1},
	{"ch8.wav", 8U, 48000U, 0, 1},
	{"high.wav", 2U, 384000U, 1, 0}
};

/* How many checks ran and failed. */
static int checks;
static int failures;

static void expect(int good, const char *what);
static void check_list(const char *folder);
static void check_listed(const char *folder, const char *name, int listed);
static void check_broken(const char *folder);
static void check_add(const char *folder);
static void check_sound(const char *folder, const struct test_file *file, uint32_t rate);
static void check_cut_decode(const char *folder);
static void check_seek(const char *folder);
static void check_end(struct media_file *file, int64_t time_us, const char *what);
static void check_types(void);
static void check_type(const char *type, unsigned answer);
static float *read_reference(const char *folder, const char *name, const char *suffix, size_t *count);
static int decode(const char *path, uint32_t rate, int16_t **samples, size_t *frames);
static void drain(struct media_decoder *decoder, uint32_t rate, int16_t **samples, size_t *frames, size_t *room);

/*
 * Runs the checks on the files of the folder named on the command line.
 */
int
main(
	int argc,
	char **argv)
{
	char path[1024];
	size_t index;

	if (argc < 2)
		return 2;

	/* The collection, then the files' sound. */
	check_list(argv[1]);
	check_broken(argv[1]);
	check_add(argv[1]);
	for (index = 0U; index < sizeof(test_files) / sizeof(test_files[0]); index++)
		check_sound(argv[1], &test_files[index], TEST_RATE);

	/* 192 kHz down to 8 kHz, the widest window of the converter. */
	check_sound(argv[1], &test_files[6], 8000U);
	check_cut_decode(argv[1]);
	check_seek(argv[1]);
	check_types();

	/* A file of an unknown kind of rate is left for another decoder. */
	(void)snprintf(path, sizeof(path), "%s/library/high.wav", argv[1]);
	{
		int16_t *samples;
		size_t frames;
		int error;

		error = decode(path, TEST_RATE, &samples, &frames);
		expect(error != 0 && frames == 0U, "384 kHz is refused");
		free(samples);
	}

	mu_library_release();
	if (failures != 0) {
		printf("music-formats-host-test: FAIL (%d of %d)\n", failures, checks);
		return 1;
	}
	printf("music-formats-host-test: PASS (%d checks)\n", checks);
	return 0;
}

/* The log of the collection goes nowhere. */
void
mu_log(
	const char *format,
	...)
{
	(void)format;
}

/* Counts a check, and names one that does not hold. */
static void
expect(
	int good,
	const char *what)
{
	checks++;
	if (!good) {
		printf("FAIL %s\n", what);
		failures++;
	}
}

/* The collection of the folder: the good files, their names and lengths. */
static void
check_list(
	const char *folder)
{
	const struct mu_song *songs;
	const struct mu_album *albums;
	const float *reference;
	float *samples;
	char path[1024];
	char what[1200];
	size_t count;
	size_t album_count;
	size_t expected;
	size_t index;
	size_t values;
	long song;
	int error;
	int64_t ms;

	mu_library_set_cache("");
	(void)snprintf(path, sizeof(path), "%s/library", folder);
	error = mu_library_scan(path);
	expect(error == 0, "scan");

	/*
	 * The songs: the 14 WAVE files, tagged.m4a and plain.mp4; of broken/,
	 * the cuts that keep the whole header (44 to 200 bytes: 157), and
	 * data-huge, data-zero, ratemax and odd.
	 */
	songs = mu_songs(&count);
	expected = sizeof(test_files) / sizeof(test_files[0]) + 2U + 157U + 4U;
	(void)snprintf(what, sizeof(what), "%lu songs, %lu expected", (unsigned long)count, (unsigned long)expected);
	expect(count == expected, what);

	/* The first example: its title is the file's name, with no artist and no album, 3 seconds. */
	check_listed(folder, "take1.wav", 1);
	(void)snprintf(path, sizeof(path), "%s/library/take1.wav", folder);
	song = mu_library_find(path);
	if (song >= 0) {
		albums = mu_albums(&album_count);
		expect(strcmp(songs[song].title, "take1") == 0, "title from the file name");
		expect(strcmp(songs[song].artist, "Unknown Artist") == 0, "no artist");
		expect(strcmp(albums[songs[song].album].title, "Unknown Album") == 0, "no album");
		expect(songs[song].duration_ms == 3000, "3 seconds");
	}

	/* A tagged m4a and an untagged mp4 as before. */
	(void)snprintf(path, sizeof(path), "%s/library/tagged.m4a", folder);
	song = mu_library_find(path);
	expect(song >= 0 && strcmp(songs[song].title, "Tagged Song") == 0 && strcmp(songs[song].artist, "Tagged Artist") == 0, "tagged m4a");
	(void)snprintf(path, sizeof(path), "%s/library/plain.mp4", folder);
	song = mu_library_find(path);
	expect(song >= 0 && strcmp(songs[song].title, "plain") == 0, "mp4");

	/* Each good WAVE file is listed, its length what ffmpeg's samples say. */
	for (index = 0U; index < sizeof(test_files) / sizeof(test_files[0]); index++) {
		check_listed(folder, test_files[index].name, 1);
		(void)snprintf(path, sizeof(path), "%s/library/%s", folder, test_files[index].name);
		song = mu_library_find(path);
		if (song < 0)
			continue;
		samples = read_reference(folder, test_files[index].name, "f32", &values);
		reference = samples;
		if (reference == NULL) {
			expect(0, "reference");
			continue;
		}
		ms = (int64_t)(values / test_files[index].channels * 1000U / test_files[index].rate);
		(void)snprintf(what, sizeof(what), "length of %s: %lld ms, %lld expected", test_files[index].name,
		    (long long)songs[song].duration_ms, (long long)ms);
		expect(songs[song].duration_ms == ms, what);
		free(samples);
	}
}

/* A file of the library folder is in the collection, or is not. */
static void
check_listed(
	const char *folder,
	const char *name,
	int listed)
{
	char path[1024];
	char what[1200];
	long song;

	(void)snprintf(path, sizeof(path), "%s/library/%s", folder, name);
	song = mu_library_find(path);
	(void)snprintf(what, sizeof(what), "%s %s", name, listed ? "listed" : "left out");
	expect((song >= 0) == listed, what);
}

/* The broken and cut files. */
static void
check_broken(
	const char *folder)
{
	static const char *const out[] = {"fmt-huge.wav", "junk-huge.wav", "align0.wav", "ch0.wav", "ch9.wav",
	    "rate0.wav", "nofmt.wav", "text.wav", "avi.wav"};
	static const char *const in[] = {"data-huge.wav", "data-zero.wav", "ratemax.wav", "odd.wav"};
	const struct mu_song *songs;
	char name[64];
	char path[1024];
	size_t count;
	size_t index;
	unsigned length;
	long song;

	for (index = 0U; index < sizeof(out) / sizeof(out[0]); index++) {
		(void)snprintf(name, sizeof(name), "broken/%s", out[index]);
		check_listed(folder, name, 0);
	}
	for (index = 0U; index < sizeof(in) / sizeof(in[0]); index++) {
		(void)snprintf(name, sizeof(name), "broken/%s", in[index]);
		check_listed(folder, name, 1);
	}

	/* A cut before the header's end is no sound; from 44 bytes on the file reaches its end. */
	for (length = 0U; length <= 200U; length++) {
		(void)snprintf(name, sizeof(name), "broken/trunc-%03u.wav", length);
		check_listed(folder, name, length >= 44U);
	}

	/* A data size of 0 or past the file takes the file's end: 200 frames at 8 kHz. */
	songs = mu_songs(&count);
	(void)snprintf(path, sizeof(path), "%s/library/broken/data-zero.wav", folder);
	song = mu_library_find(path);
	expect(song >= 0 && songs[song].duration_ms == 25, "data size 0 reaches the end");
	(void)snprintf(path, sizeof(path), "%s/library/broken/data-huge.wav", folder);
	song = mu_library_find(path);
	expect(song >= 0 && songs[song].duration_ms == 25, "a data size past the file reaches the end");
}

/* A file from outside the folder (a command line, a drop) is added. */
static void
check_add(
	const char *folder)
{
	char path[1024];
	long song;
	int error;

	(void)snprintf(path, sizeof(path), "%s/outside/drop.wav", folder);
	error = mu_library_add_file(path, &song);
	expect(error == 0, "a WAVE file added");
	(void)snprintf(path, sizeof(path), "%s/library/broken/text.wav", folder);
	error = mu_library_add_file(path, &song);
	expect(error != 0, "a text file not added");
}

/*
 * The decoded sound of a file at a rate against ffmpeg's samples of it,
 * mixed into two sides: the same at the file's own rate (within 1 for
 * samples of more than 16 bits and for mixed channels), and close at
 * another rate.
 */
static void
check_sound(
	const char *folder,
	const struct test_file *file,
	uint32_t rate)
{
	const char *suffix;
	float *reference;
	int16_t *samples;
	int16_t *bytes;
	double gains[TEST_CHANNELS][2];
	double sums[2];
	double normal;
	double value;
	double side;
	double expected;
	double sum;
	double worst;
	char path[1024];
	char what[1200];
	size_t values;
	size_t reference_frames;
	size_t frames;
	size_t first;
	size_t last;
	size_t i;
	unsigned channel;
	unsigned output;
	int error;
	long difference;

	if (!file->decoded)
		return;

	/* The samples ffmpeg reads at the rate asked, and libmedia's. */
	suffix = "f32";
	if (file->rate != rate)
		suffix = rate == 48000U ? "48000.f32" : "8000.f32";
	reference = read_reference(folder, file->name, suffix, &values);
	(void)snprintf(path, sizeof(path), "%s/library/%s", folder, file->name);
	error = decode(path, rate, &samples, &frames);
	(void)snprintf(what, sizeof(what), "%s decodes at %u (%d)", file->name, (unsigned)rate, error);
	expect(error == 0 && reference != NULL, what);
	if (error != 0 || reference == NULL) {
		free(reference);
		free(samples);
		return;
	}
	reference_frames = values / file->channels;
	(void)snprintf(what, sizeof(what), "%s at %u: %lu frames, %lu expected", file->name, (unsigned)rate,
	    (unsigned long)frames, (unsigned long)reference_frames);
	expect(frames + 2U >= reference_frames && frames <= reference_frames + 2U, what);

	/* The gains of this many channels, so that neither side passes full scale. */
	sums[0] = 0.0;
	sums[1] = 0.0;
	for (channel = 0U; channel < file->channels; channel++) {
		for (output = 0U; output < 2U; output++) {
			gains[channel][output] = test_gains[channel][output];
			sums[output] += test_gains[channel][output];
		}
	}
	normal = sums[0] > sums[1] ? sums[0] : sums[1];
	if (normal < 1.0)
		normal = 1.0;
	for (channel = 0U; channel < file->channels; channel++) {
		for (output = 0U; output < 2U; output++)
			gains[channel][output] = gains[channel][output] / normal;
	}
	if (file->channels == 1U) {
		gains[0][0] = 1.0;
		gains[0][1] = 1.0;
	}

	/* The ends of a changed rate are the windows', left out. */
	first = 0U;
	last = frames < reference_frames ? frames : reference_frames;
	if (file->rate != rate) {
		first = TEST_EDGE;
		last = last > TEST_EDGE ? last - TEST_EDGE : 0U;
	}
	sum = 0.0;
	worst = 0.0;
	for (i = first; i < last; i++) {
		for (output = 0U; output < 2U; output++) {
			side = 0.0;
			for (channel = 0U; channel < file->channels; channel++) {
				value = reference[i * file->channels + channel];
				side += value * gains[channel][output];
			}
			expected = floor(side * 32768.0 + 0.5);
			if (expected > 32767.0)
				expected = 32767.0;
			if (expected < -32768.0)
				expected = -32768.0;
			difference = (long)samples[i * 2U + output] - (long)expected;
			if (labs(difference) > worst)
				worst = (double)labs(difference);
			sum += (double)difference * (double)difference;
		}
	}
	if (file->rate != rate) {
		value = last > first ? sqrt(sum / (double)((last - first) * 2U)) / 32768.0 : 1.0;
		(void)snprintf(what, sizeof(what), "%s at %u: rms %g", file->name, (unsigned)rate, value);
		expect(value <= TEST_RMS_MAX, what);
	} else {
		(void)snprintf(what, sizeof(what), "%s: worst difference %g", file->name, worst);
		expect(worst <= (file->exact && file->channels <= 2U ? 0.0 : 1.0), what);
	}

	/* The same rate, two channels of 16 bits: byte for byte. */
	if (file->rate == rate && strcmp(file->name, "take1.wav") == 0) {
		bytes = (int16_t *)read_reference(folder, file->name, "s16", &values);
		expect(bytes != NULL && values * sizeof(float) == frames * 2U * sizeof(int16_t) &&
		    memcmp(bytes, samples, frames * 2U * sizeof(int16_t)) == 0, "take1.wav byte for byte");
		free(bytes);
	}
	free(reference);
	free(samples);
}

/* Every listed broken or cut file decodes to its end without a fault. */
static void
check_cut_decode(
	const char *folder)
{
	int16_t *samples;
	char path[1024];
	size_t frames;
	unsigned length;
	int error;

	for (length = 44U; length <= 200U; length++) {
		(void)snprintf(path, sizeof(path), "%s/library/broken/trunc-%03u.wav", folder, length);
		error = decode(path, TEST_RATE, &samples, &frames);
		expect(error == 0, "a cut file decodes");
		free(samples);
	}
	(void)snprintf(path, sizeof(path), "%s/library/broken/odd.wav", folder);
	error = decode(path, TEST_RATE, &samples, &frames);
	expect(error == 0 && frames > 0U, "an odd chunk before the data");
	free(samples);
}

/* The seeks: inside the song, past its end, the largest time and one whose frames overflow 64 bits. */
static void
check_seek(
	const char *folder)
{
	struct media_file *file;
	struct media_packet packet;
	char path[1024];
	int status;
	int error;

	(void)snprintf(path, sizeof(path), "%s/library/take1.wav", folder);
	error = media_file_open(path, &file);
	expect(error == 0, "open for seeks");
	if (error != 0)
		return;

	/* Into the song: the packet of 1.5 s, which is 1024 frames at most before it. */
	status = media_file_seek(file, 1500000);
	expect(status == 0, "seek");
	status = media_file_read(file, &packet);
	expect(status == 0 && packet.pts_us <= 1500000 && packet.pts_us > 1500000 - 21334, "seek into the song");

	/* Past the end, the largest time, and 2^64 / 48000 microseconds and a bit: the end. */
	check_end(file, 10000000, "seek past the end");
	check_end(file, INT64_MAX, "seek to the largest time");
	check_end(file, INT64_C(384307168202283), "seek to a time whose frames overflow");

	/* Before the start: the start. */
	status = media_file_seek(file, -5);
	expect(status == 0 && media_file_read(file, &packet) == 0 && packet.pts_us == 0, "seek before the start");
	media_file_close(file);
}

/*
 * A seek to a time past the end of take1.wav (3 s, 144000 frames) stops at
 * the end: at most its last packet (1024 frames at most, from 2.978 s on),
 * then nothing.
 */
static void
check_end(
	struct media_file *file,
	int64_t time_us,
	const char *what)
{
	struct media_packet packet;
	int status;

	status = media_file_seek(file, time_us);
	if (status != 0) {
		expect(0, what);
		return;
	}
	status = media_file_read(file, &packet);
	if (status == 0) {
		expect(packet.pts_us >= 3000000 - 21334 && packet.pts_us < 3000000, what);
		status = media_file_read(file, &packet);
	}
	expect(status == ENODATA, what);
}

/* What the browser answers for the WAVE, MP3 and FLAC media types. */
static void
check_types(void)
{
	static const char *const names[] = {"audio/wav", "audio/wave", "audio/x-wav", "audio/vnd.wave", "Audio/WAVE"};
	static const char *const mpeg[] = {"audio/mpeg", "audio/mp3", "audio/x-mp3", "Audio/MPEG"};
	static const char *const flac[] = {"audio/flac", "audio/x-flac", "Audio/FLAC"};
	char type[128];
	unsigned given;
	unsigned kinds;
	size_t index;
	int error;

	for (index = 0U; index < sizeof(names) / sizeof(names[0]); index++) {
		check_type(names[index], MEDIA_TYPE_MAYBE);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"1\"", names[index]);
		check_type(type, MEDIA_TYPE_PROBABLY);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"2\"", names[index]);
		check_type(type, MEDIA_TYPE_NO);
	}
	check_type("video/wave", MEDIA_TYPE_NO);

	/* MP3: its type names its codec; nothing else goes in it, and Media Source does not take it. */
	for (index = 0U; index < sizeof(mpeg) / sizeof(mpeg[0]); index++) {
		check_type(mpeg[index], MEDIA_TYPE_PROBABLY);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"mp3\"", mpeg[index]);
		check_type(type, MEDIA_TYPE_PROBABLY);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"mp4a.40.2\"", mpeg[index]);
		check_type(type, MEDIA_TYPE_NO);
		error = wb_media_type_check(mpeg[index], strlen(mpeg[index]), MEDIA_TYPE_MSE, &given, &kinds);
		expect(error == 0 && given == MEDIA_TYPE_NO, "no MP3 in Media Source");
	}
	check_type("video/mpeg", MEDIA_TYPE_NO);

	/* FLAC: as MP3, its type names its codec. */
	for (index = 0U; index < sizeof(flac) / sizeof(flac[0]); index++) {
		check_type(flac[index], MEDIA_TYPE_PROBABLY);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"flac\"", flac[index]);
		check_type(type, MEDIA_TYPE_PROBABLY);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"mp3\"", flac[index]);
		check_type(type, MEDIA_TYPE_NO);
		(void)snprintf(type, sizeof(type), "%s; codecs=\"1\"", flac[index]);
		check_type(type, MEDIA_TYPE_NO);
		error = wb_media_type_check(flac[index], strlen(flac[index]), MEDIA_TYPE_MSE, &given, &kinds);
		expect(error == 0 && given == MEDIA_TYPE_NO, "no FLAC in Media Source");
	}
	check_type("video/flac", MEDIA_TYPE_NO);
}

/* One answer of canPlayType. */
static void
check_type(
	const char *type,
	unsigned answer)
{
	char what[256];
	unsigned given;
	unsigned kinds;
	int error;

	error = wb_media_type_check(type, strlen(type), MEDIA_TYPE_PLAY, &given, &kinds);
	(void)snprintf(what, sizeof(what), "canPlayType %s: %u, %u expected", type, given, answer);
	expect(error == 0 && given == answer, what);
}

/* A reference file of the folder's refs/, as 32-bit values; NULL when it cannot be read. */
static float *
read_reference(
	const char *folder,
	const char *name,
	const char *suffix,
	size_t *count)
{
	char path[1024];
	FILE *stream;
	float *values;
	long size;
	size_t got;

	(void)snprintf(path, sizeof(path), "%s/refs/%s.%s", folder, name, suffix);
	stream = fopen(path, "rb");
	if (stream == NULL)
		return NULL;
	(void)fseek(stream, 0L, SEEK_END);
	size = ftell(stream);
	(void)fseek(stream, 0L, SEEK_SET);
	values = malloc((size_t)size + sizeof(float));
	if (values == NULL) {
		(void)fclose(stream);
		return NULL;
	}
	got = fread(values, 1U, (size_t)size, stream);
	(void)fclose(stream);
	if (got != (size_t)size) {
		free(values);
		return NULL;
	}
	*count = (size_t)size / sizeof(float);
	return values;
}

/*
 * Decodes a file's first sound track to 16-bit stereo at a rate, as Music's
 * player does.  Returns 0 with the samples (to be freed), or an errno value
 * or decoder problem with none.
 */
static int
decode(
	const char *path,
	uint32_t rate,
	int16_t **samples,
	size_t *frames)
{
	struct media_file *file;
	struct media_decoder *decoder;
	const struct media_track *track;
	struct media_packet packet;
	size_t room;
	unsigned index;
	unsigned count;
	int error;
	int status;

	*samples = NULL;
	*frames = 0U;
	room = 0U;
	error = media_file_open(path, &file);
	if (error != 0)
		return error;
	count = media_file_track_count(file);
	track = NULL;
	for (index = 0U; index < count; index++) {
		track = media_file_track(file, index);
		if (track != NULL && track->kind == MEDIA_TRACK_AUDIO)
			break;
	}
	if (track == NULL || index == count) {
		media_file_close(file);
		return ENOENT;
	}
	error = media_decoder_open(track, &decoder);
	if (error != 0) {
		media_file_close(file);
		return error;
	}
	for (;;) {
		status = media_file_read(file, &packet);
		if (status != 0)
			break;
		if (packet.track != index)
			continue;
		status = media_decoder_send(decoder, &packet);
		if (status == EAGAIN) {
			drain(decoder, rate, samples, frames, &room);
			status = media_decoder_send(decoder, &packet);
		}
		if (status != 0)
			break;
		drain(decoder, rate, samples, frames, &room);
	}
	if (status == ENODATA) {
		status = media_decoder_send(decoder, NULL);
		drain(decoder, rate, samples, frames, &room);
	}
	media_decoder_close(decoder);
	media_file_close(file);
	return status;
}

/* Takes what the decoder has ready. */
static void
drain(
	struct media_decoder *decoder,
	uint32_t rate,
	int16_t **samples,
	size_t *frames,
	size_t *room)
{
	int16_t block[TEST_BLOCK * 2U];
	int16_t *grown;
	int64_t time_us;
	size_t got;
	int ready;

	for (;;) {
		ready = media_decoder_receive(decoder, &time_us);
		if (ready <= 0)
			return;
		for (;;) {
			got = media_decoder_sound(decoder, block, TEST_BLOCK, rate);
			if (got == 0U)
				break;
			if (*frames + got > *room) {
				*room = (*frames + got) * 2U;
				grown = realloc(*samples, *room * 2U * sizeof(int16_t));
				if (grown == NULL)
					exit(2);
				*samples = grown;
			}
			memcpy(*samples + *frames * 2U, block, got * 2U * sizeof(int16_t));
			*frames += got;
		}
	}
}
