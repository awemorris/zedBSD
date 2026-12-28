/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The video decoder's channel (nvdec-channel, nvrtx.video=1).
 *
 * A decoder channel is made on the first video decoder's runlist in one
 * address space, so the memory the executor maps for its users there is at
 * the same address for the decoder:
 *
 *   1. the decoder's runlist and engine descriptor from the device
 *      information table, and its engine context's size from the
 *      resource manager's list of the falcons it made (once, at the start);
 *   2. a VRAM block for the instance block (naming the space's tables) and
 *      USERD, and one for the engine context, mapped into the space; a
 *      system-memory page for the ring, the semaphore and the driver's push
 *      buffers, mapped too, and the method buffer;
 *   3. the channel, its bind to the decoder and its schedule, the promote
 *      of the engine context, and the decoder's object;
 *   4. a first submission that binds the class to its subchannel, and its
 *      fence.
 *
 * Without spaces of the sessions' own the start makes one channel in the
 * work channel's space, which all sessions share, and nvrtx_nvdec_run()
 * puts a push buffer segment on it followed by a fence and waits for it.
 * With them (nvrtx.spaces=1) each session that decodes has a channel of its
 * own in its space (nvrtx_nvdec_channel_open()), and in it the ring and
 * push buffers are read-only to the channel's work, the semaphore has a page
 * of its own and the engine context is privileged; the start makes one such
 * channel in the work space to see that the decoder runs it, and closes it.
 *
 * The decoder runs one picture at a time, of any channel.  Its firmware is
 * the GSP's; the driver loads none.  The stop undoes 3 of the driver's
 * channel before the work channel's stop, the release gives its memory back
 * after the GSP's.  A session's channel is closed with its session.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <drivers/kapi/atomic.h>
#include <drivers/kapi/clock.h>
#include <drivers/kapi/kcrt.h>
#include <drivers/kapi/kmem.h>
#include <drivers/kapi/lock.h>
#include <uapi/errno.h>

#include "drivers/gpu/nvrtx/nvrtx-gpu.h"
#include "drivers/gpu/nvrtx/nvrtx-nvdec.h"

/* The VRAM block: the instance block, then USERD; its size and alignment. */
#define NVDEC_BLOCK_BYTES		0x10000ULL
#define NVDEC_INSTANCE_AT		0x0000ULL
#define NVDEC_USERD_AT			0x1000ULL

/* The engine context's alignment, and its size rounded to whole pages. */
#define NVDEC_CONTEXT_ALIGN		0x1000ULL

/*
 * The system-memory page: the ring's entries, the semaphore (unless it has a
 * page of its own), the fence's push buffer and the first submission's push
 * buffer.
 */
#define NVDEC_RING_AT			0x000U
#define NVDEC_RING_ENTRIES		64U
#define NVDEC_SEMAPHORE_AT		0x800U
#define NVDEC_FENCE_AT			0xc00U
#define NVDEC_OBJECT_AT			0xe00U

/* The address-space limit written into the instance block (47-bit virtual addresses). */
#define NVDEC_VA_LIMIT			(1ULL << 47)

/*
 * USERD's put of the ring, and the doorbell: runlist in bits 22:16,
 * channel in bits 11:0.
 *
 * Values referenced: NVIDIA open-gpu-doc classes/host/clc46f.h
 * (Nvc46fControl_struct's GPPut) and NVIDIA open-gpu-kernel-modules
 * 570.144 src/common/inc/swref/published/turing/tu102/dev_vm.h
 * (NV_VIRTUAL_FUNCTION_DOORBELL).
 */
#define NVDEC_USERD_RING_PUT		0x8cU
#define NVDEC_REG_DOORBELL		0xbb0090U

/* How long the first fence is waited for, and how often the CPU looks. */
#define NVDEC_FIRST_FENCE_US		2000000U
#define NVDEC_POLL_US			50U

/* How long a wait looks at the semaphore without sleeping before it sleeps between looks. */
#define NVDEC_SPIN_US			2000U

/*
 * One channel of the decoder: the space it runs in, its number and handles,
 * what was made (so that only that is undone), where its pieces are, and the
 * ring's put and the newest fence.
 *
 * guarded is set for a channel of a session's own space (and for the one the
 * start checks it with): its ring and push buffers are read-only to its
 * work, its semaphore is a page of its own and its engine context is
 * privileged.  Else they all lie in one written page.  kept is set once a
 * call or an unmap left the channel's memory within the GPU's or the
 * resource manager's reach: nothing of it is given back and its record
 * stays.  dead is set once a picture did not finish: the channel takes no
 * more.
 */
struct nvrtx_nvdec_channel {
	struct nvrtx_space *space;
	uint32_t chid;
	uint32_t handle_channel;
	uint32_t handle_object;
	struct nvrtx_bo block;
	struct nvrtx_bo context;
	struct nvrtx_buffer page;
	struct nvrtx_buffer semaphore;
	struct nvrtx_buffer methods;
	uint64_t page_va;
	uint64_t semaphore_page_va;
	uint64_t semaphore_va;
	uint64_t context_va;
	volatile uint32_t *semaphore_word;
	uint32_t put;
	uint32_t fence;
	int guarded;
	int block_made;
	int context_made;
	int page_mapped;
	int semaphore_mapped;
	int context_mapped;
	int channel_made;
	int scheduled;
	int object_made;
	int kept;
	int dead;
};

/*
 * The decoder of the GPU: what the start found of it, and the driver's
 * channel in the work space.  lock serializes the pictures of every channel
 * (the decoder runs one at a time); ready is set once a first fence has
 * passed, and cleared by the stop and once a channel could not be taken off
 * the decoder.  reported is set (atomically, without the lock) for a
 * session's number once the GSP reports an error on its channel, and
 * cleared before another channel of that number is made.
 */
struct nvrtx_nvdec_state {
	struct mutex lock;
	uint32_t nvdec_class;
	uint32_t runlist;
	uint32_t engine_descriptor;
	uint32_t context_bytes;
	struct nvrtx_nvdec_channel driver;
	uint32_t reported[NVRTX_WORK_SESSION_CHANNELS];
	int ready;
};

static int nvdec_find(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec);
static void nvdec_name(struct nvrtx_nvdec_channel *channel, struct nvrtx_space *space, uint32_t number, int guarded);
static int nvdec_make(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel);
static int nvdec_memory(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel);
static int nvdec_context_memory(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel);
static int nvdec_pages(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel);
static int nvdec_channel(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel);
static int nvdec_context(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel);
static int nvdec_object(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel);
static int nvdec_first(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel, bool running, bool may_stop);
static int nvdec_take_down(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel);
static void nvdec_memory_free(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel);
static void nvdec_halt(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel, bool may_stop);
static int nvdec_submit(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel, uint64_t push_va, size_t length, uint32_t *fence);
static int nvdec_ring_put(struct nvrtx_gpu *gpu, struct nvrtx_nvdec_channel *channel, uint64_t va, size_t length);
static int nvdec_wait(const struct nvrtx_nvdec_state *nvdec, struct nvrtx_nvdec_channel *channel, uint32_t fence, uint32_t timeout_us);
static bool nvdec_reported(const struct nvrtx_nvdec_state *nvdec, const struct nvrtx_nvdec_channel *channel);
static void nvdec_stop_probe(struct nvrtx_gpu *gpu, const struct nvrtx_nvdec_channel *channel);
static uint32_t nvdec_semaphore(const struct nvrtx_nvdec_channel *channel);
static uint64_t nvdec_round(uint64_t value, uint64_t boundary);

/*
 * Runs nvdec-channel: finds the decoder, then makes the driver's channel on
 * it in the work space and runs its first fence.  With spaces of the
 * sessions' own that channel is made as theirs are, only to see that the
 * decoder runs one, and closed again after one stop whose answer is logged.
 *
 * Needs the work channel.  A failure is returned and leaves the GPU
 * without a decoder; the stop and the release free whatever was made.
 */
int
nvrtx_nvdec_start(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_nvdec_state *nvdec;
	bool spaces;
	int guarded;
	int closed;
	int error;

	/* Marks the start of the bring-up in the stage log. */
	nvrtx_stage_mark("nvdec-channel begin");

	/* The decoder's channel lives in the work channel's space. */
	if (gpu->work.ready == 0) {
		nvrtx_stage_mark("nvdec-channel fail: no work channel");
		return ENODEV;
	}

	/* The state, kept until the release. */
	nvdec = kern_calloc(1U, sizeof(*nvdec));
	if (nvdec == NULL)
		return ENOMEM;

	/* Starts the state's lock and publishes the state, so a failed bring-up can still be released. */
	(void)mutex_init(&nvdec->lock, LOCK_RANK_DEVICE, "nvrtx nvdec");
	gpu->nvdec = nvdec;

	/* The decoder's class, runlist and context size. */
	error = nvdec_find(gpu, nvdec);
	if (error != 0)
		return error;

	/* The driver's channel, made as the sessions' ones are when they have spaces of their own. */
	spaces = nvrtx_stage_spaces_wanted();
	guarded = 0;
	if (spaces)
		guarded = 1;
	nvdec_name(&nvdec->driver, &gpu->work.space, 0U, guarded);

	/* Makes it and runs its first fence. */
	error = nvdec_make(gpu, nvdec, &nvdec->driver);
	if (error == 0)
		error = nvdec_first(gpu, nvdec, &nvdec->driver, false, true);

	/* Without spaces it stays, and takes the sessions' pictures. */
	if (guarded == 0) {
		if (error != 0)
			return error;
		__atomic_store_n(&nvdec->ready, 1, __ATOMIC_RELEASE);
		nvrtx_stage_mark("nvdec-channel ok: class %x, channel %u on runlist %u, context %u bytes",
		    (unsigned)nvdec->nvdec_class, (unsigned)nvdec->driver.chid, (unsigned)nvdec->runlist, (unsigned)nvdec->context_bytes);

		/* Succeeded: the decoder takes pictures. */
		return 0;
	}

	/* The stop a channel of this kind would get is tried once, while it runs nothing. */
	if (error == 0 && nvdec->driver.kept == 0)
		nvdec_stop_probe(gpu, &nvdec->driver);

	/* A channel of this kind is closed again; its number is then the first session's. */
	closed = EBUSY;
	if (nvdec->driver.kept == 0) {
		closed = nvdec_take_down(gpu, &nvdec->driver);
		if (closed != 0)
			nvdec->driver.kept = 1;
	}
	if (closed == 0)
		nvdec_memory_free(gpu, &nvdec->driver);
	if (error == 0 && closed != 0)
		error = EBUSY;
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the sessions' kind of channel does not run (%d); no video", error);
		return error;
	}

	/* Succeeded: sessions may make channels of their own. */
	__atomic_store_n(&nvdec->ready, 1, __ATOMIC_RELEASE);
	nvrtx_stage_mark("nvdec-channel ok: class %x on runlist %u, context %u bytes; one channel per session",
	    (unsigned)nvdec->nvdec_class, (unsigned)nvdec->runlist, (unsigned)nvdec->context_bytes);
	return 0;
}

/*
 * Undoes the driver's channel before the work channel's stop: the channel
 * off the scheduler, the decoder's object, the channel, and the pages' and
 * the context's mappings in the work space.  Failures are counted and
 * shown; the unload removes the rest.  The sessions' channels are not
 * touched.
 */
void
nvrtx_nvdec_stop(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_nvdec_state *nvdec;
	int failures;

	/* Starts the teardown. */
	nvdec = gpu->nvdec;

	/* Nothing was made without the state. */
	if (nvdec == NULL)
		return;

	/* Nothing is submitted from now on. */
	mutex_lock(&nvdec->lock);

	__atomic_store_n(&nvdec->ready, 0, __ATOMIC_RELEASE);

	mutex_unlock(&nvdec->lock);

	/* A sessions' kind of channel the start could not close is not asked about again. */
	if (nvdec->driver.guarded != 0 && nvdec->driver.kept != 0)
		return;

	/* Undoes what the channel holds. */
	failures = nvdec_take_down(gpu, &nvdec->driver);

	/* Says how the stop went, when anything failed. */
	if (failures != 0)
		nvrtx_stage_mark("channel-stop: %d decoder frees failed; the unload removes the rest", failures);
}

/*
 * Gives back the driver's channel's memory and the decoder's state.
 *
 * Only once the GPU no longer reads it: after the GSP is stopped (the
 * work space's mappings go with the work channel's arena).
 */
void
nvrtx_nvdec_release(
	struct nvrtx_gpu *gpu)
{
	struct nvrtx_nvdec_state *nvdec;

	/* Takes the decoder's state, which may not exist. */
	nvdec = gpu->nvdec;

	/* Nothing was made without the state. */
	if (nvdec == NULL)
		return;

	/* The channel's memory. */
	nvdec_memory_free(gpu, &nvdec->driver);

	/* The state. */
	gpu->nvdec = NULL;
	kern_free(nvdec);
}

/*
 * Makes a session's channel of the decoder in the session's space, under
 * the session's number (below NVRTX_WORK_SESSION_CHANNELS): the channel
 * and its handles are that number's, so no two sessions share them.  No
 * work is put on it: nvrtx_nvdec_channel_first() runs its first fence
 * before any picture.
 *
 * On success *opened is the channel.  On a failure *opened is NULL and
 * nothing is left, unless a call did not answer or a mapping may stay: then
 * *opened is the record of what stays, which takes no picture, and its close
 * reports it kept.  Returns 0, ENODEV without a running decoder or with a
 * resource manager that no longer answers, or the failing step's error.
 */
int
nvrtx_nvdec_channel_open(
	struct nvrtx_gpu *gpu,
	struct nvrtx_space *space,
	uint32_t number,
	struct nvrtx_nvdec_channel **opened)
{
	struct nvrtx_nvdec_state *nvdec;
	struct nvrtx_nvdec_channel *channel;
	int closed;
	int ready;
	int error;

	/* Nothing is made until it is. */
	*opened = NULL;

	/* A running decoder, a session's number and a resource manager that answers, before anything is taken. */
	nvdec = gpu->nvdec;
	if (nvdec == NULL)
		return ENODEV;
	ready = __atomic_load_n(&nvdec->ready, __ATOMIC_ACQUIRE);
	if (ready == 0 || gpu->rpc_unanswered != 0)
		return ENODEV;
	if (number >= NVRTX_WORK_SESSION_CHANNELS)
		return EINVAL;

	/* The record. */
	channel = kern_calloc(1U, sizeof(*channel));
	if (channel == NULL)
		return ENOMEM;
	nvdec_name(channel, space, number, 1);

	/* A report on an earlier channel of the number is not this one's. */
	__atomic_store_n(&nvdec->reported[number], 0U, __ATOMIC_RELEASE);

	/* The channel up to the decoder's object; a failure gives back what it took. */
	error = nvdec_make(gpu, nvdec, channel);
	if (error != 0) {
		closed = nvrtx_nvdec_channel_close(gpu, channel);
		if (closed != 0)
			*opened = channel;
		return error;
	}

	/* Succeeded: the channel waits for its first fence. */
	*opened = channel;
	return 0;
}

/*
 * Runs the first submission of a session's new channel: the class on its
 * subchannel, then a fence.  A fence that does not come takes the channel
 * off the decoder, as a picture's does (may_stop as
 * nvrtx_nvdec_channel_run() takes it).  The caller closes the channel after
 * a failure.  Returns ENODEV once the decoder is off, ETIMEDOUT for a fence
 * that did not come.
 */
int
nvrtx_nvdec_channel_first(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel,
	bool may_stop)
{
	int error;

	/* The first fence, unless the decoder was taken out of use meanwhile. */
	error = nvdec_first(gpu, gpu->nvdec, channel, true, may_stop);
	if (error != 0)
		return error;

	/* Succeeded: the session's pictures go to it. */
	nvrtx_stage_mark("nvdec: channel %u: a session's decoder channel", (unsigned)channel->chid);
	return 0;
}

/*
 * Takes the GSP's error report on a session's decoder channel, named by the
 * session's number: the channel's waits end and it takes no more pictures.
 * Any thread reading the GSP's messages under its lock; no lock is taken.
 */
void
nvrtx_nvdec_channel_error(
	struct nvrtx_gpu *gpu,
	uint32_t number)
{
	/* Without a decoder, or for a number no session has, there is nothing to mark. */
	if (gpu->nvdec == NULL || number >= NVRTX_WORK_SESSION_CHANNELS)
		return;

	__atomic_store_n(&gpu->nvdec->reported[number], 1U, __ATOMIC_RELEASE);
}

/*
 * Closes a session's decoder channel and frees its record: off the
 * scheduler, its object and the channel freed, its mappings and memory given
 * back.  The caller has made sure that no picture of it runs, and closes it
 * before the space.
 *
 * Returns EBUSY when the channel is kept: the GPU may still reach its
 * memory, so what is left, the record too, stays the device's for good.
 */
int
nvrtx_nvdec_channel_close(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	int failures;

	/* What may still be in reach is not asked about again. */
	if (channel->kept != 0)
		return EBUSY;

	/* The resource manager's objects and the mappings. */
	failures = nvdec_take_down(gpu, channel);
	if (failures != 0) {
		channel->kept = 1;
		nvrtx_stage_mark("nvdec: channel %u: not closed (%d); its memory stays", (unsigned)channel->chid, failures);
		return EBUSY;
	}

	/* The memory and the record. */
	nvdec_memory_free(gpu, channel);
	kern_free(channel);

	/* Succeeded: nothing of the channel is left. */
	return 0;
}

/*
 * Reports whether the GPU has a decoder that takes pictures.  Any context,
 * no lock (a stop may follow at once; nvrtx_nvdec_run() refuses then).
 */
bool
nvrtx_nvdec_ready(
	const struct nvrtx_gpu *gpu)
{
	const struct nvrtx_nvdec_state *nvdec;
	int ready;

	/* Takes the decoder's state, which may not exist. */
	nvdec = gpu->nvdec;

	/* No state, no decoder. */
	if (nvdec == NULL)
		return false;

	/* The channel's readiness. */
	ready = __atomic_load_n(&nvdec->ready, __ATOMIC_ACQUIRE);
	if (ready == 0)
		return false;

	/* Succeeded: the decoder runs. */
	return true;
}

/* Reports the decoder's class (0 without a decoder). */
uint32_t
nvrtx_nvdec_class_of(
	const struct nvrtx_gpu *gpu)
{
	/* No state, no class. */
	if (gpu->nvdec == NULL)
		return 0U;

	/* Succeeded: the class the channel's object has. */
	return gpu->nvdec->nvdec_class;
}

/*
 * Runs one push buffer segment on the driver's channel and waits for it.
 *
 * The segment is length bytes at push_va in the work channel's space.
 * Returns ENODEV without a running channel of the driver's, EINVAL for an
 * empty or misaligned segment, ETIMEDOUT when the decoder did not finish
 * within timeout_us (the channel is then taken out of use: a later picture
 * would queue behind the one that hangs).
 */
int
nvrtx_nvdec_run(
	struct nvrtx_gpu *gpu,
	uint64_t push_va,
	size_t length,
	uint32_t timeout_us)
{
	struct nvrtx_nvdec_state *nvdec;
	uint32_t fence;
	uint32_t seen;
	int ready;
	int error;

	/* Takes the decoder's state, which may not exist. */
	nvdec = gpu->nvdec;

	/* No state, no decoder. */
	if (nvdec == NULL)
		return ENODEV;

	/* Whole words of one ring entry. */
	if (length == 0U ||
	    (length & 3U) != 0U ||
	    length / 4U > NVRTX_WORK_SEGMENT_WORDS_MAX)
		return EINVAL;

	/* Submits the segment and its fence, then waits for the fence, one picture at a time. */
	mutex_lock(&nvdec->lock);

	error = ENODEV;

	/* Submits only to a decoder that has not been taken out of use, on a channel that stayed. */
	ready = __atomic_load_n(&nvdec->ready, __ATOMIC_ACQUIRE);
	if (ready != 0 && nvdec->driver.guarded == 0)
		error = nvdec_submit(gpu, nvdec, &nvdec->driver, push_va, length, &fence);

	/* Waits for the segment's fence. */
	if (error == 0)
		error = nvdec_wait(nvdec, &nvdec->driver, fence, timeout_us);

	/* A decoder that did not finish is taken out of use, so no later picture queues behind it. */
	if (error == ETIMEDOUT)
		__atomic_store_n(&nvdec->ready, 0, __ATOMIC_RELEASE);

	mutex_unlock(&nvdec->lock);

	/* Reports a decoder that is not running or did not finish. */
	if (error == ETIMEDOUT) {
		seen = nvdec_semaphore(&nvdec->driver);
		nvrtx_stage_mark("nvdec: a picture did not finish (fence %u, semaphore %08x); the decoder is off", (unsigned)fence,
		    (unsigned)seen);
	}

	/* Propagates the failure of the segment. */
	if (error != 0)
		return error;

	/* Succeeded: the decoder has finished the segment. */
	return 0;
}

/*
 * Runs one push buffer segment on a session's channel and waits for it.
 *
 * The segment is length bytes at push_va in the channel's space.  A picture
 * that does not finish within timeout_us, or during which the GSP reports
 * the channel's error, takes the channel out of use and, when may_stop is
 * set, stops it on the GPU before any other channel's picture is put on the
 * decoder; a channel that cannot be stopped, and that the GSP did not report,
 * is kept and takes the whole decoder out of use.  The stop waits for the resource
 * manager up to its call's time.  Returns ENODEV without a running decoder
 * or a channel that takes pictures, EINVAL for an empty or misaligned
 * segment, ETIMEDOUT for a picture that did not finish.
 */
int
nvrtx_nvdec_channel_run(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel,
	uint64_t push_va,
	size_t length,
	uint32_t timeout_us,
	bool may_stop)
{
	struct nvrtx_nvdec_state *nvdec;
	uint32_t fence;
	uint32_t seen;
	bool reported;
	int ready;
	int error;

	/* Takes the decoder's state, which may not exist. */
	nvdec = gpu->nvdec;

	/* No state, no decoder. */
	if (nvdec == NULL)
		return ENODEV;

	/* Whole words of one ring entry. */
	if (length == 0U ||
	    (length & 3U) != 0U ||
	    length / 4U > NVRTX_WORK_SEGMENT_WORDS_MAX)
		return EINVAL;

	/* Submits the segment and its fence, then waits for the fence, one picture at a time. */
	mutex_lock(&nvdec->lock);

	error = ENODEV;

	/* A channel the GSP reported takes no more pictures. */
	reported = nvdec_reported(nvdec, channel);
	if (reported)
		channel->dead = 1;

	/* Submits only to a decoder in use, on a channel that takes pictures. */
	ready = __atomic_load_n(&nvdec->ready, __ATOMIC_ACQUIRE);
	if (ready != 0 &&
	    channel->dead == 0 &&
	    channel->kept == 0)
		error = nvdec_submit(gpu, nvdec, channel, push_va, length, &fence);

	/* Waits for the segment's fence. */
	if (error == 0)
		error = nvdec_wait(nvdec, channel, fence, timeout_us);

	/* A channel whose picture did not finish is taken off the decoder before anything else runs. */
	if (error == ETIMEDOUT) {
		channel->dead = 1;
		nvdec_halt(gpu, nvdec, channel, may_stop);
	}

	mutex_unlock(&nvdec->lock);

	/* Reports a picture that did not finish. */
	if (error == ETIMEDOUT) {
		seen = nvdec_semaphore(channel);
		nvrtx_stage_mark("nvdec: channel %u: a picture did not finish (fence %u, semaphore %08x)", (unsigned)channel->chid,
		    (unsigned)fence, (unsigned)seen);
	}

	/* Propagates the failure of the segment. */
	if (error != 0)
		return error;

	/* Succeeded: the decoder has finished the segment. */
	return 0;
}

/*
 * Finds the decoder: its class for the GPU's family, its runlist and
 * engine descriptor in the device information table the first channel
 * read, and its engine context's size.
 */
static int
nvdec_find(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec)
{
	uint8_t *params;
	const uint8_t *reply;
	size_t reply_length;
	int error;

	/* The family's class. */
	nvdec->nvdec_class = nvrtx_nvdec_class(gpu->identity.chip.family);
	if (nvdec->nvdec_class == 0U) {
		nvrtx_stage_mark("nvdec-channel fail: no decoder class for this family");
		return ENODEV;
	}

	/* The decoder's runlist and descriptor. */
	if (gpu->engine.pick.nvdec_found == 0U) {
		nvrtx_stage_mark("nvdec-channel fail: no decoder in the device information table");
		return ENODEV;
	}

	/* Keeps the runlist and the descriptor the table gave. */
	nvdec->runlist = gpu->engine.pick.nvdec_runlist;
	nvdec->engine_descriptor = gpu->engine.pick.nvdec_descriptor;

	/* Allocates the parameters of the falcon query. */
	params = kern_calloc(1U, NVRTX_FALCON_INFO_PARAMS_BYTES);
	if (params == NULL)
		return ENOMEM;

	/* Asks the resource manager for the falcons it made, and their contexts' sizes. */
	error = nvrtx_rm_control(gpu,
	    gpu->internal_client,
	    gpu->internal_subdevice,
	    NVRTX_CTL_FALCON_INFO,
	    params,
	    NVRTX_FALCON_INFO_PARAMS_BYTES,
	    &reply,
	    &reply_length);
	kern_free(params);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the falcons' list was refused (%d)", error);
		return error;
	}

	/* The decoder's context size; a decoder needs one. */
	error = nvrtx_nvdec_context_bytes(reply, reply_length, nvdec->engine_descriptor, &nvdec->context_bytes);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: engine %x is not among the falcons (%d)", (unsigned)nvdec->engine_descriptor, error);
		return error;
	}

	/* Refuses an engine whose context has no size. */
	if (nvdec->context_bytes == 0U) {
		nvrtx_stage_mark("nvdec-channel fail: engine %x has no context size", (unsigned)nvdec->engine_descriptor);
		return ENODEV;
	}

	/* The decoder found, by the table's entry. */
	nvrtx_stage_mark("nvdec-channel: decoder engine %x on runlist %u", (unsigned)nvdec->engine_descriptor, (unsigned)nvdec->runlist);

	/* Succeeded: the decoder is known. */
	return 0;
}

/* Names a channel of the decoder under a number (0 for the driver's), in a space, before anything is made for it. */
static void
nvdec_name(
	struct nvrtx_nvdec_channel *channel,
	struct nvrtx_space *space,
	uint32_t number,
	int guarded)
{
	channel->space = space;
	channel->chid = NVRTX_WORK_DECODER_CHID + number;
	channel->handle_channel = NVRTX_WORK_DECODER_HANDLE_CHANNEL + number;
	channel->handle_object = NVRTX_WORK_DECODER_HANDLE_OBJECT + number;
	channel->guarded = guarded;
}

/*
 * Makes a named channel: its memory, the channel, its context and the
 * decoder's object.  A failure leaves what was made to be taken down (or,
 * with kept set, to stay).
 */
static int
nvdec_make(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel)
{
	int error;

	/* Makes the memory the channel needs. */
	error = nvdec_memory(gpu, nvdec, channel);
	if (error != 0)
		return error;

	/* Makes the channel on the decoder's runlist. */
	error = nvdec_channel(gpu, channel);
	if (error != 0)
		return error;

	/* Promotes the engine context to the channel. */
	error = nvdec_context(gpu, channel);
	if (error != 0)
		return error;

	/* Allocates the decoder object on the channel. */
	error = nvdec_object(gpu, nvdec, channel);
	if (error != 0)
		return error;

	/* Succeeded: the channel is made. */
	return 0;
}

/*
 * Makes the channel's memory: the VRAM block of the instance block and
 * USERD, the engine context, the system-memory pages (mapped into the
 * space) and the method buffer.
 */
static int
nvdec_memory(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel)
{
	uint8_t *instance;
	int error;

	/* The VRAM block of the instance block and USERD, cleared. */
	error = nvrtx_bo_alloc(gpu, NVDEC_BLOCK_BYTES, NVDEC_BLOCK_BYTES, &channel->block);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: no VRAM for the instance block (%d)", error);
		return error;
	}

	/* Marks the block made, so the release frees it, then zeroes it. */
	channel->block_made = 1;
	error = nvrtx_vram_zero(gpu, channel->block.vram, (size_t)NVDEC_BLOCK_BYTES);
	if (error != 0)
		return error;

	/* The instance block names the space's tables. */
	instance = kern_calloc(1U, NVRTX_INSTANCE_BYTES);
	if (instance == NULL)
		return ENOMEM;

	/* Builds the instance block from the space's root and writes it. */
	nvrtx_mmu_instance(instance, channel->space->root, NVDEC_VA_LIMIT);
	error = nvrtx_vram_write(gpu, channel->block.vram + NVDEC_INSTANCE_AT, instance, NVRTX_INSTANCE_BYTES);
	kern_free(instance);
	if (error != 0)
		return error;

	/* The engine context, in the space. */
	error = nvdec_context_memory(gpu, nvdec, channel);
	if (error != 0)
		return error;

	/* The ring, the semaphore and the push buffers, in the space. */
	error = nvdec_pages(gpu, channel);
	if (error != 0)
		return error;

	/* The method buffer, as large as the resource manager asked for the first channel's. */
	error = nvrtx_buffer_alloc(gpu, gpu->engine.methods_size, &channel->methods);
	if (error != 0)
		return error;

	/* Succeeded: the memory is in place. */
	return 0;
}

/*
 * Makes the engine context (cleared) and maps it into the space, privileged
 * for a channel of a session's kind.  A map that may have left entries keeps
 * the channel.
 */
static int
nvdec_context_memory(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel)
{
	enum nvrtx_space_access access;
	uint64_t context_size;
	int error;

	/* A decoder without a context has none. */
	if (nvdec->context_bytes == 0U)
		return 0;

	/* The VRAM of the context. */
	context_size = nvdec_round(nvdec->context_bytes, NVDEC_CONTEXT_ALIGN);
	error = nvrtx_bo_alloc(gpu, context_size, NVDEC_CONTEXT_ALIGN, &channel->context);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: no VRAM for the engine context (%d)", error);
		return error;
	}

	/* Marks the context made, so the release frees it, then zeroes it. */
	channel->context_made = 1;
	error = nvrtx_vram_zero(gpu, channel->context.vram, (size_t)context_size);
	if (error != 0)
		return error;

	/* Maps the context into the space; only the engine reaches a session's kind's. */
	access = NVRTX_SPACE_WRITE;
	if (channel->guarded != 0)
		access = NVRTX_SPACE_PRIVILEGED;
	error = nvrtx_space_map_vram(gpu, channel->space, channel->context.vram, context_size, access, &channel->context_va);
	if (error == EBUSY)
		channel->kept = 1;
	if (error != 0)
		return error;

	/* Marks the context mapped, so the take-down unmaps it. */
	channel->context_mapped = 1;
	return 0;
}

/*
 * Makes the system-memory page of the ring and the driver's push buffers,
 * which holds the semaphore too, unless the channel is of a session's kind:
 * its ring and push buffers are then read-only to its work, which the CPU
 * alone writes, and the semaphore has a written page of its own.  A map that
 * may have left entries keeps the channel.
 */
static int
nvdec_pages(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	enum nvrtx_space_access access;
	uint64_t page;
	int error;

	/* The page of the ring and the push buffers. */
	error = nvrtx_buffer_alloc(gpu, NVRTX_GSP_PAGE_SIZE, &channel->page);
	if (error != 0)
		return error;

	/* Maps it into the space. */
	access = NVRTX_SPACE_WRITE;
	if (channel->guarded != 0)
		access = NVRTX_SPACE_READ_ONLY;
	page = channel->page.dma.device_address;
	error = nvrtx_space_map_system(gpu, channel->space, &page, 1U, access, &channel->page_va);
	if (error == EBUSY)
		channel->kept = 1;
	if (error != 0)
		return error;

	/* Marks the page mapped, so the take-down unmaps it. */
	channel->page_mapped = 1;

	/* Without a page of its own the semaphore lies in this one. */
	if (channel->guarded == 0) {
		channel->semaphore_va = channel->page_va + NVDEC_SEMAPHORE_AT;
		channel->semaphore_word = (volatile uint32_t *)((uint8_t *)channel->page.dma.address + NVDEC_SEMAPHORE_AT);
		return 0;
	}

	/* The semaphore's page. */
	error = nvrtx_buffer_alloc(gpu, NVRTX_GSP_PAGE_SIZE, &channel->semaphore);
	if (error != 0)
		return error;

	/* Maps it into the space, written by the decoder's releases. */
	page = channel->semaphore.dma.device_address;
	error = nvrtx_space_map_system(gpu, channel->space, &page, 1U, NVRTX_SPACE_WRITE, &channel->semaphore_page_va);
	if (error == EBUSY)
		channel->kept = 1;
	if (error != 0)
		return error;

	/* Marks it mapped, so the take-down unmaps it. */
	channel->semaphore_mapped = 1;
	channel->semaphore_va = channel->semaphore_page_va;
	channel->semaphore_word = (volatile uint32_t *)channel->semaphore.dma.address;
	return 0;
}

/*
 * Makes the channel on the decoder's engine in its space, binds it to the
 * decoder and lets the scheduler run it.
 *
 * Procedure referenced: Linux v6.19
 * drivers/gpu/drm/nouveau/nvkm/subdev/gsp/rm/r535/fifo.c (r535_chan_alloc,
 * then the bind and the schedule before the engine's context).
 */
static int
nvdec_channel(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	struct nvrtx_channel_setup setup;
	uint8_t *params;
	uint8_t control[NVRTX_BIND_PARAMS_BYTES + NVRTX_SCHEDULE_PARAMS_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	int error;

	/* The channel on the decoder's engine, its ring at the start of the page. */
	setup.ring_va = channel->page_va + NVDEC_RING_AT;
	setup.ring_entries = NVDEC_RING_ENTRIES;
	setup.chid = channel->chid;
	setup.space = channel->space->handle;
	setup.engine = NVRTX_ENGINE_NVDEC0;
	setup.privileged = 0U;
	setup.instance = channel->block.vram + NVDEC_INSTANCE_AT;
	setup.userd = channel->block.vram + NVDEC_USERD_AT;
	setup.methods = channel->methods.dma.device_address;
	setup.methods_size = gpu->engine.methods_size;

	/* Allocates the channel's parameters. */
	params = kern_malloc(NVRTX_CHANNEL_PARAMS_BYTES);
	if (params == NULL)
		return ENOMEM;

	/* Describes the channel to the resource manager and allocates it. */
	nvrtx_channel_params(params, &setup);
	error = nvrtx_rm_allocate(gpu, NVRTX_HANDLE_DEVICE, channel->handle_channel, gpu->identity.chip.profile->class_channel, params, NVRTX_CHANNEL_PARAMS_BYTES);
	kern_free(params);

	/* A creation that got no answer may still be carried out, with this memory. */
	if (error == ETIMEDOUT)
		channel->kept = 1;

	/* Reports a channel that was not made. */
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the channel was refused (%d)", error);
		return error;
	}

	/* Marks the channel made, so the take-down frees it. */
	channel->channel_made = 1;

	/* Binds it to the decoder. */
	kern_memset(control, 0, sizeof(control));
	nvrtx_put32(control, 0U, NVRTX_ENGINE_NVDEC0);
	error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, channel->handle_channel, NVRTX_CTL_BIND, control, NVRTX_BIND_PARAMS_BYTES, &reply, &reply_length);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the bind was refused (%d)", error);
		return error;
	}

	/* Lets the scheduler run it. */
	kern_memset(control, 0, sizeof(control));
	control[0] = 1U;
	error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, channel->handle_channel, NVRTX_CTL_SCHEDULE, control, NVRTX_SCHEDULE_PARAMS_BYTES, &reply, &reply_length);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the schedule was refused (%d)", error);
		return error;
	}

	/* Succeeded: the take-down takes the channel off the scheduler before it frees it. */
	channel->scheduled = 1;
	return 0;
}

/* Hands the channel its engine context by its address in the space (a decoder without one is left as it is). */
static int
nvdec_context(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	uint8_t *params;
	const uint8_t *reply;
	size_t reply_length;
	int error;

	/* No context, nothing to promote. */
	if (channel->context_made == 0)
		return 0;

	/* The promote of the context to the subdevice. */
	params = kern_malloc(NVRTX_NVDEC_PROMOTE_BYTES);
	if (params == NULL)
		return ENOMEM;

	/* Fills the promote's parameters and sends them. */
	nvrtx_nvdec_promote_params(params, NVRTX_HANDLE_CLIENT, channel->chid, channel->handle_channel, channel->context_va, channel->context.size);
	error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, NVRTX_HANDLE_SUBDEVICE, NVRTX_CTL_PROMOTE_CONTEXT, params, NVRTX_NVDEC_PROMOTE_BYTES, &reply, &reply_length);
	kern_free(params);
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the context's promote was refused (%d)", error);
		return error;
	}

	/* Succeeded: the channel has its context. */
	return 0;
}

/* Makes the decoder's object on the channel. */
static int
nvdec_object(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel)
{
	uint8_t params[NVRTX_NVDEC_ALLOC_PARAMS_BYTES];
	int error;

	/* The object of the family's class on the first decoder. */
	nvrtx_nvdec_alloc_params(params);
	error = nvrtx_rm_allocate(gpu, channel->handle_channel, channel->handle_object, nvdec->nvdec_class, params, sizeof(params));
	if (error != 0) {
		nvrtx_stage_mark("nvdec-channel fail: the decoder's object was refused (%d)", error);
		return error;
	}

	/* Succeeded: the take-down frees the object before its channel. */
	channel->object_made = 1;
	return 0;
}

/*
 * Runs the channel's first submission: the class on its subchannel, then its
 * fence.  With running set (a session's channel, made once the decoder was
 * ready), a decoder taken out of use since takes nothing (ENODEV).
 */
static int
nvdec_first(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel,
	bool running,
	bool may_stop)
{
	uint8_t *push;
	uint32_t fence;
	uint32_t seen;
	size_t length;
	int ready;
	int error;

	/* The object's push buffer in its place of the page. */
	push = (uint8_t *)channel->page.dma.address + NVDEC_OBJECT_AT;
	length = nvrtx_nvdec_push_object(push, nvdec->nvdec_class);

	/* Opens the channel; the semaphore starts at 0. */
	kern_memset((void *)channel->semaphore_word, 0, 16U);
	channel->put = 0U;
	channel->fence = 0U;

	/* Submits it and waits for its fence. */
	mutex_lock(&nvdec->lock);

	/* The wait for the lock may have outlasted the decoder. */
	ready = __atomic_load_n(&nvdec->ready, __ATOMIC_ACQUIRE);
	if (running && ready == 0) {
		mutex_unlock(&nvdec->lock);
		return ENODEV;
	}

	fence = 0U;
	error = nvdec_submit(gpu, nvdec, channel, channel->page_va + NVDEC_OBJECT_AT, length, &fence);

	/* Waits for the fence once the submission took. */
	if (error == 0)
		error = nvdec_wait(nvdec, channel, fence, NVDEC_FIRST_FENCE_US);

	/* A channel of a session's kind whose fence did not come is taken off the decoder before anything else runs. */
	if (error == ETIMEDOUT && channel->guarded != 0)
		nvdec_halt(gpu, nvdec, channel, may_stop);

	mutex_unlock(&nvdec->lock);

	/* Reports a first fence that did not come. */
	if (error != 0) {
		seen = nvdec_semaphore(channel);
		nvrtx_stage_mark("nvdec-channel fail: the first fence %u did not come (%d, semaphore %08x)", (unsigned)fence, error,
		    (unsigned)seen);
		return error;
	}

	/* Succeeded: the channel ran its first work. */
	return 0;
}

/*
 * Takes a channel off the scheduler, frees its object and the channel in the
 * resource manager and unmaps what it mapped.  Returns how many calls
 * failed.  For a channel of a session's kind a failed free leaves the
 * mappings (the channel may still use them), and a failure to take it off
 * the scheduler is not counted when its free succeeded.
 */
static int
nvdec_take_down(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	uint8_t params[NVRTX_SCHEDULE_PARAMS_BYTES];
	const uint8_t *reply;
	size_t reply_length;
	int schedule_error;
	int channel_freed;
	int failures;
	int error;

	/* Counts the calls that fail. */
	failures = 0;
	schedule_error = 0;
	channel_freed = 0;

	/* Takes the channel off the scheduler. */
	if (channel->scheduled != 0) {
		kern_memset(params, 0, sizeof(params));
		schedule_error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, channel->handle_channel, NVRTX_CTL_SCHEDULE, params, sizeof(params), &reply, &reply_length);
		channel->scheduled = 0;
	}

	/* Frees the decoder's object, then the channel. */
	if (channel->object_made != 0) {
		error = nvrtx_rm_free(gpu, channel->handle_object);
		if (error != 0)
			failures++;
		channel->object_made = 0;
	}

	/* Frees the channel from the resource manager. */
	if (channel->channel_made != 0) {
		error = nvrtx_rm_free(gpu, channel->handle_channel);
		if (error != 0)
			failures++;
		else
			channel_freed = 1;
		channel->channel_made = 0;
	}

	/* A channel that stayed on the scheduler is gone all the same once it is freed (a session's kind); else it counts. */
	if (schedule_error != 0) {
		if (channel->guarded == 0 || channel_freed == 0)
			failures++;
	}

	/* A channel of a session's kind that may still exist keeps what it reaches mapped. */
	if (failures != 0 && channel->guarded != 0)
		return failures;

	/* Gives the semaphore's page's address back. */
	if (channel->semaphore_mapped != 0) {
		error = nvrtx_space_unmap(gpu, channel->space, channel->semaphore_page_va, NVRTX_GSP_PAGE_SIZE);
		if (error != 0)
			failures++;
		channel->semaphore_mapped = 0;
	}

	/* Gives the page's address back. */
	if (channel->page_mapped != 0) {
		error = nvrtx_space_unmap(gpu, channel->space, channel->page_va, NVRTX_GSP_PAGE_SIZE);
		if (error != 0)
			failures++;
		channel->page_mapped = 0;
	}

	/* Unmaps the engine context. */
	if (channel->context_mapped != 0) {
		error = nvrtx_space_unmap(gpu, channel->space, channel->context_va, channel->context.size);
		if (error != 0)
			failures++;
		channel->context_mapped = 0;
	}

	/* Succeeded: the failures, counted. */
	return failures;
}

/* Gives back a channel's memory, once nothing of the GPU reaches it. */
static void
nvdec_memory_free(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel)
{
	/* The system memory. */
	nvrtx_buffer_free(gpu, &channel->page);
	nvrtx_buffer_free(gpu, &channel->semaphore);
	nvrtx_buffer_free(gpu, &channel->methods);

	/* The engine context. */
	if (channel->context_made != 0) {
		nvrtx_bo_free(gpu, &channel->context);
		channel->context_made = 0;
	}

	/* The instance block. */
	if (channel->block_made != 0) {
		nvrtx_bo_free(gpu, &channel->block);
		channel->block_made = 0;
	}
}

/*
 * Stops on the GPU a channel whose picture did not finish, the decoder's
 * lock held, so that no other channel's picture queues behind it: off its
 * runlist at once, waiting for the resource manager up to its call's time.
 * A channel that is not stopped (the stop failed, or the caller may not ask)
 * is kept, and the decoder takes no more pictures; but one whose error the
 * GSP reported is off the decoder already, and its free follows.
 *
 * Procedure referenced: NVIDIA open-gpu-kernel-modules 570.144
 * src/nvidia/src/kernel/gpu/fifo/kernel_channel.c
 * (kchannelCtrlCmdStopChannel_IMPL, sent on to the GSP).
 */
static void
nvdec_halt(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel,
	bool may_stop)
{
	uint8_t params[4];
	const uint8_t *reply;
	size_t reply_length;
	size_t length;
	bool reported;
	int error;

	/* What the channel's picture left in memory is not to be relied on. */
	(void)nvrtx_gpu_submitted(gpu);

	/* The stop, at once. */
	error = EBUSY;
	if (may_stop) {
		kern_memset(params, 0, sizeof(params));
		length = nvrtx_recover_stop_params(params);
		error = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, channel->handle_channel, NVRTX_CTL_STOP_CHANNEL, params, length, &reply, &reply_length);
	}

	/* A stopped channel runs nothing more; its free follows. */
	if (error == 0) {
		nvrtx_stage_mark("nvdec: channel %u stopped", (unsigned)channel->chid);
		return;
	}

	/* One the GSP reported it took off itself, so the refused stop changes nothing. */
	reported = false;
	if (channel->guarded != 0)
		reported = nvdec_reported(nvdec, channel);
	if (reported) {
		nvrtx_stage_mark("nvdec: channel %u: off the decoder after its fault (stop %d)", (unsigned)channel->chid, error);
		return;
	}

	/* One that may still run keeps its memory and the decoder. */
	channel->kept = 1;
	__atomic_store_n(&nvdec->ready, 0, __ATOMIC_RELEASE);
	nvrtx_stage_mark("nvdec: channel %u not stopped (%d); the decoder is off", (unsigned)channel->chid, error);
}

/*
 * Puts a segment and a fence after it on the channel's ring and rings the
 * doorbell.  The caller holds the lock and waits for the fence before the
 * next submission, so the entries and the fence's push buffer are free.
 */
static int
nvdec_submit(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel,
	uint64_t push_va,
	size_t length,
	uint32_t *fence)
{
	uint8_t *fence_push;
	size_t fence_length;
	uint32_t value;
	int error;

	/* The fence's value: the next one, never 0. */
	value = channel->fence + 1U;
	if (value == 0U)
		value = 1U;

	/* The fence's push buffer: a release of the value once the decoder is idle. */
	fence_push = (uint8_t *)channel->page.dma.address + NVDEC_FENCE_AT;
	fence_length = nvrtx_push_fence(fence_push, channel->semaphore_va, value);

	/* The segment, then the fence, then the doorbell: the decoder's runlist and the channel. */
	error = nvdec_ring_put(gpu, channel, push_va, length);

	/* The fence follows the segment on the ring. */
	if (error == 0)
		error = nvdec_ring_put(gpu, channel, channel->page_va + NVDEC_FENCE_AT, fence_length);

	/* Refuses to ring the doorbell for a ring that did not take its entries. */
	if (error != 0)
		return error;

	/* Rings the doorbell, so the engine reads the ring. */
	nvrtx_wr32(gpu, NVDEC_REG_DOORBELL, (nvdec->runlist << 16) | channel->chid);
	(void)nvrtx_gpu_submitted(gpu);

	/* Succeeded: the semaphore reaches the value once the segment is done. */
	channel->fence = value;
	*fence = value;
	return 0;
}

/* Writes one ring entry and moves the put in USERD past it. */
static int
nvdec_ring_put(
	struct nvrtx_gpu *gpu,
	struct nvrtx_nvdec_channel *channel,
	uint64_t va,
	size_t length)
{
	uint8_t put[4];
	uint8_t *entry;
	uint32_t next;
	int error;

	/* The entry, written before the put that hands it to the GPU. */
	entry = (uint8_t *)channel->page.dma.address + NVDEC_RING_AT + (size_t)channel->put * 8U;
	nvrtx_ring_entry(entry, va, (uint32_t)(length / 4U));
	__atomic_thread_fence(__ATOMIC_SEQ_CST);

	/* The ring's put in USERD, wrapping at the ring's end. */
	next = (channel->put + 1U) % NVDEC_RING_ENTRIES;
	nvrtx_put32(put, 0U, next);
	error = nvrtx_vram_write(gpu, channel->block.vram + NVDEC_USERD_AT + NVDEC_USERD_RING_PUT, put, sizeof(put));
	if (error != 0)
		return error;

	/* Succeeded: the next entry is the one after it. */
	channel->put = next;
	return 0;
}

/*
 * Waits until the channel's semaphore has reached a fence, up to a time
 * measured in microseconds: the first 2 ms without a pause, then between
 * sleeps.  A report on a session's channel ends the wait at once, as
 * ETIMEDOUT: its fence does not come.
 */
static int
nvdec_wait(
	const struct nvrtx_nvdec_state *nvdec,
	struct nvrtx_nvdec_channel *channel,
	uint32_t fence,
	uint32_t timeout_us)
{
	uint64_t start;
	uint64_t spent;
	uint32_t seen;
	bool passed;
	bool reported;

	/* Looks until the fence has passed or the time, measured, is spent. */
	start = nvrtx_now_us();
	for (;;) {
		seen = nvdec_semaphore(channel);
		passed = nvrtx_work_fence_passed(seen, fence);
		if (passed)
			break;

		/* A reported channel was taken off the decoder. */
		reported = false;
		if (channel->guarded != 0)
			reported = nvdec_reported(nvdec, channel);
		if (reported)
			return ETIMEDOUT;

		/* Gives up on a segment that has taken longer than the caller allows. */
		spent = nvrtx_now_us() - start;
		if (spent > timeout_us)
			return ETIMEDOUT;

		/* Spins at first; else it looks again after a sleep. */
		if (spent < NVDEC_SPIN_US) {
			atomic_spin_hint();
		} else {
			kern_usleep_range(NVDEC_POLL_US, NVDEC_POLL_US * 2U);
		}
	}

	/* Succeeded: the work before the fence is done. */
	return 0;
}

/* Reads the value the channel's fences released last. */
static uint32_t
nvdec_semaphore(
	const struct nvrtx_nvdec_channel *channel)
{
	/* Succeeded: what the decoder last released. */
	return *channel->semaphore_word;
}

/* Reports whether the GSP reported an error on a session's channel. */
static bool
nvdec_reported(
	const struct nvrtx_nvdec_state *nvdec,
	const struct nvrtx_nvdec_channel *channel)
{
	uint32_t number;
	uint32_t reported;

	/* The session's number of the channel. */
	number = channel->chid - NVRTX_WORK_DECODER_CHID;
	reported = __atomic_load_n(&nvdec->reported[number], __ATOMIC_ACQUIRE);
	if (reported == 0U)
		return false;

	/* Succeeded: the GSP reported it. */
	return true;
}

/*
 * Asks the resource manager once to stop the boot check's channel, which runs
 * nothing, before its free, and logs the answer: a session's picture that
 * does not finish is ended by the same call.  The answer changes nothing of
 * the check.
 */
static void
nvdec_stop_probe(
	struct nvrtx_gpu *gpu,
	const struct nvrtx_nvdec_channel *channel)
{
	uint8_t params[4];
	const uint8_t *reply;
	size_t reply_length;
	size_t length;
	int answer;

	/* The stop a halt sends. */
	kern_memset(params, 0, sizeof(params));
	length = nvrtx_recover_stop_params(params);
	answer = nvrtx_rm_control(gpu, NVRTX_HANDLE_CLIENT, channel->handle_channel, NVRTX_CTL_STOP_CHANNEL, params, length, &reply, &reply_length);

	/* The answer, for the log. */
	nvrtx_stage_mark("nvdec-channel: stop of the idle channel %u answered %d", (unsigned)channel->chid, answer);
}

/* Rounds a value up to a boundary that is a power of two. */
static uint64_t
nvdec_round(
	uint64_t value,
	uint64_t boundary)
{
	/* Succeeded: the rounded value. */
	return (value + boundary - 1U) & ~(boundary - 1U);
}
