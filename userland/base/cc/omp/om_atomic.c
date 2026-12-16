/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The atomic construct.
 *
 * An integer, _Bool, pointer, float or double x is read, written and
 * updated with the atomic instructions of the IR: an update is a
 * read-modify-write when the instruction can do it, else a compare-exchange
 * loop that computes the new value in the operation's type.  The memory
 * order is lowered by the kind of operation.
 */

#include <stddef.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/*
 * The classes of the type of x, as the paths below tell them apart.
 */
enum atomic_class {
	ATOMIC_INT,
	ATOMIC_BOOL,
	ATOMIC_POINTER,
	ATOMIC_FLOAT
};

/* Static functions. */
static enum ir_memory_order atomic_order(enum om_atomic_kind kind, enum ir_memory_order order);
static enum atomic_class atomic_class_of(const struct om_type *type);
static enum ir_type atomic_word_type(enum ir_type type);
static int atomic_is_shift(enum om_op op);
static int atomic_is_float_type(enum ir_type type);
static void atomic_check_kind(const struct om_atomic *a);
static void atomic_check_type(const struct ir_module *m, const struct om_atomic *a);
static void atomic_check_update(const struct om_atomic *a, enum atomic_class class);
static int atomic_uses_rmw(const struct om_atomic *a, enum atomic_class class);
static uint64_t atomic_cut(uint64_t value, enum ir_type type);
static struct ir_operand convert_to_op(struct ir_builder *b, const struct om_atomic *a, ir_vreg value);
static ir_vreg convert_back(struct ir_builder *b, const struct om_atomic *a, ir_vreg result);
static ir_vreg compute(struct ir_builder *b, const struct om_atomic *a, struct ir_operand left, struct ir_operand right);
static ir_vreg emit_read(struct ir_builder *b, const struct om_atomic *a, enum atomic_class class, enum ir_memory_order order);
static void emit_write(struct ir_builder *b, const struct om_atomic *a, enum atomic_class class, enum ir_memory_order order);
static ir_vreg emit_rmw(struct ir_builder *b, const struct om_atomic *a, enum atomic_class class, enum ir_memory_order order);
static ir_vreg emit_loop(struct ir_builder *b, const struct om_atomic *a, enum atomic_class class, enum ir_memory_order order);

/*
 * Emits one atomic operation.
 *
 * Returns the result register of a read or a capture, or 0.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (atomic structured blocks: the
 * forms of read, write, update and capture) and 15.8.4 (printed page 311:
 * the flushes each kind of atomic operation implies).
 */
ir_vreg
om_atomic(
	struct ir_builder *b,
	const struct om_atomic *a)
{
	enum atomic_class class;
	enum ir_memory_order order;

	/* The builder has a block; then the description is checked before anything is emitted. */
	om_builder_ready(b);
	atomic_check_kind(a);
	atomic_check_type(b->module, a);
	class = atomic_class_of(&a->type);
	if (a->kind == OM_ATOMIC_UPDATE || a->kind == OM_ATOMIC_CAPTURE_OLD || a->kind == OM_ATOMIC_CAPTURE_NEW)
		atomic_check_update(a, class);

	/* The memory order is the half this kind of operation takes. */
	order = atomic_order(a->kind, a->order);

	/* A read and a write are one atomic instruction. */
	if (a->kind == OM_ATOMIC_READ)
		return emit_read(b, a, class, order);

	if (a->kind == OM_ATOMIC_WRITE) {
		emit_write(b, a, class, order);
		return 0;
	}

	/* An update and a capture are a read-modify-write or a compare-exchange loop. */
	if (atomic_uses_rmw(a, class))
		return emit_rmw(b, a, class, order);

	return emit_loop(b, a, class, order);
}

/*
 * Begins an atomic operation the front end emits as ordinary code.
 *
 * A seq_cst order gets a fence first; the lock's acquire gives the other
 * orders.
 *
 * Procedure referenced: [OMP52] 15.8.4 (printed page 311: the flushes
 * implied by seq_cst).
 */
void
om_atomic_lock_enter(
	struct ir_builder *b,
	enum ir_memory_order order)
{
	om_builder_ready(b);

	/* A seq_cst atomic operation flushes before it begins. */
	if (order == IR_ORDER_SEQ_CST)
		ir_emit_fence(b, IR_ORDER_SEQ_CST, 0);

	om_rt_call(b, OM_RT_ATOMIC_ENTER, NULL, 0);
}

/*
 * Ends an atomic operation the front end emitted as ordinary code.
 *
 * A seq_cst order gets a fence last; the lock's release gives the other
 * orders.
 *
 * Procedure referenced: [OMP52] 15.8.4 (printed page 311: the flushes
 * implied by seq_cst).
 */
void
om_atomic_lock_exit(
	struct ir_builder *b,
	enum ir_memory_order order)
{
	om_builder_ready(b);
	om_rt_call(b, OM_RT_ATOMIC_EXIT, NULL, 0);

	/* A seq_cst atomic operation flushes after it ends. */
	if (order == IR_ORDER_SEQ_CST)
		ir_emit_fence(b, IR_ORDER_SEQ_CST, 0);
}

/*
 * Returns the order of the instruction for the effective order of the
 * construct.
 *
 * A read takes the acquire half, a write the release half, and an update or
 * a capture both.
 *
 * Procedure referenced: [OMP52] 15.8.4 (printed page 311, lines 28 to 35:
 * the flushes of each memory order and kind of atomic operation).
 */
static enum ir_memory_order
atomic_order(
	enum om_atomic_kind kind,
	enum ir_memory_order order)
{
	/* seq_cst and relaxed are the same for every kind. */
	if (order == IR_ORDER_SEQ_CST)
		return IR_ORDER_SEQ_CST;

	if (order == IR_ORDER_RELAXED)
		return IR_ORDER_RELAXED;

	/* A read keeps the acquire half. */
	if (kind == OM_ATOMIC_READ) {
		if (order == IR_ORDER_ACQ_REL || order == IR_ORDER_ACQUIRE)
			return IR_ORDER_ACQUIRE;

		return IR_ORDER_RELAXED;
	}

	/* A write keeps the release half. */
	if (kind == OM_ATOMIC_WRITE) {
		if (order == IR_ORDER_ACQ_REL || order == IR_ORDER_RELEASE)
			return IR_ORDER_RELEASE;

		return IR_ORDER_RELAXED;
	}

	/* An update or a capture keeps the order as it is. */
	return order;
}

/*
 * Returns the class of the type of x.
 */
static enum atomic_class
atomic_class_of(
	const struct om_type *type)
{
	if ((type->flags & OM_T_POINTER) != 0)
		return ATOMIC_POINTER;

	if ((type->flags & OM_T_BOOL) != 0)
		return ATOMIC_BOOL;

	if (type->ir == IR_F32 || type->ir == IR_F64)
		return ATOMIC_FLOAT;

	return ATOMIC_INT;
}

/*
 * Returns the integer type of the same width that carries x through the
 * atomic instructions: the type itself for an integer, I32 for a float and
 * I64 for a double.
 */
static enum ir_type
atomic_word_type(
	enum ir_type type)
{
	if (type == IR_F32)
		return IR_I32;

	if (type == IR_F64)
		return IR_I64;

	return type;
}

/*
 * Tells whether op is a shift.
 */
static int
atomic_is_shift(
	enum om_op op)
{
	return op == OM_OP_SHL || op == OM_OP_SHR;
}

/*
 * Tells whether type is a floating type of the IR.
 */
static int
atomic_is_float_type(
	enum ir_type type)
{
	return ir_type_is_float(type);
}

/*
 * Checks the kind and the memory order of the description.
 */
static void
atomic_check_kind(
	const struct om_atomic *a)
{
	/* The kind is one of the five. */
	if ((unsigned)a->kind > (unsigned)OM_ATOMIC_CAPTURE_NEW)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic with an unknown kind or memory order");

	/* The memory order is one an atomic construct takes (consume is not). */
	if (a->order != IR_ORDER_RELAXED && a->order != IR_ORDER_ACQUIRE && a->order != IR_ORDER_RELEASE && a->order != IR_ORDER_ACQ_REL && a->order != IR_ORDER_SEQ_CST)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic with an unknown kind or memory order");
}

/*
 * Checks the type of x: an integer, _Bool, pointer, float or double.
 */
static void
atomic_check_type(
	const struct ir_module *m,
	const struct om_atomic *a)
{
	const struct om_type *type;
	enum ir_type ir;

	type = &a->type;
	ir = type->ir;

	/* Only the types the target accesses inline, and no aggregate. */
	if (!ir_type_is_int(ir) && ir != IR_F32 && ir != IR_F64)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic on a type the builder does not take");

	if ((type->flags & OM_T_COMPLEX) != 0 || type->agg != NULL)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic on a type the builder does not take");

	/* A pointer is the target's pointer type with a size to scale by. */
	if ((type->flags & OM_T_POINTER) != 0) {
		if (ir != ir_pointer_type(m) || type->elem_size == 0)
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic on a type the builder does not take");
	}

	/* A _Bool is an integer. */
	if ((type->flags & OM_T_BOOL) != 0 && !ir_type_is_int(ir))
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic on a type the builder does not take");
}

/*
 * Checks the operation and the operation type of an update or a capture.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the binop of an atomic update is
 * one of + * - / & ^ | << >>).
 */
static void
atomic_check_update(
	const struct om_atomic *a,
	enum atomic_class class)
{
	const struct om_type *op_type;
	enum ir_type op_ir;
	unsigned width;
	int narrow_shift;

	op_type = &a->op_type;
	op_ir = op_type->ir;
	width = ir_type_size(a->type.ir);

	/* The operation is one of the nine an atomic update has. */
	if (a->op != OM_OP_ADD && a->op != OM_OP_SUB && a->op != OM_OP_MUL && a->op != OM_OP_DIV && a->op != OM_OP_AND && a->op != OM_OP_OR && a->op != OM_OP_XOR && !atomic_is_shift(a->op))
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

	/* The type the operation is computed in is a scalar number (a complex is the front end's own code). */
	if ((op_type->flags & OM_T_COMPLEX) != 0 || op_type->agg != NULL)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

	if ((op_type->flags & OM_T_POINTER) != 0 && class != ATOMIC_POINTER)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

	if (!ir_type_is_int(op_ir) && !atomic_is_float_type(op_ir))
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

	/* A pointer is added to and subtracted from, with the integer on the right. */
	if (class == ATOMIC_POINTER) {
		if (a->op != OM_OP_ADD && a->op != OM_OP_SUB)
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

		if (a->value_on_left || op_ir != a->type.ir)
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

		return;
	}

	/* A float is computed in a floating type that is not narrower. */
	if (class == ATOMIC_FLOAT) {
		if (!atomic_is_float_type(op_ir) || ir_type_size(op_ir) < width)
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");
	}

	/* The bit operations and the shifts have no floating form. */
	if (atomic_is_float_type(op_ir)) {
		if (a->op == OM_OP_AND || a->op == OM_OP_OR || a->op == OM_OP_XOR || atomic_is_shift(a->op))
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");

		return;
	}

	/*
	 * An integer is computed in an integer type that is not narrower, except
	 * x = value << x and x = value >> x, whose type is the promoted type of
	 * the value on the left (C17 6.5.7).
	 */
	narrow_shift = atomic_is_shift(a->op) && a->value_on_left;
	if (ir_type_size(op_ir) < width && !narrow_shift)
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");
}

/*
 * Tells whether an update or a capture is one read-modify-write
 * instruction.
 *
 * That is an integer x with + - & | ^ and x on the left, computed in an
 * integer type, or a pointer x with + or -.
 */
static int
atomic_uses_rmw(
	const struct om_atomic *a,
	enum atomic_class class)
{
	if (class == ATOMIC_POINTER)
		return 1;

	if (class != ATOMIC_INT)
		return 0;

	if (a->value_on_left)
		return 0;

	if (!ir_type_is_int(a->op_type.ir))
		return 0;

	return a->op == OM_OP_ADD || a->op == OM_OP_SUB || a->op == OM_OP_AND || a->op == OM_OP_OR || a->op == OM_OP_XOR;
}

/*
 * Cuts value to the width of type.
 */
static uint64_t
atomic_cut(
	uint64_t value,
	enum ir_type type)
{
	unsigned size;

	size = ir_type_size(type);
	if (size >= 8)
		return value;

	return value & (((uint64_t)1 << (size * 8)) - 1);
}

/*
 * Converts x, read in its own type, to the type the operation is computed
 * in.
 *
 * Returns the operand to compute with: value itself when the types are the
 * same, else a new register.  An integer is widened by its own signedness
 * (a _Bool is not signed); a shift count of a value on the left, which is
 * in a type narrower than x, is cut to it (a count of the width or more is
 * undefined in C, so the cut loses nothing in a correct program).
 *
 * Values referenced: [C17] 6.3.1.3 and 6.3.1.4 (the conversions between
 * integers and floating types) and 6.5.7 (the type of a shift).
 */
static struct ir_operand
convert_to_op(
	struct ir_builder *b,
	const struct om_atomic *a,
	ir_vreg value)
{
	enum ir_type from;
	enum ir_type to;
	enum ir_op op;

	from = a->type.ir;
	to = a->op_type.ir;

	/* Nothing to do in the same type. */
	if (from == to)
		return ir_opd_vreg(value);

	/* An integer to an integer. */
	if (ir_type_is_int(from) && ir_type_is_int(to)) {
		if (ir_type_size(to) < ir_type_size(from))
			op = IR_TRUNC;
		else if ((a->type.flags & OM_T_SIGNED) != 0)
			op = IR_SEXT;
		else
			op = IR_ZEXT;

		return ir_opd_vreg(ir_emit_convert(b, op, to, from, ir_opd_vreg(value)));
	}

	/* An integer to a floating type. */
	if (ir_type_is_int(from)) {
		if ((a->type.flags & OM_T_SIGNED) != 0)
			op = IR_SITOFP;
		else
			op = IR_UITOFP;

		return ir_opd_vreg(ir_emit_convert(b, op, to, from, ir_opd_vreg(value)));
	}

	/* A floating type to a wider one. */
	return ir_opd_vreg(ir_emit_convert(b, IR_FPEXT, to, from, ir_opd_vreg(value)));
}

/*
 * Converts the result of the operation back to the type of x.
 *
 * Returns the register of the value in x's type.  A _Bool is the result
 * compared with 0; an integer from a floating type is truncated toward 0; an
 * integer from a narrower integer type (the shift above) takes the
 * signedness of the operation's type.
 *
 * Values referenced: [C17] 6.5.16.2 (x op= e is x = x op (e) with x
 * evaluated once), 6.3.1.2 (the conversion to _Bool is != 0), 6.3.1.3 and
 * 6.3.1.4 (the conversions between integers and floating types).
 */
static ir_vreg
convert_back(
	struct ir_builder *b,
	const struct om_atomic *a,
	ir_vreg result)
{
	enum ir_type from;
	enum ir_type to;
	enum ir_op op;
	ir_vreg flag;
	ir_vreg zero;

	from = a->op_type.ir;
	to = a->type.ir;

	/* A _Bool is 1 when the result is not 0, then the I32 flag is made the width of x. */
	if ((a->type.flags & OM_T_BOOL) != 0) {
		if (ir_type_is_int(from)) {
			flag = ir_emit_compare(b, IR_ICMP, IR_NE, from, ir_opd_vreg(result), ir_opd_imm(0));
		} else {
			zero = ir_emit_const(b, from, 0, 0);
			flag = ir_emit_compare(b, IR_FCMP, IR_FNE, from, ir_opd_vreg(result), ir_opd_vreg(zero));
		}

		if (to == IR_I64)
			return ir_emit_convert(b, IR_ZEXT, to, IR_I32, ir_opd_vreg(flag));

		if (to == IR_I32)
			return flag;

		return ir_emit_convert(b, IR_TRUNC, to, IR_I32, ir_opd_vreg(flag));
	}

	/* The same type needs nothing. */
	if (from == to)
		return result;

	/* A floating type back to a narrower one. */
	if (atomic_is_float_type(to))
		return ir_emit_convert(b, IR_FPTRUNC, to, from, ir_opd_vreg(result));

	/* A floating type to an integer. */
	if (atomic_is_float_type(from)) {
		if ((a->type.flags & OM_T_SIGNED) != 0)
			op = IR_FPTOSI;
		else
			op = IR_FPTOUI;

		return ir_emit_convert(b, op, to, from, ir_opd_vreg(result));
	}

	/* An integer to a narrower one cuts, to a wider one extends by the signedness of the operation's type. */
	if (ir_type_size(from) > ir_type_size(to))
		op = IR_TRUNC;
	else if ((a->op_type.flags & OM_T_SIGNED) != 0)
		op = IR_SEXT;
	else
		op = IR_ZEXT;

	return ir_emit_convert(b, op, to, from, ir_opd_vreg(result));
}

/*
 * Emits the operation on two operands of the operation's type.
 *
 * Returns the result register, in the operation's type.  Division and the
 * right shift take the signedness of the operation's type.
 */
static ir_vreg
compute(
	struct ir_builder *b,
	const struct om_atomic *a,
	struct ir_operand left,
	struct ir_operand right)
{
	enum ir_type type;
	enum ir_op op;
	int is_signed;

	type = a->op_type.ir;
	is_signed = (a->op_type.flags & OM_T_SIGNED) != 0;

	/* A floating type has four operations. */
	if (atomic_is_float_type(type)) {
		switch (a->op) {
		case OM_OP_ADD:
			op = IR_FADD;
			break;
		case OM_OP_SUB:
			op = IR_FSUB;
			break;
		case OM_OP_MUL:
			op = IR_FMUL;
			break;
		case OM_OP_DIV:
			op = IR_FDIV;
			break;
		default:
			zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");
			return 0;
		}

		return ir_emit_binary(b, op, type, left, right);
	}

	/* An integer has nine. */
	switch (a->op) {
	case OM_OP_ADD:
		op = IR_ADD;
		break;
	case OM_OP_SUB:
		op = IR_SUB;
		break;
	case OM_OP_MUL:
		op = IR_MUL;
		break;
	case OM_OP_DIV:
		op = is_signed ? IR_SDIV : IR_UDIV;
		break;
	case OM_OP_AND:
		op = IR_AND;
		break;
	case OM_OP_OR:
		op = IR_OR;
		break;
	case OM_OP_XOR:
		op = IR_XOR;
		break;
	case OM_OP_SHL:
		op = IR_SHL;
		break;
	case OM_OP_SHR:
		op = is_signed ? IR_ASHR : IR_LSHR;
		break;
	default:
		zc_internal_error(__FILE__, __LINE__, "OpenMP atomic operation does not suit its types");
		return 0;
	}

	return ir_emit_binary(b, op, type, left, right);
}

/*
 * Emits an atomic read.
 *
 * Returns the register of the value in x's type.  A float is read as the
 * integer of its width and moved through a slot to the floating type.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the read form v = x).
 */
static ir_vreg
emit_read(
	struct ir_builder *b,
	const struct om_atomic *a,
	enum atomic_class class,
	enum ir_memory_order order)
{
	enum ir_type word;
	unsigned width;
	uint32_t slot;
	ir_vreg bits;
	ir_vreg address;

	/* An integer, _Bool or pointer is one atomic load. */
	if (class != ATOMIC_FLOAT)
		return ir_emit_atomic_load(b, a->type.ir, a->x, order);

	/* A float is loaded as the integer of its width. */
	word = atomic_word_type(a->type.ir);
	width = ir_type_size(a->type.ir);
	bits = ir_emit_atomic_load(b, word, a->x, order);

	/* The bits go through a slot to be read as the floating type. */
	slot = ir_slot_new(b->func, width, width, NULL);
	address = ir_emit_slotaddr(b, slot);
	ir_emit_store(b, word, ir_opd_vreg(address), 0, ir_opd_vreg(bits), width, 0);
	return ir_emit_load(b, a->type.ir, ir_opd_vreg(address), 0, width, 0);
}

/*
 * Emits an atomic write.
 *
 * A float is moved through a slot to the integer of its width first.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the write form x = expr).
 */
static void
emit_write(
	struct ir_builder *b,
	const struct om_atomic *a,
	enum atomic_class class,
	enum ir_memory_order order)
{
	enum ir_type word;
	unsigned width;
	uint32_t slot;
	ir_vreg bits;
	ir_vreg address;

	/* An integer, _Bool or pointer is one atomic store (a _Bool's value is 0 or 1 already). */
	if (class != ATOMIC_FLOAT) {
		ir_emit_atomic_store(b, a->type.ir, a->x, a->value, order);
		return;
	}

	/* The value is put in a slot as the floating type and read as the integer. */
	word = atomic_word_type(a->type.ir);
	width = ir_type_size(a->type.ir);
	slot = ir_slot_new(b->func, width, width, NULL);
	address = ir_emit_slotaddr(b, slot);
	ir_emit_store(b, a->type.ir, ir_opd_vreg(address), 0, a->value, width, 0);
	bits = ir_emit_load(b, word, ir_opd_vreg(address), 0, width, 0);
	ir_emit_atomic_store(b, word, a->x, ir_opd_vreg(bits), order);
}

/*
 * Emits an update or a capture as one read-modify-write instruction.
 *
 * Returns the old value, the new one or 0 by the kind.  The integer
 * operand is put in x's width first: an immediate is cut at build time, a
 * register is truncated; a pointer's integer is scaled by the size of the
 * pointed-to type.  The low bits of a sum, a difference and a bit
 * operation do not depend on the bits above, so the wider operation type
 * gives the same x.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the update form x binop= expr and
 * the capture forms) and 15.8.4 (printed page 311).
 */
static ir_vreg
emit_rmw(
	struct ir_builder *b,
	const struct om_atomic *a,
	enum atomic_class class,
	enum ir_memory_order order)
{
	struct ir_operand value;
	enum ir_type type;
	enum ir_rmw_op rmw;
	enum ir_op op;
	ir_vreg old;
	ir_vreg result;

	type = a->type.ir;

	/* The integer operand in x's width. */
	value = a->value;
	if (class == ATOMIC_POINTER) {
		if (value.kind == IR_OPD_IMM)
			value = ir_opd_imm(atomic_cut(value.u.imm * a->type.elem_size, type));
		else
			value = ir_opd_vreg(ir_emit_binary(b, IR_MUL, type, value, ir_opd_imm(atomic_cut(a->type.elem_size, type))));
	} else if (ir_type_size(a->op_type.ir) > ir_type_size(type)) {
		if (value.kind == IR_OPD_IMM)
			value = ir_opd_imm(atomic_cut(value.u.imm, type));
		else
			value = ir_opd_vreg(ir_emit_convert(b, IR_TRUNC, type, a->op_type.ir, value));
	}

	/* The instruction of the operation. */
	if (a->op == OM_OP_ADD) {
		rmw = IR_RMW_ADD;
		op = IR_ADD;
	} else if (a->op == OM_OP_SUB) {
		rmw = IR_RMW_SUB;
		op = IR_SUB;
	} else if (a->op == OM_OP_AND) {
		rmw = IR_RMW_AND;
		op = IR_AND;
	} else if (a->op == OM_OP_OR) {
		rmw = IR_RMW_OR;
		op = IR_OR;
	} else {
		rmw = IR_RMW_XOR;
		op = IR_XOR;
	}

	old = ir_emit_atomic_rmw(b, rmw, type, a->x, value, order);
	if (a->kind == OM_ATOMIC_CAPTURE_OLD)
		return old;

	/* The new value is the old one with the operation done again. */
	if (a->kind == OM_ATOMIC_CAPTURE_NEW) {
		result = ir_emit_binary(b, op, type, ir_opd_vreg(old), value);
		return result;
	}

	return 0;
}

/*
 * Emits an update or a capture as a compare-exchange loop.
 *
 * Returns the old value, the new one or 0 by the kind.  The expected value
 * lives in a slot, which a failed compare-exchange refreshes with the
 * current value of x, so the loop reads it back each time round.  The new
 * value is computed from the old one in the operation's type, in the order
 * the form of the statement says, and converted back to x's type.  A float
 * is moved to and from the integer of its width through a second slot.
 *
 * Procedure referenced: [OMP52] 4.3.1.3 (the update form x = x binop expr
 * and x = expr binop x, and the capture forms) and 15.8.4 (printed page
 * 311).
 */
static ir_vreg
emit_loop(
	struct ir_builder *b,
	const struct om_atomic *a,
	enum atomic_class class,
	enum ir_memory_order order)
{
	struct ir_block *loop;
	struct ir_block *done;
	struct ir_operand value;
	struct ir_operand current;
	struct ir_operand left;
	struct ir_operand right;
	enum ir_type word;
	unsigned width;
	uint32_t expected_slot;
	uint32_t bits_slot;
	ir_vreg expected;
	ir_vreg bits;
	ir_vreg first;
	ir_vreg cur;
	ir_vreg result;
	ir_vreg next;
	ir_vreg desired;
	ir_vreg ok;

	word = atomic_word_type(a->type.ir);
	width = ir_type_size(a->type.ir);
	bits = 0;
	bits_slot = 0;

	/* The slot of the expected value, and for a float the slot that moves the bits. */
	expected_slot = ir_slot_new(b->func, width, width, NULL);
	expected = ir_emit_slotaddr(b, expected_slot);
	if (class == ATOMIC_FLOAT) {
		bits_slot = ir_slot_new(b->func, width, width, NULL);
		bits = ir_emit_slotaddr(b, bits_slot);
	}

	/* The first expected value is the current one, read as the integer of x's width. */
	first = ir_emit_atomic_load(b, word, a->x, IR_ORDER_RELAXED);
	ir_emit_store(b, word, ir_opd_vreg(expected), 0, ir_opd_vreg(first), width, 0);

	/* The loop and the block after it. */
	loop = ir_block_new(b->func);
	done = ir_block_new(b->func);

	/* An immediate on the left is made a register: the operations take one there. */
	value = a->value;
	if (a->value_on_left && value.kind == IR_OPD_IMM)
		value = ir_opd_vreg(ir_emit_copy(b, a->op_type.ir, value));

	ir_emit_br(b, loop);
	ir_builder_set_block(b, loop);

	/* The old value, the new one in the operation's type, and the new one in x's type. */
	cur = ir_emit_load(b, a->type.ir, ir_opd_vreg(expected), 0, width, 0);
	current = convert_to_op(b, a, cur);
	if (a->value_on_left) {
		left = value;
		right = current;
	} else {
		left = current;
		right = value;
	}

	result = compute(b, a, left, right);
	next = convert_back(b, a, result);

	/* A float's new value goes to the integer of its width through its slot. */
	desired = next;
	if (class == ATOMIC_FLOAT) {
		ir_emit_store(b, a->type.ir, ir_opd_vreg(bits), 0, ir_opd_vreg(next), width, 0);
		desired = ir_emit_load(b, word, ir_opd_vreg(bits), 0, width, 0);
	}

	/* A failed exchange stores the current value in the expected slot and goes round again. */
	ok = ir_emit_cmpxchg(b, word, a->x, ir_opd_vreg(expected), ir_opd_vreg(desired), order, IR_ORDER_RELAXED);
	ir_emit_cbr(b, ir_opd_vreg(ok), done, loop);
	ir_builder_set_block(b, done);

	if (a->kind == OM_ATOMIC_CAPTURE_OLD)
		return cur;

	if (a->kind == OM_ATOMIC_CAPTURE_NEW)
		return next;

	return 0;
}
