/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The xe backend: common scalar shader IR to EU code, for the Xe2 target
 * (Lunar Lake) and the Gen12.5 target (Meteor Lake, Arrow Lake).
 *
 * The caller names the target (struct xe_eu_target in compiler/eu.h),
 * chosen from the graphics version of the device's description with
 * drv_xe_shader_target().  A kernel runs as many channels as one general
 * register holds 32-bit values -- sixteen (SIMD16) of a 64-byte register
 * on Xe2, eight (SIMD8) of a 32-byte register on Gen12.5 -- so one register
 * holds a 32-bit value of every channel on either target.  The binary says
 * which (`grf_bytes`, `simd`), and every size below that is counted in
 * registers is counted in registers of that many bytes.
 *
 * The compiler touches no device.  It returns the encoded instruction words
 * together with what a dispatch has to program around them; placing the
 * words in GPU memory, and filling the data the kernel reads at its start,
 * stays with the caller.
 */

#ifndef DRIVERS_GPU_XE_COMPILER_COMPILER_H
#define DRIVERS_GPU_XE_COMPILER_COMPILER_H

#include "../../compiler/spirv.h"

#include <stddef.h>
#include <stdint.h>

/* The instruction set target of a compile (compiler/eu.h). */
struct xe_eu_target;

/*
 * The most uniform blocks and storage buffers a kernel reads: the twelve
 * uniform blocks and sixteen storage buffers one stage may use, the texel
 * buffer and the shape's block of each of the four storage images it may
 * use (DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES), and a compute kernel's
 * buffer of its group counts.
 */
#define XE_SHADER_MAX_UNIFORM_BLOCKS	12U
#define XE_SHADER_MAX_STORAGE_BUFFERS	16U
#define XE_SHADER_MAX_STORAGE_IMAGES	4U
#define XE_SHADER_MAX_BLOCKS		(XE_SHADER_MAX_UNIFORM_BLOCKS + XE_SHADER_MAX_STORAGE_BUFFERS + 2U * XE_SHADER_MAX_STORAGE_IMAGES + 1U)

/*
 * The push data a kernel is given at most, in bytes.  A uniform block that
 * does not fit beside the push constants and the other blocks is read from
 * memory instead (struct xe_shader_block, `pulled`).
 */
#define XE_SHADER_MAX_PUSH_BYTES	1024U

/*
 * What the parse lowers beyond the shared profile for this backend
 * (drv_gpu_shader_parse_features()): the fragment shader's FragDepth output
 * and its SampleMask input and output, OpImageQueryLod (the sampler's LOD
 * message), the size of a uniform texel buffer (the sampler's resinfo of
 * level 0 on its buffer surface), input attachments as sampled images
 * fetched at the pixel, the storage images, lowered to a storage buffer of
 * their texels and a pushed block of their views' shapes (the backend has
 * no typed surface message of its own), modules of several functions (the
 * calls inlined before the parse), and a uniform block read through an
 * index known only at run time as one read at the named element (the block
 * pulled from memory), a geometry shader of several invocations to a
 * primitive or one that writes gl_PointSize, and the sample count of a
 * multisampled image (OpImageQuerySamples, the sampler's sampleinfo message)
 * and a fetch from an array of multisampled images.  A compute shader's
 * images are read with the same sampler messages as a draw's.
 */
#define XE_SHADER_SPIRV_FEATURES	(DRV_GPU_SPIRV_FEATURE_FRAG_DEPTH | DRV_GPU_SPIRV_FEATURE_SAMPLE_MASK | \
					 DRV_GPU_SPIRV_FEATURE_QUERY_LOD | DRV_GPU_SPIRV_FEATURE_TEXEL_BUFFER_SIZE | \
					 DRV_GPU_SPIRV_FEATURE_LOWER_INPUT_ATTACHMENTS | DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES | \
					 DRV_GPU_SPIRV_FEATURE_INLINE_CALLS | DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS | \
					 DRV_GPU_SPIRV_FEATURE_GEOMETRY_INVOCATIONS | DRV_GPU_SPIRV_FEATURE_GEOMETRY_POINT_SIZE | \
					 DRV_GPU_SPIRV_FEATURE_QUERY_SAMPLES | DRV_GPU_SPIRV_FEATURE_COMPUTE_IMAGES)

/*
 * The arrays of descriptors the compiler lowers: each element is a sampled
 * image (`sampler_element`) or a block (struct xe_shader_block, `element`)
 * of its own.
 */
#define XE_SHADER_SPIRV_FEATURES_ARRAYS	(DRV_GPU_SPIRV_FEATURE_SAMPLER_ARRAYS | DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS)

/*
 * The sampled images a kernel reads: the n-th is binding table entry 1 + n
 * and sampler n.
 */
#define XE_SHADER_MAX_SAMPLERS		16U

/* The most vertex attributes, varyings and interpolated inputs of a kernel. */
#define XE_SHADER_MAX_INPUTS		16U

/*
 * The colour locations a fragment shader may write, one render target each,
 * and the binding table entry of render target n: entry 0 for the first
 * (the textures follow it at 1 + m), 16 + n past the sixteen textures for
 * the others.
 */
#define XE_SHADER_MAX_COLOR_OUTPUTS	4U
#define XE_SHADER_RT_BTI(n)		((uint32_t)(n) + 16U * (uint32_t)((n) != 0U))

/*
 * Compute: the registers of per-thread data after the cross-thread data,
 * in this order -- LocalInvocationID x, y, z and LocalInvocationIndex of the
 * thread's channels (`simd` of them), a dword each.
 */
#define XE_SHADER_PER_THREAD_REGS	4U

/*
 * One uniform block a kernel reads, delivered with its push constants.
 *
 * The caller copies bytes [offset, offset + bytes) of the buffer bound at
 * (set, binding) to byte `push_offset` of the stage's push data, or, for a
 * storage buffer or a pulled uniform block, puts its address there.
 */
struct xe_shader_block {
	uint32_t set;
	uint32_t binding;

	/*
	 * The element of the binding's array of descriptors the block is; zero
	 * for a binding that is not an array.
	 */
	uint32_t element;
	uint32_t offset;
	uint32_t bytes;
	uint32_t push_offset;

	/*
	 * Nonzero for a storage buffer and for a pulled uniform block: the
	 * caller puts the 64-bit GPU address of the buffer's descriptor range
	 * at push_offset (the low word first), and the range's bytes in the
	 * word after it, instead of a copy of its words.
	 */
	uint32_t address;

	/*
	 * Nonzero for a uniform block the kernel reads from memory at that
	 * address, one word at a time, because it did not fit the push data
	 * (`address` is nonzero too).
	 */
	uint32_t pulled;
};

/*
 * A compiled shader: the EU instruction words and the layout a dispatch
 * needs.
 *
 * The compiler allocates it and drv_xe_shader_binary_free() releases it.
 * The caller copies `code` into a GPU object before the shader runs.
 */
struct xe_shader_binary {
	uint32_t *code;
	uint32_t code_bytes;
	enum drv_gpu_shader_stage stage;

	/* One past the highest general register the kernel uses. */
	uint32_t grf_used;

	/*
	 * The bytes of one general register of the target the kernel was
	 * compiled for (64 on Xe2, 32 on Gen12.5): the unit of every count of
	 * registers below, and of the push data and the per-thread data a
	 * dispatch delivers.
	 */
	uint32_t grf_bytes;

	/*
	 * The channels of one thread of the kernel (16 on Xe2, 8 on Gen12.5):
	 * the dispatch's SIMD width, and the invocations (compute), vertices
	 * (vertex), pixels (fragment) or input primitives (geometry) one thread
	 * runs.
	 */
	uint32_t simd;

	/*
	 * The sampled images: the n-th is binding table entry 1 + n and sampler
	 * n, the element `sampler_element[n]` of the binding's array of
	 * descriptors (zero for a binding that is not an array).
	 */
	uint32_t sampler_count;
	uint32_t sampler_set[XE_SHADER_MAX_SAMPLERS];
	uint32_t sampler_binding[XE_SHADER_MAX_SAMPLERS];
	uint32_t sampler_element[XE_SHADER_MAX_SAMPLERS];

	/*
	 * Vertex and fragment: the register the push data starts at, after the
	 * registers the dispatch always writes; the attributes (vertex) or the
	 * inputs' setup data (fragment) follow the push data.
	 */
	uint32_t dispatch_grf_start;

	/*
	 * Registers of push data, grf_bytes each: the push constants first
	 * (push_constant_bytes of them), then the uniform blocks and the
	 * storage buffers' addresses.
	 */
	uint32_t push_regs;
	uint32_t push_constant_bytes;

	/* The uniform blocks delivered after the push constants. */
	uint32_t block_count;
	struct xe_shader_block blocks[XE_SHADER_MAX_BLOCKS];

	/*
	 * Compute: the workgroup's size along x, y and z, and the data the
	 * kernel reads at its start from the dispatch's indirect data (whose
	 * 64-byte aligned address the dispatch gives in dword 0 of the thread
	 * header, a 32-bit flat address): `cross_thread_regs` registers every
	 * thread of a group reads (the push data above), then, for thread t of
	 * the group, `per_thread_regs` registers of its own at byte
	 * grf_bytes * (cross_thread_regs + t * per_thread_regs) -- the x, y and
	 * z of each channel's invocation in the group and its linear index, one
	 * register each (XE_SHADER_PER_THREAD_REGS), or none when the kernel
	 * reads none of them.  Channel c of thread t is invocation simd * t + c
	 * of the group, in x-major order.  A block whose set is
	 * DRV_GPU_IR_SYSTEM_SET takes the address of the three group counts.
	 * Zero for another stage.
	 */
	uint32_t local_size[3];
	uint32_t cross_thread_regs;
	uint32_t per_thread_regs;

	/* Compute: the threads of one workgroup, `simd` invocations to a thread. */
	uint32_t group_threads;

	/*
	 * Compute: the bytes of shared memory the workgroup needs (0 for
	 * none), and nonzero when the kernel waits at a workgroup barrier; the
	 * dispatch programs both in the interface descriptor.
	 */
	uint32_t shared_bytes;
	uint32_t uses_barrier;

	/*
	 * Vertex: the attributes, four registers each (x, y, z, w of the
	 * thread's `simd` vertices); fragment: the interpolated inputs, whose
	 * setup data comes five components to a 64-byte register on Xe2 and two
	 * components to a 32-byte register on Gen12.5, an input taking four
	 * whether or not the kernel reads them all.  In ascending location
	 * order: the payload order.
	 */
	uint32_t input_count;
	uint32_t input_locations[XE_SHADER_MAX_INPUTS];

	/* Fragment: bit n is set when input n (in payload order) is Flat, set up as the provoking vertex's value. */
	uint32_t input_flat_mask;

	/*
	 * Vertex: the VUE slots after the header and the position, and the
	 * location each holds, ascending; fragment: equal to input_count.
	 */
	uint32_t varying_count;
	uint32_t varying_locations[XE_SHADER_MAX_INPUTS];

	/*
	 * Fragment: nonzero when the kernel discards pixels (Pixel Shader Kills
	 * Pixel); when it writes memory, and for the EarlyFragmentTests
	 * execution mode, which decide when the depth and stencil tests run;
	 * when it writes a second colour (Location 0 Index 1) with one
	 * dual-source render-target write.
	 */
	uint32_t uses_kill;
	uint32_t writes_memory;
	uint32_t early_fragment_tests;
	uint32_t dual_source;

	/* Vertex and geometry: nonzero when the kernel writes the point size into its VUE header. */
	uint32_t writes_point_size;

	/*
	 * Fragment: what the payload carries after the perspective
	 * barycentrics (which it always carries), each only when the kernel
	 * reads it, in this order: the linear barycentrics (two registers), the
	 * source depth, the source w and the input coverage mask (a register
	 * each); and nonzero when the kernel writes gl_FragDepth or
	 * gl_SampleMask, which every render-target write then carries.
	 */
	uint32_t uses_linear_barycentrics;
	uint32_t uses_source_depth;
	uint32_t uses_source_w;
	uint32_t uses_coverage_mask;
	uint32_t writes_depth;
	uint32_t writes_sample_mask;

	/*
	 * Geometry: what the draw programs in 3DSTATE_GS and the URB.  A
	 * geometry thread runs `simd` channels, one input primitive each
	 * (3DSTATE_GS Dispatch Mode SIMD8, the enumerant Xe2 keeps for its
	 * sixteen), and writes its output vertices with URB messages: through
	 * the LSC on Xe2, through the URB shared function on Gen12.5.
	 *
	 *  - vertices_in: the vertices of one input primitive (1 points, 2
	 *    lines, 3 triangles; 4 and 6 with adjacency).
	 *  - output_topology: the primitive emitted (3D_Prim_Topo_Type, one of
	 *    DRV_GPU_IR_OUTPUT_*).
	 *  - output_vertex_hwords: one output vertex's VUE in 32-byte units.
	 *  - control_data_hwords: the control data header in 32-byte units,
	 *    0 when the kernel writes none.
	 *  - control_data_format: the header's format, 0 cut bits, 1 stream IDs.
	 *  - urb_entry_size: the output URB entry (the control data header and
	 *    every output vertex) in 64-byte units, at least 1.
	 *  - invocations: how many times the shader runs for each input
	 *    primitive (Vulkan's Invocations, 1 when the shader names none); the
	 *    draw programs Instance Control as this less one.
	 *  - uses_primitive_id: nonzero when the kernel reads the input
	 *    primitive's number (Include Primitive ID).
	 *  - writes_layer: nonzero when the kernel writes the layer, so the
	 *    clipper takes the render target array index from the VUE.
	 *
	 * The thread's payload carries the input vertices' URB handles (Include
	 * Vertex Handles), then the input primitive's number when
	 * uses_primitive_id is set, and no vertex data: the kernel pulls every
	 * input from the URB through the handles, so the draw programs a vertex
	 * URB read length and offset of 0.  An invocation's instance number is
	 * in its output handle's top bits.  The number of vertices a thread
	 * emits is dynamic: the kernel writes it at the start of its output URB
	 * entry.  The push data starts at dispatch_grf_start.  The output VUE's
	 * slots after the header and the position are varying_count and
	 * varying_locations, as a vertex shader's are.  Every geometry field is
	 * zero for another stage.
	 */
	uint32_t vertices_in;
	uint32_t output_topology;
	uint32_t output_vertex_hwords;
	uint32_t control_data_hwords;
	uint32_t control_data_format;
	uint32_t urb_entry_size;
	uint32_t invocations;
	uint32_t uses_primitive_id;
	uint32_t writes_layer;
};

/*
 * Returns the instruction set target of a graphics IP version, as the
 * device's description names it (struct xe_graphics_ip, `version_x100`:
 * the architecture times 100 plus the release).
 *
 * Input: `graphics_version_x100`, any value.
 *
 * Output: xe_eu_target_xe2 for 2004 (Xe2_LPG, Lunar Lake);
 * xe_eu_target_gen125 for 1270, 1271 and 1274 (Xe_LPG and Xe_LPG+, the
 * graphics of Meteor Lake and Arrow Lake); NULL for every other version,
 * which this compiler has no target for.
 * The target returned may still lack its encoder (`format` NULL), and a
 * compile for it is then refused (ENOTSUP).
 *
 * Preconditions: none.  Errors: none (NULL as above).
 *
 * Values referenced: the graphics IP versions 12.70, 12.71, 12.74 and
 * 20.04 are those the device's description carries (platform.c); Mesa
 * 25.0.7 src/intel/dev/intel_device_info.c gives the instruction set of
 * each family (MTL_FEATURES, which the ARL products share, verx10 125;
 * XE2_FEATURES, verx10 200).
 */
const struct xe_eu_target *drv_xe_shader_target(unsigned graphics_version_x100);

/*
 * Compiles one shader IR into an Xe2 EU binary on its own:
 * drv_xe_shader_compile_for(&xe_eu_target_xe2, ir, NULL, out).
 */
int drv_xe_shader_compile(const struct drv_gpu_shader_ir *ir, struct xe_shader_binary **out);

/*
 * Compiles one shader IR of a graphics pipeline into an Xe2 EU binary,
 * against the stage before it.
 *
 * Input: `ir` is the shader's IR (not NULL); `producer` is the binary of
 * the pipeline's previous stage -- the vertex shader for a geometry
 * shader, the geometry shader (or the vertex shader) for a fragment
 * shader -- or NULL.  A geometry shader reads its per-vertex inputs from
 * the producer's output VUE (varying_count, varying_locations); with no
 * producer it reads gl_in's built-ins only, and an input the producer does
 * not write reads 0 (Vulkan leaves its value undefined).  A fragment
 * shader's inputs are placed by the draw's setup, from the producer's
 * varying_locations, so its kernel is the one drv_xe_shader_compile() makes
 * and `producer` is only checked; `out` not NULL.
 *
 * Output: 0 and the binary in `*out`, which the caller frees with
 * drv_xe_shader_binary_free(); `*out` is NULL on any error.  A geometry
 * binary carries the geometry fields above.
 *
 * Preconditions: none (the IR is checked).
 *
 * Errors: ENOTSUP for what this compiler cannot lower (never
 * approximated): a stage it has no lowering for, values that do not fit
 * the registers at once, and for geometry an emit to any stream but 0;
 * EINVAL for inconsistent IR (a producer whose stage cannot come before
 * this one) or an encoder failure; ENOMEM.
 *
 * Procedure referenced: Vulkan 1.3 specification, chapter Geometry
 * Shading (Geometry Shader Input Primitives, Geometry Shader Output
 * Primitives), and Mesa 25.0.7 src/intel/compiler/brw_compile_gs.cpp
 * (the layout of the output vertex and of the URB entry).
 *
 * Untrusted input: the IR comes from a program's SPIR-V through the
 * front end; every index into it is checked and the lowering ends.
 */
int drv_xe_shader_compile_stage(const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *producer, struct xe_shader_binary **out);

/*
 * Compiles one shader IR for `target`, against the stage before it.
 *
 * It is drv_xe_shader_compile_stage() with the target named: the same
 * input, output, preconditions and errors, and these besides.
 *
 * Input: `target` is xe_eu_target_xe2 or xe_eu_target_gen125 (as
 * drv_xe_shader_target() returns them), not NULL; `producer` is NULL or a
 * binary compiled for the same target (equal `grf_bytes` and `simd`).
 *
 * Output: the binary's `grf_bytes` and `simd` are the target's, and every
 * count of registers in it is in registers of the target's size.  For
 * xe_eu_target_xe2 the binary is, byte for byte and field for field, what
 * drv_xe_shader_compile_stage() returns.
 *
 * Errors: ENOTSUP for a target whose encoder is not there (`format`
 * NULL), and for the stages the target has no lowering for yet; EINVAL for
 * a NULL target, a target that is neither of the two, or a producer of
 * another target (unequal `grf_bytes` or `simd`).
 *
 * Values referenced: Mesa 25.0.7
 * src/intel/compiler/brw_simd_selection.cpp (the SIMD widths of the 12.5
 * and 20 families).
 *
 * Procedure referenced: Mesa 25.0.7 src/intel/compiler/brw_compile_vs.cpp,
 * brw_compile_fs.cpp, brw_compile_gs.cpp, brw_compile_cs.cpp,
 * brw_fs_thread_payload.cpp, brw_lower_logical_sends.cpp (the payloads and
 * messages below and from version 20).
 */
int drv_xe_shader_compile_for(const struct xe_eu_target *target, const struct drv_gpu_shader_ir *ir, const struct xe_shader_binary *producer, struct xe_shader_binary **out);

void drv_xe_shader_binary_free(struct xe_shader_binary *binary);

#endif /* DRIVERS_GPU_XE_COMPILER_COMPILER_H */
