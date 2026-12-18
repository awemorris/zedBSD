/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tables of what the executor writes differently for each generation of
 * the render engine, and the choice of the table for a device (see vk-gen.h).
 */

#include "vk-gen.h"
#include "vk-genxml.h"
#include "vk-genxml-3d.h"
#include "vk-genxml-gen125.h"
#include "../compiler/compiler.h"

#include <uapi/errno.h>
#include <stdint.h>

/* The two packers of Xe2 whose table entry has one argument more than the packer. */
static void xe_vk_gen_xe2_pixel_shader(uint32_t *words, const struct xe2_pixel_stage *stage, uint32_t push_regs);
static void xe_vk_gen_xe2_vfg(uint32_t *words, uint32_t list_cut_index, uint32_t instance_granularity);

/*
 * The extent of one Tile64 tile of a 2D surface of Xe2, by the samples it
 * holds of each texel (one, two, four) and the bytes of a texel (1, 2, 4, 8,
 * 16): the log2 of the bytes across a row of the tile, and of its rows.
 * The samples of a texel share the tile's 64 KiB, so a tile of more
 * samples covers fewer texels.  A depth or stencil plane interleaves its
 * samples, and its tile is the one of a single sample.
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_tiling_get_info,
 * ISL_TILING_64_XE2: the 2D table of each sample count, Cu the bytes and
 * Cv the rows).
 */
static const uint8_t xe_vk_gen_xe2_tile64[3][5][2] = {
	{ { 8U, 8U }, { 9U, 7U }, { 9U, 7U }, { 10U, 6U }, { 10U, 6U } },
	{ { 7U, 8U }, { 8U, 7U }, { 8U, 7U }, { 9U, 6U }, { 10U, 5U } },
	{ { 7U, 7U }, { 8U, 6U }, { 8U, 6U }, { 9U, 5U }, { 9U, 5U } },
};

/*
 * The Tile64 tile of a 2D surface of Gen12.5, the same as Xe2's but for two
 * samples of a 16-byte texel (512 bytes across, 64 rows).
 *
 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_tiling_get_info,
 * ISL_TILING_64: the 2D table of each sample count, Cu the bytes and Cv the
 * rows).
 */
static const uint8_t xe_vk_gen_gen125_tile64[3][5][2] = {
	{ { 8U, 8U }, { 9U, 7U }, { 9U, 7U }, { 10U, 6U }, { 10U, 6U } },
	{ { 7U, 8U }, { 8U, 7U }, { 8U, 7U }, { 9U, 6U }, { 9U, 6U } },
	{ { 7U, 7U }, { 8U, 6U }, { 8U, 6U }, { 9U, 5U }, { 9U, 5U } },
};

/*
 * The table of Xe2 (graphics 20.04).
 *
 * Every length and packer is the one the executor wrote before the tables
 * existed, so a batch written through this table is the same bytes as one
 * written with the packers of vk-genxml.h and vk-genxml-3d.h directly, except
 * the 3DSTATE_VFG asked for whole instances (xe_vk_gen_xe2_vfg()).  It is
 * constant, and a device and the batches written for it point to it.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen200.xml (3DSTATE_HS 8
 * dwords, 3DSTATE_TE 5, 3DSTATE_DEPTH_BUFFER 8, COMPUTE_WALKER 40; a general
 * register of 64 bytes and the SIMD16 dispatch of the kernels the compiler
 * makes for graphics 20.04).
 */
const struct xe_vk_gen xe_vk_gen_xe2 = {
	"Xe2",					/* name */
	64U,					/* grf_bytes */
	16U,					/* dispatch_simd */
	XE2_HS_DWORDS,				/* hs_dwords */
	XE2_TE_DWORDS,				/* te_dwords */
	XE2_DEPTH_BUFFER_DWORDS,		/* depth_buffer_dwords */
	XE2_COMPUTE_WALKER_DWORDS,		/* compute_walker_dwords */
	0U,					/* pipeline_select_bits */
	0U,					/* pipe_control_tile_flush */
	0U,					/* pipe_control_gpgpu_drop */
	0U,					/* ps_extra_attribute_enable */
	0U,					/* streamout_force_rendering */
	xe_vk_gen_xe2_tile64,			/* tile64_shape */
	0U,					/* depth_state_post_sync */
	0,					/* clear_params */
	0,					/* constant_all_after_alloc */
	1,					/* video */
	xe2_pack_vertex_shader,			/* pack_vertex_shader */
	xe2_pack_geometry_shader,		/* pack_geometry_shader */
	xe_vk_gen_xe2_pixel_shader,		/* pack_pixel_shader */
	xe2_pack_depth_surface,			/* pack_depth_surface */
	xe2_pack_compute_walker,		/* pack_compute_walker */
	xe_vk_gen_xe2_vfg			/* pack_vfg */
};

/*
 * The table of Gen12.5 (graphics 12.70, 12.71 and 12.74).
 *
 * Its packers write the commands of Gen12.5.  It is constant, and a device
 * and the batches written for it point to it.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml, with the
 * gen120.xml it imports: 3DSTATE_HS 9 dwords, 3DSTATE_TE 4,
 * 3DSTATE_DEPTH_BUFFER 10, COMPUTE_WALKER 39; PIPELINE_SELECT bit 4 (the
 * media sampler DOP clock gate enable); PIPE_CONTROL dword 1 bit 0 (depth
 * cache flush), bit 1 (stall at pixel scoreboard), bit 4 (vertex fetch cache
 * invalidate), bit 12 (render target cache flush), bit 13 (depth stall) and
 * bit 28 (tile cache flush); 3DSTATE_PS_EXTRA dword 1 bit 8 (attribute
 * enable); 3DSTATE_STREAMOUT dword 1 bits 24:23 (Force Rendering, Force_on
 * 3; src/intel/genxml/gen80.xml, imported by gen125.xml: in bits 56:55 of the
 * command); a general register of 32 bytes and the SIMD8 dispatch of the
 * kernels the compiler makes for graphics 12.70 to 12.74.
 */
const struct xe_vk_gen xe_vk_gen_gen125 = {
	"Gen12.5",				/* name */
	32U,					/* grf_bytes */
	8U,					/* dispatch_simd */
	9U,					/* hs_dwords */
	4U,					/* te_dwords */
	10U,					/* depth_buffer_dwords */
	39U,					/* compute_walker_dwords */
	1U << 4,				/* pipeline_select_bits */
	1U << 28,				/* pipe_control_tile_flush */
	XE2_PIPE_CONTROL_RENDER_TARGET_FLUSH |
		XE2_PIPE_CONTROL_DEPTH_CACHE_FLUSH |
		XE2_PIPE_CONTROL_DEPTH_STALL |
		XE2_PIPE_CONTROL_STALL_AT_SCOREBOARD |
		XE2_PIPE_CONTROL_VF_CACHE_INVALIDATE |
		(1U << 28),			/* pipe_control_gpgpu_drop */
	1U << 8,				/* ps_extra_attribute_enable */
	3U << 23,				/* streamout_force_rendering */
	xe_vk_gen_gen125_tile64,		/* tile64_shape */
	1U,					/* depth_state_post_sync */
	1,					/* clear_params */
	1,					/* constant_all_after_alloc */
	0,					/* video */
	gen125_pack_vertex_shader,		/* pack_vertex_shader */
	gen125_pack_geometry_shader,		/* pack_geometry_shader */
	gen125_pack_pixel_shader,		/* pack_pixel_shader */
	gen125_pack_depth_surface,		/* pack_depth_surface */
	gen125_pack_compute_walker,		/* pack_compute_walker */
	gen125_pack_vfg				/* pack_vfg */
};

/*
 * Returns the table the executor writes commands with for a graphics IP
 * version, or NULL when it writes none for that version.
 *
 * Graphics 20.04 (Xe2_LPG, Lunar Lake) takes the table of Xe2; graphics
 * 12.70, 12.71 and 12.74 (Xe_LPG and Xe_LPG+, the graphics of Meteor Lake
 * and Arrow Lake) take that of Gen12.5.  These are the versions
 * drv_xe_shader_target() has a target for: a version is served by a table
 * and a compiler target together or not at all.
 */
const struct xe_vk_gen *
drv_xe_vk_gen(
	unsigned graphics_version_x100)
{
	/* Graphics 20.04 is Xe2, whose commands the executor writes. */
	if (graphics_version_x100 == 2004U)
		return &xe_vk_gen_xe2;

	/* Graphics 12.70, 12.71 and 12.74 write the commands of Gen12.5. */
	if (graphics_version_x100 == 1270U)
		return &xe_vk_gen_gen125;
	if (graphics_version_x100 == 1271U)
		return &xe_vk_gen_gen125;
	if (graphics_version_x100 == 1274U)
		return &xe_vk_gen_gen125;

	/* Any other version has no table, so the executor offers no Vulkan there. */
	return NULL;
}

/*
 * Checks that a compiled kernel runs as a table's packers dispatch it.
 *
 * Returns 0 when the kernel's register size and thread width are the
 * table's, and ENOTSUP when either differs.
 */
int
drv_xe_vk_gen_check_binary(
	const struct xe_vk_gen *gen,
	const struct xe_shader_binary *binary)
{
	/* A kernel compiled for another register size cannot run under the table. */
	if (binary->grf_bytes != gen->grf_bytes)
		return ENOTSUP;

	/* A kernel compiled for another thread width cannot run under the table. */
	if (binary->simd != gen->dispatch_simd)
		return ENOTSUP;

	/* Succeeded: the kernel and the table agree. */
	return 0;
}

/* Packs the 3DSTATE_PS of Xe2, which has no push constant enable to set from the push registers. */
static void
xe_vk_gen_xe2_pixel_shader(
	uint32_t *words,
	const struct xe2_pixel_stage *stage,
	uint32_t push_regs)
{
	/* Xe2 reads its push constants without being told how many registers there are. */
	(void)push_regs;

	/* Packs the command. */
	xe2_pack_pixel_shader(words, stage);
}

/*
 * Packs the 3DSTATE_VFG of Xe2, whose distribution granularity is the batch
 * unless the caller asks for whole instances.  Xe2 needs them as Gen12.5
 * does, when the primitive's number reaches the pixel stage from the setup or
 * the geometry kernel reads it (Wa_14019166699 applies to graphics 20.04 as
 * well).
 *
 * Values referenced: Mesa 25.0.7 src/intel/dev/mesa_defs.json (the
 * workaround 14019166699 on LNL) and src/intel/vulkan/genX_pipeline.c lines
 * 1950 to 1985 (the instance level granularity when the workaround applies).
 */
static void
xe_vk_gen_xe2_vfg(
	uint32_t *words,
	uint32_t list_cut_index,
	uint32_t instance_granularity)
{
	/* Packs the command, at the batch granularity. */
	xe2_pack_vfg(words, list_cut_index);

	/* Whole instances distributed together, when the caller asks. */
	if (instance_granularity != 0U)
		words[1] |= XE2_VFG_INSTANCE_GRANULARITY;
}
