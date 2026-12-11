/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The Xe2 backend: common scalar shader IR to Xe2 EU code (Lunar Lake).
 *
 * A kernel runs sixteen channels (SIMD16) and a general register is 64
 * bytes, so one register holds a 32-bit value of every channel.  The
 * compiler touches no device.  It returns the encoded instruction words
 * together with what a dispatch has to program around them; placing the
 * words in GPU memory, and filling the data the kernel reads at its start,
 * stays with the caller.
 */

#ifndef DRIVERS_GPU_XE_COMPILER_COMPILER_H
#define DRIVERS_GPU_XE_COMPILER_COMPILER_H

#include "../../compiler/spirv.h"

#include <stddef.h>
#include <stdint.h>

/* The bytes of one general register of an Xe2 thread. */
#define XE_SHADER_GRF_BYTES		64U

/* The channels of one thread: every kernel is a SIMD16 kernel. */
#define XE_SHADER_SIMD			16U

/*
 * The most uniform blocks and storage buffers a kernel reads: the twelve
 * uniform blocks and four storage buffers a stage may use (the device's
 * limits), the texel buffer and the shape's block of each of the four
 * storage images a stage may use (DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES),
 * and a compute kernel's buffer of its group counts.
 */
#define XE_SHADER_MAX_BLOCKS		25U

/*
 * The push data a kernel is given at most, in bytes.  A uniform block that
 * does not fit beside the push constants and the other blocks is read from
 * memory instead (struct xe_shader_block, `pulled`).
 */
#define XE_SHADER_MAX_PUSH_BYTES	1024U

/*
 * What the parse lowers beyond the shared profile for this backend
 * (drv_gpu_shader_parse_features()): the storage images, lowered to a
 * storage buffer of their texels and a pushed block of their views' shapes
 * (the backend has no typed surface message of its own), modules of several
 * functions (the calls inlined before the parse), and a uniform block read
 * through an index known only at run time as one read at the named element
 * (the block pulled from memory).
 */
#define XE_SHADER_SPIRV_FEATURES	(DRV_GPU_SPIRV_FEATURE_LOWER_STORAGE_IMAGES | DRV_GPU_SPIRV_FEATURE_INLINE_CALLS | \
					 DRV_GPU_SPIRV_FEATURE_INDIRECT_BLOCKS)

/*
 * The arrays of descriptors the compiler lowers: each element is a block
 * (struct xe_shader_block, `element`) of its own.
 */
#define XE_SHADER_SPIRV_FEATURES_ARRAYS	DRV_GPU_SPIRV_FEATURE_BUFFER_ARRAYS

/*
 * Compute: the registers of per-thread data after the cross-thread data,
 * in this order -- LocalInvocationID x, y, z and LocalInvocationIndex of the
 * thread's sixteen channels, a dword each.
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

	/* The channels of one thread (XE_SHADER_SIMD). */
	uint32_t simd;

	/*
	 * Registers of push data, 64 bytes each: the push constants first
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
	 * 64 * (cross_thread_regs + t * per_thread_regs) -- the x, y and z of
	 * each channel's invocation in the group and its linear index, one
	 * register each (XE_SHADER_PER_THREAD_REGS), or none when the kernel
	 * reads none of them.  Channel c of thread t is invocation 16 t + c of
	 * the group, in x-major order.  A block whose set is
	 * DRV_GPU_IR_SYSTEM_SET takes the address of the three group counts.
	 * Zero for another stage.
	 */
	uint32_t local_size[3];
	uint32_t cross_thread_regs;
	uint32_t per_thread_regs;

	/* Compute: the threads of one workgroup, sixteen invocations to a thread. */
	uint32_t group_threads;

	/*
	 * Compute: the bytes of shared memory the workgroup needs (0 for
	 * none), and nonzero when the kernel waits at a workgroup barrier; the
	 * dispatch programs both in the interface descriptor.
	 */
	uint32_t shared_bytes;
	uint32_t uses_barrier;
};

int drv_xe_shader_compile(const struct drv_gpu_shader_ir *ir, struct xe_shader_binary **out);
void drv_xe_shader_binary_free(struct xe_shader_binary *binary);

#endif /* DRIVERS_GPU_XE_COMPILER_COMPILER_H */
