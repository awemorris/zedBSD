/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The output image and file: the copied input bytes, the ELF header, the
 * program headers, the static symbol table (unless stripped), the section
 * headers, written atomically with mode 0755.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

ZC_STUB_STATIC static void number_sections(struct lk_ctx *ctx, struct zc_vec *headers);
ZC_STUB_STATIC static void build_symtab(struct lk_ctx *ctx, struct zc_buf *symtab, struct zc_buf *strtab, uint32_t *first_global);
ZC_STUB_STATIC static uint32_t symbol_section_index(const struct lk_ctx *ctx, const struct lk_symbol *symbol);
ZC_STUB_STATIC static void put_headers(struct lk_ctx *ctx, uint64_t shoff, uint16_t shnum, uint16_t shstrndx);
ZC_STUB_STATIC static void put_section_headers(struct lk_ctx *ctx, const struct zc_vec *headers, uint64_t shoff);

/*
 * Allocates the output image to the end of the last segment's file part and copies the input sections' bytes into it.
 */
int
lk_image_prepare(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Returns the image byte of an address inside an allocated, non-NOBITS output section; anything else is an internal error.
 */
unsigned char *
lk_image_at(
	struct lk_ctx *ctx,
	uint64_t address)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(address);

	ZC_STUB();
	return NULL;
}

/*
 * Adds the ELF header, program headers, .symtab, .strtab, .shstrtab and section headers to the image and writes the output file.
 */
int
lk_write_output(
	struct lk_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/* Output sections plus .symtab/.strtab/.shstrtab. */
ZC_STUB_STATIC static void
number_sections(
	struct lk_ctx *ctx,
	struct zc_vec *headers)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(headers);

	ZC_STUB();
}

/* Builds the static symbol table and its strings, locals first. */
ZC_STUB_STATIC static void
build_symtab(
	struct lk_ctx *ctx,
	struct zc_buf *symtab,
	struct zc_buf *strtab,
	uint32_t *first_global)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symtab);
	ZC_UNUSED_PARAMETER(strtab);
	ZC_UNUSED_PARAMETER(first_global);

	ZC_STUB();
}

/* Returns the output section header index of a symbol. */
ZC_STUB_STATIC static uint32_t
symbol_section_index(
	const struct lk_ctx *ctx,
	const struct lk_symbol *symbol)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(symbol);

	ZC_STUB();
	return 0;
}

/* Writes the ELF header and the program headers. */
ZC_STUB_STATIC static void
put_headers(
	struct lk_ctx *ctx,
	uint64_t shoff,
	uint16_t shnum,
	uint16_t shstrndx)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(shoff);
	ZC_UNUSED_PARAMETER(shnum);
	ZC_UNUSED_PARAMETER(shstrndx);

	ZC_STUB();
}

/* Writes the section header table. */
ZC_STUB_STATIC static void
put_section_headers(
	struct lk_ctx *ctx,
	const struct zc_vec *headers,
	uint64_t shoff)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(headers);
	ZC_UNUSED_PARAMETER(shoff);

	ZC_STUB();
}
