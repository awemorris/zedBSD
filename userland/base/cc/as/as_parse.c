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

ZC_STUB_STATIC static void as_ctx_init(struct as_ctx *ctx, const struct zc_target *target, const struct as_target_ops *ops, struct zc_obj *obj, struct zc_diag *diag);
ZC_STUB_STATIC static void as_ctx_free(struct as_ctx *ctx);
ZC_STUB_STATIC static int as_process_text(struct as_ctx *ctx, const char *source_name, const char *text, size_t length);
ZC_STUB_STATIC static int as_line_marker(struct as_ctx *ctx, const char *line, size_t length);
ZC_STUB_STATIC static size_t as_strip_comment(const struct as_ctx *ctx, const char *line, size_t length);
ZC_STUB_STATIC static int as_split_statements(struct as_ctx *ctx, const char *line, size_t length);
ZC_STUB_STATIC static int as_statement(struct as_ctx *ctx, const char *text, size_t length);
ZC_STUB_STATIC static int as_labels(struct as_ctx *ctx, struct as_lexer *lex);
ZC_STUB_STATIC static int as_assignment(struct as_ctx *ctx, const struct as_token *name, struct as_lexer *lex);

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
	ZC_UNUSED_PARAMETER(source_name);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return -1;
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
	ZC_UNUSED_PARAMETER(source_name);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
	return 0;
}

/*
 * Returns the assembler part of arch, or NULL when the tools have none.
 *
 * Each case is filled in by its target.
 */
const struct as_target_ops *
as_target_ops_for(
	enum zc_arch arch)
{
	/* Picks the assembler part of the CPU. */
	switch (arch) {
	case ZC_ARCH_X86_64:
		ZC_STUB();
		return NULL;

	case ZC_ARCH_ARM64:
		ZC_STUB();
		return NULL;

	case ZC_ARCH_RISCV64:
		ZC_STUB();
		return NULL;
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
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the location of the current statement.
 */
const struct zc_loc *
as_location(
	const struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the target being assembled for.
 */
const struct zc_target *
as_target(
	const struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return NULL;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(bytes);
	ZC_UNUSED_PARAMETER(size);

	ZC_STUB();
}

/*
 * Current section offset.
 */
uint64_t
as_offset(
	const struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Fixup->offset is a section offset.
 */
void
as_add_fixup(
	struct as_ctx *ctx,
	const struct as_fixup *fixup)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(fixup);

	ZC_STUB();
}

/*
 * Zc_obj section index.
 */
uint32_t
as_current_section(
	const struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(flag);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/*
 * Returns a target flag set with as_set_flag: 1 or 0.
 */
int
as_get_flag(
	const struct as_ctx *ctx,
	unsigned flag)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(flag);

	ZC_STUB();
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(slot);

	ZC_STUB();
	return 0;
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
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(slot);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/* Initializes the assembler state with the default sections. */
ZC_STUB_STATIC static void
as_ctx_init(
	struct as_ctx *ctx,
	const struct zc_target *target,
	const struct as_target_ops *ops,
	struct zc_obj *obj,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(ops);
	ZC_UNUSED_PARAMETER(obj);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
}

/* Frees the assembler state (not the object) */
ZC_STUB_STATIC static void
as_ctx_free(
	struct as_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
}

/* Processes the source line by line. */
ZC_STUB_STATIC static int
as_process_text(
	struct as_ctx *ctx,
	const char *source_name,
	const char *text,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(source_name);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Reads a line marker "# line "file"" and moves the location: 1 when it was one. */
ZC_STUB_STATIC static int
as_line_marker(
	struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Returns the length of a line without its comment, outside strings. */
ZC_STUB_STATIC static size_t
as_strip_comment(
	const struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Splits a line at ';' outside strings and processes each statement. */
ZC_STUB_STATIC static int
as_split_statements(
	struct as_ctx *ctx,
	const char *line,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(line);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Processes one statement: labels, then an assignment, a directive or an instruction. */
ZC_STUB_STATIC static int
as_statement(
	struct as_ctx *ctx,
	const char *text,
	size_t length)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(text);
	ZC_UNUSED_PARAMETER(length);

	ZC_STUB();
	return 0;
}

/* Defines the labels at the start of a statement. */
ZC_STUB_STATIC static int
as_labels(
	struct as_ctx *ctx,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}

/* Processes "name = expression". */
ZC_STUB_STATIC static int
as_assignment(
	struct as_ctx *ctx,
	const struct as_token *name,
	struct as_lexer *lex)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(lex);

	ZC_STUB();
	return 0;
}
