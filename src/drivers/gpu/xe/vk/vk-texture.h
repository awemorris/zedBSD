/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The textures of one kernel in an operation's slot.
 *
 * A kernel of the Xe2 compiler samples its n-th texture through binding
 * table entry 1 + n and sampler n (compiler/compiler.h).  For each, the
 * slot gets the texture's surface state, the binding table entry that
 * points at it, and the sampler with its border colour; a uniform texel
 * buffer is a buffer surface with no sampler.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_TEXTURE_H
#define DRIVERS_GPU_XE_VK_VK_TEXTURE_H

#include <stdint.h>

struct xe_gfx_draw_state;
struct xe_gfx_dset;

/*
 * Where one kernel's textures go and what they are: the count, and for each
 * the set, binding and array element the kernel names (NULL sets for set 0
 * binding 0, a rectangle's one texture); the binding table, the surface
 * states (offsets in the slot's surface heap), the samplers and their
 * border colours (offsets in its dynamic heap); and the stage's name for
 * the log.
 */
struct xe_gfx_textures {
	uint32_t count;
	const uint32_t *sets;
	const uint32_t *bindings;
	const uint32_t *elements;
	uint32_t binding_table;
	uint32_t rss;
	uint32_t sampler;
	uint32_t border;
	const char *stage;
};

int drv_xe_gfx_write_textures(uint8_t *slot, struct xe_gfx_dset *const *sets, const struct xe_gfx_textures *textures, uint32_t mocs);

#endif
