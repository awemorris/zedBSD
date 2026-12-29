/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host check of the i915 native compute submission time cap
 * (src/drivers/gpu/i915/vk/vk-native.c): once cumulative native dispatch
 * time within one submission reaches the 2000 ms cap, subsequent native
 * dispatches do not start and fail with ETIMEDOUT, matching a hang.
 */

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "drivers/gpu/i915/compiler/compiler.h"
#include "drivers/gpu/i915/i915.h"
#include "drivers/gpu/i915/perf.h"
#include "drivers/gpu/i915/session.h"
#include "drivers/gpu/i915/vk/vk-compute.h"
#include "drivers/gpu/i915/vk/vk-draw.h"
#include "drivers/gpu/i915/vk/vk-gfx.h"
#include "drivers/gpu/i915/vk/vk-heap.h"
#include "drivers/gpu/i915/vk/vk-internal.h"
#include "drivers/gpu/i915/vk/vk-native.h"
#include "drivers/gpu/i915/vk/vk-object.h"
#include "drivers/gpu/i915/vk/vk-reply.h"
#include <uapi/errno.h>
#include <uapi/gpu-native.h>

/* Nanoseconds per millisecond for mock clock advancement. */
#define NS_PER_MS		1000000ULL

/* Count of checks run and failed. */
static int g_checks;
static int g_failures;

/* Mock monotonic clock and native flush accounting. */
static uint64_t g_now_ns;
static uint64_t g_step_ns;
static unsigned g_native_flushes;

/* Static stand-in session buffers used by the draw stubs. */
static struct i915_gfx_session g_work;
static uint32_t g_batch_words[4096];
static uint8_t g_slot_bytes[I915_GFX_SLOT_BYTES];
static uint8_t g_window_bytes[I915_GFX_INSTRUCTION_BYTES];

static void check_cond(const char *name, int ok);
static void init_fixture(struct i915_device *i915, struct i915_render_device *vk, struct i915_session *gpu_sess, struct i915_render_session *sess, struct i915_shader_binary *bin, struct i915_gfx_pipeline *pipe, struct i915_gfx_draw_state *state, struct i915_gfx_op *op, uint8_t push[64]);
static void test_submit_budget_cap(void);
static void test_within_budget_succeeds(void);

/* Allocates host memory for kernel code under test. */
void *
kern_malloc(
	size_t bytes)
{
	return malloc(bytes);
}

/* Allocates zeroed host memory for kernel code under test. */
void *
kern_calloc(
	size_t count,
	size_t bytes)
{
	return calloc(count, bytes);
}

/* Releases host memory for kernel code under test. */
void
kern_free(
	void *ptr)
{
	free(ptr);
}

/* Copies bytes for kernel code under test. */
void *
kern_memcpy(
	void *dst,
	const void *src,
	size_t bytes)
{
	return memcpy(dst, src, bytes);
}

/* Fills bytes for kernel code under test. */
void *
kern_memset(
	void *dst,
	int value,
	size_t bytes)
{
	return memset(dst, value, bytes);
}

/* Discards kernel log lines during the host check. */
void
kern_logf(
	const char *fmt,
	...)
{
	va_list ap;

	va_start(ap, fmt);
	va_end(ap);
}

/* Returns the deterministic mock monotonic clock in nanoseconds. */
uint64_t
drv_i915_perf_now(void)
{
	return g_now_ns;
}

/* Stubs object insertion (unused by execute checks). */
int
drv_i915_object_insert(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle identity,
	void *value)
{
	(void)session;
	(void)kind;
	(void)identity;
	(void)value;
	return 0;
}

/* Stubs object lookup (unused by execute checks). */
void *
drv_i915_object_lookup(
	struct i915_render_session *session,
	enum i915_vk_object_kind kind,
	i915_vk_handle identity)
{
	(void)session;
	(void)kind;
	(void)identity;
	return NULL;
}

/* Stubs VkResult errno mapping. */
uint32_t
drv_i915_gfx_result(
	int error)
{
	if (error == 0)
		return 0U;
	if (error == ENOMEM)
		return (uint32_t)-1;
	if (error == ENOSPC)
		return (uint32_t)-2;
	if (error == ENOTSUP)
		return (uint32_t)-8;
	return (uint32_t)-3;
}

/* Stubs pipeline cleanup. */
void
drv_i915_gfx_pipeline_release(
	struct i915_gfx_pipeline *pipeline)
{
	(void)pipeline;
}

/* Stubs device memory virtual address lookup. */
uint64_t
drv_i915_gfx_memory_va(
	struct i915_gfx_memory *memory,
	uint64_t offset)
{
	(void)memory;
	(void)offset;
	return 0U;
}

/* Frees a compiled shader binary's storage. */
void
drv_i915_shader_binary_free(
	struct i915_shader_binary *binary)
{
	if (binary == NULL)
		return;
	free(binary->code);
	free(binary);
}

/* Returns the static stand-in gfx session record. */
struct i915_gfx_session *
drv_i915_gfx_session_get(
	struct i915_render_session *session)
{
	(void)session;
	return &g_work;
}

/* Accepts scratch reservation requests. */
int
drv_i915_gfx_scratch(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	struct i915_gfx_kernels *kernels)
{
	(void)session;
	(void)work;
	(void)kernels;
	return 0;
}

/* Advances the mock clock on every native compute batch flush. */
int
drv_i915_gfx_flush(
	struct i915_render_session *session,
	struct i915_gfx_session *work)
{
	(void)session;
	if (work->native_batch != 0) {
		work->native_batch = 0;
		g_native_flushes++;
		g_now_ns += g_step_ns;
	}
	work->ops_pending = 0U;
	work->cursor.count = 0U;
	return 0;
}

/* Supplies the static instruction window and slot buffers. */
int
drv_i915_gfx_window(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	const void **owner,
	uint32_t *window,
	uint32_t *generation,
	const uint32_t *vs_code,
	uint32_t vs_bytes,
	const uint32_t *gs_code,
	uint32_t gs_bytes,
	const uint32_t *ps_code,
	uint32_t ps_bytes,
	struct i915_gfx_op_space *space)
{
	(void)session;
	(void)work;
	(void)owner;
	(void)window;
	(void)generation;
	(void)vs_code;
	(void)vs_bytes;
	(void)gs_code;
	(void)gs_bytes;
	(void)ps_code;
	(void)ps_bytes;
	memset(space, 0, sizeof(*space));
	space->window = g_window_bytes;
	space->window_va = 0x10000000ULL;
	space->slot = g_slot_bytes;
	space->slot_va = 0x20000000ULL;
	space->batch = &g_work.cursor;
	return 0;
}

/* Prepares one batch slot for a native dispatch. */
int
drv_i915_gfx_op_begin(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	struct i915_gfx_op_space *space)
{
	(void)session;
	work->ops_pending++;
	space->slot = g_slot_bytes;
	space->slot_va = 0x20000000ULL;
	space->batch = &work->cursor;
	return 0;
}

/* Finishes recording one batch slot. */
int
drv_i915_gfx_op_end(
	struct i915_render_session *session,
	struct i915_gfx_session *work,
	int error)
{
	(void)session;
	(void)work;
	return error;
}

/* Fills thread counts and active channel mask for a workgroup. */
void
drv_i915_gfx_thread_ids(
	const uint32_t local_size[3],
	uint32_t *table,
	uint32_t *threads,
	uint32_t *right_mask)
{
	uint32_t total;

	(void)table;
	total = local_size[0] * local_size[1] * local_size[2];
	*threads = (total + 7U) / 8U;
	*right_mask = 0xffU;
}

/* Returns an uncached MOCS index for Gen12. */
uint32_t
drv_i915_gfx_mocs_uncached(
	uint32_t graphics_ver)
{
	(void)graphics_ver;
	return 0U;
}

/* Stubs compute interface descriptor slot writing. */
int
drv_i915_gfx_dispatch_write_group(
	uint8_t *slot,
	uint64_t slot_va,
	const struct i915_gfx_draw_state *state,
	const struct i915_gfx_group *group,
	const struct i915_gfx_grid *grid,
	uint32_t graphics_ver)
{
	(void)slot;
	(void)slot_va;
	(void)state;
	(void)group;
	(void)grid;
	(void)graphics_ver;
	return 0;
}

/* Stubs compute GPGPU_WALKER batch emission. */
void
drv_i915_gfx_dispatch_build_group(
	struct i915_gfx_batch *batch,
	const struct i915_gfx_op_space *space,
	const struct i915_gfx_pipeline *pipeline,
	const struct i915_gfx_group *group,
	const struct i915_gfx_kernels *kernels,
	const struct i915_gfx_grid *grid,
	uint32_t dss_count,
	uint32_t mocs)
{
	(void)batch;
	(void)space;
	(void)pipeline;
	(void)group;
	(void)kernels;
	(void)grid;
	(void)dss_count;
	(void)mocs;
}

/* Reports one Gen12 dual-subslice. */
uint32_t
drv_i915_gfx_dss_count(
	const struct i915_render_session *session)
{
	(void)session;
	return 1U;
}

/* Records one assertion outcome. */
static void
check_cond(
	const char *name,
	int ok)
{
	g_checks++;

	/* Prints failures immediately for diagnostics. */
	if (!ok) {
		printf("FAIL %s\n", name);
		g_failures++;
	} else {
		printf("PASS %s\n", name);
	}
}

/* Initializes a minimal Gen12 native pipeline and dispatch fixture. */
static void
init_fixture(
	struct i915_device *i915,
	struct i915_render_device *vk,
	struct i915_session *gpu_sess,
	struct i915_render_session *sess,
	struct i915_shader_binary *bin,
	struct i915_gfx_pipeline *pipe,
	struct i915_gfx_draw_state *state,
	struct i915_gfx_op *op,
	uint8_t push[64])
{
	static uint32_t dummy_code[4];

	memset(i915, 0, sizeof(*i915));
	memset(vk, 0, sizeof(*vk));
	memset(gpu_sess, 0, sizeof(*gpu_sess));
	memset(sess, 0, sizeof(*sess));
	memset(bin, 0, sizeof(*bin));
	memset(pipe, 0, sizeof(*pipe));
	memset(state, 0, sizeof(*state));
	memset(op, 0, sizeof(*op));
	memset(push, 0, 64U);
	memset(&g_work, 0, sizeof(g_work));

	i915->gt.graphics_ver = 12U;
	vk->i915 = i915;
	sess->vk = vk;
	sess->gpu = gpu_sess;
	sess->gfx = &g_work;

	g_work.cursor.cmds = g_batch_words;
	g_work.cursor.capacity = 4096U;
	g_work.cursor.graphics_ver = 12U;

	bin->code = dummy_code;
	bin->code_bytes = sizeof(dummy_code);
	bin->stage = DRV_GPU_STAGE_COMPUTE;
	bin->simd = 8U;
	bin->cross_thread_regs = 2U;
	bin->per_thread_regs = 4U;

	pipe->bind_point = VK_PIPELINE_BIND_POINT_COMPUTE;
	pipe->cs_binary = bin;
	pipe->kernels_ready = 1;
	pipe->native.present = 1U;
	pipe->native.push_bytes = 64U;

	state->compute_pipeline = pipe;

	op->kind = I915_GFX_OP_DISPATCH_NATIVE;
	op->u.native.record.local_size[0] = 8U;
	op->u.native.record.local_size[1] = 1U;
	op->u.native.record.local_size[2] = 1U;
	op->u.native.record.groups[0] = 1U;
	op->u.native.record.groups[1] = 1U;
	op->u.native.record.groups[2] = 1U;
	op->u.native.push = push;
	op->u.native.push_bytes = 64U;
}

/* Verifies a submission stops starting native dispatches once cumulative time reaches 2000 ms. */
static void
test_submit_budget_cap(void)
{
	struct i915_device i915;
	struct i915_render_device vk;
	struct i915_session gpu_sess;
	struct i915_render_session sess;
	struct i915_shader_binary bin;
	struct i915_gfx_pipeline pipe;
	struct i915_gfx_draw_state state;
	struct i915_gfx_op op;
	uint8_t push[64];
	int err1;
	int err2;
	int err3;
	int err4;

	init_fixture(&i915, &vk, &gpu_sess, &sess, &bin, &pipe, &state, &op, push);
	g_now_ns = 1000ULL * NS_PER_MS;
	g_step_ns = 1100ULL * NS_PER_MS;
	g_native_flushes = 0U;

	/* First two dispatches take 2200 ms total; third and fourth must be refused without starting. */
	err1 = drv_i915_native_execute(&sess, &state, &op);
	err2 = drv_i915_native_execute(&sess, &state, &op);
	err3 = drv_i915_native_execute(&sess, &state, &op);
	err4 = drv_i915_native_execute(&sess, &state, &op);

	check_cond("budget_cap_first_dispatch_runs", err1 == 0);
	check_cond("budget_cap_second_dispatch_runs", err2 == 0);
	check_cond("budget_cap_third_dispatch_refused_timedout", err3 == ETIMEDOUT);
	check_cond("budget_cap_fourth_dispatch_refused_timedout", err4 == ETIMEDOUT);
	check_cond("budget_cap_no_dispatch_started_past_limit", g_native_flushes == 2U);
}

/* Verifies dispatches whose cumulative time stays below 2000 ms all run. */
static void
test_within_budget_succeeds(void)
{
	struct i915_device i915;
	struct i915_render_device vk;
	struct i915_session gpu_sess;
	struct i915_render_session sess;
	struct i915_shader_binary bin;
	struct i915_gfx_pipeline pipe;
	struct i915_gfx_draw_state state;
	struct i915_gfx_op op;
	uint8_t push[64];
	int err1;
	int err2;
	int err3;

	init_fixture(&i915, &vk, &gpu_sess, &sess, &bin, &pipe, &state, &op, push);
	g_now_ns = 5000ULL * NS_PER_MS;
	g_step_ns = 500ULL * NS_PER_MS;
	g_native_flushes = 0U;

	/* Three dispatches taking 500 ms each stay below 2000 ms (1500 ms total). */
	err1 = drv_i915_native_execute(&sess, &state, &op);
	err2 = drv_i915_native_execute(&sess, &state, &op);
	err3 = drv_i915_native_execute(&sess, &state, &op);

	check_cond("within_budget_all_three_succeed", err1 == 0 && err2 == 0 && err3 == 0);
	check_cond("within_budget_three_flushes", g_native_flushes == 3U);
}

/* Runs the i915 native submission budget host checks. */
int
main(void)
{
	test_submit_budget_cap();
	test_within_budget_succeeds();

	printf("i915-native-submit-budget-host-test: %d passed, %d failed\n", g_checks - g_failures, g_failures);
	if (g_failures != 0)
		return 1;
	return 0;
}
