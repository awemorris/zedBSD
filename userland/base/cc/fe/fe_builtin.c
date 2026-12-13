/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The builtins and attributes of the extension set: __attribute__ lists,
 * the function-like builtins (byte swaps, infinities and NaNs, alloca,
 * expect, the atomic builtins), and their typing and IR.
 *
 * An __attribute__ list is read where a declaration allows it (among the
 * specifiers, after a declarator, after a tag keyword and after a tag's
 * closing brace) into a struct fe_attrs that the declaration then gives to a
 * symbol or to a tag.  The name of an attribute is looked up with one pair of
 * leading and trailing underscores removed.  Attributes that matter are
 * packed, aligned, weak, visibility, section, used and noreturn; others that
 * only describe a function to a warning pass are read and dropped; an
 * attribute of another compiler is warned about and read past, and the few
 * the compiler cannot honor are errors.  A builtin is typed from the
 * argument list of a call to a name that begins with __builtin_: the
 * infinities and NaNs fold to floating constants, the byte swaps and
 * alloca and expect stay as builtin calls for the IR generator.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * How an attribute name is treated once its underscores are stripped.
 *
 * The first six change the object or the type, the next is read and
 * has no effect on the code, and the last is refused.
 */
enum attribute_kind {
	ATTRIBUTE_PACKED,
	ATTRIBUTE_ALIGNED,
	ATTRIBUTE_WEAK,
	ATTRIBUTE_VISIBILITY,
	ATTRIBUTE_SECTION,
	ATTRIBUTE_USED,
	ATTRIBUTE_NORETURN,
	ATTRIBUTE_IGNORED,
	ATTRIBUTE_UNSUPPORTED
};

/*
 * One name of the attribute table: what the attribute means to the compiler.
 */
struct attribute_entry {
	const char *name;
	enum attribute_kind kind;
};

/*
 * The attributes the front end knows (design table of the extension set).
 *
 * A name that is not here is warned about and read past, so a header that
 * carries an attribute of another compiler still parses.  The table is
 * read-only and lives for the whole run.
 */
static const struct attribute_entry attribute_table[] = {
	{ "packed", ATTRIBUTE_PACKED },
	{ "aligned", ATTRIBUTE_ALIGNED },
	{ "weak", ATTRIBUTE_WEAK },
	{ "visibility", ATTRIBUTE_VISIBILITY },
	{ "section", ATTRIBUTE_SECTION },
	{ "used", ATTRIBUTE_USED },
	{ "noreturn", ATTRIBUTE_NORETURN },
	{ "format", ATTRIBUTE_IGNORED },
	{ "format_arg", ATTRIBUTE_IGNORED },
	{ "nonnull", ATTRIBUTE_IGNORED },
	{ "unused", ATTRIBUTE_IGNORED },
	{ "const", ATTRIBUTE_IGNORED },
	{ "pure", ATTRIBUTE_IGNORED },
	{ "malloc", ATTRIBUTE_IGNORED },
	{ "warn_unused_result", ATTRIBUTE_IGNORED },
	{ "deprecated", ATTRIBUTE_IGNORED },
	{ "always_inline", ATTRIBUTE_IGNORED },
	{ "noinline", ATTRIBUTE_IGNORED },
	{ "cold", ATTRIBUTE_IGNORED },
	{ "hot", ATTRIBUTE_IGNORED },
	{ "returns_twice", ATTRIBUTE_IGNORED },
	{ "sentinel", ATTRIBUTE_IGNORED },
	{ "alias", ATTRIBUTE_UNSUPPORTED },
	{ "constructor", ATTRIBUTE_UNSUPPORTED },
	{ "destructor", ATTRIBUTE_UNSUPPORTED },
	{ "cleanup", ATTRIBUTE_UNSUPPORTED },
	{ "vector_size", ATTRIBUTE_UNSUPPORTED },
	{ "mode", ATTRIBUTE_UNSUPPORTED }
};

/*
 * One visibility the visibility attribute names and the ELF value it stands for.
 */
struct visibility_entry {
	const char *name;
	unsigned value;
};

/*
 * The strings of visibility("...") (the st_other values of the ELF gABI).
 *
 * The table is read-only and lives for the whole run.
 */
static const struct visibility_entry visibility_table[] = {
	{ "default", ZC_STV_DEFAULT },
	{ "hidden", ZC_STV_HIDDEN },
	{ "protected", ZC_STV_PROTECTED },
	{ "internal", ZC_STV_INTERNAL }
};

/*
 * One function-like builtin of the extension set: its name, its number and
 * how many arguments it takes.
 */
struct builtin_entry {
	const char *name;
	enum fe_builtin builtin;
	unsigned argument_count;
};

/*
 * The function-like builtins that are typed here.
 *
 * A name is looked up only when it begins with __builtin_ or is
 * __zcc_complex, the builtin that builds a complex value from its two
 * parts.  The table is read-only and lives for the whole run.
 */
static const struct builtin_entry builtin_table[] = {
	{ "__builtin_bswap16", FE_BUILTIN_BSWAP16, 1 },
	{ "__builtin_bswap32", FE_BUILTIN_BSWAP32, 1 },
	{ "__builtin_bswap64", FE_BUILTIN_BSWAP64, 1 },
	{ "__builtin_inff", FE_BUILTIN_INFF, 0 },
	{ "__builtin_inf", FE_BUILTIN_INF, 0 },
	{ "__builtin_infl", FE_BUILTIN_INFL, 0 },
	{ "__builtin_huge_valf", FE_BUILTIN_HUGE_VALF, 0 },
	{ "__builtin_huge_val", FE_BUILTIN_HUGE_VAL, 0 },
	{ "__builtin_huge_vall", FE_BUILTIN_HUGE_VALL, 0 },
	{ "__builtin_nanf", FE_BUILTIN_NANF, 1 },
	{ "__builtin_nan", FE_BUILTIN_NAN, 1 },
	{ "__builtin_nanl", FE_BUILTIN_NANL, 1 },
	{ "__builtin_alloca", FE_BUILTIN_ALLOCA, 1 },
	{ "__builtin_expect", FE_BUILTIN_EXPECT, 2 },
	{ "__zcc_complex", FE_BUILTIN_COMPLEX, 2 }
};

static const char *attribute_base_name(struct fe_ctx *ctx, const char *spelling, size_t length);
static int parse_attribute_list(struct fe_ctx *ctx, struct fe_attrs *attrs);
static int parse_one_attribute(struct fe_ctx *ctx, struct fe_attrs *attrs);
static int attribute_int_argument(struct fe_ctx *ctx, const char *name, uint64_t *value);
static int attribute_string_argument(struct fe_ctx *ctx, const char *name, const char **value);
static void skip_attribute_arguments(struct fe_ctx *ctx);
static void skip_balanced(struct fe_ctx *ctx, unsigned depth);
static int is_punct_next(struct fe_ctx *ctx, enum fe_punct punct);
static void apply_aligned(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_visibility(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static void apply_section(struct fe_ctx *ctx, const struct zc_loc *loc, const char *name, struct fe_attrs *attrs);
static int is_failed_operand(const struct fe_ctx *ctx, const struct fe_expr *expr);
static int type_arguments(struct fe_ctx *ctx, struct fe_expr *call, int as_values);
static struct fe_expr *convert_integer_argument(struct fe_ctx *ctx, struct fe_expr *call, unsigned index, const struct fe_type *type);
static struct fe_expr *builtin_bswap(struct fe_ctx *ctx, struct fe_expr *call, enum fe_type_kind kind);
static struct fe_expr *float_special(struct fe_ctx *ctx, struct fe_expr *call, enum fe_float_const_type type, int is_nan);
static struct fe_expr *builtin_alloca(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_expect(struct fe_ctx *ctx, struct fe_expr *call);
static struct fe_expr *builtin_complex(struct fe_ctx *ctx, struct fe_expr *call);
static int irgen_complex(struct fe_irgen *gen, const struct fe_expr *call, struct fe_value *value);
static int irgen_bswap(struct fe_irgen *gen, const struct fe_expr *call, unsigned bytes, struct fe_value *value);

/*
 * Reads zero or more __attribute__((...)) lists into attrs: 0, or -1 after a diagnostic.
 *
 * Every list that follows one another is read; the attributes add up in attrs.
 * A mistake in the value of an attribute is reported and the attribute is
 * dropped, and the declaration goes on; only a list that is not written as
 * __attribute__((...)) fails.
 */
int
fe_builtin_parse_attributes(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	int failed;
	int status;

	failed = 0;

	/* Reads one list after another for as long as the next token starts one. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_KEYWORD)
			break;

		if (token->keyword != FE_KW_ATTRIBUTE)
			break;

		status = parse_attribute_list(ctx, attrs);
		if (status != 0)
			failed = 1;
	}

	/* Reports that a list was malformed. */
	if (failed != 0)
		return -1;

	/* Succeeded: every list is read. */
	return 0;
}

/*
 * Applies packed and aligned attributes to a tag.
 *
 * The layout of a tag is computed when its member list is complete, so the
 * attributes must arrive before that; a tag that is complete already keeps
 * its layout.
 */
void
fe_builtin_apply_record_attrs(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* A tag whose layout is fixed cannot change it. */
	if (record->complete != 0)
		return;

	/* A packed tag places its members with no padding. */
	if (attrs->packed != 0)
		record->packed = 1;

	/* An alignment request only raises the alignment of the tag. */
	if (attrs->aligned > record->forced_align)
		record->forced_align = attrs->aligned;
}

/*
 * Applies weak, visibility, section, used, aligned and noreturn attributes to a symbol.
 *
 * The attributes of a later declaration are added to what the symbol has: a
 * weak or used symbol stays so, the larger alignment wins, and the later
 * visibility and section replace the earlier ones.
 */
void
fe_builtin_apply_symbol_attrs(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_attrs *attrs)
{
	ZC_UNUSED_PARAMETER(ctx);

	/* A weak symbol is linked as a weak definition or reference. */
	if (attrs->weak != 0)
		symbol->attrs.weak = 1;

	/* The visibility goes into the symbol's st_other. */
	if (attrs->has_visibility != 0) {
		symbol->attrs.has_visibility = 1;
		symbol->attrs.visibility = attrs->visibility;
	}

	/* The section is where the object or function is placed. */
	if (attrs->section != NULL)
		symbol->attrs.section = attrs->section;

	/* A used symbol is kept even when nothing refers to it. */
	if (attrs->used != 0)
		symbol->attrs.used = 1;

	/* The alignment of an object only grows. */
	if (attrs->aligned > symbol->attrs.aligned)
		symbol->attrs.aligned = attrs->aligned;

	/* A function that does not return is marked for its callers too. */
	if (attrs->noreturn != 0) {
		symbol->attrs.noreturn = 1;
		symbol->is_noreturn = 1;
	}
}

/*
 * FE_BUILTIN_NONE for an ordinary name.
 */
enum fe_builtin
fe_builtin_lookup(
	struct fe_ctx *ctx,
	const char *name)
{
	size_t count;
	size_t index;
	int different;

	ZC_UNUSED_PARAMETER(ctx);

	/* Compares the name with each builtin of the table. */
	count = sizeof(builtin_table) / sizeof(builtin_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(name, builtin_table[index].name);
		if (different == 0)
			return builtin_table[index].builtin;
	}

	/* The name is not a builtin of this compiler. */
	return FE_BUILTIN_NONE;
}

/*
 * Types a FE_E_BUILTIN_CALL.
 *
 * The arguments are typed here, since the call node came from a name that was
 * not declared.  The infinities and NaNs fold into floating constants; the
 * other builtins stay builtin calls with their result type.  A wrong number
 * of arguments or an argument of the wrong kind is an error.
 */
struct fe_expr *
fe_builtin_sema(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	const struct builtin_entry *entry;
	struct fe_expr *node;
	size_t count;
	size_t index;
	int as_values;
	int failed;

	/* Finds what the table says about this builtin. */
	entry = NULL;
	count = sizeof(builtin_table) / sizeof(builtin_table[0]);
	for (index = 0; index < count; index++) {
		if (builtin_table[index].builtin == call->builtin)
			entry = &builtin_table[index];
	}

	/* A builtin the table does not describe cannot be typed. */
	if (entry == NULL) {
		zc_error(ctx->diag, &call->loc, "unsupported builtin '%s'", call->name);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The string of a NaN builtin must stay a literal, so only the other arguments become values. */
	as_values = 1;
	if (call->builtin == FE_BUILTIN_NANF ||
	    call->builtin == FE_BUILTIN_NAN ||
	    call->builtin == FE_BUILTIN_NANL)
		as_values = 0;

	/* Types the arguments, so each mistake in them is reported once. */
	failed = type_arguments(ctx, call, as_values);
	if (failed != 0) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Refuses a call with the wrong number of arguments. */
	if (call->arg_count != entry->argument_count) {
		zc_error(ctx->diag, &call->loc, "'%s' takes %u argument(s), not %u", entry->name, entry->argument_count, call->arg_count);
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Chooses the typing by the builtin. */
	switch (call->builtin) {
	case FE_BUILTIN_BSWAP16:
		node = builtin_bswap(ctx, call, FE_TY_USHORT);
		break;

	case FE_BUILTIN_BSWAP32:
		node = builtin_bswap(ctx, call, FE_TY_UINT);
		break;

	case FE_BUILTIN_BSWAP64:
		node = builtin_bswap(ctx, call, FE_TY_ULONG);
		break;

	case FE_BUILTIN_INFF:
	case FE_BUILTIN_HUGE_VALF:
		node = float_special(ctx, call, FE_FCT_FLOAT, 0);
		break;

	case FE_BUILTIN_INF:
	case FE_BUILTIN_HUGE_VAL:
		node = float_special(ctx, call, FE_FCT_DOUBLE, 0);
		break;

	case FE_BUILTIN_INFL:
	case FE_BUILTIN_HUGE_VALL:
		node = float_special(ctx, call, FE_FCT_LONG_DOUBLE, 0);
		break;

	case FE_BUILTIN_NANF:
		node = float_special(ctx, call, FE_FCT_FLOAT, 1);
		break;

	case FE_BUILTIN_NAN:
		node = float_special(ctx, call, FE_FCT_DOUBLE, 1);
		break;

	case FE_BUILTIN_NANL:
		node = float_special(ctx, call, FE_FCT_LONG_DOUBLE, 1);
		break;

	case FE_BUILTIN_ALLOCA:
		node = builtin_alloca(ctx, call);
		break;

	case FE_BUILTIN_COMPLEX:
		node = builtin_complex(ctx, call);
		break;

	default:
		node = builtin_expect(ctx, call);
		break;
	}

	/* Succeeded: the typed node, or the stand-in of a reported mistake. */
	return node;
}

/*
 * Generates the IR of a builtin call that is typed but not folded.
 *
 * The byte swaps are shifted and masked into place, alloca allocates stack,
 * and expect gives the value of its first argument.
 */
int
fe_builtin_irgen(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value argument;
	struct fe_value discarded;
	struct ir_block *block;
	ir_vreg result;
	int status;

	/* Chooses by the builtin. */
	switch (call->builtin) {
	case FE_BUILTIN_BSWAP16:
		status = irgen_bswap(gen, call, 2, value);
		break;

	case FE_BUILTIN_BSWAP32:
		status = irgen_bswap(gen, call, 4, value);
		break;

	case FE_BUILTIN_BSWAP64:
		status = irgen_bswap(gen, call, 8, value);
		break;

	case FE_BUILTIN_ALLOCA:
		/* The size is a register or a constant; the memory lives to the end of the function. */
		status = fe_irgen_rvalue(gen, call->args[0], &argument);
		if (status != 0)
			return -1;

		if (gen->builder.block == NULL) {
			block = ir_block_new(gen->func);
			ir_builder_set_block(&gen->builder, block);
		}

		result = ir_emit_alloca(&gen->builder, argument.operand, 16);
		memset(value, 0, sizeof(*value));
		value->kind = FE_VALUE_SCALAR;
		value->type = ir_pointer_type(gen->module);
		value->operand = ir_opd_vreg(result);
		status = 0;
		break;

	case FE_BUILTIN_EXPECT:
		/* The expectation is only a hint; the value is the first argument. */
		status = fe_irgen_rvalue(gen, call->args[0], value);
		if (status != 0)
			return -1;

		status = fe_irgen_rvalue(gen, call->args[1], &discarded);
		break;

	case FE_BUILTIN_COMPLEX:
		/* The two parts are stored into a temporary that holds the complex value. */
		status = irgen_complex(gen, call, value);
		break;

	default:
		/* The typing folds the infinities and NaNs, and the atomics wait for their standard. */
		zc_internal_error(__FILE__, __LINE__, "a builtin the code generator does not know");
		status = -1;
		break;
	}

	/* Reports whether the builtin was generated. */
	if (status != 0)
		return -1;

	/* Succeeded: the value of the builtin. */
	return 0;
}

/*
 * Strips one leading and one trailing "__" from a name, so that __packed__ and packed are the same attribute.
 *
 * The result is interned, and so lives as long as the preprocessor.
 */
static const char *
attribute_base_name(
	struct fe_ctx *ctx,
	const char *spelling,
	size_t length)
{
	const char *base;
	int has_prefix;
	int has_suffix;

	/* A name that is too short to hold both underscore pairs and a letter is kept as it is. */
	if (length <= 4)
		return spelling;

	/* Looks for the underscore pair at the start of the name. */
	has_prefix = 0;
	if (spelling[0] == '_' && spelling[1] == '_')
		has_prefix = 1;

	/* Looks for the underscore pair at the end of the name. */
	has_suffix = 0;
	if (spelling[length - 1] == '_' && spelling[length - 2] == '_')
		has_suffix = 1;

	/* Both ends must carry the pair. */
	if (has_prefix == 0 || has_suffix == 0)
		return spelling;

	/* Interns the inside, which the table is searched with. */
	base = pp_intern(ctx->pp, spelling + 2, length - 4);

	/* Succeeded: the name without the underscores. */
	return base;
}

/*
 * Reads one __attribute__((...)) list: 0, or -1 when its punctuation is broken.
 *
 * The caller found the keyword.  A broken list is skipped to its closing
 * parentheses so the declaration around it can still be read.
 */
static int
parse_attribute_list(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	int accepted;
	int status;

	/* Takes the keyword. */
	fe_advance(&ctx->lexer);

	/* The list is written inside two pairs of parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__attribute__");
	if (accepted == 0)
		return -1;

	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "__attribute__(");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Reads the attributes, which are separated by commas. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		/* An empty position between commas, or after the last one, is read over. */
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_COMMA) {
			fe_advance(&ctx->lexer);
			continue;
		}

		/* The first closing parenthesis ends the attributes. */
		if (token->kind == FE_T_PUNCT && token->punct == FE_P_RPAREN)
			break;

		/* One attribute, with its arguments. */
		status = parse_one_attribute(ctx, attrs);
		if (status != 0) {
			skip_balanced(ctx, 2);
			return -1;
		}
	}

	/* The two closing parentheses end the list. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute list");
	if (accepted == 0)
		return -1;

	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute list)");
	if (accepted == 0)
		return -1;

	/* Succeeded: the list is read. */
	return 0;
}

/*
 * Reads one attribute of an __attribute__ list and adds it to attrs: 0, or -1 when no name follows.
 *
 * A wrong argument is reported and the attribute is dropped; the stream is
 * left after the attribute's arguments in every case that returns 0.
 */
static int
parse_one_attribute(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	const struct attribute_entry *entry;
	struct zc_loc loc;
	const char *name;
	size_t count;
	size_t index;
	int different;

	/* An attribute starts with its name, which is a word even when it is also a keyword (const). */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_IDENT && token->kind != FE_T_KEYWORD) {
		zc_error(ctx->diag, &token->loc, "expected an attribute name");
		return -1;
	}

	loc = token->loc;
	name = attribute_base_name(ctx, token->spelling, token->length);
	fe_advance(&ctx->lexer);

	/* Looks the name up in the table. */
	entry = NULL;
	count = sizeof(attribute_table) / sizeof(attribute_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(name, attribute_table[index].name);
		if (different == 0) {
			entry = &attribute_table[index];
			break;
		}
	}

	/* A name of another compiler is warned about and its arguments are read past. */
	if (entry == NULL) {
		zc_warning(ctx->diag, &loc, "unknown attribute '%s' ignored", name);
		skip_attribute_arguments(ctx);
		return 0;
	}

	/* Applies the attribute by what it means. */
	switch (entry->kind) {
	case ATTRIBUTE_PACKED:
		attrs->packed = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_ALIGNED:
		apply_aligned(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_WEAK:
		attrs->weak = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_VISIBILITY:
		apply_visibility(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_SECTION:
		apply_section(ctx, &loc, name, attrs);
		break;

	case ATTRIBUTE_USED:
		attrs->used = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_NORETURN:
		attrs->noreturn = 1;
		skip_attribute_arguments(ctx);
		break;

	case ATTRIBUTE_IGNORED:
		skip_attribute_arguments(ctx);
		break;

	default:
		zc_error(ctx->diag, &loc, "attribute '%s' is not supported", name);
		skip_attribute_arguments(ctx);
		break;
	}

	/* Succeeded: the attribute is read. */
	return 0;
}

/*
 * Reads aligned or aligned(n) and raises attrs->aligned.
 *
 * Without an argument the alignment is the largest one the target uses for
 * any type.  The argument is a power of two.
 */
static void
apply_aligned(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	uint64_t value;
	int has_argument;
	int status;

	/* Without an argument the strictest alignment of the target is meant. */
	has_argument = is_punct_next(ctx, FE_P_LPAREN);
	if (has_argument == 0) {
		/* The strictest alignment only raises what the object has. */
		if (ctx->target->max_align > attrs->aligned)
			attrs->aligned = ctx->target->max_align;

		return;
	}

	/* Reads the alignment, which is an integer constant. */
	status = attribute_int_argument(ctx, name, &value);
	if (status != 0)
		return;

	/* Only a power of two names an alignment. */
	if (value == 0 || (value & (value - 1)) != 0) {
		zc_error(ctx->diag, loc, "requested alignment is not a power of 2");
		return;
	}

	/* The alignment is kept in an unsigned field, and nothing needs one near its limit. */
	if (value > 268435456U) {
		zc_error(ctx->diag, loc, "requested alignment is too large");
		return;
	}

	/* The larger request wins when the attribute is written twice. */
	if (value > attrs->aligned)
		attrs->aligned = (unsigned)value;
}

/*
 * Reads visibility("...") and sets the visibility in attrs.
 */
static void
apply_visibility(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	size_t count;
	size_t index;
	int different;
	int status;

	/* Reads the string that names the visibility. */
	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* Looks the string up among the four ELF visibilities. */
	count = sizeof(visibility_table) / sizeof(visibility_table[0]);
	for (index = 0; index < count; index++) {
		different = strcmp(text, visibility_table[index].name);
		if (different == 0) {
			attrs->has_visibility = 1;
			attrs->visibility = visibility_table[index].value;
			return;
		}
	}

	/* Any other string is not a visibility. */
	zc_error(ctx->diag, loc, "unknown visibility '%s'", text);
}

/*
 * Reads section("name") and sets the section in attrs.
 */
static void
apply_section(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *name,
	struct fe_attrs *attrs)
{
	const char *text;
	int status;

	/* Reads the string that names the section. */
	status = attribute_string_argument(ctx, name, &text);
	if (status != 0)
		return;

	/* An empty name is not a section. */
	if (text[0] == '\0') {
		zc_error(ctx->diag, loc, "the section name is empty");
		return;
	}

	/* The object or function is placed in that section. */
	attrs->section = text;
}

/*
 * Reads "( constant-expression )" after an attribute name: 0 with the value, or -1 after a diagnostic.
 *
 * On -1 the stream is after the argument's closing parenthesis when the
 * parenthesis was there, so the list can go on.
 */
static int
attribute_int_argument(
	struct fe_ctx *ctx,
	const char *name,
	uint64_t *value)
{
	struct fe_expr *expr;
	int accepted;
	int status;

	/* The argument is written in parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, name);
	if (accepted == 0)
		return -1;

	/* Reads the expression and folds it to an integer. */
	expr = fe_parse_assignment(ctx);
	status = fe_const_int(ctx, expr, "an attribute argument", value);
	if (status == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* The closing parenthesis ends the argument. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute argument");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Succeeded: the value is read. */
	return 0;
}

/*
 * Reads "( string-literal )" after an attribute name: 0 with the interned text, or -1 after a diagnostic.
 */
static int
attribute_string_argument(
	struct fe_ctx *ctx,
	const char *name,
	const char **value)
{
	const struct fe_token *token;
	int accepted;

	/* The argument is written in parentheses. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, name);
	if (accepted == 0)
		return -1;

	/* It is one narrow string literal. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_STRING || token->element_size != 1) {
		zc_error(ctx->diag, &token->loc, "attribute '%s' takes a string argument", name);
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Interns the text without its terminating zero. */
	*value = pp_intern(ctx->pp, (const char *)token->bytes, token->element_count - 1);
	fe_advance(&ctx->lexer);

	/* The closing parenthesis ends the argument. */
	accepted = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the attribute argument");
	if (accepted == 0) {
		skip_balanced(ctx, 1);
		return -1;
	}

	/* Succeeded: the text is read. */
	return 0;
}

/*
 * Reads over "( ... )" when the next token opens one: balanced parentheses.
 */
static void
skip_attribute_arguments(
	struct fe_ctx *ctx)
{
	int has_arguments;

	/* An attribute without arguments has nothing to skip. */
	has_arguments = is_punct_next(ctx, FE_P_LPAREN);
	if (has_arguments == 0)
		return;

	/* Takes the opening parenthesis and the text up to its partner. */
	fe_advance(&ctx->lexer);
	skip_balanced(ctx, 1);
}

/*
 * Reads tokens until depth open parentheses have been closed.
 *
 * It stops at the end of the file and, so that a missing parenthesis cannot
 * eat the rest of the file, before a semicolon or a brace.
 */
static void
skip_balanced(
	struct fe_ctx *ctx,
	unsigned depth)
{
	const struct fe_token *token;

	/* Walks forward, counting the parentheses it passes. */
	while (depth > 0) {
		token = fe_peek(&ctx->lexer, 0);

		/* The end of the file ends the walk. */
		if (token->kind == FE_T_EOF)
			return;

		/* Only punctuators open, close or stop the walk. */
		if (token->kind == FE_T_PUNCT) {
			/* A statement or block boundary means the list was never closed. */
			if (token->punct == FE_P_SEMICOLON ||
			    token->punct == FE_P_LBRACE ||
			    token->punct == FE_P_RBRACE)
				return;

			/* A parenthesis changes the depth. */
			if (token->punct == FE_P_LPAREN)
				depth++;
			else if (token->punct == FE_P_RPAREN)
				depth--;
		}

		fe_advance(&ctx->lexer);
	}
}

/*
 * Tells whether the next token is the punctuator: 1 or 0.
 */
static int
is_punct_next(
	struct fe_ctx *ctx,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the current token. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_PUNCT)
		return 0;

	if (token->punct != punct)
		return 0;

	/* The punctuator is next. */
	return 1;
}

/*
 * Tells whether expr is the stand-in node a reported mistake leaves behind: 1 or 0.
 *
 * The node is an integer constant that carries the context in its symbol
 * field, which is how fe_sema_error marks it.
 */
static int
is_failed_operand(
	const struct fe_ctx *ctx,
	const struct fe_expr *expr)
{
	/* Only an integer node carries the mark. */
	if (expr->kind != FE_E_INT)
		return 0;

	if ((const void *)expr->symbol != (const void *)ctx)
		return 0;

	/* The operand is a reported mistake. */
	return 1;
}

/*
 * Types every argument of a builtin call: 0, or -1 when one of them was a reported mistake.
 *
 * With as_values each argument is read as a value (an array or a function
 * becomes a pointer); without, the string literal of a NaN builtin keeps its
 * form.
 */
static int
type_arguments(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	int as_values)
{
	struct fe_expr *typed;
	unsigned index;
	int is_failed;
	int failed;

	failed = 0;

	/* Types the arguments in order, whether or not an earlier one failed. */
	for (index = 0; index < call->arg_count; index++) {
		typed = fe_sema_expr(ctx, call->args[index]);
		is_failed = is_failed_operand(ctx, typed);
		if (is_failed == 0 && as_values != 0)
			typed = fe_sema_rvalue(ctx, typed);

		is_failed = is_failed_operand(ctx, typed);
		if (is_failed != 0)
			failed = 1;

		call->args[index] = typed;
	}

	/* Reports whether any argument is a mistake. */
	if (failed != 0)
		return -1;

	/* Succeeded: every argument is typed. */
	return 0;
}

/*
 * Converts the integer argument number index of a builtin call to type, or reports that it is not an integer: the converted argument, or NULL.
 */
static struct fe_expr *
convert_integer_argument(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	unsigned index,
	const struct fe_type *type)
{
	struct fe_expr *argument;
	struct fe_expr *converted;
	int is_integer;

	/* Only an integer is converted; a pointer or a float is the wrong kind. */
	argument = call->args[index];
	is_integer = fe_type_is_integer(argument->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not an integer", call->name);
		return NULL;
	}

	/* Succeeded: the argument has the wanted type. */
	converted = fe_sema_convert(ctx, argument, type);
	return converted;
}

/*
 * Types __builtin_bswapN: the argument and the result are the unsigned type of that width.
 */
static struct fe_expr *
builtin_bswap(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_type_kind kind)
{
	struct fe_expr *converted;
	struct fe_expr *node;
	const struct fe_type *type;

	/* The argument is converted to the unsigned type that the swap works on. */
	type = ctx->basic[kind];
	converted = convert_integer_argument(ctx, call, 0, type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The swapped value has the same type. */
	call->args[0] = converted;
	call->type = type;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Folds an infinity or NaN builtin to a floating constant of the type.
 *
 * A NaN builtin takes a string literal that says which NaN is wanted; it is
 * required to be a literal and its text is not used, so the result is always
 * the quiet NaN without payload.
 */
static struct fe_expr *
float_special(
	struct fe_ctx *ctx,
	struct fe_expr *call,
	enum fe_float_const_type type,
	int is_nan)
{
	struct fe_expr *node;
	struct fe_expr *argument;
	enum fe_type_kind kind;

	/* A NaN builtin needs the string literal. */
	if (is_nan != 0) {
		/* The argument has to be written as a literal, not computed. */
		argument = call->args[0];
		if (argument->kind != FE_E_STRING) {
			zc_error(ctx->diag, &argument->loc, "the argument of '%s' is not a string literal", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* The constant has the type that the builtin's suffix names. */
	kind = FE_TY_DOUBLE;
	if (type == FE_FCT_FLOAT)
		kind = FE_TY_FLOAT;
	else if (type == FE_FCT_LONG_DOUBLE)
		kind = FE_TY_LDOUBLE;

	/* Builds the constant node at the place of the call. */
	node = fe_expr_new(ctx, FE_E_FLOAT, &call->loc);
	node->type = ctx->basic[kind];
	node->float_type = type;
	node->float_value.kind = ZC_FP_INFINITE;
	if (is_nan != 0)
		node->float_value.kind = ZC_FP_NAN;

	node->float_value.negative = 0;
	node->float_value.exponent = 0;
	node->float_value.significand_high = 0;
	node->float_value.significand_low = 0;

	/* Succeeded: the floating constant. */
	return node;
}

/*
 * Types __builtin_alloca(size): the size is a size_t and the result a void pointer.
 *
 * A function that calls it addresses its frame through a frame pointer, which
 * the function's flag tells the code generator.
 */
static struct fe_expr *
builtin_alloca(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *converted;
	struct fe_expr *node;

	/* The size is converted to size_t. */
	converted = convert_integer_argument(ctx, call, 0, ctx->size_type);
	if (converted == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	call->args[0] = converted;

	/* The memory is untyped, so the result is a pointer to void. */
	call->type = fe_type_pointer(ctx, ctx->basic[FE_TY_VOID]);
	call->is_lvalue = 0;

	/* The function that calls alloca grows its stack by more than its frame. */
	if (ctx->function != NULL)
		ctx->function->calls_alloca = 1;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __builtin_expect(e, c): both arguments are converted to long and the value is e.
 */
static struct fe_expr *
builtin_expect(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *value;
	struct fe_expr *expected;
	struct fe_expr *node;
	const struct fe_type *type;
	int is_scalar;

	/* The value may be any scalar (a pointer test is common). */
	type = ctx->basic[FE_TY_LONG];
	is_scalar = fe_type_is_scalar(call->args[0]->type);
	if (is_scalar == 0) {
		zc_error(ctx->diag, &call->args[0]->loc, "the first argument of '__builtin_expect' is not a scalar");
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* Both arguments become long; the expectation has to be an integer. */
	value = fe_sema_convert(ctx, call->args[0], type);
	expected = convert_integer_argument(ctx, call, 1, type);
	if (expected == NULL) {
		node = fe_sema_error(ctx, &call->loc);
		return node;
	}

	/* The call has the value of its first argument. */
	call->args[0] = value;
	call->args[1] = expected;
	call->type = type;
	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Types __zcc_complex(re, im): the complex number re + im * i.
 *
 * Both arguments are real numbers.  An integer counts as double, and the two
 * parts are converted to the common real type of the two arguments, which
 * the complex type of the result is named after.  The call is a constant
 * expression when both arguments are, which is how the front end writes the
 * imaginary unit of <complex.h>.
 *
 * Values referenced: [C99] 6.2.5 paragraphs 11 to 13, 7.3.1 paragraph 4
 * (the macro I has the value of the imaginary unit).
 */
static struct fe_expr *
builtin_complex(
	struct fe_ctx *ctx,
	struct fe_expr *call)
{
	struct fe_expr *node;
	const struct fe_type *real_type;
	const struct fe_type *imag_type;
	const struct fe_type *part;
	unsigned index;
	int is_valid;
	int is_integer;

	/* Each argument is a real number: an integer or a real floating type. */
	for (index = 0;
	     index < 2;
	     index++) {
		is_valid = fe_type_is_arithmetic(call->args[index]->type);
		if (is_valid == 0) {
			zc_error(ctx->diag, &call->args[index]->loc, "the argument of '%s' is not a real number", call->name);
			node = fe_sema_error(ctx, &call->loc);
			return node;
		}
	}

	/* An integer argument counts as double. */
	real_type = call->args[0]->type;
	is_integer = fe_type_is_integer(real_type);
	if (is_integer != 0)
		real_type = ctx->basic[FE_TY_DOUBLE];

	imag_type = call->args[1]->type;
	is_integer = fe_type_is_integer(imag_type);
	if (is_integer != 0)
		imag_type = ctx->basic[FE_TY_DOUBLE];

	/* The common real type names the complex type of the result. */
	part = fe_type_usual_arith(ctx, real_type, imag_type);
	call->args[0] = fe_sema_convert(ctx, call->args[0], part);
	call->args[1] = fe_sema_convert(ctx, call->args[1], part);
	call->type = ctx->basic[FE_TY_COMPLEX_DOUBLE];
	if (part->kind == FE_TY_FLOAT)
		call->type = ctx->basic[FE_TY_COMPLEX_FLOAT];
	else if (part->kind == FE_TY_LDOUBLE)
		call->type = ctx->basic[FE_TY_COMPLEX_LDOUBLE];

	call->is_lvalue = 0;

	/* Succeeded: the typed call. */
	return call;
}

/*
 * Generates __zcc_complex: the real part and the imaginary part are stored
 * one after the other into a temporary, whose address is the value.
 */
static int
irgen_complex(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	struct fe_value *value)
{
	struct fe_value real_value;
	struct fe_value imag_value;
	struct ir_block *block;
	const struct fe_type *part;
	enum ir_type part_ir;
	uint64_t part_size;
	uint64_t size;
	unsigned align;
	unsigned imag_align;
	uint32_t slot;
	ir_vreg address;
	int status;

	/* The real part is evaluated first. */
	status = fe_irgen_rvalue(gen, call->args[0], &real_value);
	if (status != 0)
		return -1;

	status = fe_irgen_rvalue(gen, call->args[1], &imag_value);
	if (status != 0)
		return -1;

	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}

	/* The temporary has the size and alignment of the complex type. */
	part = fe_type_complex_part(gen->ctx, call->type);
	part_ir = fe_type_ir(gen->ctx, part);
	part_size = fe_type_size(gen->ctx, part, &call->loc);
	size = fe_type_size(gen->ctx, call->type, &call->loc);
	align = fe_type_align(gen->ctx, call->type);
	slot = ir_slot_new(gen->func, size, align, NULL);
	address = ir_emit_slotaddr(&gen->builder, slot);

	/* The imaginary part is known to be aligned as far as its offset allows. */
	imag_align = align;
	while (imag_align > 1 && (part_size % imag_align) != 0)
		imag_align = imag_align / 2;

	/* The real part is the first element of the pair, the imaginary part the second. */
	ir_emit_store(&gen->builder, part_ir, ir_opd_vreg(address), 0, real_value.operand, align, 0);
	ir_emit_store(&gen->builder, part_ir, ir_opd_vreg(address), (int64_t)part_size, imag_value.operand, imag_align, 0);

	/* The value is the address of the temporary. */
	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_ADDRESS;
	value->type = IR_BLK;
	value->operand = ir_opd_vreg(address);
	value->align = align;

	/* Succeeded: the address of the complex value. */
	return 0;
}

/*
 * Generates a byte swap of bytes bytes: each byte is taken out of its place
 * with a shift and a mask, moved to the mirrored place and merged.
 */
static int
irgen_bswap(
	struct fe_irgen *gen,
	const struct fe_expr *call,
	unsigned bytes,
	struct fe_value *value)
{
	struct fe_value argument;
	struct ir_block *block;
	struct ir_operand part;
	struct ir_operand merged;
	enum ir_type ir_type;
	ir_vreg vreg;
	unsigned index;
	unsigned target;
	int status;

	/* The argument was converted to the unsigned type of the swap. */
	status = fe_irgen_rvalue(gen, call->args[0], &argument);
	if (status != 0)
		return -1;

	if (gen->builder.block == NULL) {
		block = ir_block_new(gen->func);
		ir_builder_set_block(&gen->builder, block);
	}

	ir_type = fe_type_ir(gen->ctx, call->type);
	merged = ir_opd_imm(0);

	/* Each byte goes to the mirrored place. */
	for (index = 0;
	     index < bytes;
	     index++) {
		part = argument.operand;
		if (index != 0) {
			vreg = ir_emit_binary(&gen->builder, IR_LSHR, ir_type, part, ir_opd_imm(8 * index));
			part = ir_opd_vreg(vreg);
		}

		vreg = ir_emit_binary(&gen->builder, IR_AND, ir_type, part, ir_opd_imm(0xff));
		part = ir_opd_vreg(vreg);
		target = bytes - 1 - index;
		if (target != 0) {
			vreg = ir_emit_binary(&gen->builder, IR_SHL, ir_type, part, ir_opd_imm(8 * target));
			part = ir_opd_vreg(vreg);
		}

		/* The first byte starts the result and the others are merged into it. */
		if (index == 0) {
			merged = part;
		} else {
			vreg = ir_emit_binary(&gen->builder, IR_OR, ir_type, merged, part);
			merged = ir_opd_vreg(vreg);
		}
	}

	memset(value, 0, sizeof(*value));
	value->kind = FE_VALUE_SCALAR;
	value->type = ir_type;
	value->operand = merged;

	/* Succeeded: the swapped value. */
	return 0;
}
