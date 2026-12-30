/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Declarations (C90 6.5, 6.7): declaration specifiers, declarators and type
 * names, struct, union and enum specifiers, function definitions in both
 * the prototype and the old identifier-list form, linkage and
 * redeclaration, and _Static_assert.
 *
 * A declarator is read as written (pointers, a name or a nested declarator,
 * suffixes) and then turned into a type from the inside out.  The
 * typedef-name rule decides whether an identifier starts a declaration.
 *
 * Every declaration creates a symbol in the innermost scope.  An identifier
 * with linkage also has one translation-unit-wide entity, which the first
 * declaration of the name creates and every later declaration points to;
 * the entity carries the type merged from all of them and the facts about
 * definitions.  The parameters of a function are declared in a prototype
 * scope while the parameter list is read and again, from the same symbols,
 * when the function has a body, so the body sees them in its outermost
 * scope.
 *
 * In the syntax-only mode an operand that needs a constant expression (an
 * array length, a bit-field width, an enumerator value, an assertion) is
 * read without the expression parser: a single integer literal gives its
 * value, anything else is skipped and left unevaluated.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "fe/fe_omp.h"

/* No storage class may be written (members and type names). */
#define DECL_STORAGE_NONE		0

/* Any storage class may be written (declarations). */
#define DECL_STORAGE_ANY		1

/* Only register may be written (parameters). */
#define DECL_STORAGE_REGISTER		2

/* The largest alignment _Alignas may request (the page size of the targets). */
#define ALIGNAS_LIMIT			4096U

/* The largest alignment an object of automatic storage can have: the stack slots of every target are laid out at 16 at most. */
#define AUTOMATIC_ALIGN_LIMIT		16U

/*
 * The type-specifier words a declaration-specifiers sequence counts.
 */
enum fe_spec_word {
	FE_SPEC_VOID, FE_SPEC_CHAR, FE_SPEC_SHORT, FE_SPEC_INT, FE_SPEC_LONG,
	FE_SPEC_FLOAT, FE_SPEC_DOUBLE, FE_SPEC_SIGNED, FE_SPEC_UNSIGNED, FE_SPEC_BOOL,
	FE_SPEC_COMPLEX,		/* C99 _Complex */
	FE_SPEC_BITINT,			/* C23 _BitInt ( N ) */
	FE_SPEC_INT128,			/* GNU __int128 */
	FE_SPEC_COUNT
};

/*
 * What a declaration-specifiers sequence said, before it becomes a type.
 */
struct fe_declspec {
	enum fe_storage storage;
	unsigned storage_count;		/* more than one is an error (6.5.1) */
	unsigned quals;
	int is_inline;
	int is_noreturn;		/* C11 _Noreturn */
	int is_thread_local;		/* C11 _Thread_local */
	unsigned alignas;		/* C11 _Alignas: largest requested alignment, 0 none */
	unsigned counts[FE_SPEC_COUNT];	/* how many times each type-specifier word appeared */
	uint64_t bitint_value;		/* the value of N of the last _BitInt ( N ) written; read when the width is known */
	int bitint_known;		/* N was evaluated (it is not in the syntax-only mode) */
	int bitint_bad;			/* the operand of _BitInt was refused and has been reported */
	const struct fe_type *named;	/* struct/union/enum specifier, typedef-name, or __builtin_va_list */
	int has_type_word;		/* any type specifier seen (decides the typedef-name rule) */
	int names_tag;			/* named is what a struct, union or enum specifier written here names, not a typedef name or a typeof */
	int has_member_list;		/* a struct or union specifier written here has a member list of its own, so without a tag it declares an unnamed member */
	int has_auto;			/* C23: auto was written; it stands with another storage class, and with no type specifier it asks for the type to be inferred (C23 6.7.2p2, 6.7.10) */
	int is_auto_type;		/* GNU __auto_type: infers the object's type from its initializer in every C standard */
	int is_constexpr;		/* C23: constexpr was written; it stands with auto, register or static, and makes every object declared a named constant (C23 6.7.2p2, p16) */
	struct fe_expr *typeof_expr;	/* the operand expression of a typeof specifier whose type is variably modified; evaluated before the declaration (C23 6.7.3.6p4); NULL for none */
	struct fe_attrs attrs;
	struct zc_loc loc;
};

/*
 * The kinds of derivation a declarator writes.
 */
enum fe_derive_kind {
	FE_DERIVE_POINTER, FE_DERIVE_ARRAY, FE_DERIVE_FUNCTION
};

/*
 * One derivation step written in a declarator.
 */
struct fe_derive {
	enum fe_derive_kind kind;
	unsigned quals;			/* POINTER */
	struct fe_expr *length;		/* ARRAY; NULL for [] and [*]; typed once the length is not a syntax-only operand */
	int is_vla;			/* ARRAY: the length is an expression that is not constant */
	int is_star;			/* ARRAY: the size is * (C99 6.7.5.2) */
	int from_system_header;		/* ARRAY: the '[' token came from a system header */
	unsigned array_quals;		/* ARRAY: the type qualifiers written inside the brackets (C99 6.7.5.3p7) */
	int array_static;		/* ARRAY: static written inside the brackets */
	int has_star_parameter;		/* FUNCTION: a parameter wrote [*] in its declarator */
	struct zc_loc star_loc;		/* FUNCTION with has_star_parameter: the first such [ */
	struct fe_func_info *func;	/* FUNCTION */
	struct fe_symbol **param_symbols;	/* FUNCTION in a definition: the parameter objects */
	struct fe_expr **param_typeof_exprs;	/* FUNCTION in a definition: the typeof operand of each parameter's specifiers (NULL for none), same index as param_symbols */
	struct fe_expr **param_dropped_lengths;	/* FUNCTION in a definition: the size expression of the array each parameter was declared as, which the adjustment to a pointer took away (NULL for none), same index as param_symbols */
	unsigned *param_entry_order;	/* FUNCTION in an old-style definition: the parameters' indexes in the order of their declarations, each once; NULL for the order of the indexes */
	const char **identifiers;	/* FUNCTION with an identifier list (old style) */
	struct zc_loc *identifier_locs;
	unsigned identifier_count;
	struct fe_scope *prototype_scope;	/* FUNCTION: kept open for a definition, else NULL */
	struct zc_loc loc;
};

/*
 * A parsed declarator: pointers, then a name or a nested declarator, then
 * suffixes.
 */
struct fe_declarator {
	const char *name;		/* NULL when abstract */
	struct zc_loc loc;
	struct fe_derive *pointers;	/* left to right as written */
	unsigned pointer_count;
	struct fe_declarator *inner;	/* parenthesized declarator, or NULL */
	struct fe_derive *suffixes;	/* left to right as written */
	unsigned suffix_count;
	struct fe_attrs attrs;
	const char *asm_name;		/* interned; the text of an asm label written after the declarator, or NULL */
};

/*
 * For each word that can start a type-specifier combination, how many times
 * every word may appear with it (C90 6.5.2: the lists of permitted sets).
 *
 * The rows are the head words void, _Bool, char, short, float, double,
 * _BitInt, __int128 and the integer words (int, long, signed, unsigned
 * alone), in the order of enum spec_head; the columns are the words of enum
 * fe_spec_word.  signed and unsigned together are refused separately.
 *
 * Values referenced: [C90] 6.5.2 Type specifiers, the constraint list; long
 * long and _Bool are the extensions of the dialect, _Complex is C99 6.7.2;
 * [C23] 6.7.3.1p2 (_BitInt stands alone, or with signed or unsigned); GCC
 * accepts __int128 only alone, or with signed or unsigned.
 */
static const unsigned spec_allowed[9][FE_SPEC_COUNT] = {
	/* void */		{ 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 },
	/* _Bool */		{ 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0 },
	/* char */		{ 0, 1, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0 },
	/* short */		{ 0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 0, 0 },
	/* float */		{ 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0 },
	/* double */		{ 0, 0, 0, 0, 1, 0, 1, 0, 0, 0, 1, 0, 0 },
	/* _BitInt */		{ 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 1, 0 },
	/* __int128 */		{ 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 1 },
	/* integers */		{ 0, 0, 0, 1, 2, 0, 0, 1, 1, 0, 0, 0, 0 }
};

/*
 * The head word of a type-specifier combination, which picks the row of
 * spec_allowed.
 */
enum spec_head {
	SPEC_HEAD_VOID, SPEC_HEAD_BOOL, SPEC_HEAD_CHAR, SPEC_HEAD_SHORT,
	SPEC_HEAD_FLOAT, SPEC_HEAD_DOUBLE, SPEC_HEAD_BITINT, SPEC_HEAD_INT128,
	SPEC_HEAD_INTEGER
};

/*
 * The value of an enumerator while its list is read.
 *
 * The magnitude and the sign are kept apart so that every value from the
 * least signed 64 bit integer to the greatest unsigned one has exactly one
 * form; the type is the one the constant has at that point of the list.
 */
struct enum_value {
	uint64_t magnitude;
	int negative;
	const struct fe_type *type;
};

/*
 * One enumerator read from a list, kept until the enumeration is complete.
 *
 * The completion needs every value to choose the compatible type, and the
 * declared constants to give them their final type.
 */
struct enum_entry {
	const char *name;
	struct enum_value value;
	struct fe_symbol *symbol;	/* the constant declared for it, NULL when none was */
};

/*
 * The integer types the constant after a signed one is tried against, from
 * the one before it upward.
 *
 * Values referenced: [C23] 6.7.3.3p12 (a suitably sized signed integer type,
 * the bit-precise ones excluded).
 */
static const enum fe_type_kind enum_signed_ladder[3] = {FE_TY_INT, FE_TY_LONG, FE_TY_LLONG};

/*
 * The integer types the constant after an unsigned one is tried against, from
 * the one before it upward.
 *
 * Values referenced: [C23] 6.7.3.3p12 (a suitably sized unsigned integer
 * type, the bit-precise ones excluded).
 */
static const enum fe_type_kind enum_unsigned_ladder[3] = {FE_TY_UINT, FE_TY_ULONG, FE_TY_ULLONG};

/*
 * The integer types an enumeration without a fixed underlying type may be
 * compatible with, in the order of the choice: int, then unsigned int, long,
 * unsigned long, long long and unsigned long long.
 *
 * Values referenced: [C23] 6.7.3.3p13 (the choice is implementation-defined
 * and has to hold every value).
 */
static const enum fe_type_kind enum_completion_ladder[6] = {FE_TY_INT, FE_TY_UINT, FE_TY_LONG, FE_TY_ULONG, FE_TY_LLONG, FE_TY_ULLONG};

/*
 * The integer types a packed enumeration may be compatible with, from the
 * narrowest: the signed ones when an enumerator is negative, and the unsigned
 * ones otherwise.
 *
 * Values referenced: the packed attribute of GCC on an enumerated type (the
 * smallest integral type that holds every value).
 */
static const enum fe_type_kind enum_packed_signed_ladder[5] = {FE_TY_SCHAR, FE_TY_SHORT, FE_TY_INT, FE_TY_LONG, FE_TY_LLONG};
static const enum fe_type_kind enum_packed_unsigned_ladder[5] = {FE_TY_UCHAR, FE_TY_USHORT, FE_TY_UINT, FE_TY_ULONG, FE_TY_ULLONG};

static int parse_external_declaration(struct fe_ctx *ctx);
static int parse_block_declaration_body(struct fe_ctx *ctx, struct zc_vec *locals, const struct fe_attr_seq *leading, const struct fe_attrs *gnu);
static int parse_declspec(struct fe_ctx *ctx, struct fe_declspec *spec, int allow_storage, int allow_implicit);
static int parse_declspec_nested(struct fe_ctx *ctx, struct fe_declspec *spec, int allow_storage, int allow_implicit);
static const struct fe_type *declspec_type(struct fe_ctx *ctx, struct fe_declspec *spec);
static const struct fe_type *parse_struct_or_union(struct fe_ctx *ctx, enum fe_type_kind kind, int *has_member_list);
static int parse_member_declarations(struct fe_ctx *ctx, struct fe_record *record);
static const struct fe_type *parse_enum(struct fe_ctx *ctx);
static struct fe_declarator *parse_declarator(struct fe_ctx *ctx, int allow_abstract, int allow_named);
static struct fe_declarator *parse_declarator_nested(struct fe_ctx *ctx, int allow_abstract, int allow_named);
static struct fe_declarator *parse_declarator_with_label(struct fe_ctx *ctx);
static int parse_asm_string(struct fe_ctx *ctx, const char *context, int is_file_scope, const char **text);
static int parse_toplevel_asm(struct fe_ctx *ctx);
static int parse_pointers(struct fe_ctx *ctx, struct fe_declarator *declarator);
static int parse_suffixes(struct fe_ctx *ctx, struct fe_declarator *declarator);
static int parse_parameters(struct fe_ctx *ctx, struct fe_derive *derive);
static int nested_declarator_follows(struct fe_ctx *ctx, int allow_abstract);
static const struct fe_type *declarator_type(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_type *base, const struct fe_attrs *spec_attrs);
static const struct fe_type *apply_call_conv(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_attrs *spec_attrs, const struct fe_type *type);
static const struct fe_type *attach_call_conv(struct fe_ctx *ctx, const struct zc_loc *loc, unsigned call_conv, const struct fe_type *type);
static int ms_type_refused(struct fe_ctx *ctx, const struct fe_type *function_type, const struct zc_loc *loc);
static const struct fe_type *declarator_derive(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_type *base);
static const struct fe_type *apply_derive(struct fe_ctx *ctx, const struct fe_derive *derive, const struct fe_type *base);
static const struct fe_type *adjust_parameter_type(struct fe_ctx *ctx, const struct fe_type *type);
static struct fe_expr *dropped_vla_length(const struct fe_type *declared);
static struct fe_derive *declarator_last_derive(const struct fe_declarator *declarator);
static struct fe_derive *declarator_function(const struct fe_declarator *declarator);
static void check_alignas(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_type *type, enum fe_symbol_kind kind, enum fe_storage storage, const struct zc_loc *loc, const char *name);
static void check_automatic_alignment(struct fe_ctx *ctx, const struct fe_type *type, unsigned requested, const struct zc_loc *loc, const char *name);
static int check_thread_local(struct fe_ctx *ctx, enum fe_symbol_kind kind, enum fe_storage storage, int is_function, int at_file_scope, const struct zc_loc *loc, const char *name);
static const char *register_variable_name(struct fe_ctx *ctx, const char *spelling, const struct fe_type *type, const struct zc_loc *loc, const char *name);
static struct fe_symbol *declare(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_declarator *declarator, const struct fe_type *type, int is_definition, int has_initializer);
static enum fe_linkage decide_linkage(struct fe_ctx *ctx, enum fe_storage storage, int is_function, const char *name, struct fe_symbol **prior);
static int redeclare(struct fe_ctx *ctx, struct fe_symbol *prior, struct fe_symbol *entity, const struct fe_type *type, const struct zc_loc *loc);
static int parse_init_declarators(struct fe_ctx *ctx, struct fe_declspec *spec, struct fe_declarator *first, struct zc_vec *locals);
static int parse_function_definition(struct fe_ctx *ctx, struct fe_declspec *spec, struct fe_declarator *declarator);
static int parse_old_style_declarations(struct fe_ctx *ctx, struct fe_derive *derive);
static int parse_static_assert(struct fe_ctx *ctx);
static void skip_declaration(struct fe_ctx *ctx);
static int parse_alignas(struct fe_ctx *ctx, struct fe_declspec *spec);
static const struct fe_type *parse_atomic_specifier(struct fe_ctx *ctx, struct fe_declspec *spec);
static int parse_vla_suffix(struct fe_ctx *ctx, struct fe_derive *derive);
static void skip_array_bracket(struct fe_ctx *ctx);
static int in_parameter_list(struct fe_ctx *ctx);
static void check_array_forms(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_derive *outermost);
static int declarator_find_star(const struct fe_declarator *declarator, struct zc_loc *loc);
static const struct fe_type *apply_parameter_forms(struct fe_ctx *ctx, const struct fe_declarator *declarator, const struct fe_type *type);
static int check_vm_identifier(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct zc_loc *loc, const char *name, const struct fe_type *type, int at_file_scope, enum fe_linkage linkage);
static void claim_vla_nodes(const struct fe_type *type, const struct fe_symbol *symbol);
static void seal_vla_nodes(const struct fe_type *type);
static void enter_vla_scope(struct fe_ctx *ctx);
static int check_flexible_member(struct fe_ctx *ctx, struct fe_record *record, struct fe_member *members, unsigned count);
static void limit_member_depth(struct fe_ctx *ctx, struct fe_member *members, unsigned count);
static int c99_inline_definition(struct fe_ctx *ctx, struct fe_symbol *symbol);
static void check_inline_definitions(struct fe_ctx *ctx);
static int object_is_const(const struct fe_type *type);
static int token_is_punct(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);
static int token_is_keyword(struct fe_ctx *ctx, unsigned distance, enum fe_keyword keyword);
static int token_is_end(struct fe_ctx *ctx);
static int specifier_keyword(enum fe_keyword keyword, int with_storage);
static int token_starts_specifiers(struct fe_ctx *ctx, unsigned distance, int with_storage);
static int declspec_is_empty(const struct fe_declspec *spec);
static int declares_nothing(const struct fe_declspec *spec);
static int end_without_declarator(struct fe_ctx *ctx, struct fe_declspec *spec, const struct zc_loc *loc);
static void report_idle_declaration(struct fe_ctx *ctx, const struct zc_loc *loc, int from_system, const char *message);
static int in_system_header(struct fe_ctx *ctx);
static int attrs_present(const struct fe_attrs *attrs);
static int parse_attributes_if_present(struct fe_ctx *ctx, struct fe_attrs *attrs);
static void merge_marks(struct fe_attrs *into, const struct fe_attrs *from);
static int has_marks(const struct fe_attrs *attrs);
static int attr_seq_present(const struct fe_attr_seq *seq);
static int parse_attribute_declaration(struct fe_ctx *ctx, const struct fe_attr_seq *seq);
static int parse_tag_attribute_sequence(struct fe_ctx *ctx, struct fe_attrs *tag_attrs, int *present);
static void apply_tag_attrs(struct fe_ctx *ctx, struct fe_record *record, const struct fe_attrs *tag_attrs, int is_definition, const struct zc_loc *loc);
static void reject_function_attrs(struct fe_ctx *ctx, const struct fe_attrs *attrs, const struct zc_loc *loc);
static enum fe_entity_place declared_place(int is_function, enum fe_linkage linkage, enum fe_storage storage);
static void clear_function_attrs(struct fe_attrs *attrs);
static int skip_operand(struct fe_ctx *ctx);
static int parse_constant_expression(struct fe_ctx *ctx, const char *what, struct fe_expr **expr);
static int evaluate_constant(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, uint64_t *value);
static int evaluate_condition(struct fe_ctx *ctx, struct fe_expr *expr, const char *what, uint64_t *value);
static void skip_initializer(struct fe_ctx *ctx);
static void skip_to_close_paren(struct fe_ctx *ctx);
static int expect_semicolon(struct fe_ctx *ctx);
static int parse_identifier_list(struct fe_ctx *ctx, struct fe_derive *derive);
static int parse_parameter_list(struct fe_ctx *ctx, struct fe_derive *derive);
static int declarator_is_flexible(const struct fe_declarator *declarator);
static int record_names_collide(const struct fe_member *members, unsigned count, const char *name);
static int anonymous_names_collide(struct fe_ctx *ctx, const struct fe_member *members, unsigned count, const struct fe_record *inner);
static void apply_member_alignment(struct fe_ctx *ctx, struct fe_member *entry, const struct fe_type *type, unsigned requested_align, const struct zc_loc *loc);
static int parse_member_declarator(struct fe_ctx *ctx, struct zc_vec *members, const struct fe_type *base, unsigned requested_align, const struct fe_attrs *member_attrs, const struct fe_attrs *spec_attrs);
static void merge_member_layout_attrs(struct fe_member *entry, const struct fe_attrs *attrs);
static struct fe_record *tag_record(struct fe_ctx *ctx, const char *tag, enum fe_type_kind kind, const struct zc_loc *loc, int declare_here);
static struct fe_symbol *declare_enumerator(struct fe_ctx *ctx, const char *name, const struct zc_loc *loc, uint64_t value, int is_negative, const struct fe_type *type, const struct fe_attrs *attrs);
static struct fe_record *new_tag_record(struct fe_ctx *ctx, enum fe_type_kind kind, const char *tag, const struct zc_loc *loc);
static const struct fe_type *parse_enum_definition(struct fe_ctx *ctx, const char *tag, const struct zc_loc *tag_loc, const struct zc_loc *loc, int has_spec, int packed);
static void mark_enum_packed(struct fe_ctx *ctx, struct fe_record *record, const struct zc_loc *loc);
static int enum_type_specifier_follows(struct fe_ctx *ctx);
static int parse_enumerators(struct fe_ctx *ctx, struct fe_record *record, const struct fe_record *old_record, const struct zc_loc *loc);
static void complete_enumeration(struct fe_ctx *ctx, struct fe_record *record, const struct fe_record *old_record, const struct enum_entry *entries, unsigned count, int has_negative, const struct zc_loc *loc);
static int evaluate_enumerator(struct fe_ctx *ctx, struct fe_expr *expr, struct enum_value *value);
static int enum_value_set_constant(struct fe_ctx *ctx, struct enum_value *value, const struct fe_const *constant);
static void enum_value_set_bits(struct fe_ctx *ctx, struct enum_value *value, uint64_t bits, const struct fe_type *type);
static uint64_t enum_value_bits(const struct enum_value *value);
static int enum_value_add_one(struct enum_value *value);
static int enum_value_fits(struct fe_ctx *ctx, const struct enum_value *value, const struct fe_type *type, const struct zc_loc *loc);
static const struct fe_type *enum_expression_type(struct fe_ctx *ctx, const struct enum_value *value, const struct zc_loc *loc);
static const struct fe_type *enum_wider_type(struct fe_ctx *ctx, const struct enum_value *value, const struct fe_type *previous_type, const struct zc_loc *loc);
static const struct fe_type *enum_first_fit(struct fe_ctx *ctx, const struct enum_value *value, const struct zc_loc *loc);
static const struct fe_type *enum_completed_type(struct fe_ctx *ctx, const enum fe_type_kind *ladder, unsigned length, const struct enum_entry *entries, unsigned count, const struct zc_loc *loc);
static int enum_has_enumerator(const struct fe_record *record, const char *name, uint64_t bits);
static int same_enumeration(const struct fe_record *old_record, const struct fe_record *new_record);
static int types_identical(const struct fe_type *left, const struct fe_type *right);
static struct fe_function *function_new(struct fe_ctx *ctx, struct fe_symbol *symbol, const struct fe_type *type, struct fe_derive *derive);
static int enter_parameters(struct fe_ctx *ctx, const struct fe_derive *derive);
static int check_object_type(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_declarator *declarator, const struct fe_type *type, int has_initializer);
static int parse_typeof(struct fe_ctx *ctx, struct fe_declspec *spec, int unqual);
static const struct fe_type *infer_auto_type(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_declarator *declarator, struct fe_expr *init_expr);
static const struct fe_type *typeof_unqualified(struct fe_ctx *ctx, const struct fe_type *type);
static const struct fe_type *parse_type_name(struct fe_ctx *ctx, struct fe_expr **typeof_expr);
static int declarator_is_plain(const struct fe_declarator *declarator);
static int type_defines_record_after(const struct fe_type *type, const struct zc_loc *loc);
static struct fe_init *inferred_init(struct fe_ctx *ctx, const struct fe_type *type, struct fe_expr *value, int is_static, const struct zc_loc *loc);
static int parse_bitint_specifier(struct fe_ctx *ctx, struct fe_declspec *spec);
static const struct fe_type *bitint_type(struct fe_ctx *ctx, const struct fe_declspec *spec, int is_unsigned);
static int parse_enum_type_specifier(struct fe_ctx *ctx, struct fe_record *record);
static const struct fe_type *check_constexpr_object(struct fe_ctx *ctx, const struct fe_declspec *spec, const struct fe_type *type, const struct zc_loc *loc);
static const char *constexpr_type_problem(const struct fe_type *type);
static int same_tag_content(struct fe_ctx *ctx, const struct fe_record *old_record, const struct fe_record *new_record);

/*
 * Parses external declarations until the end of the input.
 *
 * Returns 0, or -1 when errors were reported.  An empty translation unit
 * is an extension of the dialect.
 */
int
fe_parse_translation_unit(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned long declaration_count;
	unsigned long start_line;
	unsigned long start_column;
	unsigned long claimed_before;
	unsigned saved_extension;
	int at_end;
	int from_system;
	int is_pending;
	int status;

	errors_before = ctx->diag->error_count;
	declaration_count = 0;

	/* Parses one external declaration after another until the input ends. */
	for (;;) {
		/* The OpenMP directives written before the end of the input are read at file scope. */
		at_end = token_is_end(ctx);
		if (at_end != 0) {
			fe_lexer_take_options(&ctx->lexer);
			fe_builtin_carry_out_options(ctx);
			fe_omp_eof_pragmas(ctx);
			break;
		}

		/* An OpenMP directive at file scope is read by itself and is not a declaration; it always claims a pragma, so the loop goes on. */
		is_pending = fe_omp_pending(ctx);
		if (is_pending != 0) {
			fe_omp_parse_pragma(ctx, FE_OMP_AT_FILE);
			continue;
		}

		token = fe_peek(&ctx->lexer, 0);
		start_line = token->loc.line;
		start_column = token->loc.column;
		claimed_before = ctx->lexer.pragmas_claimed;

		saved_extension = ctx->extension_depth;
		status = parse_external_declaration(ctx);
		ctx->extension_depth = saved_extension;
		declaration_count++;

		/* A declaration that failed without consuming anything would repeat forever, so one token is dropped. */
		if (status != 0) {
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_EOF &&
			    token->loc.line == start_line &&
			    token->loc.column == start_column &&
			    ctx->lexer.pragmas_claimed == claimed_before)
				fe_advance(&ctx->lexer);
		}
	}

	/* Whether a definition is an inline definition is known only when every declaration of the function has been read. */
	if (ctx->options->standard != FE_STD_C89)
		check_inline_definitions(ctx);

	/* A translation unit with no declaration is outside C90. */
	if (declaration_count == 0) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		from_system = token->from_system_header;
		fe_extension(ctx, &loc, from_system, FE_EXT_EMPTY_TU, "an empty translation unit");
	}

	/* Reports whether any error was diagnosed while reading the unit. */
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the whole unit was read without an error. */
	return 0;
}

/*
 * Tells whether the current token can begin declaration-specifiers.
 *
 * A _Static_assert declaration counts, so that a block parser sends it here
 * rather than to the expression parser.
 */
int
fe_is_declaration_start(
	struct fe_ctx *ctx)
{
	unsigned distance;
	int starts;
	int is_assert;
	int is_extension;

	/* __extension__ may begin a declaration or an expression; the word after the last one decides (within the three tokens the lexer looks ahead). */
	distance = 0;
	while (distance < 3) {
		is_extension = token_is_keyword(ctx, distance, FE_KW_EXTENSION);
		if (is_extension == 0)
			break;

		distance++;
	}

	/* Storage classes, type words, qualifiers and typedef names begin the specifiers. */
	starts = token_starts_specifiers(ctx, distance, 1);
	if (starts != 0)
		return 1;

	/* An assertion is a declaration too. */
	is_assert = token_is_keyword(ctx, distance, FE_KW_STATIC_ASSERT);
	if (is_assert != 0)
		return 1;

	/* Anything else begins a statement or an expression. */
	return 0;
}

/*
 * Reads past the __extension__ words before an attribute.
 */
void
fe_skip_extension_before_attributes(
	struct fe_ctx *ctx)
{
	int is_extension;
	int is_before;
	int is_first;
	int is_second;

	/* Takes one word at a time while another one or an attribute follows it. */
	for (;;) {
		is_extension = token_is_keyword(ctx, 0, FE_KW_EXTENSION);
		if (is_extension == 0)
			return;

		/* A second word means the same as one, so dropping the first loses nothing whatever comes after them. */
		is_extension = token_is_keyword(ctx, 1, FE_KW_EXTENSION);
		is_before = token_is_keyword(ctx, 1, FE_KW_ATTRIBUTE);
		is_first = token_is_punct(ctx, 1, FE_P_LBRACKET);
		is_second = token_is_punct(ctx, 2, FE_P_LBRACKET);
		if (is_extension == 0 &&
		    is_before == 0 &&
		    (is_first == 0 || is_second == 0))
			return;

		fe_advance(&ctx->lexer);
	}
}

/*
 * Tells whether the token at distance begins a type-name (C90 6.5.5).
 *
 * A type-name has no storage class, so the words that can start one are the
 * type specifiers, the qualifiers and the typedef names.
 */
int
fe_is_type_name_start(
	struct fe_ctx *ctx,
	unsigned distance)
{
	int starts;

	/* The same words as a declaration, without the storage classes. */
	starts = token_starts_specifiers(ctx, distance, 0);

	/* Reports whether the token begins a type name. */
	if (starts != 0)
		return 1;

	return 0;
}

/*
 * Parses one block-scope declaration and appends its objects to locals.
 *
 * Returns 0, or -1 after a diagnostic.  The locals are struct fe_local_decl
 * entries for the objects with automatic storage; a function definition is
 * not allowed here.  An attribute specifier sequence at the start is read
 * here.
 */
int
fe_parse_block_declaration(
	struct fe_ctx *ctx,
	struct zc_vec *locals)
{
	int status;

	/* The sequence at the start, if there is one, is read by the function that takes it as given. */
	status = fe_parse_block_declaration_after_attrs(ctx, locals, NULL, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: the declaration is read. */
	return 0;
}

/*
 * Parses one block-scope declaration that follows an attribute specifier
 * sequence the caller has read already.
 *
 * leading is the sequence at the start of the declaration, or NULL, and then
 * it is read here.  A sequence followed by a semicolon is an attribute
 * declaration; otherwise the attributes appertain to each entity declared.
 * gnu is what the __attribute__ lists the caller read at the start ask for,
 * or NULL; they count as lists among the specifiers.
 *
 * Procedure referenced: [C23] 6.7p1 (attribute-declaration, and a
 * declaration that starts with an attribute specifier sequence has a
 * declarator list), 6.7.1p7 (the sequence appertains to each entity
 * declared).
 */
int
fe_parse_block_declaration_after_attrs(
	struct fe_ctx *ctx,
	struct zc_vec *locals,
	const struct fe_attr_seq *leading,
	const struct fe_attrs *gnu)
{
	unsigned saved_extension;
	int status;

	/* Restores the __extension__ nesting depth after the declaration finishes. */
	saved_extension = ctx->extension_depth;
	status = parse_block_declaration_body(ctx, locals, leading, gnu);
	ctx->extension_depth = saved_extension;

	/* Reports whether the declaration failed. */
	if (status != 0)
		return status;

	/* Succeeded: the block declaration was parsed. */
	return 0;
}

/* Parses a block declaration after any leading attributes have been read; 0, or -1 on error. */
static int
parse_block_declaration_body(
	struct fe_ctx *ctx,
	struct zc_vec *locals,
	const struct fe_attr_seq *leading,
	const struct fe_attrs *gnu)
{
	struct fe_declspec spec;
	struct fe_attrs merged;
	struct fe_declarator *declarator;
	struct fe_derive *function;
	struct fe_attr_seq own;
	const struct fe_token *token;
	const struct zc_loc *leading_loc;
	struct zc_loc loc;
	int is_assert;
	int has_semicolon;
	int is_brace;
	int has_leading;
	int status;

	/* A sequence the caller has not read is read here; after __attribute__ lists none can stand at the start. */
	if (leading == NULL) {
		memset(&own, 0, sizeof(own));
		status = 0;
		if (gnu == NULL)
			status = fe_attr_parse_sequence(ctx, &own);

		if (status != 0) {
			skip_declaration(ctx);
			return -1;
		}

		leading = &own;
	}

	has_leading = attr_seq_present(leading);

	/* A sequence and a semicolon make an attribute declaration. */
	has_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (has_leading != 0 && has_semicolon != 0) {
		status = parse_attribute_declaration(ctx, leading);
		if (status != 0)
			return -1;

		return 0;
	}

	/* A static assertion has no specifiers, so no __attribute__ list can stand before it. */
	is_assert = token_is_keyword(ctx, 0, FE_KW_STATIC_ASSERT);
	if (is_assert != 0 && gnu == NULL) {
		status = parse_static_assert(ctx);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Reads the specifiers; a damaged one is skipped to the end of the declaration. */
	status = parse_declspec(ctx, &spec, DECL_STORAGE_ANY, 1);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* The __attribute__ lists read before the specifiers come first, and those among the specifiers add to them. */
	if (gnu != NULL) {
		merged = *gnu;
		if (gnu->assume != 0)
			zc_warning(ctx->diag, &spec.loc, "'assume' attribute is ignored here");

		fe_decl_merge_attrs(&merged, &spec.attrs);
		spec.attrs = merged;
	}

	/* The sequence at the start appertains to each entity the declaration declares. */
	if (has_leading != 0) {
		/* A misplaced attribute is reported, and the declaration is still read so the names it declares are known. */
		fe_attr_apply(ctx, leading, FE_AP_DECLARATION, &spec.attrs);
	}

	/* A declaration with no declarator declares a tag or an enumeration, or nothing. */
	has_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (has_semicolon != 0) {
		leading_loc = NULL;
		if (has_leading != 0)
			leading_loc = &leading->loc;

		status = end_without_declarator(ctx, &spec, leading_loc);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Reads the first declarator. */
	declarator = parse_declarator_with_label(ctx);
	if (declarator == NULL) {
		skip_declaration(ctx);
		return -1;
	}

	/* A function cannot be defined inside a block. */
	function = declarator_function(declarator);
	is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
	if (function != NULL && is_brace != 0) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		zc_error(ctx->diag, &loc, "a function definition is not allowed here");
		skip_declaration(ctx);
		return -1;
	}

	/* Reads the declarators and their initializers. */
	status = parse_init_declarators(ctx, &spec, declarator, locals);
	if (status != 0)
		return -1;

	/* Succeeded: the declaration is read. */
	return 0;
}

/*
 * Parses a type-name (C90 6.5.5) and returns its type.
 *
 * The type is int after an error, so a caller can go on.
 */
const struct fe_type *
fe_parse_type_name(
	struct fe_ctx *ctx,
	struct fe_expr **typeof_expr)
{
	struct fe_expr *operand;
	const struct fe_type *type;

	/* A caller that does not evaluate the type name passes NULL and drops the operand. */
	type = parse_type_name(ctx, &operand);
	if (typeof_expr != NULL)
		*typeof_expr = operand;

	return type;
}

/*
 * Parses a type-name and returns its type; *typeof_expr is the operand of a
 * typeof of a variably modified type in its specifiers, or NULL.
 */
static const struct fe_type *
parse_type_name(
	struct fe_ctx *ctx,
	struct fe_expr **typeof_expr)
{
	struct fe_declspec spec;
	struct fe_declarator *declarator;
	const struct fe_type *base;
	const struct fe_type *type;
	const struct fe_token *token;
	struct zc_loc loc;
	int status;

	/* Reads the specifiers and qualifiers, which must name a type. */
	*typeof_expr = NULL;
	status = parse_declspec(ctx, &spec, DECL_STORAGE_NONE, 0);
	if (status != 0)
		return ctx->basic[FE_TY_INT];

	base = declspec_type(ctx, &spec);

	/* Reads the abstract declarator, which has no name. */
	declarator = parse_declarator(ctx, 1, 0);
	if (declarator == NULL)
		return ctx->basic[FE_TY_INT];

	/* A name here would be a declaration, not a type name. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT) {
		loc = token->loc;
		zc_error(ctx->diag, &loc, "unexpected identifier '%s' in a type name", token->spelling);
		return ctx->basic[FE_TY_INT];
	}

	/* Builds the type the abstract declarator gives to the specifiers. */
	type = declarator_type(ctx, declarator, base, &spec.attrs);

	/* Succeeded: the type the name denotes, and the operand its specifiers' typeof left. */
	*typeof_expr = spec.typeof_expr;
	return type;
}

/* Parses one external declaration or function definition. */
static int
parse_external_declaration(
	struct fe_ctx *ctx)
{
	struct fe_declspec spec;
	struct fe_declarator *declarator;
	struct fe_derive *function;
	struct fe_attr_seq leading;
	const struct fe_token *token;
	const struct zc_loc *leading_loc;
	struct zc_loc loc;
	enum fe_punct punct;
	int from_system;
	int is_semicolon;
	int is_assert;
	int is_asm;
	int is_brace;
	int is_open_paren;
	int is_star;
	int is_identifier;
	int has_identifier_list;
	int has_leading;
	int has_list;
	int status;
	int nothing;

	/* Leading __extension__ suppresses pedantic diagnostics for this declaration and allows __extension__;. */
	while (token_is_keyword(ctx, 0, FE_KW_EXTENSION) != 0) {
		ctx->extension_depth++;
		fe_advance(&ctx->lexer);
	}

	/* __extension__ changes nothing in the attributes that may stand first. */
	fe_skip_extension_before_attributes(ctx);
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;

	/* A lone semicolon is not a C90 declaration, but it is harmless unless -pedantic/-pedantic-errors is active. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon != 0) {
		if (ctx->extension_depth == 0 && token->from_system_header == 0) {
			if (ctx->options->pedantic_errors != 0)
				zc_error(ctx->diag, &loc, "ISO C does not allow an extra ';' outside of a function");
			else if (ctx->options->pedantic != 0)
				zc_warning(ctx->diag, &loc, "ISO C does not allow an extra ';' outside of a function");
		}

		fe_advance(&ctx->lexer);
		return 0;
	}

	/* A closing brace with no opening one cannot belong to any declaration. */
	is_brace = token_is_punct(ctx, 0, FE_P_RBRACE);
	if (is_brace != 0) {
		zc_error(ctx->diag, &loc, "extraneous '}' at file scope");
		fe_advance(&ctx->lexer);
		return -1;
	}

	/* A static assertion has no specifiers. */
	is_assert = token_is_keyword(ctx, 0, FE_KW_STATIC_ASSERT);
	if (is_assert != 0) {
		status = parse_static_assert(ctx);
		if (status != 0)
			return -1;

		return 0;
	}

	/* An asm declaration at file scope is assembler text that goes to the output as it is. */
	is_asm = token_is_keyword(ctx, 0, FE_KW_ASM);
	if (is_asm != 0) {
		status = parse_toplevel_asm(ctx);
		if (status != 0)
			return -1;

		return 0;
	}

	/* An attribute specifier sequence at the start appertains to what the declaration declares. */
	status = fe_attr_parse_sequence(ctx, &leading);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	has_leading = attr_seq_present(&leading);

	/* A sequence and a semicolon make an attribute declaration. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (has_leading != 0 && is_semicolon != 0) {
		status = parse_attribute_declaration(ctx, &leading);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Reads the specifiers, which may be missing when a function has an implicit int result. */
	has_list = token_is_keyword(ctx, 0, FE_KW_ATTRIBUTE);
	status = parse_declspec(ctx, &spec, DECL_STORAGE_ANY, 1);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* The sequence at the start is recorded for each declarator. */
	if (has_leading != 0) {
		/* A misplaced attribute is reported, and the declaration is still read so the names it declares are known. */
		fe_attr_apply(ctx, &leading, FE_AP_DECLARATION, &spec.attrs);
	}

	/* With no specifier at all a declarator has to follow, so the declaration is a function with an int result. */
	nothing = declspec_is_empty(&spec);
	if (nothing != 0) {
		/* __attribute__ lists and a semicolon alone are harmless: nothing is there to have the attributes. */
		is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
		if (is_semicolon != 0 &&
		    has_list != 0 &&
		    has_leading == 0) {
			report_idle_declaration(ctx, &loc, from_system, "attributes with no declaration to apply to are ignored");
			fe_advance(&ctx->lexer);
			return 0;
		}

		is_identifier = 0;
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_IDENT)
			is_identifier = 1;

		is_star = token_is_punct(ctx, 0, FE_P_STAR);
		is_open_paren = token_is_punct(ctx, 0, FE_P_LPAREN);
		if (is_identifier == 0 &&
		    is_star == 0 &&
		    is_open_paren == 0) {
			zc_error(ctx->diag, &loc, "expected a declaration");
			skip_declaration(ctx);
			return -1;
		}
	}

	/* A declaration with no declarator declares a tag or an enumeration, or nothing. */
	is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	if (is_semicolon != 0) {
		leading_loc = NULL;
		if (has_leading != 0)
			leading_loc = &leading.loc;

		status = end_without_declarator(ctx, &spec, leading_loc);
		if (status != 0)
			return -1;

		return 0;
	}

	/* Reads the first declarator. */
	declarator = parse_declarator_with_label(ctx);
	if (declarator == NULL) {
		skip_declaration(ctx);
		return -1;
	}

	/* A function declarator followed by a body, or by the declarations of an identifier list, starts a definition. */
	function = declarator_function(declarator);
	if (function != NULL) {
		is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		has_identifier_list = 0;
		if (function->identifier_count != 0) {
			has_identifier_list = 1;
			token = fe_peek(&ctx->lexer, 0);
			punct = token->punct;
			if (token->kind == FE_T_PUNCT &&
			    (punct == FE_P_SEMICOLON ||
			     punct == FE_P_COMMA ||
			     punct == FE_P_ASSIGN))
				has_identifier_list = 0;
		}

		/* A function declarator followed by a body, or by the declarations of an identifier list, starts a definition. */
		if (is_brace != 0 || has_identifier_list != 0) {
			status = parse_function_definition(ctx, &spec, declarator);
			if (status != 0)
				return -1;

			return 0;
		}
	}

	/* Everything else is a list of declarators with optional initializers. */
	status = parse_init_declarators(ctx, &spec, declarator, NULL);
	if (status != 0)
		return -1;

	/* Succeeded: the declaration is read. */
	return 0;
}

/*
 * Parses declaration specifiers as one nesting level: past the limit it is
 * an error, and the specifiers are left as parse_declspec_nested leaves
 * them at its start.  Returns 0, or -1 after a diagnostic.
 */
static int
parse_declspec(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	int allow_storage,
	int allow_implicit)
{
	const struct fe_token *token;
	int status;

	/* Past the limit the specifiers are empty, at the place they would start. */
	status = fe_nest_enter(ctx, "type specifier");
	if (status != 0) {
		memset(spec, 0, sizeof(*spec));
		token = fe_peek(&ctx->lexer, 0);
		spec->loc = token->loc;
		return -1;
	}

	status = parse_declspec_nested(ctx, spec, allow_storage, allow_implicit);
	fe_nest_leave(ctx);
	return status;
}

/*
 * Parses declaration specifiers, with or without storage classes.
 *
 * allow_storage is DECL_STORAGE_NONE, DECL_STORAGE_ANY or
 * DECL_STORAGE_REGISTER; allow_implicit says whether the type specifier may
 * be left out.  Returns 0, or -1 after a diagnostic.
 */
static int
parse_declspec_nested(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	int allow_storage,
	int allow_implicit)
{
	const struct fe_token *token;
	struct fe_symbol *symbol;
	const struct fe_type *type;
	struct zc_loc loc;
	const char *spelling;
	struct fe_attr_seq sequence;
	enum fe_keyword keyword;
	enum fe_spec_word word;
	unsigned qualifier;
	int from_system;
	int is_typedef_name;
	int is_paren;
	int at_attr;
	int failed;
	int finished;
	int status;

	memset(spec, 0, sizeof(*spec));
	token = fe_peek(&ctx->lexer, 0);
	spec->loc = token->loc;
	failed = 0;

	/* Reads specifier words until a token that is not one. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		from_system = token->from_system_header;
		spelling = token->spelling;

		/* An attribute specifier sequence after a specifier appertains to the type; it is checked and has no effect on the declaration. */
		at_attr = fe_attr_at_start(ctx);
		if (at_attr != 0) {
			status = fe_attr_parse_sequence(ctx, &sequence);
			if (status != 0) {
				failed = 1;
				break;
			}

			status = fe_attr_apply(ctx, &sequence, FE_AP_DECLSPEC, NULL);
			if (status != 0)
				failed = 1;

			continue;
		}

		/* An identifier is a typedef name only while no type word has been seen. */
		if (token->kind == FE_T_IDENT) {
			if (spec->has_type_word != 0)
				break;

			is_typedef_name = fe_is_typedef_name(ctx, spelling);
			if (is_typedef_name == 0)
				break;

			symbol = fe_scope_lookup(ctx, spelling);
			spec->named = symbol->type;
			spec->has_type_word = 1;

			/* Naming a deprecated typedef is a use of it. */
			fe_attr_note_use(ctx, &symbol->attrs, spelling, &loc);
			fe_advance(&ctx->lexer);
			continue;
		}

		/* Only a keyword can be a specifier word from here on. */
		if (token->kind != FE_T_KEYWORD)
			break;

		keyword = token->keyword;
		finished = 0;

		/* Takes the word the keyword stands for. */
		switch (keyword) {
		case FE_KW_TYPEDEF:
		case FE_KW_EXTERN:
		case FE_KW_STATIC:
		case FE_KW_AUTO:
		case FE_KW_REGISTER:
			/*
			 * From C23 auto stands with every other storage class but
			 * typedef, so it is kept apart from the one the declaration
			 * has; with no type specifier it asks for the type to be
			 * inferred.
			 *
			 * Procedure referenced: [C23] 6.7.2p2 (auto may appear with all
			 * the other storage-class specifiers except typedef), 6.7.10p1.
			 */
			if (keyword == FE_KW_AUTO &&
			    ctx->options->standard >= FE_STD_C23 &&
			    allow_storage == DECL_STORAGE_ANY) {
				if (spec->has_auto != 0) {
					zc_error(ctx->diag, &loc, "duplicate 'auto' in declaration specifiers");
					failed = 1;
				} else if (spec->storage == FE_SC_TYPEDEF) {
					zc_error(ctx->diag, &loc, "multiple storage classes in declaration specifiers");
					failed = 1;
				} else {
					spec->has_auto = 1;
				}

				fe_advance(&ctx->lexer);
				break;
			}

			/* A typedef cannot stand with auto. */
			if (keyword == FE_KW_TYPEDEF &&
			    spec->has_auto != 0 &&
			    allow_storage == DECL_STORAGE_ANY) {
				zc_error(ctx->diag, &loc, "multiple storage classes in declaration specifiers");
				failed = 1;
				fe_advance(&ctx->lexer);
				break;
			}

			/* A storage class that is refused is diagnosed and otherwise ignored, so the declaration is still read. */
			if (allow_storage == DECL_STORAGE_NONE) {
				zc_error(ctx->diag, &loc, "a storage class is not allowed here");
			} else if (allow_storage == DECL_STORAGE_REGISTER && keyword != FE_KW_REGISTER) {
				zc_error(ctx->diag, &loc, "only 'register' is allowed as a storage class of a parameter");
			} else {
				spec->storage_count++;
				if (spec->storage_count > 1) {
					zc_error(ctx->diag, &loc, "multiple storage classes in declaration specifiers");
				} else if (keyword == FE_KW_TYPEDEF) {
					spec->storage = FE_SC_TYPEDEF;
				} else if (keyword == FE_KW_EXTERN) {
					spec->storage = FE_SC_EXTERN;
				} else if (keyword == FE_KW_STATIC) {
					spec->storage = FE_SC_STATIC;
				} else if (keyword == FE_KW_AUTO) {
					spec->storage = FE_SC_AUTO;
				} else {
					spec->storage = FE_SC_REGISTER;
				}
			}

			fe_advance(&ctx->lexer);
			break;

		case FE_KW_VOID:
		case FE_KW_CHAR:
		case FE_KW_SHORT:
		case FE_KW_INT:
		case FE_KW_LONG:
		case FE_KW_FLOAT:
		case FE_KW_DOUBLE:
		case FE_KW_SIGNED:
		case FE_KW_SIGNED_ALT:
		case FE_KW_UNSIGNED:
		case FE_KW_BOOL:
		case FE_KW_COMPLEX:
			/* Counts the word; declspec_type decides whether the combination is allowed. */
			word = FE_SPEC_VOID;
			if (keyword == FE_KW_CHAR)
				word = FE_SPEC_CHAR;
			else if (keyword == FE_KW_SHORT)
				word = FE_SPEC_SHORT;
			else if (keyword == FE_KW_INT)
				word = FE_SPEC_INT;
			else if (keyword == FE_KW_LONG)
				word = FE_SPEC_LONG;
			else if (keyword == FE_KW_FLOAT)
				word = FE_SPEC_FLOAT;
			else if (keyword == FE_KW_DOUBLE)
				word = FE_SPEC_DOUBLE;
			else if (keyword == FE_KW_SIGNED || keyword == FE_KW_SIGNED_ALT)
				word = FE_SPEC_SIGNED;
			else if (keyword == FE_KW_UNSIGNED)
				word = FE_SPEC_UNSIGNED;
			else if (keyword == FE_KW_BOOL)
				word = FE_SPEC_BOOL;
			else if (keyword == FE_KW_COMPLEX)
				word = FE_SPEC_COMPLEX;

			spec->counts[word]++;
			spec->has_type_word = 1;

			/* _Bool and long long are extensions of the dialect. */
			if (keyword == FE_KW_BOOL)
				fe_extension(ctx, &loc, from_system, FE_EXT_BOOL, "_Bool");

			/* long long is an extension of the dialect. */
			if (keyword == FE_KW_LONG && spec->counts[FE_SPEC_LONG] == 2)
				fe_extension(ctx, &loc, from_system, FE_EXT_LONG_LONG, "long long");

			fe_advance(&ctx->lexer);
			break;

		case FE_KW_INT128:
			/* Counts the word; declspec_type decides whether the combination and the target allow it. */
			spec->counts[FE_SPEC_INT128]++;
			spec->has_type_word = 1;

			/* __int128 is in no edition of the standard. */
			fe_extension(ctx, &loc, from_system, FE_EXT_INT128, "__int128");
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_DECIMAL32:
		case FE_KW_DECIMAL64:
		case FE_KW_DECIMAL128:
			/*
			 * Values referenced: [C23] 6.7.3.1p3 (a decimal floating type
			 * shall not be used when the implementation does not support
			 * them), 6.10.10.4 (the support is conditional).
			 *
			 * The declaration goes on as one of double, so that one
			 * diagnostic is all it costs.
			 */
			zc_error(ctx->diag, &loc, "decimal floating types are not supported");
			spec->counts[FE_SPEC_DOUBLE]++;
			spec->has_type_word = 1;
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_BITINT:
			/* Reads _BitInt ( N ); declspec_type judges N with the other words. */
			status = parse_bitint_specifier(ctx, spec);
			if (status != 0)
				failed = 1;

			break;

		case FE_KW_AUTO_TYPE:
			/* __auto_type is a type specifier and cannot be repeated; other type words are checked after the loop. */
			if (spec->is_auto_type != 0) {
				zc_error(ctx->diag, &loc, "two or more data types in declaration specifiers");
				failed = 1;
			}

			spec->is_auto_type = 1;
			spec->has_type_word = 1;
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_TYPEOF:
		case FE_KW_TYPEOF_UNQUAL:
			/*
			 * A typeof specifier names a type, which cannot be combined with
			 * another type specifier: a second named type is refused here and
			 * a type word is refused with the whole combination.
			 */
			if (spec->named != NULL)
				zc_error(ctx->diag, &loc, "two or more data types in declaration specifiers");

			status = parse_typeof(ctx, spec, keyword == FE_KW_TYPEOF_UNQUAL);
			if (status != 0)
				failed = 1;

			break;

		case FE_KW_STRUCT:
		case FE_KW_UNION:
		case FE_KW_ENUM:
			/* A tagged type cannot be combined with another type word. */
			if (spec->named != NULL) {
				zc_error(ctx->diag, &loc, "two or more data types in declaration specifiers");
			}

			/* Reads the specifier, which consumes its own tokens. */
			if (keyword == FE_KW_STRUCT)
				type = parse_struct_or_union(ctx, FE_TY_STRUCT, &spec->has_member_list);
			else if (keyword == FE_KW_UNION)
				type = parse_struct_or_union(ctx, FE_TY_UNION, &spec->has_member_list);
			else
				type = parse_enum(ctx);

			spec->named = type;
			spec->names_tag = 1;
			spec->has_type_word = 1;
			break;

		case FE_KW_CONST:
		case FE_KW_CONST_ALT:
		case FE_KW_VOLATILE:
		case FE_KW_VOLATILE_ALT:
		case FE_KW_RESTRICT:
			/* Takes the qualifier; writing one twice in the same specifiers is refused. */
			qualifier = FE_QUAL_CONST;
			if (keyword == FE_KW_VOLATILE || keyword == FE_KW_VOLATILE_ALT)
				qualifier = FE_QUAL_VOLATILE;
			else if (keyword == FE_KW_RESTRICT)
				qualifier = FE_QUAL_RESTRICT;

			/* restrict is an extension of the dialect. */
			if (keyword == FE_KW_RESTRICT)
				fe_extension(ctx, &loc, from_system, FE_EXT_RESTRICT, spelling);

			/* Writing the same qualifier twice in one list is refused outside a system header in C90; the later standards allow it ([C99] 6.7.3 paragraph 4). */
			if ((spec->quals & qualifier) != 0 &&
			    from_system == 0 &&
			    ctx->options->standard == FE_STD_C89)
				zc_error(ctx->diag, &loc, "duplicate '%s'", spelling);

			spec->quals |= qualifier;
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_ATOMIC:
			/* _Atomic(type) names a type; the bare word is a qualifier. */
			is_paren = token_is_punct(ctx, 1, FE_P_LPAREN);
			if (is_paren != 0) {
				type = parse_atomic_specifier(ctx, spec);
				spec->named = type;
				spec->has_type_word = 1;
			} else {
				spec->quals |= FE_QUAL_ATOMIC;
				fe_advance(&ctx->lexer);
			}

			break;

		case FE_KW_INLINE:
			/* A function specifier; inline is an extension of the dialect. */
			spec->is_inline = 1;
			fe_extension(ctx, &loc, from_system, FE_EXT_INLINE, spelling);
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_NORETURN:
			spec->is_noreturn = 1;
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_CONSTEXPR:
			/*
			 * Procedure referenced: [C23] 6.7.2p2 (constexpr may appear with
			 * auto, register or static, and is one storage-class specifier
			 * that cannot be written twice).  Where a storage class is not
			 * allowed, this one is not either.
			 */
			if (allow_storage == DECL_STORAGE_NONE) {
				zc_error(ctx->diag, &loc, "a storage class is not allowed here");
			} else if (allow_storage == DECL_STORAGE_REGISTER) {
				zc_error(ctx->diag, &loc, "a parameter cannot be declared constexpr");
				failed = 1;
			} else if (spec->is_constexpr != 0) {
				zc_error(ctx->diag, &loc, "duplicate 'constexpr' in declaration specifiers");
				failed = 1;
			} else {
				spec->is_constexpr = 1;
			}

			fe_advance(&ctx->lexer);
			break;

		case FE_KW_THREAD_LOCAL:
			/*
			 * Procedure referenced: [C17] 6.7.1p2 (at most one
			 * storage-class specifier, except that _Thread_local may
			 * appear with static or extern, so it cannot be written
			 * twice).  Where a storage class is not allowed, this one is
			 * not either.
			 */
			if (allow_storage == DECL_STORAGE_NONE) {
				zc_error(ctx->diag, &loc, "a storage class is not allowed here");
			} else if (allow_storage == DECL_STORAGE_REGISTER) {
				zc_error(ctx->diag, &loc, "only 'register' is allowed as a storage class of a parameter");
			} else if (spec->is_thread_local != 0) {
				zc_error(ctx->diag, &loc, "duplicate '_Thread_local' in declaration specifiers");
			} else {
				spec->is_thread_local = 1;
			}

			fe_advance(&ctx->lexer);
			break;

		case FE_KW_ALIGNAS:
			/* A parameter cannot carry an alignment specifier (C17 6.7.5p2: not with register). */
			if (allow_storage == DECL_STORAGE_REGISTER)
				zc_error(ctx->diag, &loc, "an alignment specifier is not allowed on a parameter");

			/* Reads the whole specifier. */
			status = parse_alignas(ctx, spec);
			if (status != 0)
				failed = 1;

			break;

		case FE_KW_ATTRIBUTE:
			/* Collects the attribute lists into the specifiers. */
			status = parse_attributes_if_present(ctx, &spec->attrs);
			if (status != 0)
				failed = 1;

			break;

		case FE_KW_EXTENSION:
			/* __extension__ silences pedantic diagnostics for the rest of this declaration. */
			ctx->extension_depth++;
			fe_advance(&ctx->lexer);
			break;

		case FE_KW_VA_LIST:
			/* __builtin_va_list is the target's va_list type. */
			if (spec->named != NULL)
				zc_error(ctx->diag, &loc, "two or more data types in declaration specifiers");

			spec->named = ctx->va_list_type;
			spec->has_type_word = 1;
			fe_advance(&ctx->lexer);
			break;

		default:
			finished = 1;
			break;
		}

		/* A token that is not a specifier word ends the sequence. */
		if (finished != 0)
			break;
	}

	/* __auto_type cannot stand with another type specifier or with typedef. */
	if (spec->is_auto_type != 0) {
		if (spec->named != NULL) {
			zc_error(ctx->diag, &spec->loc, "two or more data types in declaration specifiers");
			failed = 1;
		} else {
			for (word = 0; word < (unsigned)FE_SPEC_COUNT; word++) {
				if (spec->counts[word] != 0) {
					zc_error(ctx->diag, &spec->loc, "two or more data types in declaration specifiers");
					failed = 1;
					break;
				}
			}
		}

		if (spec->storage == FE_SC_TYPEDEF) {
			zc_error(ctx->diag, &spec->loc, "'__auto_type' cannot be used with 'typedef'");
			failed = 1;
		}
	}

	/*
	 * An auto with a type specifier is the storage class of old, and it
	 * cannot stand with another storage class then.
	 *
	 * Procedure referenced: [C23] 6.7.2p4 (auto appears along with other
	 * storage-class specifiers only when the type is inferred).
	 */
	if (spec->has_auto != 0 && spec->has_type_word != 0) {
		if (spec->storage_count == 0) {
			spec->storage = FE_SC_AUTO;
			spec->storage_count = 1;
		} else {
			zc_error(ctx->diag, &spec->loc, "'auto' cannot be combined with another storage class when the type is not inferred");
			failed = 1;
		}
	}

	/*
	 * constexpr stands only with auto, register and static.
	 *
	 * Procedure referenced: [C23] 6.7.2p2 (at most one storage-class
	 * specifier, except that constexpr may appear with auto, register or
	 * static; thread_local only with static or extern).
	 */
	if (spec->is_constexpr != 0) {
		if (spec->storage == FE_SC_EXTERN || spec->storage == FE_SC_TYPEDEF) {
			zc_error(ctx->diag, &spec->loc, "'constexpr' cannot be combined with 'extern' or 'typedef'");
			failed = 1;
		} else if (spec->is_thread_local != 0) {
			zc_error(ctx->diag, &spec->loc, "'constexpr' cannot be combined with 'thread_local'");
			failed = 1;
		}
	}

	/* A type specifier that is required has to be there. */
	if (spec->has_type_word == 0 && allow_implicit == 0) {
		zc_error(ctx->diag, &spec->loc, "expected a type specifier");
		failed = 1;
	}

	/* Reports whether the specifiers were damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the specifiers are read. */
	return 0;
}

/*
 * Turns the specifiers into the type they name, with their qualifiers.
 *
 * The permitted combinations are those of C90 6.5.2 plus long long and
 * _Bool; any other combination is an error and gives int.
 */
static const struct fe_type *
declspec_type(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	const struct fe_type *type;
	enum spec_head head;
	enum fe_type_kind kind;
	unsigned word;
	int valid;
	int has_words;
	int is_unsigned;
	int is_signed;
	unsigned long_count;

	/* __auto_type is only allowed in an object declaration with an initializer. */
	if (spec->is_auto_type != 0) {
		zc_error(ctx->diag, &spec->loc, "'__auto_type' is only allowed in an object declaration with an initializer");
		return ctx->basic[FE_TY_INT];
	}

	valid = 1;
	has_words = 0;
	for (word = 0; word < (unsigned)FE_SPEC_COUNT; word++) {
		if (spec->counts[word] != 0)
			has_words = 1;
	}

	/* A named type (a tagged type, a typedef name, va_list) stands alone. */
	if (spec->named != NULL) {
		if (has_words != 0) {
			zc_error(ctx->diag, &spec->loc, "invalid combination of type specifiers");
			type = ctx->basic[FE_TY_INT];
		} else {
			type = spec->named;
		}

		/*
		 * The qualifiers written apply to the type that the word names.
		 *
		 * Procedure referenced: [C17] 6.7.3p3 (the type modified by the
		 * atomic qualifier shall not be an array type or a function type).
		 */
		if ((spec->quals & FE_QUAL_ATOMIC) != 0 &&
		    (type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION)) {
			zc_error(ctx->diag, &spec->loc, "the _Atomic qualifier cannot apply to an array or a function type");
			spec->quals &= ~FE_QUAL_ATOMIC;
		}

		if (spec->quals != 0)
			type = fe_type_qualified(ctx, type, spec->quals);

		/* Succeeded: the named type with its qualifiers. */
		return type;
	}

	/* No type word at all is the implicit int: -Wall mentions it in C90, and the later standards require a type specifier ([C99] 6.7.2 paragraph 2). */
	if (has_words == 0) {
		if (ctx->options->standard != FE_STD_C89)
			zc_error(ctx->diag, &spec->loc, "type specifier missing in declaration");
		else if (ctx->options->warn_all != 0)
			zc_warning(ctx->diag, &spec->loc, "type defaults to 'int' in declaration");

		type = ctx->basic[FE_TY_INT];
		if (spec->quals != 0)
			type = fe_type_qualified(ctx, type, spec->quals);

		/* Succeeded: int with its qualifiers. */
		return type;
	}

	/* The first of the head words in the order of the rows picks the permitted set. */
	head = SPEC_HEAD_INTEGER;
	if (spec->counts[FE_SPEC_VOID] != 0)
		head = SPEC_HEAD_VOID;
	else if (spec->counts[FE_SPEC_BOOL] != 0)
		head = SPEC_HEAD_BOOL;
	else if (spec->counts[FE_SPEC_CHAR] != 0)
		head = SPEC_HEAD_CHAR;
	else if (spec->counts[FE_SPEC_SHORT] != 0)
		head = SPEC_HEAD_SHORT;
	else if (spec->counts[FE_SPEC_FLOAT] != 0)
		head = SPEC_HEAD_FLOAT;
	else if (spec->counts[FE_SPEC_DOUBLE] != 0)
		head = SPEC_HEAD_DOUBLE;
	else if (spec->counts[FE_SPEC_BITINT] != 0)
		head = SPEC_HEAD_BITINT;
	else if (spec->counts[FE_SPEC_INT128] != 0)
		head = SPEC_HEAD_INT128;

	/* Every word must appear no more often than the set allows. */
	for (word = 0; word < (unsigned)FE_SPEC_COUNT; word++) {
		if (spec->counts[word] > spec_allowed[head][word])
			valid = 0;
	}

	/* The head word itself must be there (a lone _Complex has none). */
	if (head == SPEC_HEAD_FLOAT && spec->counts[FE_SPEC_FLOAT] == 0)
		valid = 0;

	/* signed and unsigned exclude each other. */
	if (spec->counts[FE_SPEC_SIGNED] != 0 && spec->counts[FE_SPEC_UNSIGNED] != 0)
		valid = 0;

	/* _Complex goes only with a floating type. */
	if (head == SPEC_HEAD_INTEGER && spec->counts[FE_SPEC_COMPLEX] != 0)
		valid = 0;

	/* A combination that is not in the list is refused and replaced by int. */
	if (valid == 0) {
		zc_error(ctx->diag, &spec->loc, "invalid combination of type specifiers");
		type = ctx->basic[FE_TY_INT];
		if (spec->quals != 0)
			type = fe_type_qualified(ctx, type, spec->quals);

		/* Reports the replacement. */
		return type;
	}

	/* Chooses the kind from the head word and the sign. */
	is_unsigned = 0;
	if (spec->counts[FE_SPEC_UNSIGNED] != 0)
		is_unsigned = 1;

	/* A bit-precise type has its width in the specifiers. */
	if (head == SPEC_HEAD_BITINT) {
		type = bitint_type(ctx, spec, is_unsigned);
		if (spec->quals != 0)
			type = fe_type_qualified(ctx, type, spec->quals);

		/* Succeeded: the bit-precise type with its qualifiers. */
		return type;
	}

	/* Only some targets have a 128-bit integer. */
	if (head == SPEC_HEAD_INT128 && ctx->target->has_int128 == 0) {
		zc_error(ctx->diag, &spec->loc, "__int128 is not supported on this target");
		type = ctx->basic[FE_TY_INT];
		if (spec->quals != 0)
			type = fe_type_qualified(ctx, type, spec->quals);

		/* Reports the replacement. */
		return type;
	}

	is_signed = 0;
	if (spec->counts[FE_SPEC_SIGNED] != 0)
		is_signed = 1;

	long_count = spec->counts[FE_SPEC_LONG];
	kind = FE_TY_INT;
	switch (head) {
	case SPEC_HEAD_VOID:
		kind = FE_TY_VOID;
		break;

	case SPEC_HEAD_BOOL:
		kind = FE_TY_BOOL;
		break;

	case SPEC_HEAD_CHAR:
		kind = FE_TY_CHAR;
		if (is_signed != 0)
			kind = FE_TY_SCHAR;
		else if (is_unsigned != 0)
			kind = FE_TY_UCHAR;

		break;

	case SPEC_HEAD_SHORT:
		kind = FE_TY_SHORT;
		if (is_unsigned != 0)
			kind = FE_TY_USHORT;

		break;

	case SPEC_HEAD_FLOAT:
		kind = FE_TY_FLOAT;
		if (spec->counts[FE_SPEC_COMPLEX] != 0)
			kind = FE_TY_COMPLEX_FLOAT;

		break;

	case SPEC_HEAD_DOUBLE:
		kind = FE_TY_DOUBLE;
		if (long_count != 0)
			kind = FE_TY_LDOUBLE;

		/* A complex type takes the complex kind of the floating type. */
		if (spec->counts[FE_SPEC_COMPLEX] != 0) {
			kind = FE_TY_COMPLEX_DOUBLE;
			if (long_count != 0)
				kind = FE_TY_COMPLEX_LDOUBLE;
		}

		break;

	case SPEC_HEAD_INT128:
		kind = FE_TY_INT128;
		if (is_unsigned != 0)
			kind = FE_TY_UINT128;

		break;

	case SPEC_HEAD_INTEGER:
		kind = FE_TY_INT;
		if (long_count == 2)
			kind = FE_TY_LLONG;
		else if (long_count == 1)
			kind = FE_TY_LONG;

		/* unsigned selects the unsigned kind of the integer type. */
		if (is_unsigned != 0) {
			if (kind == FE_TY_LLONG)
				kind = FE_TY_ULLONG;
			else if (kind == FE_TY_LONG)
				kind = FE_TY_ULONG;
			else
				kind = FE_TY_UINT;
		}

		break;

	default:
		break;
	}

	/* Takes the shared basic type and adds the qualifiers. */
	type = fe_type_basic(ctx, kind);
	if (spec->quals != 0)
		type = fe_type_qualified(ctx, type, spec->quals);

	/* Succeeded: the type the words name. */
	return type;
}

/* Parses a struct or union specifier and its member list; *has_member_list is set when the list is written here. */
static const struct fe_type *
parse_struct_or_union(
	struct fe_ctx *ctx,
	enum fe_type_kind kind,
	int *has_member_list)
{
	const struct fe_token *token;
	struct fe_record *record;
	struct fe_attrs attrs;
	struct fe_attrs tag_attrs;
	struct fe_record *old_record;
	const char *tag;
	struct zc_loc loc;
	struct zc_loc tag_loc;
	const char *kind_name;
	int has_brace;
	int has_semicolon;
	int has_attrs;
	int has_tag_seq;
	int declare_here;
	int is_redefinition;
	int same;
	int status;
	const char *shown;
	int from_system;

	kind_name = "struct";
	if (kind == FE_TY_UNION)
		kind_name = "union";

	/* Takes the keyword. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads attributes written before the tag. */
	memset(&attrs, 0, sizeof(attrs));
	status = parse_attributes_if_present(ctx, &attrs);
	if (status != 0)
		return ctx->basic[FE_TY_INT];

	memset(&tag_attrs, 0, sizeof(tag_attrs));
	status = parse_tag_attribute_sequence(ctx, &tag_attrs, &has_tag_seq);
	if (status != 0)
		return ctx->basic[FE_TY_INT];

	/* The marks among the GNU attributes before the tag are the tag's, as those of the standard sequence are. */
	merge_marks(&tag_attrs, &attrs);

	/* Reads the tag, when there is one. */
	tag = NULL;
	tag_loc = loc;
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT) {
		tag = token->spelling;
		tag_loc = token->loc;
		fe_advance(&ctx->lexer);
	}

	/* A member list defines the type. */
	has_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
	if (has_brace != 0) {
		*has_member_list = 1;
		record = NULL;
		if (tag != NULL)
			record = tag_record(ctx, tag, kind, &tag_loc, 1);

		/*
		 * A tag defined twice in one scope, or by another kind, gets a fresh record that is not entered in the scope, so the members still parse.
		 *
		 * Procedure referenced: [C23] 6.7.3.4p1 (a second definition of the
		 * same tag in the same scope is allowed when it agrees with the
		 * first): the fresh record is compared with the first once its members
		 * are read, and the first stays the type of the tag.
		 *
		 * A definition inside the member list of the same tag is a nested
		 * redefinition, and its members go into a fresh record as well.
		 * Procedure referenced: [C23] 6.7.3.4p1 (one shall not be nested
		 * within the other), [C17] 6.7.2.3p1.
		 */
		old_record = NULL;
		is_redefinition = 0;
		if (record != NULL && record->being_defined != 0) {
			zc_error(ctx->diag, &tag_loc, "nested redefinition of '%s %s'", kind_name, tag);
			record = NULL;
		} else if (record != NULL && record->complete != 0) {
			if (ctx->options->standard >= FE_STD_C23) {
				old_record = record;
				is_redefinition = 1;
			} else {
				zc_error(ctx->diag, &tag_loc, "redefinition of '%s %s'", kind_name, tag);
			}

			record = NULL;
		}

		/* A tag that cannot be used gets a fresh record so the members still parse. */
		if (record == NULL)
			record = new_tag_record(ctx, kind, tag, &loc);

		/* Enters the member list; the layout attributes must be set before the record is completed. */
		fe_advance(&ctx->lexer);
		shown = "<unnamed>";
		if (tag != NULL)
			shown = tag;

		from_system = in_system_header(ctx);
		fe_builtin_check_place(ctx, &tag_loc, &attrs, FE_PLACE_TAG, shown, from_system);
		has_attrs = attrs_present(&attrs);
		if (has_attrs != 0)
			fe_builtin_apply_record_attrs(ctx, record, &attrs);

		/* packed and aligned in the standard syntax after the keyword lay the type out the same way. */
		fe_builtin_apply_record_attrs(ctx, record, &tag_attrs);

		/* While a second definition is read, the first one, which the tag names, says so as well. */
		record->being_defined = 1;
		if (old_record != NULL)
			old_record->being_defined = 1;
		status = parse_member_declarations(ctx, record);
		record->being_defined = 0;
		if (old_record != NULL)
			old_record->being_defined = 0;

		/* A second definition that agrees with the first declares the first type; one that does not is a redefinition. */
		if (is_redefinition != 0 && status == 0) {
			same = same_tag_content(ctx, old_record, record);
			if (same != 0) {
				apply_tag_attrs(ctx, old_record, &tag_attrs, 1, &tag_loc);
				return old_record->type;
			}

			zc_error(ctx->diag, &tag_loc, "redefinition of '%s %s'", kind_name, tag);
		}

		/* The attributes after the keyword mark the type from its definition on. */
		apply_tag_attrs(ctx, record, &tag_attrs, 1, &tag_loc);

		/* Succeeded: the completed type. */
		return record->type;
	}

	/* Without a member list the tag names a type declared elsewhere. */
	if (tag == NULL) {
		zc_error(ctx->diag, &loc, "expected a tag or '{' after '%s'", kind_name);
		return ctx->basic[FE_TY_INT];
	}

	/* "struct S ;" declares a new type in the current scope, hiding an outer one. */
	has_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
	declare_here = 0;
	if (has_semicolon != 0)
		declare_here = 1;

	record = tag_record(ctx, tag, kind, &tag_loc, declare_here);
	if (record == NULL)
		return ctx->basic[FE_TY_INT];

	/*
	 * Attributes mark the tag in a declaration of the form struct [[...]] S ; and in
	 * a definition, and cannot be written in a mere reference to it.
	 *
	 * Procedure referenced: [C23] 6.7.3.4p11 (the attribute specifier sequence
	 * of struct-or-union attribute-specifier-sequence identifier ; appertains to the
	 * type), 6.7.3.4 EXAMPLE 1 (void g(struct [[deprecated]] S s) is invalid).
	 */
	if (has_semicolon != 0) {
		/* packed lays out only a definition, as in GCC; aligned raises the alignment of the definition to come, as in GCC and Clang. */
		if (tag_attrs.packed != 0)
			zc_warning(ctx->diag, &tag_loc, "'gnu::packed' attribute is ignored in a declaration of '%s %s' without its members", kind_name, tag);

		if (tag_attrs.aligned != 0 && record->complete != 0)
			zc_warning(ctx->diag, &tag_loc, "'gnu::aligned' attribute is ignored after '%s %s' is defined", kind_name, tag);

		tag_attrs.packed = 0;
		fe_builtin_apply_record_attrs(ctx, record, &tag_attrs);
		apply_tag_attrs(ctx, record, &tag_attrs, 0, &tag_loc);
	} else if (has_tag_seq != 0) {
		zc_error(ctx->diag, &tag_loc, "attributes cannot be written in a reference to '%s %s'", kind_name, tag);
	} else {
		/* Naming a deprecated type is a use of it. */
		fe_attr_note_use(ctx, record->attrs, tag, &tag_loc);
	}

	/* Succeeded: the type the tag names, possibly still incomplete. */
	return record->type;
}

/* Parses the member declarations of a struct or union. */
static int
parse_member_declarations(
	struct fe_ctx *ctx,
	struct fe_record *record)
{
	struct zc_vec members;
	struct fe_declspec spec;
	struct fe_member entry;
	struct fe_member *slot;
	struct fe_attrs trailing;
	struct fe_attrs member_attrs;
	struct fe_attr_seq leading;
	const struct fe_type *base;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned count;
	unsigned saved_extension;
	unsigned long errors_before;
	int is_semicolon;
	int is_brace;
	int is_assert;
	int is_comma;
	int is_anonymous;
	int collides;
	int at_end;
	int from_system;
	int has_attrs;
	int has_leading;
	int status;
	int failed;
	const char *shown;

	zc_vec_init(&members, sizeof(struct fe_member));
	errors_before = ctx->diag->error_count;
	failed = 0;

	/* Reads declarations until the closing brace; an __extension__ silences only the declaration it is in. */
	saved_extension = ctx->extension_depth;
	for (;;) {
		ctx->extension_depth = saved_extension;
		at_end = token_is_end(ctx);
		if (at_end != 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			zc_error(ctx->diag, &loc, "expected '}' at the end of the member list");
			break;
		}

		is_brace = token_is_punct(ctx, 0, FE_P_RBRACE);
		if (is_brace != 0)
			break;

		/* A stray semicolon between members is accepted. */
		is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
		if (is_semicolon != 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			if (ctx->options->pedantic != 0 && token->from_system_header == 0)
				zc_warning(ctx->diag, &loc, "ISO C does not allow an extra ';' in a member list");

			fe_advance(&ctx->lexer);
			continue;
		}

		/* A static assertion may stand among the members. */
		is_assert = token_is_keyword(ctx, 0, FE_KW_STATIC_ASSERT);
		if (is_assert != 0) {
			status = parse_static_assert(ctx);
			if (status != 0)
				failed = 1;

			continue;
		}

		/* An attribute specifier sequence at the start appertains to each member the declaration declares. */
		status = fe_attr_parse_sequence(ctx, &leading);
		if (status != 0) {
			failed = 1;
			skip_declaration(ctx);
			continue;
		}

		memset(&member_attrs, 0, sizeof(member_attrs));
		status = fe_attr_apply(ctx, &leading, FE_AP_MEMBER, &member_attrs);
		if (status != 0)
			failed = 1;

		/* Reads the specifier-qualifier list; a bad one is skipped to its semicolon. */
		status = parse_declspec(ctx, &spec, DECL_STORAGE_NONE, 0);
		if (status != 0) {
			failed = 1;
			skip_declaration(ctx);
			continue;
		}

		/* Function specifiers belong only to function declarations (C11 6.7.2.1p1, 6.7.4p2). */
		if (spec.is_inline != 0 || spec.is_noreturn != 0) {
			zc_error(ctx->diag, &spec.loc, "a function specifier in a declaration that declares no function");
			failed = 1;
		}

		base = declspec_type(ctx, &spec);

		/* A declaration with no declarator is an unnamed struct or union member, or declares only a tag. */
		is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
		if (is_semicolon != 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			from_system = token->from_system_header;
			fe_advance(&ctx->lexer);

			/* The attributes of a member declaration belong to its declarators, which this one lacks (C23 6.7.3.2p9). */
			has_leading = attr_seq_present(&leading);
			if (has_leading != 0) {
				zc_error(ctx->diag, &leading.loc, "attributes at the start of a member declaration need a declarator");
				failed = 1;
				continue;
			}

			/* The struct or union is written right here with no tag, so its members become members of this one, whatever stands before its keyword. */
			is_anonymous = 0;
			if (spec.named != NULL &&
			    (spec.named->kind == FE_TY_STRUCT ||
			     spec.named->kind == FE_TY_UNION)) {
				if (spec.named->record->tag == NULL && spec.has_member_list != 0)
					is_anonymous = 1;
			}

			/* An unnamed struct or union brings its members into the enclosing one. */
			if (is_anonymous != 0) {
				/* restrict is for pointers; the members are kept, so later uses of them are not errors too. */
				if ((spec.quals & FE_QUAL_RESTRICT) != 0)
					zc_error(ctx->diag, &loc, "restrict requires a pointer type");

				count = (unsigned)members.count;
				collides = anonymous_names_collide(ctx, (const struct fe_member *)members.items, count, spec.named->record);
				if (collides != 0) {
					zc_error(ctx->diag, &loc, "duplicate member in an unnamed struct or union member");
					failed = 1;
					continue;
				}

				fe_extension(ctx, &loc, from_system, FE_EXT_ANON_MEMBER, "an unnamed struct or union member");

				memset(&entry, 0, sizeof(entry));
				entry.name = NULL;
				entry.type = base;
				entry.is_anonymous = 1;
				entry.loc = spec.loc;

				/* _Alignas raises the member's alignment; the packed and aligned attributes before the keyword do not apply to it, as in GCC. */
				if (spec.alignas != 0)
					apply_member_alignment(ctx, &entry, base, spec.alignas, &spec.loc);

				slot = zc_vec_push(&members);
				*slot = entry;
				continue;
			}

			/* A declaration that names no member is harmless, but it does nothing. */
			if (from_system == 0)
				zc_warning(ctx->diag, &loc, "declaration does not declare anything");

			continue;
		}

		/* Reads the declarators of this declaration. */
		for (;;) {
			status = parse_member_declarator(ctx, &members, base, spec.alignas, &member_attrs, &spec.attrs);
			if (status != 0) {
				failed = 1;
				skip_declaration(ctx);
				break;
			}

			is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
			if (is_comma != 0) {
				fe_advance(&ctx->lexer);
				continue;
			}

			status = expect_semicolon(ctx);
			if (status != 0) {
				failed = 1;
				skip_declaration(ctx);
			}

			break;
		}
	}

	ctx->extension_depth = saved_extension;

	/* Takes the closing brace. */
	is_brace = token_is_punct(ctx, 0, FE_P_RBRACE);
	if (is_brace != 0)
		fe_advance(&ctx->lexer);

	/* Carries out #pragma pack lines seen up to the closing brace, then records the active packing alignment. */
	fe_builtin_carry_out_options(ctx);
	record->pack_align = ctx->pack_align;

	/* Attributes after the closing brace change the layout, so they are applied before the record is completed. */
	memset(&trailing, 0, sizeof(trailing));
	status = parse_attributes_if_present(ctx, &trailing);
	if (status != 0)
		failed = 1;

	shown = "<unnamed>";
	if (record->tag != NULL)
		shown = record->tag;

	from_system = in_system_header(ctx);
	fe_builtin_check_place(ctx, &record->loc, &trailing, FE_PLACE_TAG, shown, from_system);
	has_attrs = attrs_present(&trailing);
	if (has_attrs != 0)
		fe_builtin_apply_record_attrs(ctx, record, &trailing);

	/* Their marks are the tag's from here on. */
	apply_tag_attrs(ctx, record, &trailing, 1, &record->loc);

	/* Checks the flexible array member, then lays the record out. */
	count = (unsigned)members.count;
	status = check_flexible_member(ctx, record, (struct fe_member *)members.items, count);
	if (status != 0)
		failed = 1;

	limit_member_depth(ctx, (struct fe_member *)members.items, count);

	status = fe_record_complete(ctx, record, (const struct fe_member *)members.items, count);
	if (status != 0)
		failed = 1;

	zc_vec_free(&members);

	/* Reports whether the member list was damaged. */
	if (failed != 0 || ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the record is complete. */
	return 0;
}

/*
 * Keeps the depth of a struct or union within FE_NESTING_MAX: the members
 * whose type is too deep to be a member of it are diagnosed once for the
 * record, and each takes the type int, so a chain of records cannot grow past
 * the limit.
 */
static void
limit_member_depth(
	struct fe_ctx *ctx,
	struct fe_member *members,
	unsigned count)
{
	unsigned index;
	unsigned depth;
	int reported;

	/* Looks at every member in order. */
	reported = 0;
	for (index = 0; index < count; index++) {
		depth = fe_type_depth(members[index].type);
		if (depth < FE_NESTING_MAX)
			continue;

		if (reported == 0) {
			zc_error(ctx->diag, &members[index].loc, "type is nested too deeply (the limit is %u levels)", (unsigned)FE_NESTING_MAX);
			reported = 1;
		}

		members[index].type = ctx->basic[FE_TY_INT];
	}
}

/*
 * Parses an enum specifier and its enumerators.
 *
 * A specifier with neither an enumerator list nor an enum type specifier
 * names an enumeration seen before; every other form is a definition or a
 * declaration with a fixed underlying type, which parse_enum_definition reads.
 */
static const struct fe_type *
parse_enum(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	struct fe_symbol *symbol;
	struct fe_symbol *constant;
	struct fe_attrs attrs;
	struct fe_attrs tag_attrs;
	struct fe_record *record;
	struct zc_loc loc;
	struct zc_loc tag_loc;
	const struct fe_type *type;
	const char *tag;
	unsigned index;
	int has_brace;
	int has_spec;
	int has_tag_seq;
	int packed;
	int status;
	const char *shown;
	int from_system;

	/* Takes the keyword. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	memset(&attrs, 0, sizeof(attrs));
	status = parse_attributes_if_present(ctx, &attrs);
	if (status != 0)
		return ctx->basic[FE_TY_INT];

	memset(&tag_attrs, 0, sizeof(tag_attrs));
	status = parse_tag_attribute_sequence(ctx, &tag_attrs, &has_tag_seq);
	if (status != 0)
		return ctx->basic[FE_TY_INT];

	/* The marks among the GNU attributes before the tag are the tag's, as those of the standard sequence are. */
	merge_marks(&tag_attrs, &attrs);

	/* Reads the tag, when there is one. */
	tag = NULL;
	tag_loc = loc;
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT) {
		tag = token->spelling;
		tag_loc = token->loc;
		fe_advance(&ctx->lexer);
	}

	/* A colon and a type after the tag make an enum type specifier. */
	has_spec = enum_type_specifier_follows(ctx);
	has_brace = token_is_punct(ctx, 0, FE_P_LBRACE);

	/* Without an enumerator list the tag must name an enumeration seen before. */
	if (has_brace == 0 && has_spec == 0) {
		if (tag == NULL) {
			zc_error(ctx->diag, &loc, "expected a tag or '{' after 'enum'");
			return ctx->basic[FE_TY_INT];
		}

		symbol = fe_scope_lookup_tag(ctx, tag, 0);
		if (symbol == NULL) {
			zc_error(ctx->diag, &tag_loc, "forward reference to 'enum %s'", tag);
			return ctx->basic[FE_TY_INT];
		}

		/* A tag of another kind cannot be used as an enumeration. */
		if (symbol->record->kind != FE_TY_ENUM) {
			zc_error(ctx->diag, &tag_loc, "'%s' defined as wrong kind of tag", tag);
			return ctx->basic[FE_TY_INT];
		}

		/* Attributes cannot be written in a mere reference to the tag. */
		if (has_tag_seq != 0) {
			zc_error(ctx->diag, &tag_loc, "attributes cannot be written in a reference to 'enum %s'", tag);
			return symbol->record->type;
		}

		/* Naming a deprecated enumeration is a use of it. */
		fe_attr_note_use(ctx, symbol->record->attrs, tag, &tag_loc);

		/* Succeeded: the enumeration type. */
		return symbol->record->type;
	}

	/* Judges what the GNU attributes before the tag ask of the enumeration. */
	shown = "<unnamed>";
	if (tag != NULL)
		shown = tag;

	from_system = in_system_header(ctx);
	fe_builtin_check_place(ctx, &tag_loc, &attrs, FE_PLACE_TAG, shown, from_system);

	/* An enumeration keeps the alignment of its underlying type. */
	if (tag_attrs.aligned != 0)
		zc_warning(ctx->diag, &tag_loc, "'gnu::aligned' attribute is ignored on an enumeration");
	else if (attrs.aligned != 0 && from_system == 0)
		zc_warning(ctx->diag, &tag_loc, "'aligned' attribute is ignored on an enumeration");

	/* An enumerator list or an enum type specifier defines or declares the type; packed may stand in either list of attributes after the keyword. */
	packed = 0;
	if (attrs.packed != 0 || tag_attrs.packed != 0)
		packed = 1;

	type = parse_enum_definition(ctx, tag, &tag_loc, &loc, has_spec, packed);

	/*
	 * The attributes after the keyword mark the enumeration, as those after
	 * its list did, and a deprecated one marks the constants it declares
	 * (C23 6.7.13.5 EXAMPLE: the use of an enumerator of a deprecated
	 * enumeration is diagnosed).
	 */
	if (type->kind == FE_TY_ENUM) {
		record = type->record;
		apply_tag_attrs(ctx, record, &tag_attrs, has_brace, &tag_loc);

		if (record->attrs != NULL && record->attrs->deprecated != 0 && has_brace != 0) {
			/* Each constant the enumeration declared is deprecated as well, with the same message unless it has its own. */
			for (index = 0;
			     index < record->member_count;
			     index++) {
				constant = fe_scope_lookup_current(ctx, record->members[index].name);
				if (constant == NULL || constant->kind != FE_SYM_ENUM_CONST)
					continue;

				constant->attrs.deprecated = 1;
				if (constant->attrs.deprecated_message == NULL)
					constant->attrs.deprecated_message = record->attrs->deprecated_message;
			}
		}
	}

	/* Succeeded: the enumeration type. */
	return type;
}

/*
 * Parses an enumeration that has an enumerator list or an enum type specifier.
 *
 * Procedure referenced: [C23] 6.7.3.3p6 (the form enum identifier enum-type-specifier
 * stands only in a declaration of that form unless an enumerator list follows),
 * p7 (two specifiers of one type have compatible underlying types), p8 (a
 * fixed underlying type goes with an enum type specifier in every
 * declaration, and an enumeration without one never has one), 6.7.3.4p4
 * and p6 (a type with a fixed underlying type is complete from its enum
 * type specifier on), 6.7.3.4p1 (a second definition in the same scope that
 * agrees with the first declares the same type).
 */
static const struct fe_type *
parse_enum_definition(
	struct fe_ctx *ctx,
	const char *tag,
	const struct zc_loc *tag_loc,
	const struct zc_loc *loc,
	int has_spec,
	int packed)
{
	struct fe_record *record;
	struct fe_record *old_record;
	struct fe_record *fresh;
	struct fe_symbol *symbol;
	const struct fe_token *token;
	int c23;
	int pre_existing;
	int use_fresh;
	int has_brace;
	int is_semicolon;
	int same;
	int status;

	c23 = 0;
	if (ctx->options->standard >= FE_STD_C23)
		c23 = 1;

	/* Finds out whether the tag is already declared in this scope, and takes its record or makes one. */
	record = NULL;
	pre_existing = 0;
	if (tag != NULL) {
		symbol = fe_scope_lookup_tag(ctx, tag, 1);
		if (symbol != NULL)
			pre_existing = 1;

		record = tag_record(ctx, tag, FE_TY_ENUM, tag_loc, 1);
	}

	if (record == NULL)
		pre_existing = 0;

	/* Decides whether the definition goes into the record the tag names, into a record that stands apart, or compares with the old one. */
	old_record = NULL;
	use_fresh = 0;
	if (record == NULL) {
		/* No tag, or one that cannot be used: a record that is not entered in the scope. */
		use_fresh = 1;
	} else if (record->being_defined != 0 && has_spec == 0) {
		/* A definition inside the enumerator list of the same tag. */
		zc_error(ctx->diag, tag_loc, "nested redefinition of 'enum %s'", tag);
		use_fresh = 1;
	} else if (pre_existing != 0 && has_spec == 0) {
		/* An enumerator list with no enum type specifier over a tag declared before. */
		if (record->complete == 0) {
			/* An earlier list of this tag that failed left the record incomplete: this list completes it. */
			use_fresh = 0;
		} else if (record->enum_fixed != 0) {
			zc_error(ctx->diag, tag_loc, "'enum %s' has a fixed underlying type, so its definition needs the enum type specifier", tag);
			use_fresh = 1;
		} else if (c23 == 0) {
			zc_error(ctx->diag, tag_loc, "redefinition of 'enum %s'", tag);
			use_fresh = 1;
		} else {
			/* A second definition in the same scope: it is read apart and compared with the first. */
			old_record = record;
			use_fresh = 1;
		}
	} else if (pre_existing != 0 && has_spec != 0) {
		/* An enum type specifier over a tag that was declared without one. */
		if (record->enum_fixed == 0) {
			zc_error(ctx->diag, tag_loc, "'enum %s' was declared without a fixed underlying type", tag);
			use_fresh = 1;
		}
	}

	if (use_fresh != 0)
		record = new_tag_record(ctx, FE_TY_ENUM, tag, loc);

	/* Reads the enum type specifier: it fixes the underlying type of a new record and is checked against that of an old one. */
	if (has_spec != 0) {
		/* Before C23 an enum type specifier is an extension. */
		token = fe_peek(&ctx->lexer, 0);
		fe_extension(ctx, &token->loc, token->from_system_header, FE_EXT_ENUM_UNDERLYING, "enum type specifiers");

		parse_enum_type_specifier(ctx, record);

		has_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		if (has_brace == 0) {
			/* Without a list the specifier may only stand in a declaration of the form enum identifier : type ; */
			is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
			if (tag == NULL || is_semicolon == 0)
				zc_error(ctx->diag, loc, "an enum type specifier needs an enumerator list unless it makes the declaration 'enum identifier : type ;'");

			/* Succeeded: the enumeration type, complete from its specifier on. */
			return record->type;
		}

		if (use_fresh == 0 && record->being_defined != 0) {
			/* A definition inside the enumerator list of the same tag: it is read into a record that stands apart. */
			zc_error(ctx->diag, tag_loc, "nested redefinition of 'enum %s'", tag);
			fresh = new_tag_record(ctx, FE_TY_ENUM, tag, loc);
			fresh->enum_underlying = record->enum_underlying;
			fresh->enum_fixed = 1;
			fresh->complete = 1;
			fresh->size = record->size;
			fresh->align = record->align;
			record = fresh;
		} else if (use_fresh == 0 && pre_existing != 0 && record->member_count != 0) {
			/* A fixed enumeration that already has its enumerators is defined a second time: the new list is read apart, and compared from C23 on. */
			if (c23 != 0)
				old_record = record;
			else
				zc_error(ctx->diag, tag_loc, "redefinition of 'enum %s'", tag);

			fresh = new_tag_record(ctx, FE_TY_ENUM, tag, loc);
			fresh->enum_underlying = record->enum_underlying;
			fresh->enum_fixed = 1;
			fresh->complete = 1;
			fresh->size = record->size;
			fresh->align = record->align;
			record = fresh;
		}
	}

	/* A packed attribute after the keyword narrows the enumeration, which is sized when its list ends. */
	if (packed != 0)
		mark_enum_packed(ctx, record, loc);

	/* Takes the opening brace and reads the enumerators. */
	fe_advance(&ctx->lexer);
	record->being_defined = 1;
	if (old_record != NULL)
		old_record->being_defined = 1;
	status = parse_enumerators(ctx, record, old_record, loc);
	record->being_defined = 0;
	if (old_record != NULL)
		old_record->being_defined = 0;
	if (status != 0)
		return record->type;

	/* A second definition in the same scope declares the first type when it agrees with it, and is a redefinition when it does not. */
	if (old_record != NULL) {
		same = same_tag_content(ctx, old_record, record);
		if (same != 0)
			return old_record->type;

		zc_error(ctx->diag, tag_loc, "redefinition of 'enum %s'", tag);
	}

	/* Succeeded: the enumeration type. */
	return record->type;
}

/*
 * Records a packed attribute on an enumeration that is being defined.
 *
 * The narrowest type is chosen when the list ends (complete_enumeration). An
 * enumeration with a fixed underlying type keeps that type, so the attribute
 * is ignored there with a warning, as GCC does.
 */
static void
mark_enum_packed(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct zc_loc *loc)
{
	/* A fixed underlying type already gives the size. */
	if (record->enum_fixed != 0) {
		zc_warning(ctx->diag, loc, "'packed' attribute is ignored on an enumeration with a fixed underlying type");
		return;
	}

	/* Succeeded: the enumeration is narrowed when it is completed. */
	record->packed = 1;
}

/*
 * Tells whether the next tokens are a colon and a type, the enum type specifier of C23, read in every revision: 1 or 0.
 *
 * Procedure referenced: [C23] 6.7.3.3p5 (the longest sequence of tokens that
 * is a specifier-qualifier-list is the enum type specifier); a colon that is
 * followed by anything else is the colon of a bit-field, as in
 * struct { enum E : 4; }.
 */
static int
enum_type_specifier_follows(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	int is_colon;
	int starts;

	is_colon = token_is_punct(ctx, 0, FE_P_COLON);
	if (is_colon == 0)
		return 0;

	/* The words that start a type but that parse_declspec does not read yet count as well, so the error is about the type. */
	token = fe_peek(&ctx->lexer, 1);
	if (token->kind == FE_T_KEYWORD) {
		if (token->keyword == FE_KW_BITINT)
			return 1;

		if (token->keyword == FE_KW_TYPEOF)
			return 1;

		if (token->keyword == FE_KW_TYPEOF_UNQUAL)
			return 1;
	}

	/* A word that starts the specifiers of a type, or a typedef name. */
	starts = token_starts_specifiers(ctx, 1, 1);

	/* Succeeded: whether a type follows the colon. */
	return starts;
}

/*
 * Reads the enum type specifier : type of an enumeration and fixes its underlying type; 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.3.3p5 (the type is an integer type that is
 * neither an enumeration nor a bit-precise integer type, and the
 * underlying type is its unqualified, non-atomic version; an alignment
 * specifier violates a constraint, footnote 135), p7 (the underlying types of
 * two specifiers of one type are compatible), 6.7.3.4p6 (the type is complete
 * from the specifier on).
 *
 * A record that already has a fixed underlying type is only checked.
 */
static int
parse_enum_type_specifier(
	struct fe_ctx *ctx,
	struct fe_record *record)
{
	const struct fe_token *token;
	const struct fe_type *type;
	const struct fe_type *base;
	struct fe_declspec spec;
	struct zc_loc loc;
	uint64_t size;
	int integer;
	int failed;
	int status;

	/* Takes the colon. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	/* Reads the specifier-qualifier list; a storage class is refused there. */
	failed = 0;
	status = parse_declspec(ctx, &spec, DECL_STORAGE_NONE, 0);
	if (status != 0)
		failed = 1;

	/* A function specifier or an alignment specifier is not allowed in the list. */
	if (failed == 0) {
		if (spec.is_inline != 0 || spec.is_noreturn != 0 || spec.is_thread_local != 0 || spec.alignas != 0) {
			zc_error(ctx->diag, &loc, "a function specifier or an alignment specifier is not allowed in an enum type specifier");
			failed = 1;
		}
	}

	/* The underlying type is the unqualified, non-atomic integer type the specifiers name. */
	base = ctx->basic[FE_TY_INT];
	if (failed == 0) {
		type = declspec_type(ctx, &spec);
		base = type->unqualified;

		/* An enumeration or a bit-precise integer type cannot be the underlying type. */
		integer = fe_type_is_integer(base);
		if (base->kind == FE_TY_ENUM || base->kind == FE_TY_BITINT || base->kind == FE_TY_UBITINT) {
			integer = 0;
		}

		if (integer == 0) {
			zc_error(ctx->diag, &loc, "the underlying type of an enumeration must be an integer type that is neither an enumeration nor a bit-precise integer type");
			failed = 1;
			base = ctx->basic[FE_TY_INT];
		}

		/* An enumeration has no 128-bit constants. */
		integer = fe_type_is_int128(base);
		if (integer != 0) {
			zc_error(ctx->diag, &loc, "a 128-bit integer is not supported as the underlying type of an enumeration");
			failed = 1;
			base = ctx->basic[FE_TY_INT];
		}
	}

	/* A record with a fixed underlying type already: the two have to be compatible. */
	if (record->enum_fixed != 0) {
		if (failed == 0) {
			if (record->enum_underlying->kind != base->kind) {
				zc_error(ctx->diag, &loc, "the underlying type of an enumeration is not the same as in its other declaration");
				failed = 1;
			}
		}

		if (failed != 0)
			return -1;

		return 0;
	}

	/* The underlying type is fixed, and the enumeration is complete from here on. */
	record->enum_underlying = base;
	record->enum_fixed = 1;
	record->complete = 1;
	size = fe_type_size(ctx, base, &loc);
	record->size = size;
	record->align = fe_type_align(ctx, base);

	/* Reports whether the specifier was damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the underlying type is fixed. */
	return 0;
}

/*
 * Reads the enumerators of a list and completes the enumeration; 0, or -1 when the list is cut short by a diagnostic.
 *
 * old_record is the first definition of the same tag in the scope when this
 * list is a second definition, NULL otherwise: the constants of the first
 * definition stay, and none is declared again.
 *
 * Procedure referenced: [C23] 6.7.3.3p3 (a value of a fixed type is
 * representable in it, and an implicit value never steps past its maximum),
 * p4 (a type exists that holds every value), p10 (the value of an enumerator),
 * p12 (the type of a constant while the list is read: int when the value
 * fits, else the type of the expression; after an implicit step the same
 * type, or a larger one of the same sign), p13 and p15 (the compatible type
 * chosen at completion, and the type of the constants after it), p14 (a
 * constant may be declared again with the same value in a second definition
 * of its enumeration).  Before C23 every value of an enumeration without a
 * fixed underlying type has to fit int; with one (an extension there) the
 * rules of C23 hold.
 */
static int
parse_enumerators(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_record *old_record,
	const struct zc_loc *loc)
{
	const struct fe_token *token;
	struct fe_expr *expr;
	struct fe_symbol *symbol;
	struct enum_entry entry;
	struct enum_entry *slot;
	struct enum_value value;
	struct enum_value previous;
	struct fe_attrs enumerator_attrs;
	struct fe_attrs gnu;
	struct fe_attrs trailing;
	struct fe_attr_seq sequence;
	struct zc_vec entries;
	struct zc_loc name_loc;
	struct zc_loc comma_loc;
	const struct fe_type *enum_type;
	const struct fe_type *chosen;
	const char *name;
	uint64_t bits;
	unsigned count;
	int c23;
	int fixed;
	int has_previous;
	int has_equal;
	int has_value;
	int has_negative;
	int overflowed;
	int fits;
	int is_comma;
	int is_brace;
	int from_system;
	int status;
	const char *shown;

	c23 = 0;
	if (ctx->options->standard >= FE_STD_C23)
		c23 = 1;

	fixed = record->enum_fixed;
	enum_type = record->type;
	from_system = 0;
	has_previous = 0;
	has_negative = 0;
	memset(&previous, 0, sizeof(previous));
	zc_vec_init(&entries, sizeof(struct enum_entry));

	/* Reads enumerators; each is in scope as soon as it is read, so the next one can use it. */
	for (;;) {
		is_brace = token_is_punct(ctx, 0, FE_P_RBRACE);
		if (is_brace != 0)
			break;

		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_IDENT) {
			name_loc = token->loc;
			zc_error(ctx->diag, &name_loc, "expected an enumerator name");
			skip_declaration(ctx);
			zc_vec_free(&entries);
			return -1;
		}

		name = token->spelling;
		name_loc = token->loc;
		from_system = token->from_system_header;
		fe_advance(&ctx->lexer);

		/* An attribute specifier sequence after the constant appertains to it. */
		memset(&enumerator_attrs, 0, sizeof(enumerator_attrs));
		status = fe_attr_parse_sequence(ctx, &sequence);
		if (status != 0) {
			skip_declaration(ctx);
			zc_vec_free(&entries);
			return -1;
		}

		status = fe_attr_apply(ctx, &sequence, FE_AP_ENUMERATOR, &enumerator_attrs);
		if (status != 0) {
			skip_declaration(ctx);
			zc_vec_free(&entries);
			return -1;
		}

		/* GNU attributes may follow the sequence; only their marks mean anything for a constant. */
		memset(&gnu, 0, sizeof(gnu));
		status = parse_attributes_if_present(ctx, &gnu);
		if (status != 0) {
			skip_declaration(ctx);
			zc_vec_free(&entries);
			return -1;
		}

		fe_builtin_check_place(ctx, &name_loc, &gnu, FE_PLACE_ENUMERATOR, name, from_system);
		merge_marks(&enumerator_attrs, &gnu);

		/* An explicit value is a constant expression; one that cannot be evaluated leaves the implicit value. */
		has_value = 0;
		memset(&value, 0, sizeof(value));
		has_equal = token_is_punct(ctx, 0, FE_P_ASSIGN);
		if (has_equal != 0) {
			fe_advance(&ctx->lexer);
			status = parse_constant_expression(ctx, "enumerator value", &expr);
			if (status != 0) {
				skip_declaration(ctx);
				zc_vec_free(&entries);
				return -1;
			}

			status = evaluate_enumerator(ctx, expr, &value);
			if (status != 0)
				has_value = 1;
		}

		/* Without an explicit value the first constant is 0 and every other is the one before it plus 1. */
		overflowed = 0;
		if (has_value == 0) {
			if (has_previous == 0) {
				value.magnitude = 0;
				value.negative = 0;
				value.type = ctx->basic[FE_TY_INT];
			} else {
				value = previous;
				status = enum_value_add_one(&value);
				if (status == 0)
					overflowed = 1;
			}
		}

		/* Checks the value against what the enumeration allows, and gives the constant its type. */
		if (fixed != 0) {
			/* A fixed underlying type holds every value; the constant has the enumerated type. */
			fits = 0;
			if (overflowed == 0)
				fits = enum_value_fits(ctx, &value, record->enum_underlying, &name_loc);

			if (fits == 0) {
				if (has_value != 0)
					zc_error(ctx->diag, &name_loc, "value of enumerator '%s' is not representable in the underlying type", name);
				else
					zc_error(ctx->diag, &name_loc, "the implicit value of enumerator '%s' is past the largest value of the underlying type", name);

				value.magnitude = 0;
				value.negative = 0;
			}

			value.type = enum_type;
		} else if (c23 != 0) {
			/* Without a fixed type the constant is an int when its value fits, else of the type the rules of the standard give. */
			chosen = NULL;
			if (overflowed == 0) {
				fits = enum_value_fits(ctx, &value, ctx->basic[FE_TY_INT], &name_loc);
				if (fits != 0) {
					chosen = ctx->basic[FE_TY_INT];
				} else if (has_value != 0) {
					chosen = enum_expression_type(ctx, &value, &name_loc);
				} else {
					chosen = enum_wider_type(ctx, &value, previous.type, &name_loc);
				}
			}

			/* An implicit value past the largest signed value takes unsigned long or unsigned long long, as GCC does; only -pedantic reports it. */
			if (chosen == NULL && overflowed == 0 && has_value == 0) {
				chosen = enum_wider_type(ctx, &value, ctx->basic[FE_TY_ULONG], &name_loc);
				if (chosen != NULL && from_system == 0) {
					if (ctx->options->pedantic_errors != 0)
						zc_error(ctx->diag, &name_loc, "the value of enumerator '%s' is past the largest signed value", name);
					else if (ctx->options->pedantic != 0)
						zc_warning(ctx->diag, &name_loc, "the value of enumerator '%s' is past the largest signed value", name);
				}
			}

			if (chosen == NULL) {
				zc_error(ctx->diag, &name_loc, "no integer type can represent the value of enumerator '%s'", name);
				value.magnitude = 0;
				value.negative = 0;
				chosen = ctx->basic[FE_TY_INT];
			}

			value.type = chosen;
		} else {
			/* Before C23 the value has to fit int. */
			fits = 0;
			if (overflowed == 0)
				fits = enum_value_fits(ctx, &value, ctx->basic[FE_TY_INT], &name_loc);

			if (fits == 0) {
				zc_error(ctx->diag, &name_loc, "value of enumerator '%s' is outside the range of int", name);
				value.magnitude = 0;
				value.negative = 0;
			}

			value.type = ctx->basic[FE_TY_INT];
		}

		if (value.negative != 0)
			has_negative = 1;

		/* Declares the constant. A second definition declares none: the constants of the first stay, and the list is judged when it ends. */
		bits = enum_value_bits(&value);
		symbol = NULL;
		if (old_record == NULL)
			symbol = declare_enumerator(ctx, name, &name_loc, bits, value.negative, value.type, &enumerator_attrs);

		/* Keeps the enumerator until the enumeration is complete. */
		entry.name = name;
		entry.value = value;
		entry.symbol = symbol;
		slot = zc_vec_push(&entries);
		*slot = entry;

		previous = value;
		has_previous = 1;

		/* A comma goes on to the next enumerator; a trailing comma is an extension. */
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma == 0)
			break;

		token = fe_peek(&ctx->lexer, 0);
		comma_loc = token->loc;
		fe_advance(&ctx->lexer);
		is_brace = token_is_punct(ctx, 0, FE_P_RBRACE);
		if (is_brace != 0)
			fe_extension(ctx, &comma_loc, from_system, FE_EXT_ENUM_COMMA, "a trailing comma in an enumerator list");
	}

	/* Takes the closing brace. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RBRACE, "the enumerator list");
	if (status == 0)
		skip_declaration(ctx);

	/* Attributes after the list are read before the enumeration is completed, since packed changes its size; their marks are the tag's. */
	memset(&trailing, 0, sizeof(trailing));
	parse_attributes_if_present(ctx, &trailing);
	shown = "<unnamed>";
	if (record->tag != NULL)
		shown = record->tag;

	from_system = in_system_header(ctx);
	fe_builtin_check_place(ctx, loc, &trailing, FE_PLACE_TAG, shown, from_system);
	if (trailing.aligned != 0 && from_system == 0)
		zc_warning(ctx->diag, loc, "'aligned' attribute is ignored on an enumeration");

	if (trailing.packed != 0)
		mark_enum_packed(ctx, record, loc);

	apply_tag_attrs(ctx, record, &trailing, 1, loc);

	/* An enumeration has at least one enumerator. */
	count = (unsigned)entries.count;
	if (count == 0)
		zc_error(ctx->diag, loc, "an enumeration needs at least one enumerator");

	/* Completes the enumeration: its compatible type, the type of its constants and its enumerators. */
	complete_enumeration(ctx, record, old_record, (const struct enum_entry *)entries.items, count, has_negative, loc);
	zc_vec_free(&entries);

	/* Succeeded: the enumeration is complete. */
	return 0;
}

/*
 * Completes an enumeration once its list is read.
 *
 * One with a fixed underlying type keeps that type in every revision. Any
 * other whose values all fit int is compatible with unsigned int when no
 * value is negative and with int when one is; its constants are int. In C23
 * one with a value that int does not hold is compatible with the first of
 * unsigned int, long, unsigned long, long long and unsigned long long that
 * holds every value; its constants then have the enumerated type. A second
 * definition keeps the constants of the first.
 *
 * Values referenced: [C23] 6.7.3.3p13 (the choice of the compatible type is
 * implementation-defined and shall hold every value), p15 (the type of the
 * constants after completion); [AAPCS64] "Enumerated types" (unsigned int
 * unless a value is negative).
 */
static void
complete_enumeration(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_record *old_record,
	const struct enum_entry *entries,
	unsigned count,
	int has_negative,
	const struct zc_loc *loc)
{
	struct fe_member *members;
	const struct fe_type *compatible;
	const enum fe_type_kind *ladder;
	uint64_t size;
	unsigned index;
	int c23;

	c23 = 0;
	if (ctx->options->standard >= FE_STD_C23)
		c23 = 1;

	/* An enumeration without a fixed underlying type picks the type that holds every value. */
	if (c23 != 0 && record->enum_fixed == 0) {
		compatible = enum_completed_type(ctx, enum_completion_ladder, 6, entries, count, loc);
		if (compatible == NULL) {
			zc_error(ctx->diag, loc, "no integer type can represent every value of the enumeration");
			compatible = ctx->basic[FE_TY_INT];
		}

		/* int is not recorded here, and the constants stay int; another type is recorded, and the constants take the enumerated type. */
		if (compatible->kind != FE_TY_INT) {
			record->enum_underlying = compatible;
			size = fe_type_size(ctx, compatible, loc);
			record->size = size;
			record->align = fe_type_align(ctx, compatible);

			if (old_record == NULL) {
				for (index = 0; index < count; index++) {
					if (entries[index].symbol != NULL)
						entries[index].symbol->type = record->type;
				}
			}
		}
	}

	/*
	 * A packed enumeration without a fixed underlying type is compatible with
	 * the narrowest integer type that holds every value, signed only when a
	 * value is negative, in every standard; its constants keep the type the
	 * rule above gave them.
	 */
	if (record->packed != 0 && record->enum_fixed == 0) {
		ladder = enum_packed_unsigned_ladder;
		if (has_negative != 0)
			ladder = enum_packed_signed_ladder;

		compatible = enum_completed_type(ctx, ladder, 5, entries, count, loc);
		if (compatible != NULL) {
			record->enum_underlying = compatible;
			record->size = fe_type_size(ctx, compatible, loc);
			record->align = fe_type_align(ctx, compatible);
		}
	}

	/* Any other enumeration with no negative value whose values fit int is compatible with unsigned int, as in GCC and clang; its constants stay int. */
	if (record->packed == 0 && record->enum_underlying == NULL && has_negative == 0)
		record->enum_underlying = ctx->basic[FE_TY_UINT];

	/* The enumerators are kept as members: the name, and the value in its type as the offset. */
	if ((c23 != 0 || record->enum_fixed != 0) && count != 0) {
		members = zc_arena_alloc(&ctx->arena, count * sizeof(*members), 8);
		memset(members, 0, count * sizeof(*members));
		for (index = 0; index < count; index++) {
			members[index].name = entries[index].name;
			members[index].type = record->type;
			members[index].offset = enum_value_bits(&entries[index].value);
		}

		record->members = members;
		record->member_count = count;
	}

	/* The enumeration is complete once its list is read; one with no negative enumerator reads as unsigned in a bit-field. */
	record->complete = 1;
	record->enum_unsigned = has_negative == 0;
}

/*
 * Evaluates the explicit value of an enumerator into value, with the type of
 * the expression: 1, or 0 when it has no usable value, after a diagnostic
 * outside the syntax-only mode.
 */
static int
evaluate_enumerator(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	struct enum_value *value)
{
	struct fe_const constant;
	uint64_t bits;
	int status;

	/* The syntax-only mode knows only the literals. */
	if (ctx->options->syntax_only != 0) {
		status = evaluate_constant(ctx, expr, "enumerator value", &bits);
		if (status != 1)
			return 0;

		enum_value_set_bits(ctx, value, bits, expr->type);
		value->type = expr->type;
		return 1;
	}

	/* Otherwise the expression is an integral constant expression of any width. */
	status = fe_const_integer(ctx, expr, "enumerator value", &constant);
	if (status == 0)
		return 0;

	/* No enumeration here holds a value whose magnitude takes more than 64 bits. */
	status = enum_value_set_constant(ctx, value, &constant);
	if (status == 0) {
		zc_error(ctx->diag, &expr->loc, "enumerator value is too large");
		return 0;
	}

	value->type = constant.type;

	/* Succeeded: the value and its type. */
	return 1;
}

/*
 * Sets an enumerator value from an integer constant of any width: 1, or 0
 * when its magnitude does not fit 64 bits.
 */
static int
enum_value_set_constant(
	struct fe_ctx *ctx,
	struct enum_value *value,
	const struct fe_const *constant)
{
	int is_signed;

	/* A constant without the sign is its own magnitude. */
	is_signed = fe_type_is_signed(ctx, constant->type);
	if (is_signed == 0 || (int64_t)constant->bits_high >= 0) {
		if (constant->bits_high != 0)
			return 0;

		value->negative = 0;
		value->magnitude = constant->bits;
		return 1;
	}

	/* The magnitude of a negative one takes 64 bits when the upper half holds nothing but the sign, which the least value below zero in 64 bits, all zero there, does not leave. */
	if (constant->bits_high != ~(uint64_t)0 || constant->bits == 0)
		return 0;

	value->negative = 1;
	value->magnitude = (uint64_t)0 - constant->bits;

	/* Succeeded: the magnitude and the sign. */
	return 1;
}

/*
 * Sets an enumerator value from the 64 bits a constant expression of type gave.
 *
 * The sign comes from the type, so that the least signed value and the
 * greatest unsigned value of 64 bits both have a form.
 */
static void
enum_value_set_bits(
	struct fe_ctx *ctx,
	struct enum_value *value,
	uint64_t bits,
	const struct fe_type *type)
{
	int is_signed;

	/* A constant with no type of its own (the syntax-only pass) is an int. */
	is_signed = 1;
	if (type != NULL)
		is_signed = fe_type_is_signed(ctx, type);

	/* A negative value of a signed type is its magnitude and a sign. */
	value->negative = 0;
	value->magnitude = bits;
	if (is_signed != 0 && (int64_t)bits < 0) {
		value->negative = 1;
		value->magnitude = (uint64_t)0 - bits;
	}
}

/* Returns the value as 64 bits, two's complement when it is negative: the value of the constant in its type, extended to 64 bits. */
static uint64_t
enum_value_bits(
	const struct enum_value *value)
{
	/* A negative value is the two's complement of its magnitude. */
	if (value->negative != 0)
		return (uint64_t)0 - value->magnitude;

	/* Succeeded: the value is its magnitude. */
	return value->magnitude;
}

/* Adds 1 to a value: 1, or 0 when the result does not fit in 64 bits. */
static int
enum_value_add_one(
	struct enum_value *value)
{
	/* A negative value moves toward zero. */
	if (value->negative != 0) {
		value->magnitude--;
		if (value->magnitude == 0)
			value->negative = 0;

		return 1;
	}

	/* The largest unsigned 64 bit value has no successor. */
	if (value->magnitude == (uint64_t)0 - 1)
		return 0;

	value->magnitude++;

	/* Succeeded: the next value. */
	return 1;
}

/* Tells whether a value is representable in an integer type: 1 or 0. */
static int
enum_value_fits(
	struct fe_ctx *ctx,
	const struct enum_value *value,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	uint64_t size;
	uint64_t limit;
	unsigned width;
	int is_signed;

	/* _Bool holds 0 and 1. */
	if (type->kind == FE_TY_BOOL) {
		if (value->negative != 0)
			return 0;

		if (value->magnitude > 1)
			return 0;

		return 1;
	}

	size = fe_type_size(ctx, type, loc);
	width = (unsigned)(size * 8);
	is_signed = fe_type_is_signed(ctx, type);

	/* A type wider than 64 bits holds every magnitude, and the sign when it has one. */
	if (width > 64) {
		if (value->negative != 0 && is_signed == 0)
			return 0;

		return 1;
	}

	/* A negative value needs a signed type that reaches down to it. */
	if (value->negative != 0) {
		if (is_signed == 0)
			return 0;

		limit = (uint64_t)1 << (width - 1);
		if (value->magnitude > limit)
			return 0;

		return 1;
	}

	/* A signed type reaches 2^(width-1) - 1. */
	if (is_signed != 0) {
		limit = ((uint64_t)1 << (width - 1)) - 1;
		if (value->magnitude > limit)
			return 0;

		return 1;
	}

	/* An unsigned type reaches 2^width - 1, and 64 bits hold every magnitude. */
	if (width >= 64)
		return 1;

	limit = ((uint64_t)1 << width) - 1;
	if (value->magnitude > limit)
		return 0;

	/* Succeeded: the value is in range. */
	return 1;
}

/*
 * Returns the type of an enumeration constant whose explicit value does not fit int: the type of its expression, or the first integer type that holds it; NULL when none does.
 *
 * Procedure referenced: [C23] 6.7.3.3p12 (the type of the integer constant
 * expression when its value is not representable by an int).
 */
static const struct fe_type *
enum_expression_type(
	struct fe_ctx *ctx,
	const struct enum_value *value,
	const struct zc_loc *loc)
{
	const struct fe_type *candidate;
	const struct fe_type *first;
	int integer;
	int fits;

	/* The type of the expression, when it is an integer type that holds the value. */
	candidate = value->type;
	if (candidate != NULL) {
		if (candidate->kind == FE_TY_ENUM && candidate->record->enum_underlying != NULL)
			candidate = candidate->record->enum_underlying;

		candidate = candidate->unqualified;
		integer = fe_type_is_integer(candidate);
		if (integer != 0 && candidate->kind != FE_TY_ENUM && candidate->kind != FE_TY_BOOL) {
			fits = enum_value_fits(ctx, value, candidate, loc);
			if (fits != 0)
				return candidate;
		}
	}

	/* Otherwise the first type of the ladder that holds it. */
	first = enum_first_fit(ctx, value, loc);

	/* Succeeded: the type, or NULL when no type holds the value. */
	return first;
}

/*
 * Returns the type of the constant that follows previous_type by an implicit step: the same type when the value fits it, otherwise the next larger type of the same sign; NULL when none holds the value.
 */
static const struct fe_type *
enum_wider_type(
	struct fe_ctx *ctx,
	const struct enum_value *value,
	const struct fe_type *previous_type,
	const struct zc_loc *loc)
{
	const enum fe_type_kind *ladder;
	const struct fe_type *type;
	unsigned start;
	unsigned index;
	int fits;
	int is_signed;

	/* A 128-bit previous type is in no ladder and holds the next value too, as none here takes more than 64 bits. */
	if (previous_type != NULL) {
		if (previous_type->kind == FE_TY_INT128 || previous_type->kind == FE_TY_UINT128)
			return previous_type;
	}

	/* A signed previous type steps through the signed types; an unsigned one through the unsigned types. */
	ladder = enum_signed_ladder;
	if (previous_type != NULL) {
		is_signed = fe_type_is_signed(ctx, previous_type);
		if (is_signed == 0)
			ladder = enum_unsigned_ladder;
	}

	/* The search starts at the previous type itself. */
	start = 0;
	if (previous_type != NULL) {
		for (index = 0; index < 3; index++) {
			if (ladder[index] == previous_type->kind)
				start = index;
		}
	}

	/* Takes the first type that holds the value. */
	for (index = start; index < 3; index++) {
		type = fe_type_basic(ctx, ladder[index]);
		fits = enum_value_fits(ctx, value, type, loc);
		if (fits != 0)
			return type;
	}

	/* No type holds the value. */
	return NULL;
}

/* Returns the first integer type that holds an explicit or implicit value, in the order of the signed then the unsigned types of each rank; NULL when none does. */
static const struct fe_type *
enum_first_fit(
	struct fe_ctx *ctx,
	const struct enum_value *value,
	const struct zc_loc *loc)
{
	const struct fe_type *type;
	unsigned index;
	int fits;

	/* Tries the ladder from int up. */
	for (index = 0; index < 6; index++) {
		type = fe_type_basic(ctx, enum_completion_ladder[index]);
		fits = enum_value_fits(ctx, value, type, loc);
		if (fits != 0)
			return type;
	}

	/* No type holds the value. */
	return NULL;
}

/* Returns the first integer type of a ladder of length kinds that holds every value of the enumerators; NULL when none does. */
static const struct fe_type *
enum_completed_type(
	struct fe_ctx *ctx,
	const enum fe_type_kind *ladder,
	unsigned length,
	const struct enum_entry *entries,
	unsigned count,
	const struct zc_loc *loc)
{
	const struct fe_type *type;
	unsigned index;
	unsigned entry_index;
	int fits;
	int all_fit;

	/* Tries each type of the ladder against every value. */
	for (index = 0; index < length; index++) {
		type = fe_type_basic(ctx, ladder[index]);
		all_fit = 1;
		for (entry_index = 0; entry_index < count; entry_index++) {
			fits = enum_value_fits(ctx, &entries[entry_index].value, type, loc);
			if (fits == 0) {
				all_fit = 0;
				break;
			}
		}

		if (all_fit != 0)
			return type;
	}

	/* No type holds every value. */
	return NULL;
}

/* Tells whether an enumeration has an enumerator of the name and the value: 1 or 0. */
static int
enum_has_enumerator(
	const struct fe_record *record,
	const char *name,
	uint64_t bits)
{
	unsigned index;
	int same;

	/* Looks at every enumerator the record keeps. */
	for (index = 0; index < record->member_count; index++) {
		same = strcmp(record->members[index].name, name);
		if (same != 0)
			continue;

		if (record->members[index].offset == bits)
			return 1;
	}

	/* No enumerator has them. */
	return 0;
}

/* Parses a declarator as one nesting level; NULL after a diagnostic. */
static struct fe_declarator *
parse_declarator(
	struct fe_ctx *ctx,
	int allow_abstract,
	int allow_named)
{
	struct fe_declarator *declarator;
	int status;

	status = fe_nest_enter(ctx, "declarator");
	if (status != 0)
		return NULL;

	declarator = parse_declarator_nested(ctx, allow_abstract, allow_named);
	fe_nest_leave(ctx);
	return declarator;
}

/*
 * Parses a declarator of an init-declarator list, and the asm label that may
 * follow it (before the attributes that follow it, or after them as well);
 * NULL after a diagnostic.
 */
static struct fe_declarator *
parse_declarator_with_label(
	struct fe_ctx *ctx)
{
	struct fe_declarator *declarator;
	int has_label;
	int status;

	/* Reads the declarator itself. */
	declarator = parse_declarator(ctx, 0, 1);
	if (declarator == NULL)
		return NULL;

	/* An asm label gives the declared name the symbol name of its text; attributes may follow it. */
	has_label = token_is_keyword(ctx, 0, FE_KW_ASM);
	if (has_label != 0) {
		fe_advance(&ctx->lexer);
		status = parse_asm_string(ctx, "the asm label", 0, &declarator->asm_name);
		if (status != 0)
			return NULL;

		status = parse_attributes_if_present(ctx, &declarator->attrs);
		if (status != 0)
			return NULL;
	}

	/* Succeeded: the declarator with its label, if it has one. */
	return declarator;
}

/*
 * Reads ( "text" ) after an asm word and interns the text: 0, or -1 after a diagnostic.
 *
 * The strings next to each other were joined by the token source already.  A
 * wide string or a text with a zero byte in it is refused, because the
 * assembler reads the text as a line of narrow characters.
 */
static int
parse_asm_string(
	struct fe_ctx *ctx,
	const char *context,
	int is_file_scope,
	const char **text)
{
	const struct fe_token *token;
	const void *zero;
	int status;

	/* The text is written in parentheses. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, context);
	if (status == 0)
		return -1;

	/* It is one narrow string literal with no zero byte inside. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind != FE_T_STRING || token->element_size != 1) {
		zc_error(ctx->diag, &token->loc, "expected a string literal in %s", context);
		return -1;
	}

	zero = memchr(token->bytes, 0, token->element_count - 1);
	if (zero != NULL) {
		zc_error(ctx->diag, &token->loc, "the string of %s has a zero byte in it", context);
		return -1;
	}

	/* Interns the text without its terminating zero. */
	*text = pp_intern(ctx->pp, (const char *)token->bytes, token->element_count - 1);
	fe_advance(&ctx->lexer);

	/* Operands and clobbers belong to the asm statement of a function body. */
	token = fe_peek(&ctx->lexer, 0);
	if (is_file_scope != 0 && token->kind == FE_T_PUNCT && (token->punct == FE_P_COLON || token->punct == FE_P_COLONCOLON)) {
		zc_error(ctx->diag, &token->loc, "extended asm is only allowed inside a function");
		return -1;
	}

	/* The closing parenthesis ends the text. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, context);
	if (status == 0)
		return -1;

	/* Succeeded: the text is read. */
	return 0;
}

/* Parses an asm declaration at file scope and keeps its text for the output: 0, or -1 after a diagnostic. */
static int
parse_toplevel_asm(
	struct fe_ctx *ctx)
{
	const char **slot;
	const char *text;
	int status;

	/* Takes the asm word, the text in parentheses and the semicolon. */
	fe_advance(&ctx->lexer);
	status = parse_asm_string(ctx, "the asm declaration", 1, &text);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	status = expect_semicolon(ctx);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* Keeps the text in the order it was written. */
	slot = zc_vec_push(&ctx->toplevel_asm);
	*slot = text;

	/* Succeeded: the text is kept. */
	return 0;
}

/* Parses a declarator, abstract or named as allowed. */
static struct fe_declarator *
parse_declarator_nested(
	struct fe_ctx *ctx,
	int allow_abstract,
	int allow_named)
{
	struct fe_declarator *declarator;
	struct fe_declarator *inner;
	const struct fe_token *token;
	int status;
	int is_paren;
	int is_star;
	int nested;
	unsigned call_conv;
	int call_conv_conflict;

	declarator = zc_arena_alloc(&ctx->arena, sizeof(*declarator), 8);
	token = fe_peek(&ctx->lexer, 0);
	declarator->loc = token->loc;

	/*
	 * Reads the pointers and attributes that come before the name, in
	 * whatever order they stand: "(EFIAPI *name)" has an attribute before
	 * its star, and the star after it still belongs to this declarator.
	 */
	for (;;) {
		status = parse_pointers(ctx, declarator);
		if (status != 0)
			return NULL;

		status = parse_attributes_if_present(ctx, &declarator->attrs);
		if (status != 0)
			return NULL;

		is_star = token_is_punct(ctx, 0, FE_P_STAR);
		if (is_star == 0)
			break;
	}

	/* Reads the name, or a parenthesized declarator, or nothing for an abstract one. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT && allow_named != 0) {
		declarator->name = token->spelling;
		declarator->loc = token->loc;
		fe_advance(&ctx->lexer);
	} else {
		nested = 0;
		is_paren = token_is_punct(ctx, 0, FE_P_LPAREN);
		if (is_paren != 0)
			nested = nested_declarator_follows(ctx, allow_abstract);

		/* A parenthesized declarator inside the declarator. */
		if (nested != 0) {
			fe_advance(&ctx->lexer);
			inner = parse_declarator(ctx, allow_abstract, allow_named);
			if (inner == NULL)
				return NULL;

			status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the declarator");
			if (status == 0)
				return NULL;

			/* The declared name and its attributes are those of the declarator inside, except the calling convention, which goes on the type the inside declarator receives. */
			declarator->inner = inner;
			declarator->name = inner->name;
			declarator->loc = inner->loc;
			call_conv = declarator->attrs.call_conv;
			call_conv_conflict = declarator->attrs.call_conv_conflict;
			fe_decl_merge_attrs(&declarator->attrs, &inner->attrs);
			declarator->attrs.call_conv = call_conv;
			declarator->attrs.call_conv_conflict = call_conv_conflict;
		} else if (allow_abstract == 0) {
			zc_error(ctx->diag, &token->loc, "expected an identifier or '(' in a declarator");
			return NULL;
		}
	}

	/* Reads the array and function suffixes, then attributes that follow the declarator. */
	status = parse_suffixes(ctx, declarator);
	if (status != 0)
		return NULL;

	status = parse_attributes_if_present(ctx, &declarator->attrs);
	if (status != 0)
		return NULL;

	/* Succeeded: the declarator as written. */
	return declarator;
}

/* Parses the pointer part of a declarator. */
static int
parse_pointers(
	struct fe_ctx *ctx,
	struct fe_declarator *declarator)
{
	struct zc_vec derives;
	struct fe_derive entry;
	struct fe_derive *slot;
	struct fe_attr_seq sequence;
	const struct fe_token *token;
	enum fe_keyword keyword;
	unsigned qualifier;
	struct fe_derive *joined;
	unsigned count;
	int is_star;
	int is_paren;
	int at_attr;
	int status;
	int failed;
	int from_system;

	zc_vec_init(&derives, sizeof(struct fe_derive));
	failed = 0;

	/* Reads one star and its qualifiers at a time. */
	for (;;) {
		is_star = token_is_punct(ctx, 0, FE_P_STAR);
		if (is_star == 0)
			break;

		token = fe_peek(&ctx->lexer, 0);
		memset(&entry, 0, sizeof(entry));
		entry.kind = FE_DERIVE_POINTER;
		entry.loc = token->loc;
		fe_advance(&ctx->lexer);

		/* The qualifiers after a star qualify the pointer itself. */
		for (;;) {
			/* An attribute specifier sequence after the star appertains to the pointer type. */
			at_attr = fe_attr_at_start(ctx);
			if (at_attr != 0) {
				status = fe_attr_parse_sequence(ctx, &sequence);
				if (status != 0) {
					failed = 1;
					break;
				}

				/* A misplaced attribute is reported, and the declarator is still read. */
				fe_attr_apply(ctx, &sequence, FE_AP_POINTER, NULL);
				continue;
			}

			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_KEYWORD)
				break;

			keyword = token->keyword;
			from_system = token->from_system_header;
			qualifier = 0;
			if (keyword == FE_KW_CONST || keyword == FE_KW_CONST_ALT)
				qualifier = FE_QUAL_CONST;
			else if (keyword == FE_KW_VOLATILE || keyword == FE_KW_VOLATILE_ALT)
				qualifier = FE_QUAL_VOLATILE;
			else if (keyword == FE_KW_RESTRICT)
				qualifier = FE_QUAL_RESTRICT;
			else if (keyword == FE_KW_ATOMIC) {
				is_paren = token_is_punct(ctx, 1, FE_P_LPAREN);
				if (is_paren == 0)
					qualifier = FE_QUAL_ATOMIC;
			}

			/* Attributes between the qualifiers are collected into the declarator. */
			if (keyword == FE_KW_ATTRIBUTE) {
				status = parse_attributes_if_present(ctx, &declarator->attrs);
				if (status != 0)
					failed = 1;

				continue;
			}

			/* A word that is not a qualifier ends the list. */
			if (qualifier == 0)
				break;

			/* restrict is an extension of the dialect. */
			if (keyword == FE_KW_RESTRICT)
				fe_extension(ctx, &token->loc, from_system, FE_EXT_RESTRICT, token->spelling);

			entry.quals |= qualifier;
			fe_advance(&ctx->lexer);
		}

		slot = zc_vec_push(&derives);
		*slot = entry;
	}

	/* Keeps the derivations in the arena, in the order written, after those an earlier call read. */
	count = (unsigned)derives.count;
	if (count != 0) {
		joined = zc_arena_alloc(&ctx->arena, ((size_t)declarator->pointer_count + count) * sizeof(*joined), 8);
		if (declarator->pointer_count != 0)
			memcpy(joined, declarator->pointers, (size_t)declarator->pointer_count * sizeof(*joined));

		memcpy(joined + declarator->pointer_count, derives.items, (size_t)count * sizeof(*joined));
		declarator->pointers = joined;
		declarator->pointer_count += count;
	}

	zc_vec_free(&derives);

	/* Reports whether an attribute list was damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the pointers are read. */
	return 0;
}

/* Parses the array and function suffixes of a declarator. */
static int
parse_suffixes(
	struct fe_ctx *ctx,
	struct fe_declarator *declarator)
{
	struct zc_vec derives;
	struct fe_derive entry;
	struct fe_derive *slot;
	const struct fe_derive *last;
	struct fe_attr_seq sequence;
	const struct fe_token *token;
	enum fe_attr_place place;
	unsigned count;
	int is_close;
	int at_attr;
	int status;
	int failed;

	zc_vec_init(&derives, sizeof(struct fe_derive));
	failed = 0;

	/* Reads suffixes left to right until a token that is not one. */
	for (;;) {
		/*
		 * An attribute specifier sequence after the identifier appertains to the
		 * entity, after an array declarator to the array type, and after a
		 * function declarator to the function type.
		 *
		 * Procedure referenced: [C23] 6.7.7.1 (attributes after the
		 * identifier), 6.7.7.3p3 (after an array declarator), 6.7.7.4p3
		 * (after a function declarator).
		 */
		at_attr = fe_attr_at_start(ctx);
		if (at_attr != 0) {
			status = fe_attr_parse_sequence(ctx, &sequence);
			if (status != 0) {
				failed = 1;
				break;
			}

			place = FE_AP_DECLARATOR;
			if (derives.count != 0) {
				last = zc_vec_at(&derives, derives.count - 1);
				if (last->kind == FE_DERIVE_ARRAY)
					place = FE_AP_ARRAY;
				else
					place = FE_AP_FUNCTION_TYPE;
			}

			/* A misplaced attribute is reported, and the declarator is still read. */
			if (place == FE_AP_DECLARATOR)
				fe_attr_apply(ctx, &sequence, place, &declarator->attrs);
			else
				fe_attr_apply(ctx, &sequence, place, NULL);

			continue;
		}

		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_PUNCT)
			break;

		memset(&entry, 0, sizeof(entry));
		entry.loc = token->loc;

		/* An array suffix, with or without a length. */
		if (token->punct == FE_P_LBRACKET) {
			entry.kind = FE_DERIVE_ARRAY;
			entry.from_system_header = token->from_system_header;
			fe_advance(&ctx->lexer);

			/* The later standards read the whole bracket, with their own forms. */
			if (ctx->options->standard != FE_STD_C89) {
				status = parse_vla_suffix(ctx, &entry);
				if (status != 0) {
					failed = 1;
					break;
				}
			} else {
				is_close = token_is_punct(ctx, 0, FE_P_RBRACKET);
				if (is_close != 0) {
					fe_advance(&ctx->lexer);
				} else {
					status = parse_constant_expression(ctx, "array size", &entry.length);
					if (status != 0) {
						failed = 1;
						break;
					}

					status = fe_expect_punct(&ctx->lexer, FE_P_RBRACKET, "the array size");
					if (status == 0) {
						failed = 1;
						break;
					}
				}
			}
		} else if (token->punct == FE_P_LPAREN) {
			/* A function suffix with its parameters. */
			entry.kind = FE_DERIVE_FUNCTION;
			fe_advance(&ctx->lexer);
			status = parse_parameters(ctx, &entry);
			if (status != 0) {
				failed = 1;
				break;
			}
		} else {
			break;
		}

		slot = zc_vec_push(&derives);
		*slot = entry;
	}

	/* Keeps the derivations in the arena, in the order written. */
	count = (unsigned)derives.count;
	if (count != 0) {
		declarator->suffixes = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(*declarator->suffixes), 8);
		memcpy(declarator->suffixes, derives.items, (size_t)count * sizeof(*declarator->suffixes));
		declarator->suffix_count = count;
	}

	zc_vec_free(&derives);

	/* Reports whether a suffix was damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the suffixes are read. */
	return 0;
}

/* Parses a parameter type list or an identifier list. */
static int
parse_parameters(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	int status;

	/* The parameters are in a scope of their own until the declarator ends. */
	fe_scope_push(ctx, FE_SCOPE_PROTOTYPE);
	status = parse_parameter_list(ctx, derive);
	fe_scope_pop(ctx);

	/* Reports whether the list was read. */
	if (status != 0)
		return -1;

	/* Succeeded: the parameters are read. */
	return 0;
}

/* Reads the parameters after the opening parenthesis, in the prototype scope, through the closing one. */
static int
parse_parameter_list(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	struct zc_vec params;
	struct zc_vec symbols;
	struct zc_vec typeofs;
	struct zc_vec lengths;
	struct fe_func_info *info;
	struct fe_declspec spec;
	struct fe_declarator *declarator;
	struct fe_param entry;
	struct fe_param *param_slot;
	struct fe_symbol **symbol_slot;
	struct fe_expr **typeof_slot;
	struct fe_expr **length_slot;
	struct fe_symbol *symbol;
	struct fe_attrs param_attrs;
	struct fe_attr_seq leading;
	const struct fe_type *base;
	const struct fe_type *type;
	const struct fe_type *declared;
	const struct fe_token *token;
	struct zc_loc loc;
	struct zc_loc star_loc;
	unsigned count;
	unsigned saved_extension;
	int is_close;
	int is_void;
	int is_ellipsis;
	int is_comma;
	int is_typedef_name;
	int is_empty;
	int has_star;
	int failed;
	int status;
	struct fe_attrs checked;
	const char *shown;
	int from_system;

	info = zc_arena_alloc(&ctx->arena, sizeof(*info), 8);
	derive->func = info;

	/*
	 * An empty list says nothing about the parameters before C23, and is
	 * the same prototype as "(void)" from C23.
	 *
	 * Procedure referenced: [C23] 6.7.7.4p13 (a function declarator
	 * without a parameter type list is declared as if it had the keyword
	 * void, and provides a prototype).
	 */
	is_close = token_is_punct(ctx, 0, FE_P_RPAREN);
	if (is_close != 0) {
		fe_advance(&ctx->lexer);
		if (ctx->options->standard >= FE_STD_C23)
			info->prototyped = 1;

		return 0;
	}

	/* "(void)" is a prototype with no parameters. */
	is_void = token_is_keyword(ctx, 0, FE_KW_VOID);
	is_close = token_is_punct(ctx, 1, FE_P_RPAREN);
	if (is_void != 0 && is_close != 0) {
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
		info->prototyped = 1;
		return 0;
	}

	/* A name that is not a type starts an identifier list of the old style. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_IDENT) {
		is_typedef_name = fe_is_typedef_name(ctx, token->spelling);
		if (is_typedef_name == 0) {
			status = parse_identifier_list(ctx, derive);
			if (status != 0)
				return -1;

			return 0;
		}
	}

	/* Reads declarations of parameters separated by commas; an __extension__ silences only its own parameter. */
	info->prototyped = 1;
	zc_vec_init(&params, sizeof(struct fe_param));
	zc_vec_init(&symbols, sizeof(struct fe_symbol *));
	zc_vec_init(&typeofs, sizeof(struct fe_expr *));
	zc_vec_init(&lengths, sizeof(struct fe_expr *));
	failed = 0;
	saved_extension = ctx->extension_depth;
	for (;;) {
		ctx->extension_depth = saved_extension;

		/* A trailing ellipsis makes the function variadic. */
		is_ellipsis = token_is_punct(ctx, 0, FE_P_ELLIPSIS);
		if (is_ellipsis != 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			fe_advance(&ctx->lexer);
			/* Before C23 the ellipsis follows a named parameter; C23 allows it alone (6.7.7.4). */
			if (params.count == 0 && ctx->options->standard < FE_STD_C23) {
				zc_error(ctx->diag, &loc, "'...' needs a named parameter before it");
				failed = 1;
			}

			info->variadic = 1;
			status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "'...'");
			if (status == 0) {
				failed = 1;
				skip_to_close_paren(ctx);
			}

			break;
		}

		/* An attribute specifier sequence at the start appertains to the parameter. */
		status = fe_attr_parse_sequence(ctx, &leading);
		if (status != 0) {
			failed = 1;
			skip_to_close_paren(ctx);
			break;
		}

		memset(&param_attrs, 0, sizeof(param_attrs));
		status = fe_attr_apply(ctx, &leading, FE_AP_PARAMETER, &param_attrs);
		if (status != 0)
			failed = 1;

		/* Reads the specifiers and the declarator of one parameter. */
		status = parse_declspec(ctx, &spec, DECL_STORAGE_REGISTER, 1);
		if (status != 0) {
			failed = 1;
			skip_to_close_paren(ctx);
			break;
		}

		/* A parameter has to say something: "f(int a,)" has no second parameter. */
		is_empty = declspec_is_empty(&spec);
		if (is_empty != 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			zc_error(ctx->diag, &loc, "expected a parameter declaration");
			failed = 1;
			skip_to_close_paren(ctx);
			break;
		}

		base = declspec_type(ctx, &spec);
		declarator = parse_declarator(ctx, 1, 1);
		if (declarator == NULL) {
			failed = 1;
			skip_to_close_paren(ctx);
			break;
		}

		type = declarator_type(ctx, declarator, base, &spec.attrs);
		declared = type;
		type = adjust_parameter_type(ctx, type);
		type = apply_parameter_forms(ctx, declarator, type);
		loc = declarator->loc;

		/* The attributes after the parameter's name are those of the parameter; nodiscard and noreturn are for functions only. */
		reject_function_attrs(ctx, &declarator->attrs, &loc);

		/* Judges what the attributes of the declaration ask of a parameter. */
		checked = spec.attrs;
		fe_decl_merge_attrs(&checked, &declarator->attrs);
		fe_decl_merge_attrs(&checked, &param_attrs);
		shown = "<unnamed>";
		if (declarator->name != NULL)
			shown = declarator->name;

		from_system = in_system_header(ctx);
		fe_builtin_check_place(ctx, &loc, &checked, FE_PLACE_PARAMETER, shown, from_system);

		clear_function_attrs(&declarator->attrs);
		fe_decl_merge_attrs(&param_attrs, &declarator->attrs);

		/* A named parameter lives in a stack slot, which an aligned attribute cannot ask more of than the slots of the targets give. */
		if (param_attrs.aligned > AUTOMATIC_ALIGN_LIMIT && declarator->name != NULL)
			zc_error(ctx->diag, &loc, "requested alignment is not supported for the parameter '%s'", declarator->name);

		/* A [*] in a parameter is remembered, since a definition cannot have one. */
		if (derive->has_star_parameter == 0) {
			has_star = declarator_find_star(declarator, &star_loc);
			if (has_star != 0) {
				derive->has_star_parameter = 1;
				derive->star_loc = star_loc;
			}
		}

		/* A parameter of type void is only the single "(void)" form. */
		if (type->kind == FE_TY_VOID) {
			zc_error(ctx->diag, &loc, "a parameter cannot have type void");
			type = ctx->basic[FE_TY_INT];
			failed = 1;
		}

		/* A named parameter is declared in the prototype scope, where it hides a typedef of the same name. */
		symbol = NULL;
		if (declarator->name != NULL) {
			symbol = fe_scope_lookup_current(ctx, declarator->name);
			if (symbol != NULL) {
				zc_error(ctx->diag, &loc, "redefinition of parameter '%s'", declarator->name);
				failed = 1;
				symbol = NULL;
			} else {
				symbol = fe_scope_declare(ctx, declarator->name, FE_SYM_OBJECT, &loc);
				symbol->type = type;
				symbol->storage = spec.storage;
				symbol->is_param = 1;
				symbol->defined = 1;
				symbol->attrs = param_attrs;

				/* The sizes in the type of a parameter are those of its declaration. */
				if (fe_type_is_variably_modified(type) != 0)
					claim_vla_nodes(type, symbol);
			}
		}

		/* Remembers the parameter in the list, with its symbol in step. */
		memset(&entry, 0, sizeof(entry));
		entry.name = declarator->name;
		entry.type = type;
		entry.loc = loc;
		if (spec.storage == FE_SC_REGISTER)
			entry.storage_register = 1;

		param_slot = zc_vec_push(&params);
		*param_slot = entry;
		symbol_slot = zc_vec_push(&symbols);
		*symbol_slot = symbol;

		/* The operand of a typeof in the specifiers is kept with the parameter, to be evaluated on entry. */
		typeof_slot = zc_vec_push(&typeofs);
		*typeof_slot = spec.typeof_expr;

		/* The size of the array the parameter was declared as is kept too, since the adjusted type no longer has it. */
		length_slot = zc_vec_push(&lengths);
		*length_slot = dropped_vla_length(declared);

		/* A comma goes on to the next parameter, the closing parenthesis ends the list. */
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			fe_advance(&ctx->lexer);
			continue;
		}

		status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the parameter list");
		if (status == 0) {
			failed = 1;
			skip_to_close_paren(ctx);
		}

		break;
	}

	ctx->extension_depth = saved_extension;

	/* Keeps the parameters and their symbols in the arena. */
	count = (unsigned)params.count;
	info->param_count = count;
	if (count != 0) {
		info->params = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_param), 8);
		memcpy((void *)info->params, params.items, (size_t)count * sizeof(struct fe_param));
		derive->param_symbols = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_symbol *), 8);
		memcpy(derive->param_symbols, symbols.items, (size_t)count * sizeof(struct fe_symbol *));
		derive->param_typeof_exprs = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_expr *), 8);
		memcpy(derive->param_typeof_exprs, typeofs.items, (size_t)count * sizeof(struct fe_expr *));
		derive->param_dropped_lengths = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_expr *), 8);
		memcpy(derive->param_dropped_lengths, lengths.items, (size_t)count * sizeof(struct fe_expr *));
	}

	zc_vec_free(&params);
	zc_vec_free(&symbols);
	zc_vec_free(&typeofs);
	zc_vec_free(&lengths);

	/* Reports whether the list was damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the parameter list is read. */
	return 0;
}

/* Reads the names of an old-style identifier list and the closing parenthesis. */
static int
parse_identifier_list(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	struct zc_vec names;
	struct zc_vec locations;
	const char **name_slot;
	struct zc_loc *location_slot;
	const char **existing;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned count;
	unsigned index;
	int is_comma;
	int same;
	int status;
	int failed;

	zc_vec_init(&names, sizeof(const char *));
	zc_vec_init(&locations, sizeof(struct zc_loc));
	failed = 0;

	/* Reads identifiers separated by commas. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		if (token->kind != FE_T_IDENT) {
			zc_error(ctx->diag, &loc, "expected a parameter name");
			failed = 1;
			skip_to_close_paren(ctx);
			break;
		}

		/* The same name twice in one list is an error. */
		existing = (const char **)names.items;
		for (index = 0; index < (unsigned)names.count; index++) {
			same = strcmp(existing[index], token->spelling);
			if (same == 0) {
				zc_error(ctx->diag, &loc, "duplicate parameter name '%s'", token->spelling);
				failed = 1;
			}
		}

		name_slot = zc_vec_push(&names);
		*name_slot = token->spelling;
		location_slot = zc_vec_push(&locations);
		*location_slot = loc;
		fe_advance(&ctx->lexer);

		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			fe_advance(&ctx->lexer);
			continue;
		}

		status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the identifier list");
		if (status == 0) {
			failed = 1;
			skip_to_close_paren(ctx);
		}

		break;
	}

	/* Keeps the identifiers in the arena; whether they are allowed here is decided when the type is built. */
	count = (unsigned)names.count;
	if (count != 0) {
		derive->identifiers = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(const char *), 8);
		memcpy(derive->identifiers, names.items, (size_t)count * sizeof(const char *));
		derive->identifier_locs = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct zc_loc), 8);
		memcpy(derive->identifier_locs, locations.items, (size_t)count * sizeof(struct zc_loc));
		derive->identifier_count = count;
	}

	zc_vec_free(&names);
	zc_vec_free(&locations);

	/* Reports whether the list was damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the identifier list is read. */
	return 0;
}

/* '(' starts a nested declarator, not parameters. */
static int
nested_declarator_follows(
	struct fe_ctx *ctx,
	int allow_abstract)
{
	const struct fe_token *token;
	int is_typedef_name;

	/* Where a name is required, a parenthesis can only open a nested declarator. */
	if (allow_abstract == 0)
		return 1;

	/* Looks at the token after the parenthesis. */
	token = fe_peek(&ctx->lexer, 1);

	/* Words that start specifiers begin a parameter list; an attribute begins a nested declarator. */
	if (token->kind == FE_T_KEYWORD) {
		if (token->keyword == FE_KW_ATTRIBUTE)
			return 1;

		return 0;
	}

	/* A name is a nested declarator unless it is a typedef name (C90 6.5.4.3). */
	if (token->kind == FE_T_IDENT) {
		is_typedef_name = fe_is_typedef_name(ctx, token->spelling);
		if (is_typedef_name != 0)
			return 0;

		return 1;
	}

	/* A star, a parenthesis or a bracket begins a nested abstract declarator. */
	if (token->kind == FE_T_PUNCT) {
		if (token->punct == FE_P_STAR ||
		    token->punct == FE_P_LPAREN ||
		    token->punct == FE_P_LBRACKET)
			return 1;
	}

	/* Anything else, such as ')' or '...', belongs to a parameter list. */
	return 0;
}

/*
 * Builds the type a declarator gives to base.
 *
 * Procedure referenced: [C99] 6.7.3 paragraph 2 (types other than pointer
 * types derived from object or incomplete types shall not be
 * restrict-qualified): a restrict in the specifiers of a type that is not a
 * pointer is diagnosed once per declarator.  C90 has no restrict qualifier,
 * and its reserved spellings are accepted as they were.
 */
static const struct fe_type *
declarator_type(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_type *base,
	const struct fe_attrs *spec_attrs)
{
	const struct fe_type *type;
	const struct fe_derive *outermost;

	/* The qualifiers and static inside brackets belong to the outermost array of a parameter. */
	outermost = declarator_last_derive(declarator);
	check_array_forms(ctx, declarator, outermost);

	/* A restrict that the specifiers put on something that is not a pointer. */
	if ((base->quals & FE_QUAL_RESTRICT) != 0 &&
	    ctx->options->standard != FE_STD_C89 &&
	    base->kind != FE_TY_POINTER)
		zc_error(ctx->diag, &declarator->loc, "restrict requires a pointer type");

	/* Applies the derivations of the declarator, the nested ones last. */
	type = declarator_derive(ctx, declarator, base);

	/* A calling convention written among the specifiers or the declarator goes on the function type. */
	type = apply_call_conv(ctx, declarator, spec_attrs, type);

	/* Succeeded: the declared type. */
	return type;
}

/*
 * Puts the calling convention of ms_abi or sysv_abi on the function type of a
 * declared type.
 *
 * The convention may stand among the specifiers ("EFI_STATUS EFIAPI f(void)")
 * or in the declarator ("(EFIAPI *f)(void)", "f(void) __attribute__((...))");
 * it goes on the first function type that stripping the pointers and arrays
 * from the declared type reaches, and a declared type that reaches none
 * warns and keeps the type.  Two different conventions are an error.  A
 * declaration of the Microsoft convention may not take or return a long
 * double, whose size and passing the compilers of that convention do not
 * agree on, and may not return a 128-bit integer.
 */
static const struct fe_type *
apply_call_conv(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_attrs *spec_attrs,
	const struct fe_type *type)
{
	const struct fe_type *result;
	unsigned call_conv;
	int conflict;

	/* The specifiers and the declarator are the two places a convention can be written. */
	call_conv = declarator->attrs.call_conv;
	conflict = declarator->attrs.call_conv_conflict;
	if (spec_attrs != NULL) {
		if (spec_attrs->call_conv_conflict != 0)
			conflict = 1;

		if (spec_attrs->call_conv != FE_CC_NONE) {
			if (call_conv != FE_CC_NONE && call_conv != spec_attrs->call_conv)
				conflict = 1;

			if (call_conv == FE_CC_NONE)
				call_conv = spec_attrs->call_conv;
		}
	}

	if (conflict != 0) {
		if (ctx->target->arch == ZC_ARCH_I386)
			zc_error(ctx->diag, &declarator->loc, "conflicting 'regparm' attributes");
		else
			zc_error(ctx->diag, &declarator->loc, "'ms_abi' and 'sysv_abi' attributes are not compatible");

		return type;
	}

	if (call_conv == FE_CC_NONE)
		return type;

	result = attach_call_conv(ctx, &declarator->loc, call_conv, type);

	/* Succeeded: the type with the convention. */
	return result;
}

/*
 * Puts a calling convention on the first function type that stripping the
 * pointers and arrays from type reaches; a type that reaches none warns and
 * stays, and a function type that has another convention already is an error.
 */
static const struct fe_type *
attach_call_conv(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	unsigned call_conv,
	const struct fe_type *type)
{
	const struct fe_type *reached;
	const struct fe_type *result;

	/* A convention belongs to a function type. */
	reached = fe_type_reached_function(type);
	if (reached == NULL) {
		if (call_conv == FE_CC_MS)
			zc_warning(ctx->diag, loc, "'ms_abi' attribute only applies to function types; ignored");
		else if (call_conv == FE_CC_SYSV)
			zc_warning(ctx->diag, loc, "'sysv_abi' attribute only applies to function types; ignored");
		else
			zc_warning(ctx->diag, loc, "'regparm' attribute only applies to function types; ignored");

		return type;
	}

	/* A function type that names a convention (through a typedef) keeps it: another one cannot be written over it. */
	if (reached->func != NULL && reached->func->call_conv != FE_CC_NONE && reached->func->call_conv != call_conv) {
		if (ctx->target->arch == ZC_ARCH_I386)
			zc_error(ctx->diag, loc, "conflicting 'regparm' attributes");
		else
			zc_error(ctx->diag, loc, "'ms_abi' and 'sysv_abi' attributes are not compatible");

		return type;
	}

	if (call_conv == FE_CC_MS) {
		if (ms_type_refused(ctx, reached, loc) != 0)
			return type;
	}

	result = fe_type_with_call_conv(ctx, type, call_conv);

	/* Succeeded: the type with the convention. */
	return result;
}

/*
 * Tells whether a function type of the Microsoft convention would take or
 * return a long double, or return a 128-bit integer: 1 after an error, else
 * 0.
 *
 * GCC and clang return a 128-bit integer of this convention in xmm0, which
 * the code generator does not do; the arguments go by reference, as an
 * aggregate of 16 bytes does.
 */
static int
ms_type_refused(
	struct fe_ctx *ctx,
	const struct fe_type *function_type,
	const struct zc_loc *loc)
{
	const struct fe_func_info *info;
	unsigned index;
	int refused;

	/* The return type and every parameter type are looked at. */
	refused = 0;
	if (function_type->base->kind == FE_TY_LDOUBLE || function_type->base->kind == FE_TY_COMPLEX_LDOUBLE)
		refused = 1;

	info = function_type->func;
	for (index = 0; info != NULL && index < info->param_count && refused == 0; index++) {
		if (info->params[index].type->kind == FE_TY_LDOUBLE || info->params[index].type->kind == FE_TY_COMPLEX_LDOUBLE)
			refused = 1;
	}

	if (refused != 0) {
		zc_error(ctx->diag, loc, "'long double' cannot be passed to or returned from an ms_abi function");
		return refused;
	}

	refused = fe_type_is_int128(function_type->base);
	if (refused != 0)
		zc_error(ctx->diag, loc, "a 128-bit integer cannot be returned from an ms_abi function");

	return refused;
}

/* Applies the pointers, the suffixes and then the nested declarator to a type. */
static const struct fe_type *
declarator_derive(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_type *base)
{
	const struct fe_type *type;
	const struct fe_type *derived;
	unsigned index;
	int too_deep;

	/* The pointers apply to the specifiers' type first, left to right. */
	type = base;
	too_deep = 0;
	for (index = 0; index < declarator->pointer_count && too_deep == 0; index++) {
		/* A restrict pointer to a function is not a restrict pointer to an object or incomplete type. */
		if ((declarator->pointers[index].quals & FE_QUAL_RESTRICT) != 0 &&
		    ctx->options->standard != FE_STD_C89 &&
		    type->kind == FE_TY_FUNCTION)
			zc_error(ctx->diag, &declarator->pointers[index].loc, "restrict requires a pointer to an object type");

		/* A type deeper than the limit is refused once: the type stays what it was, and no derivation after it is applied. */
		derived = apply_derive(ctx, &declarator->pointers[index], type);
		if (fe_type_depth(derived) > FE_NESTING_MAX) {
			zc_error(ctx->diag, &declarator->pointers[index].loc, "type is nested too deeply (the limit is %u levels)", (unsigned)FE_NESTING_MAX);
			too_deep = 1;
		} else {
			type = derived;
		}
	}

	/* The suffixes apply from the right, so "a[2][3]" is an array of 2 arrays of 3. */
	for (index = declarator->suffix_count; index > 0 && too_deep == 0; index--) {
		derived = apply_derive(ctx, &declarator->suffixes[index - 1], type);
		if (fe_type_depth(derived) > FE_NESTING_MAX) {
			zc_error(ctx->diag, &declarator->suffixes[index - 1].loc, "type is nested too deeply (the limit is %u levels)", (unsigned)FE_NESTING_MAX);
			too_deep = 1;
		} else {
			type = derived;
		}
	}

	/* A parenthesized declarator then works on the type built so far; a calling convention it names belongs to the function type that type reaches. */
	if (declarator->inner != NULL && too_deep == 0) {
		if (declarator->inner->attrs.call_conv != FE_CC_NONE)
			type = attach_call_conv(ctx, &declarator->inner->loc, declarator->inner->attrs.call_conv, type);

		type = declarator_derive(ctx, declarator->inner, type);
	}

	/* Succeeded: the type the derivations give. */
	return type;
}

/* Applies one derivation step to a type. */
static const struct fe_type *
apply_derive(
	struct fe_ctx *ctx,
	const struct fe_derive *derive,
	const struct fe_type *base)
{
	const struct fe_type *type;
	struct fe_type *vla_node;
	uint64_t value;
	uint64_t size;
	unsigned align;
	int status;
	int complete;
	int has_flexible;
	int is_vm;

	/* A pointer takes its own qualifiers. */
	if (derive->kind == FE_DERIVE_POINTER) {
		type = fe_type_pointer(ctx, base);
		if (derive->quals != 0)
			type = fe_type_qualified(ctx, type, derive->quals);

		/* Succeeded: the pointer type. */
		return type;
	}

	/* An array needs elements that are complete objects. */
	if (derive->kind == FE_DERIVE_ARRAY) {
		if (base->kind == FE_TY_FUNCTION) {
			zc_error(ctx->diag, &derive->loc, "an array cannot have elements of function type");
			base = ctx->basic[FE_TY_INT];
		}

		complete = fe_type_is_complete(base);
		has_flexible = 0;
		if ((base->kind == FE_TY_STRUCT ||
		     base->kind == FE_TY_UNION) &&
		    base->record->has_flexible_member != 0)
			has_flexible = 1;

		/* Elements of an array have to be complete. */
		if (complete == 0) {
			zc_error(ctx->diag, &derive->loc, "an array cannot have elements of incomplete type");
			base = ctx->basic[FE_TY_INT];
		} else if (has_flexible != 0) {
			zc_error(ctx->diag, &derive->loc, "an array cannot have elements of a type with a flexible array member");
			base = ctx->basic[FE_TY_INT];
		}

		/*
		 * The elements follow each other, so the size of an element has to be a
		 * multiple of its alignment, which only the aligned attribute of a typedef
		 * can break; GCC and clang refuse such an array too.
		 */
		if (complete != 0 && has_flexible == 0) {
			is_vm = fe_type_is_variably_modified(base);
			if (is_vm == 0) {
				size = fe_type_size(ctx, base, &derive->loc);
				align = fe_type_align(ctx, base);
				if (size % align != 0)
					zc_error(ctx->diag, &derive->loc, "the size of an array element is not a multiple of its alignment");
			}
		}

		/* The size * is a variable length array of unspecified size (C99 6.7.5.2p4). */
		if (derive->is_star != 0) {
			type = fe_type_vla(ctx, base, NULL);

			/* Succeeded: the variable length array of unspecified size. */
			return type;
		}

		/* No length written means an array of unknown length. */
		if (derive->length == NULL) {
			type = fe_type_array(ctx, base, 0, 0);

			/* Succeeded: the array of unknown length. */
			return type;
		}

		/* A length that is not constant makes a variable length array (C99 6.7.5.2p4). */
		if (derive->is_vla != 0) {
			type = fe_type_vla(ctx, base, derive->length);

			/* Succeeded: the variable length array. */
			return type;
		}

		/* A written length is a constant greater than zero, or is left unevaluated in the syntax-only mode. */
		status = evaluate_constant(ctx, derive->length, "array size", &value);
		if (status < 0) {
			type = fe_type_array(ctx, base, 1, 1);
			return type;
		}

		/* A length that was not evaluated leaves the array incomplete. */
		if (status == 0) {
			type = fe_type_array(ctx, base, 0, 0);
			return type;
		}

		/* The length of an array has to be greater than zero; zero is accepted as a GNU C extension. */
		if ((int64_t)value < 0) {
			zc_error(ctx->diag, &derive->loc, "the size of an array must be greater than zero");
			type = fe_type_array(ctx, base, 1, 1);
			return type;
		}

		if (value == 0 && ctx->extension_depth == 0 && derive->from_system_header == 0) {
			if (ctx->options->pedantic_errors != 0)
				zc_error(ctx->diag, &derive->loc, "ISO C forbids an array of size zero");
			else if (ctx->options->pedantic != 0)
				zc_warning(ctx->diag, &derive->loc, "ISO C forbids an array of size zero");
		}

		/* An element of variable length makes the array one too, whatever its own length (C99 6.7.5.2p4). */
		if (base->kind == FE_TY_ARRAY && base->is_vla != 0) {
			type = fe_type_vla(ctx, base, derive->length);

			/* The length of this array is a constant, which the compatibility of two such types compares (C99 6.7.5.2p6); a length that is not constant stays 0. */
			vla_node = (struct fe_type *)(void *)type;
			vla_node->array_length = value;
			return type;
		}

		/* Succeeded: the array of the written length. */
		type = fe_type_array(ctx, base, value, 1);
		return type;
	}

	/* A function cannot return a function or an array. */
	if (base->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, &derive->loc, "a function cannot return a function");
		base = ctx->basic[FE_TY_INT];
	} else if (base->kind == FE_TY_ARRAY) {
		zc_error(ctx->diag, &derive->loc, "a function cannot return an array");
		base = ctx->basic[FE_TY_INT];
	}

	/* A list of identifiers only has a meaning in a function definition, which fills in the parameter types first. */
	if (derive->identifier_count != 0 && derive->func->param_count == 0)
		zc_error(ctx->diag, &derive->loc, "an identifier list in a declaration that is not a definition");

	type = fe_type_function(ctx, base, derive->func);

	/* Succeeded: the function type. */
	return type;
}

/*
 * Returns the size expression of the array a parameter was declared as, or NULL.
 *
 * Procedure referenced: [C99] 6.9.1p10 (the size expressions of a variably
 * modified parameter are evaluated on entry), 6.7.5.3p7 (the parameter
 * declared as an array is adjusted to a pointer, and the array type is gone
 * with its size).  declared is the type before the adjustment.  The size
 * of a node that a declaration owns, or that a typeof took from another
 * expression, is evaluated by that declaration or expression instead.
 */
static struct fe_expr *
dropped_vla_length(
	const struct fe_type *declared)
{
	/* Only a variable length array written by this declarator has a size expression to evaluate. */
	if (declared->kind != FE_TY_ARRAY || declared->is_vla == 0)
		return NULL;

	if (declared->vla_length == NULL || declared->vla_owner != NULL || declared->vla_borrowed != 0)
		return NULL;

	/* Succeeded: the size expression the adjustment took away. */
	return declared->vla_length;
}

/* Array/function to pointer. */
static const struct fe_type *
adjust_parameter_type(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *adjusted;

	/* An array parameter is a pointer to its element and a function parameter a pointer to the function (C90 6.7.1, 6.5.4.3). */
	adjusted = fe_type_decay(ctx, type);

	/* Succeeded: the type the parameter really has. */
	return adjusted;
}

/*
 * Gives the adjusted type of a parameter the qualifiers and the static its array brackets wrote.
 *
 * Procedure referenced: [C99] 6.7.5.3p7 (a parameter declared "array of
 * type" is adjusted to "qualified pointer to type", with the qualifiers
 * written inside the brackets; static says how many elements the argument
 * gives access to).  type is the pointer adjust_parameter_type made from
 * the declared array, a node of its own; the qualifiers and static are
 * also kept in param_array_quals and param_array_static.
 */
static const struct fe_type *
apply_parameter_forms(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_type *type)
{
	const struct fe_derive *last;
	const struct fe_type *adjusted;
	struct fe_type *node;

	/* Only a parameter written as an array has anything written inside brackets. */
	last = declarator_last_derive(declarator);
	if (last == NULL)
		return type;

	if (last->array_quals == 0 && last->array_static == 0)
		return type;

	/* The qualifiers qualify the pointer. */
	adjusted = type;
	if (last->array_quals != 0)
		adjusted = fe_type_qualified(ctx, type, last->array_quals);

	/* The node is the adjustment's own copy, so it can say what its brackets wrote. */
	node = (struct fe_type *)adjusted;
	node->param_array_quals = last->array_quals;
	node->param_array_static = last->array_static;

	/* Succeeded: the pointer with what the brackets wrote. */
	return adjusted;
}

/*
 * Tells whether a parameter list is being read: 1 or 0.
 *
 * The scope of the parameters of a definition stays open as the outermost
 * scope of the body, so the prototype scope that is a child of the file
 * scope inside a function is the body, not a list.
 */
static int
in_parameter_list(
	struct fe_ctx *ctx)
{
	/* Only a prototype scope holds parameters. */
	if (ctx->scope->kind != FE_SCOPE_PROTOTYPE)
		return 0;

	/* The outermost scope of a body is the parameters' scope after the list. */
	if (ctx->function != NULL && ctx->scope->parent == ctx->file_scope)
		return 0;

	/* Succeeded: a list is being read. */
	return 1;
}

/*
 * Reports the static and the qualifiers inside brackets that are not on the outermost array of a parameter.
 *
 * Procedure referenced: [C99] 6.7.5.2p1 (the optional type qualifiers and
 * the keyword static shall appear only in a declaration of a function
 * parameter with an array type, and then only in the outermost array type
 * derivation).  outermost is the derivation applied last to the declared
 * name; a declarator outside a parameter list has none that is allowed.
 */
static void
check_array_forms(
	struct fe_ctx *ctx,
	const struct fe_declarator *declarator,
	const struct fe_derive *outermost)
{
	const struct fe_derive *derive;
	unsigned index;

	/* Looks at the array suffixes that wrote something inside the brackets. */
	for (index = 0; index < declarator->suffix_count; index++) {
		derive = &declarator->suffixes[index];
		if (derive->kind != FE_DERIVE_ARRAY)
			continue;

		if (derive->array_static == 0 && derive->array_quals == 0)
			continue;

		if (derive == outermost && in_parameter_list(ctx) != 0)
			continue;

		zc_error(ctx->diag, &derive->loc, "'static' and type qualifiers in an array declarator are only allowed in the outermost array of a function parameter");
	}

	/* The declarator inside parentheses has its own suffixes. */
	if (declarator->inner != NULL)
		check_array_forms(ctx, declarator->inner, outermost);
}

/*
 * Finds the first array of a declarator whose size is *: 1 with its place, or 0.
 */
static int
declarator_find_star(
	const struct fe_declarator *declarator,
	struct zc_loc *loc)
{
	unsigned index;
	int found;

	/* The suffixes written for this declarator. */
	for (index = 0; index < declarator->suffix_count; index++) {
		if (declarator->suffixes[index].kind == FE_DERIVE_ARRAY &&
		    declarator->suffixes[index].is_star != 0) {
			*loc = declarator->suffixes[index].loc;
			return 1;
		}
	}

	/* Then the declarator inside parentheses. */
	if (declarator->inner != NULL) {
		found = declarator_find_star(declarator->inner, loc);
		return found;
	}

	/* No such array. */
	return 0;
}

/*
 * Returns the derivation applied last to the declared name, or NULL when the declarator writes none.
 *
 * The derivations of a nested declarator are applied after those around it,
 * and within one declarator the pointers are applied left to right and then
 * the suffixes from the right, so the last one is the first suffix written,
 * or else the last pointer.  A nested declarator with no derivation, such as
 * the parentheses in (name)(int), leaves the one of the declarator around it.
 */
static struct fe_derive *
declarator_last_derive(
	const struct fe_declarator *declarator)
{
	struct fe_derive *last;

	/* What the declarator inside writes is applied after what is written around it. */
	if (declarator->inner != NULL) {
		last = declarator_last_derive(declarator->inner);
		if (last != NULL)
			return last;
	}

	/* The first suffix written is applied last of the suffixes. */
	if (declarator->suffix_count != 0)
		return &declarator->suffixes[0];

	/* Without suffixes the last pointer is the last derivation. */
	if (declarator->pointer_count != 0)
		return &declarator->pointers[declarator->pointer_count - 1];

	/* Succeeded: a declarator with no derivation at all. */
	return NULL;
}

/* The derivation that makes the outermost function type, or NULL. */
static struct fe_derive *
declarator_function(
	const struct fe_declarator *declarator)
{
	struct fe_derive *last;

	/* Only a last derivation that is a function makes the declared name a function. */
	last = declarator_last_derive(declarator);
	if (last == NULL)
		return NULL;

	/* A declarator whose last derivation is not a function does not declare one. */
	if (last->kind != FE_DERIVE_FUNCTION)
		return NULL;

	/* Succeeded: the function derivation. */
	return last;
}

/*
 * Checks the alignment specifiers of a declaration that declares name.
 *
 * Procedure referenced: [C17] 6.7.5p2 (an alignment specifier shall not be
 * used with typedef or register, nor in a declaration of a function or
 * bit-field) and p5 (the specified alignment shall not be less strict than the
 * alignment the type needs).
 */
static void
check_alignas(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_type *type,
	enum fe_symbol_kind kind,
	enum fe_storage storage,
	const struct zc_loc *loc,
	const char *name)
{
	unsigned natural;

	/* The kinds of declaration that cannot be aligned. */
	if (kind == FE_SYM_TYPEDEF) {
		zc_error(ctx->diag, loc, "an alignment specifier cannot be used in the typedef '%s'", name);
		return;
	}

	if (type->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, loc, "an alignment specifier cannot be used in the declaration of the function '%s'", name);
		return;
	}

	if (storage == FE_SC_REGISTER) {
		zc_error(ctx->diag, loc, "an alignment specifier cannot be used with register in the declaration of '%s'", name);
		return;
	}

	/* The request cannot be less strict than the type's own alignment (an incomplete type has the alignment 1, which no request is below). */
	natural = fe_type_align(ctx, type);
	if (spec->alignas < natural)
		zc_error(ctx->diag, loc, "the alignment requested for '%s' is less strict than its type needs", name);
}

/*
 * Checks that an object of automatic storage can have its alignment.
 *
 * Variable length arrays cannot be aligned beyond AUTOMATIC_ALIGN_LIMIT (16),
 * while fixed-size automatic objects can be aligned up to ALIGNAS_LIMIT (4096)
 * (C17 6.7.5p3 and p4: an object shall not be declared with an extended
 * alignment the implementation does not support for its storage duration).
 * requested is the strictest of _Alignas and the aligned attributes of the
 * declaration, 0 for none.
 */
static void
check_automatic_alignment(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	unsigned requested,
	const struct zc_loc *loc,
	const char *name)
{
	const struct fe_type *current;
	unsigned align;
	int is_vla;

	/* The strictest of the type's alignment and the request is the object's. */
	align = fe_type_align(ctx, type);
	if (requested > align)
		align = requested;

	/* A variable length array is allocated dynamically and stays capped at 16 bytes. */
	is_vla = 0;
	current = type;
	while (current->kind == FE_TY_ARRAY) {
		if (current->is_vla != 0) {
			is_vla = 1;
			break;
		}
		current = current->base;
	}

	if (is_vla != 0) {
		if (align > AUTOMATIC_ALIGN_LIMIT)
			zc_error(ctx->diag, loc, "requested alignment is not supported for the variable length array '%s'", name);
		return;
	}

	if (align > ALIGNAS_LIMIT)
		zc_error(ctx->diag, loc, "requested alignment is not supported for the automatic object '%s'", name);
}

/*
 * Checks that _Thread_local may be written in the declaration of name: 0 when the declaration is thread local, or -1 after a diagnostic (the declaration is then an ordinary one).
 *
 * Procedure referenced: [C17] 6.7.1p2 (_Thread_local may appear only with
 * static or extern, never with typedef, auto or register), p3 (in the
 * declaration of an object with block scope it shall also include static or
 * extern) and p4 (it shall not appear in the declaration of a function).
 */
static int
check_thread_local(
	struct fe_ctx *ctx,
	enum fe_symbol_kind kind,
	enum fe_storage storage,
	int is_function,
	int at_file_scope,
	const struct zc_loc *loc,
	const char *name)
{
	/* A typedef names a type and is no object. */
	if (kind == FE_SYM_TYPEDEF) {
		zc_error(ctx->diag, loc, "'_Thread_local' cannot be used in the typedef '%s'", name);
		return -1;
	}

	/* A function has no thread storage. */
	if (is_function != 0) {
		zc_error(ctx->diag, loc, "'_Thread_local' cannot be used in the declaration of the function '%s'", name);
		return -1;
	}

	/* Only static and extern go with it. */
	if (storage == FE_SC_AUTO || storage == FE_SC_REGISTER) {
		zc_error(ctx->diag, loc, "'_Thread_local' cannot be combined with auto or register in the declaration of '%s'", name);
		return -1;
	}

	/* An object of a block needs static or extern to say it is not automatic. */
	if (at_file_scope == 0 && storage != FE_SC_STATIC && storage != FE_SC_EXTERN) {
		zc_error(ctx->diag, loc, "'_Thread_local' in the block-scope declaration of '%s' needs static or extern", name);
		return -1;
	}

	/* Succeeded: the object has thread storage duration. */
	return 0;
}

/*
 * Returns the canonical name of the register that the asm label of a
 * register object of a block names, or NULL after a diagnostic.  The
 * register holds the object only where it is an operand of an asm
 * statement, so it has to be one an operand may use.
 */
static const char *
register_variable_name(
	struct fe_ctx *ctx,
	const char *spelling,
	const struct fe_type *type,
	const struct zc_loc *loc,
	const char *name)
{
	const struct ir_asm_target *target;
	const char *canonical;
	unsigned char reserved;

	/* Only a target with asm statements has registers to name. */
	target = ir_asm_target_of(ctx->target->arch);
	if (target == NULL) {
		zc_error(ctx->diag, loc, "asm label on a block-scope declaration is not supported");
		return NULL;
	}

	/* The label names a register of the target that the compiler does not keep for itself. */
	canonical = ir_asm_register_name(target, spelling, &reserved);
	if (canonical == NULL) {
		zc_error(ctx->diag, loc, "invalid register name '%s' for register variable '%s'", spelling, name);
		return NULL;
	}

	if (reserved != IR_ASM_FREE) {
		zc_error(ctx->diag, loc, "register '%s' of register variable '%s' is kept by the compiler", spelling, name);
		return NULL;
	}

	/* A register holds a scalar. */
	if (fe_type_is_scalar(type) == 0) {
		zc_error(ctx->diag, loc, "register variable '%s' does not have a scalar type", name);
		return NULL;
	}

	/* Succeeded: the register the object is in for an asm statement. */
	return canonical;
}

/* Declares the identifier of a declarator in the current scope with its linkage. */
static struct fe_symbol *
declare(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_declarator *declarator,
	const struct fe_type *type,
	int is_definition,
	int has_initializer)
{
	struct fe_symbol *symbol;
	struct fe_symbol *existing;
	struct fe_symbol *entity;
	struct fe_symbol *visible;
	struct fe_symbol **slot;
	struct fe_attrs typedef_attrs;
	struct fe_target target;
	struct zc_loc loc;
	const char *name;
	const char *register_name;
	enum fe_symbol_kind kind;
	enum fe_linkage linkage;
	enum fe_storage storage;
	unsigned requested;
	int is_function;
	int is_const;
	const struct fe_attrs *earlier;
	int is_main;
	int is_vm;
	int is_thread_local;
	int disagree;
	int at_file_scope;
	int compatible;
	int from_system;
	int status;
	enum fe_entity_place place;

	name = declarator->name;
	loc = declarator->loc;
	storage = spec->storage;
	from_system = in_system_header(ctx);
	at_file_scope = 0;
	if (ctx->scope == ctx->file_scope)
		at_file_scope = 1;

	/*
	 * An object declared constexpr at file scope has internal linkage and
	 * static storage, as one declared static does.
	 *
	 * Procedure referenced: [C23] 6.2.2p3 (a file scope object with the
	 * storage-class specifier static or constexpr has internal linkage),
	 * 6.7.2p17 (such an object has static storage duration).
	 */
	if (spec->is_constexpr != 0 && at_file_scope != 0 && storage == FE_SC_NONE)
		storage = FE_SC_STATIC;

	/* What the name denotes follows from the storage class and the type. */
	kind = FE_SYM_OBJECT;
	is_function = 0;
	if (storage == FE_SC_TYPEDEF) {
		kind = FE_SYM_TYPEDEF;
	} else if (type->kind == FE_TY_FUNCTION) {
		kind = FE_SYM_FUNCTION;
		is_function = 1;
	}

	/* nodiscard and noreturn apply to a function and to nothing else (C23 6.7.13.3p1, 6.7.13.7p2). */
	if (kind != FE_SYM_FUNCTION) {
		reject_function_attrs(ctx, &spec->attrs, &loc);
		reject_function_attrs(ctx, &declarator->attrs, &loc);
	}

	/* A typedef name has no symbol for an asm label to name. */
	if (declarator->asm_name != NULL && kind == FE_SYM_TYPEDEF)
		zc_error(ctx->diag, &loc, "an asm label on the typedef '%s' is not allowed", name);

	/* Storage classes that mean nothing for the kind of declaration are refused. */
	if (at_file_scope != 0 &&
	    (storage == FE_SC_AUTO ||
	     storage == FE_SC_REGISTER)) {
		zc_error(ctx->diag, &loc, "'%s' has a storage class that is not allowed at file scope", name);
		storage = FE_SC_NONE;
	}

	/* A function cannot be auto or register. */
	if (is_function != 0 &&
	    (storage == FE_SC_AUTO ||
	     storage == FE_SC_REGISTER)) {
		zc_error(ctx->diag, &loc, "function '%s' cannot be declared auto or register", name);
		storage = FE_SC_NONE;
	}

	/* A function declared inside a block cannot be static. */
	if (is_function != 0 &&
	    at_file_scope == 0 &&
	    storage == FE_SC_STATIC) {
		zc_error(ctx->diag, &loc, "function '%s' declared static inside a block", name);
		storage = FE_SC_NONE;
	}

	/* _Thread_local goes only with an object that has static or extern (or file scope). */
	is_thread_local = 0;
	if (spec->is_thread_local != 0) {
		status = check_thread_local(ctx, kind, storage, is_function, at_file_scope, &loc, name);
		if (status == 0)
			is_thread_local = 1;
	}

	/* inline is a function specifier. */
	if (spec->is_inline != 0 && is_function == 0) {
		zc_error(ctx->diag, &loc, "'inline' is only allowed on functions");
	}

	/* The later standards forbid inline in a declaration of main in a hosted environment (C99 6.7.4p4); a freestanding one gives main no special meaning (C17 5.1.2.1p1). */
	is_main = 0;
	if (spec->is_inline != 0 && is_function != 0 && ctx->options->standard != FE_STD_C89 && ctx->options->freestanding == 0)
		is_main = strcmp(name, "main") == 0;

	if (is_main != 0)
		zc_error(ctx->diag, &loc, "'main' cannot be declared inline");

	/* _Noreturn is a function specifier too (C17 6.7.4p2). */
	if (spec->is_noreturn != 0 && is_function == 0)
		zc_error(ctx->diag, &loc, "'_Noreturn' is only allowed on functions");

	/* An alignment specifier is not for a typedef, a function or a register object, and cannot weaken the type's own alignment (C17 6.7.5p2, p5). */
	if (spec->alignas != 0)
		check_alignas(ctx, spec, type, kind, storage, &loc, name);

	/* The same scope may not declare a name twice, except for names with linkage. */
	existing = fe_scope_lookup_current(ctx, name);

	/* The stand-in that held the name while an inferred initializer was read is not a declaration. */
	if (existing != NULL && existing->in_own_initializer != 0)
		existing = NULL;

	/* A typedef may be repeated only by a system header, which the later standards allow. */
	if (kind == FE_SYM_TYPEDEF) {
		/* A typedef name of a variably modified type is an ordinary identifier with no linkage (C99 6.7.5.2p2). */
		is_vm = fe_type_is_variably_modified(type);
		if (is_vm != 0) {
			status = check_vm_identifier(ctx, spec, &loc, name, type, at_file_scope, FE_LINK_NONE);
			if (status != 0)
				is_vm = 0;
		}

		/*
		 * The aligned attribute of a typedef sets the alignment of the type it
		 * names, lower or higher than the natural one, as GCC and clang do; a
		 * function type takes none, and a variably modified one keeps its own.
		 */
		typedef_attrs = spec->attrs;
		fe_decl_merge_attrs(&typedef_attrs, &declarator->attrs);
		fe_builtin_check_place(ctx, &loc, &typedef_attrs, FE_PLACE_TYPEDEF, name, from_system);
		if (typedef_attrs.aligned != 0 && is_vm == 0 &&
		    type->kind != FE_TY_FUNCTION && type->kind != FE_TY_VOID)
			type = fe_type_aligned(ctx, type, typedef_attrs.aligned);

		if (existing != NULL) {
			compatible = 0;
			if (existing->kind == FE_SYM_TYPEDEF)
				compatible = fe_type_compatible(existing->type, type);

			/*
			 * A system header may repeat a typedef that means the same thing;
			 * so may any code from C11 on, unless the type is variably modified,
			 * and any code may repeat a typedef the compiler declared.
			 *
			 * Procedure referenced: [C17] 6.7p3 and [C23] 6.7.1p4 (a typedef
			 * name may be redefined to denote the same type as it currently
			 * does, provided that type is not a variably modified type).
			 */
			if (compatible != 0 && (from_system != 0 || existing->predeclared != 0))
				return existing;

			if (compatible != 0 && ctx->options->standard >= FE_STD_C11 && is_vm == 0)
				return existing;

			zc_error(ctx->diag, &loc, "redefinition of '%s'", name);
			return existing;
		}

		symbol = fe_scope_declare(ctx, name, FE_SYM_TYPEDEF, &loc);
		symbol->type = type;
		symbol->storage = FE_SC_TYPEDEF;
		symbol->attrs = typedef_attrs;
		clear_function_attrs(&symbol->attrs);

		/* The sizes of a variably modified typedef are those of this declaration, and its scope begins here. */
		if (is_vm != 0) {
			claim_vla_nodes(type, symbol);
			enter_vla_scope(ctx);
		}

		/* Succeeded: the typedef name. */
		return symbol;
	}

	/* Finds what linkage the name has. */
	visible = NULL;
	linkage = decide_linkage(ctx, storage, is_function, name, &visible);
	if (existing != NULL &&
	    (existing->linkage == FE_LINK_NONE ||
	     linkage == FE_LINK_NONE)) {
		zc_error(ctx->diag, &loc, "redeclaration of '%s'", name);
		zc_note(ctx->diag, &existing->loc, "previous declaration of '%s' was here", name);
		return existing;
	}

	/* An object with no linkage has no symbol name for an asm label to replace; on a register object of a block the label names a register. */
	register_name = NULL;
	if (declarator->asm_name != NULL && linkage == FE_LINK_NONE) {
		if (kind == FE_SYM_OBJECT && storage == FE_SC_REGISTER && at_file_scope == 0)
			register_name = register_variable_name(ctx, declarator->asm_name, type, &loc, name);
		else
			zc_error(ctx->diag, &loc, "asm label on a block-scope declaration is not supported");
	}

	/* A variably modified type is allowed only on an identifier of a block with no linkage (C99 6.7.5.2p2). */
	is_vm = fe_type_is_variably_modified(type);
	if (is_vm != 0) {
		status = check_vm_identifier(ctx, spec, &loc, name, type, at_file_scope, linkage);
		if (status != 0)
			is_vm = 0;
	}

	/* An object of automatic storage lives in a stack slot, which cannot be aligned more than the slots of the targets are. */
	if (kind == FE_SYM_OBJECT &&
	    linkage == FE_LINK_NONE &&
	    at_file_scope == 0 &&
	    storage != FE_SC_STATIC) {
		requested = spec->alignas;
		if (spec->attrs.aligned > requested)
			requested = spec->attrs.aligned;

		if (declarator->attrs.aligned > requested)
			requested = declarator->attrs.aligned;

		check_automatic_alignment(ctx, type, requested, &loc, name);
	}

	/* Makes the symbol that this declaration adds to the scope. */
	symbol = fe_scope_declare(ctx, name, kind, &loc);
	symbol->type = type;
	symbol->storage = storage;
	symbol->linkage = linkage;
	symbol->has_initializer = has_initializer;
	symbol->is_inline = spec->is_inline;
	symbol->is_noreturn = spec->is_noreturn;
	symbol->is_thread_local = is_thread_local;
	symbol->alignas = spec->alignas;
	symbol->asm_register = register_name;
	symbol->attrs = spec->attrs;
	fe_decl_merge_attrs(&symbol->attrs, &declarator->attrs);

	/* Judges the attributes that only some functions and objects take. */
	place = declared_place(is_function, linkage, storage);
	fe_builtin_check_place(ctx, &loc, &symbol->attrs, place, name, from_system);
	if (kind != FE_SYM_FUNCTION)
		clear_function_attrs(&symbol->attrs);

	/* persistent depends on what this declaration stores and on the sections the earlier ones named. */
	earlier = NULL;
	if (linkage != FE_LINK_NONE) {
		entity = fe_scope_entity(ctx, name);
		if (entity != NULL)
			earlier = &entity->attrs;
	}

	is_const = object_is_const(type);
	fe_builtin_resolve_persistent(ctx, &loc, &symbol->attrs, earlier, has_initializer, is_const, is_thread_local, name, from_system);

	/* One declaration gives one visibility. */
	if (symbol->attrs.visibility_conflict != 0)
		zc_error(ctx->diag, &loc, "'%s' is declared with two different visibilities", name);

	/* A name with external linkage takes the visibility of #pragma GCC visibility, unless this declaration or an earlier one named one. */
	if (linkage == FE_LINK_EXTERNAL) {
		fe_builtin_carry_out_options(ctx);
		entity = fe_scope_entity(ctx, name);
		if (ctx->visibility_stack != NULL &&
		    symbol->attrs.has_visibility == 0 &&
		    (entity == NULL || entity->attrs.has_visibility == 0)) {
			symbol->attrs.has_visibility = 1;
			symbol->attrs.visibility = ctx->visibility_stack->visibility;
		}
	}

	/* The options pragmas in force belong to the function, before what its own target attribute says; that of a static function is judged when the unit is complete. */
	if (kind == FE_SYM_FUNCTION) {
		if (linkage != FE_LINK_INTERNAL)
			fe_builtin_refuse_target(ctx, &symbol->attrs.target, symbol);

		fe_builtin_carry_out_options(ctx);
		target = ctx->pragma_target;
		fe_builtin_target_append(&target, &symbol->attrs.target);
		symbol->attrs.target = target;
	}

	if (symbol->attrs.noreturn != 0)
		symbol->is_noreturn = 1;

	/* The sizes of a variably modified object are those of this declaration, and its scope begins here (C99 6.8.6.1p1). */
	if (is_vm != 0) {
		if (kind == FE_SYM_OBJECT)
			claim_vla_nodes(type, symbol);

		enter_vla_scope(ctx);
	}

	/* An identifier with linkage is one entity for the whole translation unit. */
	if (linkage != FE_LINK_NONE) {
		entity = fe_scope_entity(ctx, name);
		if (entity == NULL) {
			fe_scope_set_entity(ctx, symbol);
			slot = zc_vec_push(&ctx->file_symbols);
			*slot = symbol;
		} else {
			status = redeclare(ctx, entity, symbol, type, &loc);
			symbol->entity = entity;
			if (status != 0)
				return symbol;

			/* One object is thread local in all its declarations or in none ([C17] 6.7.1p3). */
			disagree = 0;
			if (entity->is_thread_local != 0 && is_thread_local == 0)
				disagree = 1;

			if (entity->is_thread_local == 0 && is_thread_local != 0)
				disagree = 1;

			if (disagree != 0) {
				zc_error(ctx->diag, &loc, "'%s' is declared both with and without '_Thread_local'", name);
				zc_note(ctx->diag, &entity->loc, "previous declaration of '%s' was here", name);
			}

			/*
			 * The first declaration of a function has to say noreturn when any later one does.
			 *
			 * Procedure referenced: [C23] 6.7.13.7p3 (the first declaration of a
			 * function shall specify the noreturn attribute if any declaration does);
			 * only the standard attribute counts, so a GNU attribute or the
			 * _Noreturn specifier in the first declaration does not satisfy it.
			 */
			if (symbol->attrs.std_noreturn != 0 && entity->attrs.std_noreturn == 0 && is_function != 0)
				zc_warning(ctx->diag, &loc, "the first declaration of '%s' does not have the 'noreturn' attribute", name);

			/* The marks of the standard attributes add up over the declarations: an entity is marked after the first declaration that marks it. */
			merge_marks(&entity->attrs, &symbol->attrs);
			merge_marks(&symbol->attrs, &entity->attrs);

			/* So do the words of target, of which the later ones win. */
			fe_builtin_target_append(&entity->attrs.target, &symbol->attrs.target);

			/* A visibility that differs from an earlier declaration's is not taken. */
			if (entity->attrs.has_visibility != 0 && symbol->attrs.has_visibility != 0 &&
			    entity->attrs.visibility != symbol->attrs.visibility) {
				zc_warning(ctx->diag, &loc, "'%s' is redeclared with a different visibility; the earlier one is kept", name);
				zc_note(ctx->diag, &entity->loc, "previous declaration of '%s' was here", name);
			}

			/* The attributes of this declaration belong to the entity the whole unit shares, which is what the module's symbol is made from. */
			fe_builtin_apply_symbol_attrs(ctx, entity, &symbol->attrs);
		}
	}

	/* Records what the declaration defines. */
	entity = symbol;
	if (linkage != FE_LINK_NONE)
		entity = symbol->entity;

	/* An asm label is kept by the entity, so every declaration of the identifier names the one symbol. */
	if (declarator->asm_name != NULL && linkage != FE_LINK_NONE) {
		if (entity->asm_name == NULL && entity->ir_symbol != 0) {
			/* The module symbol was named by the identifier already. */
			zc_error(ctx->diag, &loc, "asm label on '%s' comes after its symbol was used", name);
		} else if (entity->asm_name == NULL) {
			entity->asm_name = declarator->asm_name;
		} else if (strcmp(entity->asm_name, declarator->asm_name) != 0) {
			zc_error(ctx->diag, &loc, "'%s' has two different asm labels", name);
			zc_note(ctx->diag, &entity->loc, "previous declaration of '%s' was here", name);
		}
	}

	/* A file-scope declaration without inline, or with extern, makes an inline definition an external definition (C99 6.7.4p7). */
	if (is_function != 0 &&
	    at_file_scope != 0 &&
	    (spec->is_inline == 0 || storage == FE_SC_EXTERN))
		entity->inline_external = 1;

	/* A function body that defines a modifiable object of static storage is noted for the inline rules (C99 6.7.4p3). */
	if (is_function == 0 &&
	    at_file_scope == 0 &&
	    storage == FE_SC_STATIC &&
	    ctx->function != NULL &&
	    ctx->function->has_static_object == 0) {
		is_const = object_is_const(type);
		if (is_const == 0) {
			ctx->function->has_static_object = 1;
			ctx->function->static_object_loc = loc;
		}
	}

	/* A function is defined by its body, an object by its initializer or its storage. */
	if (is_function != 0) {
		if (is_definition != 0) {
			if (entity->defined != 0)
				zc_error(ctx->diag, &loc, "redefinition of function '%s'", name);

			symbol->defined = 1;
			entity->defined = 1;
		}
	} else if (at_file_scope != 0) {
		if (has_initializer != 0) {
			if (entity->defined != 0)
				zc_error(ctx->diag, &loc, "redefinition of '%s'", name);

			symbol->defined = 1;
			entity->defined = 1;
			entity->has_initializer = 1;
		} else if (storage != FE_SC_EXTERN) {
			/* A declaration with no initializer and no extern is a tentative definition (C90 6.7.2). */
			symbol->tentative = 1;
			entity->tentative = 1;
		}
	} else if (storage == FE_SC_EXTERN) {
		if (has_initializer != 0)
			zc_error(ctx->diag, &loc, "'%s' has both 'extern' and an initializer", name);
	} else {
		symbol->defined = 1;
	}

	/* Succeeded: the declared symbol. */
	return symbol;
}

/*
 * Checks that an identifier of a variably modified type may be declared here: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.7.5.2p2 (an ordinary identifier that has a
 * variably modified type shall have either block scope and no linkage or
 * function prototype scope; if it is an object with static storage
 * duration it shall not have a variable length array type) and 6.7.5.2
 * EXAMPLE 4 (an object of static storage may point to a variable length
 * array).  Thread storage duration is static in its lifetime ([C11] 6.2.4p4).
 */
static int
check_vm_identifier(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct zc_loc *loc,
	const char *name,
	const struct fe_type *type,
	int at_file_scope,
	enum fe_linkage linkage)
{
	/* File scope and linkage are both refused. */
	if (at_file_scope != 0 || linkage != FE_LINK_NONE) {
		zc_error(ctx->diag, loc, "'%s' has a variably modified type, which needs block scope and no linkage", name);
		return -1;
	}

	/* A variable length array is not an object of static storage. */
	if (type->kind == FE_TY_ARRAY &&
	    type->is_vla != 0 &&
	    (spec->storage == FE_SC_STATIC || spec->is_thread_local != 0)) {
		zc_error(ctx->diag, loc, "'%s' has static storage duration and a variable length array type", name);
		return -1;
	}

	/* Succeeded: the identifier may have the type. */
	return 0;
}

/*
 * Marks the variable length array nodes of the type that no declaration owns yet as owned by symbol.
 *
 * Procedure referenced: [C99] 6.7.7p3 (the size expressions of a typedef
 * are evaluated where the typedef is declared, and the typedef name only
 * stands for that type afterwards), 6.7.6.2p5 (the size of an object or
 * parameter is evaluated where it is declared).  The nodes reached through
 * pointers, arrays and functions are those the declarator of this
 * declaration made; a node that belongs to another declaration already says
 * so, and a node that an expression type borrowed is not claimed.
 */
static void
claim_vla_nodes(
	const struct fe_type *type,
	const struct fe_symbol *symbol)
{
	const struct fe_type *current;
	struct fe_type *node;

	/* Follows the derivation down the types the declarator made. */
	current = type;
	while (current != NULL) {
		if (current->kind == FE_TY_ARRAY && current->is_vla != 0 && current->vla_owner == NULL && current->vla_borrowed == 0) {
			node = (struct fe_type *)current;
			node->vla_owner = symbol;
		}

		current = current->base;
	}
}

/*
 * Marks the variable length array nodes of the type that no declaration owns as borrowed, so that no declaration claims them.
 *
 * Procedure referenced: [C23] 6.7.3.6 (typeof of an expression has the type
 * of the operand, whose size was evaluated where the operand's type was
 * declared), 6.7.10 (auto takes the type of the initializer).
 */
static void
seal_vla_nodes(
	const struct fe_type *type)
{
	const struct fe_type *current;
	struct fe_type *node;

	/* Follows the derivation down the type of the expression. */
	current = type;
	while (current != NULL) {
		if (current->kind == FE_TY_ARRAY && current->is_vla != 0 && current->vla_owner == NULL) {
			node = (struct fe_type *)current;
			node->vla_borrowed = 1;
		}

		current = current->base;
	}
}

/*
 * Begins the scope of a variably modified identifier in the function being parsed.
 *
 * Procedure referenced: [C99] 6.8.6.1p1 and 6.8.4.2p2 (a jump may not enter
 * the scope of an identifier of variably modified type, a scope that begins
 * at the declaration and ends with its block).  The scopes nest, so a jump
 * is allowed when the scope at its label is the one at the jump or one that
 * contains it; the block that ends restores the outer scope.
 */
static void
enter_vla_scope(
	struct fe_ctx *ctx)
{
	struct fe_vla_scope *scope;

	/* A declaration outside a function body begins no scope. */
	if (ctx->function == NULL)
		return;

	scope = zc_arena_alloc(&ctx->arena, sizeof(*scope), 8);
	scope->parent = ctx->function->vla_scope;
	scope->depth = 1;
	if (scope->parent != NULL)
		scope->depth = scope->parent->depth + 1;

	ctx->function->vla_scope = scope;
}

/* Decides an identifier's linkage from its storage class and prior declarations (C90 6.1.2.2) */
static enum fe_linkage
decide_linkage(
	struct fe_ctx *ctx,
	enum fe_storage storage,
	int is_function,
	const char *name,
	struct fe_symbol **prior)
{
	struct fe_symbol *visible;
	int at_file_scope;

	*prior = NULL;
	at_file_scope = 0;
	if (ctx->scope == ctx->file_scope)
		at_file_scope = 1;

	/* static is internal at file scope, and has no linkage inside a block. */
	if (storage == FE_SC_STATIC) {
		if (at_file_scope != 0)
			return FE_LINK_INTERNAL;

		return FE_LINK_NONE;
	}

	/* auto and register never have linkage. */
	if (storage == FE_SC_AUTO || storage == FE_SC_REGISTER)
		return FE_LINK_NONE;

	/* An object inside a block with no storage class is a local object. */
	if (storage == FE_SC_NONE &&
	    is_function == 0 &&
	    at_file_scope == 0)
		return FE_LINK_NONE;

	/* A declaration that names an earlier one with linkage takes its linkage when it says extern, or declares a function. */
	visible = fe_scope_lookup(ctx, name);
	if (visible != NULL &&
	    visible->kind != FE_SYM_TYPEDEF &&
	    visible->kind != FE_SYM_ENUM_CONST &&
	    visible->linkage != FE_LINK_NONE) {
		*prior = visible;
		if (storage == FE_SC_EXTERN || is_function != 0)
			return visible->linkage;
	}

	/* Everything else is external. */
	return FE_LINK_EXTERNAL;
}

/* Checks a redeclaration against the prior one and merges the types. */
static int
redeclare(
	struct fe_ctx *ctx,
	struct fe_symbol *prior,
	struct fe_symbol *entity,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	const struct fe_type *merged;
	int compatible;

	/* Two declarations of one name must denote the same kind of thing. */
	if (prior->kind != entity->kind) {
		zc_error(ctx->diag, loc, "'%s' redeclared as a different kind of symbol", entity->name);
		zc_note(ctx->diag, &prior->loc, "previous declaration of '%s' was here", entity->name);
		return -1;
	}

	/* One identifier cannot have both internal and external linkage. */
	if (prior->linkage != entity->linkage) {
		zc_error(ctx->diag, loc, "'%s' declared with both internal and external linkage", entity->name);
		zc_note(ctx->diag, &prior->loc, "previous declaration of '%s' was here", entity->name);
		return -1;
	}

	/* A declaration that names no calling convention has the one an earlier declaration named. */
	if (prior->type->kind == FE_TY_FUNCTION && type->kind == FE_TY_FUNCTION &&
	    FE_FUNC_IS_MS(prior->type->func) && (type->func == NULL || type->func->call_conv == FE_CC_NONE))
		type = fe_type_with_call_conv(ctx, type, FE_CC_MS);
	if (prior->type->kind == FE_TY_FUNCTION && type->kind == FE_TY_FUNCTION &&
	    FE_FUNC_REGPARM(prior->type->func) != 0 && (type->func == NULL || type->func->call_conv == FE_CC_NONE))
		type = fe_type_with_call_conv(ctx, type, prior->type->func->call_conv);

	/* The types must be compatible (C90 6.1.2.6). */
	compatible = fe_type_compatible(prior->type, type);
	if (compatible == 0) {
		zc_error(ctx->diag, loc, "conflicting types for '%s'", entity->name);
		zc_note(ctx->diag, &prior->loc, "previous declaration of '%s' was here", entity->name);
		return -1;
	}

	/* Both declarations see the type that combines what each of them says. */
	merged = fe_type_composite(ctx, prior->type, type);
	prior->type = merged;
	entity->type = merged;

	/* Succeeded: the declarations agree. */
	return 0;
}

/* Parses the init-declarator list of a declaration. */
static int
parse_init_declarators(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	struct fe_declarator *first,
	struct zc_vec *locals)
{
	struct fe_declarator *declarator;
	struct fe_symbol *symbol;
	struct fe_symbol *entity;
	struct fe_symbol *marker;
	struct fe_symbol *existing;
	struct fe_init *init;
	struct fe_local_decl *local;
	struct fe_expr *value;
	const struct fe_type *base;
	const struct fe_type *type;
	const struct fe_type *inferred;
	struct zc_loc loc;
	unsigned declarator_count;
	unsigned long initializer_errors;
	int has_initializer;
	int is_inferred;
	int defines_record;
	int is_plain;
	int is_brace;
	int is_typedef;
	int is_function;
	int is_static;
	int is_block_static;
	int is_vm_kept;
	int is_comma;
	int at_file_scope;
	int status;
	int failed;
	unsigned long errors_before;

	/*
	 * Works out the type the specifiers name, once for all the declarators.
	 *
	 * Procedure referenced: [C23] 6.7.2p2 (a declaration with auto and no
	 * type specifier has its type inferred from the initializer, so the
	 * specifiers name no type).
	 */
	errors_before = ctx->diag->error_count;
	is_inferred = 0;
	if (ctx->options->standard >= FE_STD_C23 &&
	    spec->has_auto != 0 &&
	    spec->has_type_word == 0)
		is_inferred = 1;
	else if (spec->is_auto_type != 0)
		is_inferred = 1;

	if (is_inferred != 0)
		base = ctx->basic[FE_TY_INT];
	else
		base = declspec_type(ctx, spec);

	declarator = first;
	declarator_count = 0;
	failed = 0;
	at_file_scope = 0;
	if (ctx->scope == ctx->file_scope)
		at_file_scope = 1;

	/* Declares each declarator with its initializer, if any. */
	for (;;) {
		if (declarator == NULL || declarator->name == NULL) {
			if (declarator != NULL)
				zc_error(ctx->diag, &declarator->loc, "expected an identifier in the declaration");

			skip_declaration(ctx);
			return -1;
		}

		loc = declarator->loc;

		/* An object whose type is inferred has the one declarator, and the initializer decides its type. */
		marker = NULL;
		value = NULL;
		if (is_inferred != 0) {
			if (declarator_count != 0) {
				zc_error(ctx->diag, &loc, "type inference requires a single declarator");
				skip_declaration(ctx);
				return -1;
			}

			/* The declarator is a name alone, with an initializer that is an expression. */
			is_plain = declarator_is_plain(declarator);
			is_brace = token_is_punct(ctx, 1, FE_P_LBRACE);
			has_initializer = token_is_punct(ctx, 0, FE_P_ASSIGN);
			if (is_plain == 0 ||
			    has_initializer == 0 ||
			    is_brace != 0) {
				zc_error(ctx->diag, &loc, "type inference requires a plain identifier with an initializer");
				skip_declaration(ctx);
				return -1;
			}

			/*
			 * The name of an auto or constexpr object hides the outer one while
			 * its initializer is read, and a use of it there is an error; a
			 * __auto_type name is declared only afterwards, so its initializer
			 * still sees the outer one, as GCC does.
			 *
			 * Procedure referenced: [C23] 6.2.1p7 (the scope of an
			 * identifier whose type is inferred begins after the
			 * initializer).
			 */
			if (ctx->options->syntax_only != 0) {
				inferred = ctx->basic[FE_TY_INT];
				fe_advance(&ctx->lexer);
				skip_initializer(ctx);
			} else {
				existing = fe_scope_lookup_current(ctx, declarator->name);
				if (existing == NULL && spec->is_auto_type == 0) {
					marker = fe_scope_declare(ctx, declarator->name, FE_SYM_OBJECT, &loc);
					marker->type = ctx->basic[FE_TY_INT];
					marker->in_own_initializer = 1;
				}

				/* The initializer is read before the type is known, and typed as it is read. */
				fe_advance(&ctx->lexer);
				initializer_errors = ctx->diag->error_count;
				value = fe_parse_assignment(ctx);
				value = fe_sema_full_expr(ctx, value);
				inferred = NULL;
				if (ctx->diag->error_count == initializer_errors)
					inferred = infer_auto_type(ctx, spec, declarator, value);

				/* An initializer that failed leaves nothing to declare; the stand-in stays as a plain name so that no more is reported. */
				if (inferred == NULL) {
					if (marker != NULL)
						marker->in_own_initializer = 0;

					skip_declaration(ctx);
					return -1;
				}

				/* A structure or union that the initializer defines would have a scope that is only the initializer. */
				defines_record = type_defines_record_after(inferred, &loc);
				if (defines_record != 0) {
					if (marker != NULL)
						marker->in_own_initializer = 0;

					zc_error(ctx->diag, &loc, "a type defined in the initializer cannot be the inferred type of '%s'", declarator->name);
					skip_declaration(ctx);
					return -1;
				}
			}

			base = inferred;
		}

		declarator_count++;
		type = declarator_type(ctx, declarator, base, &spec->attrs);
		is_typedef = 0;
		if (spec->storage == FE_SC_TYPEDEF)
			is_typedef = 1;

		is_function = 0;
		if (type->kind == FE_TY_FUNCTION)
			is_function = 1;

		/* A constexpr object has a type that may be one, and is const. */
		if (spec->is_constexpr != 0) {
			type = check_constexpr_object(ctx, spec, type, &loc);
			if (type == NULL) {
				skip_declaration(ctx);
				return -1;
			}
		}

		has_initializer = token_is_punct(ctx, 0, FE_P_ASSIGN);

		/* The initializer of an inferred object was consumed with its type. */
		if (is_inferred != 0)
			has_initializer = 1;

		/* A constexpr object is a definition with an initializer (C23 6.7.2p5). */
		if (spec->is_constexpr != 0 && has_initializer == 0) {
			zc_error(ctx->diag, &loc, "constexpr object '%s' needs an initializer", declarator->name);
			failed = 1;
		}

		/* Only an object can have an initializer. */
		if (has_initializer != 0 &&
		    (is_typedef != 0 ||
		     is_function != 0)) {
			zc_error(ctx->diag, &loc, "'%s' cannot have an initializer", declarator->name);
			failed = 1;
		}

		status = check_object_type(ctx, spec, declarator, type, has_initializer);
		if (status != 0)
			failed = 1;

		/* The name is in scope from the end of its declarator, so its own initializer can refer to it. */
		symbol = declare(ctx, spec, declarator, type, 0, has_initializer);
		if (symbol == NULL) {
			skip_declaration(ctx);
			return -1;
		}

		/* The storage of an object is static at file scope and for static and extern in a block. */
		is_static = 0;
		if (at_file_scope != 0 ||
		    spec->storage == FE_SC_STATIC ||
		    spec->storage == FE_SC_EXTERN)
			is_static = 1;

		init = NULL;
		if (has_initializer != 0) {
			/* The initializer of an inferred object was read already, as an expression. */
			if (is_inferred == 0)
				fe_advance(&ctx->lexer);

			/* A typedef or a function cannot have an initializer, so the tokens are only skipped. */
			if (is_inferred != 0 && ctx->options->syntax_only != 0) {
				/* The tokens were skipped with the type, and there is nothing to keep. */
			} else if (is_typedef != 0 || is_function != 0) {
				skip_initializer(ctx);
			} else if (ctx->options->syntax_only != 0) {
				skip_initializer(ctx);
			} else {
				if (is_inferred != 0)
					init = inferred_init(ctx, symbol->type, value, is_static, &loc);
				else
					init = fe_init_parse(ctx, symbol->type, is_static, &loc);

				if (init == NULL) {
					failed = 1;
				} else {
					/* An array of unknown length takes its length from the initializer. */
					symbol->type = init->type;
					if (symbol->entity != NULL)
						symbol->entity->type = init->type;

					/*
					 * The values of a constexpr object have to be constants that its type holds
					 * exactly; then the object is a named constant, whose value is this initializer.
					 */
					if (spec->is_constexpr != 0) {
						status = fe_init_check_constexpr(ctx, init, &loc);
						if (status != 0) {
							failed = 1;
							init = NULL;
						} else {
							symbol->is_constexpr = 1;
							symbol->constexpr_init = init;
							if (symbol->entity != NULL) {
								symbol->entity->is_constexpr = 1;
								symbol->entity->constexpr_init = init;
							}
						}
					}

					/* An object of static storage gets its image now. */
					if (init != NULL && is_static != 0 && ctx->options->no_codegen == 0) {
						entity = symbol;
						if (symbol->entity != NULL)
							entity = symbol->entity;

						status = fe_irgen_object(ctx, entity, init);
						if (status != 0)
							failed = 1;
					}
				}
			}
		}

		/*
		 * A static object of a block that has no initializer is defined here, as zeros:
		 * nothing else defines it, since only a tentative definition at file scope is
		 * completed at the end of the unit.
		 */
		is_block_static = 0;
		if (at_file_scope == 0 &&
		    spec->storage == FE_SC_STATIC &&
		    has_initializer == 0 &&
		    is_typedef == 0 &&
		    is_function == 0 &&
		    failed == 0)
			is_block_static = 1;

		if (is_block_static != 0 &&
		    ctx->options->syntax_only == 0 &&
		    ctx->options->no_codegen == 0) {
			status = fe_irgen_object(ctx, symbol, NULL);
			if (status != 0)
				failed = 1;
		}

		/* A typedef name and a static pointer of a variably modified type have sizes to evaluate where they are declared. */
		is_vm_kept = 0;
		if (at_file_scope == 0 &&
		    is_function == 0 &&
		    failed == 0 &&
		    (is_typedef != 0 || is_static != 0))
			is_vm_kept = fe_type_is_variably_modified(type);

		/* An object with automatic storage in a block is kept for the code generator. */
		if (locals != NULL &&
		    at_file_scope == 0 &&
		    is_function == 0 &&
		    ((is_typedef == 0 && is_static == 0) || is_vm_kept != 0)) {
			local = zc_vec_push(locals);
			local->symbol = symbol;
			local->init = init;

			/* The operand of a typeof of a variably modified type is evaluated by the first object of the declaration. */
			if (spec->typeof_expr != NULL) {
				local->typeof_expr = spec->typeof_expr;
				spec->typeof_expr = NULL;
			}
		}

		/* A comma goes on to the next declarator; anything but a semicolon is an error. */
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			fe_advance(&ctx->lexer);
			declarator = parse_declarator_with_label(ctx);
			if (declarator == NULL) {
				skip_declaration(ctx);
				return -1;
			}

			continue;
		}

		status = expect_semicolon(ctx);
		if (status != 0) {
			skip_declaration(ctx);
			return -1;
		}

		break;
	}

	/* Reports whether anything in the declaration was diagnosed. */
	if (failed != 0 || ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the declaration is read. */
	return 0;
}

/* Parses a function definition's body and keeps it for code generation. */
static int
parse_function_definition(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	struct fe_declarator *declarator)
{
	struct fe_derive *derive;
	struct fe_symbol *symbol;
	struct fe_symbol *entity;
	struct fe_function *function;
	const struct fe_type *base;
	const struct fe_type *type;
	struct zc_loc loc;
	unsigned index;
	int status;
	int failed;

	derive = declarator_function(declarator);
	loc = declarator->loc;
	failed = 0;

	/* A definition may only be extern, static or have no storage class. */
	if (spec->storage != FE_SC_NONE &&
	    spec->storage != FE_SC_EXTERN &&
	    spec->storage != FE_SC_STATIC) {
		zc_error(ctx->diag, &loc, "invalid storage class for the definition of '%s'", declarator->name);
		failed = 1;
	}

	/* constexpr is for objects (C23 6.7.2p5: the declaration of the object is a definition with an initializer). */
	if (spec->is_constexpr != 0) {
		zc_error(ctx->diag, &loc, "function '%s' cannot be declared constexpr", declarator->name);
		failed = 1;
	}

	base = declspec_type(ctx, spec);

	/*
	 * An identifier list is followed by the declarations of the
	 * parameters; C23 has no such definition, and a prototype names all its
	 * parameters before C23 only.
	 *
	 * Values referenced: [C23] 6.9.2 (the grammar of a function
	 * definition has no identifier list; a parameter needs no name),
	 * Annex M.2.
	 */
	if (derive->identifier_count != 0) {
		if (ctx->options->standard >= FE_STD_C23) {
			zc_error(ctx->diag, &loc, "function definitions with identifier lists are not allowed in C23");
			failed = 1;
		}

		status = parse_old_style_declarations(ctx, derive);
		if (status != 0)
			failed = 1;
	} else if (derive->func->prototyped != 0 && derive->param_symbols != NULL && ctx->options->standard < FE_STD_C23) {
		for (index = 0; index < derive->func->param_count; index++) {
			if (derive->param_symbols[index] == NULL) {
				zc_error(ctx->diag, &loc, "a parameter of '%s' has no name", declarator->name);
				failed = 1;
				break;
			}
		}
	}

	/* A definition names the sizes of its parameters (C99 6.7.5.3p12: [*] belongs to a declaration that is not a definition). */
	if (derive->has_star_parameter != 0) {
		zc_error(ctx->diag, &derive->star_loc, "'[*]' is not allowed in the parameters of a function definition");
		failed = 1;
	}

	/* A damaged parameter list leaves nothing to define. */
	if (failed != 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* Declares the function itself, as a definition. */
	type = declarator_type(ctx, declarator, base, &spec->attrs);
	symbol = declare(ctx, spec, declarator, type, 1, 0);
	if (symbol == NULL || symbol->kind != FE_SYM_FUNCTION) {
		skip_declaration(ctx);
		return -1;
	}

	/* A definition that does not name a convention has the one an earlier declaration named. */
	if (FE_FUNC_IS_MS(symbol->type->func) && FE_FUNC_IS_MS(type->func) == 0)
		type = fe_type_with_call_conv(ctx, type, FE_CC_MS);
	if (FE_FUNC_REGPARM(symbol->type->func) != 0 && type->func != NULL && type->func->call_conv == FE_CC_NONE)
		type = fe_type_with_call_conv(ctx, type, symbol->type->func->call_conv);

	/* A function that takes a variable list of arguments by the Microsoft convention is only called. */
	if (FE_FUNC_IS_MS(type->func) && type->func->variadic != 0) {
		zc_error(ctx->diag, &loc, "a variadic function with the ms_abi attribute cannot be defined");
		skip_declaration(ctx);
		return -1;
	}

	/* Keeps the function with its definition for the end of the translation unit. */
	function = function_new(ctx, symbol, type, derive);
	symbol->function = function;
	entity = symbol;
	if (symbol->entity != NULL)
		entity = symbol->entity;

	entity->function = function;

	/* One function cannot be made without the floating-point registers; a static one is judged when it is known whether it is reached. */
	if (entity->linkage != FE_LINK_INTERNAL)
		fe_builtin_refuse_target(ctx, &entity->attrs.target, symbol);

	/* The parameters are in the outermost scope of the body. */
	enter_parameters(ctx, derive);
	ctx->function = function;
	status = fe_parse_function_body(ctx, function);
	ctx->function = NULL;
	fe_scope_pop(ctx);

	/* Reports whether the body was read. */
	if (status != 0)
		return -1;

	/* Succeeded: the function is defined. */
	return 0;
}

/* Parses the parameter declarations of an old-style definition. */
static int
parse_old_style_declarations(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	struct fe_declspec spec;
	struct fe_declarator *declarator;
	struct fe_symbol **symbols;
	struct fe_expr **typeofs;
	struct fe_expr **lengths;
	unsigned *order;
	struct fe_symbol *symbol;
	struct fe_func_info *info;
	struct fe_param *params;
	const struct fe_type *base;
	const struct fe_type *type;
	const struct fe_type *declared;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned count;
	unsigned index;
	unsigned found;
	unsigned placed;
	unsigned saved_extension;
	int same;
	int is_brace;
	int is_semicolon;
	int is_comma;
	int has_initializer;
	int starts;
	int status;
	int failed;

	count = derive->identifier_count;
	symbols = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_symbol *), 8);
	typeofs = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_expr *), 8);
	lengths = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_expr *), 8);
	order = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(unsigned), 4);
	placed = 0;
	failed = 0;

	/* The declarations are read in a scope of their own, like the parameters of a prototype. */
	fe_scope_push(ctx, FE_SCOPE_PROTOTYPE);

	/* Reads declarations until the opening brace of the body; an __extension__ silences only its own declaration. */
	saved_extension = ctx->extension_depth;
	for (;;) {
		ctx->extension_depth = saved_extension;

		is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		if (is_brace != 0)
			break;

		starts = token_starts_specifiers(ctx, 0, 1);
		if (starts == 0) {
			token = fe_peek(&ctx->lexer, 0);
			loc = token->loc;
			zc_error(ctx->diag, &loc, "expected a parameter declaration or '{'");
			failed = 1;
			break;
		}

		status = parse_declspec(ctx, &spec, DECL_STORAGE_REGISTER, 1);
		if (status != 0) {
			failed = 1;
			skip_declaration(ctx);
			continue;
		}

		base = declspec_type(ctx, &spec);
		is_semicolon = token_is_punct(ctx, 0, FE_P_SEMICOLON);
		if (is_semicolon != 0) {
			fe_advance(&ctx->lexer);
			continue;
		}

		/* Reads the declarators of this declaration. */
		for (;;) {
			declarator = parse_declarator(ctx, 0, 1);
			if (declarator == NULL) {
				failed = 1;
				skip_declaration(ctx);
				break;
			}

			loc = declarator->loc;
			type = declarator_type(ctx, declarator, base, &spec.attrs);
			declared = type;
			type = adjust_parameter_type(ctx, type);

			/* The name has to be in the identifier list, once. */
			found = count;
			for (index = 0; index < count; index++) {
				same = strcmp(derive->identifiers[index], declarator->name);
				if (same == 0)
					found = index;
			}

			/* The name has to be in the identifier list, once. */
			if (found == count) {
				zc_error(ctx->diag, &loc, "'%s' is not in the parameter name list", declarator->name);
				failed = 1;
			} else if (symbols[found] != NULL) {
				zc_error(ctx->diag, &loc, "redeclaration of parameter '%s'", declarator->name);
				failed = 1;
			} else {
				symbol = fe_scope_declare(ctx, declarator->name, FE_SYM_OBJECT, &loc);
				symbol->type = type;
				symbol->storage = spec.storage;
				symbol->is_param = 1;
				symbol->defined = 1;
				symbols[found] = symbol;

				/* The sizes are evaluated on entry in the order of the declarations, the only order in which each can use the parameters declared before it (C99 6.2.1p7). */
				order[placed] = found;
				placed++;
				lengths[found] = dropped_vla_length(declared);

				/* The first parameter a declaration names keeps the operand of the typeof in its specifiers, which is evaluated on entry once. */
				if (spec.typeof_expr != NULL) {
					typeofs[found] = spec.typeof_expr;
					spec.typeof_expr = NULL;
				}

				/* The sizes in the type of a parameter are those of its declaration. */
				if (fe_type_is_variably_modified(type) != 0)
					claim_vla_nodes(type, symbol);
			}

			/* A parameter has no initializer. */
			has_initializer = token_is_punct(ctx, 0, FE_P_ASSIGN);
			if (has_initializer != 0) {
				zc_error(ctx->diag, &loc, "parameter '%s' is initialized", declarator->name);
				failed = 1;
				fe_advance(&ctx->lexer);
				skip_initializer(ctx);
			}

			is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
			if (is_comma != 0) {
				fe_advance(&ctx->lexer);
				continue;
			}

			status = expect_semicolon(ctx);
			if (status != 0) {
				failed = 1;
				skip_declaration(ctx);
			}

			break;
		}

		/* The declarations of the parameters were damaged. */
		if (failed != 0)
			break;
	}

	ctx->extension_depth = saved_extension;

	/* A name that no declaration mentions is an int. */
	for (index = 0; index < count; index++) {
		if (symbols[index] != NULL)
			continue;

		loc = derive->identifier_locs[index];
		if (ctx->options->standard >= FE_STD_C23) {
			/* The identifier list itself was refused already, once for the whole definition. */
		} else if (ctx->options->standard != FE_STD_C89) {
			zc_error(ctx->diag, &loc, "no declaration for parameter '%s'", derive->identifiers[index]);
		} else if (ctx->options->warn_all != 0) {
			zc_warning(ctx->diag, &loc, "type of parameter '%s' defaults to 'int'", derive->identifiers[index]);
		}

		symbol = fe_scope_declare(ctx, derive->identifiers[index], FE_SYM_OBJECT, &loc);
		symbol->type = ctx->basic[FE_TY_INT];
		symbol->is_param = 1;
		symbol->defined = 1;
		symbols[index] = symbol;
		order[placed] = index;
		placed++;
	}

	fe_scope_pop(ctx);

	/* The function type holds the parameters as a caller passes them, promoted. */
	info = zc_arena_alloc(&ctx->arena, sizeof(*info), 8);
	params = zc_arena_alloc(&ctx->arena, (size_t)count * sizeof(struct fe_param), 8);
	for (index = 0; index < count; index++) {
		params[index].name = derive->identifiers[index];
		params[index].type = fe_type_default_arg(ctx, symbols[index]->type);
		params[index].loc = derive->identifier_locs[index];
		if (symbols[index]->storage == FE_SC_REGISTER)
			params[index].storage_register = 1;
	}

	info->prototyped = 0;
	info->old_style = 1;
	info->param_count = count;
	info->params = params;
	derive->func = info;
	derive->param_symbols = symbols;
	derive->param_typeof_exprs = typeofs;
	derive->param_dropped_lengths = lengths;
	derive->param_entry_order = order;

	/* Reports whether the declarations were damaged. */
	if (failed != 0)
		return -1;

	/* Succeeded: the parameters have their types. */
	return 0;
}

/*
 * Parses and checks a static assertion.
 *
 * Procedure referenced: [C23] 6.7.12 (the message of a static assertion is
 * optional; a condition that is zero is a diagnosed error); [C17] 6.7.10.
 */
static int
parse_static_assert(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	struct fe_expr *expr;
	struct zc_loc loc;
	struct zc_loc message_loc;
	const unsigned char *message;
	const char *shown;
	uint64_t value;
	int from_system;
	int status;
	int known;
	int is_close;

	/* Takes the keyword, which is an extension of the dialect. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;
	fe_advance(&ctx->lexer);
	fe_extension(ctx, &loc, from_system, FE_EXT_STATIC_ASSERT, "_Static_assert");

	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "_Static_assert");
	if (status == 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* Reads the condition, which is a constant expression. */
	status = parse_constant_expression(ctx, "static assertion", &expr);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	known = evaluate_condition(ctx, expr, "static assertion", &value);
	if (known < 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* Without a comma the assertion has no message, which is C23 and an extension before it. */
	shown = NULL;
	is_close = token_is_punct(ctx, 0, FE_P_RPAREN);
	if (is_close != 0) {
		fe_extension(ctx, &loc, from_system, FE_EXT_STATIC_ASSERT_MESSAGE, "a static assertion without a message");
	} else {
		status = fe_expect_punct(&ctx->lexer, FE_P_COMMA, "the static assertion condition");
		if (status == 0) {
			skip_declaration(ctx);
			return -1;
		}

		/* Reads the message, a string literal. */
		token = fe_peek(&ctx->lexer, 0);
		message_loc = token->loc;
		message = token->bytes;
		if (token->kind != FE_T_STRING) {
			zc_error(ctx->diag, &message_loc, "expected a string literal in the static assertion");
			skip_declaration(ctx);
			return -1;
		}

		shown = "";
		if (message != NULL && token->element_size == 1)
			shown = (const char *)message;

		fe_advance(&ctx->lexer);
	}

	/* A condition that is false stops the translation with the message, when there is one. */
	if (known == 1 && value == 0) {
		if (shown != NULL)
			zc_error(ctx->diag, &loc, "static assertion failed: %s", shown);
		else
			zc_error(ctx->diag, &loc, "static assertion failed");
	}

	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the static assertion");
	if (status == 0) {
		skip_declaration(ctx);
		return -1;
	}

	status = expect_semicolon(ctx);
	if (status != 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* Succeeded: the assertion is read. */
	return 0;
}

/* Error recovery to ';' or a balanced '}'. */
static void
skip_declaration(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens through the semicolon that ends the declaration, or through the brace that closes a body. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		/* Only punctuators open or close a body. */
		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_SEMICOLON && depth == 0) {
				fe_skip_token(&ctx->lexer);
				return;
			}

			/* An opening brace starts a nested part of the skipped declaration. */
			if (token->punct == FE_P_LBRACE)
				depth++;

			/* A brace that no declaration of ours opened belongs to the enclosing block. */
			if (token->punct == FE_P_RBRACE) {
				if (depth == 0)
					return;

				depth--;
				fe_skip_token(&ctx->lexer);
				if (depth == 0)
					return;

				continue;
			}
		}

		fe_skip_token(&ctx->lexer);
	}
}

/*
 * Parses an _Alignas specifier and raises the declaration's requested alignment (C17 6.7.5).
 *
 * Procedure referenced: [C17] 6.7.5p3 (the constant expression is an integer
 * constant expression that is zero or a valid alignment), p6 (_Alignas of a
 * type name is _Alignas(_Alignof(type-name))) and p7 (zero has no effect; of
 * several specifiers the strictest counts).
 *
 * Values referenced: a valid alignment here is a power of two up to ALIGNAS_LIMIT,
 * the largest alignment the sections of an object file can carry.
 *
 * Returns 0, or -1 after a diagnostic.
 */
static int
parse_alignas(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	struct fe_expr *expr;
	const struct fe_type *type;
	const struct fe_token *token;
	struct zc_loc loc;
	uint64_t value;
	int status;
	int known;
	int starts_type;
	int is_complete;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "_Alignas");
	if (status == 0) {
		skip_declaration(ctx);
		return -1;
	}

	/* A type name asks for the alignment of that type; anything else is a constant expression. */
	known = 1;
	value = 0;
	starts_type = fe_is_type_name_start(ctx, 0);
	if (starts_type != 0) {
		type = fe_parse_type_name(ctx, NULL);
		is_complete = fe_type_is_complete(type);
		if (is_complete == 0) {
			zc_error(ctx->diag, &loc, "_Alignas names a function or an incomplete type");
			skip_to_close_paren(ctx);
			return -1;
		}

		value = fe_type_align(ctx, type);
	} else {
		status = parse_constant_expression(ctx, "alignment specifier", &expr);
		if (status != 0) {
			skip_to_close_paren(ctx);
			return -1;
		}

		known = evaluate_constant(ctx, expr, "alignment specifier", &value);
		if (known < 0) {
			skip_to_close_paren(ctx);
			return -1;
		}
	}

	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the alignment specifier");
	if (status == 0) {
		skip_to_close_paren(ctx);
		return -1;
	}

	/* The syntax-only mode does not know the value. */
	if (known == 0)
		return 0;

	/* An alignment is zero, or a positive power of two the target can lay out. */
	if ((int64_t)value < 0 || (value & (value - 1)) != 0) {
		zc_error(ctx->diag, &loc, "an alignment must be a power of two");
		return -1;
	}

	if (value > ALIGNAS_LIMIT) {
		zc_error(ctx->diag, &loc, "an alignment of more than %u is not supported", (unsigned)ALIGNAS_LIMIT);
		return -1;
	}

	/* Zero has no effect; otherwise the strictest of the specifiers counts. */
	if (value > spec->alignas)
		spec->alignas = (unsigned)value;

	/* Succeeded: the requested alignment is recorded. */
	return 0;
}

/*
 * Parses an _Atomic(type-name) specifier and returns the atomic type, or int after a diagnostic.
 *
 * Procedure referenced: [C17] 6.7.2.4p3 (the type name in an atomic type
 * specifier shall not refer to an array type, a function type, an atomic
 * type, or a qualified type).  The current token is the word _Atomic and
 * the next one the opening parenthesis.
 */
static const struct fe_type *
parse_atomic_specifier(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	struct fe_expr *typeof_expr;
	const struct fe_type *type;
	const struct fe_type *result;
	struct zc_loc loc;
	const struct fe_token *token;
	int status;
	int starts_type;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	fe_advance(&ctx->lexer);

	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "_Atomic");
	if (status == 0)
		return ctx->basic[FE_TY_INT];

	/* The parentheses hold a type name. */
	starts_type = fe_is_type_name_start(ctx, 0);
	if (starts_type == 0) {
		zc_error(ctx->diag, &loc, "expected a type name after '_Atomic('");
		skip_to_close_paren(ctx);
		return ctx->basic[FE_TY_INT];
	}

	type = parse_type_name(ctx, &typeof_expr);
	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the atomic type specifier");
	if (status == 0) {
		skip_to_close_paren(ctx);
		return ctx->basic[FE_TY_INT];
	}

	/* The types the specifier refuses are named by their kind and qualifiers. */
	if (type->kind == FE_TY_ARRAY || type->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, &loc, "_Atomic cannot name an array or a function type");
		return ctx->basic[FE_TY_INT];
	}

	if ((type->quals & FE_QUAL_ATOMIC) != 0) {
		zc_error(ctx->diag, &loc, "_Atomic cannot name an atomic type");
		return ctx->basic[FE_TY_INT];
	}

	if (type->quals != 0) {
		zc_error(ctx->diag, &loc, "_Atomic cannot name a qualified type");
		return ctx->basic[FE_TY_INT];
	}

	result = fe_type_atomic(ctx, type);

	/* The operand of a typeof in the type name is evaluated with the declaration the specifier belongs to. */
	if (typeof_expr != NULL)
		spec->typeof_expr = typeof_expr;

	/* Succeeded: the atomic type. */
	return result;
}

/*
 * Parses what follows the opening bracket of an array declarator in the later standards: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.7.5.2p1 and p3 (an array declarator is [
 * and then type qualifiers and static in any order, then an assignment
 * expression, or * for a size of unspecified size, or nothing) and
 * 6.7.5.2p4 and p5 (a size that is not an integer constant expression
 * makes a variable length array).  [C99] 6.7.5.3p7 gives the qualifiers
 * and static a meaning for a parameter; where they may stand is checked
 * with the whole declarator, by check_array_forms.
 *
 * The qualifiers, static, the star and a length that is not constant are
 * written into the derivation; a length that is a constant expression is
 * kept typed, as the C90 form kept it.  The closing bracket is consumed.
 */
static int
parse_vla_suffix(
	struct fe_ctx *ctx,
	struct fe_derive *derive)
{
	const struct fe_token *token;
	struct fe_expr *typed;
	struct fe_const constant;
	unsigned quals;
	unsigned qualifier;
	enum fe_keyword keyword;
	int has_static;
	int is_close;
	int is_star;
	int is_integer;
	int status;

	quals = 0;
	has_static = 0;

	/* The qualifiers and static come before the size, in any order. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind != FE_T_KEYWORD)
			break;

		keyword = token->keyword;
		qualifier = 0;
		if (keyword == FE_KW_CONST || keyword == FE_KW_CONST_ALT)
			qualifier = FE_QUAL_CONST;
		else if (keyword == FE_KW_VOLATILE || keyword == FE_KW_VOLATILE_ALT)
			qualifier = FE_QUAL_VOLATILE;
		else if (keyword == FE_KW_RESTRICT)
			qualifier = FE_QUAL_RESTRICT;
		else if (keyword == FE_KW_ATOMIC)
			qualifier = FE_QUAL_ATOMIC;

		/* static is written once. */
		if (keyword == FE_KW_STATIC) {
			if (has_static != 0) {
				zc_error(ctx->diag, &token->loc, "'static' is written twice in an array declarator");
				skip_array_bracket(ctx);
				return -1;
			}

			has_static = 1;
			fe_advance(&ctx->lexer);
			continue;
		}

		/* A word that is neither ends the list. */
		if (qualifier == 0)
			break;

		quals |= qualifier;
		fe_advance(&ctx->lexer);
	}

	derive->array_quals = quals;
	derive->array_static = has_static;

	/* An empty bracket is an array of unknown length; static needs a size. */
	is_close = token_is_punct(ctx, 0, FE_P_RBRACKET);
	if (is_close != 0) {
		if (has_static != 0) {
			token = fe_peek(&ctx->lexer, 0);
			zc_error(ctx->diag, &token->loc, "'static' in an array declarator needs a size");
			fe_advance(&ctx->lexer);
			return -1;
		}

		fe_advance(&ctx->lexer);
		return 0;
	}

	/* A * alone is the size of unspecified size, which only a prototype can say; "[*p]" is an expression. */
	is_star = token_is_punct(ctx, 0, FE_P_STAR);
	if (is_star != 0)
		is_star = token_is_punct(ctx, 1, FE_P_RBRACKET);

	if (is_star != 0) {
		token = fe_peek(&ctx->lexer, 0);
		if (has_static != 0) {
			zc_error(ctx->diag, &token->loc, "'static' in an array declarator needs a size, not '*'");
			skip_array_bracket(ctx);
			return -1;
		}

		if (in_parameter_list(ctx) == 0) {
			zc_error(ctx->diag, &token->loc, "'[*]' is only allowed in the declaration of a function parameter");
			skip_array_bracket(ctx);
			return -1;
		}

		derive->is_star = 1;
		fe_advance(&ctx->lexer);
		fe_advance(&ctx->lexer);
		return 0;
	}

	/* Reads the length; the syntax-only mode keeps it as a node that is not evaluated. */
	if (ctx->options->syntax_only != 0) {
		status = parse_constant_expression(ctx, "array size", &derive->length);
		if (status != 0)
			return -1;
	} else {
		derive->length = fe_parse_assignment(ctx);
		if (derive->length == NULL)
			return -1;
	}

	status = fe_expect_punct(&ctx->lexer, FE_P_RBRACKET, "the array size");
	if (status == 0)
		return -1;

	/* The syntax-only mode does not evaluate anything. */
	if (ctx->options->syntax_only != 0)
		return 0;

	/* Types the length now, to tell a constant from a length only known at run time. */
	typed = fe_sema_full_expr(ctx, derive->length);
	derive->length = typed;
	status = fe_const_eval(ctx, typed, FE_CONST_INTEGRAL, &constant);
	if (status < 0)
		return -1;

	/* A constant length is built into the type later; any other has to be an integer. */
	if (status != 0)
		return 0;

	is_integer = fe_type_is_integer(typed->type);
	if (is_integer == 0) {
		zc_error(ctx->diag, &typed->loc, "the size of an array has to have an integer type");
		return -1;
	}

	/* Succeeded: a length known at run time makes a variable length array. */
	derive->is_vla = 1;
	return 0;
}

/* Skips the rest of an array bracket, through its closing bracket. */
static void
skip_array_bracket(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens until the bracket that closes this one, or the end of the declaration. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LBRACKET)
				depth++;

			if (token->punct == FE_P_RBRACKET) {
				if (depth == 0) {
					fe_advance(&ctx->lexer);
					return;
				}

				depth--;
			}

			if (token->punct == FE_P_SEMICOLON && depth == 0)
				return;
		}

		fe_advance(&ctx->lexer);
	}
}

/* Checks the placement of a flexible array member. */
static int
check_flexible_member(
	struct fe_ctx *ctx,
	struct fe_record *record,
	struct fe_member *members,
	unsigned count)
{
	unsigned index;
	unsigned other;
	int from_system;
	int failed;

	/* A struct closed in a system header may use the extension without a diagnostic. */
	from_system = in_system_header(ctx);

	/* Counts the members that make the struct usable besides a flexible one. */
	other = 0;
	for (index = 0; index < count; index++) {
		if (members[index].is_flexible != 0)
			continue;

		/* Anything with a name counts as a member the struct can be used for. */
		if (members[index].name != NULL || members[index].is_anonymous != 0)
			other++;
	}

	failed = 0;

	/* Checks each flexible member where it stands. */
	for (index = 0; index < count; index++) {
		if (members[index].is_flexible == 0)
			continue;

		/* A flexible array member is not allowed in a union, not at the end, or alone. */
		if (record->kind == FE_TY_UNION) {
			zc_error(ctx->diag, &members[index].loc, "a flexible array member cannot be in a union");
			failed = 1;
		} else if (index != count - 1) {
			zc_error(ctx->diag, &members[index].loc, "flexible array member '%s' is not at the end of the struct", members[index].name);
			failed = 1;
		} else if (other == 0) {
			zc_error(ctx->diag, &members[index].loc, "flexible array member '%s' in a struct with no named members", members[index].name);
			failed = 1;
		} else {
			fe_extension(ctx, &members[index].loc, from_system, FE_EXT_FLEXIBLE_MEMBER, "a flexible array member");
		}
	}

	/* Reports whether the placement was refused. */
	if (failed != 0)
		return -1;

	/* Succeeded: the flexible members are where they may be. */
	return 0;
}

/*
 * Tells whether an object of type may not be modified: it is const, or an
 * array of const elements.
 */
static int
object_is_const(
	const struct fe_type *type)
{
	/* An array is as const as its element. */
	if (type->kind == FE_TY_ARRAY)
		return object_is_const(type->base);

	/* Any other type says it itself. */
	if ((type->quals & FE_QUAL_CONST) != 0)
		return 1;

	/* Nothing makes it const. */
	return 0;
}

/*
 * Applies the C99 rules of inline definitions to a function: 1 when its
 * definition is an inline definition, else 0.
 *
 * Procedure referenced: [C99] 6.7.4p3 (an inline definition of a function
 * with external linkage shall not define a modifiable object with static
 * storage duration, and shall not refer to an identifier with internal
 * linkage) and 6.7.4p7 (a definition is an inline definition when every
 * file-scope declaration of the function has inline and none has extern).
 * The constraints are reported at the place the body gave.
 */
static int
c99_inline_definition(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol)
{
	struct fe_function *function;

	function = symbol->function;

	/* Only a function with a body and external linkage can have an inline definition. */
	if (symbol->kind != FE_SYM_FUNCTION || function == NULL)
		return 0;

	if (symbol->linkage != FE_LINK_EXTERNAL)
		return 0;

	/* Some declaration without inline, or with extern, makes the definition an external one; a function that never said inline has such a declaration, its definition. */
	if (symbol->inline_external != 0)
		return 0;

	/* The body of an inline definition may not depend on anything private to this unit. */
	if (function->has_static_object != 0)
		zc_error(ctx->diag, &function->static_object_loc, "an inline definition of '%s' defines a modifiable object with static storage duration", symbol->name);

	if (function->refers_internal != 0)
		zc_error(ctx->diag, &function->internal_ref_loc, "an inline definition of '%s' refers to an identifier with internal linkage", symbol->name);

	/* Succeeded: an inline definition. */
	return 1;
}

/* Applies the rules of inline definitions to every function the unit defines. */
static void
check_inline_definitions(
	struct fe_ctx *ctx)
{
	struct fe_symbol *entity;
	size_t index;

	/* Each function with a body is looked at once, after all its declarations. */
	for (index = 0;
	     index < ctx->file_symbols.count;
	     index++) {
		entity = *(struct fe_symbol **)zc_vec_at(&ctx->file_symbols, index);
		c99_inline_definition(ctx, entity);
	}
}

/* Reads one member declarator, with its bit-field width if any, and appends the member; requested_align is the strictest _Alignas of the declaration, 0 for none. */
static int
parse_member_declarator(
	struct fe_ctx *ctx,
	struct zc_vec *members,
	const struct fe_type *base,
	unsigned requested_align,
	const struct fe_attrs *member_attrs,
	const struct fe_attrs *spec_attrs)
{
	struct fe_declarator *declarator;
	struct fe_member entry;
	struct fe_member *slot;
	struct fe_attrs combined;
	struct fe_attrs width_attrs;
	struct fe_attrs *kept;
	struct fe_expr *width_expr;
	const struct fe_type *type;
	const struct fe_token *token;
	struct zc_loc loc;
	uint64_t width;
	uint64_t type_bits;
	uint64_t size;
	int has_colon;
	int bad;
	int collides;
	int flexible;
	int is_vm;
	int status;
	int from_system;
	struct fe_attrs checked;
	const char *shown;

	memset(&entry, 0, sizeof(entry));
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;
	declarator = NULL;
	type = base;

	/* The packed and aligned attributes among the specifiers are the member's, as those at the start of the declaration and after its declarator and its width are. */
	entry.forced_align = spec_attrs->aligned;
	entry.is_packed = spec_attrs->packed;
	merge_member_layout_attrs(&entry, member_attrs);

	/* The marks are gathered from the start of the declaration, the specifiers, the declarator and the width. */
	combined = *member_attrs;
	merge_marks(&combined, spec_attrs);

	/* So are the attributes a member may not take, which are judged once all are read. */
	checked = *member_attrs;
	fe_decl_merge_attrs(&checked, spec_attrs);

	/* A declarator with a name, unless the member is an unnamed bit-field. */
	has_colon = token_is_punct(ctx, 0, FE_P_COLON);
	if (has_colon == 0) {
		declarator = parse_declarator(ctx, 0, 1);
		if (declarator == NULL)
			return -1;

		type = declarator_type(ctx, declarator, base, spec_attrs);
		entry.name = declarator->name;
		merge_member_layout_attrs(&entry, &declarator->attrs);
		loc = declarator->loc;

		/* The attributes written after the member's name are kept with those of its declaration; nodiscard and noreturn are for functions only. */
		reject_function_attrs(ctx, &declarator->attrs, &loc);
		fe_decl_merge_attrs(&checked, &declarator->attrs);
		clear_function_attrs(&declarator->attrs);
		merge_marks(&combined, &declarator->attrs);

		/* A member is not an ordinary identifier, so it cannot have a variably modified type (C99 6.7.5.2p2). */
		is_vm = fe_type_is_variably_modified(type);
		if (is_vm != 0) {
			zc_error(ctx->diag, &loc, "member '%s' has a variably modified type", entry.name);
			type = ctx->basic[FE_TY_INT];
		}
	}

	/* A bit-field has a width after a colon. */
	has_colon = token_is_punct(ctx, 0, FE_P_COLON);
	if (has_colon != 0) {
		fe_advance(&ctx->lexer);

		/* A bit-field has no alignment of its own to request (C17 6.7.5p2). */
		if (requested_align != 0)
			zc_error(ctx->diag, &loc, "an alignment specifier cannot be used on a bit-field");

		status = parse_constant_expression(ctx, "bit-field width", &width_expr);
		if (status != 0)
			return -1;

		/* Attributes written after the width are the member's too. */
		memset(&width_attrs, 0, sizeof(width_attrs));
		status = parse_attributes_if_present(ctx, &width_attrs);
		if (status != 0)
			return -1;

		reject_function_attrs(ctx, &width_attrs, &loc);
		merge_member_layout_attrs(&entry, &width_attrs);
		merge_marks(&combined, &width_attrs);
		fe_decl_merge_attrs(&checked, &width_attrs);

		/* A bit-field has an integer type; C90 6.5.2.1 allows only int, unsigned int and _Bool, and C17 6.7.2.1p5 leaves the others to the implementation, which accepts them and refuses _Atomic. */
		bad = 0;
		width = 0;
		if (fe_type_is_integer(type) == 0) {
			zc_error(ctx->diag, &loc, "bit-field '%s' has a type that is not an integer type", entry.name != NULL ? entry.name : "<unnamed>");
			bad = 1;
		} else if ((type->quals & FE_QUAL_ATOMIC) != 0) {
			zc_error(ctx->diag, &loc, "bit-field '%s' has an atomic type", entry.name != NULL ? entry.name : "<unnamed>");
			bad = 1;
		} else if (fe_type_is_int128(type) != 0) {
			zc_error(ctx->diag, &loc, "bit-field '%s' has a 128-bit integer type, which is not supported", entry.name != NULL ? entry.name : "<unnamed>");
			bad = 1;
		} else if (type->kind != FE_TY_INT &&
		    type->kind != FE_TY_UINT &&
		    type->kind != FE_TY_BOOL &&
		    type->kind != FE_TY_BITINT &&
		    type->kind != FE_TY_UBITINT) {
			fe_extension(ctx, &loc, from_system, FE_EXT_BITFIELD_TYPE, "bit-fields of types other than int");
		}

		/* A bit-field of a valid width is recorded as one. */
		if (bad == 0) {
			size = fe_type_size(ctx, type, &loc);
			type_bits = size * 8;

			/* A bit-precise type holds N bits, not those of its container. */
			if (type->kind == FE_TY_BITINT || type->kind == FE_TY_UBITINT)
				type_bits = type->bit_width;

			status = evaluate_constant(ctx, width_expr, "bit-field width", &width);
			if (status < 0) {
				bad = 1;
			} else if (status == 0) {
				width = type_bits;
			} else if ((int64_t)width < 0) {
				zc_error(ctx->diag, &loc, "the width of a bit-field cannot be negative");
				bad = 1;
			} else if (width > type_bits) {
				zc_error(ctx->diag, &loc, "the width of a bit-field exceeds its type");
				bad = 1;
			} else if (width == 0 && entry.name != NULL) {
				zc_error(ctx->diag, &loc, "the width of the named bit-field '%s' is zero", entry.name);
				bad = 1;
			}
		}

		/* A bit-field that was refused is kept as an ordinary member so the layout does not diagnose it again. */
		if (bad == 0) {
			entry.is_bitfield = 1;
			entry.bit_width = (unsigned)width;
		} else if (entry.name == NULL) {
			return 0;
		}
	} else if (declarator != NULL) {
		/* An array with no length written is a flexible array member; check_flexible_member decides whether it may be. */
		flexible = declarator_is_flexible(declarator);
		if (flexible != 0 && type->kind == FE_TY_ARRAY)
			entry.is_flexible = 1;

		/* A struct that ends in a flexible array member is not allowed as a member by the standard, and is common. */
		if ((type->kind == FE_TY_STRUCT ||
		     type->kind == FE_TY_UNION) &&
		    type->record->has_flexible_member != 0) {
			if (from_system == 0)
				zc_warning(ctx->diag, &loc, "'%s' has a type with a flexible array member", entry.name);
		}
	}

	/* Judges what the attributes of the declaration ask of a member. */
	shown = "<unnamed>";
	if (entry.name != NULL)
		shown = entry.name;

	fe_builtin_check_place(ctx, &loc, &checked, FE_PLACE_MEMBER, shown, from_system);

	/* A member marked deprecated or maybe unused keeps the marks for its uses. */
	if (combined.maybe_unused != 0 || combined.deprecated != 0) {
		kept = zc_arena_alloc(&ctx->arena, sizeof(*kept), 8);
		memset(kept, 0, sizeof(*kept));
		merge_marks(kept, &combined);
		entry.attrs = kept;
	}

	/* A name may be used for one member only, counting the members of unnamed struct and union members. */
	if (entry.name != NULL) {
		collides = record_names_collide((const struct fe_member *)members->items, (unsigned)members->count, entry.name);
		if (collides != 0) {
			zc_error(ctx->diag, &loc, "duplicate member '%s'", entry.name);
			return 0;
		}
	}

	/* The alignment the declaration asked for raises the member's own, but cannot weaken the type's (C17 6.7.5p5, p7). */
	if (requested_align != 0 && has_colon == 0)
		apply_member_alignment(ctx, &entry, type, requested_align, &loc);

	/* Appends the member. */
	entry.type = type;
	entry.loc = loc;
	slot = zc_vec_push(members);
	*slot = entry;

	/* Succeeded: the member is recorded. */
	return 0;
}

/* Adds the packed and aligned attributes of attrs to a member: the larger alignment wins, and packed stays. */
static void
merge_member_layout_attrs(
	struct fe_member *entry,
	const struct fe_attrs *attrs)
{
	/* The strictest alignment asked for is the one. */
	if (attrs->aligned > entry->forced_align)
		entry->forced_align = attrs->aligned;

	/* Packed on any part of the declaration packs the member. */
	if (attrs->packed != 0)
		entry->is_packed = 1;
}

/*
 * Records the alignment a member declaration asked for.
 *
 * Procedure referenced: [C17] 6.7.5p5 (not less strict than the type needs)
 * and p7 (the alignment requirement of the member is the one specified).
 */
static void
apply_member_alignment(
	struct fe_ctx *ctx,
	struct fe_member *entry,
	const struct fe_type *type,
	unsigned requested_align,
	const struct zc_loc *loc)
{
	unsigned natural;

	/* The request cannot be less strict than the type's own alignment (an incomplete type has the alignment 1, which no request is below). */
	natural = fe_type_align(ctx, type);
	if (requested_align < natural) {
		zc_error(ctx->diag, loc, "the alignment requested for a member is less strict than its type needs");
		return;
	}

	/* The strictest of the member's own requests is the one. */
	if (requested_align > entry->forced_align)
		entry->forced_align = requested_align;
}

/* Tells whether the outermost derivation of a declarator is an array with no length written. */
static int
declarator_is_flexible(
	const struct fe_declarator *declarator)
{
	const struct fe_declarator *core;

	/* The derivation written first is applied last, so it decides the declared type. */
	core = declarator;
	while (core->inner != NULL)
		core = core->inner;

	/* A declarator with no suffix does not make an array. */
	if (core->suffix_count == 0)
		return 0;

	/* Only an array suffix can be flexible. */
	if (core->suffixes[0].kind != FE_DERIVE_ARRAY)
		return 0;

	/* A written length is not a flexible array. */
	if (core->suffixes[0].length != NULL)
		return 0;

	/* The array has no length. */
	return 1;
}

/* Tells whether a name is already a member, directly or through an unnamed member. */
static int
record_names_collide(
	const struct fe_member *members,
	unsigned count,
	const char *name)
{
	const struct fe_member *found;
	uint64_t offset;
	unsigned index;
	int same;

	/* Looks at every member written so far. */
	for (index = 0; index < count; index++) {
		if (members[index].name != NULL) {
			same = strcmp(members[index].name, name);
			if (same == 0)
				return 1;
		}

		/* A name inside an unnamed member is a name of this record too. */
		if (members[index].is_anonymous != 0) {
			found = fe_record_find_member(members[index].type->record, name, &offset);
			if (found != NULL)
				return 1;
		}
	}

	/* No member has the name. */
	return 0;
}

/* Tells whether any member of an unnamed struct or union member has a name that is already a member. */
static int
anonymous_names_collide(
	struct fe_ctx *ctx,
	const struct fe_member *members,
	unsigned count,
	const struct fe_record *inner)
{
	unsigned index;
	int collides;

	/* Checks every member the unnamed one brings into the enclosing struct, nested ones included. */
	for (index = 0; index < inner->member_count; index++) {
		if (inner->members[index].name != NULL) {
			collides = record_names_collide(members, count, inner->members[index].name);
			if (collides != 0)
				return 1;
		}

		/* The unnamed members nested inside bring their names as well. */
		if (inner->members[index].is_anonymous != 0) {
			collides = anonymous_names_collide(ctx, members, count, inner->members[index].type->record);
			if (collides != 0)
				return 1;
		}
	}

	/* No name is taken. */
	return 0;
}

/* Finds or makes the record a tag names, declaring it here when asked. */
static struct fe_record *
tag_record(
	struct fe_ctx *ctx,
	const char *tag,
	enum fe_type_kind kind,
	const struct zc_loc *loc,
	int declare_here)
{
	struct fe_symbol *symbol;
	struct fe_record *record;

	/* A definition or a lone "struct S;" looks in the current scope only; a reference looks outward. */
	symbol = fe_scope_lookup_tag(ctx, tag, declare_here);
	if (symbol != NULL) {
		if (symbol->record->kind != kind) {
			zc_error(ctx->diag, loc, "'%s' defined as the wrong kind of tag", tag);
			return NULL;
		}

		/* Succeeded: the record the tag already names. */
		return symbol->record;
	}

	/* A tag that is new declares an incomplete type in the current scope. */
	record = new_tag_record(ctx, kind, tag, loc);
	fe_scope_declare_tag(ctx, record, loc);

	/* Succeeded: the new incomplete record. */
	return record;
}

/* Makes the incomplete record of a new tag, marked with the tag rules of the standard in force. */
static struct fe_record *
new_tag_record(
	struct fe_ctx *ctx,
	enum fe_type_kind kind,
	const char *tag,
	const struct zc_loc *loc)
{
	struct fe_record *record;

	/* Makes the record and its type. */
	record = fe_record_new(ctx, kind, tag, loc);

	/* A record made in C23 follows the C23 rules for the compatibility of tags and for a second definition. */
	if (ctx->options->standard >= FE_STD_C23)
		record->c23_tags = 1;

	/* Succeeded: the new incomplete record. */
	return record;
}

/*
 * Declares one enumeration constant in the current scope: the symbol, or NULL after a diagnostic.
 *
 * value is the constant's value in type, sign- or zero-extended to 64 bits,
 * and is_negative tells whether it is below zero.
 */
static struct fe_symbol *
declare_enumerator(
	struct fe_ctx *ctx,
	const char *name,
	const struct zc_loc *loc,
	uint64_t value,
	int is_negative,
	const struct fe_type *type,
	const struct fe_attrs *attrs)
{
	struct fe_symbol *existing;
	struct fe_symbol *symbol;

	/* An enumeration constant shares the name space of ordinary identifiers. */
	existing = fe_scope_lookup_current(ctx, name);
	if (existing != NULL) {
		zc_error(ctx->diag, loc, "redeclaration of '%s'", name);
		return NULL;
	}

	/* The constant has the type the rules of its enumeration give it and the value written. */
	symbol = fe_scope_declare(ctx, name, FE_SYM_ENUM_CONST, loc);
	symbol->type = type;
	symbol->enum_value = value;
	symbol->enum_negative = is_negative;
	symbol->defined = 1;
	symbol->attrs = *attrs;

	/* Succeeded: the constant is declared. */
	return symbol;
}

/* Makes the record that keeps a function body until the end of the translation unit. */
static struct fe_function *
function_new(
	struct fe_ctx *ctx,
	struct fe_symbol *symbol,
	const struct fe_type *type,
	struct fe_derive *derive)
{
	struct fe_function *function;

	/* The function remembers its symbol, its type and its parameter objects. */
	function = zc_arena_alloc(&ctx->arena, sizeof(*function), 8);
	function->symbol = symbol;
	function->type = type;
	function->params = derive->param_symbols;
	function->param_typeof_exprs = derive->param_typeof_exprs;
	function->param_dropped_lengths = derive->param_dropped_lengths;
	function->param_entry_order = derive->param_entry_order;
	function->param_count = derive->func->param_count;

	/* The tables the body parser fills as it meets labels and switch statements. */
	zc_hash_init(&function->labels);
	zc_vec_init(&function->switch_stack, sizeof(struct fe_switch_info *));
	zc_vec_init(&function->gotos, sizeof(struct fe_stmt *));
	zc_vec_init(&function->local_labels, sizeof(struct fe_symbol *));
	zc_vec_init(&function->addr_labels, sizeof(struct fe_symbol *));

	/* Succeeded: the function record. */
	return function;
}

/* Opens the scope of a body and puts the parameters in it. */
static int
enter_parameters(
	struct fe_ctx *ctx,
	const struct fe_derive *derive)
{
	struct fe_symbol *symbol;
	unsigned count;
	unsigned index;

	count = derive->func->param_count;

	/* Each parameter hides what the same name meant outside the function. */
	for (index = 0; index < count; index++) {
		symbol = derive->param_symbols[index];
		if (symbol == NULL)
			continue;

		symbol->shadowed = fe_scope_lookup(ctx, symbol->name);
	}

	/* The parameters are in the outermost scope of the body. */
	fe_scope_push(ctx, FE_SCOPE_PROTOTYPE);
	for (index = 0; index < count; index++) {
		symbol = derive->param_symbols[index];
		if (symbol == NULL)
			continue;

		zc_hash_put(&ctx->scope->ordinary, symbol->name, strlen(symbol->name), symbol);
	}

	/* Succeeded: the scope is open and holds the parameters. */
	return 0;
}

/* Refuses an object whose type cannot be the type of an object that is defined. */
static int
check_object_type(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_declarator *declarator,
	const struct fe_type *type,
	int has_initializer)
{
	int at_file_scope;
	int complete;

	/* A typedef and a function declare no object. */
	if (spec->storage == FE_SC_TYPEDEF || type->kind == FE_TY_FUNCTION)
		return 0;

	/* An object cannot be void. */
	if (type->kind == FE_TY_VOID && spec->storage != FE_SC_EXTERN) {
		zc_error(ctx->diag, &declarator->loc, "variable '%s' has type void", declarator->name);
		return -1;
	}

	/* Inside a block a definition must have a size, though an array may get its length from the initializer. */
	at_file_scope = 0;
	if (ctx->scope == ctx->file_scope)
		at_file_scope = 1;

	complete = fe_type_is_complete(type);
	if (at_file_scope == 0 &&
	    spec->storage != FE_SC_EXTERN &&
	    complete == 0) {
		if (type->kind == FE_TY_ARRAY && has_initializer != 0)
			return 0;

		/* A void object has no size to report. */
		if (type->kind == FE_TY_VOID)
			return 0;

		zc_error(ctx->diag, &declarator->loc, "the size of '%s' is not known", declarator->name);
		return -1;
	}

	/* Succeeded: the type may be the type of an object. */
	return 0;
}

/* Tells whether the token at distance is the punctuator. */
static int
token_is_punct(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_punct punct)
{
	const struct fe_token *token;

	/* Looks at the token. */
	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_PUNCT)
		return 0;

	/* Only the wanted punctuator matches. */
	if (token->punct != punct)
		return 0;

	/* The punctuator is there. */
	return 1;
}

/* Tells whether the token at distance is the keyword. */
static int
token_is_keyword(
	struct fe_ctx *ctx,
	unsigned distance,
	enum fe_keyword keyword)
{
	const struct fe_token *token;

	/* Looks at the token. */
	token = fe_peek(&ctx->lexer, distance);
	if (token->kind != FE_T_KEYWORD)
		return 0;

	/* Only the wanted keyword matches. */
	if (token->keyword != keyword)
		return 0;

	/* The keyword is there. */
	return 1;
}

/* Tells whether the input has ended. */
static int
token_is_end(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;

	/* Looks at the current token. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->kind == FE_T_EOF)
		return 1;

	/* There is more input. */
	return 0;
}

/* Tells whether a keyword can start declaration specifiers, with or without the storage classes. */
static int
specifier_keyword(
	enum fe_keyword keyword,
	int with_storage)
{
	/* Words that name a type or qualify one start the specifiers of a type name too. */
	switch (keyword) {
	case FE_KW_VOID:
	case FE_KW_CHAR:
	case FE_KW_SHORT:
	case FE_KW_INT:
	case FE_KW_LONG:
	case FE_KW_FLOAT:
	case FE_KW_DOUBLE:
	case FE_KW_SIGNED:
	case FE_KW_SIGNED_ALT:
	case FE_KW_UNSIGNED:
	case FE_KW_BOOL:
	case FE_KW_COMPLEX:
	case FE_KW_DECIMAL32:
	case FE_KW_DECIMAL64:
	case FE_KW_DECIMAL128:
	case FE_KW_STRUCT:
	case FE_KW_UNION:
	case FE_KW_ENUM:
	case FE_KW_CONST:
	case FE_KW_CONST_ALT:
	case FE_KW_VOLATILE:
	case FE_KW_VOLATILE_ALT:
	case FE_KW_RESTRICT:
	case FE_KW_ATOMIC:
	case FE_KW_VA_LIST:
	case FE_KW_TYPEOF:
	case FE_KW_TYPEOF_UNQUAL:
	case FE_KW_AUTO_TYPE:
	case FE_KW_BITINT:
	case FE_KW_INT128:
		return 1;

	case FE_KW_TYPEDEF:
	case FE_KW_EXTERN:
	case FE_KW_STATIC:
	case FE_KW_AUTO:
	case FE_KW_CONSTEXPR:
	case FE_KW_REGISTER:
	case FE_KW_INLINE:
	case FE_KW_NORETURN:
	case FE_KW_THREAD_LOCAL:
	case FE_KW_ALIGNAS:
	case FE_KW_ATTRIBUTE:
	case FE_KW_EXTENSION:
		return with_storage;

	default:
		return 0;
	}
}

/* Tells whether the token at distance can start declaration specifiers. */
static int
token_starts_specifiers(
	struct fe_ctx *ctx,
	unsigned distance,
	int with_storage)
{
	const struct fe_token *token;
	int is_typedef_name;
	int starts;

	token = fe_peek(&ctx->lexer, distance);

	/* A keyword starts them when it is one of the specifier words. */
	if (token->kind == FE_T_KEYWORD) {
		starts = specifier_keyword(token->keyword, with_storage);
		return starts;
	}

	/* A name starts them when it is a typedef name. */
	if (token->kind == FE_T_IDENT) {
		is_typedef_name = fe_is_typedef_name(ctx, token->spelling);
		return is_typedef_name;
	}

	/* Nothing else does. */
	return 0;
}

/* Tells whether no specifier at all was written. */
static int
declspec_is_empty(
	const struct fe_declspec *spec)
{
	/* Every kind of specifier counts. */
	if (spec->has_type_word != 0 ||
	    spec->storage_count != 0 ||
	    spec->has_auto != 0 ||
	    spec->is_constexpr != 0 ||
	    spec->quals != 0)
		return 0;

	/* Function specifiers count as written specifiers. */
	if (spec->is_inline != 0 ||
	    spec->is_noreturn != 0 ||
	    spec->is_thread_local != 0 ||
	    spec->alignas != 0)
		return 0;

	/* Nothing was written. */
	return 1;
}

/*
 * Ends a declaration that has specifiers and no declarator, at its semicolon:
 * 0, or -1 after an error.
 *
 * leading_loc is where an attribute specifier sequence at the start stands,
 * or NULL for none.  A declaration that declares nothing breaks a constraint
 * and has no effect, so it is a warning; specifiers that only a declarator
 * can have are an error.
 *
 * Procedure referenced: [C17] 6.7p2 (a declaration declares at least a
 * declarator, a tag, or the members of an enumeration), 6.7.4p2 (function
 * specifiers are for the declaration of an identifier for a function), 6.9p2
 * (auto and register do not appear in an external declaration); [C23]
 * 6.7.1p2 (the attributes at the start need a declarator).
 */
static int
end_without_declarator(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	const struct zc_loc *leading_loc)
{
	const struct fe_token *token;
	int from_system;
	int nothing;

	token = fe_peek(&ctx->lexer, 0);
	from_system = token->from_system_header;

	/* The combination of the type words is checked when there is one; int is not implied for nothing. */
	if (spec->has_type_word != 0)
		declspec_type(ctx, spec);

	fe_advance(&ctx->lexer);

	/* Attributes at the start belong to declarators, which this declaration lacks. */
	if (leading_loc != NULL) {
		zc_error(ctx->diag, leading_loc, "attributes at the start of a declaration need a declarator");
		return -1;
	}

	/* inline and _Noreturn say something about a function. */
	if (spec->is_inline != 0 || spec->is_noreturn != 0) {
		zc_error(ctx->diag, &spec->loc, "a function specifier in a declaration that declares no function");
		return -1;
	}

	/* auto and register may not stand in a file-scope declaration at all, even an empty tag declaration. */
	if (ctx->function == NULL &&
	    (spec->has_auto != 0 ||
	     spec->storage == FE_SC_AUTO ||
	     spec->storage == FE_SC_REGISTER)) {
		zc_error(ctx->diag, &spec->loc, "a file-scope declaration cannot be 'auto' or 'register'");
		return -1;
	}

	/* A tag or an enumeration with its constants is something, though qualifiers or storage classes on it are useless. */
	nothing = declares_nothing(spec);
	if (nothing == 0) {
		if (from_system == 0) {
			if (spec->quals != 0)
				zc_warning(ctx->diag, &spec->loc, "useless type qualifier in empty declaration");

			if (spec->storage_count != 0 ||
			    spec->is_thread_local != 0 ||
			    spec->is_constexpr != 0)
				zc_warning(ctx->diag, &spec->loc, "useless storage class specifier in empty declaration");
		}

		return 0;
	}

	report_idle_declaration(ctx, &spec->loc, from_system, "declaration does not declare anything");

	/* Succeeded: the declaration has no effect. */
	return 0;
}

/*
 * Reports a declaration that has no effect: a warning, an error with
 * -pedantic-errors, since the standard has no such declaration, and nothing
 * in a system header.
 */
static void
report_idle_declaration(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	int from_system,
	const char *message)
{
	/* A system header is not the program's to change. */
	if (from_system != 0)
		return;

	if (ctx->options->pedantic_errors != 0)
		zc_error(ctx->diag, loc, "%s", message);
	else
		zc_warning(ctx->diag, loc, "%s", message);
}

/* Tells whether a declaration with no declarator declares nothing (C90 6.5). */
static int
declares_nothing(
	const struct fe_declspec *spec)
{
	/* Only a struct, union or enum specifier declares something by itself; a typedef name or a typeof of such a type does not. */
	if (spec->names_tag == 0)
		return 1;

	/* An enumeration declares its constants. */
	if (spec->named->kind == FE_TY_ENUM)
		return 0;

	/* A struct or union with a tag declares the tag. */
	if (spec->named->kind == FE_TY_STRUCT || spec->named->kind == FE_TY_UNION) {
		if (spec->named->record->tag != NULL)
			return 0;
	}

	/* An unnamed struct or union declares nothing. */
	return 1;
}

/* Tells whether the current token comes from a system header. */
static int
in_system_header(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;

	/* The token after a declarator is in the same file as the declarator. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->from_system_header != 0)
		return 1;

	/* The source is the program's own. */
	return 0;
}

/* Tells whether any attribute was collected. */
static int
attrs_present(
	const struct fe_attrs *attrs)
{
	/* Every field is zero when none was written. */
	if (attrs->packed != 0 ||
	    attrs->aligned != 0 ||
	    attrs->weak != 0)
		return 1;

	/* A visibility or a section was asked for. */
	if (attrs->has_visibility != 0 || attrs->section != NULL)
		return 1;

	/* used, retain, persistent or noreturn was asked for. */
	if (attrs->used != 0 || attrs->retain != 0 || attrs->persistent != 0 || attrs->noreturn != 0)
		return 1;

	/* No attribute. */
	return 0;
}

/* Adds the attributes of from to into. */
void
fe_decl_merge_attrs(
	struct fe_attrs *into,
	const struct fe_attrs *from)
{
	/* Flags add up, the larger alignment wins, and the later section replaces the earlier. */
	if (from->packed != 0)
		into->packed = 1;

	/* The larger alignment wins. */
	if (from->aligned > into->aligned)
		into->aligned = from->aligned;

	/* A weak symbol stays weak. */
	if (from->weak != 0)
		into->weak = 1;

	/* The first visibility is kept; one that differs is reported where the name is declared. */
	if (from->visibility_conflict != 0)
		into->visibility_conflict = 1;

	if (from->has_visibility != 0) {
		if (into->has_visibility == 0)
			into->visibility = from->visibility;
		else if (into->visibility != from->visibility)
			into->visibility_conflict = 1;

		into->has_visibility = 1;
	}

	/* persistent keeps whether a section was written before it, which decides between them. */
	if (from->persistent != 0 && into->persistent == 0) {
		into->persistent = 1;
		if (into->section != NULL || from->persistent_after_section != 0)
			into->persistent_after_section = 1;
	}

	/* The later section replaces the earlier. */
	if (from->section != NULL)
		into->section = from->section;

	/* The later alias target replaces the earlier. */
	if (from->alias != NULL)
		into->alias = from->alias;

	/* A used or retained symbol stays so. */
	if (from->used != 0)
		into->used = 1;

	if (from->retain != 0)
		into->retain = 1;

	/* A function that may not be inlined, or has to be, stays so. */
	if (from->noinline != 0)
		into->noinline = 1;

	if (from->always_inline != 0)
		into->always_inline = 1;

	/* The older meaning of inline stays with the function. */
	if (from->gnu_inline != 0)
		into->gnu_inline = 1;

	/* A function that returns twice stays one. */
	if (from->returns_twice != 0)
		into->returns_twice = 1;

	/* A noreturn function stays noreturn. */
	if (from->noreturn != 0)
		into->noreturn = 1;

	/* The standard noreturn attribute is told apart for the rule of the first declaration. */
	if (from->std_noreturn != 0)
		into->std_noreturn = 1;

	/* A constructor or a destructor stays one; the later priority of each replaces the earlier. */
	if (from->constructor != 0)
		into->constructor = 1;

	if (from->destructor != 0)
		into->destructor = 1;

	if (from->has_constructor_priority != 0) {
		into->has_constructor_priority = 1;
		into->constructor_priority = from->constructor_priority;
	}

	if (from->has_destructor_priority != 0) {
		into->has_destructor_priority = 1;
		into->destructor_priority = from->destructor_priority;
	}

	/* A calling convention is kept; two that differ are reported where the type is built. */
	if (from->call_conv_conflict != 0)
		into->call_conv_conflict = 1;

	if (from->call_conv != FE_CC_NONE) {
		if (into->call_conv != FE_CC_NONE && into->call_conv != from->call_conv)
			into->call_conv_conflict = 1;

		if (into->call_conv == FE_CC_NONE)
			into->call_conv = from->call_conv;
	}

	/* The later words of target win. */
	fe_builtin_target_append(&into->target, &from->target);

	/* The marks of the standard attributes add up. */
	merge_marks(into, from);
}

/*
 * Adds the marks of the standard attributes deprecated, maybe_unused and
 * nodiscard of from to into, keeping a message that is there already.
 */
static void
merge_marks(
	struct fe_attrs *into,
	const struct fe_attrs *from)
{
	/* A name deprecated by any declaration is deprecated, with the first message given. */
	if (from->deprecated != 0) {
		into->deprecated = 1;
		if (into->deprecated_message == NULL)
			into->deprecated_message = from->deprecated_message;
	}

	/* A name marked possibly unused by any declaration is. */
	if (from->maybe_unused != 0)
		into->maybe_unused = 1;

	/* A function marked nodiscard by any declaration is. */
	if (from->nodiscard != 0) {
		into->nodiscard = 1;
		if (into->nodiscard_message == NULL)
			into->nodiscard_message = from->nodiscard_message;
	}
}

/* Tells whether an attribute specifier sequence was read: a sequence of [[]] has no attribute and is present. */
static int
attr_seq_present(
	const struct fe_attr_seq *seq)
{
	/* The position of the first [[ is set only for a sequence that was read. */
	if (seq->loc.line == 0)
		return 0;

	/* Succeeded: a sequence was read. */
	return 1;
}

/*
 * Reports nodiscard and the standard noreturn on something that is not a
 * function.
 *
 * Procedure referenced: [C23] 6.7.13.3p1 (nodiscard applies to a function or
 * the definition of a tag), 6.7.13.7p2 (noreturn applies to a function).
 */
static void
reject_function_attrs(
	struct fe_ctx *ctx,
	const struct fe_attrs *attrs,
	const struct zc_loc *loc)
{
	/* nodiscard is for functions and tag definitions. */
	if (attrs->nodiscard != 0)
		zc_error(ctx->diag, loc, "'nodiscard' attribute cannot be applied here: it is for functions and the definitions of tags");

	/* The standard noreturn is for functions. */
	if (attrs->std_noreturn != 0)
		zc_error(ctx->diag, loc, "'noreturn' attribute cannot be applied here: it is for functions");
}

/* Tells what place a function or an object declaration writes its attributes on. */
static enum fe_entity_place
declared_place(
	int is_function,
	enum fe_linkage linkage,
	enum fe_storage storage)
{
	/* A function has linkage in every scope. */
	if (is_function != 0) {
		if (linkage == FE_LINK_INTERNAL)
			return FE_PLACE_INTERNAL_FUNCTION;

		return FE_PLACE_EXTERNAL_FUNCTION;
	}

	/* An object with linkage, at file scope or through extern in a block. */
	if (linkage == FE_LINK_EXTERNAL)
		return FE_PLACE_EXTERNAL_OBJECT;

	if (linkage == FE_LINK_INTERNAL)
		return FE_PLACE_INTERNAL_OBJECT;

	/* An object of a block with none is static or automatic. */
	if (storage == FE_SC_STATIC)
		return FE_PLACE_STATIC_LOCAL;

	/* Succeeded: an automatic object. */
	return FE_PLACE_AUTOMATIC;
}

/*
 * Takes out the attributes that only a function can have, after they were
 * reported on something that is not one, so the entity is still declared.
 */
static void
clear_function_attrs(
	struct fe_attrs *attrs)
{
	/* The marks that are for functions only. */
	attrs->nodiscard = 0;
	attrs->nodiscard_message = NULL;
	attrs->std_noreturn = 0;
	attrs->noreturn = 0;
	attrs->noinline = 0;
	attrs->always_inline = 0;
	attrs->gnu_inline = 0;
	attrs->constructor = 0;
	attrs->destructor = 0;
	attrs->returns_twice = 0;
	attrs->has_constructor_priority = 0;
	attrs->constructor_priority = 0;
	attrs->has_destructor_priority = 0;
	attrs->destructor_priority = 0;
	attrs->call_conv = FE_CC_NONE;
	attrs->call_conv_conflict = 0;
	memset(&attrs->target, 0, sizeof(attrs->target));
}

/*
 * Reads the attribute declaration that follows its sequence: the semicolon.
 *
 * A fallthrough declaration is noted for the check of the block item that
 * follows it; it has to be inside a switch.
 *
 * Procedure referenced: [C23] 6.7p1 (attribute-declaration), 6.7.13.6p1 (a
 * fallthrough declaration may only appear within an enclosing switch
 * statement).
 */
static int
parse_attribute_declaration(
	struct fe_ctx *ctx,
	const struct fe_attr_seq *seq)
{
	const struct fe_attr *attr;
	unsigned index;
	int failed;
	int status;

	failed = 0;

	/* Checks that each attribute may stand in an attribute declaration. */
	status = fe_attr_apply(ctx, seq, FE_AP_ATTRIBUTE_DECLARATION, NULL);
	if (status != 0)
		failed = 1;

	/* Notes each fallthrough declaration, which the next block item has to answer. */
	for (index = 0;
	     index < seq->count;
	     index++) {
		attr = &seq->attrs[index];
		if (attr->kind != FE_ATTR_FALLTHROUGH)
			continue;

		if (ctx->function == NULL || ctx->function->switch_stack.count == 0) {
			zc_error(ctx->diag, &attr->loc, "fallthrough declaration outside a switch");
			failed = 1;
			continue;
		}

		ctx->function->fallthrough_pending = FE_FALLTHROUGH_STANDARD;
		ctx->function->fallthrough_loc = attr->loc;
	}

	/* Takes the semicolon that ends the declaration. */
	fe_advance(&ctx->lexer);

	/* Reports whether an attribute was misplaced. */
	if (failed != 0)
		return -1;

	/* Succeeded: the attribute declaration is read. */
	return 0;
}

/*
 * Reads the attribute specifier sequence after struct, union or enum into tag_attrs: 0, or -1.
 *
 * *present says whether a sequence was written, even an empty one.
 */
static int
parse_tag_attribute_sequence(
	struct fe_ctx *ctx,
	struct fe_attrs *tag_attrs,
	int *present)
{
	struct fe_attr_seq sequence;
	int status;

	/* Reads the sequence, if there is one. */
	status = fe_attr_parse_sequence(ctx, &sequence);
	if (status != 0)
		return -1;

	*present = attr_seq_present(&sequence);

	/* The attributes appertain to the tag; a misplaced one is reported and the tag is still read. */
	fe_attr_apply(ctx, &sequence, FE_AP_TAG, tag_attrs);

	/* Succeeded: the sequence is read and recorded. */
	return 0;
}

/*
 * Records the standard attributes of a tag in its record.
 *
 * nodiscard stands only on the definition of a tag (C23 6.7.13.3p1); the
 * other marks may also be written on a declaration with no list, and a later
 * declaration adds to the earlier ones.
 */
static void
apply_tag_attrs(
	struct fe_ctx *ctx,
	struct fe_record *record,
	const struct fe_attrs *tag_attrs,
	int is_definition,
	const struct zc_loc *loc)
{
	int marked;

	/* A tag without attributes has nothing to record. */
	marked = has_marks(tag_attrs);
	if (marked == 0)
		return;

	/* nodiscard needs the definition of the type. */
	if (tag_attrs->nodiscard != 0 && is_definition == 0)
		zc_error(ctx->diag, loc, "'nodiscard' attribute cannot be applied here: it is for the definition of a tag");

	/* The record keeps the marks for every later mention of the tag. */
	if (record->attrs == NULL) {
		record->attrs = zc_arena_alloc(&ctx->arena, sizeof(*record->attrs), 8);
		memset(record->attrs, 0, sizeof(*record->attrs));
	}

	merge_marks(record->attrs, tag_attrs);
}

/* Tells whether any standard attribute mark is set: 1 or 0. */
static int
has_marks(
	const struct fe_attrs *attrs)
{
	/* Any of the three marks counts. */
	if (attrs->deprecated != 0)
		return 1;

	if (attrs->nodiscard != 0)
		return 1;

	if (attrs->maybe_unused != 0)
		return 1;

	/* No mark. */
	return 0;
}

/* Reads attribute lists into attrs when the current token starts one: 0, or -1. */
static int
parse_attributes_if_present(
	struct fe_ctx *ctx,
	struct fe_attrs *attrs)
{
	const struct fe_token *token;
	struct zc_loc loc;
	int is_attribute;
	int status;

	/* Only an attribute keyword starts a list. */
	is_attribute = token_is_keyword(ctx, 0, FE_KW_ATTRIBUTE);
	if (is_attribute == 0)
		return 0;

	/* The attribute reader consumes every list that follows. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	status = fe_builtin_parse_attributes(ctx, attrs);
	if (status != 0)
		return -1;

	/* An assumption is a statement of its own and has nothing to say about a declaration. */
	if (attrs->assume != 0) {
		zc_warning(ctx->diag, &loc, "'assume' attribute is ignored here");
		attrs->assume = 0;
	}

	/* Succeeded: the attributes are collected. */
	return 0;
}

/* Skips the tokens of one operand, up to an unmatched closing bracket, comma, colon or semicolon: how many were skipped. */
static int
skip_operand(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	enum fe_punct punct;
	unsigned depth;
	unsigned questions;
	int skipped;

	depth = 0;
	questions = 0;
	skipped = 0;

	/* Walks over tokens, keeping track of nesting so that a comma inside parentheses does not end the operand. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		/* Only punctuators change the nesting or end the operand. */
		if (token->kind == FE_T_PUNCT) {
			punct = token->punct;
			if (punct == FE_P_LPAREN ||
			    punct == FE_P_LBRACKET ||
			    punct == FE_P_LBRACE) {
				depth++;
			} else if (punct == FE_P_RPAREN ||
			           punct == FE_P_RBRACKET ||
			           punct == FE_P_RBRACE) {
				if (depth == 0)
					break;

				depth--;
			} else if (depth == 0) {
				if (punct == FE_P_QUESTION) {
					questions++;
				} else if (punct == FE_P_COLON) {
					if (questions == 0)
						break;

					questions--;
				} else if (punct == FE_P_COMMA || punct == FE_P_SEMICOLON) {
					break;
				}
			}
		}

		fe_advance(&ctx->lexer);
		skipped++;
	}

	/* Reports how many tokens were skipped. */
	return skipped;
}

/*
 * Reads the operand of a place that needs a constant expression.
 *
 * With the expression parser, the expression is parsed and typed later by
 * evaluate_constant.  In the syntax-only mode the expression parser is not
 * used: an operand that is a single integer literal gives a node of kind
 * FE_E_INT holding its value, and any other operand is skipped and answered
 * by a node of kind FE_E_COMMA, which marks an operand that was not
 * evaluated.  Returns 0, or -1 after a diagnostic.
 */
static int
parse_constant_expression(
	struct fe_ctx *ctx,
	const char *what,
	struct fe_expr **expr)
{
	struct fe_expr *node;
	const struct fe_token *token;
	const struct fe_token *next;
	struct zc_loc loc;
	uint64_t value;
	enum fe_int_const_type int_type;
	enum fe_punct punct;
	int skipped;

	/* The expression parser reads the operand when the front end is running in full. */
	if (ctx->options->syntax_only == 0) {
		*expr = fe_parse_conditional(ctx);
		if (*expr == NULL)
			return -1;

		return 0;
	}

	/* The node that stands for the operand. */
	node = zc_arena_alloc(&ctx->arena, sizeof(*node), 8);
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	node->loc = loc;
	node->kind = FE_E_COMMA;

	/* An integer literal that is the whole operand has a value. */
	if (token->kind == FE_T_INT_CONST) {
		value = token->int_value;
		int_type = token->int_type;
		next = fe_peek(&ctx->lexer, 1);
		punct = next->punct;
		if (next->kind == FE_T_PUNCT &&
		    (punct == FE_P_RBRACKET ||
		     punct == FE_P_COMMA ||
		     punct == FE_P_RPAREN ||
		     punct == FE_P_RBRACE ||
		     punct == FE_P_SEMICOLON ||
		     punct == FE_P_COLON)) {
			node->kind = FE_E_INT;
			node->int_value = value;
			node->int_type = int_type;
			fe_advance(&ctx->lexer);
			*expr = node;
			return 0;
		}
	}

	/* Anything else is skipped without being evaluated, but it must be there. */
	skipped = skip_operand(ctx);
	if (skipped == 0) {
		zc_error(ctx->diag, &loc, "expected a constant expression for the %s", what);
		return -1;
	}

	/* Succeeded: the operand is read and left unevaluated. */
	*expr = node;
	return 0;
}

/* Gets the value of an operand read by parse_constant_expression: 1 with the value, 0 unevaluated, -1 after a diagnostic. */
static int
evaluate_constant(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	uint64_t *value)
{
	int status;

	/* The syntax-only mode knows only the literals. */
	if (ctx->options->syntax_only != 0) {
		if (expr->kind == FE_E_INT) {
			*value = expr->int_value;
			return 1;
		}

		return 0;
	}

	/* Otherwise the expression is typed and evaluated as an integral constant expression. */
	status = fe_const_int(ctx, expr, what, value);
	if (status == 0)
		return -1;

	/* Succeeded: the value is known. */
	return 1;
}

/*
 * Gets the truth of a condition read by parse_constant_expression: 1 with *value 0 or nonzero, 0 unevaluated, -1 after a
 * diagnostic.  Only whether it is zero matters, so a 128-bit value needs no narrowing.
 */
static int
evaluate_condition(
	struct fe_ctx *ctx,
	struct fe_expr *expr,
	const char *what,
	uint64_t *value)
{
	int is_true;
	int status;

	/* The syntax-only mode knows only the literals. */
	if (ctx->options->syntax_only != 0) {
		status = evaluate_constant(ctx, expr, what, value);
		return status;
	}

	/* Otherwise the whole value decides, in both halves. */
	status = fe_const_truth(ctx, expr, what, &is_true);
	if (status == 0)
		return -1;

	/* Succeeded: the truth is known. */
	*value = (uint64_t)is_true;
	return 1;
}

/* Skips an initializer in the syntax-only mode; at least one token must be there. */
static void
skip_initializer(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	struct zc_loc loc;
	int skipped;

	/* The initializer is not evaluated, only passed over. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	skipped = skip_operand(ctx);
	if (skipped == 0)
		zc_error(ctx->diag, &loc, "expected an initializer");
}

/* Skips to and through the parenthesis that closes a list, stopping before a semicolon or a brace outside it. */
static void
skip_to_close_paren(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	unsigned depth;

	depth = 0;

	/* Drops tokens, keeping track of nested brackets. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			return;

		/* Only punctuators change the nesting or end the skip. */
		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN || token->punct == FE_P_LBRACKET)
				depth++;

			/* A closing parenthesis at the outermost level ends the list. */
			if (token->punct == FE_P_RPAREN) {
				if (depth == 0) {
					fe_advance(&ctx->lexer);
					return;
				}

				depth--;
			}

			/* A closing bracket closes a nested one. */
			if (token->punct == FE_P_RBRACKET && depth > 0)
				depth--;

			/* A semicolon or a brace at the outermost level ends the skip. */
			if (depth == 0 &&
			    (token->punct == FE_P_SEMICOLON ||
			     token->punct == FE_P_LBRACE))
				return;
		}

		fe_advance(&ctx->lexer);
	}
}

/* Takes the semicolon that ends a declaration: 0, or -1 after a diagnostic. */
static int
expect_semicolon(
	struct fe_ctx *ctx)
{
	int status;

	/* The semicolon must be there. */
	status = fe_expect_punct(&ctx->lexer, FE_P_SEMICOLON, "the declaration");
	if (status == 0)
		return -1;

	/* Succeeded: the semicolon is taken. */
	return 0;
}

/*
 * Reads typeof ( ... ) or typeof_unqual ( ... ) into the specifiers; 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.3.6p3 (the operand is not an expression
 * that designates a bit-field member), p4 (the type of an operand that is an
 * expression is its own type, with no lvalue, array or function conversion;
 * a type name stands for its own type; the operand is evaluated only when its
 * type is variably modified), p5 (typeof_unqual gives the non-atomic
 * unqualified version of the type, and typeof keeps every qualifier).
 *
 * The current token is the typeof word.  A variably modified operand
 * expression is kept in the specifiers, for the declaration to evaluate.
 */
static int
parse_typeof(
	struct fe_ctx *ctx,
	struct fe_declspec *spec,
	int unqual)
{
	const struct fe_token *token;
	struct fe_expr *expr;
	const struct fe_type *type;
	struct zc_loc loc;
	const char *spelling;
	unsigned long errors_before;
	int from_system;
	int is_type;
	int is_expression;
	int is_variable;
	int status;

	/* Takes the word, which every standard reads in its reserved spellings. */
	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	spelling = token->spelling;
	from_system = token->from_system_header;
	fe_advance(&ctx->lexer);
	fe_extension(ctx, &loc, from_system, FE_EXT_TYPEOF, spelling);

	/* The operand is in parentheses. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "typeof");
	if (status == 0)
		return -1;

	/* The syntax-only mode has no types to take, so the operand is passed over. */
	if (ctx->options->syntax_only != 0) {
		skip_to_close_paren(ctx);
		spec->named = ctx->basic[FE_TY_INT];
		spec->has_type_word = 1;
		return 0;
	}

	/* The operand is a type name when one starts here, and an expression otherwise. */
	expr = NULL;
	is_expression = 0;
	is_type = fe_is_type_name_start(ctx, 0);
	if (is_type != 0) {
		type = parse_type_name(ctx, &expr);
	} else {
		is_expression = 1;
		errors_before = ctx->diag->error_count;
		expr = fe_parse_expression(ctx);
		type = ctx->basic[FE_TY_INT];
		if (expr != NULL) {
			/* The expression is typed, not converted to a value: an array stays an array and a function a function. */
			expr = fe_sema_expr(ctx, expr);
			if (ctx->diag->error_count == errors_before)
				type = expr->type;
		}

		/* A bit-field has no type of its own that a declaration could take. */
		if (expr != NULL &&
		    ctx->diag->error_count == errors_before &&
		    expr->is_bitfield != 0) {
			zc_error(ctx->diag, &expr->loc, "typeof is applied to a bit-field");
			type = ctx->basic[FE_TY_INT];
		}
	}

	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the typeof specifier");
	if (status == 0) {
		skip_to_close_paren(ctx);
		return -1;
	}

	/* An operand of a variably modified type is evaluated, before the declaration that uses the type. */
	if (is_expression != 0 && expr != NULL) {
		is_variable = fe_type_is_variably_modified(type);
		if (is_variable != 0) {
			spec->typeof_expr = expr;
			seal_vla_nodes(type);
		}
	}

	/* A type name passes on the operand of a typeof in its specifiers, which this declaration evaluates. */
	if (is_type != 0 && expr != NULL)
		spec->typeof_expr = expr;

	/* typeof_unqual takes away the qualifiers, and _Atomic. */
	if (unqual != 0)
		type = typeof_unqualified(ctx, type);

	/* Succeeded: the specifier stands for the type. */
	spec->named = type;
	spec->has_type_word = 1;
	return 0;
}

/*
 * Returns the non-atomic unqualified version of type, which for an array is
 * the array of the unqualified version of its element.
 *
 * Procedure referenced: [C23] 6.7.3.6p5 (the result of typeof_unqual is the
 * non-atomic unqualified version of the type), 6.7.4.1 (the qualifiers of
 * an array type are those of its element type, so the element is stripped
 * too), 6.7.3.6 EXAMPLE 2 (animals2_array).
 */
static const struct fe_type *
typeof_unqualified(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *plain;
	const struct fe_type *element;
	const struct fe_type *rebuilt;
	struct fe_type *node;

	/* The plain node has no qualifier and is not atomic. */
	plain = type->unqualified;
	if (plain->kind != FE_TY_ARRAY)
		return plain;

	/* An array takes the qualifiers of its element, so the element is made plain. */
	element = typeof_unqualified(ctx, plain->base);
	if (element == plain->base)
		return plain;

	/* An array of another element is a new array type, of the same length. */
	if (plain->is_vla != 0) {
		rebuilt = fe_type_vla(ctx, element, plain->vla_length);

		/* The new node is the same size, so it keeps the declaration that evaluates it. */
		node = (struct fe_type *)rebuilt;
		node->vla_owner = plain->vla_owner;
		node->vla_borrowed = plain->vla_borrowed;
		node->vla_origin = plain->vla_origin;
		if (node->vla_origin == NULL)
			node->vla_origin = plain;
	} else {
		rebuilt = fe_type_array(ctx, element, plain->array_length, plain->array_complete);
	}

	/* Succeeded: the array of the plain element. */
	return rebuilt;
}

/*
 * Tells whether a declarator is a name alone, with no pointer, array or function part, in any number of parentheses: 1 or 0.
 *
 * Procedure referenced: [C23] 6.7.10p2 (a direct declarator of the form
 * identifier attribute-specifier-sequence, optionally enclosed in balanced
 * pairs of parentheses).
 */
static int
declarator_is_plain(
	const struct fe_declarator *declarator)
{
	const struct fe_declarator *current;

	/* Every declarator inside the parentheses has no derivation of its own. */
	for (current = declarator;
	     current != NULL;
	     current = current->inner) {
		if (current->pointer_count != 0)
			return 0;

		if (current->suffix_count != 0)
			return 0;
	}

	/* Succeeded: a name alone. */
	return 1;
}

/*
 * Tells whether a complete structure or union that the type is made of was
 * defined after loc: 1 or 0.
 *
 * The record of a definition that is written in an initializer has the place
 * of its keyword, which is after the declarator; a record that was declared
 * earlier keeps its earlier place.
 */
static int
type_defines_record_after(
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	const struct fe_type *current;
	const struct zc_loc *place;
	unsigned index;
	int found;

	current = type;

	/* Follows the pointers, arrays and function results down to the type that is named. */
	while (current->kind == FE_TY_POINTER ||
	       current->kind == FE_TY_ARRAY ||
	       current->kind == FE_TY_FUNCTION) {
		/* The parameters of a function type are part of it. */
		if (current->kind == FE_TY_FUNCTION && current->func != NULL) {
			for (index = 0;
			     index < current->func->param_count;
			     index++) {
				found = type_defines_record_after(current->func->params[index].type, loc);
				if (found != 0)
					return 1;
			}
		}

		current = current->base;
	}

	/* Only a structure or union that is complete and placed after the declarator was defined by the initializer. */
	if (current->kind != FE_TY_STRUCT && current->kind != FE_TY_UNION)
		return 0;

	if (current->record->complete == 0)
		return 0;

	place = &current->record->loc;
	if (place->file != loc->file)
		return 0;

	if (place->line > loc->line)
		return 1;

	if (place->line == loc->line && place->column > loc->column)
		return 1;

	/* Declared before the declarator: the initializer only names it. */
	return 0;
}

/*
 * Infers the type of an auto declaration from its initializer, or NULL after a diagnostic.
 *
 * init_expr is the initializer, already typed.  The type is that of the
 * expression after the lvalue conversion (the qualifiers and _Atomic of an
 * object are dropped) and the array-to-pointer or function-to-pointer
 * conversion, qualified by the qualifiers written in the specifiers.
 *
 * Procedure referenced: [C23] 6.7.10p2 (the inferred type of the declared
 * object is the type of the assignment expression after lvalue, array to
 * pointer or function to pointer conversion, additionally qualified by the
 * qualifiers in the declaration specifiers; the declarator is a name alone).
 */
static const struct fe_type *
infer_auto_type(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_declarator *declarator,
	struct fe_expr *init_expr)
{
	const struct fe_type *type;
	int is_plain;

	/* The declarator is a name alone. */
	is_plain = declarator_is_plain(declarator);
	if (is_plain == 0) {
		zc_error(ctx->diag, &declarator->loc, "type inference requires a plain identifier with an initializer");
		return NULL;
	}

	/* An initializer that failed to type has nothing to infer from. */
	if (init_expr == NULL || init_expr->type == NULL)
		return NULL;

	/* The conversions of a value: an array and a function become pointers, and the plain node has no qualifier. */
	type = fe_type_decay(ctx, init_expr->type);
	type = type->unqualified;

	/* A void expression has no value to infer a type for an object from. */
	if (type->kind == FE_TY_VOID) {
		zc_error(ctx->diag, &init_expr->loc, "type inference cannot take the type of a void expression");
		return NULL;
	}

	/* The nodes of a variably modified type are the initializer's: their sizes are only read. */
	if (fe_type_is_variably_modified(type) != 0)
		seal_vla_nodes(type);

	/* The qualifiers of the specifiers are added. */
	if (spec->quals != 0)
		type = fe_type_qualified(ctx, type, spec->quals);

	/* Succeeded: the type of the declared object. */
	return type;
}

/*
 * Makes the initializer of an object whose type was inferred: the one store of value converted to type.
 *
 * The initializer expression is read already, so it cannot go through
 * fe_init_parse, which reads the tokens.  An object of static storage needs a
 * constant.  Returns the initializer, or NULL after a diagnostic.
 */
static struct fe_init *
inferred_init(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	struct fe_expr *value,
	int is_static,
	const struct zc_loc *loc)
{
	struct fe_init *init;
	struct fe_init_item *item;
	struct fe_expr *converted;
	struct fe_const constant;
	unsigned long errors_before;
	int status;

	/* The value is converted as an initialization converts it; it has the type already, apart from the qualifiers. */
	errors_before = ctx->diag->error_count;
	converted = fe_sema_assign_convert(ctx, value, type->unqualified, "initialization");
	if (ctx->diag->error_count != errors_before)
		return NULL;

	/* An object of static storage is initialized by a constant. */
	if (is_static != 0) {
		status = fe_const_eval(ctx, converted, FE_CONST_INITIALIZER, &constant);
		if (status < 0)
			return NULL;

		if (status == 0) {
			zc_error(ctx->diag, loc, "initializer element is not constant");
			return NULL;
		}
	}

	/* The initializer is one store at the start of the object; the arena hands out zeroed bytes, so the offset is 0 already. */
	init = zc_arena_alloc(&ctx->arena, sizeof(*init), 8);
	init->type = type;
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION)
		init->is_aggregate = 1;

	zc_vec_init(&init->strings, sizeof(struct fe_init_string));
	zc_vec_free(&init->strings);

	item = zc_arena_alloc(&ctx->arena, sizeof(*item), 8);
	item->type = type;
	item->value = converted;
	init->items = item;
	init->item_count = 1;

	/* Succeeded: the initializer. */
	return init;
}

/*
 * Reads _BitInt ( constant-expression ) into the specifiers; 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.3.1p1 and p4 (the parentheses hold an
 * integer constant expression, which is the width N).  The range of N
 * depends on the sign, which may be written after _BitInt, so
 * declspec_type judges it.  The current token is the word _BitInt.
 */
static int
parse_bitint_specifier(
	struct fe_ctx *ctx,
	struct fe_declspec *spec)
{
	struct fe_expr *expr;
	uint64_t value;
	int status;
	int known;

	/* Takes the word; it is a type word whatever follows. */
	fe_advance(&ctx->lexer);
	spec->counts[FE_SPEC_BITINT]++;
	spec->has_type_word = 1;

	/* The width is written in parentheses. */
	status = fe_expect_punct(&ctx->lexer, FE_P_LPAREN, "_BitInt");
	if (status == 0) {
		spec->bitint_bad = 1;
		return -1;
	}

	/* The width is an integer constant expression. */
	status = parse_constant_expression(ctx, "_BitInt width", &expr);
	if (status != 0) {
		spec->bitint_bad = 1;
		skip_to_close_paren(ctx);
		return -1;
	}

	known = evaluate_constant(ctx, expr, "_BitInt width", &value);
	if (known < 0) {
		spec->bitint_bad = 1;
		skip_to_close_paren(ctx);
		return -1;
	}

	status = fe_expect_punct(&ctx->lexer, FE_P_RPAREN, "the _BitInt width");
	if (status == 0) {
		spec->bitint_bad = 1;
		skip_to_close_paren(ctx);
		return -1;
	}

	/* The width is kept for declspec_type. */
	spec->bitint_known = known;
	spec->bitint_value = value;

	/* Succeeded: the width is read. */
	return 0;
}

/*
 * Returns the bit-precise type the specifiers name, or int after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.3.1p4 (N is greater than 1 for a signed
 * type and greater than 0 for an unsigned one, and not above
 * BITINT_MAXWIDTH), p2 (signed _BitInt( N) is _BitInt( N)).
 */
static const struct fe_type *
bitint_type(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	int is_unsigned)
{
	const struct fe_type *type;
	uint64_t least;

	/* An operand that was refused has been reported. */
	if (spec->bitint_bad != 0)
		return ctx->basic[FE_TY_INT];

	/* The syntax-only mode does not know N; the widest type stands in for it. */
	if (spec->bitint_known == 0) {
		type = fe_type_bitint(ctx, FE_BITINT_MAXWIDTH, is_unsigned);
		return type;
	}

	/* N has to lie between the least of its sign and the greatest the target supports. */
	least = 2;
	if (is_unsigned != 0)
		least = 1;

	if (spec->bitint_value < least) {
		if (is_unsigned != 0)
			zc_error(ctx->diag, &spec->loc, "the width of an unsigned _BitInt must be at least 1");
		else
			zc_error(ctx->diag, &spec->loc, "the width of a signed _BitInt must be at least 2");

		return ctx->basic[FE_TY_INT];
	}

	if (spec->bitint_value > FE_BITINT_MAXWIDTH) {
		zc_error(ctx->diag, &spec->loc, "the width of a _BitInt must not be more than %u", (unsigned)FE_BITINT_MAXWIDTH);
		return ctx->basic[FE_TY_INT];
	}

	/* Succeeded: the shared type of that width. */
	type = fe_type_bitint(ctx, (unsigned)spec->bitint_value, is_unsigned);
	return type;
}

/*
 * Tells what keeps a type from being the type of a constexpr object: a message, or NULL when nothing does.
 *
 * Procedure referenced: [C23] 6.7.2p5 (an object declared constexpr, or any
 * of its members, even recursively, shall not have an atomic type, a
 * variably modified type, or a type that is volatile or restrict qualified).
 * The qualifiers of an array are those of its element, and a pointer's
 * pointee is not a member, so only the arrays and the members are followed.
 */
static const char *
constexpr_type_problem(
	const struct fe_type *type)
{
	const struct fe_member *member;
	const char *problem;
	unsigned index;
	int is_variable;

	/* A variably modified type is checked as a whole, so a variable length array is found wherever it sits. */
	is_variable = fe_type_is_variably_modified(type);
	if (is_variable != 0)
		return "a variably modified type";

	/* The qualifiers the standard forbids are on the type itself. */
	if ((type->quals & FE_QUAL_ATOMIC) != 0)
		return "an atomic type";

	if ((type->quals & FE_QUAL_VOLATILE) != 0)
		return "a volatile qualified type";

	if ((type->quals & FE_QUAL_RESTRICT) != 0)
		return "a restrict qualified type";

	/* The elements of an array are members of it. */
	if (type->kind == FE_TY_ARRAY) {
		problem = constexpr_type_problem(type->base);
		return problem;
	}

	/* The members of a structure or union are members of it, recursively. */
	if ((type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) && type->record->complete != 0) {
		for (index = 0; index < type->record->member_count; index++) {
			member = &type->record->members[index];
			problem = constexpr_type_problem(member->type);
			if (problem != NULL)
				return problem;
		}
	}

	/* Nothing forbids the type. */
	return NULL;
}

/*
 * Checks the type of a constexpr object and returns it const-qualified, or NULL after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.2p5 (the type of the object and of its
 * members), p16 (a const qualification is added to the type of the object).
 */
static const struct fe_type *
check_constexpr_object(
	struct fe_ctx *ctx,
	const struct fe_declspec *spec,
	const struct fe_type *type,
	const struct zc_loc *loc)
{
	const struct fe_type *qualified;
	const char *problem;

	/* Only an object is declared constexpr: not a function, not a typedef name. */
	if (type->kind == FE_TY_FUNCTION) {
		zc_error(ctx->diag, loc, "a function cannot be declared constexpr");
		return NULL;
	}

	if (spec->storage == FE_SC_TYPEDEF) {
		zc_error(ctx->diag, loc, "a typedef name cannot be declared constexpr");
		return NULL;
	}

	/* The type may not be one the standard forbids for a constexpr object. */
	problem = constexpr_type_problem(type);
	if (problem != NULL) {
		zc_error(ctx->diag, loc, "a constexpr object cannot have %s", problem);
		return NULL;
	}

	/* The object is const, which the qualifier of an array puts on its elements. */
	qualified = fe_type_qualified(ctx, type, FE_QUAL_CONST);

	/* Succeeded: the type of the constexpr object. */
	return qualified;
}

/*
 * Tells whether two definitions of one tag have the same content: 1 or 0.
 *
 * Procedure referenced: [C23] 6.7.3.4p1 (both fulfill the requirements of
 * compatible types, and corresponding members of structures and unions have
 * the same, not merely compatible, types), 6.2.7p1 (members correspond one
 * to one with the same names, in the same order, equivalent alignment
 * specifiers and the same bit-field widths; an unnamed structure or union
 * member is a regular member; enumerations have the same values and
 * compatible fixed underlying types).
 */
static int
same_tag_content(
	struct fe_ctx *ctx,
	const struct fe_record *old_record,
	const struct fe_record *new_record)
{
	const struct fe_member *old_member;
	const struct fe_member *new_member;
	unsigned index;
	int same;

	/* Both are complete records of one kind. */
	if (old_record->kind != new_record->kind)
		return 0;

	if (old_record->complete == 0 || new_record->complete == 0)
		return 0;

	/* An enumeration compares its enumerators. */
	if (old_record->kind == FE_TY_ENUM) {
		same = same_enumeration(old_record, new_record);
		return same;
	}

	/* The members correspond one to one, and the layout they make is the same. */
	if (old_record->member_count != new_record->member_count)
		return 0;

	if (old_record->size != new_record->size)
		return 0;

	if (old_record->align != new_record->align)
		return 0;

	/* Compares the members in the order they are written. */
	for (index = 0; index < old_record->member_count; index++) {
		old_member = &old_record->members[index];
		new_member = &new_record->members[index];

		/* A named member has the same name, an unnamed one has none on either side. */
		if ((old_member->name == NULL) != (new_member->name == NULL))
			return 0;

		if (old_member->name != NULL) {
			same = strcmp(old_member->name, new_member->name);
			if (same != 0)
				return 0;
		}

		/* A bit-field has the same width, and an alignment specifier and packed are on both or neither. */
		if (old_member->is_bitfield != new_member->is_bitfield)
			return 0;

		if (old_member->bit_width != new_member->bit_width)
			return 0;

		if (old_member->forced_align != new_member->forced_align)
			return 0;

		if (old_member->is_packed != new_member->is_packed)
			return 0;

		if (old_member->is_flexible != new_member->is_flexible)
			return 0;

		/* An unnamed structure or union member is compared by its content. */
		if (old_member->is_anonymous != new_member->is_anonymous)
			return 0;

		if (old_member->is_anonymous != 0) {
			if (old_member->type->kind != new_member->type->kind)
				return 0;

			/* The qualifiers are part of the member's type, as of any member's. */
			if (old_member->type->quals != new_member->type->quals)
				return 0;

			same = same_tag_content(ctx, old_member->type->record, new_member->type->record);
			if (same == 0)
				return 0;

			continue;
		}

		/* The member types are the same type, not only compatible ones. */
		same = types_identical(old_member->type, new_member->type);
		if (same == 0)
			return 0;
	}

	/* Succeeded: the two definitions agree. */
	return 1;
}

/*
 * Tells whether two enumerations have the same enumerators and the same fixed underlying type: 1 or 0.
 *
 * The enumerators of a record are kept as members: the name, and the value in offset.
 */
static int
same_enumeration(
	const struct fe_record *old_record,
	const struct fe_record *new_record)
{
	unsigned index;
	int found;

	/* The enumerators correspond one to one. */
	if (old_record->member_count != new_record->member_count)
		return 0;

	/* A fixed underlying type is on both or neither, and the two are the same type. */
	if (old_record->enum_fixed != new_record->enum_fixed)
		return 0;

	if (old_record->enum_underlying != new_record->enum_underlying) {
		if (old_record->enum_underlying == NULL || new_record->enum_underlying == NULL)
			return 0;

		if (old_record->enum_underlying->kind != new_record->enum_underlying->kind)
			return 0;
	}

	/* Every enumerator of the new list is one of the old, with its value, in any order. */
	for (index = 0; index < new_record->member_count; index++) {
		found = enum_has_enumerator(old_record, new_record->members[index].name, new_record->members[index].offset);
		if (found == 0)
			return 0;
	}

	/* Succeeded: the same enumerators. */
	return 1;
}

/*
 * Tells whether two types are the same type: 1 or 0.
 *
 * Two types are the same when they have the same kind, qualifiers and
 * alignment request and are built the same way from the same tags; two
 * arrays of the same element type differ when only one length is known.
 * Types of a second definition and of the first are the same when the tag
 * records the second one names have been replaced by the first's.
 */
static int
types_identical(
	const struct fe_type *left,
	const struct fe_type *right)
{
	const struct fe_func_info *left_info;
	const struct fe_func_info *right_info;
	unsigned index;
	int same;

	/* The same node is the same type. */
	if (left == right)
		return 1;

	if (left->kind != right->kind)
		return 0;

	if (left->quals != right->quals)
		return 0;

	if (left->forced_align != right->forced_align)
		return 0;

	if (left->bit_width != right->bit_width)
		return 0;

	/* Compares by kind. */
	switch (left->kind) {
	case FE_TY_POINTER:
		same = types_identical(left->base, right->base);
		return same;

	case FE_TY_ARRAY:
		/* A variable length array is only the same as itself. */
		if (left->is_vla != 0 || right->is_vla != 0)
			return 0;

		if (left->array_complete != right->array_complete)
			return 0;

		if (left->array_complete != 0 && left->array_length != right->array_length)
			return 0;

		same = types_identical(left->base, right->base);
		return same;

	case FE_TY_FUNCTION:
		same = types_identical(left->base, right->base);
		if (same == 0)
			return 0;

		left_info = left->func;
		right_info = right->func;
		if (left_info == right_info)
			return 1;

		if (left_info == NULL || right_info == NULL)
			return 0;

		if (left_info->prototyped != right_info->prototyped)
			return 0;

		if (left_info->variadic != right_info->variadic)
			return 0;

		if (left_info->old_style != right_info->old_style)
			return 0;

		if (FE_FUNC_IS_MS(left_info) != FE_FUNC_IS_MS(right_info))
			return 0;
		if (FE_FUNC_REGPARM(left_info) != FE_FUNC_REGPARM(right_info))
			return 0;

		if (left_info->param_count != right_info->param_count)
			return 0;

		for (index = 0; index < left_info->param_count; index++) {
			same = types_identical(left_info->params[index].type, right_info->params[index].type);
			if (same == 0)
				return 0;
		}

		return 1;

	case FE_TY_STRUCT:
	case FE_TY_UNION:
	case FE_TY_ENUM:
		/* A tagged type is the same only as the type of its own record. */
		if (left->record == right->record)
			return 1;

		return 0;

	default:
		break;
	}

	/* The same basic kind with the same qualifiers is the same type. */
	return 1;
}
