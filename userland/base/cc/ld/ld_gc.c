/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * --gc-sections: the input sections of the output that nothing reaches are
 * left out of it.
 *
 * The roots are the sections of the entry symbol, of the -u names and of the
 * names a linker script's expressions use, the sections a KEEP description
 * matches (whichever description takes them), the tables of start-up and
 * termination functions, .init, .fini, .ctors and .dtors, the sections
 * marked SHF_GNU_RETAIN, the linker's own sections and the definitions the
 * output exports.  From a section that stays, its relocations reach the
 * sections of their symbols; a reference to
 * __start_X or __stop_X reaches every section named X; one member of a
 * section group brings the whole group; and a section that stays brings the
 * SHF_LINK_ORDER sections that describe it.  Sections the output never takes
 * (debugging information, notes, unwind tables) are neither followed nor
 * removed here.
 *
 * With a linker script this runs after the input descriptions have taken
 * their sections, so that KEEP and /DISCARD/ are known.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/* The section flag that asks the link to keep a section (SHF_GNU_RETAIN, System V gABI extension). */
#define LK_SHF_GNU_RETAIN	0x200000U

/*
 * The state of one collection: the sections reached and not yet followed,
 * and the names whose __start_ or __stop_ symbol has been reached.
 */
struct lk_gc {
	struct lk_ctx *ctx;
	struct zc_vec queue;		/* struct lk_input_section * */
	struct zc_hash bounded;		/* section name -> non-NULL once every section of the name is reached */
	struct zc_hash sections_by_name;	/* section name -> head of name_next chain of lk_input_section * */
	int sections_indexed;		/* 1 once sections_by_name has been populated */
};

static void link_companions(struct lk_ctx *ctx);
static void mark_roots(struct lk_gc *gc);
static void mark_script_roots(struct lk_gc *gc);
static void mark_matched(struct lk_gc *gc, const struct lk_statement *statement);
static void mark_kept_sections(struct lk_gc *gc);
static int is_kept_section(const struct lk_input_section *input);
static int is_array_section_name(const char *name);
static void mark_name(struct lk_gc *gc, const char *name);
static void mark_symbol(struct lk_gc *gc, const struct lk_symbol *symbol);
static void mark_bounded(struct lk_gc *gc, const char *name);
static void index_sections_by_name(struct lk_gc *gc);
static void mark_section(struct lk_gc *gc, struct lk_input_section *input);
static void follow_section(struct lk_gc *gc, struct lk_input_section *input);
static void remove_unreached(struct lk_ctx *ctx);

/*
 * Discards every input section of the output that nothing reaches from the
 * roots, and writes each to stderr under --print-gc-sections.  Returns 0.
 */
int
lk_gc_sections(
	struct lk_ctx *ctx)
{
	struct lk_gc gc;
	struct lk_input_section **slot;
	struct lk_input_section *input;

	/* Gathers the members of each section group, so that one member can bring the others. */
	link_companions(ctx);

	/* The roots, then everything their relocations reach, one section at a time. */
	gc.ctx = ctx;
	zc_vec_init(&gc.queue, sizeof(struct lk_input_section *));
	zc_hash_init(&gc.bounded);
	zc_hash_init(&gc.sections_by_name);
	gc.sections_indexed = 0;
	mark_roots(&gc);
	while (gc.queue.count != 0) {
		slot = zc_vec_at(&gc.queue, gc.queue.count - 1);
		input = *slot;
		zc_vec_truncate(&gc.queue, gc.queue.count - 1);
		follow_section(&gc, input);
	}
	zc_hash_free(&gc.sections_by_name);
	zc_hash_free(&gc.bounded);
	zc_vec_free(&gc.queue);

	/* Takes out what nothing reached. */
	remove_unreached(ctx);

	/* Succeeded: only the reached sections of the output are left. */
	return 0;
}

/* Chains the members of each section group behind the group's own section, and each SHF_LINK_ORDER section behind the one it describes. */
static void
link_companions(
	struct lk_ctx *ctx)
{
	struct lk_file *file;
	struct lk_input_section *input;
	struct lk_input_section *head;
	uint32_t count;
	uint32_t group;
	uint32_t target;
	uint32_t index;
	size_t file_index;

	/* Looks at every section of every object. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		count = (uint32_t)file->object->sections.count;

		/* Each section joins the chain of what it names. */
		for (index = 1; index < count; index++) {
			input = &file->sections[index];

			/* A member names its group section, which stands for the group. */
			group = input->section->group;
			if (group != ZC_OBJ_NONE && group < count && group != index) {
				head = &file->sections[group];
				input->group_next = head->group_next;
				head->group_next = input;
			}

			/* A section in link order names the one it describes in sh_link. */
			target = input->section->link;
			if ((input->section->flags & ZC_SHF_LINK_ORDER) != 0 && target < count && target != index) {
				input->order_next = file->sections[target].order_first;
				file->sections[target].order_first = input;
			}
		}
	}
}

/* Marks the sections every output starts from. */
static void
mark_roots(
	struct lk_gc *gc)
{
	const struct lk_options *options;
	const struct lk_symbol *symbol;
	const char *name;
	size_t index;
	int exported;

	/* The entry point; a shared object has one only when -e names it. */
	options = gc->ctx->options;
	name = NULL;
	if (options->kind != LK_OUTPUT_SHARED || options->entry_given != 0)
		name = lk_entry_name(gc->ctx);
	if (name != NULL)
		mark_name(gc, name);

	/* The names -u asks for. */
	for (index = 0; index < options->undefined_names.count; index++) {
		name = *(const char **)zc_vec_at(&options->undefined_names, index);
		mark_name(gc, name);
	}

	/* What the linker script names and keeps. */
	if (gc->ctx->script != NULL)
		mark_script_roots(gc);

	/* The definitions other modules can see. */
	for (index = 0; index < gc->ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&gc->ctx->globals, index);
		exported = lk_symbol_is_exported(gc->ctx, symbol);
		if (exported != 0)
			mark_symbol(gc, symbol);
	}

	/* The sections that stay by their own kind. */
	mark_kept_sections(gc);
}

/* Marks the sections of the names the script's expressions use, and the sections the KEEP descriptions match. */
static void
mark_script_roots(
	struct lk_gc *gc)
{
	const struct lk_script *script;
	const struct lk_statement *statement;
	const struct lk_statement *inner;
	const char *name;
	size_t index;
	size_t other;

	/* Every name an expression uses, ASSERT and the assignments alike. */
	script = gc->ctx->script;
	for (index = 0; index < script->referenced_names.count; index++) {
		name = *(const char **)zc_vec_at(&script->referenced_names, index);
		mark_name(gc, name);
	}

	/* Every section a KEEP description matches, even one an earlier description took and placed. */
	for (index = 0; index < script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT)
			continue;
		for (other = 0; other < statement->output->statements.count; other++) {
			inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, other);
			if (inner->kind != LK_STATEMENT_INPUT || inner->keep == 0)
				continue;
			mark_matched(gc, inner);
		}
	}
}

/* Marks every section of the objects that an input description matches; /DISCARD/d ones stay out. */
static void
mark_matched(
	struct lk_gc *gc,
	const struct lk_statement *statement)
{
	struct lk_file *file;
	struct lk_input_section *input;
	size_t file_index;
	uint32_t index;
	int matched;

	/* Looks at every section of every object. */
	for (file_index = 0; file_index < gc->ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&gc->ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];
			matched = lk_script_matches(gc->ctx, statement, input);
			if (matched != 0)
				mark_section(gc, input);
		}
	}
}

/* Marks the linker's own sections and the sections that stay by their type, name or flags. */
static void
mark_kept_sections(
	struct lk_gc *gc)
{
	struct lk_file *file;
	struct lk_input_section *input;
	size_t file_index;
	uint32_t index;
	int kept;
	int own;

	/* Looks at every section of every object. */
	for (file_index = 0; file_index < gc->ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&gc->ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		own = file->object == &gc->ctx->common_object;
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];
			kept = is_kept_section(input);
			if (own != 0 || kept != 0)
				mark_section(gc, input);
		}
	}
}

/* Tells whether a section stays whether or not anything refers to it: 1 or 0. */
static int
is_kept_section(
	const struct lk_input_section *input)
{
	static const char *const names[] = { ".init", ".fini", ".ctors", ".dtors" };
	const struct zc_obj_section *section;
	size_t index;
	int status;
	int is_array;

	/* The tables of start-up and termination functions are run without being named, including when typed as PROGBITS. */
	section = input->section;
	if (section->type == ZC_SHT_PREINIT_ARRAY || section->type == ZC_SHT_INIT_ARRAY || section->type == ZC_SHT_FINI_ARRAY)
		return 1;
	if (section->type == ZC_SHT_PROGBITS) {
		is_array = is_array_section_name(section->name);
		if (is_array != 0)
			return 1;
	}

	/* The producer asks for the section to stay. */
	if ((section->flags & LK_SHF_GNU_RETAIN) != 0)
		return 1;

	/* The older start-up code and tables, by their names. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		status = strcmp(section->name, names[index]);
		if (status == 0)
			return 1;
	}

	/* The tables with a priority in their names. */
	status = strncmp(section->name, ".ctors.", 7);
	if (status == 0)
		return 1;
	status = strncmp(section->name, ".dtors.", 7);
	if (status == 0)
		return 1;

	/* It stays only when something reaches it. */
	return 0;
}

/* Tells whether name is .preinit_array, .init_array or .fini_array, with or without a dotted suffix: 1 or 0. */
static int
is_array_section_name(
	const char *name)
{
	int differs;

	/* .preinit_array or .preinit_array.* */
	differs = strncmp(name, ".preinit_array", 14U);
	if (differs == 0 && (name[14] == '\0' || name[14] == '.'))
		return 1;

	/* .init_array or .init_array.* */
	differs = strncmp(name, ".init_array", 11U);
	if (differs == 0 && (name[11] == '\0' || name[11] == '.'))
		return 1;

	/* .fini_array or .fini_array.* */
	differs = strncmp(name, ".fini_array", 11U);
	if (differs == 0 && (name[11] == '\0' || name[11] == '.'))
		return 1;

	/* Not an array section name. */
	return 0;
}

/* Marks what the global symbol of a name reaches. */
static void
mark_name(
	struct lk_gc *gc,
	const char *name)
{
	const struct lk_symbol *symbol;

	/* A name no input mentions reaches nothing. */
	symbol = lk_symbol_lookup(gc->ctx, name);
	mark_symbol(gc, symbol);
}

/* Marks what a reference to a symbol (or NULL) reaches: the section that defines it, or the sections a __start_ or __stop_ name bounds. */
static void
mark_symbol(
	struct lk_gc *gc,
	const struct lk_symbol *symbol)
{
	size_t start_length;
	size_t stop_length;
	int start;
	int stop;

	/* Nothing is referred to. */
	if (symbol == NULL)
		return;

	/* The linker's own __start_X and __stop_X stand for every section named X. */
	if (symbol->state == LK_SYM_SYNTHETIC && symbol->script_defined == 0) {
		start_length = strlen(LK_START_PREFIX);
		stop_length = strlen(LK_STOP_PREFIX);
		start = strncmp(symbol->name, LK_START_PREFIX, start_length);
		stop = strncmp(symbol->name, LK_STOP_PREFIX, stop_length);
		if (start == 0)
			mark_bounded(gc, symbol->name + start_length);
		else if (stop == 0)
			mark_bounded(gc, symbol->name + stop_length);
		return;
	}

	/* A definition in an input section reaches that section. */
	if (symbol->state != LK_SYM_DEFINED || symbol->section == NULL)
		return;
	mark_section(gc, symbol->section);
}

/* Marks every section named name, once. */
static void
mark_bounded(
	struct lk_gc *gc,
	const char *name)
{
	struct lk_input_section *input;
	size_t length;
	void *seen;

	/* A name reached before has all its sections marked. */
	length = strlen(name);
	seen = zc_hash_get(&gc->bounded, name, length);
	if (seen != NULL)
		return;
	zc_hash_put(&gc->bounded, name, length, gc);

	/* Builds the section-name index once on the first bounded lookup. */
	if (gc->sections_indexed == 0)
		index_sections_by_name(gc);

	/* Marks every input section chained under this name. */
	input = zc_hash_get(&gc->sections_by_name, name, length);
	while (input != NULL) {
		mark_section(gc, input);
		input = input->name_next;
	}
}

/* Indexes all object input sections by name into gc->sections_by_name for O(1) bounded lookups. */
static void
index_sections_by_name(
	struct lk_gc *gc)
{
	struct lk_file *file;
	struct lk_input_section *input;
	struct lk_input_section *head;
	const char *name;
	size_t file_index;
	size_t length;
	uint32_t index;

	/* Chains every section of every object file under its section name. */
	for (file_index = 0; file_index < gc->ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&gc->ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];
			name = input->section->name;
			length = strlen(name);
			head = zc_hash_get(&gc->sections_by_name, name, length);
			input->name_next = head;
			zc_hash_put(&gc->sections_by_name, name, length, input);
		}
	}
	gc->sections_indexed = 1;
}

/* Marks a section as reached and queues it, unless it is already, or the output does not take it. */
static void
mark_section(
	struct lk_gc *gc,
	struct lk_input_section *input)
{
	struct lk_input_section **slot;
	int taken;

	/* Once reached, or out of the output before the collection (a dropped group, /DISCARD/). */
	if (input->live != 0 || input->discarded != 0)
		return;

	/* A section no layout takes holds nothing alive. */
	taken = lk_input_is_taken(input);
	if (taken == 0)
		return;

	/* Its relocations are followed in turn. */
	input->live = 1;
	slot = zc_vec_push(&gc->queue);
	*slot = input;
}

/* Marks what a reached section brings with it: its group, the sections that describe it, and the targets of its relocations. */
static void
follow_section(
	struct lk_gc *gc,
	struct lk_input_section *input)
{
	const struct zc_obj_reloc *reloc;
	struct lk_file *file;
	struct lk_input_section *head;
	struct lk_input_section *member;
	uint32_t count;
	uint32_t group;
	size_t index;

	/* The first member of a group to be followed brings all the others; the group's own section records that they have been. */
	file = input->file;
	count = (uint32_t)file->object->sections.count;
	group = input->section->group;
	if (group != ZC_OBJ_NONE && group < count) {
		head = &file->sections[group];
		if (head->live == 0) {
			head->live = 1;
			for (member = head->group_next; member != NULL; member = member->group_next)
				mark_section(gc, member);
		}
	}

	/* A table that describes the section stays with it, so the layout refuses it rather than lose it. */
	for (member = input->order_first; member != NULL; member = member->order_next)
		mark_section(gc, member);

	/* Every symbol a relocation of the section names is reached. */
	for (index = 0; index < input->section->relocs.count; index++) {
		reloc = zc_vec_at(&input->section->relocs, index);
		if (reloc->symbol != 0)
			mark_symbol(gc, file->symbols[reloc->symbol]);
	}
}

/* Discards the sections of the output that were not reached. */
static void
remove_unreached(
	struct lk_ctx *ctx)
{
	struct lk_file *file;
	struct lk_input_section *input;
	size_t file_index;
	uint32_t index;
	int taken;

	/* In link order, which is the order of the report. */
	for (file_index = 0; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];
			if (input->live != 0 || input->discarded != 0)
				continue;

			/* What no layout takes is left out by the layout itself. */
			taken = lk_input_is_taken(input);
			if (taken == 0)
				continue;

			/* Out of the output. */
			input->discarded = 1;
			input->output = NULL;
			if (ctx->options->print_gc_sections != 0)
				fprintf(stderr, "removing unused section %s:(%s)\n", file->name, input->section->name);
		}
	}
}
