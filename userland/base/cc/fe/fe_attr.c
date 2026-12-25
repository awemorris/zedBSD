/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The attribute specifiers of C23: [[ attribute-list ]] sequences.  They are
 * read in every edition, as an extension before C23.
 *
 * The parser of declarations and statements asks fe_attr_at_start at each
 * place the grammar allows an attribute specifier sequence, reads it with
 * fe_attr_parse_sequence, and passes it to fe_attr_apply with the place it
 * stood at, which checks what each attribute may appertain to and records
 * its effect in a struct fe_attrs.  The seven standard attributes are
 * understood; any other attribute without a prefix warns and is ignored,
 * and an attribute with a prefix is ignored silently, except that gnu::name
 * and __gnu__::name mean what __attribute__((name)) means at that place
 * (ms_abi and sysv_abi excepted), that gnu::fallthrough is the standard
 * attribute, and that one the program would not mean the same without is an
 * error.  Uses of a deprecated
 * name warn through fe_attr_note_use.  The GNU __attribute__ lists stay in
 * fe_builtin.c: their syntax and their rules are different.
 */

#include <stddef.h>
#include <string.h>

#include "lib/zc.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/*
 * The bit of a place in the set of places an attribute may appertain to.
 */
#define PLACE_DECLARATION		(1U << FE_AP_DECLARATION)
#define PLACE_DECLARATOR		(1U << FE_AP_DECLARATOR)
#define PLACE_DECLSPEC			(1U << FE_AP_DECLSPEC)
#define PLACE_POINTER			(1U << FE_AP_POINTER)
#define PLACE_ARRAY			(1U << FE_AP_ARRAY)
#define PLACE_FUNCTION_TYPE		(1U << FE_AP_FUNCTION_TYPE)
#define PLACE_TAG			(1U << FE_AP_TAG)
#define PLACE_ENUMERATOR		(1U << FE_AP_ENUMERATOR)
#define PLACE_MEMBER			(1U << FE_AP_MEMBER)
#define PLACE_PARAMETER			(1U << FE_AP_PARAMETER)
#define PLACE_STATEMENT			(1U << FE_AP_STATEMENT)
#define PLACE_ATTRIBUTE_DECLARATION	(1U << FE_AP_ATTRIBUTE_DECLARATION)
#define PLACE_LABEL			(1U << FE_AP_LABEL)

/* Every place there is, for the attributes that may stand anywhere. */
#define PLACE_ANY			0xFFFFU

/* The deepest nesting of parentheses, brackets and braces in an argument clause that is read over. */
#define CLAUSE_DEPTH_LIMIT		256U

/*
 * One standard attribute name, spelled without the underscores of the
 * __name__ form.
 *
 * Values referenced: [C23] 6.7.13.2p2 (the identifiers a standard attribute
 * may have), 6.7.13.1p4 (the __name__ spelling), 6.7.13.7p1 (_Noreturn as an
 * attribute token).
 */
struct standard_attr_entry {
	const char *name;
	enum fe_std_attr kind;
};

/*
 * The standard attributes by name.  The same names as the preprocessor's
 * __has_c_attribute table has.
 */
static const struct standard_attr_entry standard_attr_table[] = {
	{ "deprecated", FE_ATTR_DEPRECATED },
	{ "fallthrough", FE_ATTR_FALLTHROUGH },
	{ "maybe_unused", FE_ATTR_MAYBE_UNUSED },
	{ "nodiscard", FE_ATTR_NODISCARD },
	{ "noreturn", FE_ATTR_NORETURN },
	{ "_Noreturn", FE_ATTR_NORETURN },
	{ "reproducible", FE_ATTR_REPRODUCIBLE },
	{ "unsequenced", FE_ATTR_UNSEQUENCED }
};

/*
 * The places each kind of attribute may appertain to, indexed by
 * enum fe_std_attr.  A place that depends on what is declared (nodiscard
 * and noreturn need a function) is allowed here and checked by the caller
 * that knows what it declares.
 *
 * Values referenced: [C23] 6.7.13.3p1 (nodiscard: a function, or the
 * definition of a structure, union or enumerated type), 6.7.13.4p1
 * (maybe_unused: a declaration of any entity and a label), 6.7.13.5p1
 * (deprecated: a declaration of any entity but a label), 6.7.13.6p1
 * (fallthrough: an attribute declaration only), 6.7.13.7p2 (noreturn: a
 * function), 6.7.13.8.1p2 (unsequenced and reproducible: a function
 * declarator or a type specifier that has a function type).
 */
static const unsigned place_table[] = {
	/* deprecated */
	PLACE_DECLARATION | PLACE_DECLARATOR | PLACE_TAG | PLACE_ENUMERATOR | PLACE_MEMBER | PLACE_PARAMETER,
	/* fallthrough */
	PLACE_ATTRIBUTE_DECLARATION,
	/* maybe_unused */
	PLACE_DECLARATION | PLACE_DECLARATOR | PLACE_TAG | PLACE_ENUMERATOR | PLACE_MEMBER | PLACE_PARAMETER | PLACE_LABEL,
	/* nodiscard */
	PLACE_DECLARATION | PLACE_DECLARATOR | PLACE_TAG,
	/* noreturn */
	PLACE_DECLARATION | PLACE_DECLARATOR,
	/* unsequenced */
	PLACE_DECLSPEC | PLACE_FUNCTION_TYPE,
	/* reproducible */
	PLACE_DECLSPEC | PLACE_FUNCTION_TYPE,
	/* unknown */
	PLACE_ANY,
	/* prefixed */
	PLACE_ANY,
	/* gnu: the place decides what it does, as __attribute__ */
	PLACE_ANY
};

static int parse_one_attribute(struct fe_ctx *ctx, struct fe_attr *attr);
static int skip_balanced_tokens(struct fe_ctx *ctx);
static enum fe_std_attr standard_attr_kind(const char *name, int *is_noreturn_keyword);
static unsigned named_call_convention(const char *spelling);
static int is_gnu_prefix(const char *prefix, size_t length);
static int parse_message_clause(struct fe_ctx *ctx, struct fe_attr *attr);
static int check_place(const struct fe_attr *attr, enum fe_attr_place place);
static int gnu_kept_at(const struct fe_attrs *gnu, enum fe_attr_place place);
static int accept_scope(struct fe_ctx *ctx);
static int token_is_punct(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);

/*
 * Tells whether an attribute specifier sequence starts at the current token.
 */
int
fe_attr_at_start(
	struct fe_ctx *ctx)
{
	int first;
	int second;

	/* Two opening brackets in a row, adjacent or not, start a specifier; no place that asks can have them otherwise in any edition. */
	first = token_is_punct(ctx, 0, FE_P_LBRACKET);
	if (first == 0)
		return 0;

	second = token_is_punct(ctx, 1, FE_P_LBRACKET);
	if (second == 0)
		return 0;

	/* Succeeded: an attribute specifier starts here. */
	return 1;
}

/*
 * Reads zero or more attribute specifiers [[ attribute-list ]] in a row.
 *
 * Procedure referenced: [C23] 6.7.13.2p1 (the grammar: an empty attribute is
 * allowed, so an attribute list may hold repeated commas).
 */
int
fe_attr_parse_sequence(
	struct fe_ctx *ctx,
	struct fe_attr_seq *seq)
{
	struct zc_vec found;
	struct fe_attr attr;
	struct fe_attr *slot;
	const struct fe_token *token;
	unsigned long errors_before;
	size_t count;
	int at_start;
	int is_comma;
	int is_close;
	int failed;
	int finished;
	int status;

	memset(seq, 0, sizeof(*seq));

	/* A sequence of no specifier reads nothing. */
	at_start = fe_attr_at_start(ctx);
	if (at_start == 0)
		return 0;

	token = fe_peek(&ctx->lexer, 0);
	seq->loc = token->loc;

	/* Before C23 the syntax is an extension; its report is not a mistake in the sequence. */
	fe_extension(ctx, &seq->loc, token->from_system_header, FE_EXT_ATTRIBUTE_SPECIFIER, "[[]] attributes");
	errors_before = ctx->diag->error_count;
	zc_vec_init(&found, sizeof(struct fe_attr));
	failed = 0;

	/* Reads the specifiers one after another while a [[ follows. */
	while (at_start != 0 && failed == 0) {
		/* Takes the two opening brackets. */
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);

		/* Reads the attributes of the list up to the two closing brackets. */
		finished = 0;
		while (finished == 0) {
			token = fe_peek(&ctx->lexer, 0);

			/* The input may end inside the list. */
			if (token->kind == FE_T_EOF) {
				zc_error(ctx->diag, &token->loc, "expected ']]' at the end of the input");
				failed = 1;
				break;
			}

			/* The first closing bracket ends the list, and the second one has to follow it. */
			is_close = token_is_punct(ctx, 0, FE_P_RBRACKET);
			if (is_close != 0) {
				fe_advance(&ctx->lexer);
				is_close = token_is_punct(ctx, 0, FE_P_RBRACKET);
				if (is_close == 0) {
					token = fe_peek(&ctx->lexer, 0);
					zc_error(ctx->diag, &token->loc, "expected ']]' to end the attribute specifier");
					failed = 1;
					break;
				}

				fe_advance(&ctx->lexer);
				finished = 1;
				continue;
			}

			/* An empty attribute between commas is read over. */
			is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
			if (is_comma != 0) {
				fe_advance(&ctx->lexer);
				continue;
			}

			/* Reads one attribute. */
			memset(&attr, 0, sizeof(attr));
			status = parse_one_attribute(ctx, &attr);
			if (status != 0) {
				failed = 1;
				break;
			}

			slot = zc_vec_push(&found);
			*slot = attr;

			/* A comma or the closing brackets have to follow an attribute. */
			is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
			is_close = token_is_punct(ctx, 0, FE_P_RBRACKET);
			if (is_comma == 0 && is_close == 0) {
				token = fe_peek(&ctx->lexer, 0);
				zc_error(ctx->diag, &token->loc, "expected ',' or ']]' after an attribute");
				failed = 1;
				break;
			}
		}

		at_start = fe_attr_at_start(ctx);
	}

	/* Keeps the attributes read in the arena. */
	count = found.count;
	if (count != 0) {
		seq->attrs = zc_arena_alloc(&ctx->arena, count * sizeof(struct fe_attr), 8);
		memcpy(seq->attrs, found.items, count * sizeof(struct fe_attr));
		seq->count = (unsigned)count;
	}

	zc_vec_free(&found);

	/* A broken list, or an argument clause that was wrong, is an error for the caller. */
	if (failed != 0)
		return -1;

	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the specifiers are read. */
	return 0;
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
	const struct fe_attr *attr;
	unsigned index;
	int allowed;
	int failed;
	int kept;

	failed = 0;

	/* Checks the place of each attribute and records the ones that may stand there. */
	for (index = 0;
	     index < seq->count;
	     index++) {
		attr = &seq->attrs[index];

		/* An assumption is a statement of its own; its expression was read and dropped with the attribute. */
		if (attr->kind == FE_ATTR_GNU &&
		    attr->gnu->assume != 0 &&
		    place == FE_AP_ATTRIBUTE_DECLARATION &&
		    ctx->function != NULL)
			continue;

		/* A calling convention written on the type of a function or of a pointer to one is not read there, and the calls would not agree with the function without it. */
		if (attr->kind == FE_ATTR_GNU &&
		    attr->gnu->call_conv != FE_CC_NONE &&
		    (place == FE_AP_FUNCTION_TYPE ||
		     place == FE_AP_POINTER)) {
			zc_error(ctx->diag, &attr->loc, "attribute '%s' is not supported here", attr->name);
			failed = 1;
			continue;
		}

		/* A GNU attribute where nothing is recorded would be lost without a word. */
		if (attr->kind == FE_ATTR_GNU && attrs == NULL) {
			zc_warning(ctx->diag, &attr->loc, "'%s' attribute is ignored here", attr->name);
			continue;
		}

		allowed = check_place(attr, place);
		if (allowed == 0) {
			/* At file scope, [[deprecated]]; and [[maybe_unused]]; are ignored with a warning like GCC. */
			if (place == FE_AP_ATTRIBUTE_DECLARATION &&
			    ctx->function == NULL &&
			    (attr->kind == FE_ATTR_DEPRECATED ||
			     attr->kind == FE_ATTR_MAYBE_UNUSED)) {
				zc_warning(ctx->diag, &attr->loc, "'%s' attribute ignored", attr->name);
				continue;
			}

			zc_error(ctx->diag, &attr->loc, "'%s' attribute cannot be applied here", attr->name);
			failed = 1;
			continue;
		}

		/* A place that records nothing needs no result. */
		if (attrs == NULL)
			continue;

		/* Records what the attribute means. */
		switch (attr->kind) {
		case FE_ATTR_DEPRECATED:
			/* The entity is marked by its first declaration that marks it, so a message already there stays. */
			attrs->deprecated = 1;
			if (attrs->deprecated_message == NULL)
				attrs->deprecated_message = attr->message;

			break;

		case FE_ATTR_NODISCARD:
			attrs->nodiscard = 1;
			if (attrs->nodiscard_message == NULL)
				attrs->nodiscard_message = attr->message;

			break;

		case FE_ATTR_MAYBE_UNUSED:
			attrs->maybe_unused = 1;
			break;

		case FE_ATTR_NORETURN:
			/* The standard attribute is told from the GNU one by std_noreturn, for the rule of the first declaration. */
			attrs->noreturn = 1;
			attrs->std_noreturn = 1;
			break;

		case FE_ATTR_GNU:
			/* A place that reads only some of what a GNU attribute can ask for drops the rest with a word. */
			kept = gnu_kept_at(attr->gnu, place);
			if (kept == 0) {
				zc_warning(ctx->diag, &attr->loc, "'%s' attribute is ignored here", attr->name);
				break;
			}

			fe_decl_merge_attrs(attrs, attr->gnu);
			break;

		case FE_ATTR_PREFIXED:
			/* The words of target count; the others have no effect to record. */
			if (attr->gnu != NULL)
				fe_builtin_target_append(&attrs->target, &attr->gnu->target);

			break;

		default:
			/* fallthrough, unsequenced, reproducible and unknown attributes have no effect to record. */
			break;
		}
	}

	/* Reports whether an attribute stood where it may not. */
	if (failed != 0)
		return -1;

	/* Succeeded: every attribute stands where it may. */
	return 0;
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
	/* A name that was not marked is used without a word. */
	if (attrs == NULL)
		return;

	if (attrs->deprecated == 0)
		return;

	/* The reason the author gave is part of the warning. */
	if (attrs->deprecated_message != NULL)
		zc_warning(ctx->diag, loc, "'%s' is deprecated: %s", name, attrs->deprecated_message);
	else
		zc_warning(ctx->diag, loc, "'%s' is deprecated", name);
}

/*
 * Reads one attribute of an attribute list into attr: 0, or -1 after a diagnostic.
 *
 * A wrong argument clause is reported and read over completely, and the
 * attribute is returned (0); only a clause or a token that cannot be read
 * past gives -1.
 */
static int
parse_one_attribute(
	struct fe_ctx *ctx,
	struct fe_attr *attr)
{
	const struct fe_token *token;
	struct zc_loc loc;
	struct zc_loc clause_loc;
	char *combined;
	const char *prefix;
	const char *name;
	const char *gnu_name;
	size_t prefix_length;
	size_t name_length;
	enum fe_std_attr kind;
	unsigned call_conv;
	int is_noreturn_keyword;
	int has_colons;
	int has_clause;
	int is_unsupported;
	int noop;
	int status;

	/* An attribute token is an identifier; a keyword that has the form of one counts as one (C23 6.7.13.2p3). */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_IDENT && token->kind != FE_T_KEYWORD) {
		zc_error(ctx->diag, &token->loc, "expected an attribute name");
		return -1;
	}

	loc = token->loc;
	name = token->spelling;
	name_length = strlen(name);
	prefix = NULL;
	prefix_length = 0;
	gnu_name = NULL;
	fe_advance(&ctx->lexer);

	/* A name before :: is a prefix, and the identifier after it is the attribute. */
	has_colons = accept_scope(ctx);
	if (has_colons != 0) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_IDENT && token->kind != FE_T_KEYWORD) {
			zc_error(ctx->diag, &token->loc, "expected an attribute name after '::'");
			return -1;
		}

		prefix = name;
		prefix_length = name_length;
		name = token->spelling;
		name_length = strlen(name);
		gnu_name = name;
		fe_advance(&ctx->lexer);

		/* The spelling kept for the attribute is prefix::name. */
		combined = zc_arena_alloc(&ctx->arena, prefix_length + 2 + name_length + 1, 1);
		memcpy(combined, prefix, prefix_length);
		combined[prefix_length] = ':';
		combined[prefix_length + 1] = ':';
		memcpy(combined + prefix_length + 2, name, name_length);
		combined[prefix_length + 2 + name_length] = '\0';
		name = pp_intern(ctx->pp, combined, prefix_length + 2 + name_length);
	}

	attr->loc = loc;
	attr->name = name;

	/* The calling conventions of the GNU attributes are not read in this spelling. */
	call_conv = FE_CC_NONE;
	if (prefix != NULL)
		call_conv = named_call_convention(name);

	/* The Microsoft convention is an error on the target that has it, so that no code is made with the wrong one; dropping the other leaves the convention of the target. */
	if (call_conv == FE_CC_MS && ctx->target->arch == ZC_ARCH_X86_64) {
		zc_error(ctx->diag, &loc, "attribute '%s' is not supported; the calling convention is written __attribute__((ms_abi))", name);
	} else if (call_conv != FE_CC_NONE) {
		zc_warning(ctx->diag, &loc, "attribute '%s' is ignored; the calling convention is written __attribute__((ms_abi)) or __attribute__((sysv_abi))", name);
	}

	/* Looks at the argument clause that may follow. */
	token = fe_peek(&ctx->lexer, 0);
	clause_loc = token->loc;
	has_clause = token_is_punct(ctx, 0, FE_P_LPAREN);

	/* A GNU attribute means what it means in __attribute__, its calling conventions aside. */
	if (prefix != NULL && is_gnu_prefix(prefix, prefix_length) != 0 && call_conv == FE_CC_NONE) {
		/* gnu::fallthrough is the standard attribute of that name. */
		kind = standard_attr_kind(gnu_name, &is_noreturn_keyword);
		if (kind == FE_ATTR_FALLTHROUGH) {
			attr->kind = FE_ATTR_FALLTHROUGH;
			if (has_clause != 0) {
				zc_error(ctx->diag, &clause_loc, "the '%s' attribute takes no argument clause", name);
				status = skip_balanced_tokens(ctx);
				if (status != 0)
					return -1;
			}

			return 0;
		}

		attr->gnu = zc_arena_alloc(&ctx->arena, sizeof(*attr->gnu), 8);
		memset(attr->gnu, 0, sizeof(*attr->gnu));
		status = fe_builtin_parse_named_attribute(ctx, &loc, gnu_name, strlen(gnu_name), name, attr->gnu);
		attr->kind = FE_ATTR_PREFIXED;
		if (status > 0)
			attr->kind = FE_ATTR_GNU;

		return 0;
	}

	/* Another attribute with a prefix is not understood and is ignored with whatever argument it has, unless the program would not mean what it says without it. */
	if (prefix != NULL) {
		attr->kind = FE_ATTR_PREFIXED;
		is_unsupported = fe_builtin_prefixed_attribute_unsupported(ctx, prefix, gnu_name);
		if (is_unsupported != 0) {
			noop = fe_builtin_attribute_is_harmless_noop(ctx, gnu_name);
			if (noop == 1)
				return 0;

			zc_error(ctx->diag, &loc, "attribute '%s' is not supported", name);
			if (noop != 0)
				return 0;
		}

		if (has_clause != 0) {
			status = skip_balanced_tokens(ctx);
			if (status != 0)
				return -1;
		}

		return 0;
	}

	/* A name without a prefix is one of the standard ones or is warned about once. */
	attr->kind = standard_attr_kind(name, &attr->is_noreturn_keyword);
	if (attr->kind == FE_ATTR_UNKNOWN) {
		zc_warning(ctx->diag, &loc, "unknown attribute '%s' ignored", name);
		if (has_clause != 0) {
			status = skip_balanced_tokens(ctx);
			if (status != 0)
				return -1;
		}

		return 0;
	}

	/* deprecated and nodiscard take a string literal in parentheses. */
	if (attr->kind == FE_ATTR_DEPRECATED || attr->kind == FE_ATTR_NODISCARD) {
		if (has_clause != 0) {
			status = parse_message_clause(ctx, attr);
			if (status != 0)
				return -1;
		}

		return 0;
	}

	/* The other standard attributes take no argument clause (6.7.13.4p1, 6.7.13.6p1, 6.7.13.7p2, 6.7.13.8.1p2). */
	if (has_clause != 0) {
		zc_error(ctx->diag, &clause_loc, "the '%s' attribute takes no argument clause", name);
		status = skip_balanced_tokens(ctx);
		if (status != 0)
			return -1;
	}

	/* Succeeded: the attribute is read. */
	return 0;
}

/*
 * Skips a parenthesized balanced token sequence, the parentheses included; 0, or -1 after a diagnostic.
 *
 * The current token is the opening parenthesis.  Brackets and braces inside
 * have to be closed by their own kind.
 *
 * Procedure referenced: [C23] 6.7.13.2p1 (balanced-token-sequence).
 */
static int
skip_balanced_tokens(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned char open_stack[CLAUSE_DEPTH_LIMIT];
	unsigned depth;
	enum fe_punct punct;
	unsigned char expected;

	depth = 0;

	/* Reads tokens until the parenthesis that was opened first is closed. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF) {
			zc_error(ctx->diag, &token->loc, "an attribute argument is not closed at the end of the input");
			return -1;
		}

		punct = FE_P_NONE;
		if (token->kind == FE_T_PUNCT)
			punct = token->punct;

		/* An opening token is remembered by the closing one it needs. */
		if (punct == FE_P_LPAREN || punct == FE_P_LBRACKET || punct == FE_P_LBRACE) {
			if (depth >= CLAUSE_DEPTH_LIMIT) {
				zc_error(ctx->diag, &token->loc, "an attribute argument is nested too deeply");
				return -1;
			}

			expected = (unsigned char)FE_P_RPAREN;
			if (punct == FE_P_LBRACKET)
				expected = (unsigned char)FE_P_RBRACKET;
			else if (punct == FE_P_LBRACE)
				expected = (unsigned char)FE_P_RBRACE;

			open_stack[depth] = expected;
			depth++;
			fe_advance(&ctx->lexer);
			continue;
		}

		/* A closing token has to be the one the innermost opening token needs. */
		if (punct == FE_P_RPAREN || punct == FE_P_RBRACKET || punct == FE_P_RBRACE) {
			if (depth == 0 || open_stack[depth - 1] != (unsigned char)punct) {
				zc_error(ctx->diag, &token->loc, "mismatched brackets in an attribute argument");
				return -1;
			}

			depth--;
			fe_advance(&ctx->lexer);

			/* The first parenthesis is closed: the clause is over. */
			if (depth == 0)
				break;

			continue;
		}

		/* Any other token is part of the clause. */
		fe_advance(&ctx->lexer);
	}

	/* Succeeded: the clause is read over. */
	return 0;
}

/*
 * Returns the calling convention that a prefixed attribute spelling
 * "prefix::name" names when it is the GNU attribute ms_abi or sysv_abi in the
 * standard attribute syntax, with or without the underscores around either
 * part: FE_CC_MS or FE_CC_SYSV, and FE_CC_NONE for any other attribute.
 */
static unsigned
named_call_convention(
	const char *spelling)
{
	const char *colons;
	const char *name;
	size_t prefix_length;
	size_t name_length;

	/* The two parts are told apart at the colons. */
	colons = strstr(spelling, "::");
	if (colons == NULL)
		return FE_CC_NONE;

	prefix_length = (size_t)(colons - spelling);
	name = colons + 2;
	if (prefix_length >= 4 && strncmp(spelling, "__", 2) == 0 && strncmp(colons - 2, "__", 2) == 0) {
		spelling += 2;
		prefix_length -= 4;
	}

	if (prefix_length != 3 || strncmp(spelling, "gnu", 3) != 0)
		return FE_CC_NONE;

	/* The name may be spelled with the underscores of the __name__ form. */
	name_length = strlen(name);
	if (name_length >= 5 && strncmp(name, "__", 2) == 0 && strncmp(name + name_length - 2, "__", 2) == 0) {
		name += 2;
		name_length -= 4;
	}

	if (name_length == 6 && strncmp(name, "ms_abi", 6) == 0)
		return FE_CC_MS;

	if (name_length == 8 && strncmp(name, "sysv_abi", 8) == 0)
		return FE_CC_SYSV;

	/* It is another attribute. */
	return FE_CC_NONE;
}

/* Tells whether an attribute prefix is gnu or __gnu__: 1 or 0. */
static int
is_gnu_prefix(
	const char *prefix,
	size_t length)
{
	if (length == 3 && strncmp(prefix, "gnu", 3) == 0)
		return 1;

	if (length == 7 && strncmp(prefix, "__gnu__", 7) == 0)
		return 1;

	return 0;
}

/*
 * Returns the kind of an attribute name without a prefix, spelled plainly or as __name__.
 *
 * Procedure referenced: [C23] 6.7.13.1p4 (attr and __attr__ behave the same),
 * 6.7.13.2p2.  A name of only underscores is not a __name__ form.
 */
static enum fe_std_attr
standard_attr_kind(
	const char *name,
	int *is_noreturn_keyword)
{
	size_t length;
	size_t start;
	size_t index;
	size_t entry_length;
	int different;

	*is_noreturn_keyword = 0;

	/* The __name__ form stands for the name between the underscores. */
	length = strlen(name);
	start = 0;
	if (length > 4 &&
	    name[0] == '_' &&
	    name[1] == '_' &&
	    name[length - 1] == '_' &&
	    name[length - 2] == '_') {
		start = 2;
		length -= 4;
	}

	/* Looks the name up in the table of the standard attributes. */
	for (index = 0;
	     index < ZC_COUNTOF(standard_attr_table);
	     index++) {
		entry_length = strlen(standard_attr_table[index].name);
		if (entry_length != length)
			continue;

		different = strncmp(standard_attr_table[index].name, name + start, length);
		if (different != 0)
			continue;

		/* _Noreturn, used as an attribute token, is obsolescent. */
		if (standard_attr_table[index].name[0] == '_')
			*is_noreturn_keyword = 1;

		return standard_attr_table[index].kind;
	}

	/* Any other name is not a standard attribute. */
	return FE_ATTR_UNKNOWN;
}

/*
 * Reads the ( string-literal ) clause of deprecated or nodiscard into attr; 0, or -1 after a diagnostic.
 *
 * The current token is the opening parenthesis.  A clause of another form is
 * reported and read over, and gives 0.
 *
 * Procedure referenced: [C23] 6.7.13.3p1 and 6.7.13.5p2 (the form
 * ( string-literal )).
 */
static int
parse_message_clause(
	struct fe_ctx *ctx,
	struct fe_attr *attr)
{
	const struct fe_token *token;
	struct zc_loc loc;
	int is_string;
	int is_close;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* The clause is exactly one string literal between the parentheses. */
	is_string = 0;
	token = fe_peek(&ctx->lexer, 1);
	if (token->kind == FE_T_STRING)
		is_string = 1;

	is_close = token_is_punct(ctx, 2, FE_P_RPAREN);
	if (is_string != 0 && is_close != 0) {
		/* Keeps the text without its terminating zero; the text of a wide literal is not kept. */
		token = fe_peek(&ctx->lexer, 1);
		if (token->element_size == 1)
			attr->message = pp_intern(ctx->pp, (const char *)token->bytes, token->element_count - 1);

		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
		return 0;
	}

	/* Anything else is not the form the standard allows. */
	zc_error(ctx->diag, &loc, "the argument of the '%s' attribute has to be a string literal in parentheses", attr->name);
	status = skip_balanced_tokens(ctx);
	if (status != 0)
		return -1;

	/* Succeeded: the clause is read over. */
	return 0;
}

/* Tells whether an attribute may appertain to what stands at place: 1 or 0. */
static int
check_place(
	const struct fe_attr *attr,
	enum fe_attr_place place)
{
	unsigned allowed;

	/* The table lists the places of each kind of attribute. */
	allowed = place_table[attr->kind];
	if ((allowed & (1U << place)) == 0)
		return 0;

	/* Succeeded: the attribute may stand at this place. */
	return 1;
}

/*
 * Tells whether a place reads what a GNU attribute asks for: 1, or 0 when it would be lost.
 *
 * Each GNU attribute asks for one thing.  A label keeps only unused, an
 * enumeration constant unused and deprecated, and a tag those and packed and
 * aligned; the declaration of the tag decides whether its layout attributes
 * lay a type out.  The other places read whatever __attribute__ reads there.
 */
static int
gnu_kept_at(
	const struct fe_attrs *gnu,
	enum fe_attr_place place)
{
	/* An assumption belongs to no entity. */
	if (gnu->assume != 0)
		return 0;

	/* unused is kept by every place that records anything. */
	if (gnu->maybe_unused != 0)
		return 1;

	/* A label cannot be deprecated (C23 6.7.13.5p1), and keeps nothing else. */
	if (place == FE_AP_LABEL)
		return 0;

	/* deprecated is kept by every other place that records anything. */
	if (gnu->deprecated != 0)
		return 1;

	/* A tag keeps the attributes that lay it out. */
	if (place == FE_AP_TAG) {
		if (gnu->packed != 0 || gnu->aligned != 0)
			return 1;

		return 0;
	}

	/* An enumeration constant keeps nothing else. */
	if (place == FE_AP_ENUMERATOR)
		return 0;

	/* Any other place reads the attribute as __attribute__ is read there. */
	return 1;
}

/*
 * Takes the :: between the prefix and the name of an attribute: 1, or 0 when there is none.
 *
 * Values referenced: [C23] 6.4.6 (:: is a punctuator from C23 on; before it
 * the same characters are two colons).
 */
static int
accept_scope(
	struct fe_ctx *ctx)
{
	const struct fe_token *first_tok;
	const struct fe_token *second_tok;
	int first;
	int second;

	/* The punctuator of C23: in C23, two separated colons are not '::'. */
	first = token_is_punct(ctx, 0, FE_P_COLONCOLON);
	if (first != 0) {
		fe_advance(&ctx->lexer);
		return 1;
	}

	if (ctx->options->standard >= FE_STD_C23)
		return 0;

	/* The two adjacent colons of the earlier editions (separated ": :" is rejected). */
	first = token_is_punct(ctx, 0, FE_P_COLON);
	second = token_is_punct(ctx, 1, FE_P_COLON);
	if (first == 0 || second == 0)
		return 0;

	first_tok = fe_peek(&ctx->lexer, 0);
	second_tok = fe_peek(&ctx->lexer, 1);
	if (second_tok->loc.line != first_tok->loc.line ||
	    second_tok->loc.column != first_tok->loc.column + 1)
		return 0;

	fe_advance(&ctx->lexer);
	fe_advance(&ctx->lexer);

	/* Succeeded: the name of the attribute is next. */
	return 1;
}

/* Tells whether the token at distance is the punctuator. */
static int
token_is_punct(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_punct punct)
{
	const struct fe_token *token;

	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_PUNCT)
		return 0;

	if (token->punct != punct)
		return 0;

	/* Succeeded: it is that punctuator. */
	return 1;
}
