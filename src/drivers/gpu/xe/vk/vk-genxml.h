/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 commands and state the executor writes, as pure packers: each
 * one fills a caller's array of dwords from plain values, so the host can
 * compare the words with the hardware's layout.
 *
 * A command's first dword is its header: the command type in bits 31:29,
 * then the type's opcode fields, and the length (the dwords less a bias)
 * in the low bits.  An address field takes the address's bits as they
 * are, below a field's low bit the dword holds other fields.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GENXML_H
#define DRIVERS_GPU_XE_VK_VK_GENXML_H

#include <stdint.h>

/*
 * The memory object control state index the executor's state, surfaces
 * and data use (cached in L3 and L4), in the form a MOCS field takes:
 * the index shifted left by one.
 *
 * Value referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_device_setup_mocs:
 * the version 20 internal and external entries, 1 << 1).
 */
#define XE2_MOCS_CACHED			(1U << 1)

/*
 * MI commands: the end of a batch, and a register loaded from memory (one
 * dword; the length bias is 2).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml and the files
 * it imports (MI_BATCH_BUFFER_END: MI command opcode 10;
 * MI_LOAD_REGISTER_MEM: opcode 41, length 4, Register Address in dword 1,
 * Memory Address in dwords 2 and 3).
 */
#define XE2_MI_BATCH_BUFFER_END		(10U << 23)
#define XE2_MI_LOAD_REGISTER_MEM_DWORDS	4U
#define XE2_MI_LOAD_REGISTER_MEM	((41U << 23) | (XE2_MI_LOAD_REGISTER_MEM_DWORDS - 2U))

/*
 * PIPELINE_SELECT: the selection in bits 1:0 (3D 0, GPGPU 2), applied
 * only where the mask bits 15:8 cover it.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (PIPELINE_SELECT) and src/intel/vulkan/genX_cmd_buffer.c (the mask bits
 * 0x93 from version 12.5 on).
 */
#define XE2_PIPELINE_3D			0U
#define XE2_PIPELINE_GPGPU		2U
#define XE2_PIPELINE_SELECT(pipeline)	(0x69040000U | (0x93U << 8) | (pipeline))

/*
 * PIPE_CONTROL: six dwords.  Header flags (dword 0) and flags (dword 1);
 * the post-sync operation in bits 15:14 of dword 1, its address in dwords
 * 2 and 3 (a multiple of 8), its immediate data in dwords 4 and 5.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml (PIPE_CONTROL).
 */
#define XE2_PIPE_CONTROL_DWORDS			6U
#define XE2_PIPE_CONTROL_HEADER			(0x7a000000U | (XE2_PIPE_CONTROL_DWORDS - 2U))
#define XE2_PIPE_CONTROL_HDC_PIPELINE_FLUSH	(1U << 9)
#define XE2_PIPE_CONTROL_UNTYPED_DATAPORT_FLUSH	(1U << 11)
#define XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH	(1U << 0)
#define XE2_PIPE_CONTROL_STALL_AT_SCOREBOARD	(1U << 1)
#define XE2_PIPE_CONTROL_STATE_CACHE_INVALIDATE	(1U << 2)
#define XE2_PIPE_CONTROL_CONSTANT_CACHE_INVALIDATE (1U << 3)
#define XE2_PIPE_CONTROL_VF_CACHE_INVALIDATE	(1U << 4)
#define XE2_PIPE_CONTROL_DC_FLUSH		(1U << 5)
#define XE2_PIPE_CONTROL_FLUSH_ENABLE		(1U << 7)
#define XE2_PIPE_CONTROL_TEXTURE_CACHE_INVALIDATE (1U << 10)
#define XE2_PIPE_CONTROL_INSTRUCTION_CACHE_INVALIDATE (1U << 11)
#define XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH	(1U << 12)
#define XE2_PIPE_CONTROL_DEPTH_STALL		(1U << 13)
#define XE2_PIPE_CONTROL_WRITE_IMMEDIATE	(1U << 14)
#define XE2_PIPE_CONTROL_WRITE_DEPTH_COUNT	(2U << 14)
#define XE2_PIPE_CONTROL_WRITE_TIMESTAMP	(3U << 14)
#define XE2_PIPE_CONTROL_TLB_INVALIDATE		(1U << 18)
#define XE2_PIPE_CONTROL_CS_STALL		(1U << 20)

/*
 * STATE_BASE_ADDRESS: 22 dwords.  Every base is set (modify enable in bit
 * 0 of its first dword, the MOCS in bits 10:4, the address from bit 12);
 * the buffer sizes are in 4 KiB pages, in bits 31:12 of their dword with
 * the modify enable in bit 0.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml, which
 * gen200.xml imports (STATE_BASE_ADDRESS).
 */
#define XE2_STATE_BASE_ADDRESS_DWORDS	22U

/*
 * The L1 cache control of the stateless data port's accesses (bits 25:23
 * of dword 3): write-back, as the hardware wants it (0 and 1 are not to be
 * used).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (STATE_BASE_ADDRESS: L1 Cache Control) and
 * src/intel/vulkan/genX_cmd_buffer.c (the write-back choice).
 */
#define XE2_L1_CACHE_WRITE_BACK		2U
#define XE2_STATE_BASE_ADDRESS_HEADER	(0x61010000U | (XE2_STATE_BASE_ADDRESS_DWORDS - 2U))

/*
 * The bases one STATE_BASE_ADDRESS sets: the general state base (0 here,
 * so a compute dispatch's indirect data is named by its own address) and
 * the surface, dynamic and instruction bases, with the dynamic and
 * instruction buffers' sizes in bytes (whole 4 KiB pages), and the bindless
 * surface state base and its count of 64-byte surface states.
 */
struct xe2_base_addresses {
	uint64_t general;
	uint64_t surface;
	uint64_t dynamic;
	uint64_t instruction;
	uint32_t dynamic_bytes;
	uint32_t instruction_bytes;
	uint64_t bindless_surface;
	uint32_t bindless_surfaces;
	uint32_t mocs;
};

/*
 * CFE_STATE: six dwords; the most threads the dispatches may have at once
 * in bits 31:16 of dword 3, and no scratch space.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml (CFE_STATE).
 */
#define XE2_CFE_STATE_DWORDS		6U
#define XE2_CFE_STATE_HEADER		(0x72000000U | (XE2_CFE_STATE_DWORDS - 2U))

/*
 * The threads of one Xe core (dual subslice) a compute dispatch may use.
 *
 * Value referenced: Mesa 25.0.7 src/intel/dev/intel_device_info.c (the
 * version 12.5 features' max_cs_threads, which the version 20 features
 * keep).
 */
#define XE2_CS_THREADS_PER_CORE		112U

/*
 * COMPUTE_WALKER: forty dwords; the body follows the header, its first
 * dword unused.  The interface descriptor is dwords 19 to 26, the post-sync data dwords 27 to
 * 31, the inline data dwords 32 to 39.  With the indirect parameter
 * enable (header bit 10) the group counts are read from the dispatch
 * dimension registers instead of the body.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (COMPUTE_WALKER, COMPUTE_WALKER_BODY, INTERFACE_DESCRIPTOR_DATA,
 * POSTSYNC_DATA).
 */
#define XE2_COMPUTE_WALKER_DWORDS		40U
#define XE2_COMPUTE_WALKER_HEADER		(0x72080000U | (XE2_COMPUTE_WALKER_DWORDS - 2U))
#define XE2_COMPUTE_WALKER_INDIRECT		(1U << 10)
#define XE2_COMPUTE_WALKER_INTERFACE		19U
#define XE2_COMPUTE_WALKER_POST_SYNC		27U
#define XE2_COMPUTE_WALKER_INLINE		32U

/*
 * The dispatch dimension registers an indirect COMPUTE_WALKER reads its
 * group counts from.
 *
 * Values referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_compute.c (the
 * three registers at 0x2500, 0x2504 and 0x2508).
 */
#define XE2_REG_DISPATCH_DIM_X		0x2500U
#define XE2_REG_DISPATCH_DIM_Y		0x2504U
#define XE2_REG_DISPATCH_DIM_Z		0x2508U

/*
 * One dispatch of a compute kernel: the kernel's offset from the
 * instruction base, its binding table and samplers (offsets from the
 * surface and dynamic state bases, a count of 0 for none), the threads of
 * a group and the channels of its last thread that run, the shared memory
 * and whether it waits at a barrier, the indirect data (its address below
 * 4 GiB, 64-byte aligned, and its bytes), the group counts (unused when
 * indirect), and the post-sync write (0 for none).
 */
struct xe2_compute_dispatch {
	uint32_t kernel_offset;
	uint32_t binding_table;
	uint32_t binding_entries;
	uint32_t sampler_state;
	uint32_t samplers;
	uint32_t group_threads;
	uint32_t last_thread_mask;
	uint32_t shared_bytes;
	uint32_t barrier;
	uint32_t indirect_data;
	uint32_t indirect_bytes;
	uint32_t groups[3];
	uint32_t indirect;
	uint64_t post_sync_address;
	uint32_t mocs;
};

/* Puts an address into a dword pair: its bits above low_bits into the low dword, the rest into the high dword. */
static inline void
xe2_pack_address(
	uint32_t *words,
	uint64_t address,
	uint32_t low_bits)
{
	words[0] |= (uint32_t)address & ~low_bits;
	words[1] = (uint32_t)(address >> 32);
}

/* Packs a PIPE_CONTROL: header flags, flags, and a post-sync address and data (0 for none). */
static inline void
xe2_pack_pipe_control(
	uint32_t words[XE2_PIPE_CONTROL_DWORDS],
	uint32_t header_flags,
	uint32_t flags,
	uint64_t address,
	uint64_t data)
{
	words[0] = XE2_PIPE_CONTROL_HEADER | header_flags;
	words[1] = flags;
	words[2] = 0U;
	xe2_pack_address(&words[2], address, 3U);
	words[4] = (uint32_t)data;
	words[5] = (uint32_t)(data >> 32);
}

/* Packs a STATE_BASE_ADDRESS that sets every base. */
static inline void
xe2_pack_state_base_address(
	uint32_t words[XE2_STATE_BASE_ADDRESS_DWORDS],
	const struct xe2_base_addresses *bases)
{
	uint32_t base_bits;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_STATE_BASE_ADDRESS_DWORDS; index++)
		words[index] = 0U;

	/* A base's first dword: the modify enable and the MOCS; the address from bit 12. */
	base_bits = 1U | (bases->mocs << 4);
	words[0] = XE2_STATE_BASE_ADDRESS_HEADER;
	words[1] = base_bits;
	xe2_pack_address(&words[1], bases->general, 0xfffU);
	words[3] = (bases->mocs << 16) | (XE2_L1_CACHE_WRITE_BACK << 23);
	words[4] = base_bits;
	xe2_pack_address(&words[4], bases->surface, 0xfffU);
	words[6] = base_bits;
	xe2_pack_address(&words[6], bases->dynamic, 0xfffU);
	words[8] = base_bits;
	xe2_pack_address(&words[8], 0U, 0xfffU);
	words[10] = base_bits;
	xe2_pack_address(&words[10], bases->instruction, 0xfffU);

	/* The sizes in pages: the general and indirect object buffers span all of their 32-bit range. */
	words[12] = 1U | (0xfffffU << 12);
	words[13] = 1U | ((bases->dynamic_bytes >> 12) << 12);
	words[14] = 1U | (0xfffffU << 12);
	words[15] = 1U | ((bases->instruction_bytes >> 12) << 12);

	/* The bindless surface states and their count less one; no bindless samplers. */
	words[16] = base_bits;
	xe2_pack_address(&words[16], bases->bindless_surface, 0xfffU);
	words[18] = bases->bindless_surfaces != 0U ? bases->bindless_surfaces - 1U : 0U;
	words[19] = base_bits;
	words[20] = 0U;
	words[21] = 0U;
}

/* Packs a CFE_STATE for a number of threads and no scratch space. */
static inline void
xe2_pack_cfe_state(
	uint32_t words[XE2_CFE_STATE_DWORDS],
	uint32_t threads)
{
	words[0] = XE2_CFE_STATE_HEADER;
	words[1] = 0U;
	words[2] = 0U;
	words[3] = threads << 16;
	words[4] = 0U;
	words[5] = 0U;
}

/*
 * Encodes a workgroup's shared memory for the interface descriptor: the
 * smallest of 1, 2, 4, 8, 16, 32 and 64 KiB (codes 1 to 7) that holds it,
 * 0 for none.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (INTERFACE_DESCRIPTOR_DATA: Shared Local Memory Size).
 */
static inline uint32_t
xe2_shared_memory_code(
	uint32_t bytes)
{
	uint32_t code;
	uint32_t size;

	/* None. */
	if (bytes == 0U)
		return 0U;

	/* Doubles from 1 KiB until the size holds the bytes. */
	code = 1U;
	size = 1024U;
	while (size < bytes && code < 7U) {
		code++;
		size <<= 1;
	}

	/* Succeeded: the code of the size found. */
	return code;
}

/* Packs a COMPUTE_WALKER for a dispatch of SIMD16 threads. */
static inline void
xe2_pack_compute_walker(
	uint32_t words[XE2_COMPUTE_WALKER_DWORDS],
	const struct xe2_compute_dispatch *dispatch)
{
	uint32_t *interface;
	uint32_t *post_sync;
	uint32_t index;
	uint32_t shared;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_COMPUTE_WALKER_DWORDS; index++)
		words[index] = 0U;

	/* The header, and the indirect data's length and 64-byte aligned start. */
	words[0] = XE2_COMPUTE_WALKER_HEADER;
	if (dispatch->indirect != 0U)
		words[0] |= XE2_COMPUTE_WALKER_INDIRECT;
	words[2] = dispatch->indirect_bytes & 0x1ffffU;
	words[3] = dispatch->indirect_data & ~63U;

	/* SIMD16 threads and messages, a linear walk, no local IDs generated. */
	words[4] = (1U << 17) | (1U << 30);

	/* The channels of a group's last thread that run, and the group counts. */
	words[5] = dispatch->last_thread_mask;
	words[7] = dispatch->groups[0];
	words[8] = dispatch->groups[1];
	words[9] = dispatch->groups[2];

	/*
	 * The interface descriptor: the kernel, its samplers (a count in
	 * fours) and binding table, the threads of a group, the shared memory
	 * and the barrier, with thread preemption on.
	 */
	interface = &words[XE2_COMPUTE_WALKER_INTERFACE];
	interface[0] = dispatch->kernel_offset & ~63U;
	interface[2] = 1U << 20;
	interface[3] = (dispatch->sampler_state & ~31U) | (((dispatch->samplers + 3U) / 4U) << 2);
	interface[4] = (dispatch->binding_table & ~31U) | (dispatch->binding_entries & 31U);
	shared = xe2_shared_memory_code(dispatch->shared_bytes);
	interface[5] = (dispatch->group_threads & 0x3ffU) | (shared << 16);
	if (dispatch->barrier != 0U)
		interface[5] |= 1U << 28;

	/* The post-sync data: a write of the timestamp when an address is given. */
	post_sync = &words[XE2_COMPUTE_WALKER_POST_SYNC];
	post_sync[0] = dispatch->mocs << 4;
	if (dispatch->post_sync_address != 0U) {
		post_sync[0] |= 3U;
		post_sync[1] = 0U;
		xe2_pack_address(&post_sync[1], dispatch->post_sync_address, 7U);
	}
}

#endif
