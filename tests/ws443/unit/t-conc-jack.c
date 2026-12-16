/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The recording and the jack under the thread sanitizer, and the playback
 * and the recording started and stopped at the same time by two threads
 * while the jack changes under them.
 *
 * Whatever the order of the threads, every stream ends idle with no clock
 * reference and no port prepared, the microphone is off, the jack is read
 * and the route follows it, and the locks are taken in their order.
 */

#define JACK_MAIN jack_test_main
#include "t-jack.c"

#define ROUNDS		60U
#define JACK_EVENTS	6U

static unsigned play_errors;
static unsigned cap_errors;

static void *
play_main(
	void *argument)
{
	unsigned round;
	int error;

	(void)argument;
	for (round = 0; round < ROUNDS; round++) {
		error = fake_audio_open(0);
		if (error != 0)
			A_ADD(play_errors, 1);
		fake_audio_close(0);
		usleep(2000);
	}
	return NULL;
}

static void *
cap_main(
	void *argument)
{
	unsigned round;
	int error;

	(void)argument;
	for (round = 0; round < ROUNDS; round++) {
		error = fake_audio_open(1);
		if (error != 0)
			A_ADD(cap_errors, 1);
		fake_audio_close(1);
		usleep(2000);
	}
	return NULL;
}

/* A playback and a recording start and stop over and over while the jack changes. */
static void
test_conc_streams(void)
{
	pthread_t play;
	pthread_t cap;
	unsigned event;

	up();
	A_SET(play_errors, 0);
	A_SET(cap_errors, 0);
	CHECK_EQ_INT(pthread_create(&play, NULL, play_main, NULL), 0);
	CHECK_EQ_INT(pthread_create(&cap, NULL, cap_main, NULL), 0);

	/* The jack changes between a headset, a headphone and nothing. */
	for (event = 0; event < JACK_EVENTS; event++) {
		if (event % 3U == 0U)
			jack_event(1, TYPE_HEADSET, MSM_PLUG);
		else if (event % 3U == 1U)
			jack_event(1, TYPE_HEADPHONE, MSM_PLUG);
		else
			jack_event(0, 0, MSM_UNPLUG);
	}

	CHECK_EQ_INT(pthread_join(play, NULL), 0);
	CHECK_EQ_INT(pthread_join(cap, NULL), 0);
	CHECK_EQ_U32(A_GET(play_errors), 0);
	CHECK_EQ_U32(A_GET(cap_errors), 0);

	/* The last event is read, the microphone is off and every stream is idle. */
	CHECK(wait_jack(20000));
	CHECK(wait_route_in(CS42L43_IN_NONE, 20000));
	check_cap_idle();
	check_idle_hw();
	CHECK_EQ_INT(fake_log_count("ace: assert"), 0);
	down();
}

int
main(void)
{
	main_thread = pthread_self();
	fake_kern_reset();
	test_capture_lifecycle();
	test_capture_with_playback();
	test_capture_park();
	test_jack_route();
	test_jack_after_resume();
	test_conc_streams();
	return fake_kern_finish() != 0;
}
