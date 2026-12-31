/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host tests for the plane commit (GPU_DISPLAY_COMMIT) of the PowerVR
 * display node, src/drivers/gpu/powervr/display/display.c: a commit refused
 * for one plane changes no plane, a state older than the plane's last one is
 * dropped alone, a plane named twice and a source outside its image are
 * refused, each resource is held as long as a plane needs it, and the colour
 * space an imported NV12 picture is shown with.
 *
 * The file under test is included whole and its commit operation is called
 * directly.  The flip bookkeeping is the real one; the display controller,
 * the locks, the clock and the rest of the kernel are stand-ins here.
 *
 * Build and run:
 *   cc -std=gnu11 -O1 -Wall -Wextra -Werror -ffunction-sections -Wl,--gc-sections -Iinclude -Isrc \
 *     tests/powervr-display-commit-host-test.c -o build/powervr-display-commit-host-test && \
 *     ./build/powervr-display-commit-host-test
 *
 * The last line is "PASS" or "FAIL".
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>

/* Host process typedefs stay distinct from the kernel scheduler's names. */
typedef int32_t tid_t;
#define sigset_t display_kernel_sigset_t
#include "../src/drivers/gpu/powervr/display/display.c"
#include "../src/drivers/gpu/powervr/display/dc8200-flip.c"
#undef sigset_t

/* The screen of the simulated display, and the row pitches of its pictures. */
#define TEST_WIDTH		1920U
#define TEST_HEIGHT		1080U
#define TEST_RGB_STRIDE		(TEST_WIDTH * 4U)
#define TEST_NV12_STRIDE	TEST_WIDTH

/* The lease the test session holds. */
#define TEST_LEASE		7U

/*
 * What a refused commit must leave as it was: the staged planes, the
 * numbers, the overlay's counts, the holds on every resource and the number
 * of writes to the controller.
 */
struct test_snapshot {
	unsigned char staged[sizeof(((struct powervr_display *)0)->staged)];
	uint64_t sequence;
	uint64_t pending_sequence;
	uint64_t overlay_records;
	uint64_t overlay_replaced;
	uint32_t pins[4];
	uint32_t holds[4];
	unsigned commits;
};

/* How many checks failed. */
static int failures;

/* The simulated controller: the blank count, and the commits written to it. */
static uint64_t test_sequence;
static unsigned test_commits;

/* The imports' buffer references given back: one for each resource freed. */
static unsigned test_releases;

/* The display, its session, and its pictures: two primaries and two videos. */
static struct powervr_display test_display;
static struct powervr_display_session test_session;
static struct powervr_display_resource test_resources[4];

/* Stands for the render buffers the imports refer to. */
static char test_buffer;

static void check(const char *name, uint64_t got, uint64_t want);
static void setup(void);
static void make_primary(struct gpu_display_plane_state *state, uint64_t serial);
static void make_overlay(struct gpu_display_plane_state *state, uint64_t serial);
static int commit(struct gpu_display_commit *request, void *first, void *second);
static void settle(void);
static void take_snapshot(struct test_snapshot *snapshot);
static void check_unchanged(const char *name, const struct test_snapshot *before);
static void test_refused_commit_changes_nothing(void);
static void test_stale_state_is_dropped_alone(void);
static void test_both_states_recorded(void);
static void test_plane_named_twice(void);
static void test_source_inside_the_image(void);
static void check_source(const char *name, uint32_t x, uint32_t y, int want);
static void check_pins(const char *name, uint32_t first, uint32_t second, uint32_t third, uint32_t fourth);
static void test_replaced_destroyed_resource_is_freed(void);
static void test_imported_colour_space(void);

int
main(void)
{
	/* Runs each case on a display set up anew. */
	test_refused_commit_changes_nothing();
	test_stale_state_is_dropped_alone();
	test_both_states_recorded();
	test_plane_named_twice();
	test_source_inside_the_image();
	test_replaced_destroyed_resource_is_freed();
	test_imported_colour_space();

	/* Reports the outcome in the last line. */
	if (failures != 0) {
		printf("FAIL (%d)\n", failures);
		return 1;
	}
	printf("PASS\n");

	/* Succeeded: every check passed. */
	return 0;
}

/* Checks one value. */
static void
check(
	const char *name,
	uint64_t got,
	uint64_t want)
{
	/* Names a check that failed, with both values. */
	if (got != want) {
		printf("FAIL %s: got %llu, want %llu\n", name, (unsigned long long)got, (unsigned long long)want);
		failures++;
	}
}

/*
 * Sets up a leased display with a controller, then records a first primary
 * and video and lets the controller take them, so that a later commit is
 * written at once and there is a state for a refusal to spoil.
 */
static void
setup(void)
{
	struct powervr_display_resource *resource;
	struct gpu_display_commit request;
	unsigned index;
	int video;
	int error;

	/* Clears the display and gives the session its lease. */
	memset(&test_display, 0, sizeof(test_display));
	test_display.screen.width = TEST_WIDTH;
	test_display.screen.height = TEST_HEIGHT;
	test_display.scanout = 1;
	test_display.owner = &test_session;
	test_display.lease = TEST_LEASE;
	powervr_flip_init(&test_display.flip);

	/* Makes resources 0 and 1 RGB frames and resources 2 and 3 NV12 pictures. */
	memset(test_resources, 0, sizeof(test_resources));
	for (index = 0U; index < 4U; index++) {
		resource = &test_resources[index];
		video = 0;
		if (index >= 2U)
			video = 1;
		resource->owner = &test_session;
		resource->buffer = (struct powervr_buffer *)(void *)&test_buffer;
		resource->direct = 1;
		resource->image.width = TEST_WIDTH;
		resource->image.height = TEST_HEIGHT;
		resource->image.format = GPU_PIXEL_BGRA8888;
		resource->image.stride = TEST_RGB_STRIDE;
		if (video) {
			resource->image.format = GPU_PIXEL_NV12;
			resource->image.stride = TEST_NV12_STRIDE;
			resource->overlay_nv12 = 1;
			resource->uv_offset = (uint64_t)TEST_NV12_STRIDE * TEST_HEIGHT;
			resource->uv_stride = TEST_NV12_STRIDE;
		}
		resource->frame.physical = 0x10000000ULL + (uint64_t)index * 0x01000000ULL;
		resource->frame.stride = resource->image.stride;
		resource->frame.width = TEST_WIDTH;
		resource->frame.height = TEST_HEIGHT;
	}

	/* Records the first primary and video. */
	test_sequence = 100U;
	test_commits = 0U;
	test_releases = 0U;
	memset(&request, 0, sizeof(request));
	request.count = 2U;
	make_primary(&request.planes[0], 1U);
	make_overlay(&request.planes[1], 1U);
	error = commit(&request, &test_resources[0], &test_resources[2]);
	check("setup commit", (uint64_t)error, 0U);
	check("setup written", test_commits, 1U);
	settle();
}

/* Fills a primary's state: a whole screen frame with a new image. */
static void
make_primary(
	struct gpu_display_plane_state *state,
	uint64_t serial)
{
	/* The image and both rectangles are the whole screen. */
	memset(state, 0, sizeof(*state));
	state->plane = 0U;
	state->flags = GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_IMAGE;
	state->serial = serial;
	state->width = TEST_WIDTH;
	state->height = TEST_HEIGHT;
	state->stride = TEST_RGB_STRIDE;
	state->format = GPU_PIXEL_BGRA8888;
	state->src_width = TEST_WIDTH;
	state->src_height = TEST_HEIGHT;
	state->dst_width = TEST_WIDTH;
	state->dst_height = TEST_HEIGHT;
}

/* Fills an overlay's state: a video over the whole screen, under the primary. */
static void
make_overlay(
	struct gpu_display_plane_state *state,
	uint64_t serial)
{
	/* The picture is shown unscaled below the primary. */
	memset(state, 0, sizeof(*state));
	state->plane = 1U;
	state->flags = GPU_DISPLAY_PLANE_SHOWN | GPU_DISPLAY_PLANE_IMAGE | GPU_DISPLAY_PLANE_BELOW;
	state->serial = serial;
	state->width = TEST_WIDTH;
	state->height = TEST_HEIGHT;
	state->stride = TEST_NV12_STRIDE;
	state->format = GPU_PIXEL_NV12;
	state->src_width = TEST_WIDTH;
	state->src_height = TEST_HEIGHT;
	state->dst_width = TEST_WIDTH;
	state->dst_height = TEST_HEIGHT;
}

/* Calls the commit operation for the test session's lease. */
static int
commit(
	struct gpu_display_commit *request,
	void *first,
	void *second)
{
	void *objects[2];
	int error;

	/* Names the lease and the objects in the planes' order. */
	request->lease = TEST_LEASE;
	request->generation = POWERVR_DISPLAY_GENERATION;
	objects[0] = first;
	objects[1] = second;
	error = output_commit(&test_display, &test_session, objects, NULL, request);

	/* Hands back the operation's answer. */
	return error;
}

/* Lets the blanks of the commit in flight pass, so it counts as taken. */
static void
settle(void)
{
	struct powervr_display_resource *freed[POWERVR_DISPLAY_FREED_MAX];
	unsigned count;

	/* Advances the controller past the latch and retires the commit. */
	test_sequence += POWERVR_FLIP_LATCH_BLANKS;
	count = 0U;
	commit_settle_locked(&test_display, freed, &count);
	check("settled", (uint64_t)test_display.flipping, 0U);
	check("nothing freed", count, 0U);
}

/* Takes what a refused commit must leave as it was. */
static void
take_snapshot(
	struct test_snapshot *snapshot)
{
	unsigned index;

	/* Copies the staged planes byte for byte, and the counts. */
	memset(snapshot, 0, sizeof(*snapshot));
	memcpy(snapshot->staged, test_display.staged, sizeof(snapshot->staged));
	snapshot->sequence = test_display.sequence;
	snapshot->pending_sequence = test_display.pending_sequence;
	snapshot->overlay_records = test_display.overlay_records;
	snapshot->overlay_replaced = test_display.overlay_replaced;
	snapshot->commits = test_commits;

	/* Copies each resource's holds. */
	for (index = 0U; index < 4U; index++) {
		snapshot->pins[index] = test_resources[index].extra_pins;
		snapshot->holds[index] = test_resources[index].hold.holds;
	}
}

/* Checks that nothing a snapshot holds has changed. */
static void
check_unchanged(
	const char *name,
	const struct test_snapshot *before)
{
	struct test_snapshot after;
	int differs;

	/* Compares the staged planes and the counts. */
	take_snapshot(&after);
	differs = memcmp(before->staged, after.staged, sizeof(after.staged));
	printf("case: %s\n", name);
	check("staged[0] and staged[1] bytes", differs != 0, 0U);
	check("sequence", after.sequence, before->sequence);
	check("pending_sequence", after.pending_sequence, before->pending_sequence);
	check("overlay_records", after.overlay_records, before->overlay_records);
	check("overlay_replaced", after.overlay_replaced, before->overlay_replaced);
	check("writes to the controller", after.commits, before->commits);

	/* Compares the holds on every resource. */
	differs = memcmp(before->pins, after.pins, sizeof(after.pins));
	check("extra pins", differs != 0, 0U);
	differs = memcmp(before->holds, after.holds, sizeof(after.holds));
	check("flip holds", differs != 0, 0U);
}

/*
 * A video shrunk more than three times refuses the commit, leaving the
 * primary named with it unrecorded; the same primary alone is then taken.
 */
static void
test_refused_commit_changes_nothing(void)
{
	struct gpu_display_commit request;
	struct test_snapshot before;
	unsigned char overlay[sizeof(test_display.staged[1])];
	int differs;
	int error;

	/* A good primary with a video shrunk six times. */
	setup();
	take_snapshot(&before);
	memset(&request, 0, sizeof(request));
	request.count = 2U;
	make_primary(&request.planes[0], 2U);
	make_overlay(&request.planes[1], 2U);
	request.planes[1].dst_width = 320U;
	request.planes[1].dst_height = 180U;
	error = commit(&request, &test_resources[1], &test_resources[3]);
	check("shrunk video refused", (uint64_t)error, ENOSPC);
	check_unchanged("after ENOSPC", &before);

	/* The primary alone is recorded, and the video stays as it was. */
	memcpy(overlay, &test_display.staged[1], sizeof(overlay));
	memset(&request, 0, sizeof(request));
	request.count = 1U;
	make_primary(&request.planes[0], 2U);
	error = commit(&request, &test_resources[1], NULL);
	check("primary alone accepted", (uint64_t)error, 0U);
	check("primary alone applied", request.planes[0].result, GPU_DISPLAY_PLANE_APPLIED);
	check("primary alone recorded", test_display.staged[0].resource == &test_resources[1], 1U);
	differs = memcmp(overlay, &test_display.staged[1], sizeof(overlay));
	check("video kept", differs != 0, 0U);
}

/* An old video state is dropped while the primary named with it is recorded. */
static void
test_stale_state_is_dropped_alone(void)
{
	struct gpu_display_commit request;
	unsigned char overlay[sizeof(test_display.staged[1])];
	uint64_t records;
	int differs;
	int error;

	/* A newer primary with a video no newer than the recorded one. */
	setup();
	memcpy(overlay, &test_display.staged[1], sizeof(overlay));
	records = test_display.overlay_records;
	memset(&request, 0, sizeof(request));
	request.count = 2U;
	make_primary(&request.planes[0], 2U);
	make_overlay(&request.planes[1], 1U);
	error = commit(&request, &test_resources[1], &test_resources[3]);

	/* Only the primary is recorded. */
	check("stale video commit", (uint64_t)error, 0U);
	check("primary applied", request.planes[0].result, GPU_DISPLAY_PLANE_APPLIED);
	check("video dropped", request.planes[1].result, GPU_DISPLAY_PLANE_DROPPED);
	check("primary recorded", test_display.staged[0].resource == &test_resources[1], 1U);
	differs = memcmp(overlay, &test_display.staged[1], sizeof(overlay));
	check("video unchanged", differs != 0, 0U);
	check("video not counted", test_display.overlay_records, records);
}

/*
 * Two good states are both recorded under one number.  A plane's recorded
 * resource is held once, the video on the controller's plane once more, and
 * a video taken off it once more until the commit that did so is taken.
 */
static void
test_both_states_recorded(void)
{
	struct gpu_display_commit request;
	uint64_t sequence;
	int error;

	/* A newer primary and a newer video. */
	setup();
	check_pins("first states", 1U, 0U, 2U, 0U);
	sequence = test_display.sequence;
	memset(&request, 0, sizeof(request));
	request.count = 2U;
	make_primary(&request.planes[0], 2U);
	make_overlay(&request.planes[1], 2U);
	error = commit(&request, &test_resources[1], &test_resources[3]);

	/* Both are recorded, and the number advances once. */
	check("both accepted", (uint64_t)error, 0U);
	check("primary applied", request.planes[0].result, GPU_DISPLAY_PLANE_APPLIED);
	check("video applied", request.planes[1].result, GPU_DISPLAY_PLANE_APPLIED);
	check("one number", test_display.sequence, sequence + 1U);
	check("number returned", request.sequence, sequence + 1U);
	check("primary recorded", test_display.staged[0].resource == &test_resources[1], 1U);
	check("video recorded", test_display.staged[1].resource == &test_resources[3], 1U);

	/* The new video is held twice; the former one until the commit is taken. */
	check_pins("written", 0U, 1U, 1U, 2U);
	settle();
	check_pins("taken", 0U, 1U, 0U, 2U);
}

/* A plane named twice refuses the commit. */
static void
test_plane_named_twice(void)
{
	struct gpu_display_commit request;
	struct test_snapshot before;
	int error;

	/* Two good states of the primary. */
	setup();
	take_snapshot(&before);
	memset(&request, 0, sizeof(request));
	request.count = 2U;
	make_primary(&request.planes[0], 2U);
	make_primary(&request.planes[1], 3U);
	error = commit(&request, &test_resources[1], &test_resources[1]);
	check("plane named twice", (uint64_t)error, EINVAL);
	check_unchanged("after a plane named twice", &before);
}

/*
 * A source that ends on the image's edge is taken, and one that reaches a
 * pixel past it is refused.  The video plane shows an RGB frame here, whose
 * rectangle need not be even.
 */
static void
test_source_inside_the_image(void)
{
	/* The half that ends at the right and bottom edges. */
	check_source("source on the edges", TEST_WIDTH / 2U, TEST_HEIGHT / 2U, 0);

	/* One pixel past the right edge, then past the bottom edge. */
	check_source("source past the right edge", TEST_WIDTH / 2U + 1U, TEST_HEIGHT / 2U, EINVAL);
	check_source("source past the bottom edge", TEST_WIDTH / 2U, TEST_HEIGHT / 2U + 1U, EINVAL);

	/* A corner whose sum with the size does not fit the field. */
	check_source("source corner far outside", 0xffffff00U, 0U, EINVAL);
	check_source("source corner far below", 0U, 0xffffff00U, EINVAL);
}

/* Commits a half-screen source at a corner on the video plane, and checks the answer. */
static void
check_source(
	const char *name,
	uint32_t x,
	uint32_t y,
	int want)
{
	struct gpu_display_commit request;
	struct test_snapshot before;
	int error;

	/* Shows a quarter of the second RGB frame, unscaled. */
	setup();
	take_snapshot(&before);
	memset(&request, 0, sizeof(request));
	request.count = 1U;
	make_overlay(&request.planes[0], 2U);
	request.planes[0].stride = TEST_RGB_STRIDE;
	request.planes[0].format = GPU_PIXEL_BGRA8888;
	request.planes[0].src_x = x;
	request.planes[0].src_y = y;
	request.planes[0].src_width = TEST_WIDTH / 2U;
	request.planes[0].src_height = TEST_HEIGHT / 2U;
	request.planes[0].dst_width = TEST_WIDTH / 2U;
	request.planes[0].dst_height = TEST_HEIGHT / 2U;
	error = commit(&request, &test_resources[1], NULL);
	check(name, (uint64_t)error, (uint64_t)want);

	/* A refused source leaves the display as it was. */
	if (want != 0)
		check_unchanged(name, &before);
}

/* Checks how many times each of the four resources is held for the planes. */
static void
check_pins(
	const char *name,
	uint32_t first,
	uint32_t second,
	uint32_t third,
	uint32_t fourth)
{
	/* Names the moment, so a failed check says when it was. */
	printf("case: pins, %s\n", name);
	check("pins of the first frame", test_resources[0].extra_pins, first);
	check("pins of the second frame", test_resources[1].extra_pins, second);
	check("pins of the first video", test_resources[2].extra_pins, third);
	check("pins of the second video", test_resources[3].extra_pins, fourth);
}

/*
 * A video recorded behind a commit in flight and destroyed by its owner is
 * held until another state replaces it, and freed by that commit.
 */
static void
test_replaced_destroyed_resource_is_freed(void)
{
	struct gpu_display_commit request;
	int error;

	/* A new primary leaves a commit in flight. */
	setup();
	memset(&request, 0, sizeof(request));
	request.count = 1U;
	make_primary(&request.planes[0], 2U);
	error = commit(&request, &test_resources[1], NULL);
	check("primary in flight", (uint64_t)error, 0U);

	/* A new video is only recorded behind it, and its owner lets it go. */
	memset(&request, 0, sizeof(request));
	request.count = 1U;
	make_overlay(&request.planes[0], 2U);
	error = commit(&request, &test_resources[3], NULL);
	check("video recorded behind", (uint64_t)error, 0U);
	resource_destroy(&test_display, &test_session, &test_resources[3]);
	check("held while recorded", test_releases, 0U);

	/* The former video replaces it before it was ever written. */
	memset(&request, 0, sizeof(request));
	request.count = 1U;
	make_overlay(&request.planes[0], 3U);
	error = commit(&request, &test_resources[2], NULL);
	check("video replaced", (uint64_t)error, 0U);
	check("freed once replaced", test_releases, 1U);
	check("pins of the destroyed video", test_resources[3].extra_pins, 0U);
}

/*
 * An imported NV12 picture that names BT.601, which is also what one that
 * names no colour space carries, is shown as BT.709; BT.709 and BT.2020 are
 * shown as named, and the full-range flag is kept.
 */
static void
test_imported_colour_space(void)
{
	/* The layout parameter's word, then the colour space and range the plane gets. */
	static const uint32_t cases[][3] = {
		{ 0U, GPU_IMAGE_NV12_BT709, 0U },
		{ GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT, GPU_IMAGE_NV12_BT709, 0U },
		{ GPU_IMAGE_NV12_BT2020 << GPU_IMAGE_NV12_COLORSPACE_SHIFT, GPU_IMAGE_NV12_BT2020, 0U },
		{ GPU_IMAGE_NV12_FULL_RANGE, GPU_IMAGE_NV12_BT709, 1U },
		{ GPU_IMAGE_NV12_FULL_RANGE | (GPU_IMAGE_NV12_BT709 << GPU_IMAGE_NV12_COLORSPACE_SHIFT), GPU_IMAGE_NV12_BT709, 1U },
		{ GPU_IMAGE_NV12_FULL_RANGE | (GPU_IMAGE_NV12_BT2020 << GPU_IMAGE_NV12_COLORSPACE_SHIFT), GPU_IMAGE_NV12_BT2020, 1U }
	};
	static uint64_t pages[800];
	struct powervr_display_resource resource;
	struct gpu_image_descriptor image;
	struct drv_gpu_scanout_backing backing;
	unsigned index;

	/* One run of pages below 4 GiB, long enough for a 1080p NV12 picture. */
	for (index = 0U; index < 800U; index++)
		pages[index] = 0x20000000ULL + (uint64_t)index * POWERVR_DISPLAY_PAGE_BYTES;
	memset(&backing, 0, sizeof(backing));
	backing.pages = pages;
	backing.page_count = 800U;
	backing.page_bytes = POWERVR_DISPLAY_PAGE_BYTES;

	/* Imports the picture with each parameter word. */
	printf("case: imported colour space\n");
	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		memset(&resource, 0, sizeof(resource));
		memset(&image, 0, sizeof(image));
		image.width = TEST_WIDTH;
		image.height = TEST_HEIGHT;
		image.stride = TEST_NV12_STRIDE;
		image.format = GPU_PIXEL_NV12;
		image.layout_parameter = cases[index][0];
		check_direct_scan(&resource, &image, &backing);
		check("imported for the plane", (uint64_t)resource.direct, 1U);
		check("colour space", resource.yuv_colorspace, cases[index][1]);
		check("full range", resource.yuv_full_range, cases[index][2]);
	}
}

/*
 * The display controller.
 */

int
drv_powervr_dc_commit_planes(
	int primary_set,
	int primary_shown,
	const struct drv_powervr_dc_frame *primary,
	int overlay_set,
	const struct drv_powervr_dc_overlay *overlay,
	uint64_t *base)
{
	/* Counts the write; it lands at the current blank. */
	(void)primary_set;
	(void)primary_shown;
	(void)primary;
	(void)overlay_set;
	(void)overlay;
	test_commits++;
	*base = test_sequence;
	return 0;
}

int
drv_powervr_dc_scanout_ready(void)
{
	return 1;
}

int
drv_powervr_dc_frame_fits(
	uint32_t width,
	uint32_t height,
	uint32_t stride)
{
	/* The primary plane takes the screen's extent and pitch only. */
	if (width != TEST_WIDTH || height != TEST_HEIGHT || stride != TEST_RGB_STRIDE)
		return 0;
	return 1;
}

uint64_t
drv_powervr_dc_sequence(void)
{
	return test_sequence;
}

int
drv_powervr_dc_wait(
	uint64_t target,
	uint64_t *reached)
{
	*reached = target;
	return 0;
}

int
drv_powervr_dc_vblank_start(void)
{
	return 0;
}

void
drv_powervr_dc_vblank_report(void)
{
}

int
drv_powervr_dc_cursor(
	int shown,
	uint64_t physical,
	int32_t x,
	int32_t y)
{
	(void)shown;
	(void)physical;
	(void)x;
	(void)y;
	return 0;
}

void
drv_powervr_dc_commit_noted(
	struct drv_powervr_dc_commit_note *note)
{
	(void)note;
}

/*
 * The locks and the clock: one thread runs here, so nothing is taken or
 * slept on.
 */

int
mutex_init(
	struct mutex *mutex,
	enum lock_rank rank,
	const char *name)
{
	(void)mutex;
	(void)rank;
	(void)name;
	return 0;
}

void
mutex_lock(
	struct mutex *mutex)
{
	(void)mutex;
}

void
mutex_unlock(
	struct mutex *mutex)
{
	(void)mutex;
}

int
mutex_wait(
	struct mutex *mutex,
	struct wait_queue *condition,
	uint64_t observed,
	uint64_t deadline,
	unsigned flags)
{
	(void)mutex;
	(void)condition;
	(void)observed;
	(void)deadline;
	(void)flags;
	return 0;
}

void
waitq_init(
	struct wait_queue *queue,
	const char *name)
{
	(void)queue;
	(void)name;
}

uint64_t
waitq_sequence(
	const struct wait_queue *queue)
{
	(void)queue;
	return 0U;
}

void
waitq_wake_all(
	struct wait_queue *queue)
{
	(void)queue;
}

uint64_t
clock_ticks(void)
{
	return 1U;
}

/*
 * The rest of the kernel a commit can reach: the log, and what frees a
 * resource.  The resources are static, so freeing one only counts it.
 */

void
kern_logf(
	const char *format,
	...)
{
	/* The driver's messages are not part of what is checked. */
	(void)format;
}

void
kern_logf_debug(
	enum kern_log_class message_class,
	const char *format,
	...)
{
	(void)message_class;
	(void)format;
}

void
kern_free(
	void *pointer)
{
	(void)pointer;
}

int
kern_pmem_free(
	struct kern_pmem *run)
{
	(void)run;
	return 0;
}

void
powervr_buffer_release(
	struct powervr_buffer *buffer)
{
	/* Every test resource is an import, so each one freed comes here once. */
	(void)buffer;
	test_releases++;
}
