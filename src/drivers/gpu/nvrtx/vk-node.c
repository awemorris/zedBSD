/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the node gives the Vulkan executor: the storage of its memory (a blob's
 * VRAM, mapped in the session's space: the work space, or with
 * nvrtx.spaces=1 the session's own), the executor's own GPU memory, and the
 * running of its push buffers on the session's channel.
 *
 * The executor runs under the session's exec_lock and the node's lock,
 * and so do these, except nvrtx_vk_node_blob_attach(), which the node
 * calls from a blob's creation and which takes both itself, and
 * nvrtx_vk_node_run_wait(), which the renderer's completer calls without
 * them; nvrtx_vk_gpu_wait() lets the node's lock go while it waits, and,
 * when each session has a space of its own, so does the wait before a
 * memory's or a run's storage is given back.  Every run is mapped once in
 * the session's space: the VA it gets lives as long as the run.
 *
 * A push buffer is put on the session's channel (its own, or the shared
 * work channel) without waiting for it: the session keeps its newest run's
 * fence, and whatever needs the GPU done with the session's work first (a
 * run of memory given back, a copy by the CPU, vkQueueWaitIdle) waits for
 * it.  A run may take NVRTX_NODE_RUN_US
 * from its submission (or from the recovery's last stop); one that takes
 * longer wakes the recovery, which stops the channel holding the GPU up,
 * and a run whose channel is stopped loses the session's runs.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <drivers/kapi/pmem.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-node.h"
#include "drivers/gpu/nvrtx/nvrtx-nvdec.h"
#include "drivers/gpu/nvrtx/vk/nvrtx-vk.h"

/* How long each wait past a run's time lasts while the recovery looks for what holds the GPU up. */
#define VK_NODE_LATE_SLICE_US		50000U

/*
 * The most a session's frees wait, all together, for the recovery to stop
 * its channel: shorter than the core's wait for a session's stop.
 */
#define VK_NODE_STOP_WAIT_US		8000000U

/*
 * How long before a run is expected to end (as the session's last run
 * took) a wait starts to look at the fence without sleeping.
 */
#define VK_NODE_SPIN_EARLY_US		1500U

/*
 * The executor's own runs are on this boundary (the page tables' big page).
 *
 * Value referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/mmu/vmmtu102.c (tu102_vmm, the
 * 16-bit page).
 */
#define VK_NODE_RUN_ALIGN		0x10000ULL

/*
 * The 3D engine's pending interrupt, trap and GPC exception registers, read
 * after a run (once a millisecond at most) to tell a run the engine trapped
 * in without stopping the channel; the first few such runs are told.
 *
 * Values referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/engine/gr/gf100.c (gf100_gr_intr 0x400100,
 * gf100_gr_trap_intr 0x400108 and 0x400118).
 */
#define VK_NODE_GR_INTR			0x400100U
#define VK_NODE_GR_TRAP			0x400108U
#define VK_NODE_GR_GPC_EXCEPTION	0x400118U
#define VK_NODE_GR_TOLD_MAX		4U
#define VK_NODE_GR_CHECK_US		1000U

/*
 * One run of the executor's own GPU memory: the VRAM, or the coherent
 * system memory when system is set, and where the work channel reads it.
 */
struct vk_node_run {
	struct nvrtx_bo bo;
	struct nvrtx_buffer pages;
	bool system;
	uint64_t va;
};

static uint8_t *vk_node_backing_view(struct nvrtx_node *node, const struct nvrtx_backing *backing);
static void vk_node_backing_drop(struct nvrtx_node *node, struct nvrtx_backing *backing);
static struct nvrtx_space *vk_node_space(struct nvrtx_session *session);
static int vk_node_free_idle(struct nvrtx_session *session);
static void vk_node_stop_wait(struct nvrtx_session *session);
static int vk_node_unmap(struct nvrtx_session *session, uint64_t va, uint64_t bytes);
static int vk_node_map_system(struct nvrtx_node *node, struct nvrtx_space *space, const struct nvrtx_backing *backing, uint64_t *va);
static int vk_node_wait(struct nvrtx_session *session, uint32_t fence, uint64_t submitted_us, uint64_t *waited_us);
static bool vk_node_passed(struct nvrtx_session *session, uint32_t fence);
static bool vk_node_lost(struct nvrtx_session *session);
static bool vk_node_quiet(struct nvrtx_session *session);
static void vk_node_gr_check(struct nvrtx_node *node);

/*
 * Attaches a new blob's VRAM to the VkDeviceMemory its blob_id names: maps
 * it for the work channel and gives the memory a reference to the backing.
 * Called by the blob's creation before the blob is published.
 *
 * Returns EINVAL when the session's executor has no such memory (the
 * mapping is then undone), ENODEV without the work channel, or EBUSY when a
 * mapping could not be undone: the backing's storage is then never given
 * back.
 */
int
nvrtx_vk_node_blob_attach(
	struct nvrtx_node *node,
	struct nvrtx_session *session,
	uint64_t blob_id,
	struct nvrtx_backing *backing,
	uint64_t bytes)
{
	struct nvrtx_space *space;
	uint8_t *cpu;
	uint64_t va;
	int unmapped;
	int error;

	/* A session with a space of its own maps nothing before it has one. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;

	/* Maps the run for the session's channel: its VRAM, or its RAM's pages. */
	if (backing->system != 0)
		error = vk_node_map_system(node, space, backing, &va);
	else
		error = nvrtx_space_map_vram(node->gpu, space, backing->bo.vram, backing->bo.size, NVRTX_SPACE_WRITE, &va);
	if (error != 0)
		return error;

	/* The memory takes its reference holding the session's executor and the node's lock, as everything the executor holds. */
	cpu = vk_node_backing_view(node, backing);

	/* Takes the session's executor, then the node's lock. */
	mutex_lock(&session->exec_lock);
	mutex_lock(&node->lock);

	error = nvrtx_vk_memory_attach(session->vk, blob_id, bytes, cpu, va, backing);
	if (error == 0)
		backing->refs++;

	mutex_unlock(&node->lock);
	mutex_unlock(&session->exec_lock);

	/* A blob no memory takes keeps no mapping; one that stays mapped keeps its storage. */
	if (error != 0) {
		unmapped = nvrtx_space_unmap(node->gpu, space, va, nvrtx_node_backing_size(backing));
		if (unmapped != 0)
			return EBUSY;
		return error;
	}

	/* Succeeded: the memory's buffers and images reach the blob's VRAM. */
	return 0;
}

/*
 * Gives back a VkDeviceMemory's storage: unmaps its run from the work
 * channel and lets the memory's reference to the backing go.  The caller
 * (the executor) holds the node's lock.
 */
void
nvrtx_vk_memory_detach(
	void *owner,
	void *backing,
	uint64_t va,
	uint64_t bytes)
{
	struct nvrtx_session *session;
	struct nvrtx_backing *held;
	bool quiet;
	int error;

	UNUSED_PARAMETER(bytes);

	session = owner;
	held = backing;

	/* Runs that may read it keep the mapping and the reference for good when they do not end (unless their channel was freed). */
	error = vk_node_free_idle(session);
	quiet = vk_node_quiet(session);
	if (error != 0 && !quiet) {
		nvrtx_stage_mark("executor: a memory's run at %llx stays, its work did not end", (unsigned long long)va);
		return;
	}

	/* The session's channel no longer reads the run (its runs have ended); a run that stays mapped keeps the reference for good. */
	error = vk_node_unmap(session, va, nvrtx_node_backing_size(held));
	if (error != 0) {
		nvrtx_stage_mark("executor: a memory's run at %llx stayed mapped (%d)", (unsigned long long)va, error);
		return;
	}

	/* The memory's reference goes; the last one gives the VRAM back. */
	vk_node_backing_drop(session->node, held);
}

/*
 * Gives a part of a memory's storage a memory kind: its VRAM pages written
 * again at the same addresses with the kind.  The caller holds the node's
 * lock.  Returns EINVAL for a part outside the backing, or the remap's
 * error.
 */
int
nvrtx_vk_memory_kind(
	void *owner,
	void *backing,
	uint64_t offset,
	uint64_t va,
	uint64_t bytes,
	uint32_t kind)
{
	struct nvrtx_session *session;
	struct nvrtx_backing *held;
	struct nvrtx_space *space;
	int error;

	session = owner;
	held = backing;

	/* A part of the backing's VRAM (RAM has no kinds). */
	if (held->system != 0)
		return EINVAL;
	if (offset > held->bo.size || bytes > held->bo.size - offset)
		return EINVAL;

	/* Its pages again, of the kind, in the session's space. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;
	error = nvrtx_space_remap_vram(session->node->gpu, space, va, held->bo.vram + offset, bytes, kind);
	if (error != 0)
		return error;

	/* Succeeded: the part is of the kind. */
	return 0;
}

/*
 * Notes the shape of an image bound to a memory's storage (block linear or
 * not, its row pitch, size and offset): the first one bound is the shape
 * an export must describe, and an exported image's description is the
 * shape every image bound later must have.  The caller holds the node's
 * lock.  Returns EINVAL for an image of another shape than the described
 * one.
 */
int
nvrtx_vk_memory_bind_image(
	void *backing,
	bool tiled,
	uint32_t pitch,
	uint32_t width,
	uint32_t height,
	uint64_t offset)
{
	struct nvrtx_backing *held;
	int described_tiled;

	held = backing;

	/* No image is laid out in a system backing. */
	if (held->system != 0)
		return EINVAL;

	/* An exported image's readers lay it out as described. */
	if (held->described) {
		described_tiled = 0;
		if (held->image.tiling == GPU_IMAGE_NV_BLOCK_LINEAR)
			described_tiled = 1;
		if ((int)tiled != described_tiled)
			return EINVAL;
		if (pitch != held->image.stride || width != held->image.width || height != held->image.height)
			return EINVAL;
		if (offset != held->image.offset)
			return EINVAL;
	}

	/* The first image bound is the shape the storage has. */
	if (!held->bound) {
		held->bound = 1;
		held->bound_tiled = (int)tiled;
		held->bound_pitch = pitch;
		held->bound_width = width;
		held->bound_height = height;
		held->bound_offset = offset;
	}

	/* Succeeded: the image reads the storage as it is laid out. */
	return 0;
}

/*
 * Takes a blob of the session's as an imported VkDeviceMemory's storage:
 * maps it for the work channel and holds its backing.  The caller holds
 * the node's lock.
 *
 * Returns ENOENT for a resource the session has no blob for, EINVAL for
 * one smaller than the memory.
 */
int
nvrtx_vk_memory_import(
	void *owner,
	uint32_t resource_id,
	uint64_t bytes,
	uint8_t **cpu,
	uint64_t *va,
	void **backing)
{
	struct nvrtx_session *session;
	struct nvrtx_resource *resource;
	struct nvrtx_backing *held;
	struct nvrtx_space *space;
	int error;

	session = owner;

	/* Finds the number among the session's blobs. */
	for (resource = session->blobs; resource != NULL; resource = resource->next_blob) {
		if (resource->resource_id == resource_id)
			break;
	}

	/* A VRAM blob of the session's (not one only the CPU touches) that holds the whole memory. */
	if (resource == NULL)
		return ENOENT;
	if (resource->kind != NVRTX_RESOURCE_BLOB)
		return EINVAL;
	held = resource->backing;
	if (held->system != 0)
		return EINVAL;
	if (held->bo.size < bytes)
		return EINVAL;

	/* Maps the run for the session's channel; a map that could not be undone holds the backing for good. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;
	error = nvrtx_space_map_vram(session->node->gpu, space, held->bo.vram, held->bo.size, NVRTX_SPACE_WRITE, va);
	if (error == EBUSY)
		held->refs++;
	if (error != 0)
		return error;

	/* The memory holds the backing while it lives. */
	held->refs++;
	*cpu = vk_node_backing_view(session->node, held);
	*backing = held;

	/* Succeeded: the memory reaches the blob's VRAM. */
	return 0;
}

/*
 * Allocates a run of the executor's own GPU memory: zeroed VRAM the CPU
 * writes through its window and the work channel reads at *va.
 */
int
nvrtx_vk_gpu_alloc(
	void *owner,
	uint64_t bytes,
	void **token,
	uint8_t **cpu,
	uint64_t *va)
{
	struct nvrtx_session *session;
	struct vk_node_run *run;
	struct nvrtx_space *space;
	int error;

	session = owner;

	/* The space the run is read in, before anything is taken for it. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;

	/* The record. */
	run = kern_calloc(1U, sizeof(*run));
	if (run == NULL)
		return ENOMEM;

	/* The VRAM, in the CPU's window. */
	error = nvrtx_bo_alloc(session->node->gpu, bytes, VK_NODE_RUN_ALIGN, &run->bo);
	if (error == 0)
		error = nvrtx_bo_map(session->node->gpu, &run->bo);
	if (error != 0) {
		nvrtx_bo_free(session->node->gpu, &run->bo);
		kern_free(run);
		return error;
	}

	/* Cleared before anything reads it; VRAM the copy engine may still write is not given back. */
	error = nvrtx_bo_clear(session->node->gpu, &run->bo);
	if (error != 0) {
		if (error != EBUSY)
			nvrtx_bo_free(session->node->gpu, &run->bo);
		kern_free(run);
		return error;
	}

	/* And in the session's space; VRAM that may stay mapped there is not given back. */
	error = nvrtx_space_map_vram(session->node->gpu, space, run->bo.vram, run->bo.size, NVRTX_SPACE_WRITE, &run->va);
	if (error != 0) {
		if (error != EBUSY)
			nvrtx_bo_free(session->node->gpu, &run->bo);
		kern_free(run);
		return error;
	}

	/* Succeeded: the run is the executor's. */
	*token = run;
	*cpu = (uint8_t *)(uintptr_t)nvrtx_bo_cpu(session->node->gpu, &run->bo);
	*va = run->va;
	return 0;
}

/*
 * Allocates a run of the executor's own GPU memory in coherent system
 * memory: the CPU writes it through its cache, without the window's
 * uncached writes, and the work channel reads it at *va (the push
 * buffers, constants and tables the CPU writes for every submission).
 */
int
nvrtx_vk_gpu_alloc_system(
	void *owner,
	uint64_t bytes,
	void **token,
	uint8_t **cpu,
	uint64_t *va)
{
	struct nvrtx_session *session;
	struct vk_node_run *run;
	struct nvrtx_space *space;
	uint64_t *pages;
	size_t count;
	size_t index;
	int error;

	session = owner;
	count = (size_t)((bytes + NVRTX_GSP_PAGE_SIZE - 1U) / NVRTX_GSP_PAGE_SIZE);

	/* The space the run is read in, before anything is taken for it. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;

	/* The record and the list of its pages. */
	run = kern_calloc(1U, sizeof(*run));
	if (run == NULL)
		return ENOMEM;
	pages = kern_malloc(count * sizeof(*pages));
	if (pages == NULL) {
		kern_free(run);
		return ENOMEM;
	}

	/* The memory, page by page in the session's space; pages that may stay mapped there are not given back. */
	error = nvrtx_buffer_alloc(session->node->gpu, count * NVRTX_GSP_PAGE_SIZE, &run->pages);
	if (error == 0) {
		for (index = 0U; index < count; index++)
			pages[index] = run->pages.dma.device_address + (uint64_t)index * NVRTX_GSP_PAGE_SIZE;
		error = nvrtx_space_map_system(session->node->gpu, space, pages, count, NVRTX_SPACE_WRITE, &run->va);
		if (error != 0 && error != EBUSY)
			nvrtx_buffer_free(session->node->gpu, &run->pages);
	}
	kern_free(pages);
	if (error != 0) {
		kern_free(run);
		return error;
	}

	/* Succeeded: the run is the executor's. */
	run->system = true;
	*token = run;
	*cpu = (uint8_t *)run->pages.dma.address;
	*va = run->va;
	return 0;
}

/*
 * Frees a run of the executor's own GPU memory once the session's runs,
 * which may read it, have ended; when they do not end, it is kept for good.
 */
void
nvrtx_vk_gpu_free(
	void *owner,
	void *token)
{
	struct nvrtx_session *session;
	struct vk_node_run *run;
	bool quiet;
	int error;

	session = owner;
	run = token;

	/* Nothing to free. */
	if (run == NULL)
		return;

	/* Runs that may read it keep it when they do not end (unless their channel was freed). */
	error = vk_node_free_idle(session);
	quiet = vk_node_quiet(session);
	if (error != 0 && !quiet) {
		nvrtx_stage_mark("executor: an executor run at %llx stays, its work did not end", (unsigned long long)run->va);
		return;
	}

	/* Unmaps it; a run that stays mapped keeps its memory, so nothing else is mapped over it. */
	if (run->system) {
		error = vk_node_unmap(session, run->va, run->pages.dma.size);
	} else {
		error = vk_node_unmap(session, run->va, run->bo.size);
	}
	if (error != 0) {
		nvrtx_stage_mark("executor: an executor run at %llx stayed mapped (%d)", (unsigned long long)run->va, error);
		kern_free(run);
		return;
	}

	/* The memory and the record. */
	if (run->system) {
		nvrtx_buffer_free(session->node->gpu, &run->pages);
	} else {
		nvrtx_bo_free(session->node->gpu, &run->bo);
	}
	kern_free(run);
}

/*
 * Puts a push buffer on the session's channel with the driver's fence after
 * it, without waiting for it; the session's newest run is this one from now
 * on.  Returns 0, EIO once the session's runs are lost, ENODEV for a
 * session without its channel, or the submission's error.
 */
int
nvrtx_vk_gpu_submit(
	void *owner,
	uint64_t va,
	uint32_t bytes,
	struct nvrtx_vk_ticket *ticket)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	uint64_t submitted;
	uint64_t before;
	uint64_t after;
	uint32_t fence;
	bool lost;
	int error;

	session = owner;
	node = session->node;
	ticket->fence = 0U;
	ticket->submitted_us = 0U;

	/* A session whose run did not end, or whose channel the recovery lost, puts nothing more on the GPU. */
	lost = vk_node_lost(session);
	if (lost)
		return EIO;

	/* The renderer gives the session its channel before its first frame runs. */
	if (session->channel == NULL)
		return ENODEV;

	/* Puts the push buffer on the session's channel's ring with the driver's fence after it. */
	submitted = nvrtx_now_us();
	before = __atomic_load_n(&node->gpu->submissions, __ATOMIC_SEQ_CST);
	error = nvrtx_work_channel_submit(node->gpu, session->channel, va, bytes, &fence);
	after = __atomic_load_n(&node->gpu->submissions, __ATOMIC_SEQ_CST);
	if (error != 0) {
		nvrtx_stage_mark("executor fail: a push buffer was not submitted (%d)", error);
		return error;
	}

	/*
	 * The GPU's submissions since the session's last one were the session's
	 * alone while the count moved by this one only; any other ends the
	 * quiet stretch (nvrtx_vk_gpu_quiet()).
	 */
	if (before != session->quiet_mark || after != before + 1U)
		session->quiet_epoch++;
	session->quiet_mark = after;

	/* Counts the run and its push buffer's bytes, and for the session's job's outcome. */
	if (session->vk != NULL)
		session->vk->gpu_sends++;
	nvrtx_node_count(node, &node->counts.runs, 1U);
	nvrtx_node_count(node, &node->counts.push_bytes, bytes);

	/* Succeeded: the run is the session's newest. */
	session->run_fence = fence;
	session->run_us = submitted;
	ticket->fence = fence;
	ticket->submitted_us = submitted;
	return 0;
}

/*
 * Waits for a run of the session's to end (the executor, for one of its
 * push buffers' slots), up to its time; the wait is counted.  The node's
 * lock, which the executor holds, is let go while the wait lasts, so other
 * sessions' frames go on: the session's executor stays its frame's (the
 * session's exec_lock), and nothing the frame holds across the wait is the
 * node's.  Returns 0, or EIO when it did not end in time or the session's
 * runs are lost.
 */
int
nvrtx_vk_gpu_wait(
	void *owner,
	const struct nvrtx_vk_ticket *ticket)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	uint64_t waited;
	bool passed;
	bool lost;
	int held;
	int error;

	session = owner;
	node = session->node;

	/*
	 * The session's runs are lost: no wait succeeds, also for a run that
	 * ended (the loss is sticky, and a later run was never put on the GPU).
	 */
	lost = vk_node_lost(session);
	if (lost)
		return EIO;

	/* A run that ended is no wait. */
	passed = vk_node_passed(session, ticket->fence);
	if (passed)
		return 0;

	/* Waits without the node's lock, and counts the wait. */
	held = mutex_owned(&node->lock);
	if (held != 0)
		mutex_unlock(&node->lock);

	/* Waits for the run. */
	error = vk_node_wait(session, ticket->fence, ticket->submitted_us, &waited);

	/* Takes the node's lock back for the rest of the frame. */
	if (held != 0)
		mutex_lock(&node->lock);

	/* Counted as a wait of the executor's. */
	nvrtx_node_count(node, &node->counts.blocked, 1U);
	nvrtx_node_count(node, &node->counts.blocked_us, waited);
	if (error != 0)
		return error;

	/* Succeeded: the GPU has done the run. */
	return 0;
}

/*
 * Waits without the node's lock (the renderer's completer) for a run of
 * the session's to end, up to its time from the submission.  Returns 0, or
 * EIO when it did not end in time or the session's runs are lost.
 */
int
nvrtx_vk_node_run_wait(
	struct nvrtx_session *session,
	uint32_t fence,
	uint64_t submitted_us)
{
	uint64_t waited;
	bool passed;
	bool lost;
	int error;

	/*
	 * The session's runs are lost: no wait succeeds, also for a run that
	 * ended (the loss is sticky; a marker behind a frame that was never put
	 * on the GPU names the last run that was).
	 */
	lost = vk_node_lost(session);
	if (lost)
		return EIO;

	/* A run that ended is no wait. */
	passed = vk_node_passed(session, fence);
	if (passed)
		return 0;

	/* Waits. */
	error = vk_node_wait(session, fence, submitted_us, &waited);
	if (error != 0)
		return error;

	/* Succeeded: the GPU has done the run. */
	return 0;
}

/* Reports, without the node's lock (the renderer), whether a run of the session's has ended. */
bool
nvrtx_vk_node_run_passed(
	struct nvrtx_session *session,
	uint32_t fence)
{
	bool passed;

	/* The session's channel's semaphore at or past the fence. */
	passed = vk_node_passed(session, fence);

	/* Succeeded: whether it ended. */
	return passed;
}

/* Reports whether a run of the session's has ended. */
bool
nvrtx_vk_gpu_passed(
	void *owner,
	const struct nvrtx_vk_ticket *ticket)
{
	struct nvrtx_session *session;
	bool passed;

	session = owner;

	/* The channel's semaphore at or past the run's fence. */
	passed = vk_node_passed(session, ticket->fence);

	/* Succeeded: whether it ended. */
	return passed;
}

/*
 * Counts an ended run's own time on the GPU when the channel times its runs
 * and tells a trap the 3D engine holds, then forgets the run.
 */
void
nvrtx_vk_gpu_retire(
	void *owner,
	struct nvrtx_vk_ticket *ticket)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	uint64_t gpu_ns;
	bool passed;
	int timed;

	session = owner;
	node = session->node;

	/* No run, or one that has not ended. */
	if (ticket->fence == 0U)
		return;
	passed = vk_node_passed(session, ticket->fence);
	if (!passed)
		return;

	/* The GPU's own time for the run. */
	if (node->perf != 0) {
		timed = nvrtx_work_channel_run_time(session->channel, ticket->fence, &gpu_ns);
		if (timed == 0) {
			nvrtx_node_count(node, &node->counts.timed, 1U);
			nvrtx_node_count(node, &node->counts.gpu_us, gpu_ns / 1000U);
			nvrtx_node_count_max(node, &node->counts.gpu_max_us, gpu_ns / 1000U);
		}
	}

	/* A run the engine trapped in is told, the first few times. */
	vk_node_gr_check(node);

	/* Succeeded: the run is forgotten. */
	ticket->fence = 0U;
	ticket->submitted_us = 0U;
}

/*
 * Reports whether the 3D state one of the session's runs leaves stays for
 * its next run: the session has a channel of its own, which only its
 * executor draws on (a lost channel takes no more runs).  The driver's
 * work channel, shared with other sessions and the driver, keeps nothing.
 */
bool
nvrtx_vk_gpu_state_kept(
	void *owner)
{
	struct nvrtx_session *session;
	struct nvrtx_work_channel *channel;

	session = owner;

	/* A channel of the session's own. */
	channel = __atomic_load_n(&session->channel, __ATOMIC_ACQUIRE);
	if (channel == NULL || channel == &session->node->gpu->work.driver)
		return false;

	/* Succeeded: its state is the executor's alone. */
	return true;
}

/*
 * Tells whether nothing but the session's own runs may have written a
 * backing lately: a token naming the session's quiet stretch (no other
 * submission, stop or reset reached any of the GPU's engines between its
 * runs, and none since its last one), or 0 when the backing is unknown,
 * the CPU may have written it, it was exported, or something else came.
 * Two equal tokens mean nothing else wrote the backing in between.
 */
uint64_t
nvrtx_vk_gpu_quiet(
	void *owner,
	void *backing)
{
	struct nvrtx_session *session;
	struct nvrtx_backing *held;
	uint64_t count;

	session = owner;
	held = backing;

	/* A backing the CPU never wrote and no other open was given. */
	if (held == NULL || held->cpu_written != 0 || held->exported != 0)
		return 0U;

	/* No submission but the session's own since its last one, and its runs not lost. */
	count = __atomic_load_n(&session->node->gpu->submissions, __ATOMIC_SEQ_CST);
	if (session->quiet_mark == 0U || count != session->quiet_mark)
		return 0U;
	if (vk_node_lost(session))
		return 0U;

	/* Succeeded: the stretch, never 0. */
	return session->quiet_epoch + 1U;
}

/* Gives the session's newest run (no run before its first submission). */
void
nvrtx_vk_gpu_last(
	void *owner,
	struct nvrtx_vk_ticket *ticket)
{
	struct nvrtx_session *session;

	session = owner;

	/* The fence and the time the last submission left. */
	ticket->fence = session->run_fence;
	ticket->submitted_us = session->run_us;
}

/*
 * Waits until the session's runs have ended (its newest one), keeping the
 * node's lock where the caller holds it (a copy by the CPU, a memory's kind
 * change and vkQueueWaitIdle, whose callers hold what the node's lock guards
 * across them; vk_node_free_idle() lets it go for the freeing of storage
 * when each session has a space of its own); the wait is counted.  Returns
 * 0, or EIO when it did not end in time or the session's runs are lost.
 */
int
nvrtx_vk_gpu_idle(
	void *owner)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	struct nvrtx_vk_ticket last;
	uint64_t waited;
	bool passed;
	int error;

	session = owner;
	node = session->node;

	/* The newest run; one that ended is no wait. */
	nvrtx_vk_gpu_last(owner, &last);
	passed = vk_node_passed(session, last.fence);
	if (passed)
		return 0;

	/* Waits, and counts the wait. */
	error = vk_node_wait(session, last.fence, last.submitted_us, &waited);
	nvrtx_node_count(node, &node->counts.blocked, 1U);
	nvrtx_node_count(node, &node->counts.blocked_us, waited);
	if (error != 0)
		return error;

	/* Succeeded: the GPU has done the session's work. */
	return 0;
}

/*
 * Waits for a run's fence and counts the run's time from its submission
 * to its end; *waited_us is the wait's own time.  The run's time,
 * NVRTX_NODE_RUN_US, counts from its submission, or from the end of the
 * recovery's last stop when that came later (the run waited behind the
 * stopped work).  Once it is spent the reaper is woken and the wait goes on
 * while the session's channel is not lost, up to NVRTX_NODE_RUN_LIMIT_US
 * from the same start, longer while the reaper is stopping a channel (each
 * stop moves the start on, so a run behind several stopped ones is not
 * lost); past that, or once the reaper lost the channel, the session's runs
 * are lost.  Returns 0, or EIO.
 */
static int
vk_node_wait(
	struct nvrtx_session *session,
	uint32_t fence,
	uint64_t submitted_us,
	uint64_t *waited_us)
{
	struct nvrtx_node *node;
	uint64_t start;
	uint64_t now;
	uint64_t since;
	uint64_t kill_end;
	uint64_t age;
	uint64_t spent;
	uint64_t took;
	uint32_t left;
	uint32_t quiet;
	bool lost;
	int stopping;
	int error;

	node = session->node;
	start = nvrtx_now_us();
	*waited_us = 0U;

	/* The session's runs are lost already: nothing is waited for again. */
	lost = vk_node_lost(session);
	if (lost)
		return EIO;

	/* The run is expected to take as long as the session's last one: the first wait sleeps until shortly before. */
	quiet = 0U;
	age = start - submitted_us;
	took = __atomic_load_n(&session->run_took_us, __ATOMIC_RELAXED);
	if (took > age + VK_NODE_SPIN_EARLY_US && took - age - VK_NODE_SPIN_EARLY_US < NVRTX_NODE_RUN_US)
		quiet = (uint32_t)(took - age - VK_NODE_SPIN_EARLY_US);

	/* Waits for the fence a slice at a time: what is left of the run's time, or past it a short slice while the recovery looks. */
	error = ETIMEDOUT;
	for (;;) {
		now = nvrtx_now_us();
		since = submitted_us;
		kill_end = __atomic_load_n(&node->kill_end_us, __ATOMIC_ACQUIRE);
		if (kill_end > since)
			since = kill_end;
		left = 0U;
		if (now >= since && now - since < NVRTX_NODE_RUN_US)
			left = (uint32_t)(NVRTX_NODE_RUN_US - (now - since));
		if (now < since)
			left = NVRTX_NODE_RUN_US;

		/* The run's time is spent: the reaper looks for what holds the GPU up, up to the limit (not while it stops one). */
		if (left == 0U) {
			nvrtx_runtime_reaper_wake(node);
			stopping = __atomic_load_n(&node->reaper_busy, __ATOMIC_ACQUIRE);

			/* The limit is reached and the reaper is not stopping a channel: the run is given up. */
			if (stopping == 0 &&
			    now >= since &&
			    now - since >= NVRTX_NODE_RUN_LIMIT_US)
				break;

			left = VK_NODE_LATE_SLICE_US;
		}

		/* Waits one slice for the fence. */
		error = nvrtx_work_channel_wait_late(session->channel, fence, left, quiet);
		quiet = 0U;

		/* The fence came. */
		if (error == 0)
			break;

		/* A channel the reaper lost (or a session lost meanwhile) waits no more. */
		lost = vk_node_lost(session);
		if (lost)
			break;
	}

	spent = nvrtx_now_us();
	*waited_us = spent - start;
	if (error != 0 || lost) {
		__atomic_store_n(&session->run_lost, 1, __ATOMIC_RELEASE);
		nvrtx_stage_mark("executor fail: the work of fence %u did not finish (%u ms); the session's runs are lost",
		    (unsigned)fence,
		    (unsigned)((spent - submitted_us) / 1000U));
		return EIO;
	}

	/* The next wait expects as long; counts the run's time from its submission to the end the wait saw. */
	__atomic_store_n(&session->run_took_us, spent - submitted_us, __ATOMIC_RELAXED);
	nvrtx_node_count(node, &node->counts.ended, 1U);
	nvrtx_node_count(node, &node->counts.run_us, spent - submitted_us);
	nvrtx_node_count_max(node, &node->counts.run_max_us, spent - submitted_us);

	/* Succeeded: the run ended. */
	return 0;
}

/*
 * Reports whether the session's runs are lost: it lost a run, or the
 * recovery lost its channel (the shared work channel too).
 */
static bool
vk_node_lost(
	struct nvrtx_session *session)
{
	struct nvrtx_work_channel *channel;
	uint32_t state;
	int lost;

	/* The session's own loss. */
	lost = __atomic_load_n(&session->run_lost, __ATOMIC_ACQUIRE);
	if (lost != 0)
		return true;

	/* Its channel's: anything but ready (none yet is no loss). */
	channel = session->channel;
	if (channel == NULL)
		return false;
	state = __atomic_load_n(&channel->state, __ATOMIC_ACQUIRE);
	if (state != NVRTX_WORK_CHANNEL_READY)
		return true;

	/* Succeeded: the session's runs go on. */
	return false;
}

/*
 * Reports whether the GPU can no longer reach what a session's runs read
 * though they did not end: its channel (not the shared one) was freed and
 * the core did not isolate the session.  Its memory may then be given back.
 */
static bool
vk_node_quiet(
	struct nvrtx_session *session)
{
	struct nvrtx_work_channel *channel;
	uint32_t state;
	int quarantined;

	/* An isolated session keeps everything. */
	quarantined = __atomic_load_n(&session->quarantined, __ATOMIC_ACQUIRE);
	if (quarantined != 0)
		return false;

	/* A channel of its own that the resource manager freed. */
	channel = session->channel;
	if (channel == NULL || session->shared != 0)
		return false;
	state = __atomic_load_n(&channel->state, __ATOMIC_ACQUIRE);
	if (state != NVRTX_WORK_CHANNEL_FREED)
		return false;

	/* Succeeded: nothing on the GPU reads the session's memory. */
	return true;
}

/*
 * Reports whether a run of the session's has ended: no run (fence 0, or a
 * session that has no channel yet: it never submitted), or its channel's
 * semaphore at or past the fence.
 */
static bool
vk_node_passed(
	struct nvrtx_session *session,
	uint32_t fence)
{
	struct nvrtx_work_channel *channel;
	bool passed;

	/* No run at all. */
	channel = session->channel;
	if (fence == 0U || channel == NULL)
		return true;

	/* The channel's semaphore. */
	passed = nvrtx_work_channel_passed(channel, fence);

	/* Succeeded: whether it ended. */
	return passed;
}

/*
 * Tells a trap or exception the 3D engine holds after a run, the first few
 * times; looked at once in VK_NODE_GR_CHECK_US at most (a trap stays
 * pending, and each register read crosses the bus).
 */
static void
vk_node_gr_check(
	struct nvrtx_node *node)
{
	static uint32_t told;
	static uint64_t looked_us;
	uint64_t now;
	uint32_t intr;
	uint32_t trap;
	uint32_t gpc;

	if (told >= VK_NODE_GR_TOLD_MAX)
		return;
	now = nvrtx_now_us();
	if (now - __atomic_load_n(&looked_us, __ATOMIC_RELAXED) < VK_NODE_GR_CHECK_US)
		return;
	__atomic_store_n(&looked_us, now, __ATOMIC_RELAXED);
	intr = nvrtx_rd32(node->gpu, VK_NODE_GR_INTR);
	trap = nvrtx_rd32(node->gpu, VK_NODE_GR_TRAP);
	gpc = nvrtx_rd32(node->gpu, VK_NODE_GR_GPC_EXCEPTION);
	if (intr == 0U && trap == 0U && gpc == 0U)
		return;
	told++;
	nvrtx_stage_mark("vk: gr after a run: intr %08x trap %08x gpc %08x", (unsigned)intr, (unsigned)trap, (unsigned)gpc);
}

/*
 * Counts the draws a push buffer holds before it runs, for the node's
 * counts (nvrtx.vk.perf=1): the application's draws and the executor's
 * own quads.  The caller holds the node's lock.
 */
void
nvrtx_vk_gpu_drawn(
	void *owner,
	uint32_t draws,
	uint32_t quads)
{
	struct nvrtx_session *session;

	session = owner;

	/* The two kinds of draw. */
	nvrtx_node_count(session->node, &session->node->counts.draws, draws);
	nvrtx_node_count(session->node, &session->node->counts.quads, quads);
}

/*
 * Copies a command stream out of a blob's bytes in the CPU's window into
 * the executor's memory, counting the copy and its time for the node's
 * counts (nvrtx.vk.perf=1).  The caller holds the node's lock.
 */
void
nvrtx_vk_blob_read(
	void *owner,
	uint8_t *to,
	const uint8_t *from,
	size_t length)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	uint64_t start;
	uint64_t spent;

	session = owner;
	node = session->node;

	/* The copy, timed: the window is read without the CPU's cache. */
	start = 0U;
	if (node->perf != 0)
		start = nvrtx_now_us();
	kern_memcpy(to, from, length);

	/* Counts the copy, its bytes and its time. */
	if (node->perf != 0) {
		spent = nvrtx_now_us() - start;
		nvrtx_node_count(node, &node->counts.streams, 1U);
		nvrtx_node_count(node, &node->counts.stream_bytes, length);
		nvrtx_node_count(node, &node->counts.stream_us, spent);
	}
}

/*
 * Counts a transfer the CPU did through the window, for the node's counts
 * (nvrtx.vk.perf=1).  The caller holds the node's lock.
 */
void
nvrtx_vk_gpu_copied(
	void *owner,
	uint64_t bytes)
{
	struct nvrtx_session *session;

	session = owner;

	/* One copy more, and its bytes. */
	nvrtx_node_count(session->node, &session->node->counts.copies, 1U);
	nvrtx_node_count(session->node, &session->node->counts.copy_bytes, bytes);
}

/*
 * Gives the CPU's view of a memory's storage for the executor, mapping it
 * into the window the first time the executor's CPU reaches it (a copy the
 * GPU cannot draw).  The caller holds the node's lock.
 *
 * Returns ENODEV without a working window, or ENOSPC when the window is full.
 */
int
nvrtx_vk_memory_cpu(
	void *owner,
	void *backing,
	uint8_t **cpu)
{
	struct nvrtx_session *session;
	volatile uint8_t *view;
	int error;

	session = owner;

	/* The backing's place in the window; the executor's CPU may write it from now on. */
	error = nvrtx_node_backing_cpu(session->node, backing, &view);
	if (error != 0)
		return error;
	((struct nvrtx_backing *)backing)->cpu_written = 1;

	/* Succeeded: the storage's first byte. */
	*cpu = (uint8_t *)(uintptr_t)view;
	return 0;
}

/*
 * Reports where the CPU reaches a backing in the window, or NULL while it has
 * no place there yet (nvrtx_vk_memory_cpu() gives it one).
 */
static uint8_t *
vk_node_backing_view(
	struct nvrtx_node *node,
	const struct nvrtx_backing *backing)
{
	/* A system backing is in the direct map. */
	if (backing->system != 0)
		return kern_pmem_to_kernel(backing->ram.paddr);

	/* Not yet in the window. */
	if (backing->bo.bar1_mapped == 0)
		return NULL;

	/* Succeeded: its first byte there. */
	return (uint8_t *)(uintptr_t)nvrtx_bo_cpu(node->gpu, &backing->bo);
}

/*
 * Lets one reference to a backing go with the node's lock held; the last
 * one gives the VRAM back unless the display may still read it.
 */
static void
vk_node_backing_drop(
	struct nvrtx_node *node,
	struct nvrtx_backing *backing)
{
	/* Others still name the VRAM. */
	backing->refs--;
	if (backing->refs != 0U)
		return;

	/* The storage and the record go (the memory lock is taken after the node's); VRAM the display may still read stays. */
	nvrtx_node_backing_free(node, backing);
}

/*
 * The address space a session's memory is mapped in: the work space, or,
 * when each session has a space of its own, the session's (NULL before it
 * is made and once the session's close took it).
 */
static struct nvrtx_space *
vk_node_space(
	struct nvrtx_session *session)
{
	struct nvrtx_space *space;

	/* One space for all. */
	if (session->node->spaces_wanted == 0)
		return &session->node->gpu->work.space;

	/* The session's own, published with its channel. */
	space = __atomic_load_n(&session->space, __ATOMIC_ACQUIRE);
	return space;
}

/*
 * Waits for the session's newest run before storage of its own is unmapped
 * (nvrtx_vk_gpu_idle()), the caller holding the node's lock.  When each
 * session has a space of its own, the node's lock is let go while the wait
 * lasts, as in nvrtx_vk_gpu_wait(): the run and the storage are the
 * session's, the session's exec_lock keeps its executor meanwhile, and the
 * caller holds nothing of the node's across it.  A failed wait then also
 * waits for the recovery to finish with the session's channel, so that a
 * freed channel is seen before the storage is judged.  Returns as
 * nvrtx_vk_gpu_idle().
 */
static int
vk_node_free_idle(
	struct nvrtx_session *session)
{
	struct nvrtx_node *node;
	int held;
	int error;

	node = session->node;

	/* Lets the node's lock go for the wait. */
	held = 0;
	if (node->spaces_wanted != 0)
		held = mutex_owned(&node->lock);
	if (held != 0)
		mutex_unlock(&node->lock);

	/* Waits for the session's runs. */
	error = nvrtx_vk_gpu_idle(session);

	/* Runs given up while their channel is being stopped: what the stop leaves decides what may go. */
	if (node->spaces_wanted != 0 && error == EIO)
		vk_node_stop_wait(session);

	/* Takes the node's lock back for the rest of the caller's work. */
	if (held != 0)
		mutex_lock(&node->lock);
	if (error != 0)
		return error;

	/* Succeeded: the session's runs have ended. */
	return 0;
}

/*
 * Waits, after a wait for the session's runs failed, while the recovery is
 * still stopping the session's channel: once it is freed the GPU no longer
 * reaches what the runs read (vk_node_quiet()).  All of a session's waits
 * here end by one time, set by the first.  The node's lock is not held; the
 * reaper takes neither it nor the session's executor.
 */
static void
vk_node_stop_wait(
	struct nvrtx_session *session)
{
	uint64_t now;
	bool stopping;

	/* Nothing to wait for unless the recovery goes on with the channel. */
	stopping = nvrtx_runtime_channel_stopping(session->node, session);
	if (!stopping)
		return;

	/* The first such wait sets the end of all of them. */
	if (session->stop_wait_end_us == 0U) {
		now = nvrtx_now_us();
		session->stop_wait_end_us = now + VK_NODE_STOP_WAIT_US;
	}

	/* The reaper looks at once; then the channel is looked at a slice at a time. */
	nvrtx_runtime_reaper_wake(session->node);
	for (;;) {
		now = nvrtx_now_us();
		if (now >= session->stop_wait_end_us)
			break;
		kern_usleep_range(VK_NODE_LATE_SLICE_US, VK_NODE_LATE_SLICE_US);
		stopping = nvrtx_runtime_channel_stopping(session->node, session);
		if (!stopping)
			break;
	}
}

/*
 * Unmaps a run of a session's from its space.  Returns the unmap's error, or
 * ENODEV without a space (the run then stays as it is).
 */
static int
vk_node_unmap(
	struct nvrtx_session *session,
	uint64_t va,
	uint64_t bytes)
{
	struct nvrtx_space *space;
	int error;

	/* The space the run was mapped in. */
	space = vk_node_space(session);
	if (space == NULL)
		return ENODEV;
	error = nvrtx_space_unmap(session->node->gpu, space, va, bytes);
	if (error != 0)
		return error;

	/* Succeeded: the run is no longer mapped. */
	return 0;
}

/*
 * Maps a system backing's pages in space for a session's channel (coherent,
 * volatile entries: the GPU snoops the CPU's cache and keeps none of its
 * own).  Returns 0, ENOMEM, or the mapping's error.
 */
static int
vk_node_map_system(
	struct nvrtx_node *node,
	struct nvrtx_space *space,
	const struct nvrtx_backing *backing,
	uint64_t *va)
{
	size_t count;
	int error;

	/* The run's pages (the node's pages are the GPU's) at the next free addresses. */
	count = backing->ram.size / NVRTX_GSP_PAGE_SIZE;
	error = nvrtx_space_map_system(node->gpu, space, backing->pages, count, NVRTX_SPACE_WRITE, va);
	if (error != 0)
		return error;

	/* Succeeded: the pages are mapped. */
	return 0;
}

/*
 * Tells whether the VkDeviceMemory a new blob is made for (its blob_id) is
 * of the executor's cached type, whose storage is RAM.  Takes the session's
 * executor, then the node's lock, as the attach does.
 */
bool
nvrtx_vk_node_blob_system(
	struct nvrtx_node *node,
	struct nvrtx_session *session,
	uint64_t blob_id)
{
	bool system;

	/* The memory's type, read under the locks the executor's objects are held by. */
	mutex_lock(&session->exec_lock);
	mutex_lock(&node->lock);

	system = false;
	if (session->vk != NULL)
		system = nvrtx_vk_memory_system(session->vk, blob_id);

	mutex_unlock(&node->lock);
	mutex_unlock(&session->exec_lock);

	/* The answer. */
	return system;
}

/*
 * Reports whether the node's GPU decodes video: its decoder takes
 * pictures and the driver's work channel had at the start the copy object
 * its pictures are read out with (the sessions' channels are made the
 * same way; a later loss of the driver's channel leaves them as they are).
 */
bool
nvrtx_node_video_available(
	struct nvrtx_node *node)
{
	bool ready;

	/* The decoder takes pictures. */
	ready = nvrtx_nvdec_ready(node->gpu);
	if (!ready)
		return false;

	/* The copy object reads the pictures out. */
	if (node->gpu->work.copy_ready == 0)
		return false;

	/* Succeeded: the GPU decodes video. */
	return true;
}

/*
 * Reports whether the session decodes video: the node's GPU does
 * (nvrtx_node_video_available()), the channel its runs go to has the copy
 * object too, once it has one, and its own decoder channel has not ended
 * the session's decoding.
 */
bool
nvrtx_vk_video_available(
	void *owner)
{
	struct nvrtx_work_channel *channel;
	struct nvrtx_session *session;
	bool available;

	/* Takes the session the executor handed back as its owner. */
	session = owner;

	/* The node's answer. */
	available = nvrtx_node_video_available(session->node);
	if (!available)
		return false;

	/* The session's own channel reads the pictures out with its own copy object. */
	channel = __atomic_load_n(&session->channel, __ATOMIC_ACQUIRE);
	if (channel != NULL && channel->copy_made == 0)
		return false;

	/* A session whose decoding ended decodes no more. */
	if (session->decoder_error != 0)
		return false;

	/* Succeeded: the GPU decodes video. */
	return true;
}

/*
 * Gives a session with an address space of its own the decoder channel its
 * pictures go to (once; a session in the work space uses the driver's and
 * needs none).  The node's lock, which the executor holds, is let go while
 * the channel is made, since the making calls the GSP; the session's
 * executor stays its frame's (the session's exec_lock).  Returns 0, or why
 * the session gets no decoder.
 */
int
nvrtx_vk_video_open(
	void *owner)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	int held;
	int error;

	/* Takes the session and its node. */
	session = owner;
	node = session->node;

	/* The driver's channel serves the work space. */
	if (node->spaces_wanted == 0)
		return 0;

	/* Lets go of the node's lock, if this thread holds it, while the channel is made. */
	held = mutex_owned(&node->lock);
	if (held != 0)
		mutex_unlock(&node->lock);

	/* The session's channel in its space. */
	error = nvrtx_runtime_decoder_open(node, session);

	/* Takes the node's lock back if it was let go. */
	if (held != 0)
		mutex_lock(&node->lock);
	if (error != 0)
		return error;

	/* Succeeded: the session has a decoder channel. */
	return 0;
}

/*
 * Runs a decoder push buffer for a session and waits for it, on the
 * session's decoder channel when it has an address space of its own, else
 * on the driver's.  The node's lock, which the executor holds, is let go
 * while the decoder runs, as for the waits of nvrtx_vk_gpu_wait(), so other
 * sessions' frames go on.  A session whose runs are lost decodes nothing.
 * A picture that does not finish on the driver's channel loses the
 * session's runs (the channel is taken out of use); on a session's own
 * channel, only the session's decoding ends once the channel is closed, and
 * its runs are lost like the driver's when it stays.  Returns EIO for a
 * session that decodes nothing more, ETIMEDOUT when the decoder may still
 * write what the push buffer names, and ENODEV for a session without a
 * decoder channel.
 */
int
nvrtx_vk_video_decode(
	void *owner,
	uint64_t va,
	uint32_t bytes)
{
	struct nvrtx_session *session;
	struct nvrtx_node *node;
	struct nvrtx_nvdec_channel *decoder;
	unsigned long enabled;
	bool may_stop;
	bool lost;
	int closed;
	int held;
	int error;

	/* Takes the session and its node. */
	session = owner;
	node = session->node;

	/* A session with a space of its own decodes only on its own channel, which reads that space. */
	decoder = NULL;
	if (node->spaces_wanted != 0) {
		decoder = session->decoder;
		if (decoder == NULL || session->decoder_error != 0)
			return ENODEV;
	}

	/* A session whose runs are lost (or whose channel the recovery lost) puts nothing more on the GPU. */
	lost = vk_node_lost(session);
	if (lost)
		return EIO;

	/* After the stop for the reboot the GSP is asked to stop no channel. */
	enabled = spin_lock_irqsave(&node->queue_lock);

	may_stop = true;
	if (node->reaper_stop != 0)
		may_stop = false;

	spin_unlock_irqrestore(&node->queue_lock, enabled);

	/* Lets go of the node's lock, if this thread holds it, while the decoder runs. */
	held = mutex_owned(&node->lock);
	if (held != 0)
		mutex_unlock(&node->lock);

	/* The decoder runs the push buffer and is waited for. */
	if (decoder == NULL)
		error = nvrtx_nvdec_run(node->gpu, va, bytes, NVRTX_NODE_DECODE_US);
	else
		error = nvrtx_nvdec_channel_run(node->gpu, decoder, va, bytes, NVRTX_NODE_DECODE_US, may_stop);

	/* A session's channel that did not finish, or takes no more pictures, is closed; then nothing reaches the picture. */
	if (decoder != NULL && (error == ETIMEDOUT || error == ENODEV)) {
		closed = nvrtx_runtime_decoder_lost(node, session);
		if (closed == 0)
			error = EIO;
	}

	/* Takes the node's lock back if it was let go. */
	if (held != 0)
		mutex_lock(&node->lock);

	/* A decoder that timed out puts nothing more on the GPU from this session. */
	if (error == ETIMEDOUT)
		__atomic_store_n(&session->run_lost, 1, __ATOMIC_RELEASE);

	/* Reports a decoder that did not finish, which may still write. */
	if (error == ETIMEDOUT)
		return ETIMEDOUT;

	/* Refuses a picture the decoder did not take. */
	if (error != 0)
		return EIO;

	/* Succeeded: the decoder has finished the picture. */
	return 0;
}

/*
 * Reports whether the boot asked the video decoder to parse an H.265
 * slice header's reference picture sets itself (nvrtx.hevc.dxva=1)
 * instead of being told how many of its bits to skip.
 */
bool
nvrtx_vk_video_hevc_dxva(
	void *owner)
{
	bool wanted;

	UNUSED_PARAMETER(owner);

	/* The boot's choice. */
	wanted = nvrtx_stage_hevc_dxva_wanted();

	/* Succeeded: reports it. */
	return wanted;
}

/*
 * Reports whether the boot asked for the log of what the video decoder is
 * given for the first pictures of each H.265 session (nvrtx.hevc.trace=1).
 */
bool
nvrtx_vk_video_hevc_trace(
	void *owner)
{
	bool wanted;

	UNUSED_PARAMETER(owner);

	/* The boot's choice. */
	wanted = nvrtx_stage_hevc_trace_wanted();

	/* Succeeded: reports it. */
	return wanted;
}
