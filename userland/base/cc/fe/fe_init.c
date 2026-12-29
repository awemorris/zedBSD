/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Initializers (C90 6.5.7): brace elision, string literals for character
 * arrays, unions, bit-fields, the zero rest of an aggregate, and the static
 * data image with pointer relocations.  Designations (C99 6.7.8) choose the
 * element or member an initializer is for.
 *
 * An initializer is flattened into scalar stores in offset order, which
 * serves both the static image and the stores of an automatic object.  A
 * designation that names a subobject again drops the stores written for it
 * before, so the flattened stores never hold two values for one byte, except
 * where a later store of the same size follows an earlier one in list order.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/* How deep initializer lists may nest before the initializer is refused. */
#define INIT_DEPTH_LIMIT 64

/* How many steps one designation may have before it is refused. */
#define DESIGNATOR_LIMIT 32

/*
 * The member of one union of the object that the initializer last wrote:
 * the union is known by its offset in the object and its type, which no
 * other union of the same object shares at the same offset.  depth is how
 * many levels of members down from the object the union is.
 */
struct union_choice {
	uint64_t offset;
	const struct fe_type *type;
	unsigned position;
	int depth;
};

static int init_object(struct fe_ctx *ctx, struct fe_init *init, struct zc_vec *choices, const struct fe_type *type, uint64_t offset, int braced, int is_static, int depth, const struct fe_init_designator *steps, unsigned step_count);
static int init_aggregate_list(struct fe_ctx *ctx, struct fe_init *init, struct zc_vec *choices, const struct fe_type *type, uint64_t offset, int is_static, int depth, int elided, const struct fe_init_designator *given, unsigned given_count);
static int init_scalar(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, const struct fe_member *bitfield, int is_static);
static int init_char_array(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, struct fe_expr *string);
static int is_char_array(struct fe_ctx *ctx, const struct fe_type *type);
static void add_item(struct fe_ctx *ctx, struct fe_init *init, uint64_t offset, const struct fe_type *type, struct fe_expr *value, const struct fe_member *bitfield);
static void sort_items(struct fe_init *init);
static int write_item(struct fe_ctx *ctx, const struct fe_init_item *item, struct ir_data *data);
static int write_address(struct fe_ctx *ctx, const struct fe_const *value, uint64_t offset, struct ir_data *data);
static int init_string(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset);
static int init_scalar_empty(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, int is_static);
static int init_whole_object(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, int is_static);
static int read_pending(struct fe_ctx *ctx, struct fe_init *init);
static int store_pending_whole(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, int is_static);
static int store_value(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, const struct fe_member *bitfield, int is_static, struct fe_expr *expr, const struct zc_loc *loc, int from_system);
static int constant_fits(struct fe_ctx *ctx, const struct fe_type *type, const struct fe_member *bitfield, const struct fe_const *constant);
static enum zc_fp_format float_format_of(struct fe_ctx *ctx, const struct fe_type *type);
static int is_aggregate_type(const struct fe_type *type);
static unsigned next_member(const struct fe_record *record, unsigned from);
static int token_is_punct(struct fe_ctx *ctx, unsigned distance, enum fe_punct punct);
static void warn_empty_braces(struct fe_ctx *ctx);
static int close_braces(struct fe_ctx *ctx);
static int unbraced_error(struct fe_ctx *ctx, const struct zc_loc *loc, const char *message);
static void skip_to_list_end(struct fe_ctx *ctx);
static void skip_initializer_tail(struct fe_ctx *ctx);
static void freeze_strings(struct fe_ctx *ctx, struct fe_init *init);
static int parse_designation(struct fe_ctx *ctx, struct fe_init_designator *steps, unsigned capacity, unsigned *count);
static int init_flexible(struct fe_ctx *ctx, struct fe_init *init, const struct fe_member *member, uint64_t offset, int is_static);
static int starts_designation(struct fe_ctx *ctx, unsigned distance);
static int resolve_designator(struct fe_ctx *ctx, const struct fe_type *type, const struct fe_init_designator *step, int has_bound, uint64_t *index, unsigned *position, int *through);
static void clear_range(struct fe_ctx *ctx, struct fe_init *init, uint64_t offset, uint64_t size);
static uint64_t bitfield_extent(const struct fe_init_item *item);
static void clear_bitfield(struct fe_init *init, uint64_t offset, const struct fe_member *bitfield);
static void choose_union_member(struct fe_ctx *ctx, struct fe_init *init, struct zc_vec *choices, const struct fe_type *type, uint64_t offset, int depth, unsigned position, int designated);
static void forget_choices(struct zc_vec *choices, uint64_t offset, uint64_t size, int depth);
static int constexpr_value_exact(struct fe_ctx *ctx, const struct fe_expr *value_expr, const struct fe_type *target_type);
static int constexpr_value_fits(struct fe_ctx *ctx, const struct fe_expr *value_expr, const struct fe_type *target_type, unsigned bit_width);
static const struct fe_expr *constexpr_source(const struct fe_expr *value_expr);
static unsigned type_bits(struct fe_ctx *ctx, const struct fe_type *type);
static int integer_fits(const struct fe_const *constant, int source_signed, unsigned width, int target_signed);
static int fp_from_int_exact(const struct fe_const *constant, int is_signed, enum zc_fp_format format, struct zc_fp *result);
static int fp_round_exact(struct zc_fp *value, enum zc_fp_format format);
static int check_constexpr_item(struct fe_ctx *ctx, const struct fe_init_item *item, const struct zc_loc *loc);
static int check_constexpr_string(struct fe_ctx *ctx, const struct fe_init *init, const struct fe_init_string *entry, const struct zc_loc *loc);
static const struct fe_type *char_element_at(struct fe_ctx *ctx, const struct fe_type *type, uint64_t offset);
static int named_aggregate_source(const struct fe_expr *expr, const struct fe_init **source, uint64_t *offset);
static int copy_named_aggregate(struct fe_ctx *ctx, struct fe_init *init, const struct fe_type *type, uint64_t offset, const struct fe_expr *expr);

/*
 * Parses an initializer for an object of type and flattens it into scalar stores (C90 6.5.7).
 *
 * An initializer is a braced list, or one expression: a string literal for a
 * character array, an expression of the same structure or union type, or an
 * expression for a scalar.  An array of unknown length is completed from the
 * list (the largest index plus one) or from the string.  On a failure the
 * tokens up to the end of the declarator are skipped, so the caller goes on
 * with the next declarator.  Returns the initializer, or NULL after a
 * diagnostic.
 */
struct fe_init *
fe_init_parse(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	int is_static,
	const struct zc_loc *loc)
{
	struct fe_init *init;
	const struct fe_token *token;
	struct zc_vec choices;
	unsigned long errors_before;
	int is_aggregate;
	int is_brace;
	int is_close;
	int is_char;
	int status;

	ZC_UNUSED_PARAMETER(loc);

	errors_before = ctx->diag->error_count;

	/*
	 * A variable length array cannot be initialized.
	 *
	 * Procedure referenced: [C99] 6.7.8p3 (the type of the entity to be
	 * initialized shall be an array of unknown size or an object type that
	 * is not a variable length array type).
	 */
	if (type->kind == FE_TY_ARRAY && type->is_vla != 0) {
		/*
		 * From C23 the empty initializer is the one initializer such an
		 * array has: it makes no stores, and the code that allocates the
		 * array clears it.
		 *
		 * Procedure referenced: [C23] 6.7.11p4 (an entity of variable length
		 * array type shall not be initialized except by an empty
		 * initializer).
		 */
		is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		is_close = token_is_punct(ctx, 1, FE_P_RBRACE);
		if (ctx->options->standard >= FE_STD_C23 && is_brace != 0 && is_close != 0) {
			fe_advance(&ctx->lexer);
			fe_advance(&ctx->lexer);
			init = zc_arena_alloc(&ctx->arena, sizeof(*init), 8);
			memset(init, 0, sizeof(*init));
			init->type = type;
			init->is_aggregate = 1;
			zc_vec_init(&init->strings, sizeof(struct fe_init_string));
			return init;
		}

		token = fe_peek(&ctx->lexer, 0);
		zc_error(ctx->diag, &token->loc, "a variable length array cannot be initialized");
		skip_initializer_tail(ctx);
		return NULL;
	}

	/* Starts an empty initializer for the object. */
	init = zc_arena_alloc(&ctx->arena, sizeof(*init), 8);
	memset(init, 0, sizeof(*init));
	init->type = type;
	zc_vec_init(&init->strings, sizeof(struct fe_init_string));

	/* The forms of the initializer depend on the type of the object. */
	is_aggregate = is_aggregate_type(type);
	if (is_aggregate != 0)
		init->is_aggregate = 1;

	/* Reads the initializer, remembering the member each union takes while the list is read. */
	zc_vec_init(&choices, sizeof(struct union_choice));
	token = fe_peek(&ctx->lexer, 0);
	is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
	status = 0;
	if (is_brace != 0) {
		status = init_object(ctx, init, &choices, type, 0, 1, is_static, 0, NULL, 0);
	} else if (is_aggregate == 0) {
		status = init_scalar(ctx, init, type, 0, NULL, is_static);
	} else {
		/* An aggregate without braces is a string for a character array or an expression of the structure's own type. */
		is_char = is_char_array(ctx, type);
		if (is_char != 0 && token->kind == FE_T_STRING)
			status = init_string(ctx, init, type, 0);
		else if (type->kind == FE_TY_ARRAY && token->kind == FE_T_STRING)
			status = unbraced_error(ctx, &token->loc, "a string literal initializes only an array of char or of wchar_t");
		else if (type->kind == FE_TY_ARRAY)
			status = unbraced_error(ctx, &token->loc, "an array is initialized by a list in braces");
		else
			status = init_whole_object(ctx, init, type, is_static);
	}

	zc_vec_free(&choices);

	/* An error leaves the rest of the initializer unread; skips to where the declarator goes on. */
	if (status != 0 || ctx->diag->error_count != errors_before)
		skip_initializer_tail(ctx);

	/* Orders the stores by offset and moves the strings into the arena, where the caller can read them for as long as the tree lives. */
	sort_items(init);
	freeze_strings(ctx, init);

	/* Reports a failure. */
	if (status != 0 || ctx->diag->error_count != errors_before)
		return NULL;

	/* Succeeded: the flattened initializer. */
	return init;
}

/*
 * Writes a static object's initial image and pointer relocations into data (C90 6.5.7).
 *
 * The image is the size of the object and starts as zeros, which is what the
 * parts the initializer leaves out hold.  Strings are copied, then every
 * store is written in offset order, a later store winning where two overlap.
 * A pointer is written as a relocation on its 8 bytes of zeros.  Returns 0,
 * or -1 after a diagnostic.
 */
int
fe_init_static(
	struct fe_ctx *ctx,
	const struct fe_init *init,
	struct ir_data *data)
{
	const struct fe_init_string *strings;
	struct zc_loc loc;
	uint64_t size;
	size_t index;
	unsigned long errors_before;
	int failed;
	int status;

	memset(&loc, 0, sizeof(loc));
	errors_before = ctx->diag->error_count;

	/* The image is as long as the object. */
	size = fe_type_size(ctx, init->type, &loc);
	if (ctx->diag->error_count != errors_before)
		return -1;

	zc_buf_reset(&data->bytes);
	zc_buf_zero(&data->bytes, (size_t)size);

	/* Copies the strings into their character arrays. */
	strings = init->strings.items;
	for (index = 0; index < init->strings.count; index++) {
		if (strings[index].offset + strings[index].length > size)
			zc_internal_error(__FILE__, __LINE__, "a string initializer outside its object");

		memcpy(data->bytes.data + strings[index].offset, strings[index].string->bytes, (size_t)strings[index].length);
	}

	/* Writes each store; a failed one has been reported, and the others are still checked. */
	failed = 0;
	for (index = 0; index < init->item_count; index++) {
		status = write_item(ctx, &init->items[index], data);
		if (status != 0)
			failed = 1;
	}

	/* Reports a failure. */
	if (failed != 0)
		return -1;

	/* Succeeded: the image and its relocations. */
	return 0;
}

/*
 * Checks the initializer of a constexpr object.
 *
 * Every store the initializer makes has to be a constant of the kind its
 * type needs, and the value has to be the one the object holds: no integer
 * out of range, no rounding of a floating value.  Every character of a string
 * has to be represented in the element type.  Each store that fails is
 * reported, and the others are still checked.  Returns 0, or -1 after a
 * diagnostic.
 *
 * Procedure referenced: [C23] 6.7.2p5 and p6 (constexpr initializers).
 */
int
fe_init_check_constexpr(
	struct fe_ctx *ctx,
	const struct fe_init *init,
	const struct zc_loc *loc)
{
	const struct fe_init_string *strings;
	unsigned index;
	int failed;
	int status;

	failed = 0;

	/* Checks the value of each store. */
	for (index = 0; index < init->item_count; index++) {
		status = check_constexpr_item(ctx, &init->items[index], loc);
		if (status != 0)
			failed = 1;
	}

	/* Checks the characters of each string the initializer copies. */
	strings = init->strings.items;
	for (index = 0; index < init->strings.count; index++) {
		status = check_constexpr_string(ctx, init, &strings[index], loc);
		if (status != 0)
			failed = 1;
	}

	/* Reports whether every value passed. */
	if (failed != 0)
		return -1;

	/* Succeeded: the initializer is a constexpr initializer. */
	return 0;
}
/*
 * Initializes one object or sub-object of type at offset.
 *
 * braced is 1 when the next token is the opening brace of its own list.  A
 * scalar takes one expression with or without braces; a character array
 * takes a string literal; any other aggregate takes the members that follow,
 * the braces of a sub-aggregate being left out when its list is not braced
 * (C90 6.5.7), in which case it takes as many initializers as it has
 * members and leaves the rest to the aggregate around it.  A structure or
 * union without braces may instead take one expression of a compatible type
 * (C99 6.7.8p13): the expression is read first, and one that is not of
 * such a type is left in init->pending for the first scalar inside.
 *
 * step_count steps of a designation are left to resolve inside the object
 * (C99 6.7.8p6): the initializer after the designation is for a sub-object of
 * this one, and the object is entered as if its braces were left out.
 */
static int
init_object(
	struct fe_ctx *ctx,
	struct fe_init *init,
	struct zc_vec *choices,
	const struct fe_type *type,
	uint64_t offset,
	int braced,
	int is_static,
	int depth,
	const struct fe_init_designator *steps,
	unsigned step_count)
{
	const struct fe_token *token;
	const struct fe_token *second;
	int is_aggregate;
	int is_char;
	int is_scalar;
	int is_designation;
	int is_comma;
	int is_close;
	int is_record;
	int same;
	int status;

	token = fe_peek(&ctx->lexer, 0);

	/* A list that nests deeper than any real initializer is refused before it can exhaust the stack. */
	if (depth > INIT_DEPTH_LIMIT) {
		zc_error(ctx->diag, &token->loc, "initializer is nested too deeply");
		return -1;
	}

	/* A designation that goes on past this object names a part of it, which only an aggregate has. */
	is_aggregate = is_aggregate_type(type);
	if (step_count > 0) {
		if (is_aggregate == 0) {
			zc_error(ctx->diag, &steps[0].loc, "a designator names a part of an object that has no parts");
			return -1;
		}

		status = init_aggregate_list(ctx, init, choices, type, offset, is_static, depth, 1, steps, step_count);
		return status;
	}

	/* A scalar takes one expression, with or without braces. */
	if (is_aggregate == 0) {
		is_scalar = fe_type_is_scalar(type);
		if (is_scalar == 0)
			is_scalar = fe_type_is_complex(type);

		if (is_scalar == 0) {
			zc_error(ctx->diag, &token->loc, "an object of this type cannot be initialized");
			return -1;
		}

		/* A designation inside the braces of a scalar names nothing. */
		if (braced != 0) {
			is_designation = starts_designation(ctx, 1);
			if (is_designation != 0) {
				second = fe_peek(&ctx->lexer, 1);
				zc_error(ctx->diag, &second->loc, "a designator in the initializer of a scalar object");
				return -1;
			}
		}

		status = init_scalar(ctx, init, type, offset, NULL, is_static);
		return status;
	}

	/* A character array can be initialized by a string literal, which may be in braces. */
	is_char = is_char_array(ctx, type);
	if (is_char != 0 && braced == 0 && init->pending == NULL && token->kind == FE_T_STRING) {
		status = init_string(ctx, init, type, offset);
		return status;
	}

	second = fe_peek(&ctx->lexer, 1);
	if (is_char != 0 && braced != 0 && second->kind == FE_T_STRING) {
		fe_advance(&ctx->lexer);
		status = init_string(ctx, init, type, offset);
		if (status != 0)
			return status;

		/* A comma may come before the closing brace, as after any list of initializers (C90 6.5.7). */
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			is_close = token_is_punct(ctx, 1, FE_P_RBRACE);
			if (is_close != 0)
				fe_advance(&ctx->lexer);
		}

		status = close_braces(ctx);
		return status;
	}

	/* A list in braces, or the members of a sub-aggregate whose braces are left out. */
	if (braced != 0) {
		fe_advance(&ctx->lexer);
		warn_empty_braces(ctx);
		status = init_aggregate_list(ctx, init, choices, type, offset, is_static, depth, 0, NULL, 0);
		return status;
	}

	/* A structure or union reads its first initializer; one that starts with a string literal is never a structure and is left to a character array inside. */
	is_record = 0;
	if (type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION)
		is_record = 1;

	if (is_record != 0 && init->pending == NULL && token->kind != FE_T_STRING) {
		status = read_pending(ctx, init);
		if (status != 0)
			return -1;
	}

	/* An expression of a compatible type initializes the whole of it. */
	if (is_record != 0 && init->pending != NULL && init->pending->type != NULL) {
		same = fe_type_compatible_unqualified(init->pending->type, type);
		if (same != 0) {
			status = store_pending_whole(ctx, init, type, offset, is_static);
			return status;
		}
	}

	/* Anything else is for the members, the braces being left out; an expression that went unused was refused there. */
	status = init_aggregate_list(ctx, init, choices, type, offset, is_static, depth, 1, NULL, 0);
	init->pending = NULL;
	return status;
}

/*
 * Initializes the members of an array, a structure or a union from a list.
 *
 * The list is the tokens up to the closing brace of its own braces, which
 * are already read (elided 0) and which this function reads, or the members'
 * share of the enclosing list when the braces were left out (elided 1), where
 * it stops after the last member without reading the comma that follows.
 * A structure takes its members in order, skipping unnamed bit-fields and a
 * flexible array member; a union takes its first named member only; an
 * array of unknown length takes as many elements as there are.
 *
 * A designation (C99 6.7.8) in the list names the member or element the
 * initializer after it is for, and the initializers that follow it go on from
 * the next one (6.7.8p17).  A list whose braces were left out stops at a
 * designation and leaves it to the list around it, which owns the braces
 * (6.7.8p20).  given_count steps of a designation that an enclosing list
 * already read are the designation of the first initializer: the first step
 * is for this list's own member or element, the rest go deeper.  An array of
 * unknown length is as long as the largest index plus one (6.7.8p22).
 */
static int
init_aggregate_list(
	struct fe_ctx *ctx,
	struct fe_init *init,
	struct zc_vec *choices,
	const struct fe_type *type,
	uint64_t offset,
	int is_static,
	int depth,
	int elided,
	const struct fe_init_designator *given,
	unsigned given_count)
{
	struct fe_init_designator own[DESIGNATOR_LIMIT];
	const struct fe_init_designator *steps;
	const struct fe_token *token;
	const struct fe_record *record;
	const struct fe_member *member;
	const struct fe_member *bitfield;
	const struct fe_type *member_type;
	const struct fe_type *completed;
	struct zc_loc loc;
	uint64_t element_size;
	uint64_t member_offset;
	uint64_t index;
	uint64_t high;
	uint64_t size;
	unsigned step_count;
	unsigned position;
	unsigned long line;
	unsigned long column;
	int is_array;
	int is_union;
	int has_bound;
	int has_member;
	int is_brace;
	int is_close;
	int is_comma;
	int is_designation;
	int through;
	int failed;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	is_array = 0;
	is_union = 0;
	has_bound = 0;
	element_size = 0;
	record = NULL;
	position = 0;
	index = 0;
	high = 0;
	failed = 0;
	steps = given;
	step_count = given_count;

	/* Sets up the walk over the elements or the members. */
	if (type->kind == FE_TY_ARRAY) {
		is_array = 1;
		element_size = fe_type_size(ctx, type->base, &loc);
		has_bound = type->array_complete;
	} else {
		record = type->record;
		if (type->kind == FE_TY_UNION)
			is_union = 1;

		position = next_member(record, 0);
	}

	/* Reads the initializers of the members in order. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		if (token->kind == FE_T_EOF)
			break;

		/* An initializer that comes after the list is over, or a designation that names where it goes; one read ahead is neither. */
		if (step_count == 0 && init->pending == NULL) {
			is_close = token_is_punct(ctx, 0, FE_P_RBRACE);
			if (is_close != 0)
				break;

			is_designation = starts_designation(ctx, 0);
			if (is_designation != 0) {
				if (ctx->options->standard == FE_STD_C89) {
					zc_error(ctx->diag, &token->loc, "designated initializers require C99");
					failed = 1;
					skip_to_list_end(ctx);
					break;
				}

				/* The list that owns the braces reads the designation. */
				if (elided != 0)
					break;

				status = parse_designation(ctx, own, DESIGNATOR_LIMIT, &step_count);
				if (status != 0) {
					step_count = 0;
					failed = 1;
					skip_to_list_end(ctx);
					break;
				}

				steps = own;
			}
		}

		/* Another initializer needs another member. */
		has_member = 1;
		if (step_count == 0) {
			if (is_array != 0 && has_bound != 0 && index >= type->array_length)
				has_member = 0;

			if (is_array == 0 && position >= record->member_count)
				has_member = 0;
		}

		if (has_member == 0) {
			/* The one member nothing initializes is a flexible array member, which has its own report. */
			if (is_array == 0 && is_union == 0 && record->has_flexible_member != 0) {
				member = &record->members[record->member_count - 1];
				init_flexible(ctx, init, member, offset + member->offset, is_static);
				failed = 1;
			} else if (depth == 0 && is_array != 0 && has_bound != 0 && type->array_length == 0) {
				zc_warning(ctx->diag, &token->loc, "excess elements in initializer");
			} else {
				zc_error(ctx->diag, &token->loc, "excess elements in initializer");
				failed = 1;
			}

			skip_to_list_end(ctx);
			break;
		}

		/* A designation chooses the element or the member. */
		through = 0;
		if (step_count > 0) {
			status = resolve_designator(ctx, type, &steps[0], has_bound, &index, &position, &through);
			if (status != 0) {
				step_count = 0;
				failed = 1;
				skip_to_list_end(ctx);
				break;
			}
		}

		/* Another member of a union replaces the one that was written there. */
		if (is_union != 0)
			choose_union_member(ctx, init, choices, type, offset, depth, position, step_count > 0);

		/* The member this initializer is for. */
		bitfield = NULL;
		member = NULL;
		if (is_array != 0) {
			member_type = type->base;
			member_offset = offset + index * element_size;
		} else {
			member = &record->members[position];
			member_type = member->type;
			member_offset = offset + member->offset;
			if (member->is_bitfield != 0)
				bitfield = member;
		}

		/* A bit-field is a scalar with a position in its unit; anything else may have braces of its own. */
		token = fe_peek(&ctx->lexer, 0);
		line = token->loc.line;
		column = token->loc.column;
		if (step_count > 0 && through != 0) {
			/* The name is a member of an unnamed structure or union, which takes the designation as it is. */
			status = init_aggregate_list(ctx, init, choices, member_type, member_offset, is_static, depth + 1, 1, steps, step_count);
		} else if (member != NULL && member->is_flexible != 0) {
			status = init_flexible(ctx, init, member, member_offset, is_static);
		} else if (step_count > 1) {
			/* The rest of the designation goes deeper, with the braces of the member left out. */
			status = init_object(ctx, init, choices, member_type, member_offset, 0, is_static, depth + 1, steps + 1, step_count - 1);
		} else if (bitfield != NULL) {
			if (step_count > 0)
				clear_bitfield(init, member_offset, bitfield);

			status = init_scalar(ctx, init, member_type, member_offset, bitfield, is_static);
		} else {
			/* What the designation names is initialized anew, whatever was written for it before (6.7.8p19). */
			if (step_count > 0) {
				size = fe_type_size(ctx, member_type, &loc);
				clear_range(ctx, init, member_offset, size);
				forget_choices(choices, member_offset, size, depth);
			}

			is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
			if (init->pending != NULL)
				is_brace = 0;

			status = init_object(ctx, init, choices, member_type, member_offset, is_brace, is_static, depth + 1, NULL, 0);
		}

		step_count = 0;
		if (status != 0)
			failed = 1;

		/* An initializer that was refused without reading a token would be read again forever. */
		token = fe_peek(&ctx->lexer, 0);
		if (status != 0 && token->loc.line == line && token->loc.column == column) {
			skip_to_list_end(ctx);
			break;
		}

		/* Moves on to the next member, which is the one after the member a designation chose. */
		if (is_array != 0) {
			index++;
			if (index > high)
				high = index;
		} else if (is_union != 0) {
			position = record->member_count;
		} else {
			position = next_member(record, position + 1);
		}

		/* A list of the sub-aggregate's own members ends where its members do. */
		if (elided != 0) {
			if (is_array != 0 && has_bound != 0 && index >= type->array_length)
				break;

			if (is_array == 0 && position >= record->member_count)
				break;
		}

		/* A comma separates the initializers; a comma before the closing brace is only a trailer. */
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			is_close = token_is_punct(ctx, 1, FE_P_RBRACE);
			if (elided != 0 && is_close != 0)
				break;

			/* A designation after the comma is for the list that owns the braces, which reads the comma. */
			is_designation = starts_designation(ctx, 1);
			if (elided != 0 && is_designation != 0)
				break;

			fe_advance(&ctx->lexer);
			continue;
		}

		/* Anything else ends the list; an unbraced list leaves its end to the list around it. */
		is_close = token_is_punct(ctx, 0, FE_P_RBRACE);
		if (elided == 0 && is_close == 0) {
			token = fe_peek(&ctx->lexer, 0);
			zc_error(ctx->diag, &token->loc, "expected ',' or '}' in the initializer list");
			failed = 1;
			skip_to_list_end(ctx);
		}

		break;
	}

	/* An array of unknown length is as long as its list. */
	if (is_array != 0 && has_bound == 0 && failed == 0) {
		if (high == 0) {
			zc_error(ctx->diag, &loc, "an array with no elements in its initializer");
			failed = 1;
		} else if (type == init->type) {
			completed = fe_type_array(ctx, type->base, high, 1);
			init->type = completed;
		}
	}

	/* The braces of a list are closed by the list itself. */
	if (elided == 0) {
		status = close_braces(ctx);
		if (status != 0)
			failed = 1;
	}

	/* Reports a failure. */
	if (failed != 0)
		return -1;

	/* Succeeded: the members are initialized. */
	return 0;
}

/*
 * Finishes the empty initializer of a scalar, whose opening brace is read.
 *
 * A scalar that is a whole object and has automatic storage is given an
 * integer zero converted to its type, since nothing else clears it.  A static
 * object starts as zeros, and a scalar inside an aggregate is cleared with
 * the aggregate, so those need no store.  Returns 0, or -1 after a
 * diagnostic.
 */
static int
init_scalar_empty(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	int is_static)
{
	struct fe_expr *zero;
	const struct fe_token *token;
	struct zc_loc loc;
	int from_system;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;
	from_system = token->from_system_header;

	/* A zero of type int, which every scalar type takes as an initial value. */
	if (is_static == 0 && init->is_aggregate == 0) {
		zero = fe_expr_new(ctx, FE_E_INT, &loc);
		zero->type = ctx->basic[FE_TY_INT];
		zero->int_type = FE_ICT_INT;
		zero->int_value = 0;
		status = store_value(ctx, init, type, offset, NULL, is_static, zero, &loc, from_system);
		if (status != 0)
			return -1;
	}

	/* The closing brace of the empty initializer. */
	status = close_braces(ctx);
	if (status != 0)
		return -1;

	/* Succeeded: the scalar has its initial value. */
	return 0;
}

/*
 * Initializes a scalar (or a bit-field) from one expression, which may be in braces.
 *
 * The expression is typed and converted as an assignment to the type is
 * (6.3.16.1).  A static object needs a constant: an arithmetic constant, an
 * address constant, or a null pointer.
 */
static int
init_scalar(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	const struct fe_member *bitfield,
	int is_static)
{
	const struct fe_token *token;
	struct fe_expr *expr;
	struct zc_loc loc;
	unsigned long errors_before;
	unsigned braces;
	unsigned closed;
	int from_system;
	int is_brace;
	int is_close;
	int is_comma;
	int failed;
	int status;

	/* Any braces around the expression are read; a second pair around the same value is questionable.  An expression read ahead has none. */
	braces = 0;
	while (init->pending == NULL) {
		token = fe_peek(&ctx->lexer, 0);
		is_brace = token_is_punct(ctx, 0, FE_P_LBRACE);
		if (is_brace == 0)
			break;

		if (braces == 1)
			zc_warning(ctx->diag, &token->loc, "braces around scalar initializer");

		fe_advance(&ctx->lexer);
		braces++;
	}

	/*
	 * A pair of braces with nothing in them is the empty initializer, which
	 * gives the scalar the value zero.
	 *
	 * Procedure referenced: [C23] 6.7.11p12 (the initializer for a scalar
	 * shall be a single expression, optionally enclosed in braces, or an
	 * empty initializer), p11 (an object initialized with an empty
	 * initializer is subject to default initialization).
	 */
	is_close = token_is_punct(ctx, 0, FE_P_RBRACE);
	if (braces == 1 && is_close != 0) {
		/* Before C23 it is an extension that -pedantic reports, as for an aggregate. */
		warn_empty_braces(ctx);
		status = init_scalar_empty(ctx, init, type, offset, is_static);
		return status;
	}

	/* Reads the expression and types it, unless an aggregate around the scalar has read it already. */
	errors_before = ctx->diag->error_count;
	if (init->pending != NULL) {
		expr = init->pending;
		loc = init->pending_loc;
		from_system = init->pending_from_system;
		init->pending = NULL;
	} else {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		from_system = token->from_system_header;
		expr = fe_parse_assignment(ctx);
		expr = fe_sema_full_expr(ctx, expr);
	}

	/* Converts it to the type of the object and keeps it as a store. */
	failed = 0;
	if (ctx->diag->error_count != errors_before) {
		failed = 1;
	} else {
		status = store_value(ctx, init, type, offset, bitfield, is_static, expr, &loc, from_system);
		if (status != 0)
			failed = 1;
	}

	/* The closing braces, and a comma that may come before each. */
	for (closed = 0; closed < braces; closed++) {
		is_comma = token_is_punct(ctx, 0, FE_P_COMMA);
		if (is_comma != 0) {
			is_close = token_is_punct(ctx, 1, FE_P_RBRACE);
			if (is_close != 0) {
				fe_advance(&ctx->lexer);
			} else {
				token = fe_peek(&ctx->lexer, 0);
				zc_error(ctx->diag, &token->loc, "excess elements in scalar initializer");
				failed = 1;
				skip_to_list_end(ctx);
			}
		}

		status = close_braces(ctx);
		if (status != 0)
			failed = 1;
	}

	/* Reports a failure. */
	if (failed != 0)
		return -1;

	/* Succeeded: the store is recorded. */
	return 0;
}

/*
 * Initializes a character array from a string literal.
 *
 * The literal's elements go into the array from its start; the terminating
 * zero is dropped when it would not fit, and a literal longer than the array
 * is an error (C90 6.5.7).  An array of unknown length takes its length from
 * the literal, the zero included.  The literal must be of the array's
 * element kind: narrow for the character types, wide for wchar_t.
 */
static int
init_char_array(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	struct fe_expr *string)
{
	struct fe_init_string *entry;
	const struct fe_type *element;
	const struct fe_type *completed;
	struct fe_string *literal;
	struct zc_loc loc;
	uint64_t element_size;
	uint64_t copied;
	int is_narrow_element;
	int matches;
	int is_whole;

	literal = string->string;
	is_whole = 0;
	if (type == init->type)
		is_whole = 1;

	element = type->base;
	loc = string->loc;

	/* The literal must be narrow for a character array, and have the prefix of the element type otherwise (C17 6.7.9p14, p15). */
	is_narrow_element = 0;
	if (element->kind == FE_TY_CHAR || element->kind == FE_TY_SCHAR || element->kind == FE_TY_UCHAR)
		is_narrow_element = 1;

	if (is_narrow_element != 0 && literal->char_kind != FE_CHAR_PLAIN && literal->char_kind != FE_CHAR_UTF8) {
		zc_error(ctx->diag, &loc, "a wide string literal cannot initialize an array of char");
		return -1;
	}

	if (is_narrow_element == 0) {
		matches = 0;
		if (literal->char_kind == FE_CHAR_WIDE)
			matches = fe_type_compatible_unqualified(element, ctx->wchar_type);
		else if (literal->char_kind == FE_CHAR_UTF16)
			matches = fe_type_compatible_unqualified(element, ctx->basic[FE_TY_USHORT]);
		else if (literal->char_kind == FE_CHAR_UTF32)
			matches = fe_type_compatible_unqualified(element, ctx->basic[FE_TY_UINT]);

		if (matches == 0) {
			zc_error(ctx->diag, &loc, "the string literal does not have the prefix of the element type of the array");
			return -1;
		}
	}

	/* How many elements of the literal the array takes. */
	element_size = literal->element_size;
	copied = literal->element_count;
	if (type->array_complete != 0) {
		if (copied - 1 > type->array_length) {
			if (is_whole != 0 && type->array_length == 0) {
				zc_warning(ctx->diag, &loc, "initializer-string for array is too long");
			} else {
				zc_error(ctx->diag, &loc, "initializer-string for array is too long");
				return -1;
			}
		}

		if (copied > type->array_length)
			copied = type->array_length;
	} else if (is_whole != 0) {
		/* An array of unknown length is as long as the literal. */
		completed = fe_type_array(ctx, element, literal->element_count, 1);
		init->type = completed;
	}

	/* Records the literal and how many bytes of it are copied. */
	entry = zc_vec_push(&init->strings);
	entry->offset = offset;
	entry->length = copied * element_size;
	entry->string = literal;

	/* The first string of a whole object that is itself the array is also named in the initializer. */
	if (is_whole != 0 && init->string == NULL) {
		init->string = literal;
		init->string_offset = offset;
	}

	/* Succeeded: the string is recorded. */
	return 0;
}

/* Tells whether type is an array of a character type or of wchar_t, which a string literal can initialize: 1 or 0. */
static int
is_char_array(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	const struct fe_type *element;
	int is_wide;

	/* Only an array has elements. */
	if (type->kind != FE_TY_ARRAY)
		return 0;

	/* The character types take narrow literals. */
	element = type->base;
	if (element->kind == FE_TY_CHAR || element->kind == FE_TY_SCHAR || element->kind == FE_TY_UCHAR)
		return 1;

	/* The type of wchar_t takes wide ones, char16_t and char32_t the u and U ones. */
	is_wide = fe_type_compatible_unqualified(element, ctx->wchar_type);
	if (is_wide != 0)
		return 1;

	if (ctx->options->standard != FE_STD_C89) {
		is_wide = fe_type_compatible_unqualified(element, ctx->basic[FE_TY_USHORT]);
		if (is_wide != 0)
			return 1;

		is_wide = fe_type_compatible_unqualified(element, ctx->basic[FE_TY_UINT]);
		if (is_wide != 0)
			return 1;
	}

	/* Any other element type takes no literal. */
	return 0;
}

/* Appends one scalar store to an initializer. */
static void
add_item(
	struct fe_ctx *ctx,
	struct fe_init *init,
	uint64_t offset,
	const struct fe_type *type,
	struct fe_expr *value,
	const struct fe_member *bitfield)
{
	struct fe_init_item *grown;
	struct fe_init_item *item;
	unsigned capacity;

	/* The array of stores doubles when it is full; its capacity is derived from the count, which starts at 8. */
	capacity = 8;
	while (capacity < init->item_count)
		capacity *= 2;

	if (init->items == NULL || init->item_count == capacity) {
		if (init->items != NULL)
			capacity *= 2;

		grown = zc_arena_alloc(&ctx->arena, capacity * sizeof(*grown), 8);
		if (init->item_count != 0)
			memcpy(grown, init->items, init->item_count * sizeof(*grown));

		init->items = grown;
	}

	/* Fills the new store. */
	item = &init->items[init->item_count];
	memset(item, 0, sizeof(*item));
	item->offset = offset;
	item->type = type;
	item->value = value;
	if (bitfield != NULL) {
		item->bit_offset = bitfield->bit_offset;
		item->bit_width = bitfield->bit_width;
		item->bit_unit = bitfield->bit_unit;
		item->bit_avail = bitfield->bit_avail;
	}

	init->item_count++;
}

/* Sorts an initializer's stores by offset, stably, so that of two stores at one offset the later wins. */
static void
sort_items(
	struct fe_init *init)
{
	struct fe_init_item moving;
	unsigned index;
	unsigned place;

	/* Insertion sort: the stores come nearly in order, so it moves almost nothing. */
	for (index = 1; index < init->item_count; index++) {
		moving = init->items[index];
		place = index;
		while (place > 0 && init->items[place - 1].offset > moving.offset) {
			init->items[place] = init->items[place - 1];
			place--;
		}

		init->items[place] = moving;
	}
}

/*
 * Writes one scalar store into a static image.
 *
 * The value is folded once more, now that it is known to be constant: an
 * integer is written in the object's byte order at its size (a bit-field
 * into the bits of its unit that it owns), a floating value in its format,
 * and an address as a relocation.
 */
static int
write_item(
	struct fe_ctx *ctx,
	const struct fe_init_item *item,
	struct ir_data *data)
{
	struct fe_const constant;
	struct zc_loc loc;
	unsigned char encoded[16];
	const struct fe_type *part;
	enum zc_fp_format format;
	uint64_t size;
	uint64_t part_size;
	uint64_t unit;
	uint64_t mask;
	unsigned pointer_size;
	int big_endian;
	int is_complex;
	int status;
	unsigned low_offset;

	loc = item->value->loc;

	/* Folds the value. */
	status = fe_const_eval(ctx, item->value, FE_CONST_INITIALIZER, &constant);
	if (status != 1) {
		if (status == 0)
			zc_error(ctx->diag, &loc, "initializer element is not constant");

		return -1;
	}

	/* The store lies inside the object; a bit-field changes the storage unit that holds it. */
	size = fe_type_size(ctx, item->type, &loc);
	if (item->bit_width != 0)
		size = bitfield_extent(item);

	big_endian = ctx->target->big_endian;
	if (item->offset + size > data->bytes.length)
		zc_internal_error(__FILE__, __LINE__, "an initializer store outside its object");

	/* Writes the value by what it is. */
	pointer_size = ctx->target->size[ZC_CT_POINTER];
	switch (constant.kind) {
	case FE_CONST_INT:
		if (item->bit_width != 0) {
			/* A bit-field changes only its own bits of the unit that holds it. */
			memset(encoded, 0, sizeof(encoded));
			memcpy(encoded, data->bytes.data + item->offset, (size_t)size);
			unit = zc_get_endian(encoded, item->bit_unit, big_endian);
			mask = ~(uint64_t)0;
			if (item->bit_width < 64)
				mask = ((uint64_t)1 << item->bit_width) - 1;

			unit &= ~(mask << item->bit_offset);
			unit |= (constant.bits & mask) << item->bit_offset;
			zc_put_endian(encoded, unit, item->bit_unit, big_endian);
			memcpy(data->bytes.data + item->offset, encoded, (size_t)size);
		} else if (size == 16) {
			/* A 128-bit integer is its two halves, the low one first on a little-endian target. */
			low_offset = big_endian != 0 ? 8U : 0U;
			zc_put_endian(data->bytes.data + item->offset + low_offset, constant.bits, 8, big_endian);
			zc_put_endian(data->bytes.data + item->offset + 8U - low_offset, constant.bits_high, 8, big_endian);
		} else {
			zc_put_endian(data->bytes.data + item->offset, constant.bits, (unsigned)size, big_endian);
		}

		break;

	case FE_CONST_FLOAT:
		/* A complex object holds its real part and then its imaginary part, each in the format of the part type (C99 6.2.5 paragraph 13). */
		is_complex = fe_type_is_complex(item->type);
		if (is_complex != 0) {
			part = fe_type_complex_part(ctx, item->type);
			format = float_format_of(ctx, part);
			part_size = fe_type_size(ctx, part, &loc);
			zc_fp_encode(&constant.fp, format, encoded);
			memcpy(data->bytes.data + item->offset, encoded, (size_t)part_size);
			if (big_endian != 0)
				zc_bytes_reverse(data->bytes.data + item->offset, (size_t)part_size);

			zc_fp_encode(&constant.imag, format, encoded);
			memcpy(data->bytes.data + item->offset + part_size, encoded, (size_t)part_size);
			if (big_endian != 0)
				zc_bytes_reverse(data->bytes.data + item->offset + part_size, (size_t)part_size);

			break;
		}

		/* The bytes of the format, which the object's size covers. */
		format = float_format_of(ctx, item->type);
		zc_fp_encode(&constant.fp, format, encoded);
		memcpy(data->bytes.data + item->offset, encoded, (size_t)size);
		if (big_endian != 0)
			zc_bytes_reverse(data->bytes.data + item->offset, (size_t)size);
		break;

	case FE_CONST_ADDRESS:
		/* An address needs a whole pointer to live in, and a bit-field cannot hold one. */
		if (size != pointer_size || item->bit_width != 0) {
			zc_error(ctx->diag, &loc, "an address constant does not fit in an object of this type");
			return -1;
		}

		status = write_address(ctx, &constant, item->offset, data);
		if (status != 0)
			return -1;

		break;

	default:
		zc_error(ctx->diag, &loc, "initializer element is not constant");
		return -1;
	}

	/* Succeeded: the store is in the image. */
	return 0;
}

/*
 * Writes an address constant as a pointer relocation.
 *
 * The bytes of the pointer stay zero in the image; the relocation names the
 * object or function, or the string literal's object, and the offset to add.
 * An address with no object is a fixed address, which is written as bytes.
 */
static int
write_address(
	struct fe_ctx *ctx,
	const struct fe_const *value,
	uint64_t offset,
	struct ir_data *data)
{
	uint32_t number;

	/* The object the address is in, found or made in the module. */
	if (value->symbol != NULL) {
		number = fe_irgen_symbol(ctx, value->symbol);
	} else if (value->string != NULL) {
		number = fe_irgen_string(ctx, value->string);
	} else {
		/* No object: the offset is the address. */
		zc_put_endian(data->bytes.data + offset, (uint64_t)value->offset, ctx->target->size[ZC_CT_POINTER], ctx->target->big_endian);
		return 0;
	}

	/* The linker adds the object's address and the offset. */
	ir_data_add_reloc(ctx->module, data, offset, number, value->offset);

	/* Succeeded: the pointer is recorded. */
	return 0;
}

/* Reads a string literal for an array of characters and records it at offset. */
static int
init_string(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset)
{
	struct fe_expr *expr;
	const struct fe_token *token;
	struct zc_loc loc;
	unsigned long errors_before;
	int status;

	token = fe_peek(&ctx->lexer, 0);
	loc = token->loc;

	/* Reads the expression and types it. */
	errors_before = ctx->diag->error_count;
	expr = fe_parse_assignment(ctx);
	expr = fe_sema_full_expr(ctx, expr);
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Only a plain string literal initializes an array; a longer expression that starts with one does not. */
	if (expr->kind != FE_E_STRING) {
		zc_error(ctx->diag, &loc, "an array of characters is initialized by a string literal or by a list in braces");
		return -1;
	}

	/* Copies the literal into the array. */
	status = init_char_array(ctx, init, type, offset, expr);
	if (status != 0)
		return -1;

	/* Succeeded: the string is recorded. */
	return 0;
}

/* Initializes a whole structure or union from one expression of its own type (C90 6.5.7). */
static int
init_whole_object(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	int is_static)
{
	int status;

	/* Reads the expression and types it. */
	status = read_pending(ctx, init);
	if (status != 0)
		return -1;

	/* The object is initialized by it. */
	status = store_pending_whole(ctx, init, type, 0, is_static);
	return status;
}

/* Reads one initializer expression and types it into init->pending: 0, or -1 after a diagnostic. */
static int
read_pending(
	struct fe_ctx *ctx,
	struct fe_init *init)
{
	const struct fe_token *token;
	struct fe_expr *expr;
	unsigned long errors_before;

	token = fe_peek(&ctx->lexer, 0);
	init->pending_loc = token->loc;
	init->pending_from_system = token->from_system_header;

	/* Reads the expression and types it. */
	errors_before = ctx->diag->error_count;
	expr = fe_parse_assignment(ctx);
	expr = fe_sema_full_expr(ctx, expr);
	if (ctx->diag->error_count != errors_before)
		return -1;

	/* Succeeded: the expression waits for the object it is for. */
	init->pending = expr;
	return 0;
}

/* Initializes a whole structure or union at offset from init->pending, which is of its type: 0, or -1 after a diagnostic. */
static int
store_pending_whole(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	int is_static)
{
	struct fe_expr *expr;
	int status;
	int copied;

	expr = init->pending;
	init->pending = NULL;

	/* A structure or union constant is copied store by store, so the new object is as constant as it is. */
	copied = copy_named_aggregate(ctx, init, type, offset, expr);
	if (copied != 0)
		return 0;

	/* The expression has to be of the same structure or union type, which the assignment rules check. */
	status = store_value(ctx, init, type, offset, NULL, is_static, expr, &init->pending_loc, init->pending_from_system);
	if (status != 0)
		return -1;

	/* Succeeded: the object is initialized by one store. */
	return 0;
}

/*
 * Converts expr as an assignment to type does and records it as a store at offset.
 *
 * A static object needs a constant that fits the type; an automatic
 * aggregate's initializer should be constant too, and one that is not is
 * accepted as an extension.
 */
static int
store_value(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	const struct fe_member *bitfield,
	int is_static,
	struct fe_expr *expr,
	const struct zc_loc *loc,
	int from_system)
{
	struct fe_expr *converted;
	struct fe_const constant;
	unsigned long errors_before;
	int is_whole;
	int is_aggregate_object;
	int is_complex;
	int fits;
	int status;

	/* Converts the value to the type of what it initializes (6.3.16.1). */
	errors_before = ctx->diag->error_count;
	converted = fe_sema_assign_convert(ctx, expr, type->unqualified, "initialization");
	if (ctx->diag->error_count != errors_before)
		return -1;

	is_whole = is_aggregate_type(type);
	is_aggregate_object = is_aggregate_type(init->type);

	/* A static object's value must be a constant that fits. */
	if (is_static != 0) {
		status = fe_const_eval(ctx, converted, FE_CONST_INITIALIZER, &constant);
		if (status < 0)
			return -1;

		if (status == 0) {
			zc_error(ctx->diag, loc, "initializer element is not constant");
			return -1;
		}

		is_complex = fe_type_is_complex(type);
		if (is_complex != 0) {
			/* A complex object takes a floating constant, which carries both parts. */
			fits = 0;
			if (constant.kind == FE_CONST_FLOAT)
				fits = 1;
		} else {
			fits = constant_fits(ctx, type, bitfield, &constant);
		}

		if (fits == 0) {
			zc_error(ctx->diag, loc, "initializer element is not a constant that fits the object");
			return -1;
		}
	} else if (is_whole == 0 && is_aggregate_object != 0) {
		/* An automatic aggregate is initialized by constants in C90, and zedBSD's headers need more. */
		status = fe_const_eval(ctx, converted, FE_CONST_INITIALIZER, &constant);
		if (status < 0)
			return -1;

		if (status == 0)
			fe_extension(ctx, loc, from_system, FE_EXT_NONCONST_AGG_INIT, "an initializer of an automatic aggregate that is not constant");
	}

	/* Records the store. */
	add_item(ctx, init, offset, type, converted, bitfield);

	/* Succeeded: the store is recorded. */
	return 0;
}

/* Tells whether a constant can be the initial value of an object of type: 1 or 0. */
static int
constant_fits(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct fe_member *bitfield,
	const struct fe_const *constant)
{
	struct zc_loc loc;
	uint64_t size;
	int is_integer;
	int is_arithmetic;
	int is_floating;

	is_integer = fe_type_is_integer(type);
	is_arithmetic = fe_type_is_arithmetic(type);
	is_floating = 0;
	if (is_arithmetic != 0 && is_integer == 0)
		is_floating = 1;

	/* Folds by what the constant is. */
	switch (constant->kind) {
	case FE_CONST_INT:
		/* An integer, or a fixed address in a pointer; nullptr_t takes the null pointer. */
		if (is_integer != 0 ||
		    type->kind == FE_TY_POINTER ||
		    type->kind == FE_TY_NULLPTR)
			return 1;

		return 0;

	case FE_CONST_FLOAT:
		/* A floating value in a floating object. */
		return is_floating;

	case FE_CONST_ADDRESS:
		/* An address in a pointer, or in an integer as wide as a pointer that is not a bit-field or a _Bool. */
		if (type->kind == FE_TY_POINTER)
			return 1;

		if (is_integer == 0 || bitfield != NULL || type->kind == FE_TY_BOOL)
			return 0;

		memset(&loc, 0, sizeof(loc));
		size = fe_type_size(ctx, type, &loc);
		if (size != ctx->target->size[ZC_CT_POINTER])
			return 0;

		return 1;

	default:
		break;
	}

	/* Nothing else is the value of an object. */
	return 0;
}

/* Returns the floating format of a floating type. */
static enum zc_fp_format
float_format_of(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	/* float and double have one format on every target; long double is the target's. */
	switch (type->kind) {
	case FE_TY_FLOAT:
		return ZC_FP_BINARY32;

	case FE_TY_DOUBLE:
		return ZC_FP_BINARY64;

	case FE_TY_LDOUBLE:
		return ctx->target->long_double_format;

	default:
		break;
	}

	/* Only a floating type has a format. */
	zc_internal_error(__FILE__, __LINE__, "the floating format of a type that is not floating");
	return ZC_FP_BINARY32;
}

/* Tells whether type is an array, a structure or a union: 1 or 0. */
static int
is_aggregate_type(
	const struct fe_type *type)
{
	/* The kinds that hold members or elements. */
	if (type->kind == FE_TY_ARRAY || type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION)
		return 1;

	/* Everything else is one value. */
	return 0;
}

/* Returns the index of the first member of record at or after from that an initializer may name, or the member count. */
static unsigned
next_member(
	const struct fe_record *record,
	unsigned from)
{
	const struct fe_member *member;
	unsigned index;

	/* A flexible array member and an unnamed bit-field take no initializer. */
	for (index = from; index < record->member_count; index++) {
		member = &record->members[index];
		if (member->is_flexible != 0)
			continue;

		if (member->is_bitfield != 0 && member->name == NULL)
			continue;

		return index;
	}

	/* Succeeded: no member is left. */
	return record->member_count;
}

/* Tells whether the token at distance is the punctuator: 1 or 0. */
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

/*
 * Diagnoses an initializer list with nothing in it when the next token closes it.
 *
 * C90 6.5.7 and the standards up to C17 need at least one initializer in
 * the braces; the empty list is a later addition ([C23] 6.7.11), so before
 * C23 it is only reported when -pedantic asks, as an error under
 * -pedantic-errors, and never for a token of a system header.
 */
static void
warn_empty_braces(
	struct fe_ctx *ctx)
{
	const struct fe_token *token;
	int is_close;

	/* Only a list that is closed at once is empty. */
	is_close = token_is_punct(ctx, 0, FE_P_RBRACE);
	if (is_close == 0)
		return;

	/* A system header may write it; the standard's strictness is not asked for otherwise. */
	token = fe_peek(&ctx->lexer, 0);
	if (token->from_system_header != 0)
		return;

	/* C23 has the empty initializer in its grammar. */
	if (ctx->options->standard >= FE_STD_C23)
		return;

	if (ctx->options->pedantic == 0 && ctx->options->pedantic_errors == 0)
		return;

	/* Reports the extension by the level the options ask. */
	if (ctx->options->standard == FE_STD_C89) {
		if (ctx->options->pedantic_errors != 0)
			zc_error(ctx->diag, &token->loc, "ISO C90 does not allow an empty initializer list");
		else
			zc_warning(ctx->diag, &token->loc, "ISO C90 does not allow an empty initializer list");

		return;
	}

	if (ctx->options->pedantic_errors != 0)
		zc_error(ctx->diag, &token->loc, "empty initializer is a C23 feature");
	else
		zc_warning(ctx->diag, &token->loc, "empty initializer is a C23 feature");
}

/* Reads the closing brace of a list: 0, or -1 after a diagnostic. */
static int
close_braces(
	struct fe_ctx *ctx)
{
	int status;

	/* The brace must be there. */
	status = fe_expect_punct(&ctx->lexer, FE_P_RBRACE, "the initializer");
	if (status == 0)
		return -1;

	/* Succeeded: the brace is read. */
	return 0;
}

/* Reports that an aggregate was not initialized by a list; returns -1. */
static int
unbraced_error(
	struct fe_ctx *ctx,
	const struct zc_loc *loc,
	const char *message)
{
	/* Says what the aggregate needs. */
	zc_error(ctx->diag, loc, "%s", message);

	/* The initializer is refused. */
	return -1;
}

/* Skips tokens up to the closing brace of the list being read, which it leaves unread. */
static void
skip_to_list_end(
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

		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN ||
			    token->punct == FE_P_LBRACKET ||
			    token->punct == FE_P_LBRACE)
				depth++;

			if ((token->punct == FE_P_RPAREN || token->punct == FE_P_RBRACKET) && depth > 0)
				depth--;

			/* A closing brace at the outermost level ends the list. */
			if (token->punct == FE_P_RBRACE) {
				if (depth == 0)
					return;

				depth--;
			}

			/* A semicolon at the outermost level ends the declaration, so the list is over. */
			if (token->punct == FE_P_SEMICOLON && depth == 0)
				return;
		}

		fe_advance(&ctx->lexer);
	}
}

/* Skips the rest of an initializer that failed, up to the comma or semicolon that ends its declarator. */
static void
skip_initializer_tail(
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

		if (token->kind == FE_T_PUNCT) {
			if (token->punct == FE_P_LPAREN ||
			    token->punct == FE_P_LBRACKET ||
			    token->punct == FE_P_LBRACE)
				depth++;

			if (token->punct == FE_P_RPAREN || token->punct == FE_P_RBRACKET || token->punct == FE_P_RBRACE) {
				if (depth == 0)
					return;

				depth--;
			}

			/* A comma or a semicolon outside every bracket ends the declarator. */
			if (depth == 0 &&
			    (token->punct == FE_P_COMMA ||
			     token->punct == FE_P_SEMICOLON))
				return;
		}

		fe_advance(&ctx->lexer);
	}
}

/* Moves the strings of an initializer from a vector that has to be freed into the arena, so the tree owns them. */
static void
freeze_strings(
	struct fe_ctx *ctx,
	struct fe_init *init)
{
	struct fe_init_string *copy;
	size_t count;

	/* Nothing to move for an initializer with no string. */
	count = init->strings.count;
	if (count == 0) {
		zc_vec_free(&init->strings);
		return;
	}

	/* Copies the entries into the arena and releases the vector's own storage. */
	copy = zc_arena_alloc(&ctx->arena, count * sizeof(*copy), 8);
	memcpy(copy, init->strings.items, count * sizeof(*copy));
	zc_vec_free(&init->strings);
	init->strings.items = copy;
	init->strings.count = count;
	init->strings.capacity = count;
}

/*
 * Parses a designation of a C99 initializer: one or more steps and the '='.
 *
 * A step is [ constant-expression ] for an element of an array or .
 * identifier for a member of a structure or union; the expression is an
 * integer constant that is not negative.  The steps are stored in steps in
 * order, and *count gets how many.  A designation with more than capacity
 * steps, one with no '=' (the older GNU forms are not read), and one with a
 * step that is not well formed are errors.  Returns 0, or -1 after a
 * diagnostic.
 *
 * Procedure referenced: [C99] 6.7.8 (designation, designator-list,
 * designator).
 */
static int
parse_designation(
	struct fe_ctx *ctx,
	struct fe_init_designator *steps,
	unsigned capacity,
	unsigned *count)
{
	const struct fe_token *token;
	struct fe_init_designator *step;
	struct fe_expr *expr;
	struct zc_loc loc;
	uint64_t index;
	uint64_t size;
	unsigned used;
	int is_bracket;
	int is_dot;
	int is_signed;
	int is_negative;
	int status;

	used = 0;
	*count = 0;

	/* Reads the steps one after another. */
	for (;;) {
		token = fe_peek(&ctx->lexer, 0);
		loc = token->loc;
		is_bracket = token_is_punct(ctx, 0, FE_P_LBRACKET);
		is_dot = token_is_punct(ctx, 0, FE_P_DOT);
		if (is_bracket == 0 && is_dot == 0)
			break;

		if (used >= capacity) {
			zc_error(ctx->diag, &loc, "designator too deep");
			return -1;
		}

		step = &steps[used];
		memset(step, 0, sizeof(*step));
		step->loc = loc;
		fe_advance(&ctx->lexer);

		/* A member is named by an identifier. */
		if (is_dot != 0) {
			token = fe_peek(&ctx->lexer, 0);
			if (token->kind != FE_T_IDENT) {
				zc_error(ctx->diag, &token->loc, "expected a member name after '.' in the designation");
				return -1;
			}

			step->member = token->spelling;
			fe_advance(&ctx->lexer);
			used++;
			continue;
		}

		/* An element is chosen by a constant that is not negative. */
		expr = fe_parse_conditional(ctx);
		expr = fe_sema_full_expr(ctx, expr);
		status = fe_const_int(ctx, expr, "the array designator", &index);
		if (status == 0)
			return -1;

		/* The sign bit of a signed type that is set makes the index negative. */
		is_signed = fe_type_is_signed(ctx, expr->type);
		size = fe_type_size(ctx, expr->type, &loc);
		is_negative = 0;
		if (is_signed != 0 && size >= 1 && size <= 8)
			is_negative = (int)((index >> (size * 8 - 1)) & 1);

		if (is_negative != 0) {
			zc_error(ctx->diag, &loc, "the array designator is negative");
			return -1;
		}

		status = fe_expect_punct(&ctx->lexer, FE_P_RBRACKET, "the array designator");
		if (status == 0)
			return -1;

		step->index = index;
		used++;
	}

	/* The steps are followed by '='. */
	status = fe_expect_punct(&ctx->lexer, FE_P_ASSIGN, "the designation");
	if (status == 0)
		return -1;

	/* Succeeded: the steps. */
	*count = used;
	return 0;
}

/*
 * Reports an initializer for the flexible array member of a structure.
 *
 * A structure with a flexible array member has no storage for its elements
 * when it is declared, so an initializer for it, with or without a
 * designation, is an error; the initializer is read over so the list goes on
 * with what follows it.  Returns -1.
 *
 * Values referenced: [C99] 6.7.2.1p16 (the flexible array member has no
 * storage of its own), 6.7.8p2 (no initializer for an object that is not
 * contained in the entity being initialized).
 */
static int
init_flexible(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_member *member,
	uint64_t offset,
	int is_static)
{
	const struct fe_token *token;

	ZC_UNUSED_PARAMETER(init);
	ZC_UNUSED_PARAMETER(member);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(is_static);

	/* Reports it where the initializer starts. */
	token = fe_peek(&ctx->lexer, 0);
	zc_error(ctx->diag, &token->loc, "initialization of flexible array member is not allowed");

	/* Reads over the initializer, up to the comma or the brace that ends it. */
	skip_initializer_tail(ctx);

	/* The initializer is refused. */
	return -1;
}

/* Tells whether the token at distance begins a designation, which is '[' or '.': 1 or 0. */
static int
starts_designation(
	struct fe_ctx *ctx,
	unsigned distance)
{
	int is_match;

	/* An initializer expression never begins with either punctuator. */
	is_match = token_is_punct(ctx, distance, FE_P_LBRACKET);
	if (is_match != 0)
		return 1;

	is_match = token_is_punct(ctx, distance, FE_P_DOT);
	if (is_match != 0)
		return 1;

	/* Anything else is an initializer. */
	return 0;
}

/*
 * Finds what the first step of a designation names in an array, a structure or a union.
 *
 * An array's step is an index, which must be inside a known length; a
 * structure's or union's step is a member name, found among the members and
 * then among those of the unnamed structures and unions (*through gets 1
 * and *position the unnamed member).  Returns 0 with *index or *position
 * set, or -1 after a diagnostic.
 *
 * Procedure referenced: [C99] 6.7.8p6, p7 (the designator names a member or
 * an element of the current object), 6.7.2.1p13 (members of an unnamed
 * structure or union are members of the containing one).
 */
static int
resolve_designator(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	const struct fe_init_designator *step,
	int has_bound,
	uint64_t *index,
	unsigned *position,
	int *through)
{
	const struct fe_record *record;
	const struct fe_member *member;
	const struct fe_member *found;
	unsigned at;
	int different;

	*through = 0;

	/* An array is indexed. */
	if (type->kind == FE_TY_ARRAY) {
		if (step->member != NULL) {
			zc_error(ctx->diag, &step->loc, "a member designator in the initializer of an array");
			return -1;
		}

		if (has_bound != 0 && step->index >= type->array_length) {
			zc_error(ctx->diag, &step->loc, "array index in initializer exceeds array bounds");
			return -1;
		}

		*index = step->index;
		return 0;
	}

	/* A structure or union is searched by name. */
	if (step->member == NULL) {
		zc_error(ctx->diag, &step->loc, "an array designator in the initializer of a structure or union");
		return -1;
	}

	record = type->record;
	for (at = 0; at < record->member_count; at++) {
		member = &record->members[at];
		if (member->name == NULL)
			continue;

		different = strcmp(member->name, step->member);
		if (different == 0) {
			*position = at;
			return 0;
		}
	}

	/* Then the members of the unnamed structures and unions. */
	for (at = 0; at < record->member_count; at++) {
		member = &record->members[at];
		if (member->is_anonymous == 0 || member->type->record == NULL)
			continue;

		found = fe_record_find_member(member->type->record, step->member, NULL);
		if (found != NULL) {
			*position = at;
			*through = 1;
			return 0;
		}
	}

	/* No member has the name. */
	zc_error(ctx->diag, &step->loc, "no member named '%s' in the initializer", step->member);
	return -1;
}

/*
 * Drops every store and string that lies in part or whole in the bytes offset to offset + size.
 *
 * What a designation names is initialized anew: the initializers written
 * before for it or for a part of it have no effect (6.7.8p19).  A store is
 * measured by its type, or, when it is a bit-field, by the bytes its bits
 * are in: the rest of its unit may hold other members.
 */
static void
clear_range(
	struct fe_ctx *ctx,
	struct fe_init *init,
	uint64_t offset,
	uint64_t size)
{
	struct fe_init_string *strings;
	const struct fe_init_item *item;
	struct zc_loc loc;
	uint64_t end;
	uint64_t first_bit;
	uint64_t item_start;
	uint64_t item_size;
	size_t index;
	size_t kept;

	/* Nothing is covered by an empty range. */
	if (size == 0)
		return;

	memset(&loc, 0, sizeof(loc));
	end = offset + size;

	/* Keeps the stores that lie outside the range, in order. */
	kept = 0;
	for (index = 0; index < init->item_count; index++) {
		item = &init->items[index];
		item_start = item->offset;
		if (item->bit_width != 0) {
			/* The bit offset counts from the low end of the unit's value, which is its last byte on a big-endian target. */
			if (ctx->target->big_endian != 0)
				first_bit = (uint64_t)item->bit_unit * 8 - item->bit_offset - item->bit_width;
			else
				first_bit = item->bit_offset;

			item_start = item->offset + first_bit / 8;
			item_size = (first_bit + item->bit_width - 1) / 8 + 1 - first_bit / 8;
		} else {
			item_size = fe_type_size(ctx, item->type, &loc);
		}

		if (item_start < end && item_start + item_size > offset)
			continue;

		if (kept != index)
			init->items[kept] = init->items[index];

		kept++;
	}

	init->item_count = (unsigned)kept;

	/* The same for the strings of character arrays. */
	strings = init->strings.items;
	kept = 0;
	for (index = 0; index < init->strings.count; index++) {
		if (strings[index].offset < end && strings[index].offset + strings[index].length > offset)
			continue;

		if (kept != index)
			strings[kept] = strings[index];

		kept++;
	}

	zc_vec_truncate(&init->strings, kept);
}

/* Returns the bytes of a bit-field's unit that lie within the object: all of them, or the ones bit_avail counts. */
static uint64_t
bitfield_extent(
	const struct fe_init_item *item)
{
	/* A unit that reaches beyond the object is cut to what is within. */
	if (item->bit_avail != 0)
		return item->bit_avail;

	return item->bit_unit;
}

/* Drops the stores of one bit-field of the unit at offset: the ones written for it before are replaced. */
static void
clear_bitfield(
	struct fe_init *init,
	uint64_t offset,
	const struct fe_member *bitfield)
{
	const struct fe_init_item *item;
	size_t index;
	size_t kept;

	/* Keeps every store but the ones of the same field. */
	kept = 0;
	for (index = 0; index < init->item_count; index++) {
		item = &init->items[index];
		if (item->offset == offset &&
		    item->bit_offset == bitfield->bit_offset &&
		    item->bit_width == bitfield->bit_width)
			continue;

		if (kept != index)
			init->items[kept] = init->items[index];

		kept++;
	}

	init->item_count = (unsigned)kept;
}

/*
 * Records that the union of type at offset, depth levels down, takes the member at position.
 *
 * The stores of the union are dropped when the member differs from the one
 * the initializer last wrote there, or, for a designation, when the union
 * has no member written yet that this list knows of (an earlier store of the
 * whole union).  A designation of the member written last goes on with it, so
 * the subobjects named before stay (C17 6.7.9p19: an initializer overrides
 * only the earlier initializer of the same subobject).
 *
 * Procedure referenced: [C99] 6.7.8p17 and p19, [C17] 6.7.9p17 and p19, and
 * 6.7.2.1p16 (a union holds the value of at most one of its members).
 */
static void
choose_union_member(
	struct fe_ctx *ctx,
	struct fe_init *init,
	struct zc_vec *choices,
	const struct fe_type *type,
	uint64_t offset,
	int depth,
	unsigned position,
	int designated)
{
	struct union_choice *choice;
	struct zc_loc loc;
	uint64_t size;
	size_t index;
	size_t found;

	/* The member the initializer last wrote in this union, if any. */
	found = choices->count;
	for (index = 0; index < choices->count; index++) {
		choice = zc_vec_at(choices, index);
		if (choice->offset == offset && choice->type == type) {
			found = index;
			break;
		}
	}

	/* The same member again keeps what was written for it. */
	if (found < choices->count) {
		choice = zc_vec_at(choices, found);
		if (choice->position == position)
			return;
	}

	/* Another member, or a designation into a union of unknown contents, starts the union anew, with the unions inside it. */
	if (found < choices->count || designated != 0) {
		memset(&loc, 0, sizeof(loc));
		size = fe_type_size(ctx, type, &loc);
		clear_range(ctx, init, offset, size);
		forget_choices(choices, offset, size, depth);
	}

	/* Remembers the member; the union's own record, at its own depth, was kept above. */
	for (index = 0; index < choices->count; index++) {
		choice = zc_vec_at(choices, index);
		if (choice->offset == offset && choice->type == type) {
			choice->position = position;
			return;
		}
	}

	choice = zc_vec_push(choices);
	choice->offset = offset;
	choice->type = type;
	choice->position = position;
	choice->depth = depth;
}

/*
 * Forgets the members remembered for the unions more than depth levels down
 * that lie in the size bytes at offset, whose stores were dropped; the
 * unions around those bytes, at depth or above, keep theirs.
 */
static void
forget_choices(
	struct zc_vec *choices,
	uint64_t offset,
	uint64_t size,
	int depth)
{
	struct union_choice *choice;
	struct union_choice *kept_choice;
	size_t index;
	size_t kept;

	/* Keeps the unions that lie outside the range, in order. */
	kept = 0;
	for (index = 0; index < choices->count; index++) {
		choice = zc_vec_at(choices, index);
		if (choice->depth > depth && choice->offset >= offset && choice->offset < offset + size)
			continue;

		if (kept != index) {
			kept_choice = zc_vec_at(choices, kept);
			*kept_choice = *choice;
		}

		kept++;
	}

	zc_vec_truncate(choices, kept);
}

/*
 * Tells whether a constant keeps its value when converted to target_type: 1 or 0.
 *
 * The value is the one of the expression before the conversion that the
 * initialization added, and it is converted to the type and back: an integer
 * has to be in the range of the type, a floating value has to be one the
 * format holds without rounding, overflow, and a pointer has to be null.  An
 * expression that is not a constant of the kind the type needs does not keep
 * its value either.
 *
 * Procedure referenced: [C23] 6.7.2p5 (the value of any constant expression
 * shall be exactly representable in the target type; no change of value
 * shall be applied), footnote 126.
 */
static int
constexpr_value_exact(
	struct fe_ctx *ctx,
	const struct fe_expr *value_expr,
	const struct fe_type *target_type)
{
	int fits;

	/* A value that is not stored in a bit-field has the whole type to fit. */
	fits = constexpr_value_fits(ctx, value_expr, target_type, 0);

	/* Reports whether the value survives the conversion. */
	return fits;
}

/*
 * Tells whether a constant fits target_type, or the first bit_width bits of it when that is not 0 (a bit-field): 1 or 0.
 */
static int
constexpr_value_fits(
	struct fe_ctx *ctx,
	const struct fe_expr *value_expr,
	const struct fe_type *target_type,
	unsigned bit_width)
{
	const struct fe_expr *source;
	const struct fe_type *part;
	struct fe_const constant;
	struct zc_fp real;
	struct zc_fp imag;
	enum zc_fp_format format;
	unsigned width;
	int is_signed;
	int source_signed;
	int is_integer;
	int is_complex;
	int is_source_complex;
	int is_floating;
	int fits;
	int status;
	int is_zero;

	/* A pointer, or nullptr_t, holds only the null pointer. */
	if (target_type->kind == FE_TY_POINTER || target_type->kind == FE_TY_NULLPTR) {
		status = fe_const_eval(ctx, value_expr, FE_CONST_INITIALIZER, &constant);
		if (status != 1)
			return 0;

		if (constant.kind != FE_CONST_INT)
			return 0;

		is_zero = fe_const_is_zero(&constant);
		if (is_zero == 0)
			return 0;

		/* The null pointer is the one value. */
		return 1;
	}

	source = constexpr_source(value_expr);
	if (source->type == NULL)
		return 0;

	/* An integer object takes an integer constant expression whose value is in its range. */
	is_integer = fe_type_is_integer(target_type);
	if (is_integer != 0) {
		is_integer = fe_type_is_integer(source->type);
		if (is_integer == 0)
			return 0;

		status = fe_const_eval(ctx, source, FE_CONST_INTEGRAL, &constant);
		if (status != 1 || constant.kind != FE_CONST_INT)
			return 0;

		/* The range is the width of the type, or of the bit-field, and its signedness. */
		source_signed = fe_type_is_signed(ctx, source->type);
		if (target_type->kind == FE_TY_BOOL) {
			width = 1;
			is_signed = 0;
		} else if (bit_width != 0) {
			width = bit_width;
			is_signed = fe_type_bitfield_signed(ctx, target_type);
		} else {
			width = type_bits(ctx, target_type);
			is_signed = fe_type_is_signed(ctx, target_type);
		}

		fits = integer_fits(&constant, source_signed, width, is_signed);
		return fits;
	}

	/* Any other object is floating, and takes an integer or a real floating constant, or a complex one when it is complex. */
	is_complex = fe_type_is_complex(target_type);
	is_floating = fe_type_is_arithmetic(target_type);
	if (is_floating == 0 && is_complex == 0)
		return 0;

	is_source_complex = fe_type_is_complex(source->type);
	if (is_complex == 0 && is_source_complex != 0)
		return 0;

	status = fe_const_eval(ctx, source, FE_CONST_ARITHMETIC, &constant);
	if (status != 1)
		return 0;

	/* Both parts of a complex object, and the one part of a real one, are converted to the format of the type. */
	part = target_type;
	if (is_complex != 0)
		part = fe_type_complex_part(ctx, target_type);

	format = float_format_of(ctx, part);
	if (constant.kind == FE_CONST_INT) {
		source_signed = fe_type_is_signed(ctx, source->type);
		status = fp_from_int_exact(&constant, source_signed, format, &real);
		if (status == 0)
			return 0;

		memset(&imag, 0, sizeof(imag));
	} else if (constant.kind == FE_CONST_FLOAT) {
		real = constant.fp;
		imag = constant.imag;
		if (is_source_complex == 0)
			memset(&imag, 0, sizeof(imag));

		status = fp_round_exact(&real, format);
		if (status == 0)
			return 0;

		if (is_complex != 0) {
			status = fp_round_exact(&imag, format);
			if (status == 0)
				return 0;
		}
	} else {
		return 0;
	}

	/* Succeeded: the value is the one the format holds. */
	return 1;
}

/*
 * Returns the expression whose value an initialization converted: the operand of the conversion it added, or the expression itself.
 */
static const struct fe_expr *
constexpr_source(
	const struct fe_expr *value_expr)
{
	/* The conversion the initialization inserted hides the type the value had. */
	if (value_expr->kind == FE_E_CONVERT && value_expr->left != NULL && value_expr->left->type != NULL)
		return value_expr->left;

	/* No conversion was needed. */
	return value_expr;
}

/* Returns the width in bits of an integer type. */
static unsigned
type_bits(
	struct fe_ctx *ctx,
	const struct fe_type *type)
{
	struct zc_loc loc;
	uint64_t size;

	/* The size comes from the target; an integer type always has one. */
	memset(&loc, 0, sizeof(loc));
	size = fe_type_size(ctx, type, &loc);

	/* Succeeded: eight bits to the byte. */
	return (unsigned)(size * 8);
}

/*
 * Tells whether an integer constant is in the range of a type of width bits: 1 or 0.
 *
 * constant holds the value sign- or zero-extended to 128 bits by the
 * signedness of the type it had.
 */
static int
integer_fits(
	const struct fe_const *constant,
	int source_signed,
	unsigned width,
	int target_signed)
{
	struct zc_int128 number;
	struct zc_int128 wrapped;
	int is_negative;
	int top_bit;

	number.low = constant->bits;
	number.high = constant->bits_high;
	top_bit = 0;
	if ((int64_t)number.high < 0)
		top_bit = 1;

	/* A negative value has no place in an unsigned type. */
	is_negative = 0;
	if (source_signed != 0 && top_bit != 0)
		is_negative = 1;

	if (target_signed == 0 && is_negative != 0)
		return 0;

	/* A value of an unsigned 128-bit type above the signed range is not that value in a signed type. */
	if (target_signed != 0 && is_negative == 0 && top_bit != 0)
		return 0;

	/* Truncates and extends again: the value is in range when nothing changed. */
	wrapped = number;
	zc_int128_wrap(&wrapped, width, target_signed);
	if (wrapped.low != number.low || wrapped.high != number.high)
		return 0;

	/* Succeeded: the value is in the range. */
	return 1;
}

/* Tells whether an integer converts to the format with no rounding and no overflow: 1 or 0, with the value in result. */
static int
fp_from_int_exact(
	const struct fe_const *constant,
	int is_signed,
	enum zc_fp_format format,
	struct zc_fp *result)
{
	struct zc_int128 number;
	unsigned status;

	/* Converts the integer, which rounds when the significand is too short. */
	number.low = constant->bits;
	number.high = constant->bits_high;
	status = zc_fp_from_int128(number, is_signed, format, result);
	if ((status & (ZC_FP_INEXACT | ZC_FP_OVERFLOW)) != 0)
		return 0;

	/* Succeeded: the value is exact. */
	return 1;
}

/* Tells whether a floating value rounds to the format with no change of its value: 1 or 0; the value is rounded in place. */
static int
fp_round_exact(
	struct zc_fp *value,
	enum zc_fp_format format)
{
	unsigned status;

	/* Rounds the value, which changes it when the format is narrower or has a smaller range. */
	status = zc_fp_round(value, format);
	if ((status & (ZC_FP_INEXACT | ZC_FP_OVERFLOW)) != 0)
		return 0;

	/* Succeeded: the value is exact. */
	return 1;
}

/*
 * Checks one store of a constexpr initializer: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.2p6 (a pointer is initialized by a null
 * value, an integer by an integer constant expression, a floating or
 * complex object by an arithmetic constant expression).
 */
static int
check_constexpr_item(
	struct fe_ctx *ctx,
	const struct fe_init_item *item,
	const struct zc_loc *loc)
{
	const struct fe_expr *source;
	const struct zc_loc *at;
	struct fe_const constant;
	struct zc_buf text;
	enum fe_const_context context;
	int is_integer;
	int is_arithmetic;
	int is_complex;
	int is_pointer;
	int fits;
	int status;

	/* The diagnostics point at the value, when it has a place. */
	at = loc;
	if (item->value != NULL)
		at = &item->value->loc;

	/* What the constant has to be depends on the type of the object. */
	is_integer = fe_type_is_integer(item->type);
	is_arithmetic = fe_type_is_arithmetic(item->type);
	is_complex = fe_type_is_complex(item->type);

	/* A complex object takes an arithmetic constant expression too. */
	if (is_complex != 0)
		is_arithmetic = 1;

	is_pointer = 0;
	if (item->type->kind == FE_TY_POINTER || item->type->kind == FE_TY_NULLPTR)
		is_pointer = 1;

	if (is_integer != 0 && is_pointer == 0) {
		context = FE_CONST_INTEGRAL;
	} else if (is_arithmetic != 0) {
		context = FE_CONST_ARITHMETIC;
	} else if (is_pointer != 0) {
		context = FE_CONST_INITIALIZER;
	} else {
		/* A structure, a union or an array is initialized by its scalars, so this is a value that is no constant. */
		zc_error(ctx->diag, at, "constexpr initializer is not a constant expression");
		return -1;
	}

	/* The value is folded as the kind of constant the type needs. */
	source = item->value;
	if (is_pointer == 0)
		source = constexpr_source(item->value);

	status = fe_const_eval(ctx, source, context, &constant);
	if (status < 0)
		return -1;

	if (status == 0) {
		zc_error(ctx->diag, at, "constexpr initializer is not a constant expression");
		return -1;
	}

	/* A pointer has to be null, and the other kinds of value have to survive the conversion to the type. */
	if (is_integer != 0 && is_pointer == 0 && item->bit_width != 0)
		fits = constexpr_value_fits(ctx, item->value, item->type, item->bit_width);
	else
		fits = constexpr_value_exact(ctx, item->value, item->type);

	if (fits == 0) {
		zc_buf_init(&text);
		fe_type_print(item->type, &text);
		if (is_pointer != 0)
			zc_error(ctx->diag, at, "constexpr initializer of type '%s' is not a null pointer", (const char *)text.data);
		else
			zc_error(ctx->diag, at, "constexpr initializer changes value when converted to '%s'", (const char *)text.data);

		zc_buf_free(&text);
		return -1;
	}

	/* Succeeded: the value is a constant the object holds exactly. */
	return 0;
}

/*
 * Checks the characters of one string that a constexpr initializer copies: 0, or -1 after a diagnostic.
 *
 * Procedure referenced: [C23] 6.7.2p5 and NOTE 3 (the value of any character
 * in a string literal of the initializer shall be exactly representable in
 * the target type; "\xFF" is -1 where char is signed, so it does not fit an
 * unsigned char).  A narrow string has the type char, or char8_t for u8;
 * its elements are read as signed or unsigned by that type, and they fit
 * an element of the other signedness only when none has its high bit set.
 */
static int
check_constexpr_string(
	struct fe_ctx *ctx,
	const struct fe_init *init,
	const struct fe_init_string *entry,
	const struct zc_loc *loc)
{
	const struct fe_type *element;
	const struct fe_string *literal;
	uint64_t index;
	int source_signed;
	int target_signed;

	/* A wide string is checked by the type of its elements when the initializer is read. */
	literal = entry->string;
	if (literal->element_size != 1)
		return 0;

	/* The element type of the character array that is initialized. */
	element = char_element_at(ctx, init->type, entry->offset);
	if (element == NULL)
		return 0;

	/* Elements of the same signedness always fit. */
	source_signed = fe_type_is_signed(ctx, ctx->basic[FE_TY_CHAR]);
	if (literal->char_kind == FE_CHAR_UTF8 && ctx->options->standard >= FE_STD_C23)
		source_signed = 0;

	target_signed = fe_type_is_signed(ctx, element);
	if (source_signed == target_signed)
		return 0;

	/* An element with its high bit set is negative in the signed type and above its range in the other. */
	for (index = 0; index < entry->length; index++) {
		if (literal->bytes[index] >= 0x80U) {
			zc_error(ctx->diag, loc, "a character of the string is not represented in the element type of the constexpr array");
			return -1;
		}
	}

	/* Succeeded: every character fits. */
	return 0;
}

/*
 * Finds the character type of the array that holds the byte at offset in an object of type: the element type, or NULL.
 */
static const struct fe_type *
char_element_at(
	struct fe_ctx *ctx,
	const struct fe_type *type,
	uint64_t offset)
{
	const struct fe_type *element;
	const struct fe_type *found;
	const struct fe_member *member;
	struct zc_loc loc;
	uint64_t size;
	unsigned index;

	memset(&loc, 0, sizeof(loc));

	/* An array of characters is the one; any other array is entered at the element that holds the byte. */
	if (type->kind == FE_TY_ARRAY) {
		element = type->base;
		if (element->kind == FE_TY_CHAR || element->kind == FE_TY_SCHAR || element->kind == FE_TY_UCHAR)
			return element;

		size = fe_type_size(ctx, element, &loc);
		if (size == 0)
			return NULL;

		found = char_element_at(ctx, element, offset % size);
		return found;
	}

	/* A structure or union is entered at the member that holds the byte. */
	if ((type->kind == FE_TY_STRUCT || type->kind == FE_TY_UNION) && type->record->complete != 0) {
		for (index = 0; index < type->record->member_count; index++) {
			member = &type->record->members[index];
			if (member->is_bitfield != 0)
				continue;

			size = fe_type_size(ctx, member->type, &loc);
			if (offset < member->offset || offset >= member->offset + size)
				continue;

			found = char_element_at(ctx, member->type, offset - member->offset);
			if (found != NULL)
				return found;
		}
	}

	/* No array of characters is there. */
	return NULL;
}

/*
 * Finds the part of a named constant of a structure or union that an expression names: 1 with the initializer and the offset, or 0.
 *
 * Procedure referenced: [C23] 6.6p7 and p13 (a named constant or compound
 * literal constant of structure or union type, and a member access to one).
 */
static int
named_aggregate_source(
	const struct fe_expr *expr,
	const struct fe_init **source,
	uint64_t *offset)
{
	const struct fe_symbol *object;
	uint64_t base;
	int status;

	/* The name of a constexpr object, which is also what names a compound literal with constexpr once it is typed. */
	if (expr->kind == FE_E_IDENT) {
		object = expr->symbol;
		if (object == NULL || object->is_constexpr == 0 || object->constexpr_init == NULL)
			return 0;

		*source = object->constexpr_init;
		*offset = 0;
		return 1;
	}

	/* A member of a constant is a part of it. */
	if (expr->kind != FE_E_MEMBER || expr->left == NULL)
		return 0;

	status = named_aggregate_source(expr->left, source, &base);
	if (status == 0)
		return 0;

	*offset = base + expr->member_offset;

	/* Succeeded: the part. */
	return 1;
}

/*
 * Initializes the object at offset from a structure or union constant by copying the stores that make the constant: 1 when it did, 0 when expr is none.
 *
 * The value of such a constant is known, and so is every store of it; the
 * object that is initialized from it takes the same stores, so that it can be
 * a static image or a named constant itself.
 *
 * Procedure referenced: [C23] 6.7.2 EXAMPLE 1 (the member-wise
 * initialization of B with the constant A is valid), 6.6p9 (a named
 * constant is a constant expression in an initializer).
 */
static int
copy_named_aggregate(
	struct fe_ctx *ctx,
	struct fe_init *init,
	const struct fe_type *type,
	uint64_t offset,
	const struct fe_expr *expr)
{
	const struct fe_init *source;
	const struct fe_init_item *item;
	const struct fe_init_string *strings;
	struct fe_init_string *entry;
	struct zc_loc loc;
	uint64_t base;
	uint64_t size;
	unsigned index;
	int same;
	int found;

	/* Only a structure or union of the same type is copied this way. */
	if (type->kind != FE_TY_STRUCT && type->kind != FE_TY_UNION)
		return 0;

	if (expr->type == NULL)
		return 0;

	same = fe_type_compatible_unqualified(expr->type, type);
	if (same == 0)
		return 0;

	/* The expression has to be a named constant. */
	found = named_aggregate_source(expr, &source, &base);
	if (found == 0)
		return 0;

	memset(&loc, 0, sizeof(loc));
	size = fe_type_size(ctx, type, &loc);

	/* Takes the stores of the part, moved to where the new object starts. */
	for (index = 0; index < source->item_count; index++) {
		item = &source->items[index];
		if (item->offset < base || item->offset >= base + size)
			continue;

		add_item(ctx, init, item->offset - base + offset, item->type, item->value, NULL);
		init->items[init->item_count - 1].bit_offset = item->bit_offset;
		init->items[init->item_count - 1].bit_width = item->bit_width;
		init->items[init->item_count - 1].bit_unit = item->bit_unit;
		init->items[init->item_count - 1].bit_avail = item->bit_avail;
	}

	/* Takes the strings that fill character arrays of the part. */
	strings = source->strings.items;
	for (index = 0; index < source->strings.count; index++) {
		if (strings[index].offset < base || strings[index].offset >= base + size)
			continue;

		entry = zc_vec_push(&init->strings);
		*entry = strings[index];
		entry->offset = strings[index].offset - base + offset;
	}

	/* Succeeded: the object has the stores of the constant. */
	return 1;
}
