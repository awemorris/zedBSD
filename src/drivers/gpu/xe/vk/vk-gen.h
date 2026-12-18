/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * What the executor writes differently for each generation of the render
 * engine.
 *
 * The executor writes one command stream for two generations: Xe2
 * (graphics 20.04) and Xe_LPG (graphics 12.70, 12.71 and 12.74), whose
 * commands are those of graphics 12.50, called Gen12.5 below.  Most
 * commands it writes have the same length and the same fields on both and
 * are written with the packers and constants of vk-genxml.h and
 * vk-genxml-3d.h whatever the generation.  The few that differ in a field
 * the executor sets, in their length, or in being written at all are
 * described here, by one constant table for each generation, chosen once
 * from the graphics IP version when the executor attaches.  The code that
 * writes commands reads the table its batch carries and never tests a
 * version number.
 *
 * The table describes the hardware's dispatch: the bytes of a general
 * register and the channels of a thread its packers program.  The layout
 * of a kernel's own data (push data, per-thread data, local IDs) is the
 * compiled binary's (struct xe_shader_binary's grf_bytes and simd).  The
 * two agree for every kernel the executor runs: drv_xe_vk_gen_check_binary()
 * checks it when a kernel is made.
 */

#ifndef DRIVERS_GPU_XE_VK_VK_GEN_H
#define DRIVERS_GPU_XE_VK_VK_GEN_H

#include <stdint.h>

struct xe_shader_binary;
struct xe2_compute_dispatch;
struct xe2_depth_surface;
struct xe2_geometry_stage;
struct xe2_pixel_stage;
struct xe2_vertex_stage;

/*
 * The most dwords a packer of a table writes for one command, which the
 * caller's words hold: 3DSTATE_DEPTH_BUFFER (Gen12.5 10, Xe2 8) and
 * COMPUTE_WALKER (Xe2 40, Gen12.5 39).
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml and
 * gen200.xml (the lengths of 3DSTATE_DEPTH_BUFFER and COMPUTE_WALKER).
 */
#define XE_VK_GEN_MAX_DEPTH_BUFFER_DWORDS	10U
#define XE_VK_GEN_MAX_COMPUTE_WALKER_DWORDS	40U

/*
 * One generation's table.
 *
 * Every table is a constant of vk-gen.c: nothing allocates or frees one,
 * and a pointer to one stays valid as long as the kernel runs.  The
 * executor's device (struct xe_vk_device's gen) and every batch written
 * for it (struct xe_gfx_batch's gen) point to the same table.
 *
 * Values referenced: Mesa 25.0.7 src/intel/genxml/gen125.xml (with the
 * gen120.xml it imports) and gen200.xml: the commands whose length, or
 * whose fields the executor sets, differ between the two generations
 * (3DSTATE_HS, 3DSTATE_TE, 3DSTATE_DEPTH_BUFFER, COMPUTE_WALKER and its
 * INTERFACE_DESCRIPTOR_DATA, 3DSTATE_VS, 3DSTATE_GS, 3DSTATE_PS,
 * 3DSTATE_PS_EXTRA, PIPELINE_SELECT, PIPE_CONTROL, 3DSTATE_VFG) and the
 * commands of Gen12.5 alone (3DSTATE_CLEAR_PARAMS, 3DSTATE_CONSTANT_ALL).
 */
struct xe_vk_gen {
	/* The generation's name in logs and tests: "Xe2" or "Gen12.5". */
	const char *name;

	/*
	 * The bytes of a general register (Xe2 64, Gen12.5 32), which also
	 * give the 32-byte units of a constant buffer's read length for each
	 * register, and the channels of a thread the packers program for the
	 * vertex, geometry, pixel and compute kernels (Xe2 16, Gen12.5 8).
	 */
	uint32_t grf_bytes;
	uint32_t dispatch_simd;

	/*
	 * Command lengths in dwords: 3DSTATE_HS and 3DSTATE_TE, which the
	 * executor writes as zeros after their headers (Xe2 8 and 5, Gen12.5
	 * 9 and 4); 3DSTATE_DEPTH_BUFFER (Xe2 8, Gen12.5 10; the stencil
	 * buffer's command is 8 on both, XE2_STENCIL_BUFFER_DWORDS); and
	 * COMPUTE_WALKER (Xe2 40, Gen12.5 39).
	 */
	uint32_t hs_dwords;
	uint32_t te_dwords;
	uint32_t depth_buffer_dwords;
	uint32_t compute_walker_dwords;

	/*
	 * Bits ORed into, or taken out of, commands whose layout is otherwise
	 * the same; zero on Xe2:
	 * - pipeline_select_bits are ORed into the PIPELINE_SELECT dword
	 *   (Gen12.5: the media sampler DOP clock gate enable, bit 4, whose
	 *   mask bit, bit 12, the executor's PIPELINE_SELECT already sets);
	 * - pipe_control_tile_flush is ORed into a PIPE_CONTROL's second
	 *   dword when it flushes the render target or the depth cache while
	 *   the batch is not in the GPGPU pipeline (Gen12.5: the tile cache
	 *   flush, bit 28);
	 * - pipe_control_gpgpu_drop is taken out of a PIPE_CONTROL's second
	 *   dword while the batch is in the GPGPU pipeline: the 3D flushes,
	 *   stalls and invalidations the compute pipeline must not be given
	 *   (Gen12.5: the render target and depth cache flushes, the tile
	 *   cache flush, the depth stall, the stall at the pixel scoreboard
	 *   and the vertex fetch cache invalidation);
	 * - ps_extra_attribute_enable is ORed into 3DSTATE_PS_EXTRA's second
	 *   dword when the pixel kernel reads attributes from the previous
	 *   stage (Gen12.5: bit 8).
	 * - streamout_force_rendering is ORed into 3DSTATE_STREAMOUT's second
	 *   dword for a draw recorded while an occlusion query is active,
	 *   unless the pipeline discards its primitives, so the stream output
	 *   stage passes them on to be counted (Gen12.5: Force Rendering on,
	 *   bits 24:23 = 3, Wa_18022508906).
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_cmd_buffer.c
	 * lines 1615 to 1660 (the 3D bits held back in the GPGPU pipeline),
	 * src/intel/vulkan/anv_private.h lines 3579 to 3620 (the flush bits
	 * that carry the tile cache flush, and the 3D bits) and
	 * src/intel/vulkan/genX_gfx_state.c lines 898 to 933 (the forced
	 * rendering of the stream output stage during an occlusion query).
	 */
	uint32_t pipeline_select_bits;
	uint32_t pipe_control_tile_flush;
	uint32_t pipe_control_gpgpu_drop;
	uint32_t ps_extra_attribute_enable;
	uint32_t streamout_force_rendering;

	/*
	 * The extent of one 2D Tile64 tile, by the samples each texel holds
	 * in it (one, two, four: the log2 indexes the first dimension) and the
	 * bytes of a texel (1, 2, 4, 8, 16: the log2 indexes the second): the
	 * log2 of the bytes across a row of the tile, then of its rows.  The
	 * two generations differ only for two samples of a 16-byte texel.
	 *
	 * Values referenced: Mesa 25.0.7 src/intel/isl/isl.c (isl_tiling_get_info,
	 * ISL_TILING_64 and ISL_TILING_64_XE2).
	 */
	const uint8_t (*tile64_shape)[5][2];

	/*
	 * Nonzero when a post-sync write must follow the depth, stencil and
	 * hierarchical depth state of every 3D batch, the executor's own
	 * rectangles too (Gen12.5: Wa_14016712196).  The draws make the write
	 * on every generation; the rectangles only where this says so.
	 *
	 * Procedure referenced: Mesa 25.0.7
	 * src/intel/blorp/blorp_genX_exec_brw.h lines 1416 to 1432 (the
	 * post-sync write after the depth and stencil state) and
	 * src/intel/dev/mesa_defs.json (the platforms of the workaround).
	 */
	uint32_t depth_state_post_sync;

	/*
	 * Nonzero when the generation takes a command Xe2 has not:
	 * - clear_params: a 3DSTATE_CLEAR_PARAMS of three dwords, zeros after
	 *   the header, right after every 3DSTATE_HIER_DEPTH_BUFFER;
	 * - constant_all_after_alloc: a 3DSTATE_CONSTANT_ALL of two dwords
	 *   right after 3DSTATE_PUSH_CONSTANT_ALLOC_PS and before the stages'
	 *   3DSTATE_CONSTANT_* commands, updating all five stages with no
	 *   buffer, its second dword carrying the device's internal MOCS in
	 *   bits 6:0 (Wa_18022330953).
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/isl/isl_emit_depth_stencil.c
	 * (the clear parameters before version 20) and
	 * src/intel/vulkan/genX_cmd_draw.c lines 88 to 106 (the constant
	 * command after the push constant allocation, version 12.5).
	 */
	int clear_params;
	int constant_all_after_alloc;

	/*
	 * Nonzero when the executor writes video commands for the generation:
	 * only then does a device with a media GT offer Vulkan video.
	 */
	int video;

	/*
	 * The packers of the commands whose fields differ.  Each writes the
	 * whole command, header included, into words, which hold at least
	 * the command's dwords (the stage commands are as long on both
	 * generations: XE2_VS_DWORDS, XE2_GS_DWORDS, XE2_PS_DWORDS and
	 * XE2_VFG_DWORDS).  They read their inputs only and cannot fail.
	 * - pack_vertex_shader: 3DSTATE_VS of the stage.
	 * - pack_geometry_shader: 3DSTATE_GS of the stage.
	 * - pack_pixel_shader: 3DSTATE_PS of the stage; push_regs is the
	 *   pixel kernel's registers of push data (Gen12.5 enables the push
	 *   constants when it is not zero; Xe2 ignores it).
	 * - pack_depth_surface: 3DSTATE_DEPTH_BUFFER (depth_buffer_dwords) or
	 *   3DSTATE_STENCIL_BUFFER (XE2_STENCIL_BUFFER_DWORDS) as opcode says,
	 *   opcode being XE2_CMD_DEPTH_BUFFER or XE2_CMD_STENCIL_BUFFER.
	 * - pack_compute_walker: COMPUTE_WALKER (compute_walker_dwords) of
	 *   threads of dispatch_simd channels, the dispatch's
	 *   last_thread_mask naming the channels of a group's last thread.
	 * - pack_vfg: 3DSTATE_VFG; list_cut_index nonzero takes the cut index
	 *   of a list; instance_granularity nonzero distributes whole
	 *   instances, which both generations need when the primitive's number
	 *   reaches the pixel stage from the setup (the primitive ID override)
	 *   or the geometry kernel reads it (Wa_14019166699, which Xe2 has as
	 *   well as Gen12.5).  Gen12.5 distributes freely across the pipes,
	 *   the executor having no tessellation stage; Xe2 keeps the strict
	 *   round robin.
	 * A table with a NULL packer is never returned by drv_xe_vk_gen().
	 *
	 * Procedure referenced: Mesa 25.0.7 src/intel/vulkan/genX_pipeline.c
	 * lines 1950 to 1985 (3DSTATE_VFG).
	 */
	void (*pack_vertex_shader)(uint32_t *words, const struct xe2_vertex_stage *stage);
	void (*pack_geometry_shader)(uint32_t *words, const struct xe2_geometry_stage *stage);
	void (*pack_pixel_shader)(uint32_t *words, const struct xe2_pixel_stage *stage, uint32_t push_regs);
	void (*pack_depth_surface)(uint32_t *words, uint32_t opcode, const struct xe2_depth_surface *surface);
	void (*pack_compute_walker)(uint32_t *words, const struct xe2_compute_dispatch *dispatch);
	void (*pack_vfg)(uint32_t *words, uint32_t list_cut_index, uint32_t instance_granularity);
};

/* The tables of Xe2 (graphics 20.04) and of Gen12.5 (graphics 12.70, 12.71 and 12.74). */
extern const struct xe_vk_gen xe_vk_gen_xe2;
extern const struct xe_vk_gen xe_vk_gen_gen125;

/*
 * Returns the table the executor writes commands with for a graphics IP
 * version (the major version times 100 plus the minor, as struct
 * xe_graphics_ip's version_x100), or NULL when it writes none for that
 * version: the executor then offers no Vulkan on the device.
 *
 * graphics_version_x100: any value.  Returns a table whose packers are
 * all set, or NULL.  No precondition, no error.
 */
const struct xe_vk_gen *drv_xe_vk_gen(unsigned graphics_version_x100);

/*
 * Checks that a compiled kernel runs as a table's packers dispatch it:
 * its general registers have the table's grf_bytes and its threads the
 * table's dispatch_simd channels.
 *
 * gen and binary: not NULL (a binary the compiler returned).  Returns 0
 * when both agree, ENOTSUP when either differs (a kernel compiled for
 * another generation); writes nothing.
 */
int drv_xe_vk_gen_check_binary(const struct xe_vk_gen *gen, const struct xe_shader_binary *binary);

#endif
