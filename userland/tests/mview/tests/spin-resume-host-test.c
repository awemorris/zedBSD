/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks mview's spin clock across a time the window was not seen, on a
 * virtual clock.  After a rest of some ten seconds the angle, the time since
 * the spin began and the time since the last frame are what they are in a run
 * that never rested.  A spin that has not begun is left alone.
 */

#include <stdio.h>
#include <stdint.h>
#include <time.h>

/* The nanoseconds of one second, and the times of the run. */
#define SECOND			1000000000LL
#define START_NS		(100LL * SECOND + 900000000LL)
#define FRAME_NS		(START_NS + SECOND)
#define AFTER_NS		500000000LL
#define REST_NS			(10LL * SECOND + 300000000LL)

/* The stand-in for the camera: only its yaw. */
struct mview_camera {
	float yaw;
};

/* The virtual monotonic clock, in nanoseconds. */
static long long test_now;

/* The extracted code reads the virtual clock. */
static int test_clock_gettime(clockid_t clock, struct timespec *time);
#define clock_gettime test_clock_gettime

/* The stand-in for the camera's orbit. */
static void mview_camera_orbit(struct mview_camera *camera, float yaw, float pitch);

/* The extracted functions call one another in either order. */
struct main_spin;
static double main_seconds(const struct timespec *from, const struct timespec *to);
static void main_spin_turn(struct main_spin *spin, struct mview_camera *camera);
static void main_spin_resume(struct main_spin *spin, const struct timespec *suspended_at);
static void main_time_add(struct timespec *time, const struct timespec *span);

#include "mview-spin.inc"

/*
 * What a run shows at its end.
 */
struct run_result {
	double yaw;
	double since_start;
	double since_last;
	long start_nanoseconds;
	long last_nanoseconds;
};

static void run_spin(long long gap_ns, long long rest_ns, struct run_result *result);
static int check_rest(const char *name, long long gap_ns);
static int check_not_started(void);
static int near(double got, double expected);

/*
 * Runs the spin with and without a rest.
 */
int
main(void)
{
	int failed;

	failed = 0;

	/* The rest begins late in a second, so its nanoseconds are borrowed. */
	failed += check_rest("borrow", 50000000LL);

	/* The rest begins early in a second, so the clocks' nanoseconds carry. */
	failed += check_rest("carry", 150000000LL);

	/* A spin that has not begun is not touched. */
	failed += check_not_started();

	/* Report failure when any case differed. */
	if (failed != 0) {
		printf("mview-spin-resume-host-test: FAIL\n");
		return 1;
	}

	/* Succeeded: a rest leaves no mark on the spin. */
	printf("mview-spin-resume-host-test: PASS\n");
	return 0;
}

/* Reports the virtual clock. */
static int
test_clock_gettime(
	clockid_t clock,
	struct timespec *time)
{
	(void)clock;
	time->tv_sec = (time_t)(test_now / SECOND);
	time->tv_nsec = (long)(test_now % SECOND);
	return 0;
}

/* Turns the stand-in camera. */
static void
mview_camera_orbit(
	struct mview_camera *camera,
	float yaw,
	float pitch)
{
	(void)pitch;
	camera->yaw += yaw;
}

/*
 * Spins for a second and one frame, then draws half a second later; with a
 * rest, the window goes out of sight gap_ns after the frame for rest_ns.
 */
static void
run_spin(
	long long gap_ns,
	long long rest_ns,
	struct run_result *result)
{
	struct main_spin spin = { 0 };
	struct mview_camera camera;
	struct timespec suspended_at;
	struct timespec now;

	camera.yaw = 10.0f;

	/* The first frame starts the spin; the second is the one presented before the rest. */
	test_now = START_NS;
	main_spin_turn(&spin, &camera);
	test_now = FRAME_NS;
	main_spin_turn(&spin, &camera);
	test_clock_gettime(CLOCK_MONOTONIC, &spin.last);

	/* The window goes out of sight and comes back. */
	test_now = FRAME_NS + gap_ns;
	if (rest_ns != 0) {
		test_clock_gettime(CLOCK_MONOTONIC, &suspended_at);
		test_now += rest_ns;
		main_spin_resume(&spin, &suspended_at);
	}

	/* The next frame, the same seen time after the last one in every run. */
	test_now += AFTER_NS - gap_ns;
	main_spin_turn(&spin, &camera);

	/* What the run shows. */
	test_clock_gettime(CLOCK_MONOTONIC, &now);
	result->yaw = (double)camera.yaw;
	result->since_start = main_seconds(&spin.start, &now);
	result->since_last = main_seconds(&spin.last, &now);
	result->start_nanoseconds = spin.start.tv_nsec;
	result->last_nanoseconds = spin.last.tv_nsec;
}

/* Compares a rested run with one that never rested; reports 1 when they differ. */
static int
check_rest(
	const char *name,
	long long gap_ns)
{
	struct run_result seen;
	struct run_result rested;
	int failed;

	run_spin(gap_ns, 0LL, &seen);
	run_spin(gap_ns, REST_NS, &rested);

	failed = 0;
	if (!near(rested.yaw, seen.yaw))
		failed = 1;
	if (!near(rested.since_start, seen.since_start))
		failed = 1;
	if (!near(rested.since_last, seen.since_last))
		failed = 1;
	if (rested.start_nanoseconds < 0L || rested.start_nanoseconds >= (long)SECOND)
		failed = 1;
	if (rested.last_nanoseconds < 0L || rested.last_nanoseconds >= (long)SECOND)
		failed = 1;

	printf("%s: yaw=%.3f/%.3f since_start=%.3f/%.3f since_last=%.3f/%.3f %s\n",
	    name,
	    rested.yaw,
	    seen.yaw,
	    rested.since_start,
	    seen.since_start,
	    rested.since_last,
	    seen.since_last,
	    failed ? "FAIL" : "PASS");
	return failed;
}

/* Rests before the spin has begun; reports 1 when anything of it moved. */
static int
check_not_started(void)
{
	struct main_spin spin = { 0 };
	struct timespec suspended_at;
	int failed;

	test_now = START_NS;
	test_clock_gettime(CLOCK_MONOTONIC, &suspended_at);
	test_now += REST_NS;
	main_spin_resume(&spin, &suspended_at);

	failed = 0;
	if (spin.started != 0 || spin.start.tv_sec != 0 || spin.start.tv_nsec != 0L)
		failed = 1;
	if (spin.last.tv_sec != 0 || spin.last.tv_nsec != 0L)
		failed = 1;

	printf("not-started: %s\n", failed ? "FAIL" : "PASS");
	return failed;
}

/* Tells whether two figures agree. */
static int
near(
	double got,
	double expected)
{
	double difference;

	difference = got - expected;
	if (difference < 0.0)
		difference = -difference;
	if (difference > 0.001)
		return 0;
	return 1;
}
