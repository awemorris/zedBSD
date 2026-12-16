/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The concurrent test of the speaker amplifiers, built under the thread
 * sanitizer: a firmware download that holds the lock the two amplifiers
 * share while a monitor and the reboot route only try for it, and playback
 * and protection checks that take turns for the lock and the SPI bus.
 *
 * It uses the world, the images and the helpers of the amplifier test.  A
 * thread that waits on a lock waits in the host's mutex, so a thread that
 * blocked where the driver promises it does not would show as a test that
 * never ends.
 */

#define main amp_play_main
#include "t-amp-play.c"
#undef main

#include <sched.h>
#include <unistd.h>

#include <kern/thread.h>

#define CYCLES		12U

/* What the threads of a case share; every field is accessed with the atomic builtins. */
struct shared {
	unsigned download_done;
	unsigned download_inside;
	unsigned monitor_busy;
	unsigned monitor_ok;
	unsigned monitor_ok_after;
	unsigned monitor_bad;
	unsigned player_done;
	unsigned player_bad;
	unsigned shutdown_ok;
	unsigned shutdown_busy;
	unsigned shutdown_bad;
	unsigned holder_done;
	int start_result;
	int apply_result;
};

static struct shared shared;

#define LOAD(field)	__atomic_load_n(&shared.field, __ATOMIC_ACQUIRE)
#define STORE(field, value) __atomic_store_n(&shared.field, (value), __ATOMIC_RELEASE)
#define ADD(field)	((void)__atomic_fetch_add(&shared.field, 1U, __ATOMIC_ACQ_REL))

/*
 * The download holds the amplifiers' lock from the start of the first to the
 * end of the firmware apply.  It does not begin before the monitor was seen
 * failing to get the lock, so the overlap is certain.
 */
static void
download_thread(
	void *argument)
{
	struct cs35l56_fw_state fw_state;
	struct ace_fw_image wmfw;
	struct ace_fw_image bin;

	(void)argument;
	image_of(&wmfw, &patch_wmfw);
	image_of(&bin, &tuning);
	mutex_lock(&amp_mutex);
	STORE(download_inside, 1);
	while (LOAD(monitor_busy) == 0U)
		usleep(100);
	shared.start_result = cs35l56_start(&amp[0], &fw_state, NULL);
	if (shared.start_result == 0)
		shared.apply_result = cs35l56_fw_apply(&amp[0], &wmfw, &bin, NULL, NULL);
	STORE(download_done, 1);
	mutex_unlock(&amp_mutex);
}

/*
 * The monitor only tries for the lock: it never waits for the download, and
 * the check of the other amplifier it makes when it gets the lock works.
 */
static void
monitor_thread(
	void *argument)
{
	uint32_t events;
	unsigned after;
	int error;

	(void)argument;
	for (;;) {
		after = LOAD(download_done);
		if (after != 0U && LOAD(monitor_ok_after) != 0U)
			break;
		if (mutex_trylock(&amp_mutex) == 0) {
			if (LOAD(download_inside) != 0U)
				ADD(monitor_busy);
			usleep(200);
			continue;
		}
		events = 0xFF;
		error = cs35l56_check(&amp[1], &events);
		mutex_unlock(&amp_mutex);
		if (error != 0 || events != 0U)
			ADD(monitor_bad);
		ADD(monitor_ok);
		if (after != 0U)
			ADD(monitor_ok_after);
		usleep(300);
	}
}

/* (b) A download under the lock does not make the trylock routes wait. */
static void
test_download_and_monitor(void)
{
	struct ampspi_amp_config config_a;
	struct ampspi_amp_config config_b;
	struct thread *download;
	struct thread *monitor;

	config_a = config_patch(1);
	config_b = config_reinit(0x40);
	world(&config_a, &config_b);
	make_ready(1);
	memset(&shared, 0, sizeof(shared));
	CHECK_EQ_INT(kthread_create(monitor_thread, NULL, 0, &monitor), 0);
	CHECK_EQ_INT(kthread_create(download_thread, NULL, 0, &download), 0);
	thread_start(monitor);
	thread_start(download);
	CHECK_EQ_INT(thread_wait(download, NULL), 0);
	CHECK_EQ_INT(thread_wait(monitor, NULL), 0);

	CHECK_EQ_INT(shared.start_result, 0);
	CHECK_EQ_INT(shared.apply_result, 0);
	CHECK_EQ_INT(amp[0].state, CS35L56_READY);
	CHECK_EQ_INT(amp[1].state, CS35L56_READY);
	CHECK(shared.monitor_busy >= 1U);
	CHECK(shared.monitor_ok_after >= 1U);
	CHECK_EQ_U32(shared.monitor_bad, 0);
	CHECK_EQ_U32(spi.chip[0].reinits, 1);
	CHECK_EQ_INT(fake_log_count("cs35l56: amp 0 firmware patch in "), 1);
	world_free();
}

/* Plays and pauses the first amplifier in turn, each under the lock. */
static void
player_thread(
	void *argument)
{
	unsigned cycle;

	(void)argument;
	for (cycle = 0; cycle < CYCLES; cycle++) {
		if (do_play(0) != 0)
			ADD(player_bad);
		if (do_pause(0) != 0)
			ADD(player_bad);
	}
	STORE(player_done, 1);
}

/* Checks both amplifiers whenever the lock is free. */
static void
check_thread(
	void *argument)
{
	uint32_t events;
	unsigned index;

	(void)argument;
	while (LOAD(player_done) == 0U) {
		if (mutex_trylock(&amp_mutex) == 0) {
			usleep(200);
			continue;
		}
		for (index = 0; index < 2U; index++) {
			events = 0xFF;
			if (cs35l56_check(&amp[index], &events) != 0 || events != 0U)
				ADD(monitor_bad);
		}
		mutex_unlock(&amp_mutex);
		ADD(monitor_ok);
		usleep(300);
	}
}

/* The reboot route: tries for the lock, then stops the first amplifier if it plays. */
static void
reboot_thread(
	void *argument)
{
	int error;

	(void)argument;
	while (LOAD(player_done) == 0U) {
		if (mutex_trylock(&amp_mutex) == 0) {
			usleep(200);
			continue;
		}
		error = cs35l56_shutdown(&amp[0]);
		mutex_unlock(&amp_mutex);
		if (error == 0)
			ADD(shutdown_ok);
		else if (error == EBUSY)
			ADD(shutdown_busy);
		else
			ADD(shutdown_bad);
		usleep(300);
	}
}

/* Another user of the bus: takes it for a moment, with no amplifier lock. */
static void
holder_thread(
	void *argument)
{
	(void)argument;
	while (LOAD(player_done) == 0U) {
		cs42l43_spi_lock(&codec);
		usleep(50);
		cs42l43_spi_unlock(&codec);
		usleep(200);
	}
	STORE(holder_done, 1);
}

/* (e) Playback, the monitor, the reboot route and another bus user share the lock and the bus. */
static void
test_play_and_monitor(void)
{
	struct ampspi_amp_config config_a;
	struct ampspi_amp_config config_b;
	struct thread *player;
	struct thread *checker;
	struct thread *rebooter;
	struct thread *holder;

	config_a = config_reinit(1);
	config_b = config_reinit(0x40);
	world(&config_a, &config_b);
	make_ready(0);
	make_ready(1);
	memset(&shared, 0, sizeof(shared));
	CHECK_EQ_INT(kthread_create(player_thread, NULL, 0, &player), 0);
	CHECK_EQ_INT(kthread_create(check_thread, NULL, 0, &checker), 0);
	CHECK_EQ_INT(kthread_create(reboot_thread, NULL, 0, &rebooter), 0);
	CHECK_EQ_INT(kthread_create(holder_thread, NULL, 0, &holder), 0);
	thread_start(player);
	thread_start(checker);
	thread_start(rebooter);
	thread_start(holder);
	CHECK_EQ_INT(thread_wait(player, NULL), 0);
	CHECK_EQ_INT(thread_wait(checker, NULL), 0);
	CHECK_EQ_INT(thread_wait(rebooter, NULL), 0);
	CHECK_EQ_INT(thread_wait(holder, NULL), 0);

	/* Every play and pause worked, and nothing the monitor read was an event. */
	CHECK_EQ_U32(shared.player_bad, 0);
	CHECK_EQ_U32(shared.monitor_bad, 0);
	CHECK_EQ_U32(shared.shutdown_bad, 0);
	CHECK(amp[0].state == CS35L56_READY || amp[0].state == CS35L56_PLAYING);
	CHECK_EQ_INT(amp[1].state, CS35L56_READY);
	CHECK(spi.chip[0].plays >= CYCLES);
	CHECK_EQ_INT(fake_log_count("failed"), 0);
	world_free();
}

static const struct {
	const char *name;
	void (*run)(void);
} conc_cases[] = {
	{ "download-and-monitor", test_download_and_monitor },
	{ "play-and-monitor", test_play_and_monitor }
};

int
main(void)
{
	unsigned index;
	int failed;

	images_build();
	failed = 0;
	for (index = 0; index < sizeof(conc_cases) / sizeof(conc_cases[0]); index++) {
		fake_kern_reset();
		conc_cases[index].run();
		if (fake_kern_finish() != 0) {
			fprintf(stderr, "t-conc-amp: %s failed\n", conc_cases[index].name);
			failed = 1;
		}
	}
	if (failed == 0)
		printf("t-conc-amp: all passed\n");
	return failed;
}
