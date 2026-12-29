/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The assembler's driver of one source: line markers, comments, statements
 * separated by ';', labels, assignments, directives and instructions, and
 * the services the CPUs' encoders call.
 *
 * Every error is diagnosed with its line and assembly goes on with the
 * next statement, so that one run lists every problem.
 */

#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "x86_64/x64.h"
#include "arm64/a64.h"
#include "riscv64/rv.h"
#include "i386/i386.h"
#include "ppc/ppc.h"
#include "m68k/m68k.h"

/* The longest "#line" number a line marker may carry; a larger one is not taken for a marker. */
#define AS_LINE_MARKER_MAX 999999999UL

static void as_ctx_init(struct as_ctx *ctx, const struct zc_target *target, const struct as_target_ops *ops, unsigned text_flags, struct zc_obj *obj, struct zc_diag *diag);
static void as_ctx_free(struct as_ctx *ctx);
static int as_process_text(struct as_ctx *ctx, const char *source_name, const char *text, size_t length);
static int as_assemble_run(const char *source_name, const char *text, size_t length, const struct zc_target *target, const struct as_target_ops *ops, const char *const *include_dirs, size_t include_dir_count, unsigned text_flags, struct zc_obj *obj, struct zc_diag *diag);
static int as_run_pass(const char *source_name, const char *text, size_t length, const struct zc_target *target, const struct as_target_ops *ops, const char *const *include_dirs, size_t include_dir_count, unsigned text_flags, struct zc_obj *obj, struct zc_diag *diag, struct as_relax_state *relax, struct zc_diag *finish_diag, int *finished);
static int as_line_marker(struct as_ctx *ctx, const char *line, size_t length);
static int as_blank_comments(struct as_ctx *ctx, char *text, size_t start, size_t length, unsigned long *joined);
static size_t as_strip_comment(const struct as_ctx *ctx, const char *line, size_t length);
static int as_label_char(int c);
static int as_statement(struct as_ctx *ctx, const char *text, size_t length);
static uint64_t as_instruction_alignment(const struct as_ctx *ctx);
static void as_align_for_instructions(struct as_ctx *ctx);
static void as_check_instruction_place(struct as_ctx *ctx);
static int as_marks_code(const struct as_ctx *ctx);
static void as_note_code_map(struct as_ctx *ctx, const struct zc_obj_section *section);
static int as_labels(struct as_ctx *ctx, struct as_lexer *lex);
static int as_assignment(struct as_ctx *ctx, const struct as_token *name, struct as_lexer *lex);
static int as_define_numeric_label(struct as_ctx *ctx, uint64_t number);
static int as_next_is_assignment(const struct as_lexer *lex);
static int as_next_is_colon(const struct as_lexer *lex);
static int as_is_blank(int c);
static int as_is_digit(int c);

/*
 * Assembles a source text for target into obj.
 */
int
as_assemble(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	int status;

	/* Assembles with no directory for .incbin to search besides the current one. */
	status = as_assemble_with_paths(source_name, text, length, target, NULL, 0, obj, diag);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the assembled object. */
	return 0;
}

/*
 * Assembles a source text for target into obj, with .incbin searching the
 * given directories first.
 */
int
as_assemble_with_paths(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	const char *const *include_dirs,
	size_t include_dir_count,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	int status;

	/* Assembles with each branch taking the form its CPU chooses. */
	status = as_assemble_compiled(source_name, text, length, target, include_dirs, include_dir_count, 0, obj, diag);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the assembled object. */
	return 0;
}

/*
 * Assembles the text the compiler wrote into obj, with the AS_TEXT_* flags
 * the compiler asks for.
 */
int
as_assemble_compiled(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	const char *const *include_dirs,
	size_t include_dir_count,
	unsigned text_flags,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	const struct as_target_ops *ops;
	int status;

	/* Finds the assembler part of the CPU. */
	ops = as_target_ops_for(target->arch);
	if (ops == NULL) {
		zc_error(diag, NULL, "no assembler for the target %s", target->name);
		return -1;
	}

	/* Assembles with the CPU's own operation table. */
	status = as_assemble_run(source_name, text, length, target, ops, include_dirs, include_dir_count, text_flags, obj, diag);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the assembled object. */
	return 0;
}

/*
 * Reads one word of the command line as a switch of the assembler: 1, or 0 when it is not one.
 */
int
as_read_switch(
	struct as_switches *switches,
	const char *word)
{
	int comparison;

	/* No warnings. */
	comparison = strcmp(word, "-W");
	if (comparison != 0)
		comparison = strcmp(word, "--no-warn");
	if (comparison == 0) {
		switches->warnings_suppressed = 1;
		return 1;
	}

	/* The warnings again, as warnings. */
	comparison = strcmp(word, "--warn");
	if (comparison == 0) {
		switches->warnings_suppressed = 0;
		switches->fatal_warnings = 0;
		return 1;
	}

	/* The warnings again, as errors. */
	comparison = strcmp(word, "--fatal-warnings");
	if (comparison == 0) {
		switches->warnings_suppressed = 0;
		switches->fatal_warnings = 1;
		return 1;
	}

	/* The version line before the work, or the version in place of it. */
	comparison = strcmp(word, "-v");
	if (comparison == 0) {
		switches->verbose = 1;
		return 1;
	}
	comparison = strcmp(word, "--version");
	if (comparison == 0) {
		switches->identity = 1;
		return 1;
	}

	/* What x86_64 or i386 already is; the target is checked when it is known. */
	comparison = strcmp(word, "--32");
	if (comparison == 0) {
		switches->wants_32 = 1;
		return 1;
	}
	comparison = strcmp(word, "--64");
	if (comparison == 0) {
		switches->wants_64 = 1;
		return 1;
	}

	/* No debugging information is made, and every object says already that its code needs no executable stack. */
	comparison = strcmp(word, "-g");
	if (comparison != 0)
		comparison = strcmp(word, "--noexecstack");
	if (comparison == 0)
		return 1;

	/* Any other word is not a switch. */
	return 0;
}

/*
 * Checks the switches against the target: 0, or -1 after a diagnostic.
 */
int
as_check_switches(
	const struct as_switches *switches,
	const struct zc_target *target,
	struct zc_diag *diag)
{
	/* --32 and --64 only say what i386 and x86_64 already are, so each is refused for any other target. */
	if (switches->wants_32 != 0 && target != NULL && target->arch != ZC_ARCH_I386) {
		zc_error(diag, NULL, "option --32 needs the i386 target");
		return -1;
	}
	if (switches->wants_64 != 0 && target != NULL && target->arch != ZC_ARCH_X86_64) {
		zc_error(diag, NULL, "option --64 needs the x86_64 target");
		return -1;
	}

	/* Succeeded: the target can have every switch. */
	return 0;
}

/*
 * Assembles with an explicit operation table (tests use a toy table).
 */
int
as_assemble_ops(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	const struct as_target_ops *ops,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	int status;

	/* Assembles with no directory for .incbin to search besides the current one. */
	status = as_assemble_run(source_name, text, length, target, ops, NULL, 0, 0U, obj, diag);
	if (status != 0)
		return -1;

	/* Succeeded: obj holds the assembled object. */
	return 0;
}

/*
 * Returns the assembler part of arch, or NULL when the tools have none.
 *
 * An architecture whose assembler part does not exist is reported by the
 * caller as having no assembler.
 */
const struct as_target_ops *
as_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the assembler part of the CPU. */
	switch (arch) {
	case ZC_ARCH_X86_64:
		return &x64_as_target_ops;

	case ZC_ARCH_ARM64:
		return &a64_as_target_ops;

	case ZC_ARCH_RISCV64:
		return &rv_as_target_ops;

	case ZC_ARCH_I386:
		return &i386_as_target_ops;

	case ZC_ARCH_PPC32:
		return &p32_as_target_ops;

	case ZC_ARCH_PPC64:
		return &p64_as_target_ops;

	case ZC_ARCH_M68K:
		return &m68k_as_target_ops;
	}

	/* An architecture without an assembler part. */
	return NULL;
}

/*
 * Returns the diagnostic sink of the assembly.
 */
struct zc_diag *
as_diag(
	struct as_ctx *ctx)
{
	/* The sink the assembly was started with. */
	return ctx->diag;
}

/*
 * Returns the location of the current statement.
 */
const struct zc_loc *
as_location(
	const struct as_ctx *ctx)
{
	/* The file and line of the statement being assembled. */
	return &ctx->loc;
}

/*
 * Returns the target being assembled for.
 */
const struct zc_target *
as_target(
	const struct as_ctx *ctx)
{
	/* The target the assembly was started with. */
	return ctx->target;
}

/*
 * Appends size bytes to the current section.
 */
void
as_emit_bytes(
	struct as_ctx *ctx,
	const unsigned char *bytes,
	size_t size)
{
	struct zc_obj_section *section;
	size_t index;

	/* Appending nothing changes nothing. */
	if (size == 0)
		return;

	section = zc_obj_section_at(ctx->obj, ctx->current);

	/* The first bytes of an executable section, and each change between instructions and data, are marked for the tools that read the code. */
	as_note_code_map(ctx, section);

	/* A section with no contents in the file (.bss) only grows, and only by zeros. */
	if (section->type == ZC_SHT_NOBITS) {
		for (index = 0;
		     index < size;
		     index++) {
			if (bytes[index] == 0)
				continue;
			zc_error(ctx->diag, &ctx->loc, "non-zero data in the NOBITS section '%s'", section->name);
			return;
		}
		section->size += size;
		return;
	}

	/* Appends the bytes to the contents and keeps the size equal to their length. */
	zc_buf_append(&section->data, bytes, size);
	section->size = section->data.length;
}

/*
 * Returns the AS_TEXT_* flags of the assembly.
 */
unsigned
as_text_flags(
	const struct as_ctx *ctx)
{
	/* The flags the assembly was started with. */
	return ctx->text_flags;
}

/*
 * Current section offset.
 */
uint64_t
as_offset(
	const struct as_ctx *ctx)
{
	const struct zc_obj_section *section;

	section = zc_obj_section_at(ctx->obj, ctx->current);

	/* A NOBITS section's offset is its size; others have contents. */
	if (section->type == ZC_SHT_NOBITS)
		return section->size;

	/* Succeeded: the length of the contents written so far. */
	return section->data.length;
}

/*
 * Fixup->offset is a section offset.
 */
void
as_add_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup)
{
	const struct zc_obj_section *section;
	struct as_pending_fixup *pending;
	struct as_symbol *symbol;

	section = zc_obj_section_at(ctx->obj, ctx->current);

	/* A section with no contents cannot be patched or relocated. */
	if (section->type == ZC_SHT_NOBITS) {
		zc_error(ctx->diag, &ctx->loc, "a relocation in the NOBITS section '%s'", section->name);
		return;
	}

	/* Records the fixup with the section and the place it came from. */
	pending = zc_vec_push(&ctx->fixups);
	pending->section = ctx->current;
	pending->fixup = *fixup;
	pending->loc = ctx->loc;

	/* Marks the symbols as used, so that undefined ones become external references. */
	if (fixup->expr.symbol != 0) {
		symbol = zc_vec_at(&ctx->symbols, fixup->expr.symbol - 1);
		symbol->referenced = 1;

		/* A target that names the label itself in a relocation needs it in the symbol table. */
		if ((fixup->flags & AS_FIXUP_KEEP_SYMBOL) != 0)
			symbol->keep = 1;

		/* An offset from the label, or a difference, may end as the addend of the relocation. */
		if (fixup->expr.value != 0 || fixup->expr.minus_symbol != 0)
			symbol->offset_used = 1;
	}
	if (fixup->expr.minus_symbol != 0) {
		symbol = zc_vec_at(&ctx->symbols, fixup->expr.minus_symbol - 1);
		symbol->referenced = 1;
	}
}

/*
 * Zc_obj section index.
 */
uint32_t
as_current_section(
	const struct as_ctx *ctx)
{
	/* The section the next bytes go to. */
	return ctx->current;
}

/*
 * Tells whether this relax item is written in its short form in this pass.
 */
int
as_relax_item(
	struct as_ctx *ctx,
	const struct as_relax_request *request)
{
	struct as_relax_state *state;
	struct as_relax_item_state *item;
	struct as_relax_seen *seen;
	size_t index;
	int pass_failed;

	/* Only a CPU that said may_relax is assembled in passes, and only then are there decisions to ask. */
	state = ctx->relax;
	if (state == NULL)
		zc_internal_error(__FILE__, __LINE__, "relax item in a target without may_relax");

	/* A statement that failed asked for no items, so the items after the first error of the pass may be numbered one off: remembers where it was.  Those items are written long in this pass: the object is not kept, and a long form never says that it does not reach, so the error is not followed by one for every later branch. */
	pass_failed = (ctx->diag->error_count != ctx->errors_before);
	if (pass_failed && !ctx->relax_error_seen) {
		ctx->relax_error_seen = 1;
		ctx->relax_error_cursor = ctx->relax_cursor;
	}

	/* The instruction's length is the layout's to decide, which a distance across it depends on. */
	as_note_varying(ctx);

	/* Remembers the question for the check at the end of the pass, when the labels have their places. */
	seen = zc_vec_push(&ctx->relax_seen);
	seen->request = *request;
	seen->section = ctx->current;
	seen->start = as_offset(ctx);
	seen->loc = ctx->loc;

	/* The items are numbered in the order they are asked, which is the order of the text in every pass. */
	index = ctx->relax_cursor;
	ctx->relax_cursor++;

	/* An item of an earlier pass keeps its answer, and a long one is never short again. */
	if (index < state->items.count) {
		item = zc_vec_at(&state->items, index);
		if (item->kind != request->kind) {
			if (!state->had_errors && !pass_failed)
				zc_internal_error(__FILE__, __LINE__, "the kind of a relax item changed between passes");
			item->kind = request->kind;
		}
		if (item->long_form || pass_failed)
			return 0;
		return 1;
	}

	/* The first pass meets every item for the first time, and a pass that failed may have met more than before: each new item starts short. */
	if (!state->items_known || state->had_errors || pass_failed) {
		item = zc_vec_push(&state->items);
		item->kind = request->kind;
		item->long_form = 0;
		if (pass_failed)
			return 0;
		return 1;
	}

	/* A later pass met more items than the first: the text did not assemble the same way twice. */
	zc_internal_error(__FILE__, __LINE__, "the number of relax items changed between passes");
	return 1;
}

/*
 * Notes an item of the current section whose length the layout may decide.
 */
void
as_note_varying(
	struct as_ctx *ctx)
{
	size_t *count;

	/* A section met for the first time starts with none. */
	while (ctx->varying.count <= (size_t)ctx->current) {
		count = zc_vec_push(&ctx->varying);
		*count = 0;
	}

	/* One more item of this section. */
	count = zc_vec_at(&ctx->varying, ctx->current);
	(*count)++;
}

/*
 * Returns how many items of varying length section has had so far.
 */
size_t
as_varying_count(
	const struct as_ctx *ctx,
	uint32_t section)
{
	const size_t *count;

	/* A section that was never noted has had none. */
	if ((size_t)section >= ctx->varying.count)
		return 0;

	/* Succeeded: the count of the section. */
	count = zc_vec_at(&ctx->varying, section);
	return *count;
}

/*
 * Target state such as riscv64 rvc/relax.
 */
void
as_set_flag(
	struct as_ctx *ctx,
	unsigned flag,
	int value)
{
	/* The flag is a bit mask: setting adds its bits, clearing removes them. */
	if (value)
		ctx->flags |= flag;
	else
		ctx->flags &= ~flag;
}

/*
 * Returns a target flag set with as_set_flag: 1 or 0.
 */
int
as_get_flag(
	const struct as_ctx *ctx,
	unsigned flag)
{
	/* A flag is set when any of its bits is. */
	if ((ctx->flags & flag) != 0)
		return 1;

	return 0;
}

/*
 * Target integer state, slot < AS_TARGET_STATE_SLOTS; 0 initially.
 */
int64_t
as_get_state(
	const struct as_ctx *ctx,
	unsigned slot)
{
	/* A slot outside the table is a bug of the target. */
	if (slot >= AS_TARGET_STATE_SLOTS)
		zc_internal_error(__FILE__, __LINE__, "target state slot out of range");

	/* Succeeded: the value of the slot. */
	return ctx->target_state[slot];
}

/*
 * Sets a target integer state slot (slot < AS_TARGET_STATE_SLOTS).
 */
void
as_set_state(
	struct as_ctx *ctx,
	unsigned slot,
	int64_t value)
{
	/* A slot outside the table is a bug of the target. */
	if (slot >= AS_TARGET_STATE_SLOTS)
		zc_internal_error(__FILE__, __LINE__, "target state slot out of range");

	/* Stores the value for the next statement. */
	ctx->target_state[slot] = value;
}

/* Initializes the assembler state with the default sections. */
static void
as_ctx_init(
	struct as_ctx *ctx,
	const struct zc_target *target,
	const struct as_target_ops *ops,
	unsigned text_flags,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	uint32_t text_section;

	/* Starts with everything empty: no symbols, fixups, flags or state. */
	memset(ctx, 0, sizeof(*ctx));
	ctx->target = target;
	ctx->ops = ops;
	ctx->obj = obj;
	ctx->diag = diag;
	ctx->text_flags = text_flags;
	zc_intern_init(&ctx->names);
	zc_vec_init(&ctx->symbols, sizeof(struct as_symbol));
	zc_hash_init(&ctx->symbol_index);
	zc_vec_init(&ctx->numeric_labels, sizeof(struct as_numeric_label));
	zc_vec_init(&ctx->fixups, sizeof(struct as_pending_fixup));
	zc_vec_init(&ctx->relax_seen, sizeof(struct as_relax_seen));
	zc_vec_init(&ctx->varying, sizeof(size_t));
	zc_vec_init(&ctx->literals, sizeof(struct as_literal));
	zc_vec_init(&ctx->code_maps, sizeof(struct as_code_map));
	zc_vec_init(&ctx->code_map_state, sizeof(int));
	as_macro_init(ctx);

	/* The object carries the target's header flags. */
	obj->elf_flags = target->elf_flags;

	/* Makes the three usual sections first, so that their order is the same for every source; .text may hold code written as data, so it is aligned for instructions from the start. */
	text_section = zc_obj_add_section(obj, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, as_instruction_alignment(ctx), 0);
	zc_obj_add_section(obj, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0);
	zc_obj_add_section(obj, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 1, 0);

	/* Starts in the text section, with nothing before it for .previous. */
	ctx->current = text_section;
	ctx->previous = text_section;
}

/* Assembles one source with the given operation table and the directories .incbin searches. */
static int
as_assemble_run(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	const struct as_target_ops *ops,
	const char *const *include_dirs,
	size_t include_dir_count,
	unsigned text_flags,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	struct as_relax_state relax;
	struct zc_obj scratch;
	struct zc_diag muted;
	size_t passes;
	int finished;
	int status;

	/* A CPU whose instructions have one length, and a text that keeps every branch near, are assembled in one pass, straight into the object. */
	if (!ops->may_relax || (text_flags & AS_TEXT_NEAR_BRANCHES) != 0) {
		status = as_run_pass(source_name, text, length, target, ops, include_dirs, include_dir_count, text_flags, obj, diag, NULL, NULL, NULL);
		if (status != 0)
			return -1;
		return 0;
	}

	/* Any other CPU is assembled in trial passes with every relax item short, each into a scratch object with a muted sink, until the choices stop changing. */
	memset(&relax, 0, sizeof(relax));
	zc_vec_init(&relax.items, sizeof(struct as_relax_item_state));
	passes = 0;
	while (1) {
		passes++;
		zc_obj_init(&scratch, target);
		zc_diag_init(&muted, diag->program, diag->stream);
		muted.muted = 1;
		muted.warnings_are_errors = diag->warnings_are_errors;
		muted.warnings_suppressed = diag->warnings_suppressed;
		relax.changed = 0;
		finished = 0;
		status = as_run_pass(source_name, text, length, target, ops, include_dirs, include_dir_count, text_flags, &scratch, &muted, &relax, diag, &finished);

		/* A trial that changed nothing and said nothing was finished as the real pass: its object is the answer. */
		if (finished) {
			zc_vec_free(&relax.items);
			zc_obj_free(obj);
			*obj = scratch;
			if (status != 0)
				return -1;
			return 0;
		}
		zc_obj_free(&scratch);

		/* The choices that stood still are the answer. */
		if (!relax.changed)
			break;

		/* Every pass that changes something makes an item long for good, so the passes cannot go on beyond the items. */
		if (passes >= relax.items.count + 2)
			zc_internal_error(__FILE__, __LINE__, "the relax passes do not settle");
	}

	/* The trial said something, so the real pass runs again to say it: it writes the object and the messages. */
	status = as_run_pass(source_name, text, length, target, ops, include_dirs, include_dir_count, text_flags, obj, diag, &relax, NULL, NULL);
	zc_vec_free(&relax.items);
	if (status != 0)
		return -1;

	/* Succeeded: the object is complete. */
	return 0;
}

/*
 * Assembles the source once.  Without finished the pass is the real one: it
 * resolves the fixups and writes the symbols and relocations.  With finished
 * it is a trial: it asks its relax items whether their short forms reach, and
 * when none changed and diag counted no error or warning, it is finished as
 * the real pass with finish_diag and *finished is set to 1.
 */
static int
as_run_pass(
	const char *source_name,
	const char *text,
	size_t length,
	const struct zc_target *target,
	const struct as_target_ops *ops,
	const char *const *include_dirs,
	size_t include_dir_count,
	unsigned text_flags,
	struct zc_obj *obj,
	struct zc_diag *diag,
	struct as_relax_state *relax,
	struct zc_diag *finish_diag,
	int *finished)
{
	struct as_ctx ctx;
	unsigned long errors_before;
	unsigned long warnings_before;

	errors_before = diag->error_count;
	warnings_before = diag->warning_count;

	/* Prepares the assembler state with the default sections. */
	as_ctx_init(&ctx, target, ops, text_flags, obj, diag);

	/* Lends the state the directories .incbin searches, for this assembly only, and the choices of the earlier passes. */
	ctx.include_dirs = include_dirs;
	ctx.include_dir_count = include_dir_count;
	ctx.relax = relax;
	ctx.errors_before = errors_before;

	/* Assembles every line of the source. */
	as_process_text(&ctx, source_name, text, length);

	/* Writes the literal pool words that no directive wrote, at the end of their sections. */
	as_literal_flush_all(&ctx);

	/* Reports a block that the source left open. */
	as_macro_finish(&ctx);

	/* Warns that a .pushsection was never popped. */
	if (ctx.section_depth != 0)
		zc_warning(diag, &ctx.loc, "unbalanced .pushsection");

	/* Resolves the fixups and writes the symbols and relocations. */
	if (finished == NULL) {
		as_finish(&ctx);
		as_ctx_free(&ctx);
		if (diag->error_count != errors_before)
			return -1;
		return 0;
	}

	/* Ends the trial; one that settled the choices quietly made the same text the real pass would, so it becomes the real pass. */
	as_relax_check(&ctx);
	if (!relax->changed &&
	    !ctx.print_seen &&
	    diag->error_count == errors_before &&
	    diag->warning_count == warnings_before) {
		ctx.diag = finish_diag;
		errors_before = finish_diag->error_count;
		as_finish(&ctx);
		as_ctx_free(&ctx);
		*finished = 1;
		if (finish_diag->error_count != errors_before)
			return -1;
		return 0;
	}

	/* Releases the state; the object stays. */
	as_ctx_free(&ctx);

	/* Reports that some error was diagnosed on the way. */
	if (diag->error_count != errors_before)
		return -1;

	/* Succeeded: the pass is complete. */
	return 0;
}

/* Frees the assembler state (not the object) */
static void
as_ctx_free(
	struct as_ctx *ctx)
{
	struct as_numeric_label *label;
	size_t index;

	/* Frees the instance lists of the numeric labels, then their table. */
	for (index = 0;
	     index < ctx->numeric_labels.count;
	     index++) {
		label = zc_vec_at(&ctx->numeric_labels, index);
		zc_vec_free(&label->instances);
	}
	zc_vec_free(&ctx->numeric_labels);

	/* Frees the symbol table, the fixup list and the names. */
	zc_vec_free(&ctx->symbols);
	zc_hash_free(&ctx->symbol_index);
	zc_vec_free(&ctx->fixups);
	zc_vec_free(&ctx->relax_seen);
	zc_vec_free(&ctx->varying);
	zc_vec_free(&ctx->literals);
	zc_vec_free(&ctx->code_maps);
	zc_vec_free(&ctx->code_map_state);
	as_macro_free_all(ctx);
	zc_intern_free(&ctx->names);

	/* Frees the table of section symbols, which may not have been made. */
	free(ctx->section_symbols);
	ctx->section_symbols = NULL;
}

/* Assembles the text of an included source file in the current assembly state. */
int
as_include_text(
	struct as_ctx *ctx,
	const char *source_name,
	const char *text,
	size_t length)
{
	int status;

	/* Processes every line of the included text under source_name. */
	status = as_process_text(ctx, source_name, text, length);
	return status;
}

/* Processes the source line by line. */
static int
as_process_text(
	struct as_ctx *ctx,
	const char *source_name,
	const char *text,
	size_t length)
{
	char *copy;
	unsigned long line_number;
	unsigned long joined;
	size_t start;
	size_t end;
	size_t line_length;
	size_t stripped;
	int is_marker;
	int failed;
	int status;

	/* Names the source in messages, starting at its first line. */
	if (source_name == NULL)
		source_name = "";
	ctx->loc.file = zc_intern_text(&ctx->names, source_name, strlen(source_name));
	ctx->loc.line = 1;
	ctx->loc.column = 0;

	/* Reads a copy, whose C comments are blanked line by line; the byte after it holds nothing. */
	copy = zc_xmalloc(length + 1);
	memcpy(copy, text, length);

	/* Handles each line: markers move the position, others are statements. */
	line_number = 1;
	failed = 0;
	start = 0;
	while (start < length) {
		/* Finds the end of the line, and drops the carriage return of a CR LF pair. */
		end = start;
		while (end < length && copy[end] != '\n')
			end++;
		line_length = end - start;
		if (line_length > 0 && copy[start + line_length - 1] == '\r')
			line_length--;

		/* A line marker sets the position of the lines after it. */
		ctx->loc.line = line_number;
		is_marker = as_line_marker(ctx, copy + start, line_length);
		if (is_marker) {
			line_number = ctx->loc.line;
		} else {
			/* Any other line is statements after its C comments are blanked, which may join lines to it, and a comment is dropped. */
			status = as_blank_comments(ctx, copy, start, length, &joined);
			if (status != 0)
				failed = 1;
			while (end < length && copy[end] != '\n')
				end++;
			stripped = as_strip_comment(ctx, copy + start, end - start);
			if (stripped > 0 && copy[start + stripped - 1] == '\r')
				stripped--;
			status = as_split_statements(ctx, copy + start, stripped);
			if (status != 0)
				failed = 1;
			line_number += joined + 1;
		}
		start = end + 1;
	}
	free(copy);

	/* Reports that some statement was in error. */
	if (failed)
		return -1;

	/* Succeeded: every statement was assembled. */
	return 0;
}

/* Reads a line marker "# line "file"" and moves the location: 1 when it was one. */
static int
as_line_marker(
	struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	unsigned long number;
	size_t index;
	size_t name_length;
	const char *name;
	char *copy;
	int blank;
	int digit;
	int has_word;
	int different;
	int c;

	index = 0;

	/* The marker is a '#' as the first thing of the line. */
	while (index < length) {
		blank = as_is_blank((unsigned char)line[index]);
		if (!blank)
			break;
		index++;
	}
	if (index >= length || line[index] != '#')
		return 0;
	index++;
	while (index < length) {
		blank = as_is_blank((unsigned char)line[index]);
		if (!blank)
			break;
		index++;
	}

	/* The "#line" form carries the word before the number. */
	has_word = 0;
	if (index + 4 < length) {
		different = memcmp(line + index, "line", 4);
		blank = as_is_blank((unsigned char)line[index + 4]);
		if (different == 0 && blank)
			has_word = 1;
	}
	if (has_word) {
		index += 4;
		while (index < length) {
			blank = as_is_blank((unsigned char)line[index]);
			if (!blank)
				break;
			index++;
		}
	}

	/* The line number is a run of decimal digits. */
	if (index >= length)
		return 0;
	digit = as_is_digit((unsigned char)line[index]);
	if (!digit)
		return 0;
	number = 0;
	while (index < length) {
		c = (unsigned char)line[index];
		digit = as_is_digit(c);
		if (!digit)
			break;
		number = number * 10 + (unsigned long)(c - '0');
		if (number > AS_LINE_MARKER_MAX)
			return 0;
		index++;
	}
	while (index < length) {
		blank = as_is_blank((unsigned char)line[index]);
		if (!blank)
			break;
		index++;
	}

	/* A marker with no file name keeps the file. */
	if (index >= length) {
		ctx->loc.line = number;
		return 1;
	}

	/* Anything else but a quoted file name is an ordinary comment that begins with a number. */
	if (line[index] != '"')
		return 0;

	/* Reads the file name up to the closing quote; backslash escapes a quote or a backslash. */
	index++;
	copy = zc_xmalloc(length - index + 1);
	name_length = 0;
	while (index < length && line[index] != '"') {
		if (line[index] == '\\' && index + 1 < length)
			index++;
		copy[name_length] = line[index];
		name_length++;
		index++;
	}

	/* A file name with no closing quote is not a marker. */
	if (index >= length) {
		free(copy);
		return 0;
	}

	/* Moves the position: the next line is the number, in the named file. */
	name = zc_intern_text(&ctx->names, copy, name_length);
	free(copy);
	ctx->loc.file = name;
	ctx->loc.line = number;

	/* Succeeded: the marker was taken. */
	return 1;
}

/*
 * Turns the C comments of the line at start into blanks, the new-lines inside them too, so that a comment over several
 * lines makes one line of them: 0 with the number of lines joined to the first in *joined, or -1 after a diagnostic
 * for a comment that never ends, which takes the rest of the length bytes of text.
 */
static int
as_blank_comments(
	struct as_ctx *ctx,
	char *text,
	size_t start,
	size_t length,
	unsigned long *joined)
{
	size_t end;
	size_t index;
	int is_closed;

	/* Takes one comment at a time, from the start of the line again, since the blanks change what may follow. */
	*joined = 0;
	while (1) {
		/* Finds what ends the statements of the line: its end, a line comment or a C comment. */
		end = start;
		while (end < length && text[end] != '\n')
			end++;
		index = start + as_strip_comment(ctx, text + start, end - start);
		if (index + 1 >= end || text[index] != '/' || text[index + 1] != '*')
			return 0;

		/* Finds the end of the comment, or the end of the text when it has none. */
		end = index + 2;
		while (end + 1 < length && (text[end] != '*' || text[end + 1] != '/'))
			end++;
		is_closed = (end + 1 < length);
		end = is_closed ? end + 2 : length;

		/* Makes blanks of it, counting its new-lines. */
		for (; index < end; index++) {
			if (text[index] == '\n')
				(*joined)++;
			text[index] = ' ';
		}

		/* A comment that never ends has no text after it. */
		if (!is_closed) {
			zc_error(ctx->diag, &ctx->loc, "unterminated comment");
			return -1;
		}
	}
}

/*
 * Returns the length of a line without its comment, outside strings; a C comment ends the line too, at its first
 * character, until as_blank_comments has made blanks of it.
 *
 * On x86_64 and i386 a '/', and so "//" too, is a comment where a statement may
 * begin: at the start of the line, after a ';' and after the ':' of a label.
 * A label is one word, so the ':' in "note http://x", the argument of a macro,
 * begins no statement.
 * Anywhere else it is the division of an expression.
 */
static size_t
as_strip_comment(
	const struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	const char *comment;
	size_t comment_length;
	size_t index;
	int in_string;
	int at_start;
	int at_statement;
	int only_labels;
	int after_word;
	int is_arm64;
	int is_x86;
	int hash_starts_comment;
	int different;
	int c;
	int next_c;

	comment = ctx->ops->comment_chars;
	comment_length = 0;
	if (comment != NULL)
		comment_length = strlen(comment);
	is_arm64 = (ctx->target->arch == ZC_ARCH_ARM64);
	is_x86 = (ctx->target->arch == ZC_ARCH_X86_64 || ctx->target->arch == ZC_ARCH_I386);

	/* A '#' that begins the line is a comment on arm64 and m68k, whose comment character is not '#'. */
	hash_starts_comment = (is_arm64 || ctx->target->arch == ZC_ARCH_M68K);

	/* Scans for the first comment character that is not inside a string, following where a statement may begin. */
	in_string = 0;
	at_start = 1;
	at_statement = 1;
	only_labels = 1;
	after_word = 0;
	for (index = 0;
	     index < length;
	     index++) {
		c = (unsigned char)line[index];

		/* Inside a string only the closing quote matters, and a backslash hides the next character. */
		if (in_string) {
			if (c == '\\')
				index++;
			else if (c == '"')
				in_string = 0;
			continue;
		}

		/* Blank space does not end the start of the line, but it ends a word of the statement. */
		if (c == ' ' || c == '\t') {
			if (!at_statement)
				after_word = 1;
			continue;
		}

		/* A quote opens a string. */
		if (c == '"') {
			in_string = 1;
			at_start = 0;
			at_statement = 0;
			only_labels = 0;
			continue;
		}

		/* The CPU's own comment characters start a comment. */
		if (comment_length > 0 && length - index >= comment_length) {
			different = memcmp(line + index, comment, comment_length);
			if (different == 0)
				return index;
		}

		/* Every CPU has the C comment. */
		next_c = 0;
		if (index + 1 < length)
			next_c = (unsigned char)line[index + 1];
		if (c == '/' && next_c == '*')
			return index;

		/* arm64 also accepts "//". */
		if (is_arm64 &&
		    c == '/' &&
		    next_c == '/')
			return index;

		/* x86_64 and i386 accept '/' in place of a statement. */
		if (is_x86 &&
		    c == '/' &&
		    at_statement)
			return index;

		/* A '#' that begins the line is a comment (elsewhere '#' marks an immediate). */
		if (hash_starts_comment && c == '#' && at_start)
			return index;
		at_start = 0;

		/* A statement may begin after a ';', and after a ':' with nothing but labels before it. */
		if (c == ';') {
			at_statement = 1;
			only_labels = 1;
			after_word = 0;
			continue;
		}
		if (c == ':' && only_labels) {
			at_statement = 1;
			after_word = 0;
			continue;
		}

		/* A second word, or a character that no label has, means that this is not a label. */
		at_statement = 0;
		if (after_word)
			only_labels = 0;
		if (only_labels)
			only_labels = as_label_char(c);
	}

	/* Succeeded: the line has no comment. */
	return length;
}

/* Tells whether a character can be part of the name or the number of a label: 1 or 0. */
static int
as_label_char(
	int c)
{
	/* The letters, and the bytes of a name written in UTF-8. */
	if (c >= 'a' && c <= 'z')
		return 1;
	if (c >= 'A' && c <= 'Z')
		return 1;
	if (c >= 0x80)
		return 1;

	/* The digits, and the other characters of a name. */
	if (c >= '0' && c <= '9')
		return 1;
	if (c == '_' ||
	    c == '.' ||
	    c == '$')
		return 1;

	/* No label has any other character. */
	return 0;
}

/* Splits a line at ';' outside strings and processes each statement. */
int
as_split_statements(
	struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	size_t start;
	size_t index;
	int in_string;
	int failed;
	int status;
	int c;

	/* Cuts the line at every ';' that is not inside a string. */
	failed = 0;
	in_string = 0;
	start = 0;
	for (index = 0;
	     index < length;
	     index++) {
		/* Inside a string a ';' is text, and a backslash hides the next character. */
		c = (unsigned char)line[index];
		if (in_string) {
			if (c == '\\')
				index++;
			else if (c == '"')
				in_string = 0;
			continue;
		}
		if (c == '"') {
			in_string = 1;
			continue;
		}

		/* A ';' ends the statement before it. */
		if (c == ';') {
			status = as_statement(ctx, line + start, index - start);
			if (status != 0)
				failed = 1;
			start = index + 1;
		}
	}

	/* The end of the line ends the last statement. */
	status = as_statement(ctx, line + start, length - start);
	if (status != 0)
		failed = 1;

	/* Reports that some statement was in error. */
	if (failed)
		return -1;

	/* Succeeded: every statement of the line was assembled. */
	return 0;
}

/* Processes one statement: labels, then an assignment, a directive or an instruction. */
static int
as_statement(
	struct as_ctx *ctx,
	const char *text,
	size_t length)
{
	struct as_lexer lex;
	struct as_token token;
	char *name;
	int equals;
	int at_end;
	int macro_status;
	int different;
	int status;

	/*
	 * A statement inside a block being recorded is part of its body, and is
	 * not read: the body may hold \name and other text the lexer refuses.
	 */
	status = as_macro_record(ctx, text, length);
	if (status < 0)
		return -1;
	if (status > 0)
		return 0;

	/* A statement that an .if made false is not read either, except for the conditional directives. */
	status = as_cond_skip(ctx, text, length);
	if (status < 0)
		return -1;
	if (status > 0)
		return 0;

	as_lex_init(&lex, text, length, &ctx->loc, ctx->diag);

	/* Defines the labels that begin the statement. */
	status = as_labels(ctx, &lex);
	if (status != 0) {
		as_lex_free(&lex);
		return -1;
	}

	/* Reads the first word after the labels. */
	status = as_lex_next(&lex, &token);
	if (status != 0) {
		as_lex_free(&lex);
		return -1;
	}

	/* A statement of labels only is done. */
	if (token.kind == AS_TOK_END) {
		as_lex_free(&lex);
		return 0;
	}

	/* The first word is a directive or a mnemonic; anything else cannot begin a statement. */
	if (token.kind != AS_TOK_NAME) {
		zc_error(ctx->diag, &ctx->loc, "expected a directive or an instruction");
		as_lex_free(&lex);
		return -1;
	}

	/* "name = expression" assigns a value to the name. */
	equals = as_next_is_assignment(&lex);
	macro_status = 0;
	if (!equals) {
		/* A macro of that name is expanded before a directive or a mnemonic is considered. */
		macro_status = as_macro_call(ctx, token.text, token.length, lex.text + lex.position, lex.length - lex.position);
	}
	if (equals) {
		as_lex_accept(&lex, '=');
		status = as_assignment(ctx, &token, &lex);
	} else if (macro_status != 0) {
		/* The call took the rest of the statement as its arguments. */
		status = macro_status;
		lex.position = lex.length;
		lex.has_peeked = 0;
	} else if (token.text[0] == '.' && token.length > 1) {
		/* A name that begins with '.' is a directive: the block directives, the target's, then the core's. */
		name = zc_xstrndup(token.text + 1, token.length - 1);
		status = as_macro_directive(ctx, name, lex.text + lex.position, lex.length - lex.position);
		if (status != 0) {
			/* A block directive took the rest of the statement as its operands. */
			lex.position = lex.length;
			lex.has_peeked = 0;
		}
		if (status == 0 && ctx->ops->directive != NULL) {
			status = ctx->ops->directive(ctx, name, &lex);

			/* .inst writes instructions given as numbers. */
			different = strcmp(name, "inst");
			if (status > 0 && different == 0)
				as_align_for_instructions(ctx);
		}
		if (status == 0)
			status = as_directive(ctx, name, &lex);
		free(name);
	} else {
		/* Any other name is the mnemonic of an instruction, which the target encodes. */
		name = zc_xstrndup(token.text, token.length);
		as_check_instruction_place(ctx);
		ctx->writing_code = 1;
		status = ctx->ops->instruction(ctx, name, &lex);
		ctx->writing_code = 0;
		free(name);
		if (status == 0)
			as_align_for_instructions(ctx);
	}

	/* A statement that failed was reported where it failed. */
	if (status < 0) {
		as_lex_free(&lex);
		return -1;
	}

	/* Anything left after a complete statement is a mistake. */
	at_end = as_lex_at_end(&lex);
	if (!at_end) {
		zc_error(ctx->diag, &ctx->loc, "junk at the end of the statement");
		as_lex_free(&lex);
		return -1;
	}

	/* Succeeded: the statement was assembled. */
	as_lex_free(&lex);
	return 0;
}

/* Returns the alignment in bytes that the CPU needs for its instructions. */
static uint64_t
as_instruction_alignment(
	const struct as_ctx *ctx)
{
	/* The smallest instruction of each CPU: riscv64 has the compressed ones unless the architecture leaves them out, and an x86 instruction may begin anywhere. */
	switch (ctx->target->arch) {
	case ZC_ARCH_ARM64:
	case ZC_ARCH_PPC32:
	case ZC_ARCH_PPC64:
		return 4;

	case ZC_ARCH_RISCV64:
		/* Without the compressed instructions every instruction is four bytes. */
		if ((ctx->text_flags & AS_TEXT_NO_COMPRESSED) != 0)
			return 4;
		return 2;

	case ZC_ARCH_M68K:
		return 2;

	default:
		return 1;
	}
}

/* Tells whether the object of the target marks where instructions and data begin in its code: 1 or 0. */
static int
as_marks_code(
	const struct as_ctx *ctx)
{
	/* The mapping symbols of the RISC-V psABI. */
	if (ctx->target->arch == ZC_ARCH_RISCV64)
		return 1;

	/* The other targets' objects carry none. */
	return 0;
}

/*
 * Records a mapping symbol before the bytes about to be written to an
 * executable section, when they are the first of the section or change from
 * instructions to data or back.
 *
 * Values referenced: [RVPSABI] "Mapping Symbol": $x begins a region of
 * instructions, $d a region of data.
 */
static void
as_note_code_map(
	struct as_ctx *ctx,
	const struct zc_obj_section *section)
{
	struct as_code_map *map;
	int *state;
	int kind;
	int marks;

	/* Only the code of a section of a target that marks it. */
	marks = as_marks_code(ctx);
	if (marks == 0)
		return;
	if (section->type != ZC_SHT_PROGBITS || (section->flags & ZC_SHF_EXECINSTR) == 0)
		return;

	/* The state of a section that has not been written yet is nothing. */
	while (ctx->code_map_state.count <= (size_t)ctx->current) {
		state = zc_vec_push(&ctx->code_map_state);
		*state = 0;
	}
	state = zc_vec_at(&ctx->code_map_state, ctx->current);

	/* Instructions are 1, data 2; the same kind as before needs no mark. */
	kind = 2;
	if (ctx->writing_code != 0)
		kind = 1;
	if (*state == kind)
		return;
	*state = kind;

	/* Notes where the new region begins. */
	map = zc_vec_push(&ctx->code_maps);
	map->section = ctx->current;
	map->offset = section->data.length;
	map->is_code = 0;
	if (kind == 1)
		map->is_code = 1;
}

/*
 * Aligns the current section, which holds an instruction, for the
 * instructions of the CPU, so that the linker cannot place it at an address
 * where they do not run.
 */
static void
as_align_for_instructions(
	struct as_ctx *ctx)
{
	struct zc_obj_section *section;
	uint64_t alignment;

	/* A directive may have asked for more already. */
	section = zc_obj_section_at(ctx->obj, ctx->current);
	alignment = as_instruction_alignment(ctx);
	if (section->align < alignment)
		section->align = alignment;
}

/*
 * Refuses an instruction about to be written off its required alignment
 * boundary (4 bytes on arm64 and on riscv64 without compressed instructions;
 * 2 bytes on riscv64 with compressed instructions).  Only data leaves such a
 * place, so on targets with code mapping state the error is reported at the
 * first instruction after it and not at those that follow.
 */
static void
as_check_instruction_place(
	struct as_ctx *ctx)
{
	const int *state;
	uint64_t alignment;
	uint64_t offset;

	/* Checks arm64 (4 bytes) and riscv64 (2 bytes with compressed instructions, 4 without) when using the real target ops. */
	if (ctx->target->arch != ZC_ARCH_ARM64 && ctx->target->arch != ZC_ARCH_RISCV64)
		return;
	if (ctx->ops != as_target_ops_for(ctx->target->arch))
		return;

	/* An instruction must begin on a multiple of the architecture's instruction alignment. */
	alignment = as_instruction_alignment(ctx);
	offset = as_offset(ctx);
	if (offset % alignment == 0)
		return;

	/* After another instruction of the section (state 1) the error has been reported. */
	if (ctx->code_map_state.count > (size_t)ctx->current) {
		state = zc_vec_at(&ctx->code_map_state, ctx->current);
		if (*state == 1)
			return;
	}

	/* Preserves the riscv64 no-compressed diagnostic and reports misaligned instructions cleanly. */
	if (ctx->target->arch == ZC_ARCH_RISCV64 && (ctx->text_flags & AS_TEXT_NO_COMPRESSED) != 0)
		zc_error(ctx->diag, &ctx->loc, "an instruction must begin on a multiple of four bytes, since the CPU does not run compressed instructions");
	else
		zc_error(ctx->diag, &ctx->loc, "instruction at offset 0x%lx is not aligned to %lu bytes", (unsigned long)offset, (unsigned long)alignment);
}

/* Defines the labels at the start of a statement. */
static int
as_labels(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	struct as_token token;
	struct as_token colon;
	size_t saved;
	uint32_t id;
	size_t index;
	int status;
	int all_digits;
	int is_label;

	/* Takes labels one at a time: a name or a decimal number followed by ':'. */
	while (1) {
		saved = lex->position;
		status = as_lex_next(lex, &token);
		if (status != 0)
			return -1;

		/* Only a name or a number can be a label. */
		if (token.kind != AS_TOK_NAME && token.kind != AS_TOK_NUMBER) {
			lex->position = saved;
			lex->has_peeked = 0;
			return 0;
		}

		/*
		 * Looks for the colon that makes it a label, without reading a token: what follows a
		 * directive may be text the lexer does not read, such as a floating-point constant.
		 */
		is_label = as_next_is_colon(lex);
		if (!is_label) {
			lex->position = saved;
			lex->has_peeked = 0;
			return 0;
		}
		as_lex_next(lex, &colon);

		/* A number is a numeric label, which can be defined again and again. */
		if (token.kind == AS_TOK_NUMBER) {
			all_digits = 1;
			for (index = 0;
			     index < token.length;
			     index++) {
				if (token.text[index] < '0' || token.text[index] > '9')
					all_digits = 0;
			}
			if (!all_digits) {
				zc_error(ctx->diag, &ctx->loc, "a numeric label is a decimal number");
				return -1;
			}
			status = as_define_numeric_label(ctx, token.number);
			if (status != 0)
				return -1;
			continue;
		}

		/* A lone "." cannot be defined. */
		if (token.length == 1 && token.text[0] == '.') {
			zc_error(ctx->diag, &ctx->loc, "cannot define '.' as a label");
			return -1;
		}

		/* A name is defined at the current location. */
		id = as_symbol_lookup(ctx, token.text, token.length);
		status = as_symbol_define_here(ctx, id);
		if (status != 0)
			return -1;
	}
}

/* Defines the next instance of a numeric label at the current location. */
static int
as_define_numeric_label(
	struct as_ctx *ctx,
	uint64_t number)
{
	struct as_numeric_label *label;
	char name[96];
	size_t index;
	uint32_t instance;
	uint32_t id;
	int status;

	/* Finds the record of the label number, adding it on the first definition. */
	label = NULL;
	for (index = 0;
	     index < ctx->numeric_labels.count;
	     index++) {
		label = zc_vec_at(&ctx->numeric_labels, index);
		if (label->number == number)
			break;
		label = NULL;
	}
	if (label == NULL) {
		label = zc_vec_push(&ctx->numeric_labels);
		label->number = number;
		zc_vec_init(&label->instances, sizeof(uint32_t));
	}

	/* The instance is named from the label number and its place in the sequence, as a reference names it. */
	instance = label->count;
	sprintf(name, ".L%lu$%lu", (unsigned long)number, (unsigned long)instance);
	id = as_symbol_lookup(ctx, name, strlen(name));
	label->count++;

	/* Defines the instance, which may already exist as a forward reference. */
	status = as_symbol_define_here(ctx, id);
	if (status != 0)
		return -1;

	/* Succeeded: the instance is a label here. */
	return 0;
}

/* Tells whether the text after the cursor starts with '=' (not "=="). */
static int
as_next_is_assignment(
	const struct as_lexer *lex)
{
	size_t index;
	int blank;

	/* Skips blanks without reading a token. */
	index = lex->position;
	while (index < lex->length) {
		blank = as_is_blank((unsigned char)lex->text[index]);
		if (!blank)
			break;
		index++;
	}

	/* A '=' as the next character is an assignment. */
	if (index < lex->length && lex->text[index] == '=')
		return 1;

	return 0;
}

/* Tells whether the text after the cursor starts with ':'. */
static int
as_next_is_colon(
	const struct as_lexer *lex)
{
	size_t index;
	int blank;

	/* Skips blanks without reading a token. */
	index = lex->position;
	while (index < lex->length) {
		blank = as_is_blank((unsigned char)lex->text[index]);
		if (!blank)
			break;
		index++;
	}

	/* A ':' as the next character ends a label. */
	if (index < lex->length && lex->text[index] == ':')
		return 1;

	return 0;
}

/* Tells whether c is a space or a tab. */
static int
as_is_blank(
	int c)
{
	/* Spaces and tabs separate the parts of a line. */
	if (c == ' ' || c == '\t')
		return 1;

	return 0;
}

/* Tells whether c is a decimal digit. */
static int
as_is_digit(
	int c)
{
	/* A decimal digit is '0' to '9'. */
	if (c >= '0' && c <= '9')
		return 1;

	return 0;
}

/* Processes "name = expression". */
static int
as_assignment(
	struct as_ctx *ctx,
	const struct as_token *name,
	struct as_lexer *lex)
{
	struct as_expr expr;
	uint32_t id;
	int status;

	/* Reads the value, and makes the symbol it is for. */
	id = as_symbol_lookup(ctx, name->text, name->length);
	status = as_parse_expr(ctx, lex, &expr);
	if (status != 0)
		return -1;

	/* Gives the symbol the value, in place of an earlier one from .set, .equ or =. */
	status = as_symbol_assign(ctx, id, &expr);
	if (status != 0)
		return -1;

	/* Succeeded: the symbol is set. */
	return 0;
}
