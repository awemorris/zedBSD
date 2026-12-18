/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The push data of one kernel, filled from the bound state.
 *
 * A kernel of the xe compiler reads its push data from a buffer the draw
 * or the dispatch fills: the push constants first, then each uniform
 * block's range, and each storage buffer's (and pulled uniform block's)
 * GPU address and range, at the offsets the compiler chose
 * (compiler/compiler.h, struct xe_shader_block).
 */

#ifndef DRIVERS_GPU_XE_VK_VK_PUSH_H
#define DRIVERS_GPU_XE_VK_VK_PUSH_H

#include <stdint.h>

struct xe_gfx_draw_state;
struct xe_shader_block;

/*
 * The push data one kernel reads: its registers, the bytes of push
 * constants at the start and the blocks after them.  `blocks` borrows the
 * compiled binary's list.
 */
struct xe_gfx_push_layout {
	/* The registers of push data the kernel reads, grf_bytes each. */
	uint32_t regs;

	/* The bytes of one of the kernel's registers (its binary's grf_bytes). */
	uint32_t grf_bytes;

	/* The bytes of push constants at the start. */
	uint32_t constant_bytes;

	/* The uniform blocks after them, as the compiler laid them out. */
	uint32_t block_count;
	const struct xe_shader_block *blocks;
};

int drv_xe_gfx_write_push(uint8_t *data, const struct xe_gfx_draw_state *state, const struct xe_gfx_push_layout *layout);

#endif
