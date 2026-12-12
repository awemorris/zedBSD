/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Building IR: modules, symbols, data images, aggregate layouts, functions,
 * registers, slots, blocks, operands and instruction emission.
 *
 * Symbols are numbered in first-mention order and found through a table
 * from name to number plus one.  Leaves and switch cases are sorted with an
 * insertion sort, so that equal keys keep an order that does not depend on
 * the host's qsort.
 */

#include <string.h>
#include <stdint.h>

#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

ZC_STUB_STATIC static struct ir_block *block_alloc(struct ir_func *func);
ZC_STUB_STATIC static void symbol_index_put(struct ir_module *module, const char *name, uint32_t index);
ZC_STUB_STATIC static int leaf_compare(const struct ir_agg_leaf *left, const struct ir_agg_leaf *right);
ZC_STUB_STATIC static void leaves_sort(struct ir_agg_leaf *leaves, unsigned count);
ZC_STUB_STATIC static void cases_sort(struct ir_case *cases, unsigned count);
ZC_STUB_STATIC static struct ir_inst *builder_append(struct ir_builder *builder, enum ir_op op, enum ir_type type);

/*
 * Initializes an empty module for target.
 */
void
ir_module_init(
	struct ir_module *module,
	const struct zc_target *target,
	struct zc_diag *diag)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(target);
	ZC_UNUSED_PARAMETER(diag);

	ZC_STUB();
}

/*
 * Frees the module: its arena, arrays, table, data images and functions.
 */
void
ir_module_free(
	struct ir_module *module)
{
	ZC_UNUSED_PARAMETER(module);

	ZC_STUB();
}

/*
 * Returns the number of the symbol named name, creating it if absent.
 */
uint32_t
ir_symbol_get(
	struct ir_module *module,
	const char *name,
	enum ir_symbol_kind kind)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(kind);

	ZC_STUB();
	return 0;
}

/*
 * Returns the number of the symbol named name, or IR_NONE.
 */
uint32_t
ir_symbol_find(
	const struct ir_module *module,
	const char *name)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/*
 * Returns the symbol numbered index; out of range is an internal error.
 */
struct ir_symbol *
ir_symbol_at(
	const struct ir_module *module,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of symbols of the module.
 */
uint32_t
ir_symbol_count(
	const struct ir_module *module)
{
	ZC_UNUSED_PARAMETER(module);

	ZC_STUB();
	return 0;
}

/*
 * Returns the number of a runtime function symbol the module was initialized with (memcpy, memset, the binary128 helpers).
 */
uint32_t
ir_module_runtime_symbol(
	const struct ir_module *module,
	const char *name)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/*
 * Defines symbol as an object of size and align and returns its new data.
 */
struct ir_data *
ir_data_new(
	struct ir_module *module,
	uint32_t symbol,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return NULL;
}

/*
 * Records that the 8 bytes at offset of an object hold the address of symbol plus addend.
 */
void
ir_data_add_reloc(
	struct ir_module *module,
	struct ir_data *data,
	uint64_t offset,
	uint32_t symbol,
	int64_t addend)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(data);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(addend);

	ZC_STUB();
}

/*
 * Returns a new aggregate layout in the module arena.
 */
const struct ir_agg *
ir_agg_new(
	struct ir_module *module,
	uint64_t size,
	unsigned align,
	unsigned leaf_count,
	const struct ir_agg_leaf *leaves)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(leaf_count);
	ZC_UNUSED_PARAMETER(leaves);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the size in bytes of a value of type: 1, 2, 4, 8, 4, 8, 16, 16, and 0 for VOID and BLK.
 */
unsigned
ir_type_size(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether type is I8 to I64: 1 or 0.
 */
int
ir_type_is_int(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Tells whether type is F32 to F128: 1 or 0.
 */
int
ir_type_is_float(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Returns the text name of a type: "i8" ...
 */
const char *
ir_type_name(
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the text name of an operation: "add", ...
 */
const char *
ir_op_name(
	enum ir_op op)
{
	ZC_UNUSED_PARAMETER(op);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the text name of a condition: "eq" ...
 */
const char *
ir_cond_name(
	enum ir_cond cond)
{
	ZC_UNUSED_PARAMETER(cond);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the text name of a memory order: "relaxed" ...
 */
const char *
ir_order_name(
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the text name of a read-modify-write operation: "xchg", "add", ...
 */
const char *
ir_rmw_name(
	enum ir_rmw_op op)
{
	ZC_UNUSED_PARAMETER(op);

	ZC_STUB();
	return NULL;
}

/*
 * Defines symbol as a function and returns its new, empty body.
 */
struct ir_func *
ir_func_new(
	struct ir_module *module,
	uint32_t symbol,
	enum ir_type ret_type,
	const struct ir_agg *ret_agg,
	int variadic)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(ret_type);
	ZC_UNUSED_PARAMETER(ret_agg);
	ZC_UNUSED_PARAMETER(variadic);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a new register of type (not VOID or BLK).
 */
ir_vreg
ir_vreg_new(
	struct ir_func *func,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return 0;
}

/*
 * Returns the type of a register.
 */
enum ir_type
ir_vreg_type(
	const struct ir_func *func,
	ir_vreg vreg)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(vreg);

	ZC_STUB();
	return IR_VOID;
}

/*
 * Returns a new frame slot of size and align (a power of two).
 */
uint32_t
ir_slot_new(
	struct ir_func *func,
	uint64_t size,
	unsigned align,
	const char *name)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(name);

	ZC_STUB();
	return 0;
}

/*
 * Returns the slot numbered slot.
 */
struct ir_slot *
ir_slot_at(
	const struct ir_func *func,
	uint32_t slot)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(slot);

	ZC_STUB();
	return NULL;
}

/*
 * Adds a parameter and returns its number.
 */
uint32_t
ir_param_add(
	struct ir_func *func,
	enum ir_type type,
	const struct ir_agg *agg)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(agg);

	ZC_STUB();
	return 0;
}

/*
 * Returns the parameter numbered index.
 */
struct ir_param *
ir_param_at(
	const struct ir_func *func,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Appends a new empty block to the function and returns it.
 */
struct ir_block *
ir_block_new(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the block numbered index.
 */
struct ir_block *
ir_block_at(
	const struct ir_func *func,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(func);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of blocks of the function.
 */
uint32_t
ir_block_count(
	const struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return 0;
}

/*
 * Returns the instruction numbered index of a block.
 */
struct ir_inst *
ir_inst_at(
	const struct ir_block *block,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(block);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
	return NULL;
}

/*
 * Returns the number of instructions of a block.
 */
uint32_t
ir_inst_count(
	const struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
	return 0;
}

/*
 * Returns the terminator of a block, or NULL when the block is not yet closed.
 */
struct ir_inst *
ir_block_terminator(
	const struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
	return NULL;
}

/*
 * Tells whether op is a terminator: 1 or 0.
 */
int
ir_op_is_terminator(
	enum ir_op op)
{
	ZC_UNUSED_PARAMETER(op);

	ZC_STUB();
	return 0;
}

/*
 * Returns a new call description with arg_count zeroed arguments (module arena).
 */
struct ir_call *
ir_call_new(
	struct ir_module *module,
	unsigned arg_count)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(arg_count);

	ZC_STUB();
	return NULL;
}

/*
 * Returns a new switch table with case_count zeroed cases (module arena).
 */
struct ir_switch *
ir_switch_new(
	struct ir_module *module,
	unsigned case_count)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(case_count);

	ZC_STUB();
	return NULL;
}

/*
 * Returns an empty operand.
 */
struct ir_operand
ir_opd_none(void)
{
	struct ir_operand stub_value;

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns a register operand.
 */
struct ir_operand
ir_opd_vreg(
	ir_vreg vreg)
{
	struct ir_operand stub_value;

	ZC_UNUSED_PARAMETER(vreg);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns an integer immediate operand (bits read with the instruction's type).
 */
struct ir_operand
ir_opd_imm(
	uint64_t value)
{
	struct ir_operand stub_value;

	ZC_UNUSED_PARAMETER(value);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns the operand "address of symbol plus offset".
 */
struct ir_operand
ir_opd_global(
	uint32_t symbol,
	int64_t offset)
{
	struct ir_operand stub_value;

	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(offset);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Returns a block operand (terminators).
 */
struct ir_operand
ir_opd_block(
	uint32_t block)
{
	struct ir_operand stub_value;

	ZC_UNUSED_PARAMETER(block);

	memset(&stub_value, 0, sizeof(stub_value));

	ZC_STUB();
	return stub_value;
}

/*
 * Initializes a builder for func with no current block.
 */
void
ir_builder_init(
	struct ir_builder *builder,
	struct ir_module *module,
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
}

/*
 * Makes block the place new instructions go.
 */
void
ir_builder_set_block(
	struct ir_builder *builder,
	struct ir_block *block)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(block);

	ZC_STUB();
}

/*
 * Appends a zero-filled instruction of op and type to the current block.
 */
struct ir_inst *
ir_emit(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}

/*
 * Emits a constant: integer in low, floating object bits in low and high.
 */
ir_vreg
ir_emit_const(
	struct ir_builder *builder,
	enum ir_type type,
	uint64_t low,
	uint64_t high)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(low);
	ZC_UNUSED_PARAMETER(high);

	ZC_STUB();
	return 0;
}

/*
 * Emits a copy of a register, immediate or symbol address.
 */
ir_vreg
ir_emit_copy(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/*
 * Emits a binary integer or floating operation.
 */
ir_vreg
ir_emit_binary(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/*
 * Emits a unary operation (IR_NEG, IR_NOT, IR_FNEG).
 */
ir_vreg
ir_emit_unary(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/*
 * Emits a comparison; the result is an I32 0 or 1, type is the operands'.
 */
ir_vreg
ir_emit_compare(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_cond cond,
	enum ir_type type,
	struct ir_operand left,
	struct ir_operand right)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(cond);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/*
 * Emits a conversion from type from to type to.
 */
ir_vreg
ir_emit_convert(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type to,
	enum ir_type from,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(to);
	ZC_UNUSED_PARAMETER(from);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
	return 0;
}

/*
 * Emits the address of a frame slot (I64).
 */
ir_vreg
ir_emit_slotaddr(
	struct ir_builder *builder,
	uint32_t slot)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(slot);

	ZC_STUB();
	return 0;
}

/*
 * Emits the address of a symbol plus offset (I64).
 */
ir_vreg
ir_emit_globaladdr(
	struct ir_builder *builder,
	uint32_t symbol,
	int64_t offset)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(symbol);
	ZC_UNUSED_PARAMETER(offset);

	ZC_STUB();
	return 0;
}

/*
 * Emits a load of type from address + offset; flags are IR_FLAG_*.
 */
ir_vreg
ir_emit_load(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	int64_t offset,
	unsigned align,
	unsigned flags)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(flags);

	ZC_STUB();
	return 0;
}

/*
 * Emits a store of value of type to address + offset; flags are IR_FLAG_*.
 */
void
ir_emit_store(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	int64_t offset,
	struct ir_operand value,
	unsigned align,
	unsigned flags)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(offset);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(align);
	ZC_UNUSED_PARAMETER(flags);

	ZC_STUB();
}

/*
 * Emits a copy of size bytes from source to destination.
 */
void
ir_emit_memcpy(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand source,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(destination);
	ZC_UNUSED_PARAMETER(source);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
}

/*
 * Emits a fill of size bytes at destination with the low byte of byte.
 */
void
ir_emit_memset(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand byte,
	uint64_t size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(destination);
	ZC_UNUSED_PARAMETER(byte);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
}

/*
 * Emits a stack allocation of size bytes and marks the function as calling alloca.
 */
ir_vreg
ir_emit_alloca(
	struct ir_builder *builder,
	struct ir_operand size,
	unsigned align)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(size);
	ZC_UNUSED_PARAMETER(align);

	ZC_STUB();
	return 0;
}

/*
 * Emits a save of the stack position (C99 variable-length array scopes).
 */
ir_vreg
ir_emit_stacksave(
	struct ir_builder *builder)
{
	ZC_UNUSED_PARAMETER(builder);

	ZC_STUB();
	return 0;
}

/*
 * Emits a restore of a stack position from ir_emit_stacksave.
 */
void
ir_emit_stackrestore(
	struct ir_builder *builder,
	struct ir_operand position)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(position);

	ZC_STUB();
}

/*
 * Emits an atomic load of type from address.
 */
ir_vreg
ir_emit_atomic_load(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
	return 0;
}

/*
 * Emits an atomic store of value to address.
 */
void
ir_emit_atomic_store(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand address,
	struct ir_operand value,
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
}

/*
 * Emits an atomic read-modify-write; the result is the old value.
 */
ir_vreg
ir_emit_atomic_rmw(
	struct ir_builder *builder,
	enum ir_rmw_op op,
	enum ir_type type,
	struct ir_operand address,
	struct ir_operand value,
	enum ir_memory_order order)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(address);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(order);

	ZC_STUB();
	return 0;
}

/*
 * Emits a compare-and-exchange; the result is an I32 1 on success.
 */
ir_vreg
ir_emit_cmpxchg(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand object,
	struct ir_operand expected,
	struct ir_operand desired,
	enum ir_memory_order order,
	enum ir_memory_order failure_order)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(object);
	ZC_UNUSED_PARAMETER(expected);
	ZC_UNUSED_PARAMETER(desired);
	ZC_UNUSED_PARAMETER(order);
	ZC_UNUSED_PARAMETER(failure_order);

	ZC_STUB();
	return 0;
}

/*
 * Emits a fence; signal_only 1 makes it an atomic_signal_fence.
 */
void
ir_emit_fence(
	struct ir_builder *builder,
	enum ir_memory_order order,
	int signal_only)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(order);
	ZC_UNUSED_PARAMETER(signal_only);

	ZC_STUB();
}

/*
 * Emits a call; returns a new register for a scalar result, 0 for VOID and BLK.
 */
ir_vreg
ir_emit_call(
	struct ir_builder *builder,
	struct ir_call *call)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(call);

	ZC_STUB();
	return 0;
}

/*
 * Emits va_start on the va_list object at list.
 */
void
ir_emit_vastart(
	struct ir_builder *builder,
	struct ir_operand list)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
}

/*
 * Emits va_arg: a scalar returns a new register, a BLK copies the argument to destination and returns 0.
 */
ir_vreg
ir_emit_vaarg(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand list,
	struct ir_operand destination,
	const struct ir_agg *agg)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(list);
	ZC_UNUSED_PARAMETER(destination);
	ZC_UNUSED_PARAMETER(agg);

	ZC_STUB();
	return 0;
}

/*
 * Emits va_copy between two va_list objects.
 */
void
ir_emit_vacopy(
	struct ir_builder *builder,
	struct ir_operand destination,
	struct ir_operand source)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(destination);
	ZC_UNUSED_PARAMETER(source);

	ZC_STUB();
}

/*
 * Emits va_end on the va_list object at list.
 */
void
ir_emit_vaend(
	struct ir_builder *builder,
	struct ir_operand list)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(list);

	ZC_STUB();
}

/*
 * Ends the current block with a branch to target.
 */
void
ir_emit_br(
	struct ir_builder *builder,
	struct ir_block *target)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(target);

	ZC_STUB();
}

/*
 * Ends the current block with a conditional branch (condition I32, nonzero is true).
 */
void
ir_emit_cbr(
	struct ir_builder *builder,
	struct ir_operand condition,
	struct ir_block *if_true,
	struct ir_block *if_false)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(condition);
	ZC_UNUSED_PARAMETER(if_true);
	ZC_UNUSED_PARAMETER(if_false);

	ZC_STUB();
}

/*
 * Ends the current block with a switch.
 */
void
ir_emit_switch(
	struct ir_builder *builder,
	enum ir_type type,
	struct ir_operand value,
	struct ir_switch *table)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(type);
	ZC_UNUSED_PARAMETER(value);
	ZC_UNUSED_PARAMETER(table);

	ZC_STUB();
}

/*
 * Ends the current block with a return of value (NONE for void, the aggregate's address for BLK).
 */
void
ir_emit_ret(
	struct ir_builder *builder,
	struct ir_operand value)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(value);

	ZC_STUB();
}

/*
 * Ends the current block with unreachable.
 */
void
ir_emit_unreachable(
	struct ir_builder *builder)
{
	ZC_UNUSED_PARAMETER(builder);

	ZC_STUB();
}

/* Arena block, vec of insts. */
ZC_STUB_STATIC static struct ir_block *
block_alloc(
	struct ir_func *func)
{
	ZC_UNUSED_PARAMETER(func);

	ZC_STUB();
	return NULL;
}

/* Records name -> index + 1 in the module's symbol table. */
ZC_STUB_STATIC static void
symbol_index_put(
	struct ir_module *module,
	const char *name,
	uint32_t index)
{
	ZC_UNUSED_PARAMETER(module);
	ZC_UNUSED_PARAMETER(name);
	ZC_UNUSED_PARAMETER(index);

	ZC_STUB();
}

/* For the insertion sort. */
ZC_STUB_STATIC static int
leaf_compare(
	const struct ir_agg_leaf *left,
	const struct ir_agg_leaf *right)
{
	ZC_UNUSED_PARAMETER(left);
	ZC_UNUSED_PARAMETER(right);

	ZC_STUB();
	return 0;
}

/* Insertion sort, stable. */
ZC_STUB_STATIC static void
leaves_sort(
	struct ir_agg_leaf *leaves,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(leaves);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Insertion sort by unsigned value. */
ZC_STUB_STATIC static void
cases_sort(
	struct ir_case *cases,
	unsigned count)
{
	ZC_UNUSED_PARAMETER(cases);
	ZC_UNUSED_PARAMETER(count);

	ZC_STUB();
}

/* Appends a zero-filled instruction to the builder's block and closes the block after a terminator. */
ZC_STUB_STATIC static struct ir_inst *
builder_append(
	struct ir_builder *builder,
	enum ir_op op,
	enum ir_type type)
{
	ZC_UNUSED_PARAMETER(builder);
	ZC_UNUSED_PARAMETER(op);
	ZC_UNUSED_PARAMETER(type);

	ZC_STUB();
	return NULL;
}
