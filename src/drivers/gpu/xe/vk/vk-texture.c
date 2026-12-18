/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of one kernel in an operation's slot (see vk-texture.h).
 */

#include "vk-texture.h"
#include "vk-gfx.h"
#include "vk-heap.h"
#include "vk-surface.h"

#include <kern/kcrt.h>
#include <kern/klog.h>

#include <libc/vulkan/vulkan_core.h>

#include <uapi/errno.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The sampler a texture without one is read with (an image the kernel
 * fetches from, with ld, or an input attachment): nearest, clamped, no
 * comparison.  It is read only.
 */
static const struct xe_gfx_sampler xe_texture_no_sampler = {
	.address_u = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	.address_v = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
	.address_w = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
};

static int xe_texture_write_one(uint8_t *slot, const struct xe_gfx_descriptor *descriptor, const struct xe_gfx_textures *textures, uint32_t texture, uint32_t mocs);

/*
 * Writes one kernel's textures into a slot: for texture n, binding table
 * entry 1 + n points at its surface state, and sampler n with its border
 * colour is the sampler bound with it.  `sets` are the descriptor sets the
 * kernel's stage sees.  Returns EINVAL for a set and binding without a
 * view or a texel buffer (logged), ENOTSUP for more textures than the
 * table holds, or what describing a surface reports.
 */
int
drv_xe_gfx_write_textures(
	uint8_t *slot,
	struct xe_gfx_dset *const *sets,
	const struct xe_gfx_textures *textures,
	uint32_t mocs)
{
	const struct xe_gfx_dset *set;
	const struct xe_gfx_descriptor *descriptor;
	uint32_t texture;
	uint32_t set_index;
	uint32_t binding;
	uint32_t element;
	int error;

	/* Refuses a kernel that samples more textures than the binding table has room for. */
	if (textures->count > XE_GFX_MAX_TEXTURES) {
		kern_logf("xe: vk: %u sampled images in one %s shader, more than %u\n",
			  textures->count,
			  textures->stage,
			  XE_GFX_MAX_TEXTURES);
		return ENOTSUP;
	}

	/* Describes each texture the kernel samples, with its sampler. */
	for (texture = 0U; texture < textures->count; texture++) {
		/* The set, binding and element the kernel names; set 0 binding 0 without a list. */
		set_index = 0U;
		binding = 0U;
		element = 0U;
		if (textures->sets != NULL) {
			set_index = textures->sets[texture];
			binding = textures->bindings[texture];
		}
		if (textures->elements != NULL)
			element = textures->elements[texture];

		/* The descriptor of that element of the binding in the bound set. */
		set = NULL;
		if (set_index < XE_GFX_BOUND_SETS && binding < XE_GFX_MAX_BINDINGS)
			set = sets[set_index];
		descriptor = drv_xe_gfx_dset_descriptor(set, binding, element);

		/* Refuses a binding with neither a view nor a texel buffer. */
		if (descriptor == NULL || (descriptor->view == NULL && descriptor->texel == NULL)) {
			kern_logf("xe: vk: %s shader: set %u binding %u element %u has no image view or texel buffer\n",
				  textures->stage,
				  set_index,
				  binding,
				  element);
			return EINVAL;
		}

		/* Writes the texture's entry, surface state and sampler. */
		error = xe_texture_write_one(slot, descriptor, textures, texture, mocs);
		if (error != 0)
			return error;
	}

	/* Succeeded: the kernel's textures and samplers are in the slot. */
	return 0;
}

/*
 * Writes one texture: its binding table entry (the surface state's offset
 * from the surface base, the slot's start), its surface state, and for an
 * image its sampler and border colour.
 */
static int
xe_texture_write_one(
	uint8_t *slot,
	const struct xe_gfx_descriptor *descriptor,
	const struct xe_gfx_textures *textures,
	uint32_t texture,
	uint32_t mocs)
{
	const struct xe_gfx_sampler *sampler;
	const struct xe_gfx_buffer_view *texel;
	struct xe_image_range range;
	uint32_t *table;
	uint32_t *rss;
	uint32_t *state;
	uint32_t *border;
	uint32_t rss_offset;
	uint32_t state_offset;
	uint32_t border_offset;
	uint32_t resource_mocs;
	uint64_t va;
	int error;

	/* The entry points at the texture's surface state. */
	rss_offset = textures->rss + texture * XE_GFX_RSS_BYTES;
	table = (uint32_t *)(void *)(slot + XE_GFX_SURFACE_HEAP + textures->binding_table);
	table[1U + texture] = rss_offset;
	rss = (uint32_t *)(void *)(slot + XE_GFX_SURFACE_HEAP + rss_offset);

	/* A uniform texel buffer is a buffer surface read with ld, which takes no sampler. */
	if (descriptor->view == NULL) {
		texel = descriptor->texel;
		va = 0U;
		resource_mocs = mocs;
		if (texel->buffer != NULL) {
			va = drv_xe_gfx_memory_va(texel->buffer->memory, texel->buffer->offset + texel->offset);
			resource_mocs = drv_xe_gfx_memory_mocs(texel->buffer->memory, mocs);
		}
		error = drv_xe_gfx_buffer_surface_write(rss, texel, va, resource_mocs);
		if (error != 0) {
			kern_logf("xe: vk: %s shader: texel buffer %u cannot be read (error %d)\n", textures->stage, texture, error);
			return error;
		}

		/* Succeeded: the texel buffer's surface is described. */
		return 0;
	}

	/* The levels and layers the view shows, at the image's address. */
	drv_xe_gfx_view_range(descriptor->view, &range);
	va = drv_xe_gfx_memory_va(descriptor->view->image->memory, descriptor->view->image->offset);
	resource_mocs = drv_xe_gfx_memory_mocs(descriptor->view->image->memory, mocs);
	error = drv_xe_gfx_image_surface_write(rss, descriptor->view->image, va, &range, resource_mocs);
	if (error != 0) {
		kern_logf("xe: vk: %s shader: image %u cannot be sampled (error %d)\n", textures->stage, texture, error);
		return error;
	}

	/* The sampler bound with it, or the nearest clamped one for an image fetched without. */
	sampler = descriptor->sampler;
	if (sampler == NULL)
		sampler = &xe_texture_no_sampler;

	/* Writes the sampler and its border colour, which it names by its offset from the dynamic base. */
	state_offset = textures->sampler + texture * XE_GFX_SAMPLER_BYTES;
	border_offset = textures->border + texture * XE_GFX_BORDER_BYTES;
	state = (uint32_t *)(void *)(slot + XE_GFX_DYNAMIC_HEAP + state_offset);
	border = (uint32_t *)(void *)(slot + XE_GFX_DYNAMIC_HEAP + border_offset);
	drv_xe_gfx_sampler_write(state, sampler);
	drv_xe_gfx_sampler_border_write(state, border, border_offset, sampler);

	/* Succeeded: the image and its sampler are described. */
	return 0;
}
