/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The expression of #if and #elif (C90 6.8.1).
 *
 * The line is macro-expanded once, after every "defined X" has been
 * replaced by 1 or 0; identifiers left over are 0.  The expression is
 * evaluated in 64 bits, signed or unsigned, on every target by precedence
 * climbing: C90 6.8.1 asks for arithmetic with at least the ranges of
 * 5.2.4.2 (int acting as long), and C99 6.10.1 for intmax_t and uintmax_t,
 * which are 64 bits on every target; on the ILP32 targets #if is thus wider
 * than long.  An operand short-circuiting skips is parsed without
 * diagnostics for division by zero or overflow.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"

/*
 * The deepest nesting of parentheses, unary operators and conditionals an
 * expression may have; one more is an error, so that a hostile line cannot
 * exhaust the stack.
 */
#define EXPR_DEPTH_MAX	200

/*
 * The longest escape of a character constant that the target's character
 * holds: an unsigned char.
 */
#define CHAR_ESCAPE_MAX	0xffUL

/*
 * The value of a #if subexpression: 64 bits read as signed, or as unsigned
 * after the usual arithmetic conversions made it unsigned.
 */
struct pp_value {
	uint64_t bits;
	int is_unsigned;
};

/* The prefix of a character constant. */
enum char_kind {
	CHAR_KIND_PLAIN,	/* no prefix: int */
	CHAR_KIND_WIDE,		/* L: wchar_t */
	CHAR_KIND_UTF16,	/* u: char16_t */
	CHAR_KIND_UTF32,	/* U: char32_t */
	CHAR_KIND_UTF8		/* u8: char8_t */
};

/* The elements of a character constant as they are read: the first two, the low bytes packed big endian, and the count. */
struct char_elements {
	uint64_t first;
	uint64_t second;
	uint32_t accumulated;
	unsigned count;
};

/*
 * The position in the expanded token list of one #if line and whether the
 * operand being parsed is evaluated.  It lives for one pp_eval_if call.
 */
struct pp_expr_state {
	struct pp_state *pp;
	const struct pp_token *tokens;
	size_t count;
	size_t position;
	int evaluating;			/* 0 inside an operand that short-circuiting skips */
	unsigned depth;			/* the nesting of the parse in progress, bounded */
	struct zc_loc loc;		/* the #if line, for diagnostics */
};

/*
 * The binary operators of a #if expression.
 */
enum pp_operator {
	OP_MULTIPLY, OP_DIVIDE, OP_REMAINDER, OP_ADD, OP_SUBTRACT,
	OP_SHIFT_LEFT, OP_SHIFT_RIGHT,
	OP_LESS, OP_GREATER, OP_LESS_EQUAL, OP_GREATER_EQUAL,
	OP_EQUAL, OP_NOT_EQUAL,
	OP_BIT_AND, OP_BIT_XOR, OP_BIT_OR,
	OP_LOGICAL_AND, OP_LOGICAL_OR
};

/*
 * One binary operator, its spelling and how tightly it binds (a higher
 * precedence binds tighter; the grammar of C90 6.3.5 to 6.3.14).
 */
struct pp_operator_row {
	const char *spelling;
	enum pp_operator op;
	int precedence;
};

/*
 * Every binary operator of the grammar, each left associative.
 */
static const struct pp_operator_row operator_rows[] = {
	{ "*", OP_MULTIPLY, 10 },
	{ "/", OP_DIVIDE, 10 },
	{ "%", OP_REMAINDER, 10 },
	{ "+", OP_ADD, 9 },
	{ "-", OP_SUBTRACT, 9 },
	{ "<<", OP_SHIFT_LEFT, 8 },
	{ ">>", OP_SHIFT_RIGHT, 8 },
	{ "<", OP_LESS, 7 },
	{ ">", OP_GREATER, 7 },
	{ "<=", OP_LESS_EQUAL, 7 },
	{ ">=", OP_GREATER_EQUAL, 7 },
	{ "==", OP_EQUAL, 6 },
	{ "!=", OP_NOT_EQUAL, 6 },
	{ "&", OP_BIT_AND, 5 },
	{ "^", OP_BIT_XOR, 4 },
	{ "|", OP_BIT_OR, 3 },
	{ "&&", OP_LOGICAL_AND, 2 },
	{ "||", OP_LOGICAL_OR, 1 },
	{ NULL, OP_MULTIPLY, 0 }
};

/*
 * The value __has_c_attribute gives for every attribute of the standard.
 *
 * Values referenced: [C23] 6.7.13.3 paragraph 2 (deprecated), 6.7.13.4
 * paragraph 3 (fallthrough), 6.7.13.5 paragraph 4 (maybe_unused), 6.7.13.6
 * paragraph 2 (nodiscard), 6.7.13.7 paragraph 5 (noreturn and _Noreturn) and
 * 6.7.13.8.2 and 6.7.13.8.3 paragraph 2 (reproducible and unsequenced): each
 * "shall return the value 202311L".
 */
#define PP_C_ATTRIBUTE_VALUE	202311L

/*
 * The names of the attributes of the standard that __has_c_attribute
 * knows, without the underscores of the __name__ spelling.  It is the cpp's
 * own list; the front end keeps its own list of the attributes it reads.
 */
static const char *const standard_attributes[] = {
	"deprecated",
	"fallthrough",
	"maybe_unused",
	"nodiscard",
	"noreturn",
	"_Noreturn",
	"reproducible",
	"unsequenced"
};

/*
 * The names __has_attribute knows: the attributes that __attribute__ takes
 * without an error.  It is the cpp's own list; the front end keeps its own
 * table, and a unit test checks the two against each other.
 */
static const char *const gnu_attributes[] = {
	"packed",
	"aligned",
	"weak",
	"visibility",
	"section",
	"persistent",
	"retain",
	"used",
	"noreturn",
	"format",
	"format_arg",
	"nonnull",
	"unused",
	"const",
	"pure",
	"malloc",
	"warn_unused_result",
	"deprecated",
	"always_inline",
	"noinline",
	"ms_abi",
	"sysv_abi",
	"regparm",
	"cold",
	"hot",
	"returns_twice",
	"sentinel",
	"may_alias",
	"artificial",
	"leaf",
	"nothrow",
	"flatten",
	"no_sanitize_address",
	"no_sanitize",
	"no_instrument_function",
	"optimize",
	"target",
	"returns_nonnull",
	"alloc_size",
	"warning",
	"error",
	"noclone",
	"no_stack_protector",
	"constructor",
	"destructor",
	"alias",
	"fallthrough",
	"assume"
};

/*
 * The names __has_builtin knows: the builtin functions of the front end,
 * and the keywords it reads as builtin functions.  It is the cpp's own
 * list; a unit test checks it against the front end's table.
 */
static const char *const known_builtins[] = {
	"__builtin_bswap16",
	"__builtin_bswap32",
	"__builtin_bswap64",
	"__builtin_rotateleft8",
	"__builtin_rotateleft16",
	"__builtin_rotateleft32",
	"__builtin_rotateleft64",
	"__builtin_rotateright8",
	"__builtin_rotateright16",
	"__builtin_rotateright32",
	"__builtin_rotateright64",
	"__builtin_bitreverse8",
	"__builtin_bitreverse16",
	"__builtin_bitreverse32",
	"__builtin_bitreverse64",
	"__builtin_inff",
	"__builtin_inf",
	"__builtin_infl",
	"__builtin_huge_valf",
	"__builtin_huge_val",
	"__builtin_huge_vall",
	"__builtin_nanf",
	"__builtin_nan",
	"__builtin_nanl",
	"__builtin_nansf",
	"__builtin_nans",
	"__builtin_nansl",
	"__builtin_alloca",
	"__builtin_alloca_with_align",
	"__builtin_launder",
	"__builtin_expect",
	"__builtin_constant_p",
	"__builtin_frame_address",
	"__builtin_return_address",
	"__builtin_extract_return_addr",
	"__builtin_frob_return_addr",
	"__builtin_unwind_init",
	"__builtin___clear_cache",
	"__builtin_add_overflow",
	"__builtin_sub_overflow",
	"__builtin_mul_overflow",
	"__builtin_sadd_overflow",
	"__builtin_saddl_overflow",
	"__builtin_saddll_overflow",
	"__builtin_ssub_overflow",
	"__builtin_ssubl_overflow",
	"__builtin_ssubll_overflow",
	"__builtin_smul_overflow",
	"__builtin_smull_overflow",
	"__builtin_smulll_overflow",
	"__builtin_uadd_overflow",
	"__builtin_uaddl_overflow",
	"__builtin_uaddll_overflow",
	"__builtin_usub_overflow",
	"__builtin_usubl_overflow",
	"__builtin_usubll_overflow",
	"__builtin_umul_overflow",
	"__builtin_umull_overflow",
	"__builtin_umulll_overflow",
	"__builtin_add_overflow_p",
	"__builtin_sub_overflow_p",
	"__builtin_mul_overflow_p",
	"__zcc_complex",
	"__zcc_unreachable",
	"__builtin_trap",
	"__builtin_debugtrap",
	"__builtin_ia32_pause",
	"__builtin_flt_rounds",
	"__builtin_unreachable",
	"__builtin_complex",
	"__builtin_expect_with_probability",
	"__builtin_assume_aligned",
	"__builtin_assume",
	"__builtin_prefetch",
	"__builtin_object_size",
	"__builtin_dynamic_object_size",
	"__builtin_cpu_init",
	"__builtin_cpu_supports",
	"__builtin_cpu_is",
	"__zcc_atomic_load",
	"__zcc_atomic_store",
	"__zcc_atomic_exchange",
	"__zcc_atomic_compare_exchange_strong",
	"__zcc_atomic_compare_exchange_weak",
	"__zcc_atomic_fetch_add",
	"__zcc_atomic_fetch_sub",
	"__zcc_atomic_fetch_and",
	"__zcc_atomic_fetch_or",
	"__zcc_atomic_fetch_xor",
	"__zcc_atomic_thread_fence",
	"__zcc_atomic_signal_fence",
	"__zcc_atomic_is_lock_free",
	"__atomic_load_n",
	"__atomic_store_n",
	"__atomic_exchange_n",
	"__atomic_compare_exchange_n",
	"__atomic_load",
	"__atomic_store",
	"__atomic_exchange",
	"__atomic_compare_exchange",
	"__atomic_test_and_set",
	"__atomic_clear",
	"__atomic_fetch_nand",
	"__atomic_nand_fetch",
	"__atomic_fetch_add",
	"__atomic_fetch_sub",
	"__atomic_fetch_and",
	"__atomic_fetch_or",
	"__atomic_fetch_xor",
	"__atomic_add_fetch",
	"__atomic_sub_fetch",
	"__atomic_and_fetch",
	"__atomic_or_fetch",
	"__atomic_xor_fetch",
	"__atomic_thread_fence",
	"__atomic_signal_fence",
	"__atomic_always_lock_free",
	"__atomic_is_lock_free",
	"__builtin_clz",
	"__builtin_clzl",
	"__builtin_clzll",
	"__builtin_ctz",
	"__builtin_ctzl",
	"__builtin_ctzll",
	"__builtin_popcount",
	"__builtin_popcountl",
	"__builtin_popcountll",
	"__builtin_parity",
	"__builtin_parityl",
	"__builtin_parityll",
	"__builtin_ffs",
	"__builtin_ffsl",
	"__builtin_ffsll",
	"__builtin_clrsb",
	"__builtin_clrsbl",
	"__builtin_clrsbll",
	"__builtin_memcpy",
	"__builtin_memmove",
	"__builtin_memset",
	"__builtin_memcmp",
	"__builtin_memchr",
	"__builtin_strlen",
	"__builtin_strcmp",
	"__builtin_strncmp",
	"__builtin_strcpy",
	"__builtin_strncpy",
	"__builtin_strcat",
	"__builtin_strncat",
	"__builtin_strchr",
	"__builtin_strrchr",
	"__builtin_strstr",
	"__builtin_strspn",
	"__builtin_strcspn",
	"__builtin_strpbrk",
	"__builtin_malloc",
	"__builtin_calloc",
	"__builtin_realloc",
	"__builtin_free",
	"__builtin_abort",
	"__builtin_exit",
	"__builtin__exit",
	"__builtin_abs",
	"__builtin_labs",
	"__builtin_llabs",
	"__builtin_printf",
	"__builtin_fprintf",
	"__builtin_sprintf",
	"__builtin_snprintf",
	"__builtin_vsnprintf",
	"__builtin_puts",
	"__builtin_putchar",
	"__builtin_strdup",
	"__builtin_strndup",
	"__builtin_isnan",
	"__builtin_isinf",
	"__builtin_isfinite",
	"__builtin_isnormal",
	"__builtin_signbit",
	"__builtin_signbitf",
	"__builtin_signbitl",
	"__builtin_isinf_sign",
	"__builtin_fpclassify",
	"__builtin_isgreater",
	"__builtin_isgreaterequal",
	"__builtin_isless",
	"__builtin_islessequal",
	"__builtin_islessgreater",
	"__builtin_isunordered",
	"__builtin_fabs",
	"__builtin_fabsf",
	"__builtin_fabsl",
	"__builtin_copysign",
	"__builtin_copysignf",
	"__builtin_copysignl",
	"__builtin_choose_expr",
	"__builtin_va_start",
	"__builtin_va_arg",
	"__builtin_va_end",
	"__builtin_va_copy",
	"__builtin_offsetof",
	"__builtin_types_compatible_p"
};

/*
 * The names of the functions of <math.h> that a builtin calls: __builtin_ and
 * the name, with an f or an l after it for the float and the long double
 * form, is a builtin.  It is the cpp's own list; a unit test checks it
 * against the front end's table.
 */
static const char *const known_libm_bases[] = {
	"sqrt", "cbrt", "floor", "ceil", "trunc", "round", "rint", "nearbyint",
	"logb", "exp", "exp2", "expm1", "log", "log2", "log10", "log1p",
	"sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh",
	"asinh", "acosh", "atanh", "erf", "erfc", "tgamma", "lgamma",
	"hypot", "fmax", "fmin", "fdim", "fmod", "remainder", "nextafter",
	"pow", "atan2", "fma", "lround", "lrint", "llround", "llrint", "ilogb",
	"ldexp", "scalbn", "frexp", "modf", "remquo"
};

/*
 * The names after __sync_ of the builtins of the __sync_ family.  Each may
 * end in _1, _2, _4 or _8, the number of bytes of the object, except
 * synchronize.  It is the cpp's own list; a unit test checks it against the
 * front end's table.
 */
static const char *const known_sync_bases[] = {
	"fetch_and_add", "fetch_and_sub", "fetch_and_or", "fetch_and_and",
	"fetch_and_xor", "fetch_and_nand", "add_and_fetch", "sub_and_fetch",
	"or_and_fetch", "and_and_fetch", "xor_and_fetch", "nand_and_fetch",
	"bool_compare_and_swap", "val_compare_and_swap", "lock_test_and_set",
	"lock_release", "synchronize"
};

/*
 * The endings of a __sync_ name that __has_builtin knows.  A name ending in
 * _16 is not one of them, as no operation of that size is supported.  It is
 * read-only and lives for the whole run.
 */
static const char *const known_sync_sizes[] = { "_1", "_2", "_4", "_8" };

/*
 * A feature that __has_feature and __has_extension know: the first edition
 * whose language has it, and the first edition in which the compiler takes
 * it.
 */
struct known_feature {
	const char *name;
	enum pp_standard feature_from;
	enum pp_standard extension_from;
};

/*
 * The features the compiler has, with the names clang gives them.  The
 * keywords of C11 are not keywords before C11, so they are no extension
 * there; _Generic is a keyword from C99 and _Static_assert in every edition.
 */
static const struct known_feature known_features[] = {
	{ "c_alignas", PP_STD_C11, PP_STD_C11 },
	{ "c_alignof", PP_STD_C11, PP_STD_C11 },
	{ "c_atomic", PP_STD_C11, PP_STD_C11 },
	{ "c_generic_selections", PP_STD_C11, PP_STD_C99 },
	{ "c_static_assert", PP_STD_C11, PP_STD_C89 },
	{ "c_thread_local", PP_STD_C11, PP_STD_C11 },
	{ "tls", PP_STD_C89, PP_STD_C89 },
	{ "enumerator_attributes", PP_STD_C89, PP_STD_C89 },
	{ "attribute_deprecated_with_message", PP_STD_C89, PP_STD_C89 }
};

static int parse_conditional(struct pp_expr_state *state, struct pp_value *value);
static int parse_binary(struct pp_expr_state *state, int precedence, struct pp_value *value);
static int parse_unary(struct pp_expr_state *state, struct pp_value *value);
static int parse_primary(struct pp_expr_state *state, struct pp_value *value);
static int integer_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
static int convert_integer(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
static int strip_digit_separators(struct pp_expr_state *state, const struct pp_token *token, char *plain, size_t *kept);
static int is_number_digit(int character, int is_hex);
static int is_has_operator_name(const struct pp_state *pp, const char *name);
static int find_close_parenthesis(const struct pp_token *tokens, size_t count, size_t open, size_t *close);
static int replace_c_attribute(struct pp_state *pp, const struct pp_token *operands, size_t operand_count, const struct pp_token *name, struct pp_token *result);
static int char_constant(struct pp_expr_state *state, const struct pp_token *token, struct pp_value *value);
static int binary_precedence(const char *spelling);
static void usual_conversions(struct pp_value *left, struct pp_value *right);
static int replace_defined(struct pp_state *pp, struct zc_vec *line);
static const struct pp_operator_row *find_operator(const char *spelling);
static int is_punctuator_token(const struct pp_token *token, const char *text);
static int apply_operator(struct pp_expr_state *state, const struct pp_token *token, enum pp_operator op, struct pp_value left, struct pp_value right, struct pp_value *result);
static int read_escape(struct pp_expr_state *state, const struct pp_token *token, size_t *index, size_t end, uint64_t limit, uint64_t *element);
static void add_element(struct char_elements *elements, uint64_t element);
static void add_code_point(struct char_elements *elements, enum char_kind kind, uint64_t code_point);
static uint64_t decode_utf8(const char *text, size_t *index, size_t end);
static int enter_nest(struct pp_expr_state *state);
static void note_overflow(struct pp_expr_state *state, const struct pp_token *token);
static int replace_has_operators(struct pp_state *pp, struct zc_vec *line, int expanded);
static const char *strip_name_underscores(const char *name, size_t *length);

/*
 * Reads the rest of the line; 0 ok (value is 0 or 1), -1 after a diagnostic (value 0).
 *
 * Every error of the expression is diagnosed once, at the token it was
 * found at; reading goes on past the end of the line either way.
 */
int
pp_eval_if(
	struct pp_state *pp,
	const struct zc_loc *loc,
	int *value)
{
	struct pp_expr_state state;
	struct pp_value result;
	struct pp_token token;
	struct pp_token *slot;
	const struct pp_token *previous;
	const struct pp_token *before;
	struct zc_vec line;
	int status;
	int lexed;
	int header_name_allowed;
	int is_open;

	*value = 0;

	/* Reads the rest of the directive line, unexpanded. */
	zc_vec_init(&line, sizeof(struct pp_token));
	for (;;) {
		/* The one token right after "__has_include (" or "__has_embed (" may be a header name (C23 6.10.2 paragraph 1). */
		header_name_allowed = 0;
		if (line.count >= 2) {
			previous = zc_vec_at(&line, line.count - 1);
			before = zc_vec_at(&line, line.count - 2);
			is_open = is_punctuator_token(previous, "(");
			if (is_open != 0 && before->kind == PP_TOKEN_IDENTIFIER) {
				if (before->spelling == pp->name_has_include || before->spelling == pp->name_has_include_next || before->spelling == pp->name_has_embed)
					header_name_allowed = 1;
			}
		}

		lexed = pp_lex_token(pp, pp->source, header_name_allowed, &token);
		if (lexed <= 0)
			break;

		slot = zc_vec_push(&line);
		*slot = token;
	}

	if (line.count == 0) {
		zc_error(pp->diag, loc, "#if with no expression");
		zc_vec_free(&line);
		return -1;
	}

	/* Replaces every __has_include, __has_embed, __has_c_attribute, __has_builtin, __has_attribute, __has_feature and __has_extension operator by its value, before any macro is expanded. */
	status = replace_has_operators(pp, &line, 0);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	/* Replaces every "defined X" by its value, then expands the macros of the whole line once. */
	status = replace_defined(pp, &line);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	/* Replaces the operators other than __has_include and __has_embed that the expansion made, as in #define F(x) __has_feature(x). */
	status = replace_has_operators(pp, &line, 1);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	if (line.count == 0) {
		zc_error(pp->diag, loc, "#if with no expression");
		zc_vec_free(&line);
		return -1;
	}

	/* Evaluates the expression. */
	state.pp = pp;
	state.tokens = line.items;
	state.count = line.count;
	state.position = 0;
	state.evaluating = 1;
	state.depth = 0;
	state.loc = *loc;
	status = parse_conditional(&state, &result);

	/* Tokens left over after a complete expression are an error. */
	if (status == 0 && state.position < state.count) {
		if (is_punctuator_token(&state.tokens[state.position], ","))
			zc_error(pp->diag, &state.tokens[state.position].loc, "comma operator in preprocessor expression");
		else
			zc_error(pp->diag, &state.tokens[state.position].loc, "missing binary operator before token \"%s\"", state.tokens[state.position].spelling);
		status = -1;
	}

	/* A true expression takes the group. */
	if (status == 0 && result.bits != 0)
		*value = 1;

	zc_vec_free(&line);

	/* Reports whether the expression was well formed. */
	if (status < 0)
		return -1;

	/* Succeeded: *value is the truth of the expression. */
	return 0;
}

/*
 * Evaluates the constant expression of an embed parameter limit ( ... ).
 *
 * The tokens are expanded as normal text and evaluated by the rules of #if;
 * a defined operator is an error, and so is a value below 0.
 *
 * Procedure referenced: [C23] 6.10.4.2 paragraphs 1 to 3.
 */
int
pp_eval_limit(
	struct pp_state *pp,
	const struct pp_token *tokens,
	size_t count,
	const struct zc_loc *loc,
	uint64_t *value)
{
	struct pp_expr_state state;
	struct pp_value result;
	struct pp_token *slot;
	struct zc_vec line;
	size_t index;
	int status;

	*value = 0;

	/* An empty argument has no value. */
	if (count == 0) {
		zc_error(pp->diag, loc, "limit needs an expression");
		return -1;
	}

	/* Copies the tokens, which the caller's line owns, and refuses defined, which the argument may not use. */
	zc_vec_init(&line, sizeof(struct pp_token));
	for (index = 0; index < count; index++) {
		if (tokens[index].kind == PP_TOKEN_IDENTIFIER && tokens[index].spelling == pp->name_defined) {
			zc_error(pp->diag, &tokens[index].loc, "\"defined\" cannot be used in the limit of #embed");
			zc_vec_free(&line);
			return -1;
		}

		slot = zc_vec_push(&line);
		*slot = tokens[index];
	}

	/* Replaces the has operators, then expands the macros and replaces the operators the expansion made, as #if does; a defined that expansion makes is an error. */
	status = replace_has_operators(pp, &line, 0);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	status = replace_defined(pp, &line);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	status = replace_has_operators(pp, &line, 1);
	if (status < 0) {
		zc_vec_free(&line);
		return -1;
	}

	if (line.count == 0) {
		zc_error(pp->diag, loc, "limit needs an expression");
		zc_vec_free(&line);
		return -1;
	}

	/* Evaluates the expression. */
	state.pp = pp;
	state.tokens = line.items;
	state.count = line.count;
	state.position = 0;
	state.evaluating = 1;
	state.depth = 0;
	state.loc = *loc;
	status = parse_conditional(&state, &result);

	/* Tokens left over after a complete expression are an error. */
	if (status == 0 && state.position < state.count) {
		zc_error(pp->diag, &state.tokens[state.position].loc, "missing binary operator before token \"%s\"", state.tokens[state.position].spelling);
		status = -1;
	}

	/* A negative value is no width. */
	if (status == 0 && result.is_unsigned == 0 && (int64_t)result.bits < 0) {
		zc_error(pp->diag, loc, "limit is negative");
		status = -1;
	}

	zc_vec_free(&line);
	if (status < 0)
		return -1;

	/* Succeeded: the width limit. */
	*value = result.bits;
	return 0;
}

/*
 * Returns the value of __has_builtin for one name.
 */
int
pp_builtin_value(
	const char *name)
{
	const char *rest;
	size_t index;
	size_t length;
	size_t base_length;
	size_t size;
	int different;

	/* Looks the name up among the builtins. */
	for (index = 0;
	     index < ZC_COUNTOF(known_builtins);
	     index++) {
		different = strcmp(known_builtins[index], name);
		if (different == 0)
			return 1;
	}

	/* A function of <math.h> by the name that follows __builtin_, with or without the f or l of its form. */
	if (strncmp(name, "__builtin_", 10) == 0) {
		rest = name + 10;
		length = strlen(rest);
		for (index = 0;
		     index < ZC_COUNTOF(known_libm_bases);
		     index++) {
			different = strcmp(known_libm_bases[index], rest);
			if (different == 0)
				return 1;
		}

		if (length >= 2 && (rest[length - 1] == 'f' || rest[length - 1] == 'l')) {
			for (index = 0;
			     index < ZC_COUNTOF(known_libm_bases);
			     index++) {
				base_length = strlen(known_libm_bases[index]);
				if (base_length + 1 != length)
					continue;

				different = strncmp(known_libm_bases[index], rest, base_length);
				if (different == 0)
					return 1;
			}
		}
	}

	/* An operation of the __sync_ family, plain or with the size of its object. */
	different = strncmp(name, "__sync_", 7);
	if (different == 0) {
		rest = name + 7;
		for (index = 0;
		     index < ZC_COUNTOF(known_sync_bases);
		     index++) {
			base_length = strlen(known_sync_bases[index]);
			different = strncmp(known_sync_bases[index], rest, base_length);
			if (different != 0)
				continue;

			/* The plain name; every operation but the fence also takes a size. */
			if (rest[base_length] == '\0')
				return 1;

			different = strcmp(known_sync_bases[index], "synchronize");
			if (different == 0)
				continue;

			for (size = 0;
			     size < ZC_COUNTOF(known_sync_sizes);
			     size++) {
				different = strcmp(rest + base_length, known_sync_sizes[size]);
				if (different == 0)
					return 1;
			}
		}
	}

	/* Reports that the name is no builtin. */
	return 0;
}

/*
 * Returns the value of __has_c_attribute for one attribute token.
 *
 * A name that is spelled with two underscores before and after it stands
 * for the plain name.  Only the attributes of the standard are supported:
 * a name with a prefix, an unknown name and every name before C23 give 0.
 */
long
pp_c_attribute_value(
	const char *prefix,
	const char *name,
	enum pp_standard standard)
{
	const char *stem;
	size_t length;
	size_t index;
	int different;

	/* The attribute syntax does not exist before C23, so no attribute is supported there. */
	if (standard < PP_STD_C23)
		return 0;

	/* No vendor attribute is supported, whatever its prefix. */
	if (prefix != NULL)
		return 0;

	/* The form __name__ is the attribute name (C23 6.7.13.1 paragraph 4); a name of only underscores is not one. */
	stem = strip_name_underscores(name, &length);

	/* Looks the name up among the attributes of the standard. */
	for (index = 0;
	     index < ZC_COUNTOF(standard_attributes);
	     index++) {
		if (strlen(standard_attributes[index]) != length)
			continue;

		different = strncmp(standard_attributes[index], stem, length);
		if (different == 0)
			return PP_C_ATTRIBUTE_VALUE;
	}

	/* Reports that the implementation has no attribute of that name. */
	return 0;
}

/*
 * Returns the value of __has_attribute for one name.
 *
 * A name that is spelled with two underscores before and after it stands
 * for the plain name.  Every attribute that __attribute__ takes gives 1,
 * whatever it does with the attribute.
 */
int
pp_gnu_attribute_value(
	const char *name)
{
	const char *stem;
	size_t length;
	size_t index;
	int different;

	/* The form __name__ is the attribute name; a name of only underscores is not one. */
	stem = strip_name_underscores(name, &length);

	/* Looks the name up among the attributes. */
	for (index = 0;
	     index < ZC_COUNTOF(gnu_attributes);
	     index++) {
		if (strlen(gnu_attributes[index]) != length)
			continue;

		different = strncmp(gnu_attributes[index], stem, length);
		if (different == 0)
			return 1;
	}

	/* Reports that the compiler has no attribute of that name. */
	return 0;
}

/*
 * Returns the value of __has_feature, or of __has_extension when extension
 * is not 0, for one name.
 *
 * A name that is spelled with two underscores before and after it stands
 * for the plain name.  An unknown name gives 0.
 */
int
pp_feature_value(
	const char *name,
	int extension,
	enum pp_standard standard)
{
	const char *stem;
	size_t length;
	size_t index;
	int different;

	/* The form __name__ is the feature name; a name of only underscores is not one. */
	stem = strip_name_underscores(name, &length);

	/* Looks the name up among the features. */
	for (index = 0;
	     index < ZC_COUNTOF(known_features);
	     index++) {
		if (strlen(known_features[index].name) != length)
			continue;

		different = strncmp(known_features[index].name, stem, length);
		if (different != 0)
			continue;

		/* The feature is there from its edition; as an extension, from the edition that takes it. */
		if (standard >= known_features[index].feature_from)
			return 1;
		if (extension != 0 && standard >= known_features[index].extension_from)
			return 1;

		return 0;
	}

	/* Reports that the compiler has no feature of that name. */
	return 0;
}

/*
 * Parses a conditional expression (lowest precedence): logical-or, or
 * logical-or ? conditional : conditional.  Only the chosen arm is
 * evaluated; the other is parsed without diagnostics for its values.
 */
static int
parse_conditional(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	struct pp_value condition;
	struct pp_value taken;
	struct pp_value other;
	int saved;
	int truth;
	int status;
	int closed;

	/* Bounds the nesting. */
	status = enter_nest(state);
	if (status < 0)
		return -1;

	/* Parses the controlling operand. */
	status = parse_binary(state, 1, &condition);
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* Without a '?' the expression is the operand. */
	if (state->position >= state->count || !is_punctuator_token(&state->tokens[state->position], "?")) {
		*value = condition;
		state->depth--;
		return 0;
	}

	state->position++;
	saved = state->evaluating;
	truth = 0;
	if (condition.bits != 0)
		truth = 1;

	/* Parses the arm taken when the condition is true. */
	state->evaluating = saved && truth;
	status = parse_conditional(state, &taken);
	state->evaluating = saved;
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* The ':' separates the arms. */
	closed = 0;
	if (state->position < state->count)
		closed = is_punctuator_token(&state->tokens[state->position], ":");
	if (closed == 0) {
		zc_error(state->pp->diag, &state->loc, "'?' without following ':' in preprocessor expression");
		state->depth--;
		return -1;
	}

	state->position++;

	/* Parses the arm taken when the condition is false. */
	state->evaluating = saved && !truth;
	status = parse_conditional(state, &other);
	state->evaluating = saved;
	if (status < 0) {
		state->depth--;
		return -1;
	}

	/* The arms have one type, found by the usual arithmetic conversions. */
	usual_conversions(&taken, &other);
	if (truth != 0)
		*value = taken;
	else
		*value = other;

	state->depth--;

	/* Succeeded: *value is the chosen arm. */
	return 0;
}

/*
 * Precedence climbing over the C90 binary operators: parses an operand,
 * then every operator at or above precedence together with its right operand.
 */
static int
parse_binary(
	struct pp_expr_state *state,
	int precedence,
	struct pp_value *value)
{
	struct pp_value left;
	struct pp_value right;
	struct pp_value result;
	const struct pp_token *token;
	const struct pp_operator_row *row;
	int saved;
	int status;
	int right_precedence;

	/* Parses the left operand. */
	status = parse_unary(state, &left);
	if (status < 0)
		return -1;

	/* Takes each following operator that binds at least as tightly as asked. */
	for (;;) {
		if (state->position >= state->count)
			break;

		token = &state->tokens[state->position];
		if (token->kind != PP_TOKEN_PUNCTUATOR)
			break;

		right_precedence = binary_precedence(token->spelling);
		if (right_precedence == 0 || right_precedence < precedence)
			break;

		row = find_operator(token->spelling);
		state->position++;

		/* && and || do not evaluate a right operand that cannot change the result. */
		saved = state->evaluating;
		if (row->op == OP_LOGICAL_AND && left.bits == 0)
			state->evaluating = 0;
		if (row->op == OP_LOGICAL_OR && left.bits != 0)
			state->evaluating = 0;

		/* Parses the right operand: operators of a higher precedence only, since all are left associative. */
		status = parse_binary(state, right_precedence + 1, &right);
		state->evaluating = saved;
		if (status < 0)
			return -1;

		/* Combines the two. */
		status = apply_operator(state, token, row->op, left, right, &result);
		if (status < 0)
			return -1;

		left = result;
	}

	*value = left;

	/* Succeeded: *value is the operand or the combined operators. */
	return 0;
}

/* Parses a unary expression: + - ~ ! and a primary. */
static int
parse_unary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	struct pp_value operand;
	const struct pp_token *token;
	enum zc_int_status int_status;
	uint64_t bits;
	char first;
	int status;

	/* Without an operand there is nothing to parse. */
	if (state->position >= state->count) {
		zc_error(state->pp->diag, &state->loc, "expression expected in preprocessor expression");
		return -1;
	}

	token = &state->tokens[state->position];

	/* Anything but a unary operator is a primary expression. */
	first = '\0';
	if (token->kind == PP_TOKEN_PUNCTUATOR && token->length == 1)
		first = token->spelling[0];
	if (first != '+' && first != '-' && first != '~' && first != '!') {
		status = parse_primary(state, value);
		return status;
	}

	/* Bounds the nesting, then parses the operand. */
	status = enter_nest(state);
	if (status < 0)
		return -1;

	state->position++;
	status = parse_unary(state, &operand);
	state->depth--;
	if (status < 0)
		return -1;

	/* Applies the operator; the type of the operand is kept except for !, which is a signed 0 or 1. */
	*value = operand;
	if (first == '-') {
		int_status = zc_int_binary(ZC_INT_SUB, 0, operand.bits, 64, !operand.is_unsigned, &bits);
		if (int_status == ZC_INT_OVERFLOW)
			note_overflow(state, token);
		value->bits = bits;
	} else if (first == '~') {
		value->bits = ~operand.bits;
	} else if (first == '!') {
		value->bits = 0;
		if (operand.bits == 0)
			value->bits = 1;
		value->is_unsigned = 0;
	}

	/* Succeeded: *value is the operator's result. */
	return 0;
}

/*
 * Parses a constant, a name (0, or 1 for true in C23) or a parenthesized expression.
 *
 * Values referenced: [C23] 6.10.2 paragraph 13 (true is the pp-number 1, every
 * other identifier, false included, is 0).
 */
static int
parse_primary(
	struct pp_expr_state *state,
	struct pp_value *value)
{
	const struct pp_token *token;
	int status;
	int closed;
	int different;

	/* Without a token an operand is missing. */
	if (state->position >= state->count) {
		zc_error(state->pp->diag, &state->loc, "expression expected in preprocessor expression");
		return -1;
	}

	token = &state->tokens[state->position];

	/* A number, a character constant or a name is one token. */
	if (token->kind == PP_TOKEN_PP_NUMBER) {
		state->position++;
		status = integer_constant(state, token, value);
		return status;
	}

	if (token->kind == PP_TOKEN_CHAR_CONSTANT) {
		state->position++;
		status = char_constant(state, token, value);
		return status;
	}

	if (token->kind == PP_TOKEN_IDENTIFIER) {
		/* An identifier that is not a macro is 0 (C90 6.8.1), keywords and sizeof included; in C23 true is 1. */
		state->position++;
		value->bits = 0;
		value->is_unsigned = 0;
		if (state->pp->options->standard >= PP_STD_C23) {
			different = strcmp(token->spelling, "true");
			if (different == 0)
				value->bits = 1;
		}

		return 0;
	}

	if (token->kind == PP_TOKEN_STRING_LITERAL) {
		zc_error(state->pp->diag, &token->loc, "string literal in preprocessor expression");
		return -1;
	}

	/* A parenthesis opens a nested expression. */
	closed = 0;
	if (is_punctuator_token(token, "(")) {
		status = enter_nest(state);
		if (status < 0)
			return -1;

		state->position++;
		status = parse_conditional(state, value);
		state->depth--;
		if (status < 0)
			return -1;

		if (state->position < state->count)
			closed = is_punctuator_token(&state->tokens[state->position], ")");
		if (closed == 0) {
			zc_error(state->pp->diag, &token->loc, "missing ')' in preprocessor expression");
			return -1;
		}

		state->position++;
		return 0;
	}

	/* Everything else cannot start an operand. */
	zc_error(state->pp->diag, &token->loc, "token \"%s\" is not valid in a preprocessor expression", token->spelling);
	return -1;
}

/*
 * Converts an integer pp-number with its suffix.
 *
 * From C23 on the digit separators of the number are checked and left out
 * first (the quote between two digits), then the digits are converted as
 * convert_integer does.
 *
 * Values referenced: [C23] 6.4.4.2 paragraph 1 (the digit separator ' between
 * two digits of a decimal, octal, hexadecimal or binary constant) and
 * paragraph 2 (separators are ignored for the value).
 */
static int
integer_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	struct pp_token plain;
	const char *quote;
	char *digits;
	size_t kept;
	int status;

	/* Before C23 a quote is no part of a number, and a number without one needs no cleaning. */
	if (state->pp->options->standard < PP_STD_C23) {
		status = convert_integer(state, token, value);
		return status;
	}

	quote = memchr(token->spelling, '\'', token->length);
	if (quote == NULL) {
		status = convert_integer(state, token, value);
		return status;
	}

	/* Removes the separators, after checking that each stands between two digits. */
	digits = zc_xmalloc(token->length + 1);
	status = strip_digit_separators(state, token, digits, &kept);
	if (status < 0) {
		free(digits);
		return -1;
	}

	/* Converts the number as if it had been written without them. */
	plain = *token;
	plain.spelling = digits;
	plain.length = kept;
	status = convert_integer(state, &plain, value);
	free(digits);

	/* Reports whether the number was well formed. */
	if (status < 0)
		return -1;

	/* Succeeded: *value is the constant. */
	return 0;
}

/*
 * Copies the spelling of a number without its digit separators into plain.
 *
 * Each quote must stand between two digits of the number's own digits (not
 * the prefix 0x or 0b, not a suffix): 0x'1, 1'u and 1'' are errors.  Returns
 * 0 with the length in *kept (plain is NUL-terminated and has room for the
 * spelling), or -1 after a diagnostic.
 *
 * Values referenced: [C23] 6.4.4.2 paragraph 1 (decimal-constant,
 * octal-constant, hexadecimal-digit-sequence and binary-constant allow ' only
 * before a digit) and paragraph 3 (0x'FFFF'FFFF is invalid).
 */
static int
strip_digit_separators(
	struct pp_expr_state *state,
	const struct pp_token *token,
	char *plain,
	size_t *kept)
{
	const char *text;
	size_t length;
	size_t start;
	size_t index;
	size_t out;
	int is_hex;
	int before;
	int after;

	text = token->spelling;
	length = token->length;

	/* The digits start after a 0x or 0b prefix; a separator cannot come before the first digit. */
	is_hex = 0;
	start = 0;
	if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		is_hex = 1;
		start = 2;
	} else if (length >= 2 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) {
		start = 2;
	}

	/* Copies every character but the separators, which must be between two digits. */
	out = 0;
	for (index = 0; index < length; index++) {
		if (text[index] != '\'') {
			plain[out] = text[index];
			out++;
			continue;
		}

		/* The character before the separator must be a digit of the number, and the one after it too. */
		before = 0;
		if (index > start)
			before = is_number_digit(text[index - 1], is_hex);

		after = 0;
		if (index + 1 < length)
			after = is_number_digit(text[index + 1], is_hex);

		if (before == 0 || after == 0) {
			zc_error(state->pp->diag, &token->loc, "invalid digit separator in \"%s\"", text);
			return -1;
		}
	}

	plain[out] = '\0';
	*kept = out;

	/* Succeeded: the digits without their separators. */
	return 0;
}

/* Tells whether a character is a digit of a number: 0 to 9, and a to f when the number is hexadecimal. */
static int
is_number_digit(
	int character,
	int is_hex)
{
	/* The decimal digits are digits in every base. */
	if (character >= '0' && character <= '9')
		return 1;

	/* The letters a to f are digits only of a hexadecimal number. */
	if (is_hex != 0 && character >= 'a' && character <= 'f')
		return 1;
	if (is_hex != 0 && character >= 'A' && character <= 'F')
		return 1;

	/* Nothing else is. */
	return 0;
}

/*
 * Converts an integer pp-number with its suffix, separators already removed.
 *
 * The digits are decimal, octal (leading 0), hexadecimal (0x) or binary
 * (0b, in every standard, pedantic before C23); the suffix is u, l, ul, lu,
 * and ll, ull, llu of the extension E1, and in C23 wb and uwb (and their
 * spellings with the u after or in capitals).  The type is unsigned with a
 * u, or when the value does not fit a signed 64 bits.
 *
 * Values referenced: [C23] 6.4.4.2 paragraphs 1, 4 and 6 (the binary prefix
 * 0b, the suffixes including the bit-precise wb) and 6.10.2 paragraph 13
 * (every integer type of a #if expression is intmax_t or uintmax_t).
 */
static int
convert_integer(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	const char *text;
	size_t length;
	size_t start;
	size_t end;
	size_t index;
	unsigned base;
	unsigned u_count;
	unsigned l_count;
	unsigned wb_count;
	uint64_t parsed;
	int is_hex;
	int has_dot;
	int has_exponent;
	int bad_suffix;
	int pair;
	int status;
	char letter;

	text = token->spelling;
	length = token->length;

	/* Chooses the base from the prefix. */
	is_hex = 0;
	base = 10;
	start = 0;
	if (length >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X')) {
		is_hex = 1;
		base = 16;
		start = 2;
	} else if (length >= 2 && text[0] == '0' && (text[1] == 'b' || text[1] == 'B')) {
		base = 2;
		start = 2;
	} else if (length >= 2 && text[0] == '0') {
		base = 8;
		start = 1;
	}

	/* A binary constant is an extension before C23. */
	if (base == 2 && state->pp->options->standard < PP_STD_C23 && state->pp->options->pedantic != 0) {
		if (state->pp->options->pedantic_errors != 0) {
			zc_error(state->pp->diag, &token->loc, "binary constants are a C23 feature");
			return -1;
		}

		zc_warning(state->pp->diag, &token->loc, "binary constants are a C23 feature");
	}

	/* A decimal point or an exponent makes the number floating, which #if cannot use. */
	has_dot = 0;
	has_exponent = 0;
	for (index = 0; index < length; index++) {
		if (text[index] == '.')
			has_dot = 1;
		if (is_hex == 0 && (text[index] == 'e' || text[index] == 'E'))
			has_exponent = 1;
	}

	if (has_dot != 0 || has_exponent != 0) {
		zc_error(state->pp->diag, &token->loc, "floating constant in preprocessor expression");
		return -1;
	}

	/* Finds where the digits end. */
	end = start;
	while (end < length) {
		letter = text[end];
		if (letter >= '0' && letter <= '9') {
			end++;
		} else if (is_hex != 0 && ((letter >= 'a' && letter <= 'f') || (letter >= 'A' && letter <= 'F'))) {
			end++;
		} else {
			break;
		}
	}

	/* A number with no digits, or an octal number with an 8 or 9, is malformed. */
	if (end == start && base != 8) {
		zc_error(state->pp->diag, &token->loc, "invalid integer constant \"%s\"", text);
		return -1;
	}

	if (base == 8) {
		for (index = start; index < end; index++) {
			if (text[index] > '7') {
				zc_error(state->pp->diag, &token->loc, "invalid digit \"%c\" in octal constant", text[index]);
				return -1;
			}
		}
	}

	if (base == 2) {
		for (index = start; index < end; index++) {
			if (text[index] > '1') {
				zc_error(state->pp->diag, &token->loc, "invalid digit \"%c\" in binary constant", text[index]);
				return -1;
			}
		}
	}

	/* Reads the suffix: at most one u and one l or two adjacent l of the same case; in C23 wb or WB instead of the l. */
	u_count = 0;
	l_count = 0;
	wb_count = 0;
	bad_suffix = 0;
	index = end;
	while (index < length) {
		letter = text[index];
		if (letter == 'u' || letter == 'U') {
			u_count++;
		} else if (letter == 'l' || letter == 'L') {
			l_count++;
		} else if (state->pp->options->standard >= PP_STD_C23 &&
		           index + 1 < length &&
		           ((letter == 'w' && text[index + 1] == 'b') || (letter == 'W' && text[index + 1] == 'B'))) {
			wb_count++;
			index++;
		} else {
			bad_suffix = 1;
		}

		index++;
	}

	if (u_count > 1 || l_count > 2 || wb_count > 1)
		bad_suffix = 1;

	/* The bit-precise suffix takes no l, since it is a type of its own. */
	if (wb_count != 0 && l_count != 0)
		bad_suffix = 1;

	if (l_count == 2) {
		pair = 0;
		for (index = end; index + 1 < length; index++) {
			if ((text[index] == 'l' && text[index + 1] == 'l') || (text[index] == 'L' && text[index + 1] == 'L'))
				pair = 1;
		}

		if (pair == 0)
			bad_suffix = 1;
	}

	if (bad_suffix != 0) {
		zc_error(state->pp->diag, &token->loc, "invalid suffix \"%s\" on integer constant", text + end);
		return -1;
	}

	/* A long long suffix is an extension in C90 (C99 6.4.4.1 has it), reported only there. */
	if (l_count == 2 && state->pp->options->pedantic != 0 && state->pp->options->standard == PP_STD_C89) {
		if (state->pp->options->pedantic_errors != 0) {
			zc_error(state->pp->diag, &token->loc, "'long long' integer constant in preprocessor expression");
			return -1;
		}

		zc_warning(state->pp->diag, &token->loc, "'long long' integer constant in preprocessor expression");
	}

	/* Reads the value. */
	if (end == start) {
		/* A lone 0, whose "digits" are the prefix itself. */
		parsed = 0;
	} else if (base == 2) {
		/* The number library reads the bases 8, 10 and 16, so the bits of a binary constant are gathered here. */
		parsed = 0;
		for (index = start; index < end; index++) {
			if (parsed > (UINT64_MAX >> 1)) {
				zc_error(state->pp->diag, &token->loc, "integer constant \"%s\" is too large", text);
				return -1;
			}

			parsed = (parsed << 1) | (uint64_t)(text[index] - '0');
		}
	} else {
		status = zc_int_parse(text + start, end - start, base, &parsed);
		if (status != 0) {
			zc_error(state->pp->diag, &token->loc, "integer constant \"%s\" is too large", text);
			return -1;
		}
	}

	/* A u suffix, or a value that no signed 64-bit number holds, makes the constant unsigned. */
	value->bits = parsed;
	value->is_unsigned = 0;
	if (u_count != 0 || parsed > INT64_MAX)
		value->is_unsigned = 1;

	/* Succeeded: *value is the constant. */
	return 0;
}

/*
 * Converts a character constant as the front end does.
 *
 * A narrow constant of one character has the value of that byte as the
 * target's char (signed or unsigned) widened to int; one of several
 * characters is the bytes taken big endian into 32 bits, always warned
 * about, and warned about again when it has more characters than an int
 * has bytes (the extra characters shift the first ones out).  A wide constant
 * has the value of its first element as the target's wchar_t, an element
 * being an escape's value or a UTF-8 sequence's code point.  A u constant
 * is one UTF-16 code unit (a character above FFFF has two, of which the
 * first is the value, with a warning before C23 and an error in C23), a U
 * constant is one code point and a C23 u8 constant is one UTF-8 code unit.
 * In a #if line the value is read as a 64-bit integer whose signedness is
 * that of the type of the constant: the u, U and u8 constants are unsigned,
 * an L constant has the signedness of wchar_t and the others are signed.
 *
 * Values referenced: [C23] 6.4.4.5 paragraphs 10 and 12 (a UTF-8 character
 * constant has one character and has type char8_t, which is unsigned),
 * [C23] 6.10.2 (in #if every integer type behaves as intmax_t or uintmax_t),
 * [C17] 6.4.4.4 paragraph 11 (a u character that needs two code units is
 * implementation-defined).
 */
static int
char_constant(
	struct pp_expr_state *state,
	const struct pp_token *token,
	struct pp_value *value)
{
	const struct zc_target *target;
	const char *text;
	struct char_elements elements;
	enum char_kind kind;
	size_t index;
	size_t end;
	uint64_t element;
	uint64_t limit;
	uint64_t first;
	int char_is_signed;
	int wchar_is_signed;
	int is_pair;
	int status;

	target = state->pp->options->target;
	text = token->spelling;

	/* Without a target the types are those of the first one, where char and wchar_t are signed. */
	char_is_signed = 1;
	wchar_is_signed = 1;
	if (target != NULL) {
		char_is_signed = target->char_is_signed;
		wchar_is_signed = target->wchar_is_signed;
	}

	/* Skips the prefix, and the opening quote below; the closing quote ends the body. */
	kind = CHAR_KIND_PLAIN;
	index = 0;
	if (text[0] == 'L') {
		kind = CHAR_KIND_WIDE;
		index = 1;
	} else if (text[0] == 'u' && text[1] == '8') {
		kind = CHAR_KIND_UTF8;
		index = 2;
	} else if (text[0] == 'u') {
		kind = CHAR_KIND_UTF16;
		index = 1;
	} else if (text[0] == 'U') {
		kind = CHAR_KIND_UTF32;
		index = 1;
	}

	/* An octal or hexadecimal escape must fit the type of an element. */
	limit = CHAR_ESCAPE_MAX;
	if (kind == CHAR_KIND_UTF16)
		limit = 0xffffUL;
	else if (kind == CHAR_KIND_WIDE || kind == CHAR_KIND_UTF32)
		limit = 0xffffffffUL;

	index++;
	end = token->length - 1;

	/* Reads the elements of the constant. */
	memset(&elements, 0, sizeof(elements));
	while (index < end) {
		if (text[index] == '\\') {
			index++;
			status = read_escape(state, token, &index, end, limit, &element);
			if (status < 0)
				return -1;

			/* A universal character name is a code point that the prefix decides how to encode. */
			if (status == 1) {
				add_code_point(&elements, kind, element);
				continue;
			}
			add_element(&elements, element);
		} else if (kind == CHAR_KIND_PLAIN || kind == CHAR_KIND_UTF8) {
			add_element(&elements, (unsigned char)text[index]);
			index++;
		} else {
			element = decode_utf8(text, &index, end);
			if (kind == CHAR_KIND_UTF16)
				add_code_point(&elements, kind, element);
			else
				add_element(&elements, element);
		}
	}

	if (elements.count == 0) {
		zc_error(state->pp->diag, &token->loc, "empty character constant");
		return -1;
	}

	first = elements.first;

	/* A UTF-8 constant has exactly one element, an unsigned code unit (char8_t). */
	if (kind == CHAR_KIND_UTF8) {
		if (elements.count > 1) {
			zc_error(state->pp->diag, &token->loc, "UTF-8 character constant has more than one character");
			return -1;
		}
		value->bits = first;
		value->is_unsigned = 1;
		return 0;
	}

	/* A u or U constant has exactly one element, an unsigned char16_t or char32_t; a surrogate pair is the one exception. */
	if (kind == CHAR_KIND_UTF16 || kind == CHAR_KIND_UTF32) {
		is_pair = 0;
		if (kind == CHAR_KIND_UTF16 && elements.count == 2 &&
		    first >= 0xd800 && first <= 0xdbff &&
		    elements.second >= 0xdc00 && elements.second <= 0xdfff)
			is_pair = 1;
		if (is_pair != 0 && state->pp->options->standard >= PP_STD_C23) {
			zc_error(state->pp->diag, &token->loc, "the character does not fit in one char16_t code unit");
			return -1;
		}
		if (is_pair != 0) {
			zc_warning(state->pp->diag, &token->loc, "the character does not fit in char16_t: its first surrogate is the value");
		} else if (elements.count > 1) {
			zc_error(state->pp->diag, &token->loc, "a character constant with a u or U prefix has more than one character");
			return -1;
		}
		value->bits = first;
		value->is_unsigned = 1;
		return 0;
	}

	/* A wide constant has exactly one element, which is a wchar_t. */
	if (kind == CHAR_KIND_WIDE) {
		if (elements.count > 1)
			zc_warning(state->pp->diag, &token->loc, "wide character constant has more than one character");

		if (wchar_is_signed != 0 && (first & 0x80000000UL) != 0) {
			value->bits = first | ((uint64_t)0xffffffffUL << 32);
			value->is_unsigned = 0;
		} else {
			value->bits = first;
			value->is_unsigned = 0;
			if (wchar_is_signed == 0)
				value->is_unsigned = 1;
		}
		return 0;
	}

	value->is_unsigned = 0;
	if (elements.count == 1) {
		/* One character: the byte as a char, widened to int. */
		value->bits = first;
		if (char_is_signed != 0 && first >= 0x80)
			value->bits = first | ~(uint64_t)0xffUL;
		return 0;
	}

	/* Several characters: the value is implementation-defined, here the bytes big endian packed into an int. */
	zc_warning(state->pp->diag, &token->loc, "multi-character character constant");
	if (elements.count > 4)
		zc_warning(state->pp->diag, &token->loc, "character constant too long for its type");

	value->bits = elements.accumulated;
	if ((elements.accumulated & 0x80000000UL) != 0)
		value->bits = (uint64_t)elements.accumulated | ((uint64_t)0xffffffffUL << 32);

	/* Succeeded: *value is the constant. */
	return 0;
}

/* Adds one element to a character constant, keeping the first two and the low bytes packed big endian. */
static void
add_element(
	struct char_elements *elements,
	uint64_t element)
{
	if (elements->count == 0)
		elements->first = element;
	else if (elements->count == 1)
		elements->second = element;
	elements->accumulated = (elements->accumulated << 8) | (uint32_t)(element & 0xff);
	elements->count++;
}

/*
 * Adds the elements of one code point to a character constant as the prefix
 * encodes it: one element for L and U, one or two UTF-16 code units for u,
 * and the UTF-8 bytes for no prefix and u8.
 */
static void
add_code_point(
	struct char_elements *elements,
	enum char_kind kind,
	uint64_t code_point)
{
	uint64_t offset;

	/* One element holds the code point. */
	if (kind == CHAR_KIND_WIDE || kind == CHAR_KIND_UTF32) {
		add_element(elements, code_point);
		return;
	}

	/* UTF-16: a code unit, or a pair of surrogates above FFFF. */
	if (kind == CHAR_KIND_UTF16) {
		if (code_point < 0x10000) {
			add_element(elements, code_point);
			return;
		}
		offset = code_point - 0x10000;
		add_element(elements, 0xd800 + (offset >> 10));
		add_element(elements, 0xdc00 + (offset & 0x3ff));
		return;
	}

	/* UTF-8: one to four bytes. */
	if (code_point < 0x80) {
		add_element(elements, code_point);
	} else if (code_point < 0x800) {
		add_element(elements, 0xc0 | (code_point >> 6));
		add_element(elements, 0x80 | (code_point & 0x3f));
	} else if (code_point < 0x10000) {
		add_element(elements, 0xe0 | (code_point >> 12));
		add_element(elements, 0x80 | ((code_point >> 6) & 0x3f));
		add_element(elements, 0x80 | (code_point & 0x3f));
	} else {
		add_element(elements, 0xf0 | (code_point >> 18));
		add_element(elements, 0x80 | ((code_point >> 12) & 0x3f));
		add_element(elements, 0x80 | ((code_point >> 6) & 0x3f));
		add_element(elements, 0x80 | (code_point & 0x3f));
	}
}

/*
 * Reads the escape sequence after a backslash of a character constant.
 *
 * *index is just past the backslash and is moved past the escape.  The
 * simple escapes are those of C90 6.1.3.4; an unknown one is warned about
 * and stands for the character itself.  A numeric escape must not exceed limit.
 * From C99 on a universal character name is read too.  Returns 0 with the
 * value of an element, 1 with a code point that the caller encodes by the
 * prefix of the constant, or -1 after a diagnostic.
 *
 * Values referenced: [C99] 6.4.3 (universal character names); [C23] 6.4.3
 * paragraph 2 (inside a character constant only D800 to DFFF and above
 * 10FFFF are forbidden).
 */
static int
read_escape(
	struct pp_expr_state *state,
	const struct pp_token *token,
	size_t *index,
	size_t end,
	uint64_t limit,
	uint64_t *element)
{
	const char *text;
	uint64_t result;
	unsigned count;
	unsigned digits;
	int digit;
	int character;

	text = token->spelling;

	/* A backslash must be followed by the escape. */
	if (*index >= end) {
		zc_error(state->pp->diag, &token->loc, "incomplete escape sequence in character constant");
		return -1;
	}

	character = (unsigned char)text[*index];
	(*index)++;

	/* The simple escapes. */
	switch (character) {
	case '\'':
	case '"':
	case '?':
	case '\\':
		*element = (uint64_t)character;
		return 0;
	case 'a':
		*element = 7;
		return 0;
	case 'b':
		*element = 8;
		return 0;
	case 'f':
		*element = 12;
		return 0;
	case 'n':
		*element = 10;
		return 0;
	case 'r':
		*element = 13;
		return 0;
	case 't':
		*element = 9;
		return 0;
	case 'v':
		*element = 11;
		return 0;
	default:
		break;
	}

	/* An octal escape has one to three digits. */
	if (character >= '0' && character <= '7') {
		result = (uint64_t)(character - '0');
		digits = 1;
		while (digits < 3 && *index < end && text[*index] >= '0' && text[*index] <= '7') {
			result = result * 8 + (uint64_t)(text[*index] - '0');
			(*index)++;
			digits++;
		}

		if (result > limit) {
			zc_error(state->pp->diag, &token->loc, "octal escape sequence out of range");
			return -1;
		}

		*element = result;
		return 0;
	}

	/* A hexadecimal escape has any number of digits and a value that must fit. */
	if (character == 'x') {
		result = 0;
		digits = 0;
		for (;;) {
			if (*index >= end)
				break;

			digit = (unsigned char)text[*index];
			if (digit >= '0' && digit <= '9')
				digit = digit - '0';
			else if (digit >= 'a' && digit <= 'f')
				digit = digit - 'a' + 10;
			else if (digit >= 'A' && digit <= 'F')
				digit = digit - 'A' + 10;
			else
				break;

			result = result * 16 + (uint64_t)digit;
			if (result > limit) {
				zc_error(state->pp->diag, &token->loc, "hex escape sequence out of range");
				return -1;
			}

			(*index)++;
			digits++;
		}

		if (digits == 0) {
			zc_error(state->pp->diag, &token->loc, "\\x used with no following hex digits");
			return -1;
		}

		*element = result;
		return 0;
	}

	/* A universal character name has exactly four or eight hexadecimal digits and must be allowed. */
	if ((character == 'u' || character == 'U') && state->pp->options->standard >= PP_STD_C99) {
		digits = 4;
		if (character == 'U')
			digits = 8;
		result = 0;
		for (count = 0; count < digits; count++) {
			digit = -1;
			if (*index + count < end) {
				digit = (unsigned char)text[*index + count];
				if (digit >= '0' && digit <= '9')
					digit = digit - '0';
				else if (digit >= 'a' && digit <= 'f')
					digit = digit - 'a' + 10;
				else if (digit >= 'A' && digit <= 'F')
					digit = digit - 'A' + 10;
				else
					digit = -1;
			}
			if (digit < 0) {
				zc_error(state->pp->diag, &token->loc, "incomplete universal character name");
				return -1;
			}
			result = result * 16 + (uint64_t)digit;
		}
		if ((result < 0xa0 && result != 0x24 && result != 0x40 && result != 0x60 &&
		     state->pp->options->standard < PP_STD_C23) ||
		    (result >= 0xd800 && result <= 0xdfff) || result > 0x10ffff) {
			zc_error(state->pp->diag, &token->loc, "universal character name \\%c%.*s is not allowed", character, (int)digits, text + *index);
			return -1;
		}
		*index += digits;
		*element = result;

		/* Succeeded: *element is a code point. */
		return 1;
	}

	/* Any other escape is undefined in C90; it stands for the character. */
	zc_warning(state->pp->diag, &token->loc, "unknown escape sequence '\\%c'", character);
	*element = (uint64_t)character;

	/* Succeeded: *element is the character. */
	return 0;
}

/* Returns the precedence of a binary operator, 0 when the spelling is not one. */
static int
binary_precedence(
	const char *spelling)
{
	const struct pp_operator_row *row;

	/* Looks the operator up. */
	row = find_operator(spelling);
	if (row == NULL)
		return 0;

	/* Succeeded: the operator's precedence. */
	return row->precedence;
}

/* Applies the usual arithmetic conversions of two values: if either is unsigned, both are. */
static void
usual_conversions(
	struct pp_value *left,
	struct pp_value *right)
{
	/* The signed operand takes the unsigned type; the bits stay, as in two's complement. */
	if (left->is_unsigned != 0 || right->is_unsigned != 0) {
		left->is_unsigned = 1;
		right->is_unsigned = 1;
	}
}

/*
 * Replaces each "defined X" and "defined ( X )" by 1 or 0 and expands the
 * macros of the line once; the line is replaced by the result.
 *
 * The operand of defined is not expanded.  A defined that a macro expansion
 * produces is undefined in C90 6.8.1, and is an error here.  Returns 0, or
 * -1 after a diagnostic.
 */
static int
replace_defined(
	struct pp_state *pp,
	struct zc_vec *line)
{
	const struct pp_token *tokens;
	struct pp_token *slot;
	struct zc_vec replaced;
	struct zc_vec expanded;
	struct pp_macro *macro;
	size_t count;
	size_t index;
	size_t operand;
	int parenthesized;
	int status;
	int closed;
	int failed;

	tokens = line->items;
	count = line->count;
	failed = 0;

	/* Copies the line, folding each defined operator into a number. */
	zc_vec_init(&replaced, sizeof(struct pp_token));
	index = 0;
	while (index < count && failed == 0) {
		if (tokens[index].kind != PP_TOKEN_IDENTIFIER || tokens[index].spelling != pp->name_defined) {
			slot = zc_vec_push(&replaced);
			*slot = tokens[index];
			index++;
			continue;
		}

		/* The operand is a name, or a name in parentheses. */
		operand = index + 1;
		parenthesized = 0;
		if (operand < count && is_punctuator_token(&tokens[operand], "(")) {
			parenthesized = 1;
			operand++;
		}

		if (operand >= count || tokens[operand].kind != PP_TOKEN_IDENTIFIER) {
			zc_error(pp->diag, &tokens[index].loc, "operator \"defined\" requires an identifier");
			failed = 1;
			continue;
		}

		macro = pp_macro_find(pp, tokens[operand].spelling);
		closed = 1;
		if (parenthesized != 0) {
			closed = 0;
			if (operand + 1 < count)
				closed = is_punctuator_token(&tokens[operand + 1], ")");
		}

		if (closed == 0) {
			zc_error(pp->diag, &tokens[index].loc, "missing ')' after \"defined\"");
			failed = 1;
			continue;
		}

		slot = zc_vec_push(&replaced);
		*slot = tokens[index];
		slot->kind = PP_TOKEN_PP_NUMBER;
		slot->spelling = pp_intern(pp, "0", 1);
		if (macro != NULL)
			slot->spelling = pp_intern(pp, "1", 1);
		else if (is_has_operator_name(pp, tokens[operand].spelling))
			slot->spelling = pp_intern(pp, "1", 1);
		slot->length = 1;
		slot->hide_set = 0;
		if (slot->spelling[0] == '0' || macro != NULL)
			pp_echo_use(pp, &tokens[operand].loc, tokens[operand].spelling, macro);

		index = operand + 1;
		if (parenthesized != 0)
			index++;
	}

	if (failed != 0) {
		zc_vec_free(&replaced);
		return -1;
	}

	/* Expands the macros of the whole line at once, so that an invocation may span operators. */
	status = pp_expand_line(pp, replaced.items, replaced.count, &expanded);
	zc_vec_free(&replaced);
	if (status < 0) {
		zc_vec_free(&expanded);
		return -1;
	}

	/* A defined that came out of an expansion is not an operator. */
	tokens = expanded.items;
	for (index = 0; index < expanded.count; index++) {
		if (tokens[index].kind == PP_TOKEN_IDENTIFIER && tokens[index].spelling == pp->name_defined) {
			zc_error(pp->diag, &tokens[index].loc, "\"defined\" produced by macro expansion in #if");
			zc_vec_free(&expanded);
			return -1;
		}
	}

	/* The expanded tokens replace the line. */
	zc_vec_free(line);
	*line = expanded;

	/* Succeeded: line holds the tokens of the expression. */
	return 0;
}

/* Returns the row of a binary operator by its spelling, or NULL. */
static const struct pp_operator_row *
find_operator(
	const char *spelling)
{
	size_t index;
	int different;

	/* Searches the table. */
	for (index = 0; operator_rows[index].spelling != NULL; index++) {
		different = strcmp(operator_rows[index].spelling, spelling);
		if (different == 0)
			return &operator_rows[index];
	}

	/* No binary operator has this spelling. */
	return NULL;
}

/* Tells whether a token is the punctuator text. */
static int
is_punctuator_token(
	const struct pp_token *token,
	const char *text)
{
	int different;

	/* Only a punctuator can be an operator. */
	if (token->kind != PP_TOKEN_PUNCTUATOR)
		return 0;

	/* Compares the spelling. */
	different = strcmp(token->spelling, text);
	if (different != 0)
		return 0;

	/* Succeeded: the token is that punctuator. */
	return 1;
}

/*
 * Applies a binary operator to its operands.
 *
 * The arithmetic and comparison operators use the usual conversions; a
 * shift takes the type of its left operand; && and || and the comparisons
 * give a signed 0 or 1.  A division by zero is an error where the operand
 * is evaluated; overflow and a bad shift count are warnings there.
 */
static int
apply_operator(
	struct pp_expr_state *state,
	const struct pp_token *token,
	enum pp_operator op,
	struct pp_value left,
	struct pp_value right,
	struct pp_value *result)
{
	enum zc_int_op int_op;
	enum zc_int_status int_status;
	uint64_t bits;
	int comparison;
	int truth;

	/* The logical operators look only at whether the operands are zero. */
	if (op == OP_LOGICAL_AND || op == OP_LOGICAL_OR) {
		truth = 0;
		if (op == OP_LOGICAL_AND && left.bits != 0 && right.bits != 0)
			truth = 1;
		if (op == OP_LOGICAL_OR && (left.bits != 0 || right.bits != 0))
			truth = 1;

		result->bits = (uint64_t)truth;
		result->is_unsigned = 0;
		return 0;
	}

	/* The comparisons use the common type and give a signed result. */
	if (op >= OP_LESS && op <= OP_NOT_EQUAL) {
		usual_conversions(&left, &right);
		comparison = zc_int_compare(left.bits, right.bits, !left.is_unsigned);
		truth = 0;
		if (op == OP_LESS && comparison < 0)
			truth = 1;
		if (op == OP_GREATER && comparison > 0)
			truth = 1;
		if (op == OP_LESS_EQUAL && comparison <= 0)
			truth = 1;
		if (op == OP_GREATER_EQUAL && comparison >= 0)
			truth = 1;
		if (op == OP_EQUAL && comparison == 0)
			truth = 1;
		if (op == OP_NOT_EQUAL && comparison != 0)
			truth = 1;

		result->bits = (uint64_t)truth;
		result->is_unsigned = 0;
		return 0;
	}

	/* Chooses the operation of the integer routine. */
	int_op = ZC_INT_ADD;
	switch (op) {
	case OP_MULTIPLY:
		int_op = ZC_INT_MUL;
		break;
	case OP_DIVIDE:
		int_op = ZC_INT_DIV;
		break;
	case OP_REMAINDER:
		int_op = ZC_INT_REM;
		break;
	case OP_ADD:
		int_op = ZC_INT_ADD;
		break;
	case OP_SUBTRACT:
		int_op = ZC_INT_SUB;
		break;
	case OP_SHIFT_LEFT:
		int_op = ZC_INT_SHL;
		break;
	case OP_SHIFT_RIGHT:
		int_op = ZC_INT_SHR;
		break;
	case OP_BIT_AND:
		int_op = ZC_INT_AND;
		break;
	case OP_BIT_XOR:
		int_op = ZC_INT_XOR;
		break;
	case OP_BIT_OR:
		int_op = ZC_INT_OR;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "unknown operator");
		break;
	}

	/* A shift keeps the left operand's type; the others convert both to a common one. */
	if (op != OP_SHIFT_LEFT && op != OP_SHIFT_RIGHT)
		usual_conversions(&left, &right);

	int_status = zc_int_binary(int_op, left.bits, right.bits, 64, !left.is_unsigned, &bits);
	result->bits = bits;
	result->is_unsigned = left.is_unsigned;

	/* Reports a result that C90 leaves undefined, where the operand is evaluated. */
	if (int_status == ZC_INT_DIVIDE_BY_ZERO) {
		if (state->evaluating != 0) {
			zc_error(state->pp->diag, &token->loc, "division by zero in preprocessor expression");
			return -1;
		}

		result->bits = 0;
	} else if (int_status == ZC_INT_OVERFLOW) {
		note_overflow(state, token);
	} else if (int_status == ZC_INT_BAD_SHIFT) {
		if (state->evaluating != 0)
			zc_warning(state->pp->diag, &token->loc, "shift count out of range in preprocessor expression");
	}

	/* Succeeded: *result is the operator's value. */
	return 0;
}

/*
 * Reads one source character of a wide character constant at *index and moves past it.
 *
 * A well formed UTF-8 sequence (up to four bytes, not overlong, not a
 * surrogate, not above U+10FFFF) is its code point; a byte that is not the
 * start of one is its own value, so that no byte string is an error.
 */
static uint64_t
decode_utf8(
	const char *text,
	size_t *index,
	size_t end)
{
	uint64_t code;
	uint64_t minimum;
	unsigned lead;
	unsigned length;
	unsigned position;
	unsigned next;

	lead = (unsigned char)text[*index];

	/* An ASCII byte is its own value. */
	if (lead < 0xc2 || lead > 0xf4) {
		(*index)++;
		return lead;
	}

	/* The lead byte gives the length of the sequence and its first bits. */
	if (lead < 0xe0) {
		length = 2;
		code = lead & 0x1f;
		minimum = 0x80;
	} else if (lead < 0xf0) {
		length = 3;
		code = lead & 0x0f;
		minimum = 0x800;
	} else {
		length = 4;
		code = lead & 0x07;
		minimum = 0x10000;
	}

	/* The sequence must fit in the constant. */
	if (*index + length > end) {
		(*index)++;
		return lead;
	}

	/* Each following byte is 10xxxxxx and adds six bits. */
	for (position = 1; position < length; position++) {
		next = (unsigned char)text[*index + position];
		if ((next & 0xc0) != 0x80) {
			(*index)++;
			return lead;
		}

		code = (code << 6) | (uint64_t)(next & 0x3f);
	}

	/* An overlong form, a surrogate and a value past U+10FFFF are not code points. */
	if (code < minimum || (code >= 0xd800 && code <= 0xdfff) || code > 0x10ffff) {
		(*index)++;
		return lead;
	}

	*index += length;

	/* Succeeded: the code point. */
	return code;
}

/* Counts one more level of nesting; an error past the limit. */
static int
enter_nest(
	struct pp_expr_state *state)
{
	/* A line nested this deep is not a real expression. */
	if (state->depth >= EXPR_DEPTH_MAX) {
		zc_error(state->pp->diag, &state->loc, "preprocessor expression nested more than %u deep", (unsigned)EXPR_DEPTH_MAX);
		return -1;
	}

	state->depth++;

	/* Succeeded: the level is counted. */
	return 0;
}

/* Warns that a signed result overflowed, where the operand is evaluated. */
static void
note_overflow(
	struct pp_expr_state *state,
	const struct pp_token *token)
{
	/* An operand that short-circuiting skips is not evaluated, so it cannot overflow. */
	if (state->evaluating == 0)
		return;

	zc_warning(state->pp->diag, &token->loc, "integer overflow in preprocessor expression");
}

/* Tells whether a name is one of the operators of #if that count as defined macros (C23 6.10.2 paragraph 11). */
static int
is_has_operator_name(
	const struct pp_state *pp,
	const char *name)
{
	/* The names are interned, so equal names are the same pointer. */
	if (name == pp->name_has_include)
		return 1;
	if (name == pp->name_has_embed)
		return 1;
	if (name == pp->name_has_include_next)
		return 1;
	if (name == pp->name_has_c_attribute)
		return 1;
	if (name == pp->name_has_builtin)
		return 1;
	if (name == pp->name_has_attribute)
		return 1;
	if (name == pp->name_has_feature)
		return 1;
	if (name == pp->name_has_extension)
		return 1;

	/* No other name is. */
	return 0;
}

/*
 * Finds the parenthesis that closes the one at open; 0 with its index in *close, or -1 when none does.
 */
static int
find_close_parenthesis(
	const struct pp_token *tokens,
	size_t count,
	size_t open,
	size_t *close)
{
	size_t index;
	unsigned depth;
	int is_open;
	int is_close;

	/* Walks to the matching parenthesis, counting the ones in between. */
	depth = 0;
	for (index = open; index < count; index++) {
		is_open = is_punctuator_token(&tokens[index], "(");
		is_close = is_punctuator_token(&tokens[index], ")");
		if (is_open != 0) {
			depth++;
		} else if (is_close != 0) {
			depth--;
			if (depth == 0) {
				*close = index;
				return 0;
			}
		}
	}

	/* The parentheses are not balanced. */
	return -1;
}

/*
 * Returns the name that an operand of an attribute or feature operator
 * stands for, with its length in *length.
 *
 * A name spelled with two underscores before and after it stands for the
 * plain name; the result then points into name and is not terminated.  A
 * name of only four underscores is kept as it is.
 */
static const char *
strip_name_underscores(
	const char *name,
	size_t *length)
{
	size_t size;

	/* The form __name__ stands for name. */
	size = strlen(name);
	if (size > 4 && name[0] == '_' && name[1] == '_' && name[size - 1] == '_' && name[size - 2] == '_') {
		*length = size - 4;
		return name + 2;
	}

	/* Any other name stands for itself. */
	*length = size;
	return name;
}

/*
 * Makes the number a __has_c_attribute operator stands for.
 *
 * operands are the tokens between its parentheses: an identifier, or two
 * identifiers with the :: punctuator between them (before C23 two colons).
 * result is the number token, a copy of name with its text changed.  Returns
 * 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.10.2 paragraph 9 (the pp-tokens are read as
 * an attribute token; the value is nonzero when the attribute is supported).
 */
static int
replace_c_attribute(
	struct pp_state *pp,
	const struct pp_token *operands,
	size_t operand_count,
	const struct pp_token *name,
	struct pp_token *result)
{
	const char *prefix;
	const char *attribute;
	char text[32];
	long value;
	int is_scope;
	int is_first;
	int is_second;

	prefix = NULL;
	attribute = NULL;

	/* An attribute token is an identifier, or an identifier, the scope punctuator and an identifier. */
	if (operand_count == 1 && operands[0].kind == PP_TOKEN_IDENTIFIER) {
		attribute = operands[0].spelling;
	} else if (operand_count == 3 && operands[0].kind == PP_TOKEN_IDENTIFIER && operands[2].kind == PP_TOKEN_IDENTIFIER) {
		is_scope = is_punctuator_token(&operands[1], "::");
		if (is_scope != 0) {
			prefix = operands[0].spelling;
			attribute = operands[2].spelling;
		}
	} else if (operand_count == 4 && pp->options->standard < PP_STD_C23 && operands[0].kind == PP_TOKEN_IDENTIFIER && operands[3].kind == PP_TOKEN_IDENTIFIER) {
		/* Where :: is no punctuator, the scope is two colons. */
		is_first = is_punctuator_token(&operands[1], ":");
		is_second = is_punctuator_token(&operands[2], ":");
		if (is_first != 0 && is_second != 0) {
			prefix = operands[0].spelling;
			attribute = operands[3].spelling;
		}
	}

	if (attribute == NULL) {
		zc_error(pp->diag, &name->loc, "malformed __has_c_attribute");
		return -1;
	}

	/* The value is 0 for an attribute that is not supported. */
	value = pp_c_attribute_value(prefix, attribute, pp->options->standard);
	strcpy(text, "0");
	if (value != 0)
		sprintf(text, "%ldL", value);

	/* The number takes the place of the operator. */
	*result = *name;
	result->kind = PP_TOKEN_PP_NUMBER;
	result->length = strlen(text);
	result->spelling = pp_intern(pp, text, result->length);
	result->hide_set = 0;

	/* Succeeded: *result is the number. */
	return 0;
}

/*
 * Replaces every __has_include, __has_embed, __has_c_attribute, __has_builtin, __has_attribute, __has_feature and __has_extension operator of a #if line by its value; 0, or -1 after a diagnostic.
 *
 * It runs before the macros of the line are expanded, so that the operand
 * of __has_include is the header as it is written.  The operand of defined
 * is left as it is: defined __has_include is 1.
 *
 * When expanded is not 0 it runs again on the line the macros made, for an
 * operator that came out of an expansion, as gcc and clang take it.  Then
 * __has_include and __has_embed are left as they are, since the header
 * names of the line are no longer as written.
 *
 * Procedure referenced: [C23] 6.10.2 paragraphs 5 to 9 and 11.
 */
static int
replace_has_operators(
	struct pp_state *pp,
	struct zc_vec *line,
	int expanded)
{
	const struct pp_token *tokens;
	const struct pp_token *token;
	struct pp_token *slot;
	struct pp_token result;
	struct zc_vec replaced;
	size_t count;
	size_t index;
	size_t close;
	size_t operand_count;
	long embed_value;
	int found;
	int extension;
	int status;
	int is_operator;
	int is_open;
	int failed;

	tokens = line->items;
	count = line->count;
	failed = 0;

	/* Copies the line, folding each operator into a number. */
	zc_vec_init(&replaced, sizeof(struct pp_token));
	index = 0;
	while (index < count && failed == 0) {
		token = &tokens[index];

		/* A token that is no name is kept. */
		if (token->kind != PP_TOKEN_IDENTIFIER) {
			slot = zc_vec_push(&replaced);
			*slot = *token;
			index++;
			continue;
		}

		/* The operand of defined is a name, even when it is one of the operators: it is copied as it is. */
		if (token->spelling == pp->name_defined) {
			slot = zc_vec_push(&replaced);
			*slot = *token;
			index++;
			if (index < count) {
				is_open = is_punctuator_token(&tokens[index], "(");
				if (is_open != 0) {
					slot = zc_vec_push(&replaced);
					*slot = tokens[index];
					index++;
				}
			}

			if (index < count && tokens[index].kind == PP_TOKEN_IDENTIFIER) {
				slot = zc_vec_push(&replaced);
				*slot = tokens[index];
				index++;
			}

			continue;
		}

		/* A name that is none of the operators is kept; after the expansion, so are __has_include and __has_embed. */
		is_operator = is_has_operator_name(pp, token->spelling);
		if (expanded != 0 && (token->spelling == pp->name_has_include || token->spelling == pp->name_has_include_next || token->spelling == pp->name_has_embed))
			is_operator = 0;
		if (is_operator == 0) {
			slot = zc_vec_push(&replaced);
			*slot = *token;
			index++;
			continue;
		}

		/* An operator is followed by its operand in parentheses. */
		is_open = 0;
		if (index + 1 < count)
			is_open = is_punctuator_token(&tokens[index + 1], "(");
		if (is_open == 0) {
			zc_error(pp->diag, &token->loc, "%s requires parentheses", token->spelling);
			failed = 1;
			continue;
		}

		status = find_close_parenthesis(tokens, count, index + 1, &close);
		if (status < 0) {
			zc_error(pp->diag, &token->loc, "missing ')' after %s", token->spelling);
			failed = 1;
			continue;
		}

		/* Works out the operator's value from the tokens between the parentheses. */
		operand_count = close - (index + 2);
		result = *token;
		result.kind = PP_TOKEN_PP_NUMBER;
		result.hide_set = 0;
		if (token->spelling == pp->name_has_include || token->spelling == pp->name_has_include_next) {
			found = 0;
			status = pp_has_include(pp, &tokens[index + 2], operand_count, token->spelling == pp->name_has_include_next, &found);
			if (status < 0) {
				failed = 1;
				continue;
			}

			result.spelling = pp_intern(pp, "0", 1);
			if (found != 0)
				result.spelling = pp_intern(pp, "1", 1);
			result.length = 1;
		} else if (token->spelling == pp->name_has_embed) {
			/* The value is one of the three the predefined macros name: 0, 1 or 2. */
			embed_value = 0;
			status = pp_has_embed(pp, &tokens[index + 2], operand_count, &embed_value);
			if (status < 0) {
				failed = 1;
				continue;
			}

			result.spelling = pp_intern(pp, "0", 1);
			if (embed_value == 1)
				result.spelling = pp_intern(pp, "1", 1);
			else if (embed_value == 2)
				result.spelling = pp_intern(pp, "2", 1);
			result.length = 1;
		} else if (token->spelling == pp->name_has_builtin) {
			/* The operand is one name, which is not expanded. */
			if (operand_count != 1 || tokens[index + 2].kind != PP_TOKEN_IDENTIFIER) {
				zc_error(pp->diag, &token->loc, "malformed __has_builtin");
				failed = 1;
				continue;
			}

			found = pp_builtin_value(tokens[index + 2].spelling);
			result.spelling = pp_intern(pp, "0", 1);
			if (found != 0)
				result.spelling = pp_intern(pp, "1", 1);
			result.length = 1;
		} else if (token->spelling == pp->name_has_attribute) {
			/* The operand is one name, which is not expanded. */
			if (operand_count != 1 || tokens[index + 2].kind != PP_TOKEN_IDENTIFIER) {
				zc_error(pp->diag, &token->loc, "malformed __has_attribute");
				failed = 1;
				continue;
			}

			found = pp_gnu_attribute_value(tokens[index + 2].spelling);
			result.spelling = pp_intern(pp, "0", 1);
			if (found != 0)
				result.spelling = pp_intern(pp, "1", 1);
			result.length = 1;
		} else if (token->spelling == pp->name_has_feature || token->spelling == pp->name_has_extension) {
			/* The operand is one name, which is not expanded; -pedantic-errors makes every extension an error, so __has_extension is __has_feature there. */
			if (operand_count != 1 || tokens[index + 2].kind != PP_TOKEN_IDENTIFIER) {
				zc_error(pp->diag, &token->loc, "malformed %s", token->spelling);
				failed = 1;
				continue;
			}

			extension = 0;
			if (token->spelling == pp->name_has_extension && pp->options->pedantic_errors == 0)
				extension = 1;
			found = pp_feature_value(tokens[index + 2].spelling, extension, pp->options->standard);
			result.spelling = pp_intern(pp, "0", 1);
			if (found != 0)
				result.spelling = pp_intern(pp, "1", 1);
			result.length = 1;
		} else {
			status = replace_c_attribute(pp, &tokens[index + 2], operand_count, token, &result);
			if (status < 0) {
				failed = 1;
				continue;
			}
		}

		slot = zc_vec_push(&replaced);
		*slot = result;
		index = close + 1;
	}

	if (failed != 0) {
		zc_vec_free(&replaced);
		return -1;
	}

	/* The folded tokens replace the line. */
	zc_vec_free(line);
	*line = replaced;

	/* Succeeded: line holds the tokens of the expression with the operators replaced. */
	return 0;
}

/*
 * Replaces a __has_c_attribute, __has_builtin, __has_attribute,
 * __has_feature or __has_extension operator met outside #if and #elif by
 * its value; 1 if name is one of them, 0 if not.
 *
 * Procedure referenced: [C23] 6.10.2 paragraph 9 (the value of
 * __has_c_attribute); gcc and clang replace these operators in the text as
 * well, as built-in function-like macros.
 */
int
pp_expand_has_operator(
	struct pp_state *pp,
	const struct pp_token *name)
{
	struct zc_vec line;
	struct pp_token token;
	struct pp_token *slot;
	unsigned depth;
	int found;
	int saved;
	int status;

	/* __has_include and __has_embed are left as they are, as replace_has_operators leaves them after an expansion. */
	status = is_has_operator_name(pp, name->spelling);
	if (status == 0 || name->spelling == pp->name_has_include || name->spelling == pp->name_has_include_next || name->spelling == pp->name_has_embed)
		return 0;

	/* Gathers the operator and its parenthesized operand as a line of their own; the operand is not expanded. */
	zc_vec_init(&line, sizeof(struct pp_token));
	slot = zc_vec_push(&line);
	*slot = *name;
	saved = pp->collecting_arguments;
	depth = 0;
	for (;;) {
		found = pp_read_raw(pp, &token);

		/* The end of the text, of the expanded tokens or of a pragma line ends the operand, and is put back for the reader. */
		if (found == 0)
			break;
		if (token.kind == PP_TOKEN_END || token.kind == PP_TOKEN_PRAGMA_BEGIN || token.kind == PP_TOKEN_PRAGMA_END || (token.flags & PP_TOKEN_PRAGMA) != 0) {
			pp_unread(pp, &token, 1);
			break;
		}

		/* Anything but an open parenthesis right after the name is not part of the operator. */
		status = is_punctuator_token(&token, "(");
		if (depth == 0 && status == 0) {
			pp_unread(pp, &token, 1);
			break;
		}

		/* A directive line inside the operand is refused, as inside the arguments of a macro. */
		pp->collecting_arguments = 1;
		slot = zc_vec_push(&line);
		*slot = token;
		if (status != 0)
			depth++;
		status = is_punctuator_token(&token, ")");
		if (status != 0) {
			depth--;
			if (depth == 0)
				break;
		}
	}

	pp->collecting_arguments = saved;

	/* Folds the operator as #if does, which diagnoses a malformed one; the number is read next in its place. */
	status = replace_has_operators(pp, &line, 1);
	if (status == 0 && line.count == 1) {
		slot = zc_vec_at(&line, 0);
		pp_unread(pp, slot, 1);
	}

	zc_vec_free(&line);

	/* Succeeded: the operator was consumed. */
	return 1;
}
