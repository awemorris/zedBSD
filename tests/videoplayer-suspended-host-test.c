/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks how long Video Player's loop may wait (vp_wait cut out of main.c).
 * While the window is not seen, a frame that is owed must not keep the loop
 * from sleeping; the pictures' pace and the bar's steps still bound the wait.
 * While the window is seen the waits are what they were.
 */

#include <stdint.h>
#include <stdio.h>

/* The states of the media that vp_wait() tells apart. */
#define VP_PLAYING		1U
#define VP_PAUSED		2U

/* A time well past the bar's own time, so no bar shows. */
#define NOW_US			100000000ULL

/* The stand-in for the window: only whether it is seen. */
struct kl_window {
	int suspended;
};

/* The stand-in for the media: its state and its clock. */
struct vp_media {
	int lock;
	unsigned state;
	double clock;
};

/* The fields of the player that vp_wait() reads. */
struct vp_player {
	struct kl_window *window;
	struct vp_media media;
	uint64_t bar_until;
	uint64_t ride_us;
	double next_due;
	int present_open;
	int present_busy;
	int need_picture;
	int dirty;
};

/* The stand-ins the extracted function calls. */
static void kl_mutex_lock(int *lock);
static void kl_mutex_unlock(int *lock);
static double vp_media_clock(const struct vp_media *media);
int kl_window_suspended(const struct kl_window *window);

#include "vp-wait.inc"

static void make_player(struct vp_player *player, struct kl_window *window, unsigned state);
static int check(const char *name, int got, int expected);

/*
 * Runs the cases of the wait, seen and not seen.
 */
int
main(void)
{
	struct kl_window window;
	struct vp_player player;
	int failed;
	int wait;

	failed = 0;

	/* Seen: a frame owed is drawn at once, as before. */
	make_player(&player, &window, VP_PAUSED);
	player.dirty = 1;
	wait = vp_wait(&player, NOW_US);
	failed += check("seen owed", wait, 0);

	/* Seen: a frame waiting for a buffer looks again soon. */
	make_player(&player, &window, VP_PAUSED);
	player.dirty = 1;
	player.present_busy = 1;
	wait = vp_wait(&player, NOW_US);
	failed += check("seen busy", wait, 10);

	/* Seen: idle and paused sleeps long. */
	make_player(&player, &window, VP_PAUSED);
	wait = vp_wait(&player, NOW_US);
	failed += check("seen idle", wait, VP_IDLE_MS);

	/* Seen: playing without the presenter keeps the short wait. */
	make_player(&player, &window, VP_PLAYING);
	wait = vp_wait(&player, NOW_US);
	failed += check("seen playing", wait, 10);

	/* Not seen: a frame owed does not keep the loop awake. */
	make_player(&player, &window, VP_PAUSED);
	window.suspended = 1;
	player.dirty = 1;
	wait = vp_wait(&player, NOW_US);
	failed += check("unseen owed", wait, VP_IDLE_MS);

	/* Not seen: nor does one that waited for a buffer. */
	make_player(&player, &window, VP_PAUSED);
	window.suspended = 1;
	player.dirty = 1;
	player.present_busy = 1;
	wait = vp_wait(&player, NOW_US);
	failed += check("unseen busy", wait, VP_IDLE_MS);

	/* Not seen with the bar up: its steps still bound the wait. */
	make_player(&player, &window, VP_PAUSED);
	window.suspended = 1;
	player.dirty = 1;
	player.bar_until = NOW_US;
	wait = vp_wait(&player, NOW_US);
	failed += check("unseen bar", wait, 100);

	/* Not seen while playing with the presenter: until the next picture. */
	make_player(&player, &window, VP_PLAYING);
	window.suspended = 1;
	player.dirty = 1;
	player.present_open = 1;
	player.next_due = 1.0078125;
	player.media.clock = 1.0;
	wait = vp_wait(&player, NOW_US);
	failed += check("unseen next picture", wait, 7);

	/* Not seen while playing without the presenter: the short wait. */
	make_player(&player, &window, VP_PLAYING);
	window.suspended = 1;
	player.dirty = 1;
	wait = vp_wait(&player, NOW_US);
	failed += check("unseen playing", wait, 10);

	/* Report failure when any case did not give its wait. */
	if (failed != 0) {
		printf("videoplayer-suspended-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: every wait is the expected one. */
	printf("videoplayer-suspended-host-test: PASS\n");
	return 0;
}

/* Takes the media's lock (the test has one thread). */
static void
kl_mutex_lock(
	int *lock)
{
	*lock = 1;
}

/* Gives the media's lock back. */
static void
kl_mutex_unlock(
	int *lock)
{
	*lock = 0;
}

/* Reports the media's clock. */
static double
vp_media_clock(
	const struct vp_media *media)
{
	return media->clock;
}

/* Reports whether the window is not seen. */
int
kl_window_suspended(
	const struct kl_window *window)
{
	return window->suspended;
}

/* Makes a player with a seen window, nothing owed and no picture waiting. */
static void
make_player(
	struct vp_player *player,
	struct kl_window *window,
	unsigned state)
{
	struct vp_player empty = { 0 };

	window->suspended = 0;
	*player = empty;
	player->window = window;
	player->media.state = state;
	player->next_due = -1.0;
}

/* Prints one case and reports 1 when its wait is not the expected one. */
static int
check(
	const char *name,
	int got,
	int expected)
{
	int failed;

	failed = 0;
	if (got != expected)
		failed = 1;
	printf("%s: wait=%d expected=%d %s\n", name, got, expected, failed ? "FAIL" : "PASS");
	return failed;
}
