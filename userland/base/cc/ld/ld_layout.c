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
 *
 * The output is made of four parts in address order.  The first holds the
 * ELF header, the program headers and the read-only sections; the second
 * the executable sections; the third the writable sections that the
 * run-time loader may make read-only once it has relocated them (a
 * position-independent output marks them with PT_GNU_RELRO and starts the
 * ordinary data on the next page); the fourth the ordinary data.  The
 * thread-local .tbss takes no address space: it lies over what follows it,
 * and only the TLS segment describes it.  Every file offset is the address
 * minus the base, so one number says where a section is in the file and in
 * memory.
 *
 * Values referenced: [GABI] "Program Header" (segment types, p_offset and p_vaddr congruent
 * modulo p_align) and "Section Header"; the kernel loader's checks of the program headers.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/* SHF_EXCLUDE: the linker leaves out a section that has it (a processor-specific flag of [GABI] 4). */
#define LK_SHF_EXCLUDE		0x80000000U

/* Where the 64-bit PowerPC TOC base (.TOC.) lies in .got: [ELFV2] 3.3 puts it 0x8000 bytes in, so signed 16-bit offsets reach 32 KiB each way. */
#define LK_TOC_BASE_OFFSET	0x8000U

/* The highest address an x86_64 static executable may reach: its 32-bit absolute relocations are sign-extended. */
#define LK_X86_64_STATIC_LIMIT	0x80000000U

static int classify_input(struct lk_ctx *ctx, struct lk_input_section *input, const char **name, enum lk_section_rank *rank, uint32_t *type, uint64_t *flags);
static int place_member(struct lk_output_section *output, struct lk_input_section *input);
static void sort_outputs(struct lk_ctx *ctx);
static int sort_by_priority(struct lk_output_section *output);
static unsigned long section_priority(const char *name);
static unsigned count_program_headers(const struct lk_ctx *ctx);
static uint64_t align_up(uint64_t value, uint64_t align);
static uint64_t place_part(struct lk_ctx *ctx, enum lk_section_rank first, enum lk_section_rank last, uint64_t address);
static void add_segment(struct lk_ctx *ctx, uint32_t type, uint32_t flags, uint64_t vaddr, uint64_t file_size, uint64_t memory_size, uint64_t align);
static int check_image_limits(struct lk_ctx *ctx);
static unsigned word_size(const struct lk_ctx *ctx);
static int is_identifier(const char *name);
static int is_named_section(const char *name, const char *base, size_t base_length);
static struct lk_output_section *find_output(const struct lk_ctx *ctx, const char *name);
static struct lk_output_section *find_rank(const struct lk_ctx *ctx, enum lk_section_rank rank);
static int range_present(const struct lk_ctx *ctx, enum lk_section_rank first, enum lk_section_rank last);
static struct lk_output_section *last_in_range(const struct lk_ctx *ctx, enum lk_section_rank first, enum lk_section_rank last, int file_part_only);
static struct lk_output_section *first_in_range(const struct lk_ctx *ctx, enum lk_section_rank first, enum lk_section_rank last, int nobits_only);
static void emit_segments(struct lk_ctx *ctx, uint64_t rx_start, uint64_t rw_start, uint64_t relro_end);
static void place_synthetic(struct lk_ctx *ctx, struct lk_symbol *symbol);
static void data_start_place(const struct lk_ctx *ctx, struct lk_output_section **section, uint64_t *value);
static void etext_place(const struct lk_ctx *ctx, struct lk_output_section **section, uint64_t *value);
static void edata_place(const struct lk_ctx *ctx, struct lk_output_section **section, uint64_t *value);
static void end_place(const struct lk_ctx *ctx, struct lk_output_section **section, uint64_t *value);

/*
 * Puts every input section into an output section, or discards it.
 */
int
lk_assign_sections(
	struct lk_ctx *ctx)
{
	struct lk_file *file;
	struct lk_input_section *input;
	struct lk_output_section *output;
	struct lk_output_section *existing;
	enum lk_section_rank rank;
	const char *name;
	uint32_t type;
	uint64_t flags;
	uint64_t align;
	size_t file_index;
	uint32_t index;
	int status;
	int failed;

	/* A linker script decides the output sections itself. */
	if (ctx->script != NULL) {
		status = lk_script_assign_sections(ctx);
		return status;
	}

	/* What nothing reaches goes first, so that no check or output section below sees it. */
	if (ctx->options->gc_sections != 0) {
		status = lk_gc_sections(ctx);
		if (status != 0)
			return -1;
	}

	/* Looks at every section of every object in link order, which fixes the order of the members of each output section. */
	failed = 0;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;

		/* The null section at index 0 holds nothing. */
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];

			/* A section a COMDAT group dropped is already out. */
			if (input->discarded != 0)
				continue;

			/* Decides where the section goes. */
			status = classify_input(ctx, input, &name, &rank, &type, &flags);
			if (status < 0) {
				failed = 1;
				continue;
			}
			if (status == 0) {
				input->discarded = 1;
				input->output = NULL;
				continue;
			}

			/* A shared object cannot run anything before its own start-up. */
			if (rank == LK_RANK_PREINIT_ARRAY && ctx->options->kind == LK_OUTPUT_SHARED) {
				zc_error(ctx->diag, NULL, "%s(%s): .preinit_array is not allowed in a shared object", file->name, input->section->name);
				failed = 1;
				continue;
			}

			/* A section may not be aligned more than a page, which is all the loader keeps. */
			align = input->section->align;
			if (align > ctx->target->page_size) {
				zc_error(ctx->diag, NULL, "%s(%s): alignment 0x%lx is larger than the page size 0x%lx", file->name, input->section->name, (unsigned long)align, (unsigned long)ctx->target->page_size);
				failed = 1;
				continue;
			}

			/* Sections that share a name must agree on the kind of memory they ask for. */
			existing = find_output(ctx, name);
			if (existing != NULL && (existing->type != type || existing->rank != rank)) {
				zc_error(ctx->diag, NULL, "%s(%s): the section does not agree with the other sections named %s in type or permissions", file->name, input->section->name, name);
				failed = 1;
				continue;
			}

			/* Appends the section to its output section. */
			output = lk_output_section_get(ctx, name, type, flags, rank);
			status = place_member(output, input);
			if (status != 0) {
				zc_error(ctx->diag, NULL, "%s(%s): the output section %s becomes too large", file->name, input->section->name, name);
				failed = 1;
			}
		}
	}

	/* Reports that some section was refused. */
	if (failed != 0)
		return -1;

	/* The start-up and termination functions run in the order of their priorities. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank != LK_RANK_INIT_ARRAY && output->rank != LK_RANK_FINI_ARRAY)
			continue;
		status = sort_by_priority(output);
		if (status != 0) {
			zc_error(ctx->diag, NULL, "the output section %s becomes too large", output->name);
			return -1;
		}
	}

	/* Succeeded: every kept input section has an output section and an offset in it. */
	return 0;
}

/*
 * Lays the output out: section order, segments with page-congruent addresses, file offsets, the TLS segment, and every symbol's address.
 */
int
lk_layout(
	struct lk_ctx *ctx)
{
	struct lk_output_section *output;
	struct lk_output_section *last;
	struct lk_symbol *entry_symbol;
	const char *entry_name;
	struct zc_elf_form form;
	uint64_t page;
	uint64_t address;
	uint64_t rx_start;
	uint64_t rw_start;
	uint64_t relro_end;
	size_t index;
	int rw_present;
	int relro_present;
	int status;

	/* A linker script decides the whole layout itself. */
	if (ctx->script != NULL) {
		status = lk_script_layout(ctx);
		return status;
	}

	/* The sections go in rank order, which is the order of the parts of the image. */
	sort_outputs(ctx);

	/* A position-independent output keeps the sections the loader finishes with in the part it protects; a static executable has no such part. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		output->relro = 0;
		if (ctx->options->kind == LK_OUTPUT_EXEC)
			continue;
		if (output->rank == LK_RANK_TBSS)
			continue;
		if (output->rank >= LK_RANK_TDATA && output->rank <= LK_RANK_GOT)
			output->relro = 1;
	}

	/* The program headers sit right after the ELF header and are the first thing in the image, so their number fixes where everything starts. */
	ctx->phdr_count = count_program_headers(ctx);
	zc_elf_form_of(ctx->target, &form);
	ctx->header_size = zc_elf_ehdr_size(&form) + (uint64_t)zc_elf_phdr_size(&form) * ctx->phdr_count;
	page = ctx->target->page_size;
	zc_vec_truncate(&ctx->segments, 0);

	/* The first part: the headers and the read-only sections. */
	address = ctx->base + ctx->header_size;
	address = place_part(ctx, LK_RANK_INTERP, LK_RANK_OTHER_R, address);

	/* The second part: the executable sections, on pages of their own. */
	rx_start = address;
	if (range_present(ctx, LK_RANK_PLT, LK_RANK_OTHER_RX) != 0) {
		address = align_up(address, page);
		rx_start = address;
	}
	address = place_part(ctx, LK_RANK_PLT, LK_RANK_OTHER_RX, address);

	/* The third part: the writable sections, on pages of their own. */
	rw_present = range_present(ctx, LK_RANK_TDATA, LK_RANK_BSS);
	rw_start = address;
	if (rw_present != 0) {
		address = align_up(address, page);
		rw_start = address;
	}

	/* The sections the loader makes read-only come first. */
	address = place_part(ctx, LK_RANK_TDATA, LK_RANK_GOT, address);
	relro_end = address;
	last = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_GOT, 0);
	relro_present = 0;
	if (ctx->options->kind != LK_OUTPUT_EXEC && last != NULL)
		relro_present = 1;
	if (last != NULL)
		relro_end = last->address + last->size;

	/* The ordinary data starts on the page after the protected part, so the loader's protection of the last page does not reach it. */
	if (relro_present != 0 && range_present(ctx, LK_RANK_DATA, LK_RANK_BSS) != 0)
		address = align_up(address, page);
	address = place_part(ctx, LK_RANK_DATA, LK_RANK_BSS, address);

	/* Decides the TLS segment from the placed .tdata and .tbss. */
	status = lk_tls_layout(ctx);
	if (status != 0)
		return -1;

	/* Makes the program headers in the order the loaders expect. */
	if (relro_present == 0)
		relro_end = rw_start;
	emit_segments(ctx, rx_start, rw_start, relro_end);
	if (ctx->segments.count != ctx->phdr_count)
		zc_internal_error(__FILE__, __LINE__, "the number of program headers differs from the count made first");

	/* Gives the linker's own symbols their places, then every symbol its address. */
	lk_assign_symbol_addresses(ctx);

	/* The program starts at the entry symbol; a shared object without one starts nowhere. */
	ctx->entry = 0;
	entry_name = lk_entry_name(ctx);
	if (entry_name != NULL) {
		entry_symbol = lk_symbol_lookup(ctx, entry_name);
		if (entry_symbol != NULL)
			ctx->entry = entry_symbol->address;
	}

	/* The image must fit what its relocations and the loader can address. */
	status = check_image_limits(ctx);
	if (status != 0)
		return -1;

	/* Succeeded: every section, segment and symbol has its address. */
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
	struct lk_output_section *output;
	struct lk_output_section **slot;
	size_t length;

	/* A section made earlier under the name is the one; the later inputs only add to what it asks for. */
	output = find_output(ctx, name);
	if (output != NULL) {
		if (output->type != type)
			zc_internal_error(__FILE__, __LINE__, "an output section is asked for with two types");
		output->flags |= flags;

		/* Succeeded: the existing section. */
		return output;
	}

	/* Makes the section in the link's arena, so it lives as long as the link. */
	output = zc_arena_alloc(&ctx->arena, sizeof(*output), 8);
	output->name = zc_arena_strndup(&ctx->arena, name, strlen(name));
	output->type = type;
	output->flags = flags;
	output->align = 1;
	output->rank = rank;
	zc_vec_init(&output->members, sizeof(struct lk_input_section *));
	zc_buf_init(&output->contents);

	/* Adds it to the link's sections, in the order they were made, and to the table by its name. */
	slot = zc_vec_push(&ctx->outputs);
	length = strlen(output->name);
	zc_hash_put(&ctx->output_names, output->name, length, output);
	*slot = output;

	/* Remembers the sections that the other parts of the linker look for by role. */
	if (strcmp(name, ".interp") == 0)
		ctx->s_interp = output;
	else if (strcmp(name, ".dynsym") == 0)
		ctx->s_dynsym = output;
	else if (strcmp(name, ".dynstr") == 0)
		ctx->s_dynstr = output;
	else if (strcmp(name, ".hash") == 0)
		ctx->s_hash = output;
	else if (strcmp(name, ".gnu.version") == 0)
		ctx->s_versym = output;
	else if (strcmp(name, ".gnu.version_d") == 0)
		ctx->s_verdef = output;
	else if (strcmp(name, ".rela.dyn") == 0 || strcmp(name, ".rel.dyn") == 0)
		ctx->s_rela_dyn = output;
	else if (strcmp(name, ".rela.plt") == 0 || strcmp(name, ".rel.plt") == 0)
		ctx->s_rela_plt = output;
	else if (strcmp(name, ".plt") == 0)
		ctx->s_plt = output;
	else if (strcmp(name, ".got") == 0)
		ctx->s_got = output;
	else if (strcmp(name, ".dynamic") == 0)
		ctx->s_dynamic = output;
	else if (strcmp(name, ".tdata") == 0)
		ctx->s_tdata = output;
	else if (strcmp(name, ".tbss") == 0)
		ctx->s_tbss = output;

	/* Succeeded: the new section. */
	return output;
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

	/* The layout stored every symbol's address when it finished. */
	return symbol->address;
}

/*
 * Tells whether an input section is one a layout takes: 1, or 0 for one that
 * is left out without a word.
 */
int
lk_input_is_taken(
	const struct lk_input_section *input)
{
	const struct zc_obj_section *section;
	int unwind;

	/* A section that is not in memory at run time (comments, debugging information, tables of the object file) is left out. */
	section = input->section;
	if ((section->flags & ZC_SHF_ALLOC) == 0)
		return 0;

	/* A section the producer marks as excluded from the link is left out. */
	if ((section->flags & LK_SHF_EXCLUDE) != 0)
		return 0;

	/* Notes, and the unwind tables, which the tools do not make use of, are left out. */
	if (section->type == ZC_SHT_NOTE)
		return 0;
	if (section->type == ZC_SHT_X86_64_UNWIND)
		return 0;
	if (section->type == ZC_SHT_PROGBITS) {
		unwind = strcmp(section->name, ".eh_frame");
		if (unwind == 0)
			return 0;
	}

	/* Succeeded: the layout takes the section. */
	return 1;
}

/*
 * Refuses a section the linker does not take, among those a layout takes: 0,
 * or -1 after a diagnostic.
 */
int
lk_input_check(
	struct lk_ctx *ctx,
	const struct lk_input_section *input)
{
	const struct zc_obj_section *section;
	const char *section_name;
	uint64_t input_flags;
	uint32_t input_type;

	/* Reads the section's own description. */
	section = input->section;
	section_name = section->name;
	input_flags = section->flags;
	input_type = section->type;

	/* Only the kinds of section the loaders know how to place are accepted. */
	if (input_type != ZC_SHT_PROGBITS &&
	    input_type != ZC_SHT_NOBITS &&
	    input_type != ZC_SHT_INIT_ARRAY &&
	    input_type != ZC_SHT_FINI_ARRAY &&
	    input_type != ZC_SHT_PREINIT_ARRAY) {
		zc_error(ctx->diag, NULL, "unsupported section type 0x%lx in %s(%s)", (unsigned long)input_type, input->file->name, section_name);
		return -1;
	}

	/* Link order and compression need processing the linker does not do. */
	if ((input_flags & (ZC_SHF_LINK_ORDER | ZC_SHF_COMPRESSED)) != 0) {
		zc_error(ctx->diag, NULL, "%s(%s): the section flags are not supported", input->file->name, section_name);
		return -1;
	}

	/* The old constructor tables are replaced by the init and fini arrays. */
	if (strcmp(section_name, ".ctors") == 0 || strncmp(section_name, ".ctors.", 7) == 0 ||
	    strcmp(section_name, ".dtors") == 0 || strncmp(section_name, ".dtors.", 7) == 0) {
		zc_error(ctx->diag, NULL, "%s(%s): constructor and destructor tables are not supported; use the init and fini arrays", input->file->name, section_name);
		return -1;
	}

	/* A section that is writable and executable would make a segment the kernel refuses. */
	if ((input_flags & ZC_SHF_WRITE) != 0 && (input_flags & ZC_SHF_EXECINSTR) != 0) {
		zc_error(ctx->diag, NULL, "%s(%s): the section is both writable and executable", input->file->name, section_name);
		return -1;
	}

	/* Succeeded: the linker takes the section. */
	return 0;
}

/*
 * Sets every symbol's final address: the linker's own symbols first, then all
 * of them.  A symbol the linker script assigns already has its place.
 */
void
lk_assign_symbol_addresses(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	struct lk_file *file;
	size_t index;
	size_t file_index;
	uint32_t symbol_index;

	/* Gives each symbol the linker defines its place, which needs the finished layout. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state == LK_SYM_SYNTHETIC && symbol->script_defined == 0)
			place_synthetic(ctx, symbol);
	}

	/* The global symbols' addresses. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		symbol->address = lk_symbol_compute_address(symbol);
	}

	/* Each object's local symbols, which the name table does not hold. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (symbol_index = 1; symbol_index < file->object->symbols.count; symbol_index++) {
			symbol = file->symbols[symbol_index];
			if (symbol == NULL || symbol->is_local == 0)
				continue;
			symbol->address = lk_symbol_compute_address(symbol);
		}
	}
}

/*
 * Computes a symbol's address from where it is defined: its section's place,
 * or the output section it is relative to; 0 when it has none.
 */
uint64_t
lk_symbol_compute_address(
	const struct lk_symbol *symbol)
{
	/* A symbol defined in an input section lies at its place in the output section. */
	if (symbol->state == LK_SYM_DEFINED) {
		if (symbol->section == NULL)
			return symbol->value;
		if (symbol->section->output == NULL)
			return 0;
		return symbol->section->output->address + symbol->section->offset + symbol->value;
	}

	/* A symbol the linker defines is relative to an output section, or absolute. */
	if (symbol->state == LK_SYM_SYNTHETIC) {
		if (symbol->synthetic_section == NULL)
			return symbol->value;
		return symbol->synthetic_section->address + symbol->value;
	}

	/* Shared and undefined symbols have no address in this output. */
	return 0;
}

/*
 * Decides where an input section goes by its type, flags and name; returns 1 and the output section's description, 0 to leave the section out, or -1 after an error.
 */
static int
classify_input(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	const char **name,
	enum lk_section_rank *rank,
	uint32_t *type,
	uint64_t *flags)
{
	const struct zc_obj_section *section;
	const char *section_name;
	uint64_t input_flags;
	uint32_t input_type;
	int taken;
	int status;
	int matched;

	/* Leaves out what no layout takes, and refuses what the linker does not. */
	taken = lk_input_is_taken(input);
	if (taken == 0)
		return 0;
	status = lk_input_check(ctx, input);
	if (status != 0)
		return -1;

	/* Reads the section's own description. */
	section = input->section;
	section_name = section->name;
	input_flags = section->flags;
	input_type = section->type;

	/* Thread-local data and its zero-filled part. */
	if ((input_flags & ZC_SHF_TLS) != 0) {
		if (input_type == ZC_SHT_PROGBITS) {
			*name = ".tdata";
			*rank = LK_RANK_TDATA;
			*type = ZC_SHT_PROGBITS;
			*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC | ZC_SHF_TLS;
			return 1;
		}
		if (input_type == ZC_SHT_NOBITS) {
			*name = ".tbss";
			*rank = LK_RANK_TBSS;
			*type = ZC_SHT_NOBITS;
			*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC | ZC_SHF_TLS;
			return 1;
		}
		zc_error(ctx->diag, NULL, "%s(%s): a thread-local section of this type is not supported", input->file->name, section_name);
		return -1;
	}

	/* The start-up and termination function tables, by type or by name when typed as PROGBITS. */
	matched = 0;
	if (input_type == ZC_SHT_PROGBITS)
		matched = is_named_section(section_name, ".preinit_array", 14U);
	if (input_type == ZC_SHT_PREINIT_ARRAY || matched != 0) {
		*name = ".preinit_array";
		*rank = LK_RANK_PREINIT_ARRAY;
		*type = ZC_SHT_PREINIT_ARRAY;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}
	matched = 0;
	if (input_type == ZC_SHT_PROGBITS)
		matched = is_named_section(section_name, ".init_array", 11U);
	if (input_type == ZC_SHT_INIT_ARRAY || matched != 0) {
		*name = ".init_array";
		*rank = LK_RANK_INIT_ARRAY;
		*type = ZC_SHT_INIT_ARRAY;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}
	matched = 0;
	if (input_type == ZC_SHT_PROGBITS)
		matched = is_named_section(section_name, ".fini_array", 11U);
	if (input_type == ZC_SHT_FINI_ARRAY || matched != 0) {
		*name = ".fini_array";
		*rank = LK_RANK_FINI_ARRAY;
		*type = ZC_SHT_FINI_ARRAY;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}

	/* Data the loader relocates and then makes read-only. */
	if (strcmp(section_name, ".data.rel.ro") == 0 || strncmp(section_name, ".data.rel.ro.", 13) == 0) {
		*name = ".data.rel.ro";
		*rank = LK_RANK_DATA_REL_RO;
		*type = ZC_SHT_PROGBITS;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}

	/* Zero-filled memory that is not writable has no use. */
	if (input_type == ZC_SHT_NOBITS && (input_flags & ZC_SHF_WRITE) == 0) {
		zc_error(ctx->diag, NULL, "%s(%s): a zero-filled section that is not writable is not supported", input->file->name, section_name);
		return -1;
	}

	/* A section a program names itself (the name is a C identifier, so the start and stop symbols exist) keeps its name and its permissions. */
	if (is_identifier(section_name) != 0) {
		*name = section_name;
		*type = input_type;
		*flags = ZC_SHF_ALLOC | (input_flags & (ZC_SHF_WRITE | ZC_SHF_EXECINSTR));
		if ((input_flags & ZC_SHF_EXECINSTR) != 0)
			*rank = LK_RANK_OTHER_RX;
		else if (input_type == ZC_SHT_NOBITS)
			*rank = LK_RANK_BSS;
		else if ((input_flags & ZC_SHF_WRITE) != 0)
			*rank = LK_RANK_OTHER_RW;
		else
			*rank = LK_RANK_OTHER_R;
		return 1;
	}

	/* Code. */
	if ((input_flags & ZC_SHF_EXECINSTR) != 0) {
		*name = ".text";
		*rank = LK_RANK_TEXT;
		*type = ZC_SHT_PROGBITS;
		*flags = ZC_SHF_ALLOC | ZC_SHF_EXECINSTR;
		return 1;
	}

	/* Zero-filled data. */
	if (input_type == ZC_SHT_NOBITS) {
		*name = ".bss";
		*rank = LK_RANK_BSS;
		*type = ZC_SHT_NOBITS;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}

	/* Initialized data. */
	if ((input_flags & ZC_SHF_WRITE) != 0) {
		*name = ".data";
		*rank = LK_RANK_DATA;
		*type = ZC_SHT_PROGBITS;
		*flags = ZC_SHF_WRITE | ZC_SHF_ALLOC;
		return 1;
	}

	/* Everything else that is allocated is read-only data. */
	*name = ".rodata";
	*rank = LK_RANK_RODATA;
	*type = ZC_SHT_PROGBITS;
	*flags = ZC_SHF_ALLOC;
	return 1;
}

/* Appends an input section to an output section at its alignment; -1 when the output section would become too large. */
static int
place_member(
	struct lk_output_section *output,
	struct lk_input_section *input)
{
	struct lk_input_section **slot;
	uint64_t align;
	uint64_t offset;
	uint64_t size;

	/* Rounds the end of the output section up to the member's alignment. */
	align = input->section->align;
	if (align == 0)
		align = 1;
	offset = align_up(output->size, align);
	size = input->section->size;

	/* A section larger than a 32-bit displacement could reach is refused. */
	if (size > LK_EXTENT_MAX)
		return -1;
	if (offset > LK_EXTENT_MAX - size)
		return -1;

	/* Records where the member went, and how large and aligned the output section is now. */
	input->output = output;
	input->offset = offset;
	output->size = offset + size;
	if (align > output->align)
		output->align = align;

	/* Remembers the member, in input order. */
	slot = zc_vec_push(&output->members);
	*slot = input;

	/* Succeeded: the member is placed. */
	return 0;
}

/*
 * Puts the members of an init or fini array in the order of the priorities
 * their section names carry, the members without one last, and places them
 * again; equal priorities keep the link order.  Returns -1 when the section
 * would become too large.
 */
static int
sort_by_priority(
	struct lk_output_section *output)
{
	struct lk_input_section **items;
	struct lk_input_section *moving;
	unsigned long priority;
	uint64_t align;
	uint64_t offset;
	size_t count;
	size_t index;
	size_t position;

	/* Moves each member back past the members of a higher priority (an insertion sort, which is stable). */
	items = output->members.items;
	count = output->members.count;
	for (index = 1; index < count; index++) {
		moving = items[index];
		priority = section_priority(moving->section->name);
		position = index;
		while (position > 0 && section_priority(items[position - 1]->section->name) > priority) {
			items[position] = items[position - 1];
			position--;
		}
		items[position] = moving;
	}

	/* Gives the members their offsets again in the new order; the alignment of the section stays. */
	output->size = 0;
	for (index = 0; index < count; index++) {
		align = items[index]->section->align;
		if (align == 0)
			align = 1;
		offset = align_up(output->size, align);
		if (offset > LK_EXTENT_MAX - items[index]->section->size)
			return -1;
		items[index]->offset = offset;
		output->size = offset + items[index]->section->size;
	}

	/* Succeeded: the members are in order and placed. */
	return 0;
}

/* The priority a section's name carries after its last dot ("name.N"), or 65536 (after every priority) when it carries none or one larger than an int holds. */
static unsigned long
section_priority(
	const char *name)
{
	const char *digits;
	unsigned long value;

	/* The number is what follows the last dot, and is all decimal digits. */
	digits = strrchr(name, '.');
	if (digits == NULL || digits[1] == '\0')
		return 65536UL;
	value = 0;
	for (digits++; *digits != '\0'; digits++) {
		if (*digits < '0' || *digits > '9')
			return 65536UL;
		if (value > (0x7fffffffUL - (unsigned long)(*digits - '0')) / 10UL)
			return 65536UL;
		value = value * 10UL + (unsigned long)(*digits - '0');
	}

	/* Succeeded: the section's priority. */
	return value;
}

/* Stable by rank (insertion sort over the vec). */
static void
sort_outputs(
	struct lk_ctx *ctx)
{
	struct lk_output_section **items;
	struct lk_output_section *moving;
	size_t index;
	size_t position;

	/* Moves each section back past the sections of a higher rank; equal ranks keep their order. */
	items = ctx->outputs.items;
	for (index = 1; index < ctx->outputs.count; index++) {
		moving = items[index];
		position = index;
		while (position > 0 && items[position - 1]->rank > moving->rank) {
			items[position] = items[position - 1];
			position--;
		}
		items[position] = moving;
	}
}

/* Counts the program headers the output needs. */
static unsigned
count_program_headers(
	const struct lk_ctx *ctx)
{
	const struct lk_output_section *interp;
	const struct lk_output_section *dynamic;
	enum lk_output_kind kind;
	unsigned count;

	/* The headers of the program itself. */
	kind = ctx->options->kind;
	count = 0;
	if (kind != LK_OUTPUT_SHARED)
		count++;

	/* A position-independent executable names its run-time loader. */
	interp = find_rank(ctx, LK_RANK_INTERP);
	if (kind == LK_OUTPUT_PIE && interp != NULL && interp->size != 0)
		count++;

	/* The first load holds the headers, so it exists even when no read-only section does. */
	count++;

	/* One load for the executable part, and one for the writable part, when they have anything in them. */
	if (range_present(ctx, LK_RANK_PLT, LK_RANK_OTHER_RX) != 0)
		count++;
	if (last_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 0) != NULL)
		count++;

	/* The dynamic section of a dynamic output. */
	dynamic = find_rank(ctx, LK_RANK_DYNAMIC);
	if (kind != LK_OUTPUT_EXEC && dynamic != NULL && dynamic->size != 0)
		count++;

	/* The thread-local template. */
	if (range_present(ctx, LK_RANK_TDATA, LK_RANK_TBSS) != 0)
		count++;

	/* The part the run-time loader protects. */
	if (kind != LK_OUTPUT_EXEC && last_in_range(ctx, LK_RANK_TDATA, LK_RANK_GOT, 0) != NULL)
		count++;

	/* The stack header, which every output has. */
	count++;

	/* Succeeded: the number of program headers. */
	return count;
}

/* Align is a power of two. */
static uint64_t
align_up(
	uint64_t value,
	uint64_t align)
{
	/* An alignment of 0 means no alignment. */
	if (align == 0)
		align = 1;

	/* Rounds up to a multiple of the alignment. */
	return (value + align - 1U) & ~(align - 1U);
}

/* Places the output sections of the ranks first to last from address on; returns the address after the last of them. */
static uint64_t
place_part(
	struct lk_ctx *ctx,
	enum lk_section_rank first,
	enum lk_section_rank last,
	uint64_t address)
{
	struct lk_output_section *output;
	size_t index;

	/* Takes the sections in layout order. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank < first || output->rank > last)
			continue;

		/* An empty section takes no room; it sits where the next one would. */
		if (output->size == 0) {
			output->address = address;
			output->offset = address - ctx->base;
			continue;
		}

		/* The thread-local zero-filled part lies over what follows it: it is aligned but takes no address space. */
		if (output->rank == LK_RANK_TBSS) {
			output->address = align_up(address, output->align);
			output->offset = output->address - ctx->base;
			continue;
		}

		/* Every other section starts at its alignment and takes its size. */
		output->address = align_up(address, output->align);
		output->offset = output->address - ctx->base;
		address = output->address + output->size;
	}

	/* Succeeded: where the next section would start. */
	return address;
}

/* Appends one program header; the file offset is the address less the base, except for the stack header, which has none. */
static void
add_segment(
	struct lk_ctx *ctx,
	uint32_t type,
	uint32_t flags,
	uint64_t vaddr,
	uint64_t file_size,
	uint64_t memory_size,
	uint64_t align)
{
	struct lk_segment *segment;

	/* Makes the next program header. */
	segment = zc_vec_push(&ctx->segments);
	segment->type = type;
	segment->flags = flags;
	segment->offset = vaddr - ctx->base;
	if (type == ZC_PT_GNU_STACK)
		segment->offset = 0;
	segment->vaddr = vaddr;
	segment->paddr = vaddr;
	segment->file_size = file_size;
	segment->memory_size = memory_size;
	segment->align = align;
}

/* The end address fits; an x86_64 static executable stays below 2 GiB, where its 32-bit absolute relocations reach. */
static int
check_image_limits(
	struct lk_ctx *ctx)
{
	const struct lk_segment *segment;
	uint64_t end;
	size_t index;

	/* Finds the highest address any load reaches. */
	end = ctx->base;
	for (index = 0; index < ctx->segments.count; index++) {
		segment = zc_vec_at(&ctx->segments, index);
		if (segment->type != ZC_PT_LOAD)
			continue;
		if (segment->vaddr + segment->memory_size > end)
			end = segment->vaddr + segment->memory_size;
	}

	/* The span from the base is limited by what a 32-bit displacement reaches. */
	if (end - ctx->base > LK_EXTENT_MAX) {
		zc_error(ctx->diag, NULL, "the output is too large: it spans 0x%lx bytes", (unsigned long)(end - ctx->base));
		return -1;
	}

	/* An ELF32 output holds every address in 32 bits. */
	if (ctx->target->elf_class == ZC_ELFCLASS32 && end > LK_ADDRESS32_MAX) {
		zc_error(ctx->diag, NULL, "the output reaches address 0x%lx, above the 4 GiB of a 32-bit output", (unsigned long)end);
		return -1;
	}

	/* A static x86_64 executable's absolute relocations are sign-extended 32-bit fields. */
	if (ctx->options->kind == LK_OUTPUT_EXEC && ctx->target->arch == ZC_ARCH_X86_64 && end > LK_X86_64_STATIC_LIMIT) {
		zc_error(ctx->diag, NULL, "the static executable reaches address 0x%lx, above the 2 GiB its absolute relocations can address", (unsigned long)end);
		return -1;
	}

	/* Succeeded: the image fits. */
	return 0;
}

/* Returns the size of a word of the output's ELF class: 4 or 8. */
static unsigned
word_size(
	const struct lk_ctx *ctx)
{
	/* ELF32 aligns its table on 4 bytes, ELF64 on 8. */
	if (ctx->target->elf_class == ZC_ELFCLASS32)
		return 4;

	/* ELF64. */
	return 8;
}

/* Tells whether name is base or starts with base followed by a dot: 1 or 0. */
static int
is_named_section(
	const char *name,
	const char *base,
	size_t base_length)
{
	int differs;

	/* Exact match or dotted suffix. */
	differs = strncmp(name, base, base_length);
	if (differs != 0)
		return 0;
	if (name[base_length] == '\0' || name[base_length] == '.')
		return 1;

	/* Another section that merely shares the prefix. */
	return 0;
}

/* Tells whether name is a C identifier: 1 or 0. */
static int
is_identifier(
	const char *name)
{
	const char *cursor;
	int letter;

	/* The first character is a letter or an underscore. */
	letter = 0;
	if (name[0] >= 'a' && name[0] <= 'z')
		letter = 1;
	if (name[0] >= 'A' && name[0] <= 'Z')
		letter = 1;
	if (name[0] == '_')
		letter = 1;
	if (letter == 0)
		return 0;

	/* The others may also be digits. */
	for (cursor = name + 1; *cursor != '\0'; cursor++) {
		letter = 0;
		if (*cursor >= 'a' && *cursor <= 'z')
			letter = 1;
		if (*cursor >= 'A' && *cursor <= 'Z')
			letter = 1;
		if (*cursor == '_')
			letter = 1;
		if (*cursor >= '0' && *cursor <= '9')
			letter = 1;
		if (letter == 0)
			return 0;
	}

	/* Succeeded: the whole name is an identifier. */
	return 1;
}

/* Returns the output section named name, or NULL. */
static struct lk_output_section *
find_output(
	const struct lk_ctx *ctx,
	const char *name)
{
	struct lk_output_section *output;
	size_t length;

	/* The table holds every section by its name. */
	length = strlen(name);
	output = zc_hash_get(&ctx->output_names, name, length);

	/* The section, or NULL when none has the name. */
	return output;
}

/* Returns the first output section of a rank, or NULL. */
static struct lk_output_section *
find_rank(
	const struct lk_ctx *ctx,
	enum lk_section_rank rank)
{
	struct lk_output_section *output;
	size_t index;

	/* Looks through the sections made so far. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank == rank)
			return output;
	}

	/* No section has the rank. */
	return NULL;
}

/* Tells whether any section of the ranks first to last takes room (the zero-filled thread-local part included): 1 or 0. */
static int
range_present(
	const struct lk_ctx *ctx,
	enum lk_section_rank first,
	enum lk_section_rank last)
{
	const struct lk_output_section *output;
	size_t index;

	/* A section with a size takes room. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank < first || output->rank > last)
			continue;
		if (output->size != 0)
			return 1;
	}

	/* They are all empty. */
	return 0;
}

/* Returns the last section of the ranks first to last that takes address space (.tbss does not; with file_part_only, zero-filled sections do not either), or NULL. */
static struct lk_output_section *
last_in_range(
	const struct lk_ctx *ctx,
	enum lk_section_rank first,
	enum lk_section_rank last,
	int file_part_only)
{
	struct lk_output_section *output;
	struct lk_output_section *found;
	size_t index;

	/* Sections are in layout order, so the last one found is the one that ends highest. */
	found = NULL;
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank < first || output->rank > last)
			continue;
		if (output->rank == LK_RANK_TBSS)
			continue;
		if (output->size == 0)
			continue;
		if (file_part_only != 0 && output->type == ZC_SHT_NOBITS)
			continue;
		found = output;
	}

	/* The last section, or NULL when there is none. */
	return found;
}

/* Returns the first section of the ranks first to last that takes address space (with nobits_only, the first zero-filled one), or NULL. */
static struct lk_output_section *
first_in_range(
	const struct lk_ctx *ctx,
	enum lk_section_rank first,
	enum lk_section_rank last,
	int nobits_only)
{
	struct lk_output_section *output;
	size_t index;

	/* Takes the first match in layout order. */
	for (index = 0; index < ctx->outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, index);
		if (output->rank < first || output->rank > last)
			continue;
		if (output->rank == LK_RANK_TBSS)
			continue;
		if (output->size == 0)
			continue;
		if (nobits_only != 0 && output->type != ZC_SHT_NOBITS)
			continue;
		return output;
	}

	/* None. */
	return NULL;
}

/* Makes the program headers in the order the loaders expect them. */
static void
emit_segments(
	struct lk_ctx *ctx,
	uint64_t rx_start,
	uint64_t rw_start,
	uint64_t relro_end)
{
	const struct lk_output_section *section;
	const struct lk_output_section *last;
	const struct lk_output_section *last_file;
	enum lk_output_kind kind;
	struct zc_elf_form form;
	uint64_t page;
	uint64_t end;
	uint64_t file_end;
	uint64_t table_size;

	kind = ctx->options->kind;
	page = ctx->target->page_size;
	zc_elf_form_of(ctx->target, &form);

	/* The table of program headers describes itself. */
	table_size = (uint64_t)ctx->phdr_count * zc_elf_phdr_size(&form);
	if (kind != LK_OUTPUT_SHARED)
		add_segment(ctx, ZC_PT_PHDR, ZC_PF_R, ctx->base + zc_elf_ehdr_size(&form), table_size, table_size, word_size(ctx));

	/* The run-time loader's name. */
	section = find_rank(ctx, LK_RANK_INTERP);
	if (kind == LK_OUTPUT_PIE && section != NULL && section->size != 0)
		add_segment(ctx, ZC_PT_INTERP, ZC_PF_R, section->address, section->size, section->size, 1);

	/* The first load: the headers and the read-only sections. */
	last = last_in_range(ctx, LK_RANK_INTERP, LK_RANK_OTHER_R, 0);
	end = ctx->base + ctx->header_size;
	if (last != NULL)
		end = last->address + last->size;
	add_segment(ctx, ZC_PT_LOAD, ZC_PF_R, ctx->base, end - ctx->base, end - ctx->base, page);

	/* The executable load. */
	last = last_in_range(ctx, LK_RANK_PLT, LK_RANK_OTHER_RX, 0);
	if (last != NULL) {
		end = last->address + last->size;
		add_segment(ctx, ZC_PT_LOAD, ZC_PF_R | ZC_PF_X, rx_start, end - rx_start, end - rx_start, page);
	}

	/* The writable load: its file part ends at the last section that has contents, its memory part at the last section. */
	last = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 0);
	last_file = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 1);
	if (last != NULL) {
		end = last->address + last->size;
		file_end = rw_start;
		if (last_file != NULL)
			file_end = last_file->address + last_file->size;
		add_segment(ctx, ZC_PT_LOAD, ZC_PF_R | ZC_PF_W, rw_start, file_end - rw_start, end - rw_start, page);
	}

	/* The dynamic section. */
	section = find_rank(ctx, LK_RANK_DYNAMIC);
	if (kind != LK_OUTPUT_EXEC && section != NULL && section->size != 0)
		add_segment(ctx, ZC_PT_DYNAMIC, ZC_PF_R | ZC_PF_W, section->address, section->size, section->size, word_size(ctx));

	/* The thread-local template. */
	if (ctx->has_tls != 0)
		add_segment(ctx, ZC_PT_TLS, ZC_PF_R, ctx->tls_address, ctx->tls_file_size, ctx->tls_memory_size, ctx->tls_align);

	/* The part that is read-only once the loader has relocated it ends exactly where its last section ends. */
	last = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_GOT, 0);
	if (kind != LK_OUTPUT_EXEC && last != NULL)
		add_segment(ctx, ZC_PT_GNU_RELRO, ZC_PF_R, rw_start, relro_end - rw_start, relro_end - rw_start, 1);

	/* The stack the program asks for: readable and writable, never executable. */
	add_segment(ctx, ZC_PT_GNU_STACK, ZC_PF_R | ZC_PF_W, 0, 0, ctx->options->stack_size, 16);
}

/* Sets the section and the offset in it that the linker's own symbol stands for. */
static void
place_synthetic(
	struct lk_ctx *ctx,
	struct lk_symbol *symbol)
{
	struct lk_output_section *section;
	const char *name;
	uint64_t value;

	/* Starts from nothing: an absolute symbol of value 0. */
	name = symbol->name;
	section = NULL;
	value = 0;

	/* Each name has its own meaning; the sections it is attached to make it move with the output, which a position-independent output needs. */
	if (strcmp(name, "_GLOBAL_OFFSET_TABLE_") == 0) {
		section = find_rank(ctx, LK_RANK_GOT);
		if (section == NULL)
			data_start_place(ctx, &section, &value);
	} else if (strcmp(name, ".TOC.") == 0) {
		/* The TOC base of the 64-bit PowerPC ABI lies 0x8000 bytes into the table, so that signed 16-bit offsets reach 64 KiB around it. */
		section = find_rank(ctx, LK_RANK_GOT);
		if (section == NULL)
			data_start_place(ctx, &section, &value);
		value += LK_TOC_BASE_OFFSET;
	} else if (strcmp(name, "_DYNAMIC") == 0) {
		section = find_rank(ctx, LK_RANK_DYNAMIC);
		if (section == NULL)
			data_start_place(ctx, &section, &value);
	} else if (strcmp(name, "__ehdr_start") == 0 || strcmp(name, "__dso_handle") == 0) {
		/* The C++ run-time names each output by its __dso_handle, which is the address of its ELF header. */
		value = ctx->base;
	} else if (strcmp(name, "__preinit_array_start") == 0 || strcmp(name, "__preinit_array_end") == 0) {
		section = find_rank(ctx, LK_RANK_PREINIT_ARRAY);
		if (section == NULL || section->size == 0)
			data_start_place(ctx, &section, &value);
		else if (strcmp(name, "__preinit_array_end") == 0)
			value = section->size;
	} else if (strcmp(name, "__init_array_start") == 0 || strcmp(name, "__init_array_end") == 0) {
		section = find_rank(ctx, LK_RANK_INIT_ARRAY);
		if (section == NULL || section->size == 0)
			data_start_place(ctx, &section, &value);
		else if (strcmp(name, "__init_array_end") == 0)
			value = section->size;
	} else if (strcmp(name, "__fini_array_start") == 0 || strcmp(name, "__fini_array_end") == 0) {
		section = find_rank(ctx, LK_RANK_FINI_ARRAY);
		if (section == NULL || section->size == 0)
			data_start_place(ctx, &section, &value);
		else if (strcmp(name, "__fini_array_end") == 0)
			value = section->size;
	} else if (strcmp(name, "_etext") == 0 || strcmp(name, "etext") == 0 || strcmp(name, "__etext") == 0) {
		etext_place(ctx, &section, &value);
	} else if (strcmp(name, "_edata") == 0 || strcmp(name, "edata") == 0) {
		edata_place(ctx, &section, &value);
	} else if (strcmp(name, "__bss_start") == 0) {
		section = first_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 1);
		if (section == NULL)
			edata_place(ctx, &section, &value);
	} else if (strcmp(name, "_end") == 0 || strcmp(name, "end") == 0) {
		end_place(ctx, &section, &value);
	} else if (strncmp(name, "__start_", 8) == 0) {
		section = find_output(ctx, name + 8);
		if (section == NULL)
			data_start_place(ctx, &section, &value);
	} else if (strncmp(name, "__stop_", 7) == 0) {
		section = find_output(ctx, name + 7);
		if (section == NULL)
			data_start_place(ctx, &section, &value);
		else
			value = section->size;
	}

	/* Records the place; the symbol's address follows from it. */
	symbol->synthetic_section = section;
	symbol->value = value;
}

/* Where the ordinary data starts: the start of the first data section, else the end of the file part. */
static void
data_start_place(
	const struct lk_ctx *ctx,
	struct lk_output_section **section,
	uint64_t *value)
{
	/* The first section of the ordinary data part. */
	*section = first_in_range(ctx, LK_RANK_DATA, LK_RANK_BSS, 0);
	*value = 0;
	if (*section != NULL)
		return;

	/* No such section: where it would start. */
	edata_place(ctx, section, value);
}

/* The end of the executable part (or of the read-only part when there is none). */
static void
etext_place(
	const struct lk_ctx *ctx,
	struct lk_output_section **section,
	uint64_t *value)
{
	/* The last executable section ends it. */
	*section = last_in_range(ctx, LK_RANK_PLT, LK_RANK_OTHER_RX, 0);
	if (*section == NULL)
		*section = last_in_range(ctx, LK_RANK_INTERP, LK_RANK_OTHER_R, 0);
	if (*section != NULL) {
		*value = (*section)->size;
		return;
	}

	/* Nothing but the headers: the end of the headers. */
	*value = ctx->base + ctx->header_size;
}

/* The end of the writable part's file contents. */
static void
edata_place(
	const struct lk_ctx *ctx,
	struct lk_output_section **section,
	uint64_t *value)
{
	struct lk_output_section *text_section;
	uint64_t text_value;

	/* The last section that has contents ends the initialized data. */
	*section = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 1);
	if (*section != NULL) {
		*value = (*section)->size;
		return;
	}

	/* Only zero-filled data: it all starts where the writable part starts. */
	*section = first_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 0);
	*value = 0;
	if (*section != NULL)
		return;

	/* No writable part at all: where it would start, on the page after the executable part. */
	etext_place(ctx, &text_section, &text_value);
	if (text_section != NULL)
		text_value = text_section->address + text_value;
	*section = NULL;
	*value = align_up(text_value, ctx->target->page_size);
}

/* The end of the writable part in memory. */
static void
end_place(
	const struct lk_ctx *ctx,
	struct lk_output_section **section,
	uint64_t *value)
{
	/* The last section that takes memory ends it. */
	*section = last_in_range(ctx, LK_RANK_TDATA, LK_RANK_BSS, 0);
	if (*section != NULL) {
		*value = (*section)->size;
		return;
	}

	/* No writable section: the end of the contents is the end. */
	edata_place(ctx, section, value);
}
