/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The relocatable output (-r): the inputs joined into one relocatable
 * object.
 *
 * The sections of the inputs with the same name, type, flags and entry size
 * are put one after the other, each at its own alignment.  A section of a
 * COMDAT group is kept as a section of its own, in a group of its own, so
 * that a later link can still keep one copy.  The names are those of the
 * link's symbol table: a name defined by two inputs is already an error, a
 * COMDAT group is kept once, a common symbol stays common and a name no
 * input defines stays undefined.  Local symbols are all kept, the section
 * symbols of one output section are made one.  Each relocation is made again
 * with the new place and symbol; a relocation against a section symbol gets
 * the section's place in the output section added to its addend.  The object
 * is then written by the object writer, which makes the relocation sections
 * and the tables.
 *
 * With -s the output leaves out what a later link does not use: the sections
 * for the debugger, the groups that hold nothing else, and the local symbols
 * that no relocation and no group of the output names.  The names other
 * objects can refer to stay, as the output is an input of a later link.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"

/* The type of the section of the processor's attributes (RISC-V, Arm) and of the GNU tools' attributes. */
#define LK_SHT_PROC_ATTRIBUTES	0x70000003U
#define LK_SHT_GNU_ATTRIBUTES	0x6ffffff5U

/* The type of the section of the compiler's list of functions whose symbol numbers a join would break (SHT_LLVM_ADDRSIG). */
#define LK_SHT_ADDRSIG		0x6fff4c03U

/*
 * What becomes of one input file in the output object.
 */
struct rel_file {
	uint32_t *section;		/* per input section: the output section it joined, or 0 */
	uint64_t *offset;		/* per input section: its place in that output section */
	uint32_t *group;		/* per input section that is a kept group: the output group section, else 0 */
	uint32_t *symbol;		/* per input symbol: the output symbol of a local symbol, or 0 */
	unsigned char *named;		/* per input symbol: 1 when a relocation or a group of the output names it; NULL unless -s is given */
};

/*
 * The object being made.
 */
struct rel_state {
	struct lk_ctx *ctx;
	struct zc_obj out;
	struct rel_file *files;		/* ctx arena, by file order */
	struct zc_hash by_name;		/* section name -> index + 1 of the newest output section of that name */
	struct zc_vec chain;		/* uint32_t per output section: the next older one of its name, +1, or 0 */
	struct zc_vec section_symbol;	/* uint32_t per output section: its section symbol, or 0 */
	struct zc_hash globals;		/* symbol name -> index of its output symbol */
};

static int is_input_object(const struct lk_ctx *ctx, const struct lk_file *file);
static int is_copied_type(uint32_t type);
static int is_attributes_type(uint32_t type);
static int is_debug_section(const struct zc_obj_section *section);
static int is_stripped_section(const struct rel_state *state, const struct zc_obj_section *section);
static int is_stripped_group(const struct rel_state *state, const struct lk_file *file, uint32_t group);
static int has_attributes_section(const struct rel_state *state, const struct zc_obj_section *section);
static uint32_t output_section_for(struct rel_state *state, const struct zc_obj_section *section);
static uint32_t new_output_section(struct rel_state *state, const struct zc_obj_section *section);
static void append_section(struct rel_state *state, struct rel_file *rel, uint32_t index, const struct zc_obj_section *section, uint32_t target);
static uint32_t section_symbol_of(struct rel_state *state, uint32_t section);
static void make_group_sections(struct rel_state *state, const struct lk_file *file, struct rel_file *rel);
static int is_compressed_section(const struct zc_obj_section *section);
static int make_sections(struct rel_state *state);
static void find_named_symbols(struct rel_state *state, const struct lk_file *file, struct rel_file *rel);
static void make_local_symbols(struct rel_state *state, const struct lk_file *file, struct rel_file *rel);
static int make_global_symbols(struct rel_state *state);
static int make_relocations(struct rel_state *state);
static void drop_relocation(struct rel_state *state, uint32_t section, uint64_t offset, uint32_t type);
static int map_symbol(struct rel_state *state, const struct lk_file *file, const struct rel_file *rel, uint32_t index, uint32_t *symbol, int64_t *adjust);
static void set_group_signatures(struct rel_state *state);
static void set_symbol_extras(struct rel_state *state, uint32_t index, unsigned visibility, unsigned other);

/*
 * Writes the relocatable output (-r): the inputs' sections joined by name, the symbols merged, the relocations rewritten.
 */
int
lk_write_relocatable(
	struct lk_ctx *ctx)
{
	struct rel_state state;
	struct zc_buf image;
	const struct lk_file *file;
	size_t index;
	size_t count;
	unsigned long errors_before;
	int is_input;
	int error;
	int status;

	/* The object starts empty, for the target of the link. */
	errors_before = ctx->diag->error_count;
	memset(&state, 0, sizeof(state));
	state.ctx = ctx;
	zc_obj_init(&state.out, ctx->target);
	zc_hash_init(&state.by_name);
	zc_hash_init(&state.globals);
	zc_vec_init(&state.chain, sizeof(uint32_t));
	zc_vec_init(&state.section_symbol, sizeof(uint32_t));
	zc_buf_init(&image);

	/* One record for each input file, and an entry for the null section in the tables that follow the output sections. */
	count = ctx->files.count;
	state.files = zc_arena_alloc(&ctx->arena, count * sizeof(struct rel_file), 8);
	memset(state.files, 0, count * sizeof(struct rel_file));
	*(uint32_t *)zc_vec_push(&state.chain) = 0;
	*(uint32_t *)zc_vec_push(&state.section_symbol) = 0;

	/* The flags of the object are those of all the inputs, with the floating ABI settled for the link. */
	state.out.elf_flags = ctx->elf_flags;
	for (index = 0; index < count; index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		is_input = is_input_object(ctx, file);
		if (is_input != 0)
			state.out.elf_flags |= file->object->elf_flags;
	}

	/* Joins the sections, makes the symbols (the locals of each file, then the globals), then the relocations. */
	status = make_sections(&state);
	for (index = 0; status == 0 && index < count; index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, index);
		is_input = is_input_object(ctx, file);
		if (is_input == 0)
			continue;
		if (ctx->options->strip != 0)
			find_named_symbols(&state, file, &state.files[index]);
		make_local_symbols(&state, file, &state.files[index]);
	}
	if (status == 0)
		status = make_global_symbols(&state);
	if (status == 0)
		status = make_relocations(&state);
	if (status == 0) {
		set_group_signatures(&state);

		/* The object writer makes the file's headers and tables; it is only written after it all worked. */
		status = zc_elf_write_rel(&state.out, &image, ctx->diag);
	}
	if (status == 0 && ctx->diag->error_count == errors_before) {
		error = zc_file_write(ctx->options->output, image.data, image.length, 0644);
		if (error != 0) {
			zc_error(ctx->diag, NULL, "cannot write %s: %s", ctx->options->output, strerror(error));
			status = -1;
		}
	}

	/* Frees what the output made; the arena's records go with the link. */
	zc_buf_free(&image);
	zc_vec_free(&state.chain);
	zc_vec_free(&state.section_symbol);
	zc_hash_free(&state.by_name);
	zc_hash_free(&state.globals);
	zc_obj_free(&state.out);

	/* Failed when it reported an error. */
	if (status != 0 || ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the file is written. */
	return 0;
}

/* Tells whether a file of the link is an object an input gave (not the synthetic file of common symbols, not a shared object): 1 or 0. */
static int
is_input_object(
	const struct lk_ctx *ctx,
	const struct lk_file *file)
{
	/* A shared object is refused when it is read; the common file has no sections of its own. */
	if (file->kind != LK_FILE_OBJECT)
		return 0;
	if (file->object == &ctx->common_object)
		return 0;

	/* An object of an input. */
	return 1;
}

/* Tells whether an input section of this type goes into the output as it is: 1 or 0. */
static int
is_copied_type(
	uint32_t type)
{
	/* The tables and the relocation sections are made again by the writer, and a group is made from the group's members. */
	if (type == ZC_SHT_NULL || type == ZC_SHT_SYMTAB || type == ZC_SHT_STRTAB)
		return 0;
	if (type == ZC_SHT_RELA || type == ZC_SHT_REL || type == ZC_SHT_GROUP)
		return 0;
	if (type == ZC_SHT_SYMTAB_SHNDX)
		return 0;

	/* The list of address-significant symbols names symbols by number, which the join changes; it is dropped. */
	if (type == LK_SHT_ADDRSIG)
		return 0;

	/* Any other section is copied. */
	return 1;
}

/* Tells whether a section of this type holds attributes of the object that cannot be joined as bytes: 1 or 0. */
static int
is_attributes_type(
	uint32_t type)
{
	/* Each is a table with a length of its own, so two of them one after the other are not one table. */
	if (type == LK_SHT_PROC_ATTRIBUTES || type == LK_SHT_GNU_ATTRIBUTES)
		return 1;
	return 0;
}

/* Tells whether a section is one for the debugger, which has no place in memory: 1 or 0. */
static int
is_debug_section(
	const struct zc_obj_section *section)
{
	/* A section with a place in memory is part of the program, whatever its name. */
	if ((section->flags & ZC_SHF_ALLOC) != 0)
		return 0;

	/* The DWARF sections, plain and compressed. */
	if (strncmp(section->name, ".debug", 6) == 0)
		return 1;
	if (strncmp(section->name, ".zdebug", 7) == 0)
		return 1;

	/* The older line numbers, and the stabs sections with their strings. */
	if (strcmp(section->name, ".line") == 0)
		return 1;
	if (strncmp(section->name, ".stab", 5) == 0)
		return 1;

	/* Any other section. */
	return 0;
}

/* Tells whether -s leaves an input section out of the output: 1 or 0. */
static int
is_stripped_section(
	const struct rel_state *state,
	const struct zc_obj_section *section)
{
	/* Without -s every section stays. */
	if (state->ctx->options->strip == 0)
		return 0;

	/* With it the sections for the debugger go. */
	return is_debug_section(section);
}

/* Tells whether -s leaves out every section that a group of an input file holds: 1 or 0. */
static int
is_stripped_group(
	const struct rel_state *state,
	const struct lk_file *file,
	uint32_t group)
{
	const struct zc_obj_section *section;
	uint32_t count;
	uint32_t index;
	int any_stripped;
	int copied;
	int stripped;

	/* Looks at the members; the relocation sections and the tables are not copied in any case. */
	any_stripped = 0;
	count = (uint32_t)file->object->sections.count;
	for (index = 1; index < count; index++) {
		section = zc_obj_section_at(file->object, index);
		copied = is_copied_type(section->type);
		if (section->group != group || copied == 0)
			continue;

		/* One member that stays keeps the group. */
		stripped = is_stripped_section(state, section);
		if (stripped == 0)
			return 0;
		any_stripped = 1;
	}

	/* A group that had no member to begin with stays as it is. */
	return any_stripped;
}

/* Tells whether the output already has an attributes section like this one: 1 or 0. */
static int
has_attributes_section(
	const struct rel_state *state,
	const struct zc_obj_section *section)
{
	const struct zc_obj_section *candidate;
	size_t index;

	/* The sections made so far. */
	for (index = 1; index < state->out.sections.count; index++) {
		candidate = zc_obj_section_at(&state->out, (uint32_t)index);
		if (candidate->type == section->type && strcmp(candidate->name, section->name) == 0)
			return 1;
	}

	/* None. */
	return 0;
}

/* Finds the output section that sections like this one join, or makes it: its index. */
static uint32_t
output_section_for(
	struct rel_state *state,
	const struct zc_obj_section *section)
{
	const struct zc_obj_section *candidate;
	const uint32_t *next;
	void *head;
	uint32_t index;

	/* The newest output section of the name, then the older ones. */
	head = zc_hash_get(&state->by_name, section->name, strlen(section->name));
	index = (uint32_t)(size_t)head;
	while (index != 0) {
		index -= 1U;
		candidate = zc_obj_section_at(&state->out, index);

		/* The same kind of contents, and not a section a group holds. */
		if (candidate->group == ZC_OBJ_NONE && candidate->type == section->type &&
		    (candidate->flags & ~(uint64_t)ZC_SHF_GROUP) == (section->flags & ~(uint64_t)ZC_SHF_GROUP) &&
		    candidate->entry_size == section->entry_size)
			return index;
		next = zc_vec_at(&state->chain, index);
		index = *next;
	}

	/* No section of this kind yet. */
	return new_output_section(state, section);
}

/* Makes an output section like the input section, empty: its index. */
static uint32_t
new_output_section(
	struct rel_state *state,
	const struct zc_obj_section *section)
{
	const struct zc_obj_section *made;
	uint32_t *slot;
	uint32_t previous;
	uint32_t index;
	void *head;

	/* The section keeps the name, the kind and the entry size; the alignment grows as sections join. */
	index = zc_obj_add_section(&state->out, section->name, section->type, section->flags & ~(uint64_t)ZC_SHF_GROUP, 1, section->entry_size);
	made = zc_obj_section_at(&state->out, index);

	/* Puts it first in the chain of its name. */
	head = zc_hash_get(&state->by_name, made->name, strlen(made->name));
	previous = (uint32_t)(size_t)head;
	slot = zc_vec_push(&state->chain);
	*slot = previous;
	zc_hash_put(&state->by_name, made->name, strlen(made->name), (void *)(size_t)(index + 1U));

	/* The section symbol is made when a relocation or a symbol needs it. */
	slot = zc_vec_push(&state->section_symbol);
	*slot = 0;

	/* Succeeded: the new section. */
	return index;
}

/* Puts one input section at the end of its output section, after the padding its alignment needs. */
static void
append_section(
	struct rel_state *state,
	struct rel_file *rel,
	uint32_t index,
	const struct zc_obj_section *section,
	uint32_t target)
{
	struct zc_obj_section *output;
	uint64_t align;
	uint64_t place;
	size_t padding;
	unsigned char fill;

	/* The place is the next multiple of the section's alignment. */
	output = zc_obj_section_at(&state->out, target);
	align = section->align;
	if (align == 0)
		align = 1;
	if (align > output->align)
		output->align = align;
	place = (output->size + align - 1U) / align * align;
	rel->section[index] = target;
	rel->offset[index] = place;

	/* Contents are padded with the byte executable sections are padded with (the other sections with zero). */
	if (section->type == ZC_SHT_NOBITS) {
		output->size = place + section->size;
		return;
	}
	fill = 0;
	if ((section->flags & ZC_SHF_EXECINSTR) != 0)
		fill = state->ctx->ops->text_fill;
	padding = (size_t)(place - output->size);
	while (padding > 0) {
		zc_buf_putc(&output->data, fill);
		padding--;
	}
	zc_buf_append(&output->data, section->data.data, section->data.length);
	output->size = output->data.length;
}

/* The section symbol of an output section: made once; its index. */
static uint32_t
section_symbol_of(
	struct rel_state *state,
	uint32_t section)
{
	uint32_t *slot;

	/* One for each output section, made the first time it is asked for. */
	slot = zc_vec_at(&state->section_symbol, section);
	if (*slot == 0) {
		*slot = zc_obj_add_symbol(&state->out, "", ZC_STB_LOCAL, ZC_STT_SECTION, section, 0, 0);
		slot = zc_vec_at(&state->section_symbol, section);
	}

	/* The symbol. */
	return *slot;
}

/* Makes the output group of each COMDAT group an input file keeps; the members join them in make_sections. */
static void
make_group_sections(
	struct rel_state *state,
	const struct lk_file *file,
	struct rel_file *rel)
{
	const struct zc_obj_section *section;
	struct zc_obj_section *made;
	uint32_t count;
	uint32_t index;
	uint32_t made_index;
	int stripped;

	/* A group that was dropped (another file kept its signature) has no output. */
	count = (uint32_t)file->object->sections.count;
	for (index = 1; index < count; index++) {
		section = zc_obj_section_at(file->object, index);
		if (section->type != ZC_SHT_GROUP)
			continue;
		if (file->sections[index].discarded != 0)
			continue;
		stripped = is_stripped_group(state, file, index);
		if (stripped != 0)
			continue;

		/* The group section is a section of its own: it is not joined with the groups of other files. */
		made_index = zc_obj_add_section(&state->out, section->name, ZC_SHT_GROUP, 0, 4, 4);
		made = zc_obj_section_at(&state->out, made_index);
		made->info = 0;
		*(uint32_t *)zc_vec_push(&state->chain) = 0;
		*(uint32_t *)zc_vec_push(&state->section_symbol) = 0;
		rel->group[index] = made_index;
	}
}

/* Tells whether the contents of a section are compressed: 1 or 0. */
static int
is_compressed_section(
	const struct zc_obj_section *section)
{
	/* The flag of the generic ABI. */
	if ((section->flags & ZC_SHF_COMPRESSED) != 0)
		return 1;

	/* The older form has a name of its own instead. */
	if (strncmp(section->name, ".zdebug", 7) == 0)
		return 1;

	/* The contents are as they are used. */
	return 0;
}

/* Joins the sections of every input object: 0, or -1 after a diagnostic (a section that cannot be joined). */
static int
make_sections(
	struct rel_state *state)
{
	struct lk_ctx *ctx;
	const struct lk_file *file;
	const struct zc_obj_section *section;
	struct zc_obj_section *made;
	struct rel_file *rel;
	size_t file_index;
	uint32_t count;
	uint32_t index;
	uint32_t target;
	int is_input;
	int is_attributes;
	int copied;
	int stripped;
	int present;
	int compressed;
	int failed;

	/* The files in link order, so the sections of the output are in the order of the inputs. */
	ctx = state->ctx;
	failed = 0;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		is_input = is_input_object(ctx, file);
		if (is_input == 0)
			continue;
		rel = &state->files[file_index];
		count = (uint32_t)file->object->sections.count;
		rel->section = zc_arena_alloc(&ctx->arena, count * sizeof(uint32_t), 4);
		rel->group = zc_arena_alloc(&ctx->arena, count * sizeof(uint32_t), 4);
		rel->offset = zc_arena_alloc(&ctx->arena, count * sizeof(uint64_t), 8);
		rel->symbol = zc_arena_alloc(&ctx->arena, file->object->symbols.count * sizeof(uint32_t), 4);
		memset(rel->section, 0, count * sizeof(uint32_t));
		memset(rel->group, 0, count * sizeof(uint32_t));
		memset(rel->offset, 0, count * sizeof(uint64_t));
		memset(rel->symbol, 0, file->object->symbols.count * sizeof(uint32_t));

		/* The groups come first, so that their members can name them. */
		make_group_sections(state, file, rel);

		/* Each section the file keeps. */
		for (index = 1; index < count; index++) {
			section = zc_obj_section_at(file->object, index);
			copied = is_copied_type(section->type);
			if (copied == 0)
				continue;
			if (file->sections[index].discarded != 0)
				continue;
			stripped = is_stripped_section(state, section);
			if (stripped != 0)
				continue;

			/* The attributes of the first input stay; the others are dropped (they cannot be joined as bytes). */
			is_attributes = is_attributes_type(section->type);
			if (is_attributes != 0) {
				present = has_attributes_section(state, section);
				if (present != 0)
					continue;
			}

			/* A member of a group stays a section of its own, in the output's group; so does a section ordered by its link, which names the section of its place; any other section joins the ones of its kind. */
			if (section->group != ZC_OBJ_NONE && section->group < count && rel->group[section->group] != 0) {
				target = new_output_section(state, section);
				made = zc_obj_section_at(&state->out, target);
				made->group = rel->group[section->group];
			} else if ((section->flags & ZC_SHF_LINK_ORDER) != 0) {
				target = new_output_section(state, section);
			} else {
				target = output_section_for(state, section);
			}

			/*
			 * Compressed contents are one unit, which cannot have others after it, and their relocations are for places in
			 * the contents before the compression.  The first such section of a file speaks for the others.
			 */
			compressed = is_compressed_section(section);
			made = zc_obj_section_at(&state->out, target);
			if (compressed != 0 && (section->relocs.count != 0 || made->size != 0)) {
				zc_error(ctx->diag, NULL, "%s(%s): a compressed section cannot be joined in a relocatable output; make the object without compression, or leave the debugging information out with -s", file->name, section->name);
				failed = 1;
				break;
			}
			append_section(state, rel, index, section, target);
		}

		/* The link of a section ordered by it is the output section of the section it linked to, once every section of the file has its place. */
		for (index = 1; index < count; index++) {
			section = zc_obj_section_at(file->object, index);
			if (rel->section[index] == 0 || (section->flags & ZC_SHF_LINK_ORDER) == 0)
				continue;
			made = zc_obj_section_at(&state->out, rel->section[index]);
			made->link = 0;
			if (section->link < count)
				made->link = rel->section[section->link];
		}
	}

	/* Reports whether every section could be joined. */
	if (failed != 0)
		return -1;

	/* Succeeded: the output has the sections. */
	return 0;
}

/* Marks the symbols of one file that the relocations of its kept sections and its kept groups name. */
static void
find_named_symbols(
	struct rel_state *state,
	const struct lk_file *file,
	struct rel_file *rel)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	size_t symbol_count;
	size_t reloc_index;
	uint32_t count;
	uint32_t index;

	/* No symbol is named so far. */
	symbol_count = file->object->symbols.count;
	rel->named = zc_arena_alloc(&state->ctx->arena, symbol_count, 1);
	memset(rel->named, 0, symbol_count);

	/* Each section of the file that is in the output. */
	count = (uint32_t)file->object->sections.count;
	for (index = 1; index < count; index++) {
		section = zc_obj_section_at(file->object, index);

		/* A group names its signature. */
		if (rel->group[index] != 0 && section->info < symbol_count)
			rel->named[section->info] = 1;

		/* A section names the symbols of its relocations; a number that is too large is reported when they are made. */
		if (rel->section[index] == 0)
			continue;
		for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
			reloc = zc_vec_at(&section->relocs, reloc_index);
			if (reloc->symbol < symbol_count)
				rel->named[reloc->symbol] = 1;
		}
	}
}

/* Makes the output symbols of one file's local symbols. */
static void
make_local_symbols(
	struct rel_state *state,
	const struct lk_file *file,
	struct rel_file *rel)
{
	const struct zc_obj_symbol *entry;
	uint32_t count;
	uint32_t index;
	uint32_t section;
	uint32_t made;
	uint64_t offset;

	/* Each local symbol after the null symbol. */
	count = (uint32_t)file->object->symbols.count;
	for (index = 1; index < count; index++) {
		entry = zc_obj_symbol_at(file->object, index);
		if (entry->binding != ZC_STB_LOCAL)
			continue;

		/* With -s only the ones that the output itself needs stay. */
		if (rel->named != NULL && rel->named[index] == 0)
			continue;

		/* A file symbol, and a symbol that is a value of its own, name no section. */
		if (entry->section == ZC_OBJ_ABS || entry->section == ZC_OBJ_UNDEF) {
			if (entry->section == ZC_OBJ_UNDEF && entry->type != ZC_STT_FILE)
				continue;
			made = zc_obj_add_symbol(&state->out, entry->name, ZC_STB_LOCAL, entry->type, entry->section, entry->value, entry->size);
			set_symbol_extras(state, made, entry->visibility, entry->other);
			rel->symbol[index] = made;
			continue;
		}

		/* A symbol of a section that joined an output section goes with it; one of a dropped section is dropped. */
		if (entry->section >= file->object->sections.count)
			continue;
		section = rel->section[entry->section];
		offset = rel->offset[entry->section];

		/* The signature of a group may be a symbol of the group section itself, which goes with the group. */
		if (section == 0)
			section = rel->group[entry->section];
		if (section == 0)
			continue;

		/* The section symbols of an output section are one symbol. */
		if (entry->type == ZC_STT_SECTION) {
			rel->symbol[index] = section_symbol_of(state, section);
			continue;
		}
		made = zc_obj_add_symbol(&state->out, entry->name, ZC_STB_LOCAL, entry->type, section, entry->value + offset, entry->size);
		set_symbol_extras(state, made, entry->visibility, entry->other);
		rel->symbol[index] = made;
	}
}

/* Sets the visibility and the other bits of an output symbol. */
static void
set_symbol_extras(
	struct rel_state *state,
	uint32_t index,
	unsigned visibility,
	unsigned other)
{
	struct zc_obj_symbol *symbol;

	/* The symbol was made with the default visibility and no other bits. */
	symbol = zc_obj_symbol_at(&state->out, index);
	symbol->visibility = (unsigned char)visibility;
	symbol->other = (unsigned char)other;
}

/* Makes the output symbols of the link's global names. */
static int
make_global_symbols(
	struct rel_state *state)
{
	struct lk_ctx *ctx;
	const struct lk_symbol *symbol;
	const struct zc_obj_symbol *source;
	const struct rel_file *rel;
	size_t index;
	uint32_t section;
	uint32_t made;
	uint64_t value;
	uint64_t size;
	unsigned other;
	int stripped;
	int failed;

	/* Each name in the order it was first seen. */
	ctx = state->ctx;
	failed = 0;
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);

		/* The bits above the visibility come from the input symbol that gave the name its definition (or, undefined, its first reference). */
		other = 0;
		if (symbol->file != NULL && symbol->file->kind == LK_FILE_OBJECT && symbol->object_symbol != 0) {
			source = zc_obj_symbol_at(symbol->file->object, symbol->object_symbol);
			other = source->other;
		}

		/* Where the name is defined: an output section, an absolute value, a common symbol, or nowhere. */
		section = ZC_OBJ_UNDEF;
		value = 0;
		size = symbol->size;
		if (symbol->state == LK_SYM_DEFINED) {
			if (symbol->section == NULL) {
				section = ZC_OBJ_ABS;
				value = symbol->value;
			} else {
				rel = &state->files[symbol->section->file->order];
				section = rel->section[symbol->section->index];

				/* A name of a section that -s left out goes with it; a relocation that still refers to it is an error. */
				if (section == 0) {
					stripped = is_stripped_section(state, symbol->section->section);
					if (stripped != 0)
						continue;
					zc_error(ctx->diag, NULL, "%s: the symbol `%s' is defined in a section the output does not have", symbol->section->file->name, symbol->name);
					failed = 1;
					continue;
				}
				value = symbol->value + rel->offset[symbol->section->index];
			}
		} else if (symbol->state == LK_SYM_COMMON) {
			section = ZC_OBJ_COMMON;
			value = symbol->common_align;
		} else if (symbol->state != LK_SYM_UNDEFINED) {
			continue;
		}

		/* The name's own symbol: global or weak, as the link decided. */
		made = zc_obj_add_symbol(&state->out, symbol->name, symbol->binding, symbol->type, section, value, size);
		set_symbol_extras(state, made, symbol->visibility, other);
		zc_hash_put(&state->globals, symbol->name, strlen(symbol->name), (void *)(size_t)made);
	}

	/* Reports whether every name could be made. */
	if (failed != 0)
		return -1;

	/* Succeeded: the output has the globals. */
	return 0;
}

/*
 * The output symbol that stands for an input symbol, and the amount to add to the addend of a relocation against it.
 *
 * Returns 0; 1 when the symbol is a local one of a section that is not in the output (no message); -1 after a diagnostic.
 */
static int
map_symbol(
	struct rel_state *state,
	const struct lk_file *file,
	const struct rel_file *rel,
	uint32_t index,
	uint32_t *symbol,
	int64_t *adjust)
{
	const struct zc_obj_symbol *entry;
	const struct lk_symbol *global;
	void *found;

	/* Symbol 0 is no symbol at all. */
	*adjust = 0;
	if (index == 0) {
		*symbol = 0;
		return 0;
	}
	if (index >= file->object->symbols.count) {
		zc_error(state->ctx->diag, NULL, "%s: a relocation names a symbol that does not exist", file->name);
		return -1;
	}
	entry = zc_obj_symbol_at(file->object, index);

	/* A local symbol was made with its file's symbols; a section symbol stands for the whole output section, so the section's place is added to the addend. */
	if (entry->binding == ZC_STB_LOCAL) {
		*symbol = rel->symbol[index];
		if (*symbol == 0) {
			/* A symbol of a section the output dropped (a COMDAT copy another input kept) is not an error: the caller decides. */
			if (entry->section != ZC_OBJ_ABS && entry->section != ZC_OBJ_UNDEF && entry->section < file->object->sections.count && rel->section[entry->section] == 0)
				return 1;
			zc_error(state->ctx->diag, NULL, "%s: a relocation refers to the local symbol `%s' of a section that is not in the output", file->name, entry->name);
			return -1;
		}
		if (entry->type == ZC_STT_SECTION)
			*adjust = (int64_t)rel->offset[entry->section];
		return 0;
	}

	/* A global name is the link's one symbol of that name. */
	global = file->symbols[index];
	if (global == NULL) {
		zc_error(state->ctx->diag, NULL, "%s: a relocation refers to the symbol `%s', which the link did not read", file->name, entry->name);
		return -1;
	}
	found = zc_hash_get(&state->globals, global->name, strlen(global->name));
	if (found == NULL) {
		zc_error(state->ctx->diag, NULL, "%s: a relocation refers to the symbol `%s', which is not in the output", file->name, global->name);
		return -1;
	}
	*symbol = (uint32_t)(size_t)found;

	/* Succeeded: the output symbol. */
	return 0;
}

/*
 * Makes a relocation that names a symbol the output does not have into one that does nothing.
 *
 * The type is the target's number 0 (the "none" type of every machine), the symbol the null symbol and the addend 0.  The
 * implicit addend of a REL target is in the contents, where it is zeroed too.
 */
static void
drop_relocation(
	struct rel_state *state,
	uint32_t section,
	uint64_t offset,
	uint32_t type)
{
	struct zc_obj_section *output;
	unsigned width;

	/* The field the old type patched, in a target whose addends are in the contents. */
	output = zc_obj_section_at(&state->out, section);
	if (state->ctx->target->rel_objects != 0) {
		width = zc_elf_rel_field_size(state->ctx->target->elf_machine, type);
		if (width != 0 && output->type != ZC_SHT_NOBITS && offset + width <= output->data.length)
			memset(output->data.data + offset, 0, width);
	}

	/* The relocation that does nothing. */
	zc_obj_add_reloc(&state->out, section, offset, 0, 0, 0);
}

/* Makes the relocations of every kept section again, in the places and with the symbols of the output. */
static int
make_relocations(
	struct rel_state *state)
{
	struct lk_ctx *ctx;
	const struct lk_file *file;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct rel_file *rel;
	size_t file_index;
	size_t reloc_index;
	uint32_t count;
	uint32_t index;
	uint32_t symbol;
	int64_t adjust;
	int is_input;
	int failed;
	int status;

	/* Each section a file put in the output. */
	ctx = state->ctx;
	failed = 0;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		is_input = is_input_object(ctx, file);
		if (is_input == 0)
			continue;
		rel = &state->files[file_index];
		count = (uint32_t)file->object->sections.count;
		for (index = 1; index < count; index++) {
			if (rel->section[index] == 0)
				continue;
			section = zc_obj_section_at(file->object, index);

			/* Each relocation: the same type and the same addend, at the section's new place and against the new symbol. */
			for (reloc_index = 0; reloc_index < section->relocs.count; reloc_index++) {
				reloc = zc_vec_at(&section->relocs, reloc_index);
				status = map_symbol(state, file, rel, reloc->symbol, &symbol, &adjust);
				if (status > 0) {
					drop_relocation(state, rel->section[index], reloc->offset + rel->offset[index], reloc->type);
					continue;
				}
				if (status != 0) {
					failed = 1;
					continue;
				}
				zc_obj_add_reloc(&state->out, rel->section[index], reloc->offset + rel->offset[index], reloc->type, symbol, reloc->addend + adjust);
			}
		}
	}

	/* Reports whether every relocation could be made. */
	if (failed != 0)
		return -1;

	/* Succeeded: the relocations are in the output. */
	return 0;
}

/* Gives each output group the symbol that signs it. */
static void
set_group_signatures(
	struct rel_state *state)
{
	struct lk_ctx *ctx;
	const struct lk_file *file;
	const struct zc_obj_section *section;
	const struct rel_file *rel;
	struct zc_obj_section *group;
	size_t file_index;
	uint32_t count;
	uint32_t index;
	uint32_t symbol;
	int64_t adjust;
	int is_input;
	int status;

	/* Each kept group of each file. */
	ctx = state->ctx;
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		is_input = is_input_object(ctx, file);
		if (is_input == 0)
			continue;
		rel = &state->files[file_index];
		count = (uint32_t)file->object->sections.count;
		for (index = 1; index < count; index++) {
			if (rel->group[index] == 0)
				continue;
			section = zc_obj_section_at(file->object, index);

			/* The signature is a symbol of the input file; its output symbol signs the output group. */
			status = map_symbol(state, file, rel, section->info, &symbol, &adjust);
			if (status > 0)
				zc_error(ctx->diag, NULL, "%s: the signature of a group is a symbol of a section that is not in the output", file->name);
			if (status != 0)
				continue;
			group = zc_obj_section_at(&state->out, rel->group[index]);
			group->info = symbol;
		}
	}
}
