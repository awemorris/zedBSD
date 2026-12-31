/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the Gen9 external displays' node (display/xd9-node.c, taken
 * in whole so that its state can be set): the EDID and the refresh count
 * of a display it lists are given, and another id is none of its displays;
 * a display with a list of modes offers them all, and a presentation of
 * another listed mode lights it again, returning to the mode before when
 * the new one does not light.
 *
 * The outputs' light and darken and the buffers are stand-ins that record
 * what was called.  The functions of the driver these paths do not reach
 * stay undefined at the link (tests/i915-gen9-node-host-test.sh builds and
 * runs it).
 */

#include "../../display/xd9-node.c"

#include <stdio.h>
#include <string.h>

/* The monitor's EDID (its first bytes are what is compared), and its attachment. */
#define TEST_EDID_BYTES		128U
#define TEST_GENERATION		3ULL
#define TEST_FRAME		700U

/* The refresh of both of the test's modes, in millihertz. */
#define TEST_REFRESH		60000U

/* The calls the stand-ins record: D darken, L light, C a buffer made, F a buffer given back. */
#define TEST_EVENTS		32U

static int failures;
static char events[TEST_EVENTS];
static unsigned event_count;
static unsigned light_failures;
static struct i915_device test_device;
static struct i915_display test_display;

static void check(int ok, const char *what);
static void record(char event);
static void forget(void);
static int recorded(const char *expected);
static void test_list(struct gpu_mode_list *list);
static void test_modes(void);
static void test_retime(void);

/* One thread: the node's lock does nothing. */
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

/* The clock stands still. */
uint64_t
clock_ticks(void)
{
	return 1000U;
}

/* A tick is a nanosecond. */
uint64_t
kern_ns_to_ticks(
	uint64_t nanoseconds)
{
	return nanoseconds;
}

uint64_t
kern_ticks_to_ns(
	uint64_t ticks)
{
	return ticks;
}

/* The pipe's frame counter, the one register read. */
uint32_t
drv_i915_xd_io_read(
	struct i915_xd_io *io,
	uint32_t reg)
{
	(void)io;
	(void)reg;
	return TEST_FRAME;
}

/* The mode's refresh: both of the test's modes run at 60 Hz. */
uint32_t
drv_i915_xd9_ext_refresh(
	const struct i915_xd9_ext *output)
{
	(void)output;
	return TEST_REFRESH;
}

/* Darkens an output. */
void
drv_i915_xd9_outputs_darken(
	struct i915_xd9_outputs *outputs,
	unsigned index)
{
	record('D');
	outputs->output[index].lit = 0;
}

/* Lights an output, or fails as many times as the test asks. */
int
drv_i915_xd9_outputs_light(
	struct i915_xd9_outputs *outputs,
	unsigned index,
	uint32_t surf,
	uint32_t stride_units,
	int rgbx)
{
	(void)surf;
	(void)stride_units;
	(void)rgbx;
	record('L');
	if (light_failures != 0U) {
		light_failures--;
		return EIO;
	}
	outputs->output[index].lit = 1;
	return 0;
}

/* A buffer of the mode's size, with a few bytes for the CPU to clear. */
int
drv_i915_scanout_create(
	struct i915_gt_mem *gm,
	uint32_t width,
	uint32_t height,
	uint32_t format,
	uint64_t modifier,
	struct i915_scanout *so)
{
	static uint32_t pixels[4];

	(void)gm;
	(void)format;
	(void)modifier;
	record('C');
	memset(so, 0, sizeof(*so));
	so->width = width;
	so->height = height;
	so->stride_units = width / 16U;
	so->size = sizeof(pixels);
	so->cpu = pixels;
	return 0;
}

int
drv_i915_scanout_pin(
	struct i915_scanout *so,
	const char *owner)
{
	(void)owner;
	so->state = I915_SCANOUT_PINNED;
	return 0;
}

void
drv_i915_scanout_publish(
	struct i915_scanout *so)
{
	(void)so;
}

int
drv_i915_scanout_unpin(
	struct i915_scanout *so)
{
	so->state = 0;
	return 0;
}

int
drv_i915_scanout_destroy(
	struct i915_scanout *so)
{
	(void)so;
	record('F');
	return 0;
}

/* The panel's lease is set up already, and the SAGV is not modelled. */
void
drv_i915_present_lease_init(
	struct i915_display *display)
{
	(void)display;
}

void
drv_i915_xd9_sagv_pipes(
	struct i915_xd9_sagv *sagv,
	struct i915_device *device,
	unsigned pipes)
{
	(void)sagv;
	(void)device;
	(void)pipes;
}

/* The log. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* Runs the checks. */
int
main(void)
{
	static struct gpu_display_edid edid;
	struct gpu_display_refresh refresh;
	struct i915_xd9_ext *output;
	int error;

	/* Port B has a sink with an EDID, and is lit. */
	output = &i915_xd9_node_state.outputs.output[0];
	output->connected = 1;
	output->lit = 1;
	output->generation = TEST_GENERATION;
	output->edid_bytes = TEST_EDID_BYTES;
	output->edid[1] = 0xffU;

	/* Its EDID, of its attachment. */
	edid.display_id = I915_XD9_NODE_ID_FIRST;
	edid.generation = TEST_GENERATION;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == 0, "the EDID of a listed display");
	check(edid.length == TEST_EDID_BYTES && edid.total == TEST_EDID_BYTES, "the EDID's length");
	check(edid.data[1] == 0xffU, "the EDID's bytes");
	edid.generation = TEST_GENERATION + 1ULL;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ESTALE, "the EDID of another attachment");

	/* Its refresh count, answered at once. */
	refresh = (struct gpu_display_refresh){ 0 };
	refresh.display_id = I915_XD9_NODE_ID_FIRST;
	error = drv_i915_xd9_node_refresh(NULL, &refresh);
	check(error == 0, "the refresh count of a listed display");

	/* A port without a sink, and an id of no port. */
	edid.display_id = I915_XD9_NODE_ID_FIRST + 1U;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ENOENT, "the EDID of a port without a sink");
	edid.display_id = I915_XD9_NODE_ID_FIRST + I915_XD9_OUTPUTS;
	error = drv_i915_xd9_node_edid(NULL, &edid);
	check(error == ENOENT, "the EDID of no port");
	refresh.display_id = I915_XD9_NODE_ID_FIRST + I915_XD9_OUTPUTS;
	error = drv_i915_xd9_node_refresh(NULL, &refresh);
	check(error == ENOENT, "the refresh count of no port");

	/* The list of modes, and the mode a presentation changes. */
	test_modes();
	test_retime();

	/* The result. */
	if (failures != 0)
		return 1;
	printf("PASS i915 gen9 node\n");
	return 0;
}

/* Counts and names a check that does not hold. */
static void
check(
	int ok,
	const char *what)
{
	/* One line per failed check. */
	if (!ok) {
		fprintf(stderr, "FAIL: %s\n", what);
		failures++;
	}
}

/* Fills a listed timing of 60 Hz: 1920x1080 at index 0, 1280x720 at index 1. */
static void
test_list(
	struct gpu_mode_list *list)
{
	static const struct gpu_display_timing full = { 148500U, 1920U, 88U, 44U, 148U, 1080U, 4U, 5U, 36U, 3U, 1U, 60000U };
	static const struct gpu_display_timing half = { 74250U, 1280U, 110U, 40U, 220U, 720U, 5U, 5U, 20U, 3U, 1U, 60000U };

	list->count = 2U;
	list->modes[0] = full;
	list->modes[1] = half;
}

/* Checks the description, the enumeration and the validation of a list. */
static void
test_modes(void)
{
	struct gpu_display_info info;
	struct gpu_display_mode mode;
	struct i915_xd9_ext *output;
	int error;

	/* Port B's HDMI sink, shown in the second mode after a presentation chose it. */
	i915_xd9_node_state.device = &test_device;
	test_device.display = &test_display;
	output = &i915_xd9_node_state.outputs.output[0];
	output->ddi = 1U;
	output->kind = I915_XD9_OUTPUT_HDMI;
	test_list(&output->modes);
	drv_i915_output_mode_from_timing(&output->modes.modes[1], &output->mode);

	/* The query: the list's default and maxima, the mode in use, a present that changes it. */
	info = (struct gpu_display_info){ 0 };
	error = drv_i915_xd9_node_query(NULL, 0U, &info);
	check(error == 0, "a listed display is described");
	check(info.preferred_width == 1920U && info.preferred_height == 1080U, "the default is preferred");
	check(info.max_width == 1920U && info.max_height == 1080U, "the largest sizes of the list");
	check(info.current_width == 1280U && info.current_height == 720U && info.refresh_millihz == TEST_REFRESH, "the mode in use");
	check((info.flags & GPU_DISPLAY_ATOMIC_MODE_PRESENT) != 0U, "a present changes the mode");

	/* The enumeration. */
	mode = (struct gpu_display_mode){ 0 };
	mode.display_id = I915_XD9_NODE_ID_FIRST;
	mode.generation = TEST_GENERATION;
	mode.operation = GPU_DISPLAY_MODE_ENUMERATE;
	mode.index = GPU_DISPLAY_COUNT_ONLY;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == 0 && mode.count == 2U, "two modes");
	mode.index = 1U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == 0 && mode.width == 1280U && mode.height == 720U && mode.refresh_millihz == TEST_REFRESH, "the second mode");
	mode.index = 2U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == EINVAL, "an index past the list");

	/* The validation: a listed size, one that is not listed, a listed size at another rate. */
	mode.operation = GPU_DISPLAY_MODE_VALIDATE;
	mode.index = 0U;
	mode.width = 1920U;
	mode.height = 1080U;
	mode.refresh_millihz = 0U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == 0 && mode.refresh_millihz == TEST_REFRESH, "a listed mode");
	mode.width = 1024U;
	mode.height = 768U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == EINVAL, "a mode that is not listed");
	mode.width = 1920U;
	mode.height = 1080U;
	mode.refresh_millihz = 30000U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == EINVAL, "a listed size at another rate");

	/* Without a list: no flag, and a smaller extent is taken. */
	output->modes.count = 0U;
	info = (struct gpu_display_info){ 0 };
	error = drv_i915_xd9_node_query(NULL, 0U, &info);
	check(error == 0 && (info.flags & GPU_DISPLAY_ATOMIC_MODE_PRESENT) == 0U && info.max_width == 1280U, "no list, no change of mode");
	mode.width = 1024U;
	mode.height = 700U;
	mode.refresh_millihz = 0U;
	error = drv_i915_xd9_node_mode(NULL, NULL, &mode);
	check(error == 0, "no list, a smaller extent");
}

/* Checks the presentations that change the mode. */
static void
test_retime(void)
{
	static struct i915_session owner;
	static struct i915_gem_object storage;
	struct gpu_display_present present;
	struct gpu_display_release release;
	struct i915_xd9_ext *output;
	struct i915_xd9_screen *screen;
	int error;

	/* A session holds port B's lease, lit in the second mode with two buffers. */
	output = &i915_xd9_node_state.outputs.output[0];
	screen = &i915_xd9_node_state.screen[0];
	test_list(&output->modes);
	drv_i915_output_mode_from_timing(&output->modes.modes[1], &output->mode);
	output->lit = 1;
	screen->owner = &owner;
	screen->lease = (1ULL << I915_XD9_NODE_LEASE_SHIFT) | 1ULL;
	screen->generation = TEST_GENERATION;
	screen->sequence = 5U;
	screen->made[0] = 1;
	screen->made[1] = 1;
	screen->buffer[0].state = I915_SCANOUT_PINNED;
	screen->buffer[1].state = I915_SCANOUT_PINNED;
	owner.vk = (struct i915_render_session *)&owner;
	storage.va = 0x1000U;

	/* A frame of a mode that is not listed changes nothing. */
	present = (struct gpu_display_present){ 0 };
	present.lease = screen->lease;
	present.generation = TEST_GENERATION;
	present.width = 1024U;
	present.height = 768U;
	forget();
	error = drv_i915_xd9_node_present(NULL, &owner, &storage, &present);
	check(error == EINVAL, "a present of an unlisted mode");
	check(recorded("") && output->lit && output->mode.hdisplay == 1280U, "nothing changed for it");

	/* The mode in use, named or not by its rate, changes nothing. */
	present.width = 1280U;
	present.height = 720U;
	present.refresh_millihz = TEST_REFRESH;
	error = i915_xd9_node_retime(&i915_xd9_node_state, 0U, &present);
	check(error == 0 && recorded(""), "the mode in use");

	/* Another listed mode: dark, the old buffers given back, new ones, lit. */
	screen->refresh_frame_valid = 1;
	present.width = 1920U;
	present.height = 1080U;
	error = i915_xd9_node_retime(&i915_xd9_node_state, 0U, &present);
	check(error == 0 && recorded("DFFCCL"), "the new mode lights");
	check(output->lit && output->mode.hdisplay == 1920U && output->mode.clock_khz == 148500, "the output in the new mode");
	check(screen->buffer[0].width == 1920U && screen->back == 1U && screen->armed == 0U && !screen->refresh_frame_valid, "buffers of its size");
	check(screen->owner == &owner && screen->sequence == 5U, "the lease and the sequence go on");

	/* A mode that does not light: the mode before comes back, and the present fails. */
	forget();
	light_failures = 1U;
	present.width = 1280U;
	present.height = 720U;
	error = i915_xd9_node_retime(&i915_xd9_node_state, 0U, &present);
	check(error == EIO && recorded("DFFCCLFFCCL"), "the new mode fails");
	check(output->lit && output->mode.hdisplay == 1920U && screen->buffer[0].width == 1920U, "the mode before is back");

	/* The mode before does not come back either: dark, the lease kept, later presents ENXIO. */
	forget();
	light_failures = 2U;
	error = i915_xd9_node_retime(&i915_xd9_node_state, 0U, &present);
	check(error == EIO && !output->lit && !screen->made[0] && !screen->made[1], "both fail");
	check(screen->owner == &owner, "the lease stays");
	error = drv_i915_xd9_node_present(NULL, &owner, &storage, &present);
	check(error == ENXIO, "a present on the dark output");

	/* A release returns the output to the list's default. */
	drv_i915_output_mode_from_timing(&output->modes.modes[1], &output->mode);
	release = (struct gpu_display_release){ 0 };
	release.lease = screen->lease;
	error = drv_i915_xd9_node_release(NULL, &owner, &release);
	check(error == 0 && screen->owner == NULL, "released");
	check(output->mode.hdisplay == 1920U && output->mode.vdisplay == 1080U, "the default again");
}

/* Records a call of a stand-in. */
static void
record(
	char event)
{
	if (event_count + 1U < TEST_EVENTS)
		events[event_count++] = event;
}

/* Forgets the calls recorded. */
static void
forget(void)
{
	memset(events, 0, sizeof(events));
	event_count = 0U;
}

/* Reports nonzero when the calls recorded are the ones expected. */
static int
recorded(
	const char *expected)
{
	return strcmp(events, expected) == 0;
}
