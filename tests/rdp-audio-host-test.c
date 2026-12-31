/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Remote Desktop session's sound (rdp-audio.c): when the
 * stream starts and stops, when a block is confirmed and with which stamp,
 * what is dropped when too much is held, and what happens without a sound
 * device or after the sound service went.  The streams are stand-ins whose
 * positions, events and errors the cases set; the time is a parameter.
 */

#include "userland/desktop/rdp/rdp-audio.h"

#include <keiland/keiland.h>

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* One 20 ms block of 48 kHz stereo, in frames and bytes. */
#define BLOCK_FRAMES	960U
#define BLOCK_BYTES	3840U

/* The most confirmations one case sends. */
#define CONFIRMS	256U

/* The stand-in stream: its shape and its positions. */
struct kl_audio_stream {
	struct kl_audio_format format;
	uint64_t written;
	uint64_t consumed;
};

/* What the confirmations said, in order. */
struct confirm {
	uint16_t stamp;
	uint8_t block;
};

/* The stream opened last, the confirmations made and what the stand-ins saw and were set to do. */
static struct kl_audio_stream *current;
static struct confirm confirms[CONFIRMS];
static unsigned confirm_count;
static unsigned open_calls;
static unsigned close_calls;
static unsigned start_calls;
static unsigned stop_calls;
static unsigned drain_calls;
static int open_error;
static int lost;
static unsigned pending_events;
static unsigned char pcm[BLOCK_BYTES * 30U];

static void confirm_block(void *user, uint16_t stamp, uint8_t block);
static struct rdp_audio *make(void);
static void reset(void);
static void send_block(struct rdp_audio *audio, unsigned frames, uint16_t stamp, uint8_t block, int64_t now);
static void expect_confirm(unsigned at, uint16_t stamp, uint8_t block);
static void test_stamps(void);
static void test_start_and_underrun(void);
static void test_held_and_table(void);
static void test_streams(void);

/*
 * Opens the stand-in stream, or fails as the case asks.
 */
int
kl_audio_stream_open(
	const struct kl_audio_format *format,
	struct kl_audio_stream **stream)
{
	struct kl_audio_stream *made;

	/* A case may refuse the device. */
	open_calls++;
	if (open_error != 0)
		return open_error;

	/* The case reads the stream it opened. */
	made = calloc(1U, sizeof(*made));
	assert(made != NULL);
	made->format = *format;
	current = made;
	*stream = made;
	return 0;
}

/*
 * Closes the stream and forgets it.
 */
void
kl_audio_stream_close(
	struct kl_audio_stream *stream)
{
	close_calls++;
	if (current == stream)
		current = NULL;

	/* Freed like the real one. */
	free(stream);
}

/*
 * Counts the starts; a lost service refuses.
 */
int
kl_audio_stream_start(
	struct kl_audio_stream *stream)
{
	(void)stream;
	start_calls++;
	if (lost != 0)
		return EPIPE;

	/* Succeeded. */
	return 0;
}

/*
 * A stop finds underruns told before it, as the real stream does.
 */
int
kl_audio_stream_stop(
	struct kl_audio_stream *stream)
{
	(void)stream;
	stop_calls++;
	pending_events |= KL_AUDIO_EVENT_UNDERRUN;
	if (lost != 0)
		return EPIPE;

	/* Succeeded. */
	return 0;
}

/*
 * Counts the drains; a lost service refuses.
 */
int
kl_audio_stream_drain(
	struct kl_audio_stream *stream)
{
	(void)stream;
	drain_calls++;
	if (lost != 0)
		return EPIPE;

	/* Succeeded. */
	return 0;
}

/*
 * Takes what fits in the buffer.
 */
size_t
kl_audio_stream_write(
	struct kl_audio_stream *stream,
	const void *frames,
	size_t count)
{
	uint64_t room;

	/* The sound itself is not kept. */
	(void)frames;
	room = stream->format.buffer_frames - (stream->written - stream->consumed);
	if (count > room)
		count = (size_t)room;

	/* The stream holds that much more. */
	stream->written += count;
	return count;
}

/*
 * The position written, as the case's stream keeps it.
 */
uint64_t
kl_audio_stream_written(
	const struct kl_audio_stream *stream)
{
	return stream->written;
}

/*
 * The position played, which the cases set.
 */
uint64_t
kl_audio_stream_consumed(
	const struct kl_audio_stream *stream)
{
	return stream->consumed;
}

/*
 * Gives the events the case set, once.
 */
int
kl_audio_stream_dispatch(
	struct kl_audio_stream *stream,
	unsigned *events)
{
	(void)stream;
	*events = pending_events;
	pending_events = 0U;
	if (lost != 0)
		return EPIPE;

	/* Succeeded. */
	return 0;
}

/*
 * Runs the cases.
 */
int
main(
	void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	test_stamps();
	test_start_and_underrun();
	test_held_and_table();
	test_streams();
	printf("rdp-audio: PASS\n");

	/* Succeeded: every case held. */
	return 0;
}

/* Records a confirmation. */
static void
confirm_block(
	void *user,
	uint16_t stamp,
	uint8_t block)
{
	assert(user == &confirm_count);
	assert(confirm_count < CONFIRMS);
	confirms[confirm_count].stamp = stamp;
	confirms[confirm_count].block = block;
	confirm_count++;
}

/* A new sound for a case. */
static struct rdp_audio *
make(void)
{
	struct rdp_audio *audio;

	/* A new sound, and the stand-ins forgotten. */
	reset();
	audio = rdp_audio_create(confirm_block, &confirm_count);
	assert(audio != NULL);
	return audio;
}

/* Forgets what the stand-ins saw. */
static void
reset(void)
{
	confirm_count = 0U;
	open_calls = 0U;
	close_calls = 0U;
	start_calls = 0U;
	stop_calls = 0U;
	drain_calls = 0U;
	open_error = 0;
	lost = 0;
	pending_events = 0U;
}

/* Gives the sound a block of so many frames of 48 kHz stereo. */
static void
send_block(
	struct rdp_audio *audio,
	unsigned frames,
	uint16_t stamp,
	uint8_t block,
	int64_t now)
{
	assert(frames * 4U <= sizeof(pcm));
	rdp_audio_data(audio, pcm, frames * 4U, stamp, block, now);
}

/* Checks one confirmation, printing it when it differs. */
static void
expect_confirm(
	unsigned at,
	uint16_t stamp,
	uint8_t block)
{
	assert(at < confirm_count);
	if (confirms[at].stamp != stamp || confirms[at].block != block)
		printf("confirm %u: stamp 0x%04x block %u\n", at, confirms[at].stamp, confirms[at].block);

	/* Both numbers must be as expected. */
	assert(confirms[at].stamp == stamp);
	assert(confirms[at].block == block);
}

/* 20 ms blocks: the fifth starts the stream; each is confirmed once taken, its stamp moved on. */
static void
test_stamps(void)
{
	struct rdp_audio *audio;
	unsigned i;
	int wait;

	/* A stream of the format the server names. */
	audio = make();
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 1U && current != NULL);
	assert(current->format.format == KL_AUDIO_FORMAT_S16_LE);
	assert(current->format.rate == 48000U && current->format.channels == 2U);
	assert(current->format.buffer_frames == 24000U);

	/* Five blocks of 20 ms; the fifth starts it. */
	for (i = 0U; i < 5U; i++) {
		assert(start_calls == 0U);
		send_block(audio, BLOCK_FRAMES, (uint16_t)(0xFFF0U + i), (uint8_t)(i + 1U), 20 * (int64_t)i);
		wait = rdp_audio_run(audio, 20 * (int64_t)i);
		assert(wait == 10);
	}

	/* Nothing is confirmed before anything is played. */
	assert(start_calls == 1U && confirm_count == 0U);
	assert(current->written == 4800U);

	/* The first block only; 0xFFF0 + 200 ms wraps to 0x00B8. */
	current->consumed = 960U;
	wait = rdp_audio_run(audio, 200);
	assert(wait == 10 && confirm_count == 1U);
	expect_confirm(0U, 0x00B8U, 1U);

	/* Two at once, in order: 0xFFF1 + 190, 0xFFF2 + 170. */
	current->consumed = 2880U;
	(void)rdp_audio_run(audio, 210);
	assert(confirm_count == 3U);
	expect_confirm(1U, 0x00AFU, 2U);
	expect_confirm(2U, 0x009CU, 3U);

	/* The rest, and then nothing is due: 0xFFF3 + 160, 0xFFF4 + 140. */
	current->consumed = 4800U;
	wait = rdp_audio_run(audio, 220);
	assert(wait == -1 && confirm_count == 5U);
	expect_confirm(3U, 0x0093U, 4U);
	expect_confirm(4U, 0x0080U, 5U);
	assert(stop_calls == 0U && drain_calls == 0U);

	/* Nothing more is confirmed by the end. */
	rdp_audio_destroy(audio);
	assert(close_calls == 1U && confirm_count == 5U);
	printf("stamps and order: ok\n");
}

/* A short sound starts after 150 ms; a dry ring stops the stream, which starts again at 100 ms held. */
static void
test_start_and_underrun(void)
{
	struct rdp_audio *audio;
	unsigned i;
	int wait;

	/* A short sound starts by time. */
	audio = make();
	rdp_audio_format(audio, 48000U, 2U);
	send_block(audio, 1440U, 7U, 1U, 1000);
	wait = rdp_audio_run(audio, 1000);
	assert(wait == 10 && start_calls == 0U);
	(void)rdp_audio_run(audio, 1149);
	assert(start_calls == 0U);
	(void)rdp_audio_run(audio, 1150);
	assert(start_calls == 1U);

	/* Played and then dry: stopped, with nothing held and nothing due. */
	current->consumed = current->written;
	(void)rdp_audio_run(audio, 1160);
	assert(confirm_count == 1U);
	pending_events = KL_AUDIO_EVENT_UNDERRUN;
	wait = rdp_audio_run(audio, 1200);
	assert(wait == -1 && stop_calls == 1U && start_calls == 1U);

	/* The next blocks start it again only once 100 ms are held. */
	for (i = 0U; i < 4U; i++) {
		send_block(audio, BLOCK_FRAMES, 0U, (uint8_t)(i + 2U), 1300 + 20 * (int64_t)i);
		(void)rdp_audio_run(audio, 1300 + 20 * (int64_t)i);
		assert(start_calls == 1U);
	}

	/* The fifth block's worth starts it again. */
	send_block(audio, BLOCK_FRAMES, 0U, 6U, 1380);
	(void)rdp_audio_run(audio, 1380);
	assert(start_calls == 2U);

	/* The underruns told while it stopped do not stop it again. */
	(void)rdp_audio_run(audio, 1390);
	assert(stop_calls == 1U);

	/* The stream goes. */
	rdp_audio_destroy(audio);
	printf("start and underrun: ok\n");
}

/* Above 400 ms held a block is dropped; more than 64 waiting lets the oldest go; a long block fits in part. */
static void
test_held_and_table(void)
{
	struct rdp_audio *audio;
	unsigned i;

	/* 21 blocks of 20 ms fill 420 ms; the 22nd is dropped and confirmed with its own stamp. */
	audio = make();
	rdp_audio_format(audio, 48000U, 2U);
	for (i = 0U; i < 21U; i++)
		send_block(audio, BLOCK_FRAMES, (uint16_t)i, (uint8_t)i, 500);

	/* The last block fits. */
	assert(confirm_count == 0U && current->written == 20160U);
	send_block(audio, BLOCK_FRAMES, 21U, 21U, 500);
	assert(confirm_count == 1U && current->written == 20160U);
	expect_confirm(0U, 21U, 21U);
	rdp_audio_destroy(audio);
	assert(confirm_count == 1U);

	/* 70 blocks of 1 ms: the six oldest are let go, the rest once played, all in order. */
	audio = make();
	rdp_audio_format(audio, 48000U, 2U);
	for (i = 0U; i < 70U; i++)
		send_block(audio, 48U, 100U, (uint8_t)i, 600);

	/* The oldest six were let go. */
	assert(confirm_count == 6U);
	current->consumed = current->written;
	(void)rdp_audio_run(audio, 600);
	assert(confirm_count == 70U);
	for (i = 0U; i < 70U; i++)
		expect_confirm(i, 100U, (uint8_t)i);

	/* The stream goes. */
	rdp_audio_destroy(audio);

	/* 600 ms at once: the 500 ms that fit, confirmed once all of them are taken. */
	audio = make();
	rdp_audio_format(audio, 48000U, 2U);
	send_block(audio, 28800U, 5U, 9U, 700);
	assert(current->written == 24000U && confirm_count == 0U);
	current->consumed = 23999U;
	(void)rdp_audio_run(audio, 700);
	assert(confirm_count == 0U);
	current->consumed = 24000U;
	(void)rdp_audio_run(audio, 700);
	assert(confirm_count == 1U);
	rdp_audio_destroy(audio);
	printf("held limit and table: ok\n");
}

/* No device, another format, the end of the sound, and a lost service. */
static void
test_streams(void)
{
	struct rdp_audio *audio;
	int wait;

	/* Without a device every block is confirmed at once, and each format tries again. */
	audio = make();
	open_error = ENODEV;
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 1U);
	send_block(audio, BLOCK_FRAMES, 1U, 1U, 10);
	send_block(audio, BLOCK_FRAMES, 2U, 2U, 30);
	send_block(audio, BLOCK_FRAMES, 3U, 3U, 50);
	assert(confirm_count == 3U);
	expect_confirm(2U, 3U, 3U);
	wait = rdp_audio_run(audio, 60);
	assert(wait == -1);
	rdp_audio_close(audio);
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 2U);
	open_error = EAGAIN;
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 3U);

	/* Once it opens, the same format keeps the stream; another one takes a new one. */
	open_error = 0;
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 4U);
	rdp_audio_format(audio, 48000U, 2U);
	assert(open_calls == 4U && close_calls == 0U);
	send_block(audio, BLOCK_FRAMES, 4U, 4U, 100);
	rdp_audio_format(audio, 44100U, 1U);
	assert(close_calls == 1U && open_calls == 5U && confirm_count == 4U);
	expect_confirm(3U, 4U, 4U);
	assert(current->format.rate == 44100U && current->format.channels == 1U);
	assert(current->format.buffer_frames == 22050U);

	/* The end without anything written does nothing; with 20 ms it starts and drains. */
	rdp_audio_close(audio);
	assert(start_calls == 0U && drain_calls == 0U);
	rdp_audio_data(audio, pcm, 882U * 2U, 5U, 5U, 200);
	rdp_audio_close(audio);
	assert(start_calls == 1U && drain_calls == 1U);

	/* Drained: the next blocks wait for a start again, and the old one is confirmed once played. */
	current->consumed = current->written;
	pending_events = KL_AUDIO_EVENT_DRAINED;
	(void)rdp_audio_run(audio, 220);
	assert(confirm_count == 5U && start_calls == 1U);

	/* The end while running drains without another start. */
	rdp_audio_data(audio, pcm, 4410U * 2U, 6U, 6U, 300);
	(void)rdp_audio_run(audio, 300);
	assert(start_calls == 2U);
	rdp_audio_close(audio);
	assert(start_calls == 2U && drain_calls == 2U);

	/* The service goes: the controls answer EPIPE, and the confirmations go on. */
	lost = 1;
	pending_events = KL_AUDIO_EVENT_LOST | KL_AUDIO_EVENT_DRAINED;
	rdp_audio_data(audio, pcm, 4410U * 2U, 7U, 7U, 400);
	(void)rdp_audio_run(audio, 400);
	assert(start_calls == 3U);
	current->consumed = current->written;
	wait = rdp_audio_run(audio, 410);
	assert(confirm_count == 7U && wait == -1);
	rdp_audio_data(audio, pcm, 4410U * 2U, 8U, 8U, 500);
	current->consumed = current->written;
	(void)rdp_audio_run(audio, 500);
	assert(confirm_count == 8U);
	rdp_audio_destroy(audio);
	assert(close_calls == 2U);

	/* A session without sound asks for nothing. */
	rdp_audio_format(NULL, 48000U, 2U);
	rdp_audio_data(NULL, pcm, 4U, 0U, 0U, 0);
	rdp_audio_close(NULL);
	wait = rdp_audio_run(NULL, 0);
	assert(wait == -1);
	rdp_audio_destroy(NULL);
	printf("streams: ok\n");
}
