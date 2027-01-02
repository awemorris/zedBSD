/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of where the i915 Vulkan executor places the kernels of
 * pipelines in a session's kernel object.
 *
 * Runs drv_i915_gfx_window() over the host's memory and a stand-in of the
 * run of a batch.  Kernels of the sizes of a large 3D scene, and hundreds
 * of small ones, lie side by side without a run; a kernel start is aligned
 * and the rest of a window ends its threads; the object is filled again
 * only after the recorded batch has run; and a set larger than one may be
 * is refused.
 *
 * Build and run:
 *   sh tests/i915-kernel-window-host-test.sh [WORKDIR]
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/i915/vk/vk-draw.h"
#include "drivers/gpu/i915/vk/vk-heap.h"
#include "drivers/gpu/i915/vk/vk-internal.h"
#include "drivers/gpu/i915/i915.h"
#include "drivers/gpu/i915/memory.h"
#include "drivers/gpu/i915/perf.h"
#include "drivers/gpu/i915/session.h"
#include "drivers/gpu/i915/worker.h"

#include <drivers/kapi/device-io.h>
#include <uapi/errno.h>

/* The most sets of kernels a case places, and the largest kernel it copies. */
#define TEST_SETS		1024U
#define TEST_CODE_BYTES		0x200010U

/* The instruction base a dispatch makes of a window starts at a page. */
#define TEST_BASE_ALIGN		4096U

/* The pixel kernel whose window takes all that the window of a largest set leaves of the object. */
#define TEST_REST_BYTES		(I915_GFX_INSTRUCTION_BYTES - 5120U)

/* One pipeline: its kernels' sizes, the word its code repeats and where it was placed. */
struct test_set {
	const void *owner;
	uint32_t window;
	uint32_t generation;
	uint32_t vs_bytes;
	uint32_t gs_bytes;
	uint32_t ps_bytes;
	uint32_t word;
	const uint8_t *at;
	struct i915_gfx_kernel_layout layout;
};

/* The sizes of the kernels of a scene's pipelines, as the Gen12 compiler makes them. */
static const uint32_t test_scene[][3] = {
	{ 4352U, 0U, 206816U }, { 4352U, 0U, 207008U }, { 3632U, 0U, 131824U }, { 1024U, 0U, 96832U },
	{ 2048U, 512U, 78432U }, { 2048U, 0U, 78576U }, { 33296U, 0U, 22816U }, { 31392U, 0U, 1024U },
};

/* The session the kernels are placed in, with the memory of its objects. */
static struct i915_device test_device;
static struct i915_render_device test_render;
static struct i915_session test_gpu;
static struct i915_render_session test_session;
static struct i915_gfx_session test_work;
static struct i915_gem_object test_objects[2];

/* The sets placed, how many, and the code they are copied from. */
static struct test_set test_sets[TEST_SETS];
static unsigned test_set_count;
static uint32_t test_code[3][TEST_CODE_BYTES / 4U];

/* The batches run, what the next run answers, and the failed checks. */
static unsigned test_runs;
static int test_run_answer;
static unsigned test_failures;

static void test_expect(int right, const char *what);
static void test_start(unsigned graphics_ver);
static int test_place(struct test_set *set);
static int test_holds(const struct test_set *set);
static int test_all_hold(void);
static int test_repeats(const uint8_t *code, uint32_t bytes, uint32_t word);
static void test_case_scene(unsigned graphics_ver, uint32_t end);
static void test_case_small(void);
static void test_case_refill(void);
static void test_case_failed_run(void);
static void test_case_largest(void);

/* Runs the cases. */
int
main(void)
{
	/* The memory of the batch and of the kernels. */
	test_objects[0].address = calloc(1U, I915_GFX_BATCH_BYTES);
	test_objects[1].address = calloc(1U, I915_GFX_KERNEL_BYTES);
	if (test_objects[0].address == NULL || test_objects[1].address == NULL)
		return 2;
	test_objects[0].va = 0x110000000ULL;
	test_objects[1].va = 0x120000000ULL;

	/* The scene on both encodings (the last dword but one of each one's end of thread), then the room's limits. */
	test_case_scene(12U, 0x58007024U);
	test_case_scene(9U, 0U);
	test_case_small();
	test_case_refill();
	test_case_failed_run();
	test_case_largest();

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("FAIL i915-kernel-window-host-test: %u checks\n", test_failures);
		return 1;
	}

	/* Succeeded: every kernel is where its operations look for it. */
	printf("PASS i915-kernel-window-host-test\n");
	return 0;
}

/* Stands in for the kernel's log, which a failed batch writes to. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* Stands in for the barrier before a batch runs: there is one CPU and no GPU. */
void
kern_io_write_barrier(void)
{
}

/* Stands in for the clock of the frame timing. */
uint64_t
drv_i915_perf_now(void)
{
	return 0U;
}

/* Stands in for the run of a batch: the kernels it may use must all be in place still. */
int
drv_i915_worker_run_sync(
	struct i915_device *device,
	struct i915_context *context,
	uint64_t batch_va)
{
	(void)device;
	(void)context;
	(void)batch_va;
	test_runs++;
	test_expect(test_all_hold(), "the kernels are in place while the batch runs");
	return test_run_answer;
}

/* Reports a check that failed. */
static void
test_expect(
	int right,
	const char *what)
{
	if (right)
		return;
	test_failures++;
	printf("FAIL: %s\n", what);
}

/* Starts an empty session of a graphics version. */
static void
test_start(
	unsigned graphics_ver)
{
	/* The session's records. */
	memset(&test_work, 0, sizeof(test_work));
	memset(test_sets, 0, sizeof(test_sets));
	memset(test_objects[1].address, 0xa5, I915_GFX_KERNEL_BYTES);
	test_device.gt.graphics_ver = graphics_ver;
	test_render.i915 = &test_device;
	test_session.vk = &test_render;
	test_session.gpu = &test_gpu;
	test_session.gfx = &test_work;

	/* The session's objects, as drv_i915_gfx_session_get() leaves them. */
	test_work.batch = &test_objects[0];
	test_work.kernels = &test_objects[1];
	test_work.cursor.cmds = test_objects[0].address;
	test_work.cursor.capacity = I915_GFX_BATCH_BYTES / 4U;
	test_work.cursor.graphics_ver = graphics_ver;
	test_work.window_generation = 1U;

	/* Nothing placed and nothing run. */
	test_set_count = 0U;
	test_runs = 0U;
	test_run_answer = 0;
}

/* Finds or places the kernels of a set, as an operation of its pipeline does, and records that operation. */
static int
test_place(
	struct test_set *set)
{
	struct i915_gfx_op_space space;
	uint32_t at;
	int error;

	/* The code: a word of the set's own, another for each stage. */
	for (at = 0U; at < set->vs_bytes / 4U; at++)
		test_code[0][at] = set->word;
	for (at = 0U; at < set->gs_bytes / 4U; at++)
		test_code[1][at] = set->word + 1U;
	for (at = 0U; at < set->ps_bytes / 4U; at++)
		test_code[2][at] = set->word + 2U;

	/* The place. */
	memset(&space, 0, sizeof(space));
	error = drv_i915_gfx_window(&test_session, &test_work, &set->owner, &set->window, &set->generation, test_code[0], set->vs_bytes, test_code[1], set->gs_bytes, test_code[2], set->ps_bytes, &space);
	if (error != 0)
		return error;
	set->at = space.window;
	set->layout = space.kernels;

	/* Both views of it, and the alignments the GPU wants. */
	test_expect((uint64_t)(space.window - (uint8_t *)test_objects[1].address) == space.window_va - test_objects[1].va, "the CPU and the GPU see the window at one place");
	test_expect(space.window_va % TEST_BASE_ALIGN == 0U, "a window starts at a page");
	test_expect(space.kernels.vs_offset % I915_GFX_KERNEL_ALIGN == 0U, "the vertex kernel is aligned");
	test_expect(space.kernels.gs_offset % I915_GFX_KERNEL_ALIGN == 0U, "the geometry kernel is aligned");
	test_expect(space.kernels.ps_offset % I915_GFX_KERNEL_ALIGN == 0U, "the pixel kernel is aligned");
	test_expect(space.window_va + space.kernels.ps_offset + set->ps_bytes <= test_objects[1].va + I915_GFX_KERNEL_BYTES, "the kernels end inside the object");

	/* The operation waits in the batch. */
	test_work.ops_pending++;
	return 0;
}

/* Reports whether a set's kernels are still where the set was placed. */
static int
test_holds(
	const struct test_set *set)
{
	/* A set of an older generation is not looked for. */
	if (set->generation != test_work.window_generation)
		return 1;

	/* Each stage's code. */
	if (!test_repeats(set->at + set->layout.vs_offset, set->vs_bytes, set->word))
		return 0;
	if (!test_repeats(set->at + set->layout.gs_offset, set->gs_bytes, set->word + 1U))
		return 0;
	return test_repeats(set->at + set->layout.ps_offset, set->ps_bytes, set->word + 2U);
}

/* Reports whether the kernels of every set placed are in place. */
static int
test_all_hold(void)
{
	unsigned index;

	/* Stops at the first that another has overwritten. */
	for (index = 0U; index < test_set_count; index++) {
		if (!test_holds(&test_sets[index]))
			return 0;
	}

	/* All are. */
	return 1;
}

/* Reports whether a range of code repeats one word. */
static int
test_repeats(
	const uint8_t *code,
	uint32_t bytes,
	uint32_t word)
{
	const uint32_t *words;
	uint32_t at;

	/* The first and last words, and every one between. */
	words = (const uint32_t *)(const void *)code;
	for (at = 0U; at < bytes / 4U; at++) {
		if (words[at] != word)
			return 0;
	}

	/* No other word. */
	return 1;
}

/* A scene's pipelines are placed once, without a run, and what follows a kernel ends its thread. */
static void
test_case_scene(
	unsigned graphics_ver,
	uint32_t end)
{
	struct test_set *set;
	const uint32_t *after;
	unsigned index;
	uint32_t window;
	int error;

	/* Places them. */
	test_start(graphics_ver);
	for (index = 0U; index < sizeof(test_scene) / sizeof(test_scene[0]); index++) {
		set = &test_sets[index];
		set->vs_bytes = test_scene[index][0];
		set->gs_bytes = test_scene[index][1];
		set->ps_bytes = test_scene[index][2];
		set->word = 0x1000U * (index + 1U);
		error = test_place(set);
		test_expect(error == 0, "the scene: a pipeline's kernels have a window");
		if (error != 0)
			return;
		test_set_count++;

		/* The instruction after the pixel kernel. */
		after = (const uint32_t *)(const void *)(set->at + set->layout.ps_offset + set->ps_bytes);
		if (end != 0U)
			test_expect(after[2] == end, "the scene: a thread after the last kernel ends");
		test_expect(after[0] != 0xa5a5a5a5U, "the scene: the window is filled after the last kernel");
	}

	/* Each keeps its place for the next draw. */
	for (index = 0U; index < test_set_count; index++) {
		window = test_sets[index].window;
		error = test_place(&test_sets[index]);
		test_expect(error == 0 && test_sets[index].window == window, "the scene: a pipeline keeps its place");
	}
	test_expect(test_all_hold(), "the scene: no kernel lies over another");
	test_expect(test_runs == 0U, "the scene: nothing runs to make room");
}

/* Hundreds of small pipelines are in place together. */
static void
test_case_small(void)
{
	struct test_set *set;
	unsigned index;
	int error;

	/* Eight times as many as a row of 128 KiB windows would hold. */
	test_start(12U);
	for (index = 0U; index < 256U; index++) {
		set = &test_sets[index];
		set->vs_bytes = 1024U;
		set->ps_bytes = 2048U;
		set->word = 0x1000U * (index + 1U);
		error = test_place(set);
		test_expect(error == 0, "small ones: each has a window");
		test_set_count++;
	}
	test_expect(test_all_hold(), "small ones: all are in place");
	test_expect(test_runs == 0U, "small ones: nothing runs to make room");
}

/* When the object is full, the recorded batch runs before it is filled again from its start. */
static void
test_case_refill(void)
{
	struct test_set *set;
	unsigned index;
	int error;

	/* Places sets of a fixed size until one needed a run. */
	test_start(12U);
	for (index = 0U; index < TEST_SETS; index++) {
		set = &test_sets[index];
		set->vs_bytes = 4096U;
		set->ps_bytes = 100000U;
		set->word = 0x1000U * (index + 1U);
		error = test_place(set);
		test_expect(error == 0, "refill: each set has a window");
		test_set_count++;
		if (test_runs != 0U)
			break;
	}

	/* The one that did starts the object's next generation. */
	test_expect(test_runs == 1U, "refill: the batch ran once");
	test_expect(index > 32U, "refill: the object held more than a row of fixed windows would");
	test_expect(test_sets[index].at == (const uint8_t *)test_objects[1].address, "refill: the object is filled from its start");
	test_expect(test_work.window_generation == 2U, "refill: a new generation started");

	/* The first set is placed again, beside it. */
	error = test_place(&test_sets[0]);
	test_expect(error == 0 && test_sets[0].at != test_sets[index].at, "refill: an older set is placed again");
	test_expect(test_all_hold(), "refill: the new generation is in place");
}

/* A batch that fails leaves every kernel as the GPU may still read it. */
static void
test_case_failed_run(void)
{
	struct test_set *set;
	unsigned index;
	int error;

	/* Large sets, until one needs a run, which fails. */
	test_start(12U);
	test_run_answer = EIO;
	error = 0;
	for (index = 0U; index < TEST_SETS; index++) {
		set = &test_sets[index];
		set->ps_bytes = 1000000U;
		set->word = 0x1000U * (index + 1U);
		error = test_place(set);
		if (error != 0)
			break;
		test_set_count++;
	}

	/* That one reports the run, and the ones before it are in place. */
	test_expect(error == EIO && test_runs == 1U, "failed run: the set that needed room reports it");
	test_expect(test_set_count >= 2U, "failed run: large sets were in place together");
	test_expect(test_work.window_generation == 1U, "failed run: no new generation starts");
	test_expect(test_all_hold(), "failed run: the kernels are left");
}

/* A set of the largest size has a window, and one instruction more is refused without touching the object. */
static void
test_case_largest(void)
{
	struct test_set *set;
	int error;

	/* The largest. */
	test_start(12U);
	set = &test_sets[0];
	set->ps_bytes = I915_GFX_INSTRUCTION_BYTES;
	set->word = 0x1000U;
	error = test_place(set);
	test_expect(error == 0, "largest: it has a window");
	test_set_count = 1U;

	/* One more. */
	set = &test_sets[1];
	set->ps_bytes = I915_GFX_INSTRUCTION_BYTES + 16U;
	set->word = 0x2000U;
	error = test_place(set);
	test_expect(error == E2BIG, "largest: a larger one is refused");
	test_expect(test_all_hold() && test_runs == 0U, "largest: the one placed is left");

	/* One that fills the rest of the object to its end, and one more for which there is no room. */
	set->ps_bytes = TEST_REST_BYTES;
	error = test_place(set);
	test_expect(error == 0 && test_runs == 0U, "largest: the rest of the object is used to its end");
	test_set_count = 2U;
	set = &test_sets[2];
	set->ps_bytes = 16U;
	set->word = 0x3000U;
	error = test_place(set);
	test_expect(error == 0 && test_runs == 1U, "largest: one more runs the batch");
}
