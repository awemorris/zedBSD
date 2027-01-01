/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of where the xe Vulkan executor places the kernels of pipelines
 * in a session's kernel object.
 *
 * Runs vk-session.c over the host's memory and a stand-in of the run of a
 * batch.  Kernels of the sizes of a large 3D scene, and hundreds of small
 * ones, lie side by side without a run; a kernel start is aligned; the
 * object is filled again only after the recorded batch has run; and a set
 * larger than one may be is refused.
 *
 * Build and run through tests/xe-kernel-window-host-test.sh.
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vk/vk-session.h"
#include "vk/vk-heap.h"
#include "vk/vk-gen.h"
#include "vk/vk-internal.h"
#include "session.h"

#include <kern/klog.h>
#include <uapi/errno.h>

/* The most sets of kernels a case places, and the largest kernel it copies. */
#define TEST_SETS		1024U
#define TEST_CODE_BYTES		0x200010U

/* A window starts at a page. */
#define TEST_BASE_ALIGN		4096U

/* The pixel kernel whose window takes all that the window of a largest set leaves of the object. */
#define TEST_REST_BYTES		(XE_GFX_INSTRUCTION_BYTES - 5120U)

/* One pipeline: its kernels' sizes, the word its code repeats and where it was placed. */
struct test_set {
	const void *owner;
	uint32_t window;
	uint32_t generation;
	uint32_t vs_bytes;
	uint32_t ps_bytes;
	uint32_t gs_bytes;
	uint32_t word;
	const uint8_t *at;
	struct xe_gfx_kernel_layout layout;
};

/* The sizes of the kernels (vertex, pixel, geometry) of a scene's pipelines, as the compiler makes them. */
static const uint32_t test_scene[][3] = {
	{ 5024U, 188816U, 0U }, { 5024U, 188928U, 0U }, { 4064U, 123136U, 0U }, { 1024U, 110992U, 0U },
	{ 2048U, 88528U, 512U }, { 2048U, 88640U, 0U }, { 37792U, 25680U, 0U }, { 36608U, 1024U, 0U },
};

/* The session the kernels are placed in, and its work. */
static struct xe_device test_device;
static struct xe_session test_gpu;
static struct xe_context test_context;
static struct xe_vk_device test_vk;
static struct xe_vk_gen test_gen;
static struct xe_vk_session test_session;
static struct xe_gfx_session *test_work;

/* The sets placed, how many, and the code they are copied from. */
static struct test_set test_sets[TEST_SETS];
static unsigned test_set_count;
static uint32_t test_code[3][TEST_CODE_BYTES / 4U];

/* The objects made, the batches run, and the failed checks. */
static unsigned test_made;
static unsigned test_runs;
static unsigned test_failures;

static void test_expect(int right, const char *what);
static void test_start(void);
static int test_place(struct test_set *set);
static int test_holds(const struct test_set *set);
static int test_all_hold(void);
static int test_repeats(const uint8_t *code, uint32_t bytes, uint32_t word);
static void test_case_scene(void);
static void test_case_small(void);
static void test_case_refill(void);
static void test_case_largest(void);

/* Runs the cases. */
int
main(void)
{
	/* A generation whose commands are written as given. */
	test_vk.gen = &test_gen;

	/* The scene, then the room's limits. */
	test_case_scene();
	test_case_small();
	test_case_refill();
	test_case_largest();

	/* A failure is the exit status. */
	if (test_failures != 0U) {
		printf("FAIL: %u checks\n", test_failures);
		return 1;
	}

	/* Succeeded: every kernel is where its operations look for it. */
	return 0;
}

/* The driver's log is not read. */
void
kern_logf(
	const char *format,
	...)
{
	(void)format;
}

/* The kernel's zeroed memory. */
void *
kern_calloc(
	size_t count,
	size_t size)
{
	return calloc(count, size);
}

/* Gives it back. */
void
kern_free(
	void *memory)
{
	free(memory);
}

/* The kernel's fill. */
void *
kern_memset(
	void *memory,
	int value,
	size_t bytes)
{
	return memset(memory, value, bytes);
}

/* The kernel's copy. */
void *
kern_memcpy(
	void *to,
	const void *from,
	size_t bytes)
{
	return memcpy(to, from, bytes);
}

/* One thread runs here, so the locks hold nothing back. */
void
mutex_lock(
	struct mutex *lock)
{
	(void)lock;
}

/* The same. */
void
mutex_unlock(
	struct mutex *lock)
{
	(void)lock;
}

/* Makes an object of the session in the host's memory. */
int
drv_xe_user_object_create(
	struct xe_session *owner,
	uint64_t bytes,
	unsigned low,
	unsigned write_combine,
	struct xe_user_object **result)
{
	struct xe_user_object *object;

	(void)owner;
	(void)low;
	(void)write_combine;

	/* The record and its memory. */
	object = calloc(1U, sizeof(*object));
	if (object == NULL)
		return ENOMEM;
	object->address = calloc(1U, (size_t)bytes);
	if (object->address == NULL) {
		free(object);
		return ENOMEM;
	}

	/* An address of its own. */
	test_made++;
	object->bytes = bytes;
	object->gpu_address = 0x1000000U * test_made;

	/* Succeeded: the object can be written. */
	*result = object;
	return 0;
}

/* Gives it back. */
void
drv_xe_user_object_destroy(
	struct xe_user_object *object)
{
	free((void *)object->address);
	free(object);
}

/* Stands in for the run of a batch: the kernels it may use must all be in place still. */
int
drv_xe_gfx_batch_run(
	struct xe_vk_session *owner,
	uint64_t batch_address)
{
	(void)owner;
	(void)batch_address;
	test_runs++;
	test_expect(test_all_hold(), "the kernels are in place while the batch runs");
	return 0;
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

/* Starts an empty session with a submission open. */
static void
test_start(void)
{
	int error;

	/* The session's records. */
	memset(&test_gpu, 0, sizeof(test_gpu));
	memset(&test_context, 0, sizeof(test_context));
	memset(&test_session, 0, sizeof(test_session));
	memset(test_sets, 0, sizeof(test_sets));
	test_gpu.device = &test_device;
	test_gpu.contexts[XE_SESSION_RENDER] = &test_context;
	test_session.gpu = &test_gpu;
	test_session.vk = &test_vk;

	/* Nothing placed and nothing run. */
	test_made = 0U;
	test_set_count = 0U;
	test_runs = 0U;

	/* Its objects, and the submission the operations are recorded into. */
	error = drv_xe_gfx_submit_begin(&test_session);
	test_work = drv_xe_gfx_session_get(&test_session);
	if (error != 0 || test_work == NULL) {
		printf("FAIL: no session\n");
		exit(2);
	}
}

/* Finds or places the kernels of a set, as an operation of its pipeline does, and records that operation. */
static int
test_place(
	struct test_set *set)
{
	struct xe_gfx_op_space space;
	uint64_t base;
	uint32_t at;
	int error;

	/* The code: a word of the set's own, another for each stage. */
	for (at = 0U; at < set->vs_bytes / 4U; at++)
		test_code[0][at] = set->word;
	for (at = 0U; at < set->ps_bytes / 4U; at++)
		test_code[1][at] = set->word + 1U;
	for (at = 0U; at < set->gs_bytes / 4U; at++)
		test_code[2][at] = set->word + 2U;

	/* The place. */
	memset(&space, 0, sizeof(space));
	error = drv_xe_gfx_window(&test_session, test_work, &set->owner, &set->window, &set->generation, test_code[0], set->vs_bytes, test_code[1], set->ps_bytes, test_code[2], set->gs_bytes, &space);
	if (error != 0)
		return error;
	set->at = space.window;
	set->layout = space.kernels;

	/* Both views of it, and the alignments the GPU wants. */
	base = test_work->kernels->gpu_address;
	test_expect(space.instruction_va == base, "the instruction base is the kernel object");
	test_expect((uint64_t)(space.window - (uint8_t *)test_work->kernels->address) == space.window_va - base, "the CPU and the GPU see the window at one place");
	test_expect(space.window_va % TEST_BASE_ALIGN == 0U, "a window starts at a page");
	test_expect(space.kernels.vs_offset % XE_GFX_KERNEL_ALIGN == 0U, "the vertex kernel is aligned");
	test_expect(space.kernels.ps_offset % XE_GFX_KERNEL_ALIGN == 0U, "the pixel kernel is aligned");
	test_expect(space.kernels.gs_offset % XE_GFX_KERNEL_ALIGN == 0U, "the geometry kernel is aligned");
	test_expect(space.window_va + space.kernels.ps_offset + set->ps_bytes <= base + XE_GFX_KERNEL_BYTES, "the pixel kernel ends inside the object");
	test_expect(space.window_va + space.kernels.gs_offset + set->gs_bytes <= base + XE_GFX_KERNEL_BYTES, "the geometry kernel ends inside the object");

	/* The operation waits in the batch. */
	test_work->ops_pending++;
	return 0;
}

/* Reports whether a set's kernels are still where the set was placed. */
static int
test_holds(
	const struct test_set *set)
{
	/* A set of an older generation is not looked for. */
	if (set->generation != test_work->window_generation)
		return 1;

	/* Each stage's code. */
	if (!test_repeats(set->at + set->layout.vs_offset, set->vs_bytes, set->word))
		return 0;
	if (!test_repeats(set->at + set->layout.ps_offset, set->ps_bytes, set->word + 1U))
		return 0;
	return test_repeats(set->at + set->layout.gs_offset, set->gs_bytes, set->word + 2U);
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

/* A scene's pipelines are placed once, without a run. */
static void
test_case_scene(void)
{
	struct test_set *set;
	unsigned index;
	uint32_t window;
	int error;

	/* Places them. */
	test_start();
	for (index = 0U; index < sizeof(test_scene) / sizeof(test_scene[0]); index++) {
		set = &test_sets[index];
		set->vs_bytes = test_scene[index][0];
		set->ps_bytes = test_scene[index][1];
		set->gs_bytes = test_scene[index][2];
		set->word = 0x1000U * (index + 1U);
		error = test_place(set);
		test_expect(error == 0, "the scene: a pipeline's kernels have a window");
		if (error != 0)
			break;
		test_set_count++;
	}

	/* Each keeps its place for the next draw. */
	for (index = 0U; index < test_set_count; index++) {
		window = test_sets[index].window;
		error = test_place(&test_sets[index]);
		test_expect(error == 0 && test_sets[index].window == window, "the scene: a pipeline keeps its place");
	}
	test_expect(test_all_hold(), "the scene: no kernel lies over another");
	test_expect(test_runs == 0U, "the scene: nothing runs to make room");
	drv_xe_gfx_session_close(&test_session);
}

/* Hundreds of small pipelines are in place together. */
static void
test_case_small(void)
{
	struct test_set *set;
	unsigned index;
	int error;

	/* Eight times as many as a row of 128 KiB windows would hold. */
	test_start();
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
	drv_xe_gfx_session_close(&test_session);
}

/* When the object is full, the recorded batch runs before it is filled again from its start. */
static void
test_case_refill(void)
{
	struct test_set *set;
	unsigned index;
	int error;

	/* Places sets of a fixed size until one needed a run. */
	test_start();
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
	test_expect(test_sets[index].at == (const uint8_t *)test_work->kernels->address, "refill: the object is filled from its start");
	test_expect(test_work->window_generation == 2U, "refill: a new generation started");

	/* The first set is placed again, beside it. */
	error = test_place(&test_sets[0]);
	test_expect(error == 0 && test_sets[0].at != test_sets[index].at, "refill: an older set is placed again");
	test_expect(test_all_hold(), "refill: the new generation is in place");
	drv_xe_gfx_session_close(&test_session);
}

/* A set of the largest size has a window, and one instruction more is refused without touching the object. */
static void
test_case_largest(void)
{
	struct test_set *set;
	int error;

	/* The largest. */
	test_start();
	set = &test_sets[0];
	set->ps_bytes = XE_GFX_INSTRUCTION_BYTES;
	set->word = 0x1000U;
	error = test_place(set);
	test_expect(error == 0, "largest: it has a window");
	test_set_count = 1U;

	/* One more. */
	set = &test_sets[1];
	set->ps_bytes = XE_GFX_INSTRUCTION_BYTES + 16U;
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
	drv_xe_gfx_session_close(&test_session);
}
