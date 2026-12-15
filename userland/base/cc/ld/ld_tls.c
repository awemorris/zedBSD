/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The TLS segment and the thread-pointer and module offsets of TLS
 * symbols, for variant II (x86_64 and i386, below the thread pointer) and
 * variant I (arm64, riscv64, PowerPC and m68k, above it).
 *
 * Procedure referenced: [TLS] 0.21, 3.4 "Thread-Local Storage Access Models" and the
 * variant figures of 3.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/* The most memory the kernel gives one TLS template, and the largest alignment it accepts (include/uapi/tls.h). */
#define LK_TLS_MEMORY_MAX	0x100000U
#define LK_TLS_ALIGN_MAX	4096U

static int tls_variant_one(const struct zc_target *target);
static uint64_t tls_gap(const struct zc_target *target);
static uint64_t tls_bias(const struct zc_target *target);

/*
 * Decides the TLS segment from .tdata and .tbss and checks it against the kernel's limits (one PT_TLS, at most 1 MiB, alignment at most 4096).
 */
int
lk_tls_layout(
	struct lk_ctx *ctx)
{
	struct lk_output_section *output;
	struct lk_output_section *tdata;
	struct lk_output_section *tbss;
	uint64_t end;
	size_t index;

	/* Finds the sections of the two ranks that hold something; an empty one takes no part. */
	tdata = NULL;
	tbss = NULL;
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->size == 0)
			continue;
		if (output->rank == LK_RANK_TDATA)
			tdata = output;
		else if (output->rank == LK_RANK_TBSS)
			tbss = output;
	}

	/* Without thread-local data there is no template. */
	end = 0;
	ctx->has_tls = 0;
	ctx->tls_address = 0;
	ctx->tls_file_size = 0;
	ctx->tls_memory_size = 0;
	ctx->tls_align = 1;
	if (tdata == NULL && tbss == NULL)
		return 0;

	/* The template starts at the initialized part, or at the zero-filled part when there is no other. */
	ctx->has_tls = 1;
	if (tdata != NULL) {
		ctx->tls_address = tdata->address;
		ctx->tls_file_size = tdata->size;
		end = tdata->address + tdata->size;
		ctx->tls_align = tdata->align;
	} else {
		ctx->tls_address = tbss->address;
	}

	/* The zero-filled part follows the initialized one in the template and ends it. */
	if (tbss != NULL) {
		end = tbss->address + tbss->size;
		if (tbss->align > ctx->tls_align)
			ctx->tls_align = tbss->align;
	}
	ctx->tls_memory_size = end - ctx->tls_address;

	/* The kernel refuses a template over 1 MiB. */
	if (ctx->tls_memory_size > LK_TLS_MEMORY_MAX) {
		zc_error(ctx->diag, NULL, "the thread-local storage is too large: 0x%lx bytes, at most 0x%lx", (unsigned long)ctx->tls_memory_size, (unsigned long)LK_TLS_MEMORY_MAX);
		return -1;
	}

	/* And an alignment over a page, or one that is not a power of two. */
	if (ctx->tls_align > LK_TLS_ALIGN_MAX || zc_is_power_of_two(ctx->tls_align) == 0) {
		zc_error(ctx->diag, NULL, "the thread-local storage has an alignment the loader does not accept: 0x%lx", (unsigned long)ctx->tls_align);
		return -1;
	}

	/* Succeeded: the template is decided. */
	return 0;
}

/*
 * Local-exec: address - thread pointer.
 *
 * The thread pointer's place relative to the template is the one the kernel's loader and the C library use (the static TLS distance of
 * include/uapi/tls.h): below the thread pointer in variant II, above the gap in variant I.
 */
int64_t
lk_tls_tp_offset(
	const struct lk_ctx *ctx,
	uint64_t address)
{
	uint64_t align;
	uint64_t mask;
	uint64_t gap;
	uint64_t bias;
	uint64_t distance;
	uint64_t within;
	uint64_t padding;

	/* The alignment decides how far the template's start is padded. */
	align = ctx->tls_align;
	if (align == 0)
		align = 1;
	mask = align - 1U;
	within = address - ctx->tls_address;

	/* Variant I: the thread pointer is followed by the gap, the padding that keeps the template's place modulo its alignment, then the template; PowerPC and m68k put the thread pointer a fixed bias past the block's start, so the offset starts that far below zero. */
	if (tls_variant_one(ctx->target) != 0) {
		gap = tls_gap(ctx->target);
		bias = tls_bias(ctx->target);
		padding = (ctx->tls_address - gap) & mask;

		/* Succeeded: above the thread pointer, or below it by the bias. */
		return (int64_t)(gap + padding + within) - (int64_t)bias;
	}

	/* Variant II: the template ends at the thread pointer, padded so that its start keeps its place modulo its alignment. */
	padding = (0U - ctx->tls_address - ctx->tls_memory_size) & mask;
	distance = ctx->tls_memory_size + padding;

	/* At or past the thread pointer cannot happen for an address inside the template; the sign is chosen without an out-of-range conversion. */
	if (within >= distance)
		return (int64_t)(within - distance);

	/* Succeeded: below the thread pointer. */
	return -(int64_t)(distance - within);
}

/*
 * Address - start of the TLS segment (no target bias).
 */
uint64_t
lk_tls_dtp_offset(
	const struct lk_ctx *ctx,
	uint64_t address)
{
	/* The offset in the module's template. */
	return address - ctx->tls_address;
}

/*
 * Executable output and symbol defined in it.
 */
int
lk_tls_relaxable(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	int local;

	/* A shared object's thread-local accesses stay general-dynamic. */
	if (ctx->options->kind == LK_OUTPUT_SHARED)
		return 0;

	/* The symbol must be one this executable defines and binds. */
	local = lk_symbol_is_local_definition(ctx, symbol);
	if (local == 0)
		return 0;

	/* Succeeded: the access can use a fixed offset from the thread pointer. */
	return 1;
}

/* Arm64, riscv64, PowerPC and m68k. */
static int
tls_variant_one(
	const struct zc_target *target)
{
	/* x86_64 and i386 put the template below the thread pointer; the others above it. */
	if (target->arch == ZC_ARCH_X86_64 || target->arch == ZC_ARCH_I386)
		return 0;

	/* Succeeded: variant I. */
	return 1;
}

/* 16 on arm64, else 0. */
static uint64_t
tls_gap(
	const struct zc_target *target)
{
	/* AArch64 keeps two words at the thread pointer for its control block. */
	if (target->arch == ZC_ARCH_ARM64)
		return 16;

	/* The other targets keep none. */
	return 0;
}

/*
 * 0x7000 on PowerPC and m68k, else 0.
 *
 * Their thread pointer is 0x7000 bytes past the start of the static block, which follows the
 * control block's reserve (include/uapi/tls.h; the thread pointer is set in src/hal/ppc32/task.c and
 * src/hal/ppc64/task.c, and __m68k_read_tp in src/libc/m68k-read-tp.c; src/kern/exec/elf.c places the block).
 * The block has no gap there and its address keeps its alignment (the loader refuses a segment that does not).
 */
static uint64_t
tls_bias(
	const struct zc_target *target)
{
	/* The PowerPC ABI and the m68k ABI fix the thread pointer 0x7000 past the block's start. */
	if (target->arch == ZC_ARCH_PPC32 || target->arch == ZC_ARCH_PPC64 || target->arch == ZC_ARCH_M68K)
		return 0x7000U;

	/* The other targets' thread pointer is at the block's start (after the gap). */
	return 0;
}
