/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Context images and ring commands (see lrc.h).
 */

#include "lrc.h"

#include <uapi/errno.h>

/* The words of an image's status page, before its register state. */
#define XE_LRC_STATUS_WORDS		(XE_LRC_STATUS_BYTES / 4U)

/* The bits of a masked register's value that say which bits the write changes. */
#define XE_LRC_MASK_SHIFT		16U

/* The most registers one register load command of the driver's carries. */
#define XE_RING_LOAD_MAX		62U

static unsigned xe_ring_pipe_control(uint32_t *words, unsigned index, uint32_t flags0, uint32_t flags1, uint32_t address, uint32_t value);
static unsigned xe_ring_render_job(const struct xe_ring_job *job, uint32_t *words);
static unsigned xe_ring_simple_job(const struct xe_ring_job *job, uint32_t *words);
static unsigned xe_ring_work(const struct xe_ring_job *job, uint32_t *words, unsigned index);

/*
 * Writes a new context image's register loads.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (empty_lrc_data(), set_offsets(), set_context_control(),
 * reset_stop_ring()).
 */
int
drv_xe_lrc_build_default(
	const struct xe_context_layout *layout,
	unsigned hw_class,
	uint32_t mmio_base,
	uint32_t *image,
	size_t words)
{
	const struct xe_lrc_step *step;
	uint32_t *state;
	size_t state_words;
	size_t index;
	unsigned step_index;
	unsigned register_index;

	/* A class without an image takes no context. */
	if (hw_class >= XE_HW_CLASS_COUNT || layout->image_bytes[hw_class] == 0U)
		return EINVAL;
	if (words * 4U < layout->image_bytes[hw_class])
		return E2BIG;

	/* Starts from an image of zeros: no status, no saved state. */
	for (index = 0U; index < words; index++)
		image[index] = 0U;

	state = image + XE_LRC_STATUS_WORDS;
	state_words = layout->image_bytes[hw_class] / 4U - XE_LRC_STATUS_WORDS;

	/* Writes each step: the words it leaves, then its load command and register offsets. */
	index = 0U;
	for (step_index = 0U; step_index < layout->step_count[hw_class]; step_index++) {
		step = &layout->steps[hw_class][step_index];
		index += step->skip;

		/* A step without registers only leaves words. */
		if (step->count == 0U)
			continue;

		/* The command, its registers' offsets and the words their values take must fit. */
		if (index + 1U + 2U * (size_t)step->count >= state_words)
			return E2BIG;

		state[index] = XE_MI_LOAD_REGISTERS | XE_MI_LOAD_ENGINE_RELATIVE | (2U * step->count - 1U);
		if (step->posted != 0U)
			state[index] |= XE_MI_LOAD_POSTED;
		index++;

		/* Each register's absolute offset, then the word its value takes. */
		for (register_index = 0U; register_index < step->count; register_index++) {
			state[index] = mmio_base + step->registers[register_index];
			index += 2U;
		}
	}

	/* The loads end where the engine state begins. */
	if (index >= state_words)
		return E2BIG;
	state[index] = XE_MI_BATCH_END | 1U;

	/* No synchronous switch, and no restore from an image that holds no engine state yet. */
	state[XE_LRC_WORD_CONTROL] = ((XE_LRC_CONTROL_NO_SYNC_SWITCH | XE_LRC_CONTROL_NO_RESTORE) << XE_LRC_MASK_SHIFT) |
				     XE_LRC_CONTROL_NO_SYNC_SWITCH |
				     XE_LRC_CONTROL_NO_RESTORE;

	/* The ring is not stopped once the context loads. */
	state[XE_LRC_WORD_MODE] &= ~XE_LRC_MODE_STOP;
	state[XE_LRC_WORD_MODE] |= XE_LRC_MODE_STOP << XE_LRC_MASK_SHIFT;

	/* Succeeded: the image's loads name the engine's registers. */
	return 0;
}

/*
 * Sets a context image's ring.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_lrc_init(): the ring's start, head, tail and control, and the
 * timestamps); Linux 7.2 drivers/gpu/drm/xe/xe_lrc.c lines 1571 to 1574
 * (the timestamp's high half only with has_64bit_timestamp).
 */
void
drv_xe_lrc_set_ring(
	const struct xe_context_layout *layout,
	uint32_t *image,
	uint32_t ring_address,
	uint32_t ring_bytes,
	uint32_t head,
	uint32_t tail)
{
	uint32_t *state;

	state = image + XE_LRC_STATUS_WORDS;

	/* The ring's place, where the engine reads and stops, and its size less a page with the valid bit. */
	state[XE_LRC_WORD_RING_START] = ring_address;
	state[XE_LRC_WORD_RING_HEAD] = head & XE_LRC_RING_OFFSET_MASK;
	state[XE_LRC_WORD_RING_TAIL] = tail & XE_LRC_RING_OFFSET_MASK;
	state[XE_LRC_WORD_RING_CONTROL] = (ring_bytes - XE_LRC_STATUS_BYTES) | XE_LRC_RING_VALID;

	/* The context has run for no time yet; its high half is there only for an IP with a 64-bit timestamp. */
	state[XE_LRC_WORD_TIMESTAMP] = 0U;
	if (layout->timestamp_high_word != 0U)
		state[layout->timestamp_high_word] = 0U;
}

/*
 * Sets a context image's ring tail.
 */
void
drv_xe_lrc_set_tail(
	uint32_t *image,
	uint32_t tail)
{
	/* The engine runs the ring up to the new tail. */
	image[XE_LRC_STATUS_WORDS + XE_LRC_WORD_RING_TAIL] = tail & XE_LRC_RING_OFFSET_MASK;
}

/*
 * Reads a context image's ring head.
 */
uint32_t
drv_xe_lrc_head(
	const uint32_t *image)
{
	uint32_t head;

	/* The head the engine saved when the context last stopped. */
	head = image[XE_LRC_STATUS_WORDS + XE_LRC_WORD_RING_HEAD] & XE_LRC_RING_OFFSET_MASK;

	/* The byte offset. */
	return head;
}

/*
 * Sets the page tables a context runs in.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_lrc_set_ppgtt(), xe_lrc_init(): the address space ID); Linux 7.2
 * drivers/gpu/drm/xe/xe_lrc.c lines 1589 and 1590 (the address space ID
 * only with has_asid).
 */
void
drv_xe_lrc_set_page_tables(
	const struct xe_context_layout *layout,
	uint32_t *image,
	uint64_t root,
	uint32_t address_space)
{
	uint32_t *state;

	state = image + XE_LRC_STATUS_WORDS;

	/* The root table's address, high word first, and the address space's ID where the IP has one. */
	state[XE_LRC_WORD_TABLE_HIGH] = (uint32_t)(root >> 32);
	state[XE_LRC_WORD_TABLE_LOW] = (uint32_t)root;
	if (layout->address_space_word != 0U)
		state[layout->address_space_word] = address_space;
}

/*
 * Builds a context's descriptor.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_lrc_init(): the descriptor of graphics 12.50 on, which names no
 * engine; xe_lrc_descriptor()).
 */
uint64_t
drv_xe_lrc_descriptor(
	uint32_t image_address,
	unsigned page_tables)
{
	uint64_t descriptor;

	/* A valid context in the legacy 64-bit mode, at its image's page. */
	descriptor = XE_LRC_DESCRIPTOR_VALID | XE_LRC_DESCRIPTOR_LEGACY_64;
	descriptor |= image_address & 0xfffff000U;

	/* A context in page tables of its own says so. */
	if (page_tables != 0U)
		descriptor |= XE_LRC_DESCRIPTOR_PAGE_TABLES;

	/* The descriptor. */
	return descriptor;
}

/*
 * Writes a register load.
 */
unsigned
drv_xe_ring_load_registers(
	const uint32_t *offsets,
	const uint32_t *values,
	unsigned count,
	uint32_t *words,
	unsigned capacity)
{
	unsigned index;
	unsigned register_index;

	/* A load needs registers, at most the driver's bound, and room for its command and pairs. */
	if (count == 0U || count > XE_RING_LOAD_MAX)
		return 0U;
	if (capacity < 1U + 2U * count)
		return 0U;

	/* The command, then each register's offset and value. */
	index = 0U;
	words[index++] = XE_MI_LOAD_REGISTERS | (2U * count - 1U);
	for (register_index = 0U; register_index < count; register_index++) {
		words[index++] = offsets[register_index];
		words[index++] = values[register_index];
	}

	/* The words written. */
	return index;
}

/*
 * Writes a render golden image's 3D state commands: each command's first
 * word with its length, and zeros for the rest.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_lrc.c
 * (xe_lrc_emit_hwe_state_instructions()).
 */
unsigned
drv_xe_ring_render_state(
	const struct xe_context_layout *layout,
	uint32_t *words,
	unsigned capacity)
{
	const struct xe_lrc_state_command *command;
	unsigned index;
	unsigned command_index;
	unsigned word;

	/* Writes each command, its length less two in its first word. */
	index = 0U;
	for (command_index = 0U; command_index < layout->render_state_count; command_index++) {
		command = &layout->render_state[command_index];
		if (command->words < 2U || index + command->words > capacity)
			return 0U;

		words[index] = command->header | (uint32_t)(command->words - 2U);
		for (word = 1U; word < command->words; word++)
			words[index + word] = 0U;

		index += command->words;
	}

	/* The words written. */
	return index;
}

/*
 * Writes the commands of one job.
 */
unsigned
drv_xe_ring_job(
	const struct xe_ring_job *job,
	uint32_t *words,
	unsigned capacity)
{
	unsigned count;

	/* The job's commands must fit next to its inline commands. */
	if (capacity < XE_RING_JOB_WORDS_MAX + job->inline_count)
		return 0U;

	/* The render and compute engines flush through pipe controls; the others through a flush. */
	switch (job->hw_class) {
	case XE_HW_CLASS_RENDER:
	case XE_HW_CLASS_COMPUTE:
		/* The pipe's caches are invalidated before and flushed after. */
		count = xe_ring_render_job(job, words);
		break;
	case XE_HW_CLASS_COPY:
	case XE_HW_CLASS_VIDEO:
	case XE_HW_CLASS_ENHANCE:
		/* A flush after the work writes the seqno. */
		count = xe_ring_simple_job(job, words);
		break;
	default:
		/* The security engine takes no job of the driver's. */
		return 0U;
	}

	/* The ring's tail stays on an even word. */
	if ((count & 1U) != 0U)
		words[count++] = XE_MI_NOOP;

	/* The words written. */
	return count;
}

/*
 * Copies words into a ring.
 */
uint32_t
drv_xe_ring_copy(
	uint32_t *ring,
	uint32_t ring_bytes,
	uint32_t tail,
	const uint32_t *words,
	unsigned count)
{
	uint32_t ring_words;
	uint32_t index;
	unsigned word;

	/* Writes word by word, wrapping at the ring's end. */
	ring_words = ring_bytes / 4U;
	index = (tail / 4U) & (ring_words - 1U);
	for (word = 0U; word < count; word++) {
		ring[index] = words[word];
		index = (index + 1U) & (ring_words - 1U);
	}

	/* The new tail in bytes. */
	return index * 4U;
}

/*
 * Reports whether a seqno has been reached.
 */
int
drv_xe_seqno_passed(
	uint32_t written,
	uint32_t seqno)
{
	int32_t distance;

	/* The written seqno is at or past the one asked about, within half the count's range. */
	distance = (int32_t)(written - seqno);
	if (distance >= 0)
		return 1;

	/* Not reached yet. */
	return 0;
}

/* Writes one six-word pipe control at index and returns the index after it. */
static unsigned
xe_ring_pipe_control(
	uint32_t *words,
	unsigned index,
	uint32_t flags0,
	uint32_t flags1,
	uint32_t address,
	uint32_t value)
{
	/* The command with its first flags, the second flags, the address and the value. */
	words[index++] = XE_PIPE_CONTROL | flags0;
	words[index++] = flags1;
	words[index++] = address;
	words[index++] = 0U;
	words[index++] = value;
	words[index++] = 0U;

	/* The index after the command. */
	return index;
}

/*
 * Writes a render or compute job: the preparser held while the caches are
 * invalidated, the work, then the caches flushed and the seqno written
 * once the pipe is idle.  A compute engine has no 3D pipeline, so the 3D
 * bits are left out.  A depth-only flush comes before the closing flush
 * where the IP needs it.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ring_ops.c
 * (__emit_job_gen12_render_compute(), emit_pipe_invalidate(),
 * emit_render_cache_flush(), emit_pipe_imm_ggtt(), emit_user_interrupt());
 * Linux 7.2 drivers/gpu/drm/xe/xe_ring_ops.c lines 211 to 243
 * (emit_render_cache_flush(): lines 218 to 220).
 */
static unsigned
xe_ring_render_job(
	const struct xe_ring_job *job,
	uint32_t *words)
{
	uint32_t flags0;
	uint32_t flags1;
	unsigned index;

	/* Holds the preparser while the caches are invalidated. */
	index = 0U;
	words[index++] = XE_MI_ARB_CHECK | XE_MI_ARB_PREPARSER | 1U;

	flags1 = XE_PIPE_CS_STALL |
		 XE_PIPE_COMMAND_INVALIDATE |
		 XE_PIPE_INSTRUCTION_INVALIDATE |
		 XE_PIPE_TEXTURE_INVALIDATE |
		 XE_PIPE_VF_INVALIDATE |
		 XE_PIPE_CONSTANT_INVALIDATE |
		 XE_PIPE_STATE_INVALIDATE |
		 XE_PIPE_QW_WRITE |
		 XE_PIPE_STORE_INDEX;
	if (job->hw_class == XE_HW_CLASS_COMPUTE)
		flags1 &= ~XE_PIPE_3D_ONLY;

	flags0 = 0U;
	if ((flags1 & XE_PIPE_VF_INVALIDATE) != 0U)
		flags0 = XE_PIPE0_L3_READ_ONLY_INVALIDATE;

	index = xe_ring_pipe_control(words, index, flags0, flags1, XE_LRC_SCRATCH_OFFSET, 0U);
	words[index++] = XE_MI_ARB_CHECK | XE_MI_ARB_PREPARSER;

	/* The work, which is not preempted once done until its seqno is written. */
	index = xe_ring_work(job, words, index);
	words[index++] = XE_MI_ARB_ON_OFF;

	/* A depth-only flush before the closing one, where the IP needs it. */
	if (job->depth_flush_first != 0U)
		index = xe_ring_pipe_control(words, index, 0U, XE_PIPE_DEPTH_FLUSH, XE_LRC_SCRATCH_OFFSET, 0U);

	/* Flushes the caches the work wrote through. */
	flags0 = XE_PIPE0_HDC_FLUSH;
	if (job->untyped_flush != 0U)
		flags0 |= XE_PIPE0_UNTYPED_FLUSH;

	flags1 = XE_PIPE_CS_STALL |
		 XE_PIPE_TILE_FLUSH |
		 XE_PIPE_RENDER_FLUSH |
		 XE_PIPE_DEPTH_FLUSH |
		 XE_PIPE_DC_FLUSH |
		 XE_PIPE_FLUSH_ENABLE;
	if (job->hw_class == XE_HW_CLASS_COMPUTE)
		flags1 &= ~XE_PIPE_3D_ONLY;

	index = xe_ring_pipe_control(words, index, flags0, flags1, 0U, 0U);

	/* Writes the seqno through the GGTT once the pipe is idle. */
	index = xe_ring_pipe_control(words,
				     index,
				     0U,
				     XE_PIPE_CS_STALL | XE_PIPE_GLOBAL_GTT | XE_PIPE_QW_WRITE | XE_PIPE_FLUSH_ENABLE,
				     job->seqno_address,
				     job->seqno);

	/* Raises the user interrupt and lets the engine be preempted again. */
	words[index++] = XE_MI_USER_INTERRUPT;
	words[index++] = XE_MI_ARB_ON_OFF | XE_MI_ARB_ENABLE;
	words[index++] = XE_MI_ARB_CHECK;

	/* The words written. */
	return index;
}

/*
 * Writes a copy or video job: the work, then a flush that writes the seqno
 * through the GGTT.
 *
 * Procedure referenced: Linux 6.18.67 drivers/gpu/drm/xe/xe_ring_ops.c
 * (__emit_job_gen12_simple(), emit_flush_imm_ggtt(), emit_user_interrupt()).
 */
static unsigned
xe_ring_simple_job(
	const struct xe_ring_job *job,
	uint32_t *words)
{
	unsigned index;

	/* The work, which is not preempted once done until its seqno is written. */
	index = xe_ring_work(job, words, 0U);
	words[index++] = XE_MI_ARB_ON_OFF;

	/* Flushes and writes the seqno through the GGTT. */
	words[index++] = XE_MI_FLUSH | XE_MI_FLUSH_STORE | XE_MI_FLUSH_ONE_WORD;
	words[index++] = job->seqno_address | XE_MI_FLUSH_GGTT_ADDRESS;
	words[index++] = 0U;
	words[index++] = job->seqno;

	/* Raises the user interrupt and lets the engine be preempted again. */
	words[index++] = XE_MI_USER_INTERRUPT;
	words[index++] = XE_MI_ARB_ON_OFF | XE_MI_ARB_ENABLE;
	words[index++] = XE_MI_ARB_CHECK;

	/* The words written. */
	return index;
}

/* Writes a job's inline commands and its batch start at index and returns the index after them. */
static unsigned
xe_ring_work(
	const struct xe_ring_job *job,
	uint32_t *words,
	unsigned index)
{
	unsigned word;

	/* The inline commands, as they are. */
	for (word = 0U; word < job->inline_count; word++)
		words[index++] = job->inline_words[word];

	/* A batch the engine runs and returns from. */
	if (job->batch_address != 0U) {
		words[index] = XE_MI_BATCH_START | XE_MI_BATCH_START_WORDS;
		if (job->batch_in_page_tables != 0U)
			words[index] |= XE_MI_BATCH_START_PAGE_TABLES;
		words[index + 1U] = (uint32_t)job->batch_address;
		words[index + 2U] = (uint32_t)(job->batch_address >> 32);
		index += 3U;
	}

	/* The index after the work. */
	return index;
}
