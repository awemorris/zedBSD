/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The sections of a link that a linker script lays out: which output section
 * each input section goes into, and where the sections the script does not
 * name are put.
 *
 * The output sections are made in the order the script gives them.  An input
 * section goes to the first input description that matches it, taking the
 * descriptions in the order of the script.  The linker's own file holds the
 * COMMON symbols and the global offset table; they are matched by the names
 * "COMMON" and ".got", and only by the file pattern "*".  A section that no
 * description takes is an orphan: it goes into the output section of its
 * name, or into a new one that is put after the last section of its kind.
 * The common kinds are placed where other linkers put them, so that the
 * addresses agree for the usual scripts.
 *
 * Addresses are not decided here: the layout of the script gives them.
 *
 * Format referenced: the GNU ld manual, "Linker Scripts" and "Orphan
 * Sections".
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fnmatch.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/* The name the block of COMMON symbols is matched by. */
#define LK_COMMON_NAME		"COMMON"

/* The kinds of section that an orphan of each kind is put after, the nearest first. */
static const enum lk_section_rank lk_after_text[] = { LK_RANK_TEXT, LK_RANK_RODATA };
static const enum lk_section_rank lk_after_rodata[] = { LK_RANK_RODATA, LK_RANK_TEXT };
static const enum lk_section_rank lk_after_got[] = { LK_RANK_GOT, LK_RANK_RODATA, LK_RANK_TEXT };
static const enum lk_section_rank lk_after_got_phdrs[] = { LK_RANK_GOT, LK_RANK_DATA };
static const enum lk_section_rank lk_after_data[] = { LK_RANK_DATA, LK_RANK_GOT, LK_RANK_RODATA, LK_RANK_TEXT };
static const enum lk_section_rank lk_after_bss[] = { LK_RANK_BSS, LK_RANK_DATA, LK_RANK_GOT, LK_RANK_RODATA, LK_RANK_TEXT };

static void define_statement(struct lk_ctx *ctx, struct lk_statement *statement, int provide);
static int is_referenced_by_script(const struct lk_script *script, const char *name);
static int collect_inputs(struct lk_ctx *ctx, struct zc_vec *inputs);
static int check_input(struct lk_ctx *ctx, const struct lk_input_section *input);
static int check_kept(struct lk_ctx *ctx, const struct zc_vec *inputs);
static void drop_discarded_members(struct lk_ctx *ctx);
static int check_note(struct lk_ctx *ctx, const struct lk_input_section *input);
static void match_inputs(struct lk_ctx *ctx, const struct zc_vec *inputs, unsigned char *taken);
static void match_statement(struct lk_ctx *ctx, struct lk_statement *statement, int discard, const struct zc_vec *inputs, unsigned char *taken);
static int pattern_takes(const struct lk_ctx *ctx, const struct lk_statement *statement, const struct lk_input_section *input);
static int file_matches(const char *pattern, const char *name);
static void append_orphan(struct lk_ctx *ctx, struct lk_input_section *input, struct zc_vec *orphans);
static struct lk_statement *find_named_section(const struct zc_vec *statements, const char *name);
static void append_member(struct lk_ctx *ctx, struct lk_statement *section, struct lk_input_section *input);
static struct lk_statement *new_input_statement(struct lk_ctx *ctx, unsigned long line);
static struct lk_statement *new_orphan(struct lk_ctx *ctx, const char *name);
static size_t summarize(const struct lk_script_output *output, uint32_t *type, uint64_t *flags, uint64_t *align, enum lk_section_rank *rank);
static size_t orphan_position(const struct lk_ctx *ctx, const struct lk_statement *orphan);
static size_t find_after_class(const struct lk_ctx *ctx, enum lk_section_rank wanted);
static size_t skip_assignments(const struct zc_vec *statements, size_t index);
static int has_anchor(const struct zc_vec *statements, size_t index);
static void insert_statement(struct zc_vec *statements, size_t index, struct lk_statement *statement);
static int check_noload(struct lk_ctx *ctx);
static int has_contents(const struct zc_obj_section *section);
static void make_outputs(struct lk_ctx *ctx);
static void settle_section_bounds(struct lk_ctx *ctx);
static void remove_got(struct lk_ctx *ctx);
static void remove_member(struct zc_vec *members, const struct lk_input_section *input);

/*
 * Makes the symbols the script assigns, before the common symbols are
 * placed.  A plain assignment wins over the inputs' definitions; PROVIDE
 * makes its name only when it is referenced and nothing defines it, and is
 * marked inactive otherwise.  Returns 0.
 */
int
lk_script_define_symbols(
	struct lk_ctx *ctx)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct lk_statement *inner;
	size_t index;
	size_t other;
	int provide;

	/* The plain assignments first, so that a PROVIDE sees every name the script itself gives, wherever it is written. */
	script = ctx->script;
	for (provide = 0; provide < 2; provide++) {
		for (index = 0; index < script->statements.count; index++) {
			statement = *(struct lk_statement **)zc_vec_at(&script->statements, index);
			if (statement->kind == LK_STATEMENT_ASSIGN)
				define_statement(ctx, statement, provide);
			if (statement->kind != LK_STATEMENT_OUTPUT)
				continue;

			/* The assignments inside an output section. */
			for (other = 0; other < statement->output->statements.count; other++) {
				inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, other);
				if (inner->kind == LK_STATEMENT_ASSIGN)
					define_statement(ctx, inner, provide);
			}
		}
	}

	/* Succeeded: every name the script gives is made. */
	return 0;
}

/*
 * Puts every input section into the output section the script names for it,
 * or into an orphan section of the same name, and makes the output sections
 * in the order the layout gives them.  Returns 0, or -1 after diagnostics.
 */
int
lk_script_assign_sections(
	struct lk_ctx *ctx)
{
	struct zc_vec inputs;
	struct zc_vec orphans;
	struct lk_input_section *input;
	struct lk_statement *orphan;
	unsigned char *taken;
	size_t index;
	size_t position;
	int status;
	int failed;

	/* The input sections the layout takes, in their order. */
	failed = 0;
	zc_vec_init(&inputs, sizeof(struct lk_input_section *));
	status = collect_inputs(ctx, &inputs);
	if (status != 0)
		failed = 1;

	/* Each goes to the first description that takes it. */
	taken = zc_arena_alloc(&ctx->arena, inputs.count + 1, 1);
	match_inputs(ctx, &inputs, taken);

	/* What nothing reaches leaves the descriptions before the orphans are gathered; only now are the KEEP descriptions and /DISCARD/ known. */
	if (ctx->options->gc_sections != 0) {
		status = lk_gc_sections(ctx);
		if (status != 0)
			failed = 1;
		drop_discarded_members(ctx);
	}

	/* What stays has to be something the layout can place. */
	status = check_kept(ctx, &inputs);
	if (status != 0)
		failed = 1;
	if (failed != 0) {
		zc_vec_free(&inputs);
		return -1;
	}

	/* The rest are orphans, gathered by name. */
	zc_vec_init(&orphans, sizeof(struct lk_statement *));
	for (index = 0; index < inputs.count; index++) {
		if (taken[index] != 0)
			continue;
		input = *(struct lk_input_section **)zc_vec_at(&inputs, index);
		if (input->discarded != 0)
			continue;
		append_orphan(ctx, input, &orphans);
	}

	/* The new orphan sections are put among the statements, in the order they were first met. */
	for (index = 0; index < orphans.count; index++) {
		orphan = *(struct lk_statement **)zc_vec_at(&orphans, index);
		position = orphan_position(ctx, orphan);
		insert_statement(&ctx->script->statements, position, orphan);
	}
	zc_vec_free(&orphans);
	zc_vec_free(&inputs);

	/* Contents cannot go into a NOLOAD section. */
	status = check_noload(ctx);
	if (status != 0)
		return -1;

	/* The output sections, in the order of the statements, and the names that mark their ends. */
	make_outputs(ctx);
	settle_section_bounds(ctx);

	/* Succeeded: every input section has its output section or is discarded. */
	return 0;
}

/*
 * After the scan: gives the script's global offset table its size, or takes
 * it out when nothing needs it.  Returns 0, or -1 after a diagnostic.
 */
int
lk_script_settle_got(
	struct lk_ctx *ctx)
{
	struct lk_input_section *got;
	struct lk_output_section *output;
	uint64_t slot;

	/* A linker script places no procedure linkage table, which a static executable does not need either. */
	if (ctx->plt.count != 0) {
		zc_error(ctx->diag, NULL, "the linker script is used for an output that needs a procedure linkage table");
		return -1;
	}

	/* Nothing needs the table: it is taken out of its section. */
	got = ctx->script_got;
	if (ctx->got.count == 0 && ctx->got_referenced == 0) {
		remove_got(ctx);
		return 0;
	}

	/* The table must be somewhere, and must be part of the file. */
	output = got->output;
	if (output == NULL) {
		zc_error(ctx->diag, NULL, "the linker script discards the global offset table, which the output needs");
		return -1;
	}
	if (output->type == ZC_SHT_NOBITS) {
		zc_error(ctx->diag, NULL, "the linker script puts the global offset table in a NOLOAD section");
		return -1;
	}

	/* The table takes its size and alignment from its slots. */
	slot = lk_got_slot_size(ctx);
	got->section->size = (uint64_t)ctx->got.count * slot;
	got->section->align = slot;
	if (slot > output->align)
		output->align = slot;

	/* Succeeded: the table has its size. */
	return 0;
}

/*
 * Tells whether a statement is an output section that the output can have, an
 * orphan or a description other than /DISCARD/: 1 or 0.
 */
int
lk_script_is_section(
	const struct lk_statement *statement)
{
	/* Orphans are sections; so is every description but /DISCARD/. */
	if (statement->kind == LK_STATEMENT_ORPHAN)
		return 1;
	if (statement->kind != LK_STATEMENT_OUTPUT)
		return 0;
	if (statement->output->discard != 0)
		return 0;

	/* A description of a section. */
	return 1;
}

/* Makes the name of one assignment, on the pass of its kind: provide 0 takes the plain ones, 1 the PROVIDE ones. */
static void
define_statement(
	struct lk_ctx *ctx,
	struct lk_statement *statement,
	int provide)
{
	const struct lk_symbol *symbol;
	int is_provide;
	int status;
	int wanted;

	/* Each pass takes its own kind, and the location counter is no symbol. */
	is_provide = statement->provide != 0;
	if (is_provide != provide)
		return;
	status = strcmp(statement->name, ".");
	if (status == 0)
		return;

	/* A plain assignment wins over every definition. */
	if (provide == 0) {
		lk_symbol_set_script(ctx, statement->name, statement->hidden);
		return;
	}

	/* PROVIDE gives the name only when something wants it and nothing defines it. */
	symbol = lk_symbol_lookup(ctx, statement->name);
	wanted = 0;
	if (symbol == NULL)
		wanted = is_referenced_by_script(ctx->script, statement->name);
	else if (symbol->state == LK_SYM_UNDEFINED)
		wanted = 1;
	if (wanted != 0) {
		lk_symbol_set_script(ctx, statement->name, statement->hidden);
		return;
	}

	/* The PROVIDE lost: the layout does not evaluate it. */
	statement->inactive = 1;
}

/* Tells whether an expression of the script names name: 1 or 0. */
static int
is_referenced_by_script(
	const struct lk_script *script,
	const char *name)
{
	const char *referenced;
	size_t index;
	int status;

	/* The names are few; each is listed once. */
	for (index = 0; index < script->referenced_names.count; index++) {
		referenced = *(const char **)zc_vec_at(&script->referenced_names, index);
		status = strcmp(referenced, name);
		if (status == 0)
			return 1;
	}

	/* No expression names it. */
	return 0;
}

/* Lists the input sections the layout takes: the objects' in link order, then the COMMON block and the global offset table.  0, or -1 after diagnostics (the list is made all the same). */
static int
collect_inputs(
	struct lk_ctx *ctx,
	struct zc_vec *inputs)
{
	struct lk_file *file;
	struct lk_file *own;
	struct lk_input_section *input;
	struct lk_input_section **slot;
	size_t file_index;
	uint32_t index;
	int taken;
	int status;
	int failed;

	/* The sections of the objects, file by file; the linker's own file is the first one and its sections come last. */
	failed = 0;
	for (file_index = 1; file_index < ctx->files.count; file_index++) {
		file = *(struct lk_file **)zc_vec_at(&ctx->files, file_index);
		if (file->kind != LK_FILE_OBJECT)
			continue;

		/* The null section at index 0 holds nothing. */
		for (index = 1; index < file->object->sections.count; index++) {
			input = &file->sections[index];
			if (input->discarded != 0)
				continue;

			/* Leaves out what no layout takes. */
			taken = lk_input_is_taken(input);
			if (taken == 0) {
				status = check_note(ctx, input);
				if (status != 0)
					failed = 1;
				input->discarded = 1;
				input->output = NULL;
				continue;
			}

			/* Lists it in its turn. */
			slot = zc_vec_push(inputs);
			*slot = input;
		}
	}

	/* The COMMON block, when some symbol is in it. */
	own = ctx->script_got->file;
	input = &own->sections[1];
	if (input->section->size == 0) {
		input->discarded = 1;
		input->output = NULL;
	} else {
		/* It comes after every section of the objects. */
		slot = zc_vec_push(inputs);
		*slot = input;
	}

	/* The global offset table, whose size the scan gives later. */
	slot = zc_vec_push(inputs);
	*slot = ctx->script_got;

	/* Reports that some note was refused. */
	if (failed != 0)
		return -1;

	/* Succeeded: the sections are listed. */
	return 0;
}

/* Refuses each listed section still in the output that the linker does not take or a script cannot place: 0, or -1 after diagnostics. */
static int
check_kept(
	struct lk_ctx *ctx,
	const struct zc_vec *inputs)
{
	const struct lk_input_section *input;
	size_t index;
	int status;
	int failed;

	/* In the order of the inputs, which is the order of the diagnostics. */
	failed = 0;
	for (index = 0; index < inputs->count; index++) {
		input = *(struct lk_input_section **)zc_vec_at(inputs, index);
		if (input->discarded != 0)
			continue;
		status = lk_input_check(ctx, input);
		if (status == 0)
			status = check_input(ctx, input);
		if (status != 0)
			failed = 1;
	}

	/* Reports that some section was refused. */
	if (failed != 0)
		return -1;

	/* Succeeded: the layout can place every section. */
	return 0;
}

/* Takes the sections --gc-sections discarded out of every input description, keeping the order of the others. */
static void
drop_discarded_members(
	struct lk_ctx *ctx)
{
	struct lk_statement *statement;
	struct lk_statement *inner;
	struct lk_input_section **slot;
	struct lk_input_section *input;
	size_t index;
	size_t other;
	size_t member;
	size_t kept;

	/* Only the output section descriptions hold input descriptions. */
	for (index = 0; index < ctx->script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT)
			continue;
		for (other = 0; other < statement->output->statements.count; other++) {
			inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, other);
			if (inner->kind != LK_STATEMENT_INPUT)
				continue;

			/* One pass moves the members that stay down over the others. */
			kept = 0;
			for (member = 0; member < inner->members.count; member++) {
				input = *(struct lk_input_section **)zc_vec_at(&inner->members, member);
				if (input->discarded != 0)
					continue;
				slot = zc_vec_at(&inner->members, kept);
				*slot = input;
				kept++;
			}
			zc_vec_truncate(&inner->members, kept);
		}
	}
}

/* A note section is not kept, so a description other than /DISCARD/ that takes one is refused: 0, or -1 after a diagnostic. */
static int
check_note(
	struct lk_ctx *ctx,
	const struct lk_input_section *input)
{
	const struct lk_statement *statement;
	const struct lk_statement *inner;
	struct zc_loc loc;
	size_t index;
	size_t other;
	int status;

	/* Only notes are refused; the other sections left out are dropped as without a script. */
	if (input->section->type != ZC_SHT_NOTE)
		return 0;

	/* The first description that takes it, in the order of the script, says whether it was meant to stay. */
	for (index = 0; index < ctx->script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT)
			continue;
		for (other = 0; other < statement->output->statements.count; other++) {
			inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, other);
			if (inner->kind != LK_STATEMENT_INPUT)
				continue;
			status = pattern_takes(ctx, inner, input);
			if (status == 0)
				continue;
			if (statement->output->discard != 0)
				return 0;
			loc.file = ctx->script->path;
			loc.line = inner->line;
			loc.column = 0;
			zc_error(ctx->diag, &loc, "%s(%s): a note section is not kept; the script may only discard it", input->file->name, input->section->name);
			return -1;
		}
	}

	/* No description takes it: it is left out. */
	return 0;
}

/* Refuses a section that a layout made by a script cannot place: 0, or -1 after a diagnostic. */
static int
check_input(
	struct lk_ctx *ctx,
	const struct lk_input_section *input)
{
	const struct zc_obj_section *section;
	const struct lk_file *file;
	uint64_t page;

	/* The layout makes no thread-local segment. */
	section = input->section;
	file = input->file;
	if ((section->flags & ZC_SHF_TLS) != 0) {
		zc_error(ctx->diag, NULL, "%s(%s): a thread-local section cannot be placed by a linker script", file->name, section->name);
		return -1;
	}

	/* The start-up and termination functions are found through names the layout does not make. */
	if (section->type == ZC_SHT_PREINIT_ARRAY || section->type == ZC_SHT_INIT_ARRAY || section->type == ZC_SHT_FINI_ARRAY) {
		zc_error(ctx->diag, NULL, "%s(%s): a table of start-up or termination functions cannot be placed by a linker script", file->name, section->name);
		return -1;
	}

	/* Zero-filled memory that is not writable has no use. */
	if (section->type == ZC_SHT_NOBITS && (section->flags & ZC_SHF_WRITE) == 0) {
		zc_error(ctx->diag, NULL, "%s(%s): a zero-filled section that is not writable is not supported", file->name, section->name);
		return -1;
	}

	/* A section may not be aligned more than a page, which is all the loader keeps. */
	page = ctx->target->page_size;
	if (section->align > page) {
		zc_error(ctx->diag, NULL, "%s(%s): alignment 0x%lx is larger than the page size 0x%lx", file->name, section->name, (unsigned long)section->align, (unsigned long)page);
		return -1;
	}

	/* The layout can place it. */
	return 0;
}

/* Gives the input sections to the input descriptions, taking the descriptions in the order of the script. */
static void
match_inputs(
	struct lk_ctx *ctx,
	const struct zc_vec *inputs,
	unsigned char *taken)
{
	struct lk_statement *statement;
	struct lk_statement *inner;
	size_t index;
	size_t other;

	/* Only the output section descriptions hold input descriptions. */
	for (index = 0; index < ctx->script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT)
			continue;

		/* The descriptions of one output section, in the order written. */
		for (other = 0; other < statement->output->statements.count; other++) {
			inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, other);
			if (inner->kind == LK_STATEMENT_INPUT)
				match_statement(ctx, inner, statement->output->discard, inputs, taken);
		}
	}
}

/* Gives one input description every input section not yet taken that it matches, in the order of the inputs; /DISCARD/ leaves them out. */
static void
match_statement(
	struct lk_ctx *ctx,
	struct lk_statement *statement,
	int discard,
	const struct zc_vec *inputs,
	unsigned char *taken)
{
	struct lk_input_section *input;
	struct lk_input_section **slot;
	size_t index;
	int status;

	/* The order of the members is the order of the inputs, not of the patterns. */
	for (index = 0; index < inputs->count; index++) {
		if (taken[index] != 0)
			continue;
		input = *(struct lk_input_section **)zc_vec_at(inputs, index);
		status = pattern_takes(ctx, statement, input);
		if (status == 0)
			continue;

		/* The first description that matches is the one. */
		taken[index] = 1;
		if (discard != 0) {
			input->discarded = 1;
			input->output = NULL;
			continue;
		}
		slot = zc_vec_push(&statement->members);
		*slot = input;
	}
}

/* Tells whether an input description matches an input section: 1 or 0. */
static int
pattern_takes(
	const struct lk_ctx *ctx,
	const struct lk_statement *statement,
	const struct lk_input_section *input)
{
	const struct lk_pattern *pattern;
	const char *name;
	size_t index;
	size_t other;
	int own;
	int status;
	int excluded;

	/* The linker's own file holds the COMMON block and the global offset table; only the file pattern "*" reaches them. */
	name = input->section->name;
	own = input->file == ctx->script_got->file;
	if (own != 0) {
		status = strcmp(statement->file_pattern, "*");
		if (status != 0)
			return 0;
		if (input->index == 1)
			name = LK_COMMON_NAME;
	} else {
		status = file_matches(statement->file_pattern, input->file->name);
		if (status == 0)
			return 0;
	}

	/* Any of the section patterns may take it, unless the pattern leaves out its file. */
	for (index = 0; index < statement->patterns.count; index++) {
		pattern = zc_vec_at(&statement->patterns, index);
		status = fnmatch(pattern->section, name, 0);
		if (status != 0)
			continue;

		/* EXCLUDE_FILE never leaves out the linker's own file. */
		excluded = 0;
		if (own == 0) {
			for (other = 0; other < pattern->excluded_count; other++) {
				status = file_matches(pattern->excluded[other], input->file->name);
				if (status != 0)
					excluded = 1;
			}
		}
		if (excluded == 0)
			return 1;
	}

	/* No pattern takes it. */
	return 0;
}

/* Tells whether a file pattern names a file, by its whole name or, for an archive member, by the member's name: 1 or 0. */
static int
file_matches(
	const char *pattern,
	const char *name)
{
	const char *open;
	char *member;
	size_t length;
	int status;

	/* The whole name. */
	status = fnmatch(pattern, name, 0);
	if (status == 0)
		return 1;

	/* "libc.a(stdio.o)" is matched by "stdio.o" too. */
	length = strlen(name);
	if (length == 0 || name[length - 1] != ')')
		return 0;
	open = strrchr(name, '(');
	if (open == NULL)
		return 0;

	/* Copies the name between the parentheses. */
	open++;
	length = strlen(open) - 1;
	member = zc_xmalloc(length + 1);
	memcpy(member, open, length);
	member[length] = '\0';
	status = fnmatch(pattern, member, 0);
	free(member);
	if (status == 0)
		return 1;

	/* Neither name matches. */
	return 0;
}

/* Puts an orphan into the output section of its name: one the script describes, or an orphan section, made if need be and listed in orphans. */
static void
append_orphan(
	struct lk_ctx *ctx,
	struct lk_input_section *input,
	struct zc_vec *orphans)
{
	struct lk_statement *section;
	struct lk_statement **slot;
	const char *name;

	/* The COMMON block is ".bss" here, which is the name its section has. */
	name = input->section->name;
	section = find_named_section(&ctx->script->statements, name);
	if (section == NULL)
		section = find_named_section(orphans, name);

	/* A section of this name is made for the first orphan that has it. */
	if (section == NULL) {
		section = new_orphan(ctx, name);
		slot = zc_vec_push(orphans);
		*slot = section;
	}

	/* The orphan goes after what the section already holds. */
	append_member(ctx, section, input);
}

/* Returns the statement of the output section named name, or NULL; /DISCARD/ is no section. */
static struct lk_statement *
find_named_section(
	const struct zc_vec *statements,
	const char *name)
{
	struct lk_statement *statement;
	size_t index;
	int placed;
	int status;

	/* The names of the output sections are unique. */
	for (index = 0; index < statements->count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(statements, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		status = strcmp(statement->output->name, name);
		if (status == 0)
			return statement;
	}

	/* No section has the name. */
	return NULL;
}

/* Appends an orphan input section after the last statement of an output section. */
static void
append_member(
	struct lk_ctx *ctx,
	struct lk_statement *section,
	struct lk_input_section *input)
{
	struct lk_statement *statement;
	struct lk_statement *last;
	struct lk_statement **slot;
	struct lk_input_section **member;
	size_t index;

	/* The last input description of the section; one without patterns was made for orphans. */
	last = NULL;
	for (index = 0; index < section->output->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&section->output->statements, index);
		if (statement->kind == LK_STATEMENT_INPUT)
			last = statement;
	}

	/* A new description goes after everything written, assignments included. */
	if (last == NULL || last->patterns.count != 0) {
		last = new_input_statement(ctx, section->line);
		slot = zc_vec_push(&section->output->statements);
		*slot = last;
	}

	/* The orphan is a member of that description. */
	member = zc_vec_push(&last->members);
	*member = input;
}

/* Makes an input description without patterns, which holds orphans. */
static struct lk_statement *
new_input_statement(
	struct lk_ctx *ctx,
	unsigned long line)
{
	struct lk_statement *statement;

	/* In the arena of the link, as the statements of the script are; lk_script_free releases the arrays. */
	statement = zc_arena_alloc(&ctx->arena, sizeof(*statement), 8);
	statement->kind = LK_STATEMENT_INPUT;
	statement->line = line;
	statement->file_pattern = "*";
	zc_vec_init(&statement->patterns, sizeof(struct lk_pattern));
	zc_vec_init(&statement->members, sizeof(struct lk_input_section *));

	/* Succeeded: the new description. */
	return statement;
}

/* Makes an orphan output section named name, not yet among the statements. */
static struct lk_statement *
new_orphan(
	struct lk_ctx *ctx,
	const char *name)
{
	struct lk_statement *statement;
	struct lk_script_output *output;

	/* A section without an address, a segment or NOLOAD: the layout places it where it lands. */
	output = zc_arena_alloc(&ctx->arena, sizeof(*output), 8);
	output->name = name;
	zc_vec_init(&output->statements, sizeof(struct lk_statement *));
	statement = zc_arena_alloc(&ctx->arena, sizeof(*statement), 8);
	statement->kind = LK_STATEMENT_ORPHAN;
	statement->output = output;

	/* Succeeded: the new section. */
	return statement;
}

/* Gives the type, flags, alignment and class of an output section from its members; returns their number. */
static size_t
summarize(
	const struct lk_script_output *output,
	uint32_t *type,
	uint64_t *flags,
	uint64_t *align,
	enum lk_section_rank *rank)
{
	const struct lk_statement *statement;
	const struct lk_input_section *input;
	size_t index;
	size_t other;
	size_t count;
	uint64_t all_flags;
	uint64_t largest;
	int nobits;
	int status;

	/* The flags of all the members, the largest alignment, and whether all of them are zero-filled. */
	count = 0;
	all_flags = 0;
	largest = 1;
	nobits = 1;
	for (index = 0; index < output->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&output->statements, index);
		if (statement->kind != LK_STATEMENT_INPUT)
			continue;

		/* The members of one input description. */
		for (other = 0; other < statement->members.count; other++) {
			input = *(struct lk_input_section **)zc_vec_at(&statement->members, other);
			all_flags |= input->section->flags;
			if (input->section->align > largest)
				largest = input->section->align;
			if (input->section->type != ZC_SHT_NOBITS)
				nobits = 0;
			count++;
		}
	}

	/* A section without members is memory the script reserves, as for a stack. */
	if (count == 0) {
		all_flags = ZC_SHF_ALLOC | ZC_SHF_WRITE;
		nobits = 0;
	}

	/* NOLOAD keeps the section out of the file whatever its members are. */
	if (output->noload != 0)
		nobits = 1;

	/* The output keeps only how its memory is used; what the flags say of an input's contents, as merging and grouping, does not carry over. */
	*flags = all_flags & (ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_EXECINSTR);
	*align = largest;
	*type = ZC_SHT_PROGBITS;
	if (nobits != 0)
		*type = ZC_SHT_NOBITS;

	/* The class, by which orphans are placed and segments are chosen. */
	status = strcmp(output->name, ".got");
	if (status == 0)
		*rank = LK_RANK_GOT;
	else if ((all_flags & ZC_SHF_EXECINSTR) != 0)
		*rank = LK_RANK_TEXT;
	else if (nobits != 0)
		*rank = LK_RANK_BSS;
	else if ((all_flags & ZC_SHF_WRITE) != 0)
		*rank = LK_RANK_DATA;
	else
		*rank = LK_RANK_RODATA;

	/* The number of members. */
	return count;
}

/* Returns the statement index at which an orphan section goes: after the last section of the nearest kind, else at the end. */
static size_t
orphan_position(
	const struct lk_ctx *ctx,
	const struct lk_statement *orphan)
{
	const enum lk_section_rank *order;
	const struct zc_vec *statements;
	size_t order_count;
	size_t index;
	size_t after;
	size_t position;
	uint32_t type;
	uint64_t flags;
	uint64_t align;
	enum lk_section_rank rank;
	int anchored;

	/* The kinds to follow, by the orphan's own kind. */
	(void)summarize(orphan->output, &type, &flags, &align, &rank);
	if (rank == LK_RANK_TEXT) {
		order = lk_after_text;
		order_count = ZC_COUNTOF(lk_after_text);
	} else if (rank == LK_RANK_GOT && ctx->script->has_phdrs != 0) {
		order = lk_after_got_phdrs;
		order_count = ZC_COUNTOF(lk_after_got_phdrs);
	} else if (rank == LK_RANK_GOT) {
		order = lk_after_got;
		order_count = ZC_COUNTOF(lk_after_got);
	} else if (rank == LK_RANK_DATA) {
		order = lk_after_data;
		order_count = ZC_COUNTOF(lk_after_data);
	} else if (rank == LK_RANK_BSS) {
		order = lk_after_bss;
		order_count = ZC_COUNTOF(lk_after_bss);
	} else {
		order = lk_after_rodata;
		order_count = ZC_COUNTOF(lk_after_rodata);
	}

	/* The first kind that has a section decides; without one the orphan goes to the end, where it cannot precede the first address. */
	statements = &ctx->script->statements;
	after = 0;
	for (index = 0; index < order_count && after == 0; index++)
		after = find_after_class(ctx, order[index]);
	if (after == 0)
		return statements->count;

	/* The symbols right after that section are its end; with nothing placed beyond them the orphan goes to the end. */
	position = skip_assignments(statements, after);
	anchored = has_anchor(statements, position);
	if (anchored == 0)
		return statements->count;

	/* Before the next section, the next change of the location counter or the next ASSERT. */
	return position;
}

/* Returns one past the index of the last section of a class that has members, or 0 when there is none. */
static size_t
find_after_class(
	const struct lk_ctx *ctx,
	enum lk_section_rank wanted)
{
	const struct lk_statement *statement;
	size_t index;
	size_t after;
	size_t count;
	uint32_t type;
	uint64_t flags;
	uint64_t align;
	enum lk_section_rank rank;
	int placed;

	/* The orphans put before count too. */
	after = 0;
	for (index = 0; index < ctx->script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		placed = lk_script_is_section(statement);
		if (placed == 0)
			continue;
		count = summarize(statement->output, &type, &flags, &align, &rank);
		if (count != 0 && rank == wanted)
			after = index + 1;
	}

	/* The place after the last one. */
	return after;
}

/* Returns the index of the first statement from index on that is neither a symbol assignment nor /DISCARD/. */
static size_t
skip_assignments(
	const struct zc_vec *statements,
	size_t index)
{
	const struct lk_statement *statement;
	int status;

	/* An assignment to the location counter stops it: what follows is elsewhere. */
	while (index < statements->count) {
		statement = *(struct lk_statement **)zc_vec_at(statements, index);
		if (statement->kind == LK_STATEMENT_ASSIGN) {
			status = strcmp(statement->name, ".");
			if (status == 0)
				break;
		} else if (statement->kind != LK_STATEMENT_OUTPUT || statement->output->discard == 0) {
			break;
		}
		index++;
	}

	/* The first statement that stays. */
	return index;
}

/* Tells whether a section or an assignment to the location counter follows from index on: 1 or 0. */
static int
has_anchor(
	const struct zc_vec *statements,
	size_t index)
{
	const struct lk_statement *statement;
	int placed;
	int status;

	/* ASSERTs and symbol assignments place nothing. */
	for (; index < statements->count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(statements, index);
		placed = lk_script_is_section(statement);
		if (placed != 0)
			return 1;
		if (statement->kind != LK_STATEMENT_ASSIGN)
			continue;
		status = strcmp(statement->name, ".");
		if (status == 0)
			return 1;
	}

	/* Nothing follows that has a place. */
	return 0;
}

/* Puts a statement at index, moving the later ones up. */
static void
insert_statement(
	struct zc_vec *statements,
	size_t index,
	struct lk_statement *statement)
{
	struct lk_statement **slot;
	struct lk_statement **earlier;
	size_t place;

	/* Makes room at the end, then moves each later statement up by one. */
	(void)zc_vec_push(statements);
	for (place = statements->count - 1; place > index; place--) {
		slot = zc_vec_at(statements, place);
		earlier = zc_vec_at(statements, place - 1);
		*slot = *earlier;
	}

	/* The new statement takes the place left free. */
	slot = zc_vec_at(statements, index);
	*slot = statement;
}

/* Refuses contents that a NOLOAD section would drop: 0, or -1 after diagnostics. */
static int
check_noload(
	struct lk_ctx *ctx)
{
	const struct lk_statement *section;
	const struct lk_statement *statement;
	const struct lk_input_section *input;
	size_t index;
	size_t other;
	size_t member;
	int placed;
	int status;
	int failed;

	/* The members of each NOLOAD section, orphans of its name included. */
	failed = 0;
	for (index = 0; index < ctx->script->statements.count; index++) {
		section = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		placed = lk_script_is_section(section);
		if (placed == 0 || section->output->noload == 0)
			continue;

		/* Every input description of the section. */
		for (other = 0; other < section->output->statements.count; other++) {
			statement = *(struct lk_statement **)zc_vec_at(&section->output->statements, other);
			if (statement->kind != LK_STATEMENT_INPUT)
				continue;

			/* The global offset table has no contents yet; it is refused when its size is known. */
			for (member = 0; member < statement->members.count; member++) {
				input = *(struct lk_input_section **)zc_vec_at(&statement->members, member);
				if (input == ctx->script_got)
					continue;
				status = has_contents(input->section);
				if (status == 0)
					continue;
				zc_error(ctx->diag, NULL, "%s(%s): contents in the NOLOAD section `%s' would be lost", input->file->name, input->section->name, section->output->name);
				failed = 1;
			}
		}
	}

	/* Reports that something would be lost. */
	if (failed != 0)
		return -1;

	/* Succeeded: the NOLOAD sections hold only zeros. */
	return 0;
}

/* Tells whether a section has bytes other than zero, or relocations that would change them: 1 or 0. */
static int
has_contents(
	const struct zc_obj_section *section)
{
	size_t index;

	/* A zero-filled section has none. */
	if (section->type == ZC_SHT_NOBITS)
		return 0;
	if (section->relocs.count != 0)
		return 1;

	/* Any byte that is not zero would be lost. */
	for (index = 0; index < section->data.length; index++) {
		if (section->data.data[index] != 0)
			return 1;
	}

	/* Zeros only. */
	return 0;
}

/* Makes the output sections in the order of the statements, with their members in the order of the input descriptions. */
static void
make_outputs(
	struct lk_ctx *ctx)
{
	struct lk_statement *section;
	struct lk_statement *statement;
	struct lk_input_section *input;
	struct lk_input_section **slot;
	struct lk_output_section *output;
	size_t index;
	size_t other;
	size_t member;
	uint32_t type;
	uint64_t flags;
	uint64_t align;
	enum lk_section_rank rank;
	int placed;

	/* The order in which the sections are made is the order of the layout. */
	for (index = 0; index < ctx->script->statements.count; index++) {
		section = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		placed = lk_script_is_section(section);
		if (placed == 0)
			continue;
		(void)summarize(section->output, &type, &flags, &align, &rank);
		output = lk_output_section_get(ctx, section->output->name, type, flags, rank);
		output->align = align;
		section->output->section = output;

		/* Appends the members of each input description. */
		for (other = 0; other < section->output->statements.count; other++) {
			statement = *(struct lk_statement **)zc_vec_at(&section->output->statements, other);
			if (statement->kind != LK_STATEMENT_INPUT)
				continue;
			for (member = 0; member < statement->members.count; member++) {
				input = *(struct lk_input_section **)zc_vec_at(&statement->members, member);
				slot = zc_vec_push(&output->members);
				*slot = input;
				input->output = output;
			}
		}
	}
}

/* Makes "__start_X" and "__stop_X" undefined again when no output section is named X. */
static void
settle_section_bounds(
	struct lk_ctx *ctx)
{
	struct lk_symbol *symbol;
	const struct lk_output_section *output;
	const char *section_name;
	size_t index;
	size_t other;
	int status;
	int found;

	/* Only the names the linker made, not the ones the script assigns. */
	for (index = 0; index < ctx->globals.count; index++) {
		symbol = *(struct lk_symbol **)zc_vec_at(&ctx->globals, index);
		if (symbol->state != LK_SYM_SYNTHETIC || symbol->script_defined != 0)
			continue;
		section_name = NULL;
		status = strncmp(symbol->name, LK_START_PREFIX, strlen(LK_START_PREFIX));
		if (status == 0)
			section_name = symbol->name + strlen(LK_START_PREFIX);
		status = strncmp(symbol->name, LK_STOP_PREFIX, strlen(LK_STOP_PREFIX));
		if (status == 0)
			section_name = symbol->name + strlen(LK_STOP_PREFIX);
		if (section_name == NULL)
			continue;

		/* The script may have put the input sections X into a section of another name. */
		found = 0;
		for (other = 0; other < ctx->outputs.count; other++) {
			output = *(struct lk_output_section **)zc_vec_at(&ctx->outputs, other);
			status = strcmp(output->name, section_name);
			if (status == 0)
				found = 1;
		}
		if (found != 0)
			continue;

		/* Undefined as the inputs left it: weak when only weak references want it. */
		symbol->state = LK_SYM_UNDEFINED;
		symbol->visibility = ZC_STV_DEFAULT;
		symbol->binding = ZC_STB_WEAK;
		if (symbol->referenced_strongly != 0)
			symbol->binding = ZC_STB_GLOBAL;
	}
}

/* Takes the global offset table out of the section it is in, and gives the section what its other members ask. */
static void
remove_got(
	struct lk_ctx *ctx)
{
	struct lk_input_section *got;
	struct lk_output_section *output;
	struct lk_statement *section;
	struct lk_statement *statement;
	size_t index;
	size_t other;
	uint32_t type;
	uint64_t flags;
	uint64_t align;
	enum lk_section_rank rank;
	int placed;

	/* A discarded table is in no section. */
	got = ctx->script_got;
	output = got->output;
	if (output == NULL)
		return;

	/* Finds the statement of the section that holds it. */
	for (index = 0; index < ctx->script->statements.count; index++) {
		section = *(struct lk_statement **)zc_vec_at(&ctx->script->statements, index);
		placed = lk_script_is_section(section);
		if (placed == 0 || section->output->section != output)
			continue;

		/* Removes it from the input description and from the section. */
		for (other = 0; other < section->output->statements.count; other++) {
			statement = *(struct lk_statement **)zc_vec_at(&section->output->statements, other);
			if (statement->kind == LK_STATEMENT_INPUT)
				remove_member(&statement->members, got);
		}
		remove_member(&output->members, got);

		/* The section is what its other members make it. */
		(void)summarize(section->output, &type, &flags, &align, &rank);
		output->type = type;
		output->flags = flags;
		output->rank = rank;
	}

	/* The table is in no section now. */
	got->output = NULL;
}

/* Removes an input section from a list of members, keeping the order of the others. */
static void
remove_member(
	struct zc_vec *members,
	const struct lk_input_section *input)
{
	struct lk_input_section **slot;
	struct lk_input_section **next;
	size_t index;
	size_t kept;

	/* Moves the others down over it. */
	kept = 0;
	for (index = 0; index < members->count; index++) {
		next = zc_vec_at(members, index);
		if (*next == input)
			continue;
		slot = zc_vec_at(members, kept);
		*slot = *next;
		kept++;
	}
	zc_vec_truncate(members, kept);
}
