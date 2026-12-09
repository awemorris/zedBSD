/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 * SPDX-License-Identifier: Zlib
 */

#ifndef KERN_UAPI_TLS_H
#define KERN_UAPI_TLS_H

#include <stddef.h>
#include <stdint.h>

#define KERN_TLS_MEMORY_MAX	(1024U * 1024U)
#define KERN_TLS_ALIGN_MAX	4096U
#define KERN_TLS_TCB_RESERVE	4096U

/*
 * The two places a static TLS block can take next to its control block.
 *
 * In variant I the block follows the control block's reserve, which is
 * where the m68k and PowerPC thread pointers (0x7000 bytes past the
 * block's start, see src/libc/m68k-read-tp.c and the PowerPC hardware
 * layers' task.c) expect it, and where the AArch64 and 64-bit RISC-V
 * thread pointers point (the reserve's end).  In variant II the block
 * ends where the control block starts, as the x86 FS or GS base expects.
 */
#define KERN_TLS_VARIANT_I	1
#define KERN_TLS_VARIANT_II	2

/*
 * The placement the loader and the C library use on this processor.
 *
 * The m68k, the PowerPC, AArch64 and 64-bit RISC-V place the block after
 * the reserve, where their compiled local-exec accesses reach it from the
 * thread pointer.  Every other processor keeps the x86 placement, which
 * is what the C library already gives a thread there (32-bit RISC-V and
 * 32-bit ARM are variant I processors too, not yet given this placement).
 */
#if defined(__m68k__) || defined(__powerpc__) || defined(__aarch64__) || \
    (defined(__riscv) && __riscv_xlen == 64)
#define KERN_TLS_STATIC_VARIANT	KERN_TLS_VARIANT_I
#else
#define KERN_TLS_STATIC_VARIANT	KERN_TLS_VARIANT_II
#endif

/*
 * The bytes between the thread pointer and the first TLS block that the
 * processor's ABI keeps for the thread control block in variant I.
 *
 * AArch64 keeps two pointers there, which compiled code never reads; the
 * linker places the executable's block after them.  The other variant I
 * processors keep none.  zedBSD leaves the two pointers zero and keeps
 * its own control block below the thread pointer instead.
 *
 * Values referenced: ELF for the Arm 64-bit Architecture (AArch64),
 * the thread-local storage section (the 16-byte TCB at the thread
 * pointer), and LLVM 23.1 lld/ELF/InputSection.cpp (getTlsTpOffset: a
 * gap of two words on AArch64, none on RISC-V).
 */
#if defined(__aarch64__)
#define KERN_TLS_STATIC_GAP	16U
#else
#define KERN_TLS_STATIC_GAP	0U
#endif

/*
 * How far past its control block a thread's TLS value lies.
 *
 * The TLS value is what thread_self(KERN_THREAD_SELF_GET_TLS and
 * KERN_THREAD_SELF_SET_TLS) and thread_create carry, and what the
 * hardware layer writes into the thread-pointer register unchanged on
 * AArch64 (TPIDR_EL0) and 64-bit RISC-V (tp).  There it is the ABI's
 * thread pointer, which
 * points at the end of the control block's reserve, so user code finds
 * the control block that far below it.  On the other processors the value
 * is the control block's own address; the PowerPC hardware layers add
 * the distance to the ABI's thread pointer themselves.
 */
#if defined(__aarch64__) || (defined(__riscv) && __riscv_xlen == 64)
#define KERN_TLS_POINTER_OFFSET	KERN_TLS_TCB_RESERVE
#else
#define KERN_TLS_POINTER_OFFSET	0U
#endif

/*
 * The compiler loads this first word through FS:0 or GS:0.
 */
struct kern_tls_prefix {
	uintptr_t self;
	uintptr_t mapping_base;
	size_t mapping_size;
	uintptr_t template_address;
	size_t template_size;
	size_t memory_size;
	size_t alignment;
	size_t distance;
};

/*
 * Where one thread's control block and static TLS block lie in the
 * mapping that holds both.
 *
 * The loader builds the first thread's mapping at exec and the C library
 * builds every later one from the same distance, so the two agree on the
 * placement through these offsets.  Each offset counts from the mapping's
 * first byte.
 */
struct kern_tls_static_layout {
	size_t mapping_size;
	size_t control_offset;
	size_t block_offset;
};

/*
 * Finds the control block of a thread from its TLS value.
 *
 * A value too small to have a control block below it is no thread
 * pointer: it is 0, the value of a thread that has none yet, and is
 * reported as 0.
 */
static __inline uintptr_t
kern_tls_control_from_pointer(
	uintptr_t pointer)
{
#if KERN_TLS_POINTER_OFFSET != 0
	/* A thread without a control block. */
	if (pointer < KERN_TLS_POINTER_OFFSET)
		return 0;

#endif
	/* Reports the control block below the thread pointer. */
	return pointer - KERN_TLS_POINTER_OFFSET;
}

/*
 * Finds the TLS value of a thread from its control block.
 *
 * No control block (0) stays 0, which tells the kernel that the thread
 * has none.
 */
static __inline uintptr_t
kern_tls_pointer_from_control(
	uintptr_t control)
{
	/* A thread without a control block. */
	if (control == 0)
		return 0;

	/* Reports the thread pointer at the end of the control block's reserve. */
	return control + KERN_TLS_POINTER_OFFSET;
}

/*
 * Measures the static TLS area a PT_TLS segment needs.
 *
 * The result is what kern_tls_prefix.distance records.  In variant II it
 * runs from the block's start up to the control block, padded so that the
 * block's start keeps the segment's place modulo its alignment.  In
 * variant I it runs from the end of the control block's reserve to the
 * block's end: the processor's gap, the padding that puts the block's
 * start at the segment's place modulo its alignment, and the block.  The
 * block then starts memory_size bytes before the area's end, which is how
 * a later thread finds it from the distance alone.  A PowerPC or m68k
 * segment has no gap and its address keeps its alignment (exec checks),
 * so its distance is its size.
 *
 * Values referenced: LLVM 23.1 lld/ELF/InputSection.cpp (getTlsTpOffset:
 * the variant I offset gap + ((p_vaddr - gap) & (p_align - 1)) and the
 * variant II offset -(p_memsz + ((-p_vaddr - p_memsz) & (p_align - 1)))).
 */
static __inline size_t
kern_tls_static_distance(
	uint64_t address,
	uint64_t memory_size,
	size_t alignment,
	size_t gap,
	int variant)
{
	uint64_t padding;

	/* Variant I: the gap, the padding, then the block. */
	if (variant == KERN_TLS_VARIANT_I) {
		padding = (address - (uint64_t)gap) & (uint64_t)(alignment - 1U);
		return (size_t)((uint64_t)gap + padding + memory_size);
	}

	/* Pads the block so its start keeps the segment's alignment. */
	padding = (0U - address - memory_size) & (uint64_t)(alignment - 1U);

	/* Reports the span from the block's start up to the control block. */
	return (size_t)(memory_size + padding);
}

/*
 * Places a thread's control block and static TLS block in one mapping.
 *
 * The block's area takes whole pages and the control block a reserve of
 * KERN_TLS_TCB_RESERVE bytes, in the order the variant gives.  In
 * variant I the block ends distance bytes past the reserve, which keeps
 * the gap and the padding kern_tls_static_distance counted before it.
 */
static __inline void
kern_tls_static_layout(
	size_t distance,
	size_t memory_size,
	size_t page_size,
	int variant,
	struct kern_tls_static_layout *layout)
{
	size_t payload_size;

	/* The area, rounded up to whole pages. */
	payload_size = (distance + page_size - 1U) & ~(page_size - 1U);
	layout->mapping_size = payload_size + KERN_TLS_TCB_RESERVE;

	/* The control block first, then the area after its reserve. */
	if (variant == KERN_TLS_VARIANT_I) {
		layout->control_offset = 0;
		layout->block_offset = KERN_TLS_TCB_RESERVE + distance - memory_size;
		return;
	}

	/* The block first, ending where the control block starts. */
	layout->control_offset = payload_size;
	layout->block_offset = payload_size - distance;
}

#endif
