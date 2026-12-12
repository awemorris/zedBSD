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

	/*
	 * The binding table pool: binding table pointers are offsets from its
	 * base once it is set (0 for none), and its size in bytes (whole 4 KiB
	 * pages).
	 */
	uint64_t binding_table_pool;
	uint32_t binding_table_pool_bytes;
};

/*
 * 3DSTATE_BINDING_TABLE_POOL_ALLOC: four dwords, the pool's base (4 KiB
 * aligned) with its MOCS, and its size in 4 KiB pages.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (3DSTATE_BINDING_TABLE_POOL_ALLOC).
 */
#define XE2_BINDING_TABLE_POOL_DWORDS	4U
#define XE2_BINDING_TABLE_POOL_HEADER	(0x79190000U | (XE2_BINDING_TABLE_POOL_DWORDS - 2U))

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

/*
 * RENDER_SURFACE_STATE: sixteen dwords, 64-byte aligned in the surface
 * heap.  The surface types, tile modes and the horizontal (bytes) and
 * vertical (rows) alignments the executor names, the cube faces, the
 * multisampled storage formats (the samples of a colour surface stored
 * apart, or a depth or stencil surface's samples interleaved), and the L1
 * cache control of every surface (write back).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (RENDER_SURFACE_STATE, STATE_SURFACE_TYPE) and gen125.xml
 * (L1_CACHE_CONTROL).
 */
#define XE2_RSS_DWORDS			16U
#define XE2_SURFTYPE_1D			0U
#define XE2_SURFTYPE_2D			1U
#define XE2_SURFTYPE_3D			2U
#define XE2_SURFTYPE_CUBE		3U
#define XE2_SURFTYPE_BUFFER		4U
#define XE2_SURFTYPE_NULL		7U
#define XE2_TILE_LINEAR			0U
#define XE2_TILE_TILE64			1U
#define XE2_TILE_TILE4			3U
#define XE2_MSFMT_MSS			0U
#define XE2_MSFMT_DEPTH_STENCIL		1U
#define XE2_HALIGN_16			0U
#define XE2_HALIGN_32			1U
#define XE2_HALIGN_64			2U
#define XE2_HALIGN_128			3U
#define XE2_VALIGN_4			1U
#define XE2_VALIGN_8			2U
#define XE2_CUBE_FACES_ALL		0x3fU
#define XE2_L1_CACHE_WB			2U

/*
 * The identity shader channel select (red, green, blue, alpha), as dword 7
 * holds it.
 */
#define XE2_RSS_CHANNELS_IDENTITY	((4U << 25) | (5U << 22) | (6U << 19) | (7U << 16))

/*
 * The fields of one surface state the executor sets.  width, height and
 * pitch are the counts themselves (the packer stores them less one);
 * depth, view_extent and mip_count are the fields' values (counts less
 * one); qpitch is the rows from slice to slice; samples_log2 is the log2
 * of the samples a pixel has and msfmt how they are stored
 * (XE2_MSFMT_*); channels is dword 7's channel select
 * (XE2_RSS_CHANNELS_IDENTITY for none).
 */
struct xe2_surface_state {
	uint32_t type;
	uint32_t array;
	uint32_t format;
	uint32_t halign;
	uint32_t valign;
	uint32_t tile;
	uint32_t cube_faces;
	uint32_t qpitch;
	uint32_t mocs;
	uint32_t width;
	uint32_t height;
	uint32_t pitch;
	uint32_t depth;
	uint32_t min_array_element;
	uint32_t view_extent;
	uint32_t mip_count;
	uint32_t min_lod;
	uint32_t mip_tail_start;
	uint32_t samples_log2;
	uint32_t msfmt;
	uint32_t channels;
	uint64_t address;
};

/*
 * SAMPLER_STATE: four dwords, 32-byte aligned groups in the dynamic heap;
 * and SAMPLER_BORDER_COLOR_STATE, 64-byte aligned, which dword 2 points
 * at.  The fields' encodings are the hardware's: the filters
 * (MAPFILTER_*), the mip filter (MIPFILTER_*), the shadow function
 * (PREFILTEROP_*), the address modes (TCM_*); the LOD bias is 13 bits of
 * two's complement with 8 fraction bits and the LOD limits 12 bits with 8;
 * rounding is the six address rounding enables (bits 13 to 18 of dword 3).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml
 * (SAMPLER_STATE).
 */
#define XE2_SAMPLER_DWORDS		4U
#define XE2_SAMPLER_BORDER_BYTES	64U
#define XE2_MAPFILTER_NEAREST		0U
#define XE2_MAPFILTER_LINEAR		1U
#define XE2_MAPFILTER_ANISOTROPIC	2U
#define XE2_MIPFILTER_NONE		0U
#define XE2_MIPFILTER_NEAREST		1U
#define XE2_MIPFILTER_LINEAR		3U
#define XE2_CLAMP_MODE_OGL		2U
#define XE2_SAMPLER_ROUNDING_ALL	0x3fU

struct xe2_sampler_state {
	uint32_t anisotropic_ewa;
	uint32_t lod_bias;
	uint32_t min_filter;
	uint32_t mag_filter;
	uint32_t mip_filter;
	uint32_t lod_preclamp;
	uint32_t cube_control;
	uint32_t shadow;
	uint32_t max_lod;
	uint32_t min_lod;
	uint32_t border_offset;
	uint32_t tcx;
	uint32_t tcy;
	uint32_t tcz;
	uint32_t nonnormalized;
	uint32_t rounding;
	uint32_t max_anisotropy;
};

/* Packs a RENDER_SURFACE_STATE. */
static inline void
xe2_pack_surface_state(
	uint32_t words[XE2_RSS_DWORDS],
	const struct xe2_surface_state *surface)
{
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_RSS_DWORDS; index++)
		words[index] = 0U;

	/* The type, the format, the layout, and the extent of the surface. */
	words[0] = surface->cube_faces |
	    (surface->tile << 12) |
	    (surface->halign << 14) |
	    (surface->valign << 16) |
	    (surface->format << 18) |
	    (surface->array << 28) |
	    (surface->type << 29);
	words[1] = (surface->qpitch / 4U) | (surface->mocs << 24);
	words[2] = (surface->width - 1U) | ((surface->height - 1U) << 16);
	words[3] = (surface->pitch - 1U) | (surface->depth << 21);
	words[4] = (surface->samples_log2 << 3) |
	    (surface->msfmt << 6) |
	    (surface->view_extent << 7) |
	    (surface->min_array_element << 18);
	words[5] = surface->mip_count |
	    (surface->min_lod << 4) |
	    (surface->mip_tail_start << 8) |
	    (XE2_L1_CACHE_WB << 16);
	words[7] = surface->channels;
	words[8] = (uint32_t)surface->address;
	words[9] = (uint32_t)(surface->address >> 32);
}

/* Packs a SAMPLER_STATE. */
static inline void
xe2_pack_sampler_state(
	uint32_t words[XE2_SAMPLER_DWORDS],
	const struct xe2_sampler_state *sampler)
{
	words[0] = sampler->anisotropic_ewa |
	    ((sampler->lod_bias & 0x1fffU) << 1) |
	    (sampler->min_filter << 14) |
	    (sampler->mag_filter << 17) |
	    (sampler->mip_filter << 20) |
	    (sampler->lod_preclamp << 27);
	words[1] = sampler->cube_control |
	    (sampler->shadow << 1) |
	    (sampler->max_lod << 8) |
	    (sampler->min_lod << 20);
	words[2] = sampler->border_offset & ~63U;
	words[3] = sampler->tcz |
	    (sampler->tcy << 3) |
	    (sampler->tcx << 6) |
	    (sampler->nonnormalized << 10) |
	    (sampler->rounding << 13) |
	    (sampler->max_anisotropy << 19);
}

/* Packs a 3DSTATE_BINDING_TABLE_POOL_ALLOC of a set's binding table pool. */
static inline void
xe2_pack_binding_table_pool(
	uint32_t words[XE2_BINDING_TABLE_POOL_DWORDS],
	const struct xe2_base_addresses *bases)
{
	words[0] = XE2_BINDING_TABLE_POOL_HEADER;
	words[1] = bases->mocs;
	xe2_pack_address(&words[1], bases->binding_table_pool, 0xfffU);
	words[3] = bases->binding_table_pool_bytes & ~0xfffU;
}

#endif
