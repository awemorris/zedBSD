/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Output sections and the address layout.
 *
 * Input sections are placed by name and kind into output sections ordered
 * by rank; the read-only, executable and writable parts each start on a
 * page boundary with page-congruent file offsets, as the kernel's loader
 * requires (no page is shared by two loads, no load is both writable and
 * executable).
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static int classify_input(struct lk_ctx *ctx, struct lk_input_section *input, const char **name, enum lk_section_rank *rank, uint32_t *type, uint64_t *flags);
ZC_STUB_STATIC static int place_member(struct lk_output_section *output, struct lk_input_section *input);
ZC_STUB_STATIC static void sort_outputs(struct lk_ctx *ctx);
ZC_STUB_STATIC static unsigned count_program_headers(const struct lk_ctx *ctx);
ZC_STUB_STATIC static uint64_t align_up(uint64_t value, uint64_t align);
ZC_STUB_STATIC static uint64_t place_part(struct lk_ctx *ctx, enum lk_section_rank first, enum lk_section_rank last, uint64_t address);
ZC_STUB_STATIC static void add_segment(struct lk_ctx *ctx, uint32_t type, uint32_t flags, uint64_t vaddr, uint64_t file_size, uint64_t memory_size, uint64_t align);
ZC_STUB_STATIC static void assign_symbol_addresses(struct lk_ctx *ctx);
ZC_STUB_STATIC static int check_image_limits(struct lk_ctx *ctx);

/*
 * Puts every input section into an output section, or discards it.
 */
int
lk_assign_sections(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Lays the output out: section order, segments with page-congruent addresses, file offsets, the TLS segment, and every symbol's address.
 */
int
lk_layout(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Returns the output section named name, creating it with type, flags and rank; an existing one gets the flags or'ed in, and another type is an internal error.
 */
struct lk_output_section *
lk_output_section_get(
	struct lk_ctx *ctx,
	const char *name,
	uint32_t type,
	uint64_t flags,
	enum lk_section_rank rank)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(flags);
	ZC_UNUSED_PARAMETER(rank);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a symbol's final address (after layout): 0 for shared and undefined symbols.
 */
uint64_t
lk_symbol_address(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* ; 0 = discard. */
ZC_STUB_STATIC static int
classify_input(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	const char **name,
	enum lk_section_rank *rank,
	uint32_t *type,
	uint64_t *flags)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(input);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(rank);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(flags);

	ZC_STUB();
	return 0;
}

/* Appends an input section to an output section. */
ZC_STUB_STATIC static int
place_member(
	struct lk_output_section *output,
	struct lk_input_section *input)
{
	ZC_UNUSED_PARAMETER(output);
	ZC_UNUSED_PARAMETER(input);

	ZC_STUB();
	return 0;
}

/* Stable by rank (insertion sort over the vec) */
ZC_STUB_STATIC static void
sort_outputs(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Counts the program headers the output needs. */
ZC_STUB_STATIC static unsigned
count_program_headers(
	const struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Align is a power of two. */
ZC_STUB_STATIC static uint64_t
align_up(
	uint64_t value,
	uint64_t align)
{
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/* Returns the address after the part. */
ZC_STUB_STATIC static uint64_t
place_part(
	struct lk_ctx *ctx,
	enum lk_section_rank first,
	enum lk_section_rank last,
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(first);
	ZC_UNUSED_PARAMETER(last);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return 0;
}

/* Appends one program header. */
ZC_STUB_STATIC static void
add_segment(
	struct lk_ctx *ctx,
	uint32_t type,
	uint32_t flags,
	uint64_t vaddr,
	uint64_t file_size,
	uint64_t memory_size,
	uint64_t align)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(flags);
	ZC_UNUSED_PARAMETER(vaddr);
	ZC_UNUSED_PARAMETER(file_size);
	ZC_UNUSED_PARAMETER(memory_size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
}

/* Sets every symbol's final address. */
ZC_STUB_STATIC static void
assign_symbol_addresses(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* End address fits; x86_64 EXEC below 2 GiB for 32S. */
ZC_STUB_STATIC static int
check_image_limits(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}
