/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The map file (-Map FILE): where the link put things.
 *
 * It is a text of lines.  Each output section has one line
 *
 *	name 0xADDRESS 0xSIZE
 *
 * and under it, for each input section that went into it, in the order they
 * lie in the output,
 *
 *	  file(section) 0xADDRESS 0xSIZE
 *
 * and under that the symbols defined in the input section, in the order of
 * their addresses,
 *
 *	    0xADDRESS name
 *
 * Addresses are written with sixteen hexadecimal digits.  A section the linker
 * makes itself (a table of the dynamic loader, the GOT) has its line and no
 * input sections.  An input section that is empty is listed too.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

static void put_hex(struct zc_buf *text, uint64_t value, int padded);
static void collect_symbols(struct lk_ctx *ctx, struct zc_vec *symbols);
static int compare_symbols(const void *left, const void *right);
static size_t first_symbol_at(const struct lk_ctx *ctx, const struct lk_symbol *const *sorted, size_t count, uint64_t address);

/*
 * Appends 0x and a 64-bit value in hexadecimal, as two 32-bit halves (the C of the tools has no 64-bit conversion): sixteen digits when padded, else no leading zeros.
 */
static void
put_hex(
	struct zc_buf *text,
	uint64_t value,
	int padded)
{
	unsigned long high;
	unsigned long low;

	/* The halves; the high half is left out of an unpadded number that fits the low one. */
	high = (unsigned long)(value >> 32);
	low = (unsigned long)(value & 0xffffffffUL);
	if (padded != 0)
		zc_buf_printf(text, "0x%08lx%08lx", high, low);
	else if (high != 0)
		zc_buf_printf(text, "0x%lx%08lx", high, low);
	else
		zc_buf_printf(text, "0x%lx", low);
}

/*
 * Writes the map file the options name, after the link: 0, or -1 after a diagnostic.
 */
int
lk_write_map(
	struct lk_ctx *ctx)
{
	const struct lk_output_section *output;
	const struct lk_input_section *member;
	const struct lk_symbol *symbol;
	const struct lk_symbol *const *sorted;
	struct zc_vec symbols;
	struct zc_buf text;
	uint64_t address;
	uint64_t end;
	size_t output_index;
	size_t member_index;
	size_t symbol_index;
	int error;

	/* The symbols the link defined in sections, by address, so that each section finds its own by a search. */
	zc_vec_init(&symbols, sizeof(const struct lk_symbol *));
	collect_symbols(ctx, &symbols);
	sorted = symbols.items;
	zc_buf_init(&text);

	/* Each output section in the order of the output. */
	for (output_index = 0; output_index < ctx->outputs.count; output_index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, output_index);
		zc_buf_printf(&text, "%s ", output->name);
		put_hex(&text, output->address, 1);
		zc_buf_printf(&text, " ");
		put_hex(&text, output->size, 0);
		zc_buf_printf(&text, "\n");

		/* Each input section that went in. */
		for (member_index = 0; member_index < output->members.count; member_index++) {
			member = *(struct lk_input_section **)zc_vec_at(&output->members, member_index);
			if (member->discarded != 0)
				continue;
			address = output->address + member->offset;
			end = address + lk_section_size(member);
			zc_buf_printf(&text, "  %s(%s) ", member->file->name, member->section->name);
			put_hex(&text, address, 1);
			zc_buf_printf(&text, " ");
			put_hex(&text, lk_section_size(member), 0);
			zc_buf_printf(&text, "\n");

			/* The symbols defined in it, from the first at or after its start. */
			for (symbol_index = first_symbol_at(ctx, sorted, symbols.count, address); symbol_index < symbols.count; symbol_index++) {
				symbol = sorted[symbol_index];
				if (symbol->address > end || (symbol->address == end && end != address))
					break;
				if (symbol->section != member)
					continue;
				zc_buf_printf(&text, "    ");
				put_hex(&text, symbol->address, 1);
				zc_buf_printf(&text, " %s\n", symbol->name);
			}
		}
	}

	/* Writes the file; the writer makes it all or nothing. */
	error = zc_file_write(ctx->options->map_file, text.data, text.length, 0644);
	zc_buf_free(&text);
	zc_vec_free(&symbols);
	if (error != 0) {
		zc_error(ctx->diag, NULL, "cannot write %s: %s", ctx->options->map_file, strerror(error));
		return -1;
	}

	/* Succeeded: the map is written. */
	return 0;
}

/* Collects the defined symbols that lie in an input section (the global names and each file's local ones), sorted by address and then by name. */
static void
collect_symbols(
	struct lk_ctx *ctx,
	struct zc_vec *symbols)
{
	const struct lk_file *file;
	const struct lk_symbol *symbol;
	const struct lk_symbol **slot;
	size_t file_index;
	size_t index;

	/* The global names. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_DEFINED || symbol->section == NULL || symbol->section->output == NULL)
			continue;
		slot = zc_vec_push(symbols);
		*slot = symbol;
	}

	/* The local symbols of each object, but not the symbols that stand for a section or a file. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT || file->symbols == NULL)
			continue;
		for (index = 1; index < file->object->symbols.count; index++) {
			symbol = file->symbols[index];
			if (symbol == NULL || symbol->is_local == 0)
				continue;
			if (symbol->state != LK_SYM_DEFINED || symbol->section == NULL || symbol->section->output == NULL)
				continue;
			if (symbol->type == ZC_STT_SECTION || symbol->type == ZC_STT_FILE || symbol->name[0] == '\0')
				continue;
			slot = zc_vec_push(symbols);
			*slot = symbol;
		}
	}

	/* By address, then by name, so the text does not depend on the order the files came in. */
	if (symbols->count > 1)
		qsort(symbols->items, symbols->count, sizeof(const struct lk_symbol *), compare_symbols);
}

/* Orders two symbols by address, then by name. */
static int
compare_symbols(
	const void *left,
	const void *right)
{
	const struct lk_symbol *first;
	const struct lk_symbol *second;

	/* The addresses decide. */
	first = *(const struct lk_symbol *const *)left;
	second = *(const struct lk_symbol *const *)right;
	if (first->address < second->address)
		return -1;
	if (first->address > second->address)
		return 1;

	/* The names break a tie. */
	return strcmp(first->name, second->name);
}

/* The index of the first symbol whose address is at least address (count when none is). */
static size_t
first_symbol_at(
	const struct lk_ctx *ctx,
	const struct lk_symbol *const *sorted,
	size_t count,
	uint64_t address)
{
	size_t low;
	size_t high;
	size_t middle;

	/* A bisection of the sorted symbols. */
	(void)ctx;
	low = 0;
	high = count;
	while (low < high) {
		middle = low + (high - low) / 2U;
		if (sorted[middle]->address < address)
			low = middle + 1U;
		else
			high = middle;
	}

	/* The place. */
	return low;
}
