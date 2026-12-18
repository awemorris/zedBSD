/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push data of one kernel (see vk-push.h).
 *
 * The bound descriptor sets give each block its buffer; a dynamic uniform
 * or storage buffer is moved by the dynamic offset its bind gave.  A
 * storage image, which the compiler reads as a buffer of its texels and a
 * block of its shape, gives its first texel's address and range, or its
 * shape's words.
 */

#include "vk-push.h"
#include "vk-gfx.h"
#include "../compiler/compiler.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

#include "../../compiler/spirv.h"

static int xe_push_storage_image(uint8_t *data, const struct xe_shader_block *block, const struct xe_gfx_view *view);
static uint32_t xe_push_dynamic_offset(const struct xe_gfx_draw_state *state, uint32_t set, uint32_t binding, uint32_t element);

/*
 * Fills one kernel's push data: the push constants the kernel reads from
 * the start of the command buffer's block, then each uniform block's range
 * from the buffer bound at its set and binding, moved by the bind's
 * dynamic offset for a dynamic buffer (what lies past the bound range
 * reads as zero), and each storage buffer's address and range.  The
 * system buffer of a compute kernel (DRV_GPU_IR_SYSTEM_SET) is the
 * dispatch's to fill.  Returns EINVAL for a layout larger than the push
 * data, registers without a size, or a block that is not bound to a
 * buffer.
 */
int
drv_xe_gfx_write_push(
	uint8_t *data,
	const struct xe_gfx_draw_state *state,
	const struct xe_gfx_push_layout *layout)
{
	const struct xe_shader_block *block;
	const struct xe_gfx_dset *set;
	const struct xe_gfx_descriptor *descriptor;
	const struct xe_gfx_buffer *buffer;
	const uint8_t *source;
	uint64_t descriptor_offset;
	uint64_t range;
	uint64_t start;
	uint64_t bytes;
	uint64_t va;
	uint32_t constant_bytes;
	uint32_t index;
	uint32_t binding;
	uint32_t words[3];
	int error;

	/* Refuses push data larger than its buffer, or registers of no size. */
	if (layout->regs != 0U && layout->grf_bytes == 0U)
		return EINVAL;
	if (layout->regs * layout->grf_bytes > XE_SHADER_MAX_PUSH_BYTES)
		return EINVAL;

	/* Copies the push constants, never more than the command buffer carries. */
	constant_bytes = layout->constant_bytes;
	if (constant_bytes > XE_GFX_PUSH_BYTES)
		constant_bytes = XE_GFX_PUSH_BYTES;
	kern_memcpy(data, state->push, constant_bytes);

	/* Copies each uniform block's range after them. */
	for (index = 0U; index < layout->block_count; index++) {
		block = &layout->blocks[index];

		/* Refuses a block laid out past the buffer. */
		if (block->push_offset + block->bytes > XE_SHADER_MAX_PUSH_BYTES)
			return EINVAL;

		/* The system storage buffer of a compute kernel (the group counts) is the dispatch's to fill. */
		if (block->set == DRV_GPU_IR_SYSTEM_SET)
			continue;

		/*
		 * Finds the buffer bound at the block's set, binding and array
		 * element; a storage image's shape is the block of the binding
		 * without the shape's bit.
		 */
		binding = block->binding & ~DRV_GPU_SPIRV_IMAGE_INFO_BINDING;
		set = NULL;
		if (block->set < XE_GFX_BOUND_SETS && binding < XE_GFX_MAX_BINDINGS)
			set = state->dset[block->set];
		descriptor = drv_xe_gfx_dset_descriptor(set, binding, block->element);
		buffer = NULL;
		if (descriptor != NULL)
			buffer = descriptor->buffer;

		/* A storage image is its texels' address and range, or its shape's words. */
		if (descriptor != NULL && buffer == NULL && descriptor->view != NULL) {
			error = xe_push_storage_image(data, block, descriptor->view);
			if (error != 0)
				return error;
			continue;
		}

		/* Refuses a block of no buffer. */
		if (buffer == NULL) {
			kern_logf("xe: vk: push data refused: set %u binding %u element %u has no uniform or storage buffer\n",
				  block->set,
				  block->binding,
				  block->element);
			return EINVAL;
		}

		/* The descriptor's offset, moved by the bind's dynamic offset of that element for a dynamic uniform or storage buffer. */
		descriptor_offset = descriptor->offset;
		if (descriptor->dynamic != 0)
			descriptor_offset += xe_push_dynamic_offset(state, block->set, block->binding, block->element);

		/* The descriptor's range: to the buffer's end for VK_WHOLE_SIZE, nothing past it. */
		range = descriptor->range;
		if (descriptor_offset >= buffer->size) {
			range = 0U;
		} else if (range == VK_WHOLE_SIZE || range > buffer->size - descriptor_offset) {
			range = buffer->size - descriptor_offset;
		}

		/*
		 * A storage buffer is delivered as the GPU address of its range, the
		 * low word first, and the range's bytes after it, which an
		 * OpArrayLength reads.
		 */
		if (block->address != 0U) {
			va = drv_xe_gfx_memory_va(buffer->memory, buffer->offset + descriptor_offset);
			if (va == 0U)
				return EINVAL;
			words[0] = (uint32_t)va;
			words[1] = (uint32_t)(va >> 32);
			words[2] = (uint32_t)range;
			if (range > 0xFFFFFFFFULL)
				words[2] = 0xFFFFFFFFU;
			kern_memcpy(data + block->push_offset, words, sizeof(words));
			continue;
		}

		/* A block read wholly past the range reads zeros only. */
		if (block->offset >= range)
			continue;

		/* The bytes read that the range holds. */
		start = descriptor_offset + block->offset;
		bytes = range - block->offset;
		if (bytes > block->bytes)
			bytes = block->bytes;

		/* Copies the range from the buffer's storage. */
		source = drv_xe_gfx_memory_cpu(buffer->memory, buffer->offset + start, bytes);
		if (source == NULL)
			return EINVAL;
		drv_xe_gfx_memory_flush(buffer->memory, source, bytes);
		kern_memcpy(data + block->push_offset, source, (size_t)bytes);
	}

	/* Succeeded: the stage's push data is in place. */
	return 0;
}

/*
 * Fills the push data of a block of a storage image a kernel reads as
 * buffers: the texel buffer's GPU address and range, as a storage buffer's;
 * or the bytes of the view's shape the block holds (a shape's block is
 * always pushed).  Returns EINVAL for a view that is not a storage image
 * the lowering reads.
 */
static int
xe_push_storage_image(
	uint8_t *data,
	const struct xe_shader_block *block,
	const struct xe_gfx_view *view)
{
	uint32_t shape[DRV_GPU_SPIRV_IMAGE_INFO_WORDS];
	uint32_t words[3];
	uint64_t va;
	uint64_t range;
	uint32_t bytes;
	int error;

	/* The view's first texel, its range and its shape. */
	error = drv_xe_gfx_storage_view(view, &va, &range, shape);
	if (error != 0) {
		kern_logf("xe: vk: push data refused: set %u binding %u element %u is not a storage image\n",
			  block->set,
			  block->binding & ~DRV_GPU_SPIRV_IMAGE_INFO_BINDING,
			  block->element);
		return EINVAL;
	}

	/* The texel buffer: its address, the low word first, and its range. */
	if ((block->binding & DRV_GPU_SPIRV_IMAGE_INFO_BINDING) == 0U) {
		if (block->address == 0U)
			return EINVAL;
		words[0] = (uint32_t)va;
		words[1] = (uint32_t)(va >> 32);
		words[2] = (uint32_t)range;
		if (range > 0xFFFFFFFFULL)
			words[2] = 0xFFFFFFFFU;
		kern_memcpy(data + block->push_offset, words, sizeof(words));
		return 0;
	}

	/* Refuses a shape the kernel would read from memory. */
	if (block->address != 0U || block->offset >= sizeof(shape))
		return EINVAL;

	/* The shape's bytes the block holds; past them the push data stays zero. */
	bytes = block->bytes;
	if (bytes > sizeof(shape) - block->offset)
		bytes = sizeof(shape) - block->offset;
	kern_memcpy(data + block->push_offset, (const uint8_t *)shape + block->offset, bytes);

	/* Succeeded: the block holds the storage image's part. */
	return 0;
}

/*
 * Reports the dynamic offset the bind gave a dynamic uniform or storage
 * buffer at an element of a binding; 0 for none.  The bind keeps each as
 * binding + element * XE_GFX_MAX_BINDINGS.
 */
static uint32_t
xe_push_dynamic_offset(
	const struct xe_gfx_draw_state *state,
	uint32_t set,
	uint32_t binding,
	uint32_t element)
{
	uint32_t index;
	uint32_t key;

	/* Looks the binding's element up among the set's dynamic buffers. */
	key = binding + element * XE_GFX_MAX_BINDINGS;
	for (index = 0U; index < state->dynamic_count[set] && index < XE_GFX_MAX_DYNAMIC_BUFFERS; index++) {
		if (state->dynamic_bindings[set][index] == key)
			return state->dynamic_offsets[set][index];
	}

	/* Succeeded: not a dynamic buffer, no offset. */
	return 0U;
}
