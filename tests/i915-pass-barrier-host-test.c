/*
 * zedBSD
 * Copyright (C) 2027 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test of the barrier the i915 Vulkan executor writes after a render
 * pass.  It is two PIPE_CONTROLs: the first flushes the caches the draws
 * wrote through and stalls, and the second invalidates the caches the next
 * draws read through.  No PIPE_CONTROL of it does both.
 *
 * Build and run:
 *   sh tests/i915-pass-barrier-host-test.sh [WORKDIR]
 */

#include "drivers/gpu/i915/intel/commands.h"
#include "drivers/gpu/i915/vk/vk-batch.h"
#include "drivers/gpu/i915/vk/vk-state.h"

#include <stdio.h>
#include <string.h>

/* The dwords of a PIPE_CONTROL, and the packets of the barrier. */
#define TEST_PACKET_DWORDS	6U
#define TEST_PACKETS		2U

/* The bits that write a cache back, and the ones every barrier needs of them. */
#define TEST_FLUSH_NEEDED	(I915_CMD_PIPE_CONTROL_RENDER_TARGET_CACHE_FLUSH | \
				 I915_CMD_PIPE_CONTROL_DEPTH_CACHE_FLUSH | \
				 I915_CMD_PIPE_CONTROL_DC_FLUSH_ENABLE)
#define TEST_FLUSH_BITS		(TEST_FLUSH_NEEDED | \
				 I915_CMD_PIPE_CONTROL_TILE_CACHE_FLUSH | \
				 I915_CMD_PIPE_CONTROL_FLUSH_L3)

/* The bits that drop what a cache holds, and the ones every barrier needs of them. */
#define TEST_INVALIDATE_NEEDED	(I915_CMD_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE | \
				 I915_CMD_PIPE_CONTROL_STATE_CACHE_INVALIDATE | \
				 I915_CMD_PIPE_CONTROL_CONST_CACHE_INVALIDATE)
#define TEST_INVALIDATE_BITS	(TEST_INVALIDATE_NEEDED | \
				 I915_CMD_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE | \
				 I915_CMD_PIPE_CONTROL_VF_CACHE_INVALIDATE | \
				 I915_CMD_PIPE_CONTROL_TLB_INVALIDATE)

static unsigned test_barrier(unsigned version);

/* Checks the barrier of each graphics version the executor runs on. */
int
main(void)
{
	unsigned failures;

	/* The versions, whose PIPE_CONTROLs differ in what goes with a render target flush. */
	failures = test_barrier(9U);
	failures += test_barrier(11U);
	failures += test_barrier(12U);
	if (failures != 0U)
		return 1;

	/* Succeeded: every version's barrier flushes first and invalidates after it. */
	printf("PASS i915-pass-barrier-host-test\n");
	return 0;
}

/* Writes one barrier and checks its packets; returns the failures. */
static unsigned
test_barrier(
	unsigned version)
{
	struct i915_gfx_batch batch;
	uint32_t words[64];
	uint32_t header;
	uint32_t flush;
	uint32_t invalidate;
	unsigned failures;

	/* The barrier, in a batch of its own. */
	memset(&batch, 0, sizeof(batch));
	memset(words, 0, sizeof(words));
	batch.cmds = words;
	batch.capacity = (uint32_t)(sizeof(words) / sizeof(words[0]));
	batch.graphics_ver = version;
	drv_i915_gfx_emit_pass_barrier(&batch);

	/* Two PIPE_CONTROLs and nothing else; the HDC flush bit may be in the first header. */
	if (batch.overflow != 0 || batch.count != TEST_PACKETS * TEST_PACKET_DWORDS) {
		printf("FAIL version %u: %u dwords, not %u\n", version, (unsigned)batch.count, TEST_PACKETS * TEST_PACKET_DWORDS);
		return 1U;
	}
	failures = 0U;
	header = (uint32_t)I915_CMD_GFX_OP_PIPE_CONTROL(6);
	if ((words[0] & ~(uint32_t)I915_CMD_PIPE_CONTROL0_HDC_PIPELINE_FLUSH) != header || words[TEST_PACKET_DWORDS] != header) {
		printf("FAIL version %u: headers 0x%08x 0x%08x\n", version, (unsigned)words[0], (unsigned)words[TEST_PACKET_DWORDS]);
		failures++;
	}

	/* The first: every flush, a stall until it is done, and no invalidation. */
	flush = words[1];
	if ((flush & TEST_FLUSH_NEEDED) != TEST_FLUSH_NEEDED ||
	    (flush & I915_CMD_PIPE_CONTROL_CS_STALL) == 0U ||
	    (flush & TEST_INVALIDATE_BITS) != 0U) {
		printf("FAIL version %u: the flush is 0x%08x\n", version, (unsigned)flush);
		failures++;
	}

	/* The second: every invalidation, and no flush. */
	invalidate = words[TEST_PACKET_DWORDS + 1U];
	if ((invalidate & TEST_INVALIDATE_NEEDED) != TEST_INVALIDATE_NEEDED || (invalidate & TEST_FLUSH_BITS) != 0U) {
		printf("FAIL version %u: the invalidation is 0x%08x\n", version, (unsigned)invalidate);
		failures++;
	}

	/* Reports what was wrong, if anything. */
	return failures;
}
