/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attribute specifiers of C23: [[ attribute-list ]] sequences.
 *
 * The parser of declarations and statements asks fe_attr_at_start at each
 * place the grammar allows an attribute specifier sequence, reads it with
 * fe_attr_parse_sequence, and passes it to fe_attr_apply with the place it
 * stood at, which checks what each attribute may appertain to and records
 * its effect in a struct fe_attrs.  The seven standard attributes are
 * understood; any other attribute without a prefix warns and is ignored,
 * and an attribute with a prefix is ignored silently.  Uses of a deprecated
 * name warn through fe_attr_note_use.  The GNU __attribute__ lists stay in
 * fe_builtin.c: their syntax and their rules are different.
 */

#include <stddef.h>
#include <string.h>

#include "lib/zc.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

ZC_STUB_STATIC static int parse_one_attribute(struct fe_ctx *ctx, struct fe_attr *attr);
ZC_STUB_STATIC static int skip_balanced_tokens(struct fe_ctx *ctx);
ZC_STUB_STATIC static enum fe_std_attr standard_attr_kind(const char *name, int *is_noreturn_keyword);
ZC_STUB_STATIC static int parse_message_clause(struct fe_ctx *ctx, struct fe_attr *attr);
ZC_STUB_STATIC static int check_place(const struct fe_attr *attr, enum fe_attr_place place);

/*
 * Tells whether an attribute specifier sequence starts at the current token.
 */
int
fe_attr_at_start(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return 0;
}

/*
 * Reads zero or more attribute specifiers [[ attribute-list ]] in a row.
 */
int
fe_attr_parse_sequence(
	struct fe_ctx *ctx,
	struct fe_attr_seq *seq)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(seq);

	ZC_STUB();
	return -1;
}

/*
 * Checks that each attribute of a sequence may appertain to what stands at
 * a place, and records its effect.
 */
int
fe_attr_apply(
	struct fe_ctx *ctx,
	const struct fe_attr_seq *seq,
	enum fe_attr_place place,
	struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(seq);
	ZC_UNUSED_PARAMETER(place);
	ZC_UNUSED_PARAMETER(attrs);

	ZC_STUB();
	return -1;
}

/*
 * Warns about the use of a deprecated name.
 */
void
fe_attr_note_use(
	struct fe_ctx *ctx,
	const struct fe_attrs *attrs,
	const char *name,
	const struct zc_loc *loc)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(attrs);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(loc);

	ZC_STUB();
}

/* Reads one attribute of an attribute list: 1 with attr, 0 for an empty attribute, -1 after a diagnostic. */
ZC_STUB_STATIC static int
parse_one_attribute(
	struct fe_ctx *ctx,
	struct fe_attr *attr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(attr);

	ZC_STUB();
	return -1;
}

/* Skips a parenthesized balanced token sequence, the parentheses included; 0, or -1 after a diagnostic. */
ZC_STUB_STATIC static int
skip_balanced_tokens(
	struct fe_ctx *ctx)
{
	ZC_UNUSED_PARAMETER(ctx);

	ZC_STUB();
	return -1;
}

/* Returns the kind of an attribute name without a prefix, spelled plainly or as __name__. */
ZC_STUB_STATIC static enum fe_std_attr
standard_attr_kind(
	const char *name,
	int *is_noreturn_keyword)
{
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(is_noreturn_keyword);

	ZC_STUB();
	return FE_ATTR_UNKNOWN;
}

/* Reads the ( string-literal ) clause of deprecated or nodiscard into attr; 0, or -1 after a diagnostic. */
ZC_STUB_STATIC static int
parse_message_clause(
	struct fe_ctx *ctx,
	struct fe_attr *attr)
{
	ZC_UNUSED_PARAMETER(ctx);
	ZC_UNUSED_PARAMETER(attr);

	ZC_STUB();
	return -1;
}

/* Tells whether an attribute may appertain to what stands at place: 1 or 0. */
ZC_STUB_STATIC static int
check_place(
	const struct fe_attr *attr,
	enum fe_attr_place place)
{
	ZC_UNUSED_PARAMETER(attr);
	ZC_UNUSED_PARAMETER(place);

	ZC_STUB();
	return 0;
}
