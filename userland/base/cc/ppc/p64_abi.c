/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The 64-bit PowerPC calling convention, ELF V2, big endian.
 *
 * The arguments form one list of doublewords: the parameter save area.  The
 * first eight doublewords are the homes of r3..r10, so a register argument
 * takes its doublewords from that list even when it travels in a floating
 * point register (the general register of that doubleword is then skipped,
 * not used).  An argument whose doublewords are past the eighth lives in the
 * save area, at eight bytes per doubleword from its start.  The cursor of the
 * layout is therefore two numbers: the next doubleword of the list and the
 * next floating point register.
 *
 * The places this file reports:
 *
 * - The doubleword a value takes is counted from the start of the parameter
 *   save area, which is 32 bytes above the stack pointer of the caller.  A
 *   hidden result pointer is doubleword 0 (in r3), so the first argument
 *   then starts at doubleword 1.
 * - A part of fewer than eight bytes that is a whole scalar, a member of a
 *   complex value or a whole aggregate of fewer than eight bytes sits in the
 *   least-significant bytes of its register or doubleword, which are the
 *   highest addresses in big endian memory.  The last doubleword of a larger
 *   aggregate is the opposite: its bytes fill the doubleword from the most
 *   significant end and the rest is padding.
 * - A complex value is two separate scalar arguments, one doubleword (and one
 *   register) each, so a complex float is eight bytes in memory but two
 *   doublewords in the list.  When part of a complex value is in the save
 *   area, each of its elements is one doubleword there and the value tail is
 *   counted in elements.
 * - For every other value that has a tail in the save area, the tail is the
 *   last psa_size bytes of the value rounded up to a multiple of eight.
 * - When only some members of a homogeneous floating-point aggregate fit in
 *   the floating point registers, the members that fit are passed there and
 *   every doubleword that holds a member that did not fit is passed whole in
 *   the list, even if it holds members that are also in a register.
 *
 * Values referenced: [ELFV2] Revision 1.5, 2.2.3.3 "Optional Save Areas"
 * (the Parameter Save Area and the parameter mapping rules), 2.2.4
 * "Parameter Passing in Registers" (qualified floating-point arguments and
 * homogeneous aggregates), 2.2.4.1 "Parameter Passing Register Selection
 * Algorithm" with the examples of 2.2.4.2 (Figures 2.20 to 2.26), 2.2.5
 * "Variable Argument Lists" and 2.2.6 "Return Values".
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ppc/ppc.h"

/* The bytes of one doubleword, the unit of the parameter list. */
#define P64_DOUBLEWORD_SIZE		8U

/* The hardware number of the first argument register, r3. */
#define P64_FIRST_ARG_GPR		3U

/* How many doublewords of the list are in registers: r3..r10. */
#define P64_ARG_GPR_COUNT		8U

/* The hardware numbers of the first and the last floating point argument register, f1 and f13. */
#define P64_FIRST_ARG_FPR		1U
#define P64_LAST_ARG_FPR		13U

/* The most members a homogeneous floating-point aggregate can have. */
#define P64_HFA_MEMBER_MAX		8U

/* The size of the parameter save area when a call has one, in doublewords: at least the eight register homes. */
#define P64_PSA_MIN_DOUBLEWORDS		8U

/* The largest aggregate that is not homogeneous and is still returned in r3 and r4: two doublewords. */
#define P64_RETURN_PAIR_MAX_SIZE	16U

/* The alignment from which an aggregate starts on an even doubleword; the ABI never asks for more. */
#define P64_QUADWORD_ALIGN		16U

/* The hardware numbers of the registers a result comes back in: r3, r4 and f1. */
#define P64_RETURN_GPR			3U
#define P64_RETURN_GPR_SECOND		4U
#define P64_RETURN_FPR			1U

/* The largest aggregate the layout accepts; beyond it the doubleword counts could overflow. */
#define P64_AGGREGATE_SIZE_LIMIT	((uint64_t)1 << 40)

/*
 * Where the next argument goes: the next doubleword of the parameter list and
 * the hardware number of the next floating point register (one past the last
 * argument register when they are used up).
 */
struct p64_cursor {
	uint64_t doubleword;
	unsigned fpr;
};

static uint64_t p64_doublewords_of(uint64_t size);
static void p64_add_part(struct p64_arg_loc *loc, unsigned reg, int is_fpr, uint64_t value_offset, uint64_t size);
static void p64_add_psa(struct p64_arg_loc *loc, uint64_t first_doubleword, uint64_t count);
static void p64_place_home(struct p64_arg_loc *loc, const struct p64_cursor *cursor, uint64_t value_offset, uint64_t size);
static void p64_place_scalar(struct p64_arg_loc *loc, struct p64_cursor *cursor, uint64_t value_offset, uint64_t size, int uses_fpr, int duplicate);
static void p64_place_doublewords(struct p64_arg_loc *loc, struct p64_cursor *cursor, uint64_t size, uint64_t first, uint64_t count);
static void p64_place_hfa(struct p64_arg_loc *loc, struct p64_cursor *cursor, const struct ir_agg *agg, enum ir_type member_type, unsigned member_count);
static void p64_place_complex(struct p64_arg_loc *loc, struct p64_cursor *cursor, const struct ir_agg *agg, int uses_fpr, int duplicate);
static void p64_place_aggregate(struct p64_arg_loc *loc, struct p64_cursor *cursor, const struct ir_agg *agg, int uses_fpr);
static void p64_place_argument(struct p64_arg_loc *loc, struct p64_cursor *cursor, enum ir_type type, const struct ir_agg *agg, int named, int unprototyped);
static void p64_place_return(struct p64_call_layout *layout, enum ir_type type, const struct ir_agg *agg);

/*
 * Places the arguments and the return value of a call or of a function's parameters.
 *
 * The result comes back where the first named argument would travel, except
 * that an aggregate that does not fit in registers takes a hidden pointer in
 * r3 and the arguments then start at r4.  gpr_used is the number of argument
 * registers the list covers (at most 8), fpr_used the floating point argument
 * registers used.  psa_bytes is the size of the parameter save area a call
 * reserves: 8 times the larger of 8 and the doublewords of the list.  Every
 * call with at least one argument reserves it, which is more than the ABI
 * asks for and is allowed; a call with no argument reserves none.
 *
 * For a variadic function's own parameters, pass only the named parameters:
 * the doublewords they cover, counted from the start of the parameter save
 * area, are gpr_used when psa_bytes is at most 64 and psa_bytes / 8 when it
 * is larger, and the first variadic argument is the next one.
 *
 * A named floating point value of a prototyped call goes to a floating point
 * register; one past the thirteenth, or after the first fixed_count
 * arguments, it goes to the list (a general register or the save area) only.
 * With no prototype it goes to both, and also_in_gpr tells so.  Types are
 * taken as given: a float that the caller must promote to double has
 * already been promoted.
 */
void
p64_layout_call(
	unsigned count,
	const enum ir_type *types,
	const struct ir_agg *const *aggs,
	unsigned fixed_count,
	int unprototyped,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	struct zc_arena *arena,
	struct p64_call_layout *layout)
{
	struct p64_cursor cursor;
	const struct ir_agg *agg;
	unsigned arg_number;
	int named;
	uint64_t doublewords;

	/* Starts from an empty layout. */
	memset(layout, 0, sizeof(*layout));
	layout->arg_count = count;

	/* Gives the arguments their places, in the arena of the caller, which hands out zeroed memory. */
	if (count > 0)
		layout->args = zc_arena_alloc(arena, (size_t)count * sizeof(struct p64_arg_loc), 8);

	/* Decides where the return value comes back. */
	p64_place_return(layout, ret_type, ret_agg);

	/* The first argument register is taken by the hidden pointer of an aggregate result. */
	cursor.doubleword = 0;
	cursor.fpr = P64_FIRST_ARG_FPR;
	if (layout->ret.by_hidden_pointer)
		cursor.doubleword = 1;

	/* Places the arguments from left to right. */
	for (arg_number = 0;
	     arg_number < count;
	     arg_number++) {
		/* Aggregate layouts are optional when the call passes none. */
		agg = NULL;
		if (aggs != NULL)
			agg = aggs[arg_number];

		/* An argument after the fixed ones of a variadic call has no named parameter. */
		named = 0;
		if (arg_number < fixed_count)
			named = 1;

		p64_place_argument(&layout->args[arg_number], &cursor, types[arg_number], agg, named, unprototyped);
	}

	/* The registers the list covers, at most the eight there are. */
	doublewords = cursor.doubleword;
	layout->gpr_used = P64_ARG_GPR_COUNT;
	if (doublewords < P64_ARG_GPR_COUNT)
		layout->gpr_used = (unsigned)doublewords;

	/* The floating point argument registers used. */
	layout->fpr_used = cursor.fpr - P64_FIRST_ARG_FPR;

	/* A call with any argument reserves the save area, at least the eight register homes. */
	if (count > 0) {
		if (doublewords < P64_PSA_MIN_DOUBLEWORDS)
			doublewords = P64_PSA_MIN_DOUBLEWORDS;
		layout->psa_bytes = doublewords * P64_DOUBLEWORD_SIZE;
	}
}

/*
 * Tells whether an aggregate is a homogeneous floating-point aggregate of 1 to 8 members.
 *
 * Every scalar of it is a float or every one is a double, they cover the
 * whole size with no gap, and there are at most eight of them.  A union is
 * homogeneous when its alternatives agree on the type: it counts as many
 * members as its size holds.  A C99 complex value is two members.  The member
 * type and count may be NULL when the caller does not want them.
 */
int
p64_hfa(
	const struct ir_agg *agg,
	enum ir_type *member_type,
	unsigned *member_count)
{
	unsigned char covered[P64_HFA_MEMBER_MAX];
	enum ir_type base_type;
	uint64_t member_size;
	uint64_t members;
	uint64_t slot;
	unsigned leaf_number;

	/* An aggregate with no layout or no leaves cannot be classified. */
	if (agg == NULL)
		return 0;
	if (agg->leaf_count == 0)
		return 0;
	if (agg->leaves == NULL)
		return 0;
	if (agg->size == 0)
		return 0;

	/* The base type is the type of the first scalar, and only float and double qualify. */
	base_type = agg->leaves[0].type;
	if (base_type != IR_F32 && base_type != IR_F64)
		return 0;

	/* The size holds a whole number of members, at most eight. */
	member_size = ir_type_size(base_type);
	if (agg->size % member_size != 0)
		return 0;
	members = agg->size / member_size;
	if (members > P64_HFA_MEMBER_MAX)
		return 0;

	/* Every scalar must be of the base type and lie on a member boundary inside the size. */
	memset(covered, 0, sizeof(covered));
	for (leaf_number = 0;
	     leaf_number < agg->leaf_count;
	     leaf_number++) {
		if (agg->leaves[leaf_number].type != base_type)
			return 0;
		if (agg->leaves[leaf_number].offset % member_size != 0)
			return 0;
		slot = agg->leaves[leaf_number].offset / member_size;
		if (slot >= members)
			return 0;

		/* Two scalars at one place are the alternatives of a union; in a struct they are a malformed layout. */
		if (covered[slot] != 0 && (agg->flags & IR_AGG_UNION) == 0)
			return 0;
		covered[slot] = 1;
	}

	/* A member of the size with no scalar on it is padding, which the ABI does not allow in a homogeneous aggregate. */
	for (slot = 0;
	     slot < members;
	     slot++) {
		if (covered[slot] == 0)
			return 0;
	}

	/* Succeeded: reports the member type and count to the caller that asked. */
	if (member_type != NULL)
		*member_type = base_type;
	if (member_count != NULL)
		*member_count = (unsigned)members;
	return 1;
}

/*
 * Returns the doublewords a value of size bytes takes, rounded up.
 */
static uint64_t
p64_doublewords_of(
	uint64_t size)
{
	/* The size is limited before this is called, so the addition does not wrap. */
	return (size + P64_DOUBLEWORD_SIZE - 1) / P64_DOUBLEWORD_SIZE;
}

/*
 * Records that a piece of the value is in a register.
 */
static void
p64_add_part(
	struct p64_arg_loc *loc,
	unsigned reg,
	int is_fpr,
	uint64_t value_offset,
	uint64_t size)
{
	struct p64_part *part;

	/* A value never has more register pieces than the array holds. */
	if (loc->part_count >= 8)
		zc_internal_error(__FILE__, __LINE__, "too many register parts");

	/* Records the register, where in the value it is cut from and how many bytes. */
	part = &loc->parts[loc->part_count];
	part->reg = reg;
	part->is_fpr = is_fpr;
	part->value_offset = value_offset;
	part->size = (unsigned)size;
	loc->part_count++;
}

/*
 * Records that count doublewords from first_doubleword are in the parameter save area.
 */
static void
p64_add_psa(
	struct p64_arg_loc *loc,
	uint64_t first_doubleword,
	uint64_t count)
{
	/* The first piece in the area sets where the tail starts. */
	if (!loc->in_psa) {
		loc->in_psa = 1;
		loc->psa_offset = first_doubleword * P64_DOUBLEWORD_SIZE;
		loc->psa_size = count * P64_DOUBLEWORD_SIZE;
		return;
	}

	/* The tail of one value is contiguous; anything else is a mistake of this file. */
	if (loc->psa_offset + loc->psa_size != first_doubleword * P64_DOUBLEWORD_SIZE)
		zc_internal_error(__FILE__, __LINE__, "parameter save area tail is not contiguous");
	loc->psa_size += count * P64_DOUBLEWORD_SIZE;
}

/*
 * Records where one doubleword of the list holds a piece of the value: its general register, or the save area.
 */
static void
p64_place_home(
	struct p64_arg_loc *loc,
	const struct p64_cursor *cursor,
	uint64_t value_offset,
	uint64_t size)
{
	/* The first eight doublewords are the registers r3..r10, the rest are in the save area. */
	if (cursor->doubleword < P64_ARG_GPR_COUNT) {
		p64_add_part(loc, P64_FIRST_ARG_GPR + (unsigned)cursor->doubleword, 0, value_offset, size);
		return;
	}
	p64_add_psa(loc, cursor->doubleword, 1);
}

/*
 * Places one scalar, or one element of a complex value, in one doubleword of the list.
 *
 * When uses_fpr is set and a floating point register is left, the value
 * goes there and its doubleword is skipped; duplicate also puts it in that
 * doubleword (a call with no prototype).  Otherwise the value is in its
 * doubleword only.
 */
static void
p64_place_scalar(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	uint64_t value_offset,
	uint64_t size,
	int uses_fpr,
	int duplicate)
{
	/* A floating point value takes the next floating point register when one is left. */
	if (uses_fpr && cursor->fpr <= P64_LAST_ARG_FPR) {
		p64_add_part(loc, cursor->fpr, 1, value_offset, size);
		cursor->fpr++;

		/* With no prototype the callee may read it from its doubleword instead. */
		if (duplicate) {
			p64_place_home(loc, cursor, value_offset, size);
			loc->also_in_gpr = 1;
		}
		cursor->doubleword++;
		return;
	}

	/* Everything else lives in its doubleword. */
	p64_place_home(loc, cursor, value_offset, size);
	cursor->doubleword++;
}

/*
 * Places the doublewords first .. first + count - 1 of a value of size bytes at the cursor.
 *
 * Those that fall on r3..r10 are register parts, the rest are the tail in the save area.
 */
static void
p64_place_doublewords(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	uint64_t size,
	uint64_t first,
	uint64_t count)
{
	uint64_t index;
	uint64_t end;
	uint64_t value_offset;
	uint64_t piece_size;
	uint64_t remaining;

	/* The doublewords that still have a register become parts, the last one cut at the size. */
	end = first + count;
	index = first;
	while (index < end && cursor->doubleword < P64_ARG_GPR_COUNT) {
		value_offset = index * P64_DOUBLEWORD_SIZE;
		piece_size = size - value_offset;
		if (piece_size > P64_DOUBLEWORD_SIZE)
			piece_size = P64_DOUBLEWORD_SIZE;
		p64_add_part(loc, P64_FIRST_ARG_GPR + (unsigned)cursor->doubleword, 0, value_offset, piece_size);
		cursor->doubleword++;
		index++;
	}

	/* The doublewords left are the tail in the parameter save area. */
	remaining = end - index;
	if (remaining > 0) {
		p64_add_psa(loc, cursor->doubleword, remaining);
		cursor->doubleword += remaining;
	}
}

/*
 * Places a homogeneous floating-point aggregate of a prototyped argument.
 *
 * The members that fit go to the next floating point registers.  If all do,
 * their doublewords are skipped.  If some do not, the doublewords wholly in
 * registers are skipped and the others are passed whole in the list.
 */
static void
p64_place_hfa(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	const struct ir_agg *agg,
	enum ir_type member_type,
	unsigned member_count)
{
	uint64_t member_size;
	uint64_t doublewords;
	uint64_t skipped;
	unsigned registers_left;
	unsigned fitting;
	unsigned member_number;

	/* How many members the floating point registers still hold. */
	registers_left = 0;
	if (cursor->fpr <= P64_LAST_ARG_FPR)
		registers_left = P64_LAST_ARG_FPR - cursor->fpr + 1;
	fitting = member_count;
	if (fitting > registers_left)
		fitting = registers_left;

	/* Each member that fits is its own register part. */
	member_size = ir_type_size(member_type);
	for (member_number = 0;
	     member_number < fitting;
	     member_number++)
		p64_add_part(loc, cursor->fpr + member_number, 1, member_number * member_size, member_size);
	cursor->fpr += fitting;

	/* All members fit: the doublewords they would fill are skipped. */
	doublewords = p64_doublewords_of(agg->size);
	if (fitting == member_count) {
		cursor->doubleword += doublewords;
		return;
	}

	/* Some did not fit: the doublewords wholly in registers are skipped and the others are passed whole. */
	skipped = (fitting * member_size) / P64_DOUBLEWORD_SIZE;
	cursor->doubleword += skipped;
	p64_place_doublewords(loc, cursor, agg->size, skipped, doublewords - skipped);
}

/*
 * Places a complex value as two separate scalars.
 */
static void
p64_place_complex(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	const struct ir_agg *agg,
	int uses_fpr,
	int duplicate)
{
	enum ir_type element_type;
	unsigned element_count;
	uint64_t element_size;
	int is_homogeneous;

	/* A complex value is two scalars of one floating point type. */
	is_homogeneous = p64_hfa(agg, &element_type, &element_count);
	if (!is_homogeneous || element_count != 2)
		zc_internal_error(__FILE__, __LINE__, "complex value is not two floating point scalars");

	/* The real part and then the imaginary part, each as an argument of its own. */
	element_size = ir_type_size(element_type);
	p64_place_scalar(loc, cursor, 0, element_size, uses_fpr, duplicate);
	p64_place_scalar(loc, cursor, element_size, element_size, uses_fpr, duplicate);
}

/*
 * Places an aggregate argument.
 *
 * A homogeneous floating-point aggregate of a named argument goes to the
 * floating point registers.  The rest travel as doublewords of the list; one
 * that is aligned to 16 bytes starts on an even doubleword, so the register
 * or save area offset is a multiple of 16.
 */
static void
p64_place_aggregate(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	const struct ir_agg *agg,
	int uses_fpr)
{
	enum ir_type member_type;
	unsigned member_count;
	int is_homogeneous;

	/* An empty aggregate takes no doubleword. */
	if (agg->size == 0)
		return;

	/* A homogeneous aggregate of a named argument is passed member by member in floating point registers. */
	is_homogeneous = p64_hfa(agg, &member_type, &member_count);
	if (is_homogeneous && uses_fpr) {
		p64_place_hfa(loc, cursor, agg, member_type, member_count);
		return;
	}

	/* An aggregate that does not qualify for the floating point registers but wants 16 byte alignment skips an odd doubleword. */
	if (!is_homogeneous && agg->abi_align >= P64_QUADWORD_ALIGN) {
		if ((cursor->doubleword % 2) != 0)
			cursor->doubleword++;
	}

	/* The whole aggregate is the doublewords of the list. */
	p64_place_doublewords(loc, cursor, agg->size, 0, p64_doublewords_of(agg->size));
}

/*
 * Places one argument at the cursor.
 */
static void
p64_place_argument(
	struct p64_arg_loc *loc,
	struct p64_cursor *cursor,
	enum ir_type type,
	const struct ir_agg *agg,
	int named,
	int unprototyped)
{
	int uses_fpr;
	int duplicate;

	/* A floating point value is passed in a floating point register of a named parameter, and of an argument of a call with no prototype. */
	uses_fpr = 0;
	if (named || unprototyped)
		uses_fpr = 1;
	duplicate = unprototyped;

	/* A void argument cannot exist and the extended floating point types have no place on this target. */
	if (type == IR_VOID)
		zc_internal_error(__FILE__, __LINE__, "void argument");
	if (type == IR_F80 || type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "extended float argument");

	/* An aggregate is a complex value, or a homogeneous aggregate, or doublewords. */
	if (type == IR_BLK) {
		if (agg == NULL)
			zc_internal_error(__FILE__, __LINE__, "aggregate without layout");
		if (agg->size > P64_AGGREGATE_SIZE_LIMIT)
			zc_internal_error(__FILE__, __LINE__, "aggregate too large");
		if ((agg->flags & IR_AGG_COMPLEX) != 0)
			p64_place_complex(loc, cursor, agg, uses_fpr, duplicate);
		else
			p64_place_aggregate(loc, cursor, agg, uses_fpr);
		return;
	}

	/* A float or a double may take a floating point register. */
	if (type == IR_F32 || type == IR_F64) {
		p64_place_scalar(loc, cursor, 0, ir_type_size(type), uses_fpr, duplicate);
		return;
	}

	/* An integer or a pointer takes one doubleword, widened by the caller. */
	p64_place_scalar(loc, cursor, 0, ir_type_size(type), 0, 0);
}

/*
 * Decides where a return value comes back and records it in layout.
 */
static void
p64_place_return(
	struct p64_call_layout *layout,
	enum ir_type type,
	const struct ir_agg *agg)
{
	struct p64_arg_loc *ret;
	enum ir_type member_type;
	unsigned member_count;
	unsigned member_number;
	uint64_t member_size;
	uint64_t doublewords;
	uint64_t piece_size;
	int is_homogeneous;

	ret = &layout->ret;

	/* Nothing comes back from a void function. */
	if (type == IR_VOID)
		return;

	/* The extended floating point types have no place on this target. */
	if (type == IR_F80 || type == IR_F128)
		zc_internal_error(__FILE__, __LINE__, "extended float result");

	/* A float or a double comes back in f1. */
	if (type == IR_F32 || type == IR_F64) {
		p64_add_part(ret, P64_RETURN_FPR, 1, 0, ir_type_size(type));
		return;
	}

	/* An integer or a pointer comes back in r3, extended to 64 bits. */
	if (type != IR_BLK) {
		p64_add_part(ret, P64_RETURN_GPR, 0, 0, ir_type_size(type));
		return;
	}

	/* An aggregate needs its layout. */
	if (agg == NULL)
		zc_internal_error(__FILE__, __LINE__, "aggregate result without layout");
	if (agg->size > P64_AGGREGATE_SIZE_LIMIT)
		zc_internal_error(__FILE__, __LINE__, "aggregate too large");

	/* An empty aggregate comes back in no register. */
	if (agg->size == 0)
		return;

	/* A homogeneous aggregate, and a complex value, come back member by member in f1, f2, and so on. */
	is_homogeneous = p64_hfa(agg, &member_type, &member_count);
	if (is_homogeneous) {
		member_size = ir_type_size(member_type);
		for (member_number = 0;
		     member_number < member_count;
		     member_number++)
			p64_add_part(ret, P64_RETURN_FPR + member_number, 1, member_number * member_size, member_size);
		return;
	}

	/* Any other aggregate of up to two doublewords comes back in r3 and r4. */
	if (agg->size <= P64_RETURN_PAIR_MAX_SIZE) {
		doublewords = p64_doublewords_of(agg->size);
		piece_size = agg->size;
		if (piece_size > P64_DOUBLEWORD_SIZE)
			piece_size = P64_DOUBLEWORD_SIZE;
		p64_add_part(ret, P64_RETURN_GPR, 0, 0, piece_size);
		if (doublewords > 1)
			p64_add_part(ret, P64_RETURN_GPR_SECOND, 0, P64_DOUBLEWORD_SIZE, agg->size - P64_DOUBLEWORD_SIZE);
		return;
	}

	/* A larger aggregate is written to a buffer of the caller, whose address is the hidden first argument in r3. */
	ret->by_hidden_pointer = 1;
	p64_add_part(ret, P64_RETURN_GPR, 0, 0, P64_DOUBLEWORD_SIZE);
}
