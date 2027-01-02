/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the pace of Video Player's pictures (videoplayer/media.c and
 * audio.c) in virtual time: a file of 60000/1001 pictures and 48000 frames
 * of sound a second is read, decoded and shown, without the desktop.
 *
 * The media thread's function runs on the test's only thread.  Whatever it
 * waits for (a condition, a sleep, a decoding) moves the time on, and the
 * sound service and the window run at their times meanwhile: the service
 * takes 1024 frames each 21.3 ms and reckons the position heard then, and
 * the window sleeps until the next picture's time as main.c does.
 *
 * The cases of the screen add what main.c's loop adds: a frame takes a
 * refresh of a FIFO swapchain of three images, and the bar of controls and
 * the pointer ask for frames without a new picture (vp_frame_due and
 * vp_frame_rides, cut out of main.c).
 *
 * Usage: videoplayer-pace-host-test [DECODE_US PRESENT_US CHUNK_US], one
 * run that prints its counts; without arguments the runs it judges.
 *
 * Seeks are made in the player paused: the picture shown is the one the time
 * sought is in, also when that is the file's last picture.
 */

#include "userland/desktop/videoplayer/videoplayer.h"

#include <keiland/keiland.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "vp-frame.inc"

/* The sound: its rate, the frames the service takes at once, and the ring's frames. */
#define PACE_RATE		48000U
#define PACE_FRAGMENT		1024U
#define PACE_RING		24000U

/* How far behind what was read the sound heard is (frames). */
#define PACE_DELAY		2048U

/* The step the time moves on by, and how long a run plays (us). */
#define PACE_STEP_US		50U
#define PACE_RUN_US		12000000U

/* The longest the window waits with no picture's time known (us). */
#define PACE_WINDOW_US		10000U

/* The screen: its refresh, the swapchain's images, and the most a frame's cost varies by (us). */
#define PACE_REFRESH_US		16667U
#define PACE_IMAGES		3U
#define PACE_JITTER_US		4000U

/* When the pointer moves over the window in a run, and how often (us from the run's start). */
#define PACE_POINTER_FROM_US	5000000U
#define PACE_POINTER_TO_US	8000000U
#define PACE_POINTER_US		8000U

/* The state of a run. */
struct pace {
	/* The time (us), what a decoding and a frame of the window take, and how long the file's chunks of each track are. */
	uint64_t now_us;
	uint64_t decode_us;
	uint64_t present_us;
	uint64_t chunk_us;

	/* The media under test, its sound, and the thread it asked for. */
	struct vp_media media;
	struct vp_audio audio;
	void (*run)(void *argument);
	void *argument;

	/* The sound service: its next turn, the counts, and the last reckoning. */
	uint64_t device_us;
	uint64_t written;
	uint64_t consumed;
	uint64_t position;
	uint64_t position_us;
	int running;

	/* The window: its next turn, the pictures shown, and whether it woke the reader. */
	uint64_t window_us;
	uint64_t shown;
	double shown_time;
	int woken;

	/* The file's next packet of each track, how many of each there are (0 is without an end), and the pictures alive. */
	uint64_t next_video;
	uint64_t next_sound;
	uint64_t pictures;
	uint64_t sounds;
	int alive;
	int most_alive;

	/* Whether the file played out, and when (us from the run's start). */
	int ended;
	uint64_t ended_us;

	/* The screen's case: whether it runs, whether frames ride on pictures, whether the pointer moves, and the cost's variation. */
	int screen;
	int rides;
	int pointer;
	unsigned random;

	/* The swapchain: the next refresh, the frames queued, whether the window waits for an image, and whether it waits for events. */
	uint64_t refresh_us;
	unsigned queued;
	int blocked;
	int waiting;

	/* The bar and the frame asked for (the same names as the player's), and the pointer's next move. */
	int dirty;
	int overlay_dirty;
	int bar_shown;
	uint64_t bar_until;
	uint64_t overlay_us;
	uint64_t ride_us;
	uint64_t pointer_us;

	/* The frames without a new picture, and the longest one was left for a picture (us). */
	unsigned repeats;
	uint64_t longest_ride_us;
};

/* A decoder of the test: the one of the pictures or of the sound, and what it holds. */
struct app_decoder {
	int video;
	int full;
	int64_t time_us;
};

/* A picture of the test. */
struct app_frame {
	int unused;
};

/* The run under way. */
static struct pace pace;

/* The two tracks, the decoders and the sound's silence. */
static struct media_track pace_tracks[2];
static struct app_decoder pace_decoders[2];
static const unsigned char pace_bytes[16];

static int pace_play(uint64_t decode_us, uint64_t present_us, uint64_t chunk_us, const char *name, int judged);
static int pace_end(uint64_t pictures, uint64_t sounds, const char *name);
static int pace_screen(int pointer, int rides, const char *name);
static int pace_seek(double target, uint64_t pictures, uint64_t wanted, const char *name);
static void pace_advance(uint64_t us, int until_woken);
static void pace_device(void);
static void pace_window(void);
static void pace_refresh(void);
static void pace_pointer(void);
static void pace_frame(void);
static void pace_submit(void);

/*
 * Runs the cases.
 */
int
main(
	int argc,
	char **argv)
{
	int failed;

	/* One run with the times given. */
	if (argc == 4) {
		(void)pace_play(strtoull(argv[1], NULL, 10), strtoull(argv[2], NULL, 10), strtoull(argv[3], NULL, 10), "given", 0);
		return 0;
	}

	/* A decoder and a window with time to spare, and ones that take most of a picture's time. */
	failed = 0;
	failed |= pace_play(3000U, 2000U, 1U, "light", 1);
	failed |= pace_play(9000U, 5000U, 1U, "heavy", 1);

	/* A file whose tracks take turns in long chunks: the sound waits for room for many pictures' time. */
	failed |= pace_play(3000U, 2000U, 250000U, "chunks", 1);

	/* Files of 5.005 s whose sound ends with the pictures, a little before, long before, and after. */
	failed |= pace_end(300U, 235U, "end-together");
	failed |= pace_end(300U, 233U, "end-sound-34ms-short");
	failed |= pace_end(300U, 187U, "end-sound-1s-short");
	failed |= pace_end(300U, 47U, "end-sound-4s-short");
	failed |= pace_end(300U, 262U, "end-sound-longer");

	/* The bar over pictures at the screen's rate; without the ride the same runs lose pictures, or the case shows nothing. */
	failed |= pace_screen(0, 1, "bar");
	failed |= pace_screen(1, 1, "bar-pointer");
	failed |= pace_screen(0, 0, "bar-no-ride");
	failed |= pace_screen(1, 0, "bar-pointer-no-ride");

	/* Seeks into a picture, to a picture's own time, into the last one and past the end. */
	failed |= pace_seek(2.0100, 0U, 120U, "seek-within");
	failed |= pace_seek(2.0020, 0U, 120U, "seek-exact");
	failed |= pace_seek(0.0, 0U, 0U, "seek-start");
	failed |= pace_seek(4.9950, 300U, 299U, "seek-last");
	failed |= pace_seek(5.5000, 300U, 299U, "seek-end");

	/* The verdict. */
	if (failed) {
		printf("videoplayer-pace-host-test: FAIL\n");
		return 1;
	}
	printf("videoplayer-pace-host-test: PASS\n");
	return 0;
}

/* Plays the file for PACE_RUN_US, then pauses and plays some times: returns 1 when a judged run is late or loses the time. */
static int
pace_play(
	uint64_t decode_us,
	uint64_t present_us,
	uint64_t chunk_us,
	const char *name,
	int judged)
{
	double before;
	double after;
	double drift;
	double due;
	int error;
	int index;

	/* A new run. */
	memset(&pace, 0, sizeof(pace));
	pace.now_us = 1000000U;
	pace.decode_us = decode_us;
	pace.present_us = present_us;
	pace.chunk_us = chunk_us;
	pace.device_us = pace.now_us;
	pace.window_us = pace.now_us;

	/* The player's sound and media, playing the file. */
	error = vp_audio_open(&pace.audio);
	if (error != 0)
		return 1;
	vp_media_init(&pace.media, &pace.audio);
	error = vp_media_open(&pace.media, "file");
	if (error != 0)
		return 1;
	vp_media_play(&pace.media);

	/* The media thread runs here until the window ends it. */
	pace.run(pace.argument);

	/* Pauses between two reckonings of the sound do not add up to a clock ahead of the sound. */
	before = vp_media_clock(&pace.media) - (double)pace.position / PACE_RATE;
	for (index = 0; index < 10; index++) {
		pace_advance(34000U, 0);
		vp_media_pause(&pace.media);
		pace_advance(5000U, 0);
		vp_media_play(&pace.media);
	}
	after = vp_media_clock(&pace.media) - (double)pace.position / PACE_RATE;
	drift = after - before;

	/* The counts, against the pictures the time played held. */
	due = (double)(PACE_RUN_US) * 60.0 / 1.001 / 1000000.0;
	printf("%s: decode_us=%llu present_us=%llu chunk_us=%llu shown=%llu late=%u due=%.0f held=%d drift_ms=%.1f\n",
	    name,
	    (unsigned long long)decode_us,
	    (unsigned long long)present_us,
	    (unsigned long long)chunk_us,
	    (unsigned long long)pace.shown,
	    pace.media.late,
	    due,
	    pace.most_alive,
	    drift * 1000.0);
	if (!judged)
		return 0;

	/* One picture in a hundred may be late, and the first fifth of a second goes to the start. */
	if ((double)pace.media.late > due / 100.0)
		return 1;
	if ((double)pace.shown < due * 0.97)
		return 1;

	/* The clock did not run away from the sound by a picture. */
	if (drift > 0.022 || drift < -0.022)
		return 1;

	/* Succeeded: in time. */
	return 0;
}

/*
 * Plays a file of so many pictures and packets of sound to its end.  Returns
 * 1 unless every picture is shown in time and the end comes soon after the
 * longer track's.
 */
static int
pace_end(
	uint64_t pictures,
	uint64_t sounds,
	const char *name)
{
	uint64_t length_us;
	uint64_t sound_us;
	int error;

	/* A new run. */
	memset(&pace, 0, sizeof(pace));
	pace.now_us = 1000000U;
	pace.decode_us = 3000U;
	pace.present_us = 2000U;
	pace.chunk_us = 1U;
	pace.device_us = pace.now_us;
	pace.window_us = pace.now_us;
	pace.pictures = pictures;
	pace.sounds = sounds;

	/* The player's sound and media, playing the file. */
	error = vp_audio_open(&pace.audio);
	if (error != 0)
		return 1;
	vp_media_init(&pace.media, &pace.audio);
	error = vp_media_open(&pace.media, "file");
	if (error != 0)
		return 1;
	vp_media_play(&pace.media);

	/* The media thread runs here until the window ends it. */
	pace.run(pace.argument);

	/* The counts. */
	printf("%s: shown=%llu of %llu late=%u ended=%d at_ms=%llu\n",
	    name,
	    (unsigned long long)pace.shown,
	    (unsigned long long)pictures,
	    pace.media.late,
	    pace.ended,
	    (unsigned long long)(pace.ended_us / 1000U));
	if (!pace.ended || pace.shown != pictures || pace.media.late != 0U)
		return 1;

	/* The end: after the last picture's time, and within a fifth of a second of the longer track's end. */
	length_us = pictures * 1001000U / 60U;
	sound_us = sounds * PACE_FRAGMENT * 1000000U / PACE_RATE;
	if (pace.ended_us + 1001000U / 60U < length_us)
		return 1;
	if (length_us < sound_us)
		length_us = sound_us;
	if (pace.ended_us > length_us + 200000U)
		return 1;

	/* Succeeded: played to its end. */
	return 0;
}

/*
 * Plays the file on a screen with the bar shown at the start (and the
 * pointer moving for a while).  Returns 1 when a picture is lost with the
 * ride, or when none is without it.
 */
static int
pace_screen(
	int pointer,
	int rides,
	const char *name)
{
	int error;

	/* A new run. */
	memset(&pace, 0, sizeof(pace));
	pace.now_us = 1000000U;
	pace.decode_us = 5000U;
	pace.present_us = 4500U;
	pace.chunk_us = 1U;
	pace.device_us = pace.now_us;
	pace.window_us = pace.now_us;

	/* The screen, with the bar up and a frame asked for. */
	pace.screen = 1;
	pace.rides = rides;
	pace.pointer = pointer;
	pace.random = 1U;
	pace.refresh_us = pace.now_us + 5000U;
	pace.dirty = 1;
	pace.overlay_dirty = 1;
	pace.bar_until = pace.now_us + VP_BAR_US;
	pace.pointer_us = pace.now_us + PACE_POINTER_FROM_US;

	/* The player's sound and media, playing the file. */
	error = vp_audio_open(&pace.audio);
	if (error != 0)
		return 1;
	vp_media_init(&pace.media, &pace.audio);
	error = vp_media_open(&pace.media, "file");
	if (error != 0)
		return 1;
	vp_media_play(&pace.media);

	/* The media thread runs here until the window ends it. */
	pace.run(pace.argument);

	/* The counts. */
	printf("%s: shown=%llu late=%u repeats=%u longest_ride_ms=%.1f\n",
	    name,
	    (unsigned long long)pace.shown,
	    pace.media.late,
	    pace.repeats,
	    (double)pace.longest_ride_us / 1000.0);

	/* Without the ride the frames of the bar take pictures' refreshes. */
	if (!rides) {
		if (pace.media.late == 0U)
			return 1;
		return 0;
	}

	/* With it no picture is lost, and the bar waited no longer than it may (with the loop's own turn). */
	if (pace.media.late != 0U)
		return 1;
	if (pace.longest_ride_us > VP_RIDE_US + PACE_WINDOW_US)
		return 1;

	/* Succeeded: every picture was shown. */
	return 0;
}

/* Seeks in the player paused; returns 1 unless the picture wanted (its number from the start) is the one that stays. */
static int
pace_seek(
	double target,
	uint64_t pictures,
	uint64_t wanted,
	const char *name)
{
	double time;
	int error;

	/* A new run of a file of so many pictures (0 is without an end). */
	memset(&pace, 0, sizeof(pace));
	pace.now_us = 1000000U;
	pace.decode_us = 3000U;
	pace.present_us = 2000U;
	pace.chunk_us = 1U;
	pace.device_us = pace.now_us;
	pace.window_us = pace.now_us;
	pace.pictures = pictures;
	pace.shown_time = -1.0;

	/* The player paused, with the seek asked for. */
	error = vp_audio_open(&pace.audio);
	if (error != 0)
		return 1;
	vp_media_init(&pace.media, &pace.audio);
	error = vp_media_open(&pace.media, "file");
	if (error != 0)
		return 1;
	vp_media_seek(&pace.media, target);

	/* The media thread runs here until the window ends it. */
	pace.run(pace.argument);

	/* The last picture shown. */
	time = (double)(wanted * 1001000U / 60U) / 1000000.0;
	printf("%s: target=%.4f shown=%.4f wanted=%.4f\n", name, target, pace.shown_time, time);
	if (pace.shown_time < time - 0.0001 || pace.shown_time > time + 0.0001)
		return 1;

	/* Succeeded: the picture the time is in. */
	return 0;
}

/* Moves the time on, giving the sound service and the window their turns; stops early when the window woke the reader. */
static void
pace_advance(
	uint64_t us,
	int until_woken)
{
	uint64_t end;

	/* Step by step. */
	end = pace.now_us + us;
	pace.woken = 0;
	while (pace.now_us < end) {
		pace.now_us += PACE_STEP_US;
		pace_device();
		pace_window();
		if (until_woken && pace.woken)
			return;
	}
}

/* The sound service's turn: takes a fragment and reckons the position heard. */
static void
pace_device(void)
{
	/* Not its time. */
	if (pace.now_us < pace.device_us)
		return;
	pace.device_us += (uint64_t)PACE_FRAGMENT * 1000000U / PACE_RATE;
	if (!pace.running)
		return;

	/* A fragment, when there is one. */
	if (pace.written - pace.consumed >= PACE_FRAGMENT)
		pace.consumed += PACE_FRAGMENT;

	/* What is heard now. */
	if (pace.consumed > PACE_DELAY)
		pace.position = pace.consumed - PACE_DELAY;
	pace.position_us = pace.now_us;
}

/* The window's turn: takes the picture due, shows it, and sleeps until the next one's time (vp_draw and vp_wait of main.c). */
static void
pace_window(void)
{
	struct app_frame *picture;
	double clock;
	double time;
	double next;
	double until;

	/* A case of the screen has a window of its own. */
	if (pace.screen) {
		pace_refresh();
		pace_pointer();
		pace_frame();
		return;
	}

	/* Not its time. */
	if (pace.now_us < pace.window_us)
		return;

	/* The end of the run. */
	if (pace.now_us >= 1000000U + PACE_RUN_US)
		pace.media.quit = 1;

	/* The end, once every picture is taken and the sound has run out (vp_played_out of main.c). */
	vp_media_follow(&pace.media);
	if (!pace.ended && pace.media.eof && pace.media.clock_free && pace.media.picture_count == 0U) {
		pace.ended = 1;
		pace.ended_us = pace.now_us - 1000000U;
	}

	/* The picture due. */
	clock = vp_media_clock(&pace.media);
	picture = vp_media_take(&pace.media, clock, &time, &next);
	pace.window_us = pace.now_us;
	if (picture != NULL) {
		pace.shown++;
		pace.shown_time = time;
		app_frame_free(&picture);
		pace.window_us += pace.present_us;
	}

	/* The wait, in whole milliseconds. */
	until = (double)PACE_WINDOW_US / 1000.0;
	if (next >= 0.0 && (next - clock) * 1000.0 < until)
		until = (next - clock) * 1000.0;
	if (until < 0.0)
		until = 0.0;
	pace.window_us += (uint64_t)until * 1000U;
}

/* The screen's refresh: shows the oldest frame queued, which gives the image shown before it back. */
static void
pace_refresh(void)
{
	/* Not its time. */
	if (pace.now_us < pace.refresh_us)
		return;
	pace.refresh_us += PACE_REFRESH_US;

	/* The oldest frame queued is shown. */
	if (pace.queued > 0U)
		pace.queued--;

	/* The window goes on with the image it waited for. */
	if (pace.blocked) {
		pace.blocked = 0;
		pace_submit();
	}
}

/* The pointer's move: brings the bar back, asks for a frame, and wakes the window. */
static void
pace_pointer(void)
{
	/* Not in this run, or not its time. */
	if (!pace.pointer || pace.now_us < pace.pointer_us)
		return;
	if (pace.now_us >= 1000000U + PACE_POINTER_TO_US)
		return;
	pace.pointer_us = pace.now_us + PACE_POINTER_US;

	/* What the window's input does. */
	pace.bar_until = pace.now_us + VP_BAR_US;
	pace.dirty = 1;
	pace.overlay_dirty = 1;

	/* The wait for events ends; a frame under way does not. */
	if (pace.waiting)
		pace.window_us = pace.now_us;
}

/* The window's turn on the screen: one round of main.c's loop (vp_draw, then vp_wait). */
static void
pace_frame(void)
{
	struct app_frame *picture;
	uint64_t now_us;
	double clock;
	double time;
	double next;
	double ahead;
	double until;
	int taken;
	int bar;
	int due;
	int rides;

	/* Not its time, or waiting for an image. */
	now_us = pace.now_us;
	if (pace.blocked || now_us < pace.window_us)
		return;

	/* The end of the run. */
	if (now_us >= 1000000U + PACE_RUN_US)
		pace.media.quit = 1;

	/* The picture due. */
	clock = vp_media_clock(&pace.media);
	picture = vp_media_take(&pace.media, clock, &time, &next);
	taken = 0;
	if (picture != NULL) {
		taken = 1;
		pace.shown++;
		pace.dirty = 1;
		app_frame_free(&picture);
	}

	/* Whether a frame is due, and whether it is left for the next picture's. */
	bar = 0;
	if (now_us <= pace.bar_until)
		bar = 1;
	due = vp_frame_due(pace.dirty, 1, bar, pace.bar_shown, pace.overlay_us, now_us, VP_BAR_STEP_US);
	rides = 0;
	if (due && !taken && pace.rides) {
		ahead = 0.0;
		if (next >= 0.0)
			ahead = next - clock;
		rides = vp_frame_rides(1, ahead, pace.ride_us, now_us);
	}

	/* Left: since when. */
	if (rides && pace.ride_us == 0U)
		pace.ride_us = now_us;

	/* Drawn: what the frame showed, then its image. */
	if (due && !rides) {
		if (pace.ride_us != 0U && now_us - pace.ride_us > pace.longest_ride_us)
			pace.longest_ride_us = now_us - pace.ride_us;
		pace.ride_us = 0U;
		if (!taken)
			pace.repeats++;
		if (bar && (pace.overlay_dirty || !pace.bar_shown || now_us - pace.overlay_us >= VP_BAR_STEP_US))
			pace.overlay_us = now_us;
		pace.bar_shown = bar;
		pace.dirty = 0;
		pace.overlay_dirty = 0;
		if (pace.queued + 1U >= PACE_IMAGES) {
			pace.blocked = 1;
			return;
		}

		/* An image is free. */
		pace_submit();
		return;
	}

	/* The wait, in whole milliseconds. */
	until = (double)PACE_WINDOW_US / 1000.0;
	if (next >= 0.0 && (next - clock) * 1000.0 < until)
		until = (next - clock) * 1000.0;
	if (until < 0.0)
		until = 0.0;
	pace.window_us = now_us + (uint64_t)until * 1000U;
	pace.waiting = 1;
}

/* Queues the frame drawn for the screen; the window goes on after its cost, which varies. */
static void
pace_submit(void)
{
	/* The frame waits for its refresh. */
	pace.queued++;
	pace.waiting = 0;

	/* The next variation, of a fixed sequence. */
	pace.random = pace.random * 1103515245U + 12345U;
	pace.window_us = pace.now_us + pace.present_us + (pace.random >> 16) % PACE_JITTER_US;
}

/* What the player calls. */

/*
 * The monotonic clock is the run's (media.c is built with clock_gettime renamed to this).
 */
int
pace_clock_gettime(
	clockid_t id,
	struct timespec *now)
{
	(void)id;

	/* The time. */
	now->tv_sec = (time_t)(pace.now_us / 1000000U);
	now->tv_nsec = (long)(pace.now_us % 1000000U) * 1000L;
	return 0;
}

/*
 * The log is not looked at.
 */
void
vp_log(
	const char *format,
	...)
{
	(void)format;
}

/*
 * The thread is run by the test.
 */
int
kl_thread_start(
	const struct kl_thread_options *options,
	struct kl_thread **thread)
{
	pace.run = options->run;
	pace.argument = options->argument;
	*thread = NULL;
	return 0;
}

/*
 * The thread has ended by then.
 */
int
kl_thread_join(
	struct kl_thread *thread)
{
	(void)thread;
	return 0;
}

/*
 * A sleep moves the time on.
 */
void
kl_thread_sleep(
	uint32_t milliseconds)
{
	pace_advance((uint64_t)milliseconds * 1000U, 0);
}

/*
 * One thread needs no lock.
 */
int
kl_mutex_init(
	struct kl_mutex *mutex)
{
	(void)mutex;
	return 0;
}

/*
 * One thread needs no lock.
 */
void
kl_mutex_lock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/*
 * One thread needs no lock.
 */
void
kl_mutex_unlock(
	struct kl_mutex *mutex)
{
	(void)mutex;
}

/*
 * The condition is the run's flag.
 */
int
kl_cond_init(
	struct kl_cond *cond)
{
	(void)cond;
	return 0;
}

/*
 * A wait moves the time on until the window wakes it.
 */
int
kl_cond_wait_for(
	struct kl_cond *cond,
	struct kl_mutex *mutex,
	uint32_t milliseconds)
{
	(void)cond;
	(void)mutex;
	pace_advance((uint64_t)milliseconds * 1000U, 1);
	return 0;
}

/*
 * The reader is woken.
 */
void
kl_cond_broadcast(
	struct kl_cond *cond)
{
	(void)cond;
	pace.woken = 1;
}

/*
 * The stream is the run's.
 */
int
kl_audio_stream_open(
	const struct kl_audio_format *format,
	struct kl_audio_stream **stream)
{
	(void)format;
	*stream = NULL;
	return 0;
}

/*
 * Nothing is kept.
 */
void
kl_audio_stream_close(
	struct kl_audio_stream *stream)
{
	(void)stream;
}

/*
 * The service plays from its next turn on.
 */
int
kl_audio_stream_start(
	struct kl_audio_stream *stream)
{
	(void)stream;
	pace.running = 1;
	return 0;
}

/*
 * The service stands still.
 */
int
kl_audio_stream_stop(
	struct kl_audio_stream *stream)
{
	(void)stream;
	pace.running = 0;
	return 0;
}

/*
 * What a seek throws away is not counted.
 */
int
kl_audio_stream_flush(
	struct kl_audio_stream *stream)
{
	(void)stream;
	return 0;
}

/*
 * As many frames as the ring has room for.
 */
size_t
kl_audio_stream_write(
	struct kl_audio_stream *stream,
	const void *frames,
	size_t count)
{
	uint64_t room;

	(void)stream;
	(void)frames;

	/* The room. */
	room = PACE_RING - (pace.written - pace.consumed);
	if (count > room)
		count = (size_t)room;
	pace.written += count;
	return count;
}

/*
 * The frames written.
 */
uint64_t
kl_audio_stream_written(
	const struct kl_audio_stream *stream)
{
	(void)stream;
	return pace.written;
}

/*
 * The frames taken.
 */
uint64_t
kl_audio_stream_consumed(
	const struct kl_audio_stream *stream)
{
	(void)stream;
	return pace.consumed;
}

/*
 * The last reckoning.
 */
uint64_t
kl_audio_stream_position(
	const struct kl_audio_stream *stream,
	int64_t *time_ns)
{
	(void)stream;
	if (time_ns != NULL)
		*time_ns = (int64_t)pace.position_us * 1000;
	return pace.position;
}

/*
 * The ring's frames.
 */
unsigned
kl_audio_stream_capacity(
	const struct kl_audio_stream *stream)
{
	(void)stream;
	return PACE_RING;
}

/*
 * The stream is never lost.
 */
int
kl_audio_stream_dispatch(
	struct kl_audio_stream *stream,
	unsigned *events)
{
	(void)stream;
	*events = 0U;
	return 0;
}

/*
 * The file with its two tracks.
 */
int
media_file_open(
	const char *path,
	struct media_file **file)
{
	(void)path;
	*file = NULL;
	pace_tracks[0].kind = MEDIA_TRACK_VIDEO;
	pace_tracks[1].kind = MEDIA_TRACK_AUDIO;
	return 0;
}

/*
 * Two tracks.
 */
unsigned
media_file_track_count(
	const struct media_file *file)
{
	(void)file;
	return 2U;
}

/*
 * A track.
 */
const struct media_track *
media_file_track(
	const struct media_file *file,
	unsigned index)
{
	(void)file;
	return &pace_tracks[index];
}

/*
 * Longer than any run.
 */
int64_t
media_file_duration_us(
	const struct media_file *file)
{
	(void)file;
	return 100000000;
}

/*
 * A name for the log.
 */
const char *
media_file_format_name(
	const struct media_file *file)
{
	(void)file;
	return "test";
}

/*
 * Nothing is dropped.
 */
uint64_t
media_file_dropped(
	const struct media_file *file)
{
	(void)file;
	return 0U;
}

/*
 * The next packet of the two tracks by time.
 */
int
media_file_read(
	struct media_file *file,
	struct media_packet *packet)
{
	int64_t video_us;
	int64_t sound_us;

	(void)file;

	/* The next of each (a picture's time in a chunk of one microsecond is its own). */
	video_us = (int64_t)(pace.next_video * 1001000U / 60U);
	sound_us = (int64_t)(pace.next_sound * PACE_FRAGMENT * 1000000U / PACE_RATE);
	memset(packet, 0, sizeof(*packet));
	packet->data = pace_bytes;
	packet->size = sizeof(pace_bytes);

	/* A track past its end gives way to the other. */
	if (pace.sounds != 0U) {
		if (pace.next_video >= pace.pictures)
			video_us = INT64_MAX;
		if (pace.next_sound >= pace.sounds)
			sound_us = INT64_MAX;
		if (video_us == INT64_MAX && sound_us == INT64_MAX)
			return ENODATA;
	} else if (pace.pictures != 0U && pace.next_video >= pace.pictures) {
		/* The end of a file whose tracks end together. */
		return ENODATA;
	}

	/* The one of the earlier chunk, the pictures first in a chunk. */
	if (video_us / (int64_t)pace.chunk_us <= sound_us / (int64_t)pace.chunk_us) {
		packet->track = 0U;
		packet->pts_us = video_us;
		pace.next_video++;
	} else {
		packet->track = 1U;
		packet->pts_us = sound_us;
		pace.next_sound++;
	}

	/* Succeeded: a packet. */
	return 0;
}

/*
 * The key frame at or before a time: each sixtieth picture.
 */
int
media_file_seek(
	struct media_file *file,
	int64_t time_us)
{
	uint64_t picture;

	(void)file;

	/* The picture the time is in, no later than the last. */
	picture = (uint64_t)time_us * 60U / 1001000U;
	if (pace.pictures != 0U && picture >= pace.pictures)
		picture = pace.pictures - 1U;

	/* Both tracks from the key frame before it. */
	pace.next_video = picture - picture % 60U;
	pace.next_sound = pace.next_video * 1001000U / 60U * PACE_RATE / 1000000U / PACE_FRAGMENT;
	return 0;
}

/*
 * Nothing is kept.
 */
void
media_file_close(
	struct media_file *file)
{
	(void)file;
}

/*
 * The decoder of a track.
 */
int
app_decoder_open(
	const struct media_track *track,
	struct app_decoder **decoder)
{
	*decoder = &pace_decoders[track == &pace_tracks[0]];
	memset(*decoder, 0, sizeof(**decoder));
	(*decoder)->video = track == &pace_tracks[0];
	return 0;
}

/*
 * A name for the log.
 */
const char *
app_decoder_name(
	const struct app_decoder *decoder)
{
	(void)decoder;
	return "test";
}

/*
 * A name for the log.
 */
const char *
app_decoder_backend(
	const struct app_decoder *decoder)
{
	(void)decoder;
	return "test";
}

/*
 * A packet: a picture takes its time to decode.
 */
int
app_decoder_send(
	struct app_decoder *decoder,
	const struct media_packet *packet)
{
	/* The output before it is taken first. */
	if (decoder->full)
		return EAGAIN;

	/* The end holds nothing back. */
	if (packet == NULL)
		return 0;

	/* Decoded. */
	if (decoder->video)
		pace_advance(pace.decode_us, 0);
	decoder->full = 1;
	decoder->time_us = packet->pts_us;
	return 0;
}

/*
 * What the last packet gave.
 */
int
app_decoder_receive(
	struct app_decoder *decoder,
	int64_t *time_us)
{
	/* Nothing. */
	if (!decoder->full)
		return 0;

	/* One output of each packet. */
	decoder->full = 0;
	*time_us = decoder->time_us;
	return 1;
}

/*
 * A picture, counted while it lives.
 */
struct app_frame *
app_decoder_picture(
	struct app_decoder *decoder)
{
	struct app_frame *frame;

	(void)decoder;

	/* Made. */
	frame = calloc(1U, sizeof(*frame));
	if (frame == NULL)
		return NULL;
	pace.alive++;
	if (pace.alive > pace.most_alive)
		pace.most_alive = pace.alive;
	return frame;
}

/*
 * A packet's silence.
 */
size_t
app_decoder_sound(
	struct app_decoder *decoder,
	int16_t *samples,
	size_t capacity,
	uint32_t rate)
{
	(void)decoder;
	(void)capacity;
	(void)rate;
	memset(samples, 0, PACE_FRAGMENT * 2U * sizeof(samples[0]));
	return PACE_FRAGMENT;
}

/*
 * The decoder does not trim, so the player passes over the sound itself.
 */
int
app_decoder_trim(
	struct app_decoder *decoder,
	int64_t before_us)
{
	(void)decoder;
	(void)before_us;
	return ENOTSUP;
}

/*
 * What the last packet gave goes.
 */
void
app_decoder_flush(
	struct app_decoder *decoder)
{
	decoder->full = 0;
}

/*
 * The decoder has no choice of filters.
 */
int
app_decoder_deblock(
	struct app_decoder *decoder,
	unsigned mode)
{
	(void)decoder;
	(void)mode;
	return ENOTSUP;
}

/*
 * Nothing is kept.
 */
void
app_decoder_close(
	struct app_decoder *decoder)
{
	(void)decoder;
}

/*
 * A picture goes.
 */
void
app_frame_free(
	struct app_frame **frame)
{
	/* None. */
	if (*frame == NULL)
		return;

	/* Freed. */
	free(*frame);
	*frame = NULL;
	pace.alive--;
}
