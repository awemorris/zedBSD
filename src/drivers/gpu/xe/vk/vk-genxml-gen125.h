/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The commands of Gen12.5 (graphics 12.50, which graphics 12.70, 12.71 and
 * 12.74 use) that differ from Xe2's in a field or in length, and the
 * commands of Gen12.5 alone: their constants and the packers of the
 * commands the executor sets fields of.
 *
 * The packers take the structures the Xe2 packers take (vk-genxml.h and
 * vk-genxml-3d.h), because the executor's inputs do not depend on the
 * generation.  Which packers a device uses is decided by the table of
 * vk-gen.h.  Each packer writes every dword of its command itself, so a
 * dword that differs from Xe2's cannot be left holding Xe2's value.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GENXML_GEN125_H
#define DRIVERS_GPU_XE_VK_VK_GENXML_GEN125_H

#include "vk-genxml.h"
#include "vk-genxml-3d.h"

#include <stdint.h>

/*
 * 3DSTATE_CLEAR_PARAMS and 3DSTATE_CONSTANT_ALL, which Xe2 does not have:
 * the high sixteen bits of the header and the length in dwords of each
 * (the constant command's length is without a buffer), and the dword 0 bits
 * that select every shader stage for the constant command to update.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (3DSTATE_CLEAR_PARAMS: command type 3, subtype 3, opcode 0, sub-opcode 4,
 * length 3; 3DSTATE_CONSTANT_ALL: sub-opcode 109, length 2, Shader Update
 * Enable in bits 12:8, one bit for each of the five stages).
 */
#define GEN125_CMD_CLEAR_PARAMS			0x7804U
#define GEN125_CLEAR_PARAMS_DWORDS		3U
#define GEN125_CMD_CONSTANT_ALL			0x786dU
#define GEN125_CONSTANT_ALL_DWORDS		2U
#define GEN125_CONSTANT_ALL_UPDATE_ALL		(0x1fU << 8)

/*
 * The lengths in dwords of the commands whose length differs from Xe2's:
 * 3DSTATE_DEPTH_BUFFER (3DSTATE_STENCIL_BUFFER is 8 on both generations),
 * 3DSTATE_HS and 3DSTATE_TE.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (3DSTATE_DEPTH_BUFFER length 10, 3DSTATE_HS length 9, 3DSTATE_TE length 4).
 */
#define GEN125_DEPTH_BUFFER_DWORDS		10U
#define GEN125_HS_DWORDS			9U
#define GEN125_TE_DWORDS			4U

/*
 * COMPUTE_WALKER: thirty-nine dwords; the body follows the header, its
 * first dword unused.  The interface descriptor is dwords 18 to 25, the
 * post-sync data dwords 26 to 30, the inline data dwords 31 to 38.  The
 * opcode is Xe2's; only the length differs.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (COMPUTE_WALKER length 39; COMPUTE_WALKER_BODY starts at the command's
 * dword 1, and its INTERFACE_DESCRIPTOR_DATA at its dword 17, POSTSYNC_DATA
 * at 25 and inline data at 30).
 */
#define GEN125_COMPUTE_WALKER_DWORDS		39U
#define GEN125_COMPUTE_WALKER_HEADER		(0x72080000U | (GEN125_COMPUTE_WALKER_DWORDS - 2U))
#define GEN125_COMPUTE_WALKER_INTERFACE		18U
#define GEN125_COMPUTE_WALKER_POST_SYNC		26U
#define GEN125_COMPUTE_WALKER_INLINE		31U

/*
 * The dispatch bits of the stage commands: the vertex shader on SIMD8, the
 * geometry shader on SIMD8, and the pixel shader's kernel 0 on eight pixels
 * with its push constants enabled.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_VS
 * dword 7 bit 2, SIMD8 Dispatch Enable; 3DSTATE_GS dword 7 bits 12:11,
 * Dispatch Mode DISPATCH_MODE_SIMD8 3; 3DSTATE_PS dword 6 bit 0, 8 Pixel
 * Dispatch Enable, and bit 11, Push Constant Enable).
 */
#define GEN125_VS_SIMD8_DISPATCH		(1U << 2)
#define GEN125_GS_DISPATCH_SIMD8		(3U << 11)
#define GEN125_PS_8_PIXEL_DISPATCH		1U
#define GEN125_PS_PUSH_CONSTANT_ENABLE		(1U << 11)

/*
 * 3DSTATE_VFG's distribution of the vertex fetch across the pipes: free
 * distribution, which Gen12.5 uses when there is no tessellation, and the
 * granularity of a whole instance.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_VFG
 * dword 1: Distribution Granularity in bits 1:0, InstanceLevelGranularity 1;
 * Distribution Mode in bit 4, RR_FREE 1).
 */
#define GEN125_VFG_DISTRIBUTION_FREE		(1U << 4)
#define GEN125_VFG_INSTANCE_GRANULARITY		1U

/*
 * Packs a 3DSTATE_VS of an enabled vertex stage with statistics, whose
 * kernel runs SIMD8.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_VS:
 * Kernel Start Pointer dwords 1 and 2, Binding Table Entry Count 25:18 and
 * Sampler Count 29:27 of dword 3, Dispatch GRF Start Register For URB Data
 * 24:20 and Vertex URB Entry Read Length 16:11 of dword 6, Enable bit 0,
 * SIMD8 Dispatch Enable bit 2, Statistics Enable bit 10 and Maximum Number
 * of Threads 31:22 of dword 7).
 */
static inline void
gen125_pack_vertex_shader(
	uint32_t *words,
	const struct xe2_vertex_stage *stage)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_VS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four, none when the kernel samples nothing. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * The kernel, whose upper dword is zero; the samplers and the binding
	 * table entries; the first payload register and the read length in
	 * pairs of slots from slot 0; the threads less one, statistics, the
	 * enable and the SIMD8 dispatch.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_VS, XE2_VS_DWORDS);
	words[1] = stage->kernel_offset & ~63U;
	words[2] = 0U;
	words[3] = (groups << 27) | ((stage->binding_entries & 0xffU) << 18);
	words[6] = (stage->grf_start << 20) | (((stage->attributes + 1U) / 2U) << 11);
	words[7] = ((stage->threads - 1U) << 22) | (1U << 10) | 1U | GEN125_VS_SIMD8_DISPATCH;
}

/*
 * Packs a 3DSTATE_GS of an enabled geometry stage with statistics, whose
 * kernel runs SIMD8.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_GS:
 * Expected Vertex Count 5:0, Binding Table Entry Count 25:18 and Sampler
 * Count 29:27 of dword 3; Dispatch GRF Start Register For URB Data 3:0,
 * Include Vertex Handles bit 10, Output Topology 22:17, Output Vertex Size
 * 28:23 and Dispatch GRF Start Register For URB Data 5:4 in 30:29 of dword 6;
 * Enable bit 0, Include Primitive ID bit 4, Statistics Enable bit 10,
 * Dispatch Mode 12:11, Instance Control 19:15 and Control Data Header Size
 * 23:20 of dword 7; Maximum Number of Threads 8:0 and Control Data Format
 * bit 31 of dword 8).
 */
static inline void
gen125_pack_geometry_shader(
	uint32_t *words,
	const struct xe2_geometry_stage *stage)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < XE2_GS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four, none when the kernel samples nothing. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * The kernel; the vertices of an input primitive, the samplers and the
	 * binding table entries; the first payload register (bits 3:0, and
	 * bits 5:4 in bits 30:29), no vertex data read, the input vertices'
	 * handles included, the output topology and the output vertex's size
	 * in 16-byte units less one; the stage enabled, the primitive's number
	 * when asked, statistics, the SIMD8 dispatch, the instances of a
	 * primitive less one and the control data header's size; the threads
	 * less one and the control data's format.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_GS, XE2_GS_DWORDS);
	words[1] = stage->kernel_offset & ~63U;
	words[2] = 0U;
	words[3] = (stage->vertices_in & 0x3fU) | ((stage->binding_entries & 0xffU) << 18) | (groups << 27);
	words[6] = (stage->grf_start & 0xfU) |
	    XE2_GS_INCLUDE_VERTEX_HANDLES |
	    (stage->topology << 17) |
	    ((stage->vertex_hwords * 2U - 1U) << 23) |
	    (((stage->grf_start >> 4) & 0x3U) << 29);
	words[7] = 1U |
	    ((stage->primitive_id != 0U ? 1U : 0U) << 4) |
	    (1U << 10) |
	    GEN125_GS_DISPATCH_SIMD8 |
	    ((stage->invocations - 1U) << 15) |
	    (stage->control_hwords << 20);
	words[8] = (stage->threads - 1U) | (stage->control_format << 31);
}

/*
 * Packs a 3DSTATE_PS of a SIMD8 pixel kernel 0.
 *
 * Kernel 0 needs no enable bit: the low bits of its start dword belong to
 * the start address.  The constants of the push data are enabled when the
 * kernel is given registers of push data.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_PS:
 * Kernel Start Pointer 0 in dwords 1 and 2, Binding Table Entry Count
 * 25:18, Sampler Count 29:27 and Vector Mask Enable bit 30 of dword 3;
 * 8 Pixel Dispatch Enable bit 0, Push Constant Enable bit 11 and Maximum
 * Number of Threads Per PSD 31:23 of dword 6; Dispatch GRF Start Register
 * For Constant Setup Data 0 in 22:16 of dword 7) and Mesa 25.0.7
 * src/intel/common/intel_genX_state_brw.h (intel_set_ps_dispatch_state: the
 * SIMD8 kernel is 8 Pixel Dispatch Enable with its start in kernel 0).
 */
static inline void
gen125_pack_pixel_shader(
	uint32_t *words,
	const struct xe2_pixel_stage *stage,
	uint32_t push_regs)
{
	uint32_t groups;
	uint32_t index;

	/* Clears the words: the fields not set below stay zero, kernels 1 and 2 included. */
	for (index = 0U; index < XE2_PS_DWORDS; index++)
		words[index] = 0U;

	/* The samplers in groups of four. */
	groups = (stage->samplers + 3U) / 4U;

	/*
	 * The kernel's start, with no enable bit in it; the vector mask, the
	 * samplers and the binding table entries; the eight pixel dispatch and
	 * the threads of a dispatcher less one; the first payload register of
	 * kernel 0.
	 */
	words[0] = XE2_3D_HEADER(XE2_CMD_PS, XE2_PS_DWORDS);
	words[1] = stage->kernel_offset & ~63U;
	words[3] = (groups << 27) | ((stage->binding_entries & 0xffU) << 18);
	if (stage->vector_mask != 0U)
		words[3] |= 1U << 30;
	words[6] = ((stage->threads_per_psd - 1U) << 23) | GEN125_PS_8_PIXEL_DISPATCH;
	words[7] = (stage->grf_start & 0x7fU) << 16;

	/* The push constants are enabled only when the kernel has registers of push data. */
	if (push_regs != 0U)
		words[6] |= GEN125_PS_PUSH_CONSTANT_ENABLE;
}

/*
 * Packs a 3DSTATE_DEPTH_BUFFER (ten dwords) or a 3DSTATE_STENCIL_BUFFER
 * (eight dwords), as opcode says, writing only the dwords of the command.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (3DSTATE_DEPTH_BUFFER and 3DSTATE_STENCIL_BUFFER: the surface type, format
 * and pitch of dword 1, the base address in dwords 2 and 3, the extent in
 * dword 4, the MOCS, first layer and depth in dword 5, the tile mode and mip
 * tail start in dword 6, the QPitch and render target view extent in dword 7;
 * dwords 8 and 9 of the depth buffer hold nothing the executor sets).
 */
static inline void
gen125_pack_depth_surface(
	uint32_t *words,
	uint32_t opcode,
	const struct xe2_depth_surface *surface)
{
	uint32_t dwords;
	uint32_t index;

	/* The depth buffer is longer than the stencil buffer. */
	dwords = XE2_STENCIL_BUFFER_DWORDS;
	if (opcode == XE2_CMD_DEPTH_BUFFER)
		dwords = GEN125_DEPTH_BUFFER_DWORDS;

	/* Clears the words: a null buffer is only its type. */
	for (index = 0U; index < dwords; index++)
		words[index] = 0U;
	words[0] = XE2_3D_HEADER(opcode, dwords);
	words[1] = (surface->type << 29) | (surface->format << 24);
	if (surface->type == XE2_DEPTH_SURFTYPE_NULL)
		return;

	/*
	 * The write enable and the pitch; the address; the extent; the MOCS,
	 * the first layer and the layers; Tile4 or Tile64, no level in the mip tail;
	 * the QPitch and the render target view extent (the layers again).
	 */
	words[1] |= (surface->write << 28) | (surface->pitch - 1U);
	words[2] = (uint32_t)surface->address;
	words[3] = (uint32_t)(surface->address >> 32);
	words[4] = ((surface->width - 1U) << 1) | ((surface->height - 1U) << 17);
	words[5] = surface->mocs | ((surface->min_array_element & 0x7ffU) << 8) | ((surface->depth & 0x7ffU) << 20);
	words[6] = XE2_DEPTH_TILE4 | XE2_DEPTH_NO_MIP_TAIL;
	if (surface->tile64 != 0U)
		words[6] = XE2_DEPTH_TILE64 | XE2_DEPTH_TILE64_MIP_TAIL;
	words[7] = (surface->qpitch / 4U) | ((surface->depth & 0x7ffU) << 21);
}

/*
 * Packs a COMPUTE_WALKER for a dispatch of SIMD8 threads, with thread
 * preemption on and no local IDs generated.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml
 * (COMPUTE_WALKER: Indirect Parameter Enable bit 10; COMPUTE_WALKER_BODY:
 * Indirect Data Length, Indirect Data Start Address, Message SIMD and SIMD
 * Size (0 is SIMD8), Execution Mask, the three group dimensions;
 * INTERFACE_DESCRIPTOR_DATA: Thread Preemption Disable bit 20 of dword 2 (0
 * leaves it on), Sampler Count and Sampler State Pointer, Binding Table
 * Entry Count and Binding Table Pointer, Number of Threads in GPGPU Thread
 * Group 9:0, Shared Local Memory Size 20:16 and Number Of Barriers 30:28 of
 * dword 5, Preferred SLM Allocation Size of dword 6; POSTSYNC_DATA:
 * Operation 1:0, MOCS 10:4, Destination Address) and Mesa 25.0.7
 * src/intel/vulkan/genX_cmd_compute.c (the interface descriptor leaves
 * Thread Preemption Disable clear; the SIMD size and the message SIMD are
 * the dispatch width over sixteen, so 0 for SIMD8).
 */
static inline void
gen125_pack_compute_walker(
	uint32_t *words,
	const struct xe2_compute_dispatch *dispatch)
{
	uint32_t *interface;
	uint32_t *post_sync;
	uint32_t index;
	uint32_t shared;

	/* Clears the words: the fields not set below stay zero. */
	for (index = 0U; index < GEN125_COMPUTE_WALKER_DWORDS; index++)
		words[index] = 0U;

	/* The header, and the indirect data's length and 64-byte aligned start. */
	words[0] = GEN125_COMPUTE_WALKER_HEADER;
	if (dispatch->indirect != 0U)
		words[0] |= XE2_COMPUTE_WALKER_INDIRECT;
	words[2] = dispatch->indirect_bytes & 0x1ffffU;
	words[3] = dispatch->indirect_data & ~63U;

	/* SIMD8 threads and messages (both zero), a linear walk, no local IDs generated. */
	words[4] = 0U;

	/* The channels of a group's last thread that run, and the group counts. */
	words[5] = dispatch->last_thread_mask;
	words[7] = dispatch->groups[0];
	words[8] = dispatch->groups[1];
	words[9] = dispatch->groups[2];

	/*
	 * The interface descriptor: the kernel, its samplers (a count in
	 * fours) and binding table, the threads of a group, the shared memory
	 * and the barrier.  Thread preemption stays on because its disable bit
	 * is zero, and the preferred shared memory size is zero.  The binding
	 * table's entry count is zero, whatever the dispatch's binding_entries
	 * (which Xe2 programs), so that the entries are not prefetched on every
	 * thread dispatch.
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_compute.c
	 * lines 359 to 361 (Binding Table Entry Count is 0 on version 12.5, "to
	 * avoid prefetching on every thread dispatch").
	 */
	interface = &words[GEN125_COMPUTE_WALKER_INTERFACE];
	interface[0] = dispatch->kernel_offset & ~63U;
	interface[2] = 0U;
	interface[3] = (dispatch->sampler_state & ~31U) | (((dispatch->samplers + 3U) / 4U) << 2);
	interface[4] = dispatch->binding_table & ~31U;
	shared = xe2_shared_memory_code(dispatch->shared_bytes);
	interface[5] = (dispatch->group_threads & 0x3ffU) | (shared << 16);
	if (dispatch->barrier != 0U)
		interface[5] |= 1U << 28;
	interface[6] = 0U;
	interface[7] = 0U;

	/* The post-sync data: a write of the timestamp when an address is given. */
	post_sync = &words[GEN125_COMPUTE_WALKER_POST_SYNC];
	post_sync[0] = dispatch->mocs << 4;
	if (dispatch->post_sync_address != 0U) {
		post_sync[0] |= 3U;
		post_sync[1] = 0U;
		xe2_pack_address(&post_sync[1], dispatch->post_sync_address, 7U);
	}
}

/*
 * Packs a 3DSTATE_VFG: free distribution of the vertex fetch across the
 * pipes, the cut index of a list taken when primitive restart is on, and
 * whole instances distributed together when instance_granularity is
 * nonzero.
 *
 * The executor writes no tessellation stage, so the distribution is always
 * free.  The caller decides the granularity: whole instances are needed when
 * the setup overrides the primitive's number for the pixel stage or the
 * geometry kernel reads it.  The packer does not decide.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (3DSTATE_VFG:
 * dword 1 Distribution Granularity 1:0, List Cut Index Enable bit 3 and
 * Distribution Mode bit 4; dword 2 the List 1, 2, 3 and N batch size scales;
 * dword 3 the Strip and Patch batch size scales and the Patch multiplier).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c lines
 * 1950 to 1985 (RR_FREE without a tessellation evaluation stage, the
 * instance level granularity when the workaround for the primitive's number
 * applies, and the batch size scales).
 */
static inline void
gen125_pack_vfg(
	uint32_t *words,
	uint32_t list_cut_index,
	uint32_t instance_granularity)
{
	/* The header, and free distribution. */
	words[0] = XE2_3D_HEADER(XE2_CMD_VFG, XE2_VFG_DWORDS);
	words[1] = GEN125_VFG_DISTRIBUTION_FREE;

	/* The cut index of a list, when primitive restart is on. */
	if (list_cut_index != 0U)
		words[1] |= XE2_VFG_LIST_CUT_INDEX;

	/* Whole instances distributed together, when the caller asks. */
	if (instance_granularity != 0U)
		words[1] |= GEN125_VFG_INSTANCE_GRANULARITY;

	/* The batch size scales of the lists, the strips and the patches. */
	words[2] = XE2_VFG_LIST_SCALES;
	words[3] = XE2_VFG_STRIP_PATCH_SCALES;
}

#endif
