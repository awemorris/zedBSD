/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of IR construction.
 *
 * The expected values are written by hand from the design of the IR: the
 * sort orders from the rule "offset then type" and "unsigned by value", and
 * the instruction shapes from the table of operations.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* Builds a 64-bit value from its halves, since C90 has no 64-bit constant. */
#define BITS64(high, low) ((((uint64_t)(high)) << 32) | (uint64_t)(low))

/*
 * Counts the names of a NULL-terminated list of runtime functions.
 */
static unsigned
count_runtime(const char *const *names)
{
	unsigned count;

	/* Counts up to the terminating NULL. */
	count = 0;
	while (names[count] != NULL)
		count++;

	/* Reports the number of names. */
	return count;
}

/* Checks module init free. */
static void
test_module_init_free(void)
{
	struct zc_diag diag;
	struct ir_module module;
	const struct zc_target *targets[3];
	unsigned target_number;
	unsigned count;
	unsigned index;
	struct ir_symbol *symbol;
	uint32_t number;
	struct ir_func *func;
	struct ir_block *block;
	struct ir_builder builder;
	struct ir_data *data;
	uint32_t object;
	uint32_t function;
	uint32_t other;

	zc_diag_init(&diag, "test_ir_core", stderr);

	/* Every target's runtime functions are present, discardable, undefined and external, in the target's order. */
	targets[0] = &zc_target_x86_64;
	targets[1] = &zc_target_arm64;
	targets[2] = &zc_target_riscv64;
	for (target_number = 0; target_number < 3; target_number++) {
		ir_module_init(&module, targets[target_number], &diag);
		count = count_runtime(targets[target_number]->runtime_functions);
		CHECK_U64(ir_symbol_count(&module), count);
		CHECK(module.target == targets[target_number]);
		CHECK(module.diag == &diag);
		CHECK_U64(module.may_be_shared, 0);
		for (index = 0; index < count; index++) {
			symbol = ir_symbol_at(&module, index);
			CHECK_STR(symbol->name, targets[target_number]->runtime_functions[index]);
			CHECK_U64(symbol->kind, IR_SYM_FUNCTION);
			CHECK_U64(symbol->linkage, IR_LINK_EXTERNAL);
			CHECK_U64(symbol->defined, 0);
			CHECK_U64(symbol->discardable, 1);
			CHECK(symbol->func == NULL);
			CHECK(symbol->data == NULL);
			CHECK_U64(ir_symbol_find(&module, targets[target_number]->runtime_functions[index]), index);
		}

		ir_module_free(&module);
	}

	/* The x86_64 target lists exactly memcpy and memset, and the runtime lookup finds them by name. */
	ir_module_init(&module, &zc_target_x86_64, &diag);
	CHECK_U64(ir_symbol_count(&module), 2);
	CHECK_U64(ir_module_runtime_symbol(&module, "memcpy"), 0);
	CHECK_U64(ir_module_runtime_symbol(&module, "memset"), 1);
	CHECK_U64(ir_symbol_find(&module, "strlen"), IR_NONE);

	/* A module with data, a function with blocks and instructions, and call and switch tables frees without leaks. */
	object = ir_symbol_get(&module, "table", IR_SYM_OBJECT);
	function = ir_symbol_get(&module, "main", IR_SYM_FUNCTION);
	other = ir_symbol_get(&module, "helper", IR_SYM_FUNCTION);
	data = ir_data_new(&module, object, 16, 8);
	zc_buf_zero(&data->bytes, 16);
	ir_data_add_reloc(&module, data, 8, other, 0);
	func = ir_func_new(&module, function, IR_I32, NULL, 0);
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);
	number = ir_emit_const(&builder, IR_I32, 7, 0);
	ir_emit_ret(&builder, ir_opd_vreg(number));
	CHECK_U64(ir_block_count(func), 1);
	ir_module_free(&module);
}

/* Checks symbol get find. */
static void
test_symbol_get_find(void)
{
	struct zc_diag diag;
	struct ir_module module;
	char name[16];
	uint32_t number;
	uint32_t again;
	uint32_t function;
	struct ir_symbol *symbol;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	/* A new symbol is undefined, external and of default visibility, and its name is copied. */
	strcpy(name, "counter");
	number = ir_symbol_get(&module, name, IR_SYM_OBJECT);
	strcpy(name, "XXXXXXX");
	symbol = ir_symbol_at(&module, number);
	CHECK_STR(symbol->name, "counter");
	CHECK(symbol->name != name);
	CHECK_U64(symbol->kind, IR_SYM_OBJECT);
	CHECK_U64(symbol->linkage, IR_LINK_EXTERNAL);
	CHECK_U64(symbol->defined, 0);
	CHECK_U64(symbol->weak, 0);
	CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	CHECK(symbol->section == NULL);
	CHECK_U64(symbol->keep, 0);
	CHECK_U64(symbol->discardable, 0);
	CHECK_U64(symbol->thread_local, 0);
	CHECK_U64(symbol->size, 0);
	CHECK_U64(symbol->align, 0);
	CHECK_U64(symbol->read_only, 0);
	CHECK_U64(symbol->string_literal, 0);
	CHECK(symbol->data == NULL);
	CHECK(symbol->func == NULL);

	/* Asking again by an equal name from another buffer gives the same number. */
	strcpy(name, "counter");
	again = ir_symbol_get(&module, name, IR_SYM_OBJECT);
	CHECK_U64(again, number);
	CHECK_U64(ir_symbol_find(&module, "counter"), number);
	CHECK_U64(ir_symbol_count(&module), number + 1);

	/* A name that is a prefix or an extension of another is another symbol. */
	function = ir_symbol_get(&module, "count", IR_SYM_FUNCTION);
	CHECK(function != number);
	CHECK_U64(ir_symbol_find(&module, "count"), function);
	CHECK_U64(ir_symbol_find(&module, "counte"), IR_NONE);
	CHECK_U64(ir_symbol_find(&module, "counters"), IR_NONE);
	CHECK_U64(ir_symbol_find(&module, ""), IR_NONE);
	CHECK_U64(ir_symbol_at(&module, function)->kind, IR_SYM_FUNCTION);

	/* The empty name and a name with dots and dollars are ordinary names. */
	number = ir_symbol_get(&module, "", IR_SYM_OBJECT);
	CHECK_U64(ir_symbol_find(&module, ""), number);
	number = ir_symbol_get(&module, ".LC0$x", IR_SYM_OBJECT);
	CHECK_U64(ir_symbol_find(&module, ".LC0$x"), number);

	ir_module_free(&module);
}

/* Checks symbol order. */
static void
test_symbol_order(void)
{
	struct zc_diag diag;
	struct ir_module module;
	char name[16];
	unsigned index;
	uint32_t number;
	uint32_t first_count;
	enum ir_symbol_kind kind;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	first_count = ir_symbol_count(&module);

	/* Numbers follow creation order, whatever the names sort like. */
	for (index = 0; index < 300; index++) {
		sprintf(name, "s%u", 299 - index);
		kind = IR_SYM_FUNCTION;
		if ((index % 2) == 0)
			kind = IR_SYM_OBJECT;

		number = ir_symbol_get(&module, name, kind);
		CHECK_U64(number, first_count + index);
	}

	CHECK_U64(ir_symbol_count(&module), first_count + 300);

	/* Every number gives back its name and kind, and every name its number, after the table has grown. */
	for (index = 0; index < 300; index++) {
		sprintf(name, "s%u", 299 - index);
		kind = IR_SYM_FUNCTION;
		if ((index % 2) == 0)
			kind = IR_SYM_OBJECT;

		CHECK_STR(ir_symbol_at(&module, first_count + index)->name, name);
		CHECK_U64(ir_symbol_find(&module, name), first_count + index);
		CHECK_U64(ir_symbol_at(&module, first_count + index)->kind, kind);
	}

	/* The runtime functions keep their first numbers. */
	CHECK_U64(ir_symbol_find(&module, "memcpy"), 0);
	CHECK_U64(ir_symbol_find(&module, "memset"), 1);

	ir_module_free(&module);
}

/* Checks data new and reloc. */
static void
test_data_new_and_reloc(void)
{
	struct zc_diag diag;
	struct ir_module module;
	uint32_t object;
	uint32_t target;
	struct ir_data *data;
	struct ir_symbol *symbol;
	struct ir_data_reloc *reloc;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	object = ir_symbol_get(&module, "table", IR_SYM_OBJECT);
	target = ir_symbol_get(&module, "elsewhere", IR_SYM_OBJECT);

	/* Defining an object records its size and alignment and gives an empty image. */
	data = ir_data_new(&module, object, 24, 8);
	symbol = ir_symbol_at(&module, object);
	CHECK_U64(symbol->defined, 1);
	CHECK_U64(symbol->size, 24);
	CHECK_U64(symbol->align, 8);
	CHECK(symbol->data == data);
	CHECK_U64(data->bytes.length, 0);
	CHECK_U64(data->relocs.count, 0);

	/* An image the caller fills is held as given. */
	zc_buf_zero(&data->bytes, 24);
	data->bytes.data[0] = 0x2a;
	CHECK_U64(symbol->data->bytes.length, 24);

	/* Relocations are kept in the order added, an unaligned offset is accepted, and negative addends are kept. */
	ir_data_add_reloc(&module, data, 8, target, 0);
	ir_data_add_reloc(&module, data, 17, target, -16);
	ir_data_add_reloc(&module, data, 0, object, 4096);
	CHECK_U64(data->relocs.count, 3);
	reloc = zc_vec_at(&data->relocs, 0);
	CHECK_U64(reloc->offset, 8);
	CHECK_U64(reloc->symbol, target);
	CHECK_I64(reloc->addend, 0);
	reloc = zc_vec_at(&data->relocs, 1);
	CHECK_U64(reloc->offset, 17);
	CHECK_I64(reloc->addend, -16);
	reloc = zc_vec_at(&data->relocs, 2);
	CHECK_U64(reloc->offset, 0);
	CHECK_U64(reloc->symbol, object);
	CHECK_I64(reloc->addend, 4096);

	ir_module_free(&module);
}

/* Checks agg sort and drop large. */
static void
test_agg_sort_and_drop_large(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_agg_leaf leaves[4];
	struct ir_agg_leaf original[4];
	const struct ir_agg *agg;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	/* Leaves given out of order are sorted by offset, then by type (I32 = 3 before F64 = 6). */
	memset(leaves, 0, sizeof(leaves));
	leaves[0].offset = 8;
	leaves[0].type = IR_F64;
	leaves[1].offset = 0;
	leaves[1].type = IR_I64;
	leaves[2].offset = 8;
	leaves[2].type = IR_I32;
	leaves[3].offset = 4;
	leaves[3].type = IR_F32;
	memcpy(original, leaves, sizeof(leaves));
	agg = ir_agg_new(&module, 16, 8, 4, leaves);
	CHECK_U64(agg->size, 16);
	CHECK_U64(agg->align, 8);
	CHECK_U64(agg->flags, 0);
	CHECK_U64(agg->leaf_count, 4);
	CHECK_U64(agg->leaves[0].offset, 0);
	CHECK_U64(agg->leaves[0].type, IR_I64);
	CHECK_U64(agg->leaves[1].offset, 4);
	CHECK_U64(agg->leaves[1].type, IR_F32);
	CHECK_U64(agg->leaves[2].offset, 8);
	CHECK_U64(agg->leaves[2].type, IR_I32);
	CHECK_U64(agg->leaves[3].offset, 8);
	CHECK_U64(agg->leaves[3].type, IR_F64);

	/* The caller's array is copied, not sorted in place or borrowed. */
	CHECK_MEM(leaves, original, sizeof(leaves));
	CHECK(agg->leaves != leaves);

	/* An aggregate of exactly 64 bytes keeps its leaves; one byte more drops them. */
	agg = ir_agg_new(&module, 64, 8, 4, leaves);
	CHECK_U64(agg->leaf_count, 4);
	CHECK(agg->leaves != NULL);
	agg = ir_agg_new(&module, 65, 8, 4, leaves);
	CHECK_U64(agg->size, 65);
	CHECK_U64(agg->leaf_count, 0);
	CHECK(agg->leaves == NULL);

	/* No leaves may come with a NULL array. */
	agg = ir_agg_new(&module, 12, 4, 0, NULL);
	CHECK_U64(agg->leaf_count, 0);
	CHECK(agg->leaves == NULL);

	ir_module_free(&module);
}

/* Checks func vreg slot param. */
static void
test_func_vreg_slot_param(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_symbol *symbol;
	uint32_t function;
	ir_vreg first;
	ir_vreg second;
	uint32_t slot;
	uint32_t param;
	struct ir_agg_leaf leaf;
	const struct ir_agg *agg;
	struct ir_block *block;
	struct ir_block *other;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);

	/* A new function defines its symbol, starts with register 0 as the VOID placeholder and has no blocks. */
	func = ir_func_new(&module, function, IR_I64, NULL, 1);
	symbol = ir_symbol_at(&module, function);
	CHECK_U64(symbol->defined, 1);
	CHECK(symbol->func == func);
	CHECK_U64(func->symbol, function);
	CHECK_U64(func->ret_type, IR_I64);
	CHECK(func->ret_agg == NULL);
	CHECK_U64(func->variadic, 1);
	CHECK_U64(func->vreg_count, 0);
	CHECK_U64(func->vreg_types.count, 1);
	CHECK_U64(*(enum ir_type *)zc_vec_at(&func->vreg_types, 0), IR_VOID);
	CHECK_U64(ir_block_count(func), 0);
	CHECK_U64(func->calls_alloca, 0);

	/* Registers are numbered from 1 and remember their types. */
	first = ir_vreg_new(func, IR_I32);
	second = ir_vreg_new(func, IR_F80);
	CHECK_U64(first, 1);
	CHECK_U64(second, 2);
	CHECK_U64(func->vreg_count, 2);
	CHECK_U64(ir_vreg_type(func, first), IR_I32);
	CHECK_U64(ir_vreg_type(func, second), IR_F80);

	/* A slot starts address-taken and keeps its size, alignment and name. */
	slot = ir_slot_new(func, 12, 4, "buf");
	CHECK_U64(slot, 0);
	CHECK_U64(ir_slot_at(func, slot)->size, 12);
	CHECK_U64(ir_slot_at(func, slot)->align, 4);
	CHECK_U64(ir_slot_at(func, slot)->address_taken, 1);
	CHECK_STR(ir_slot_at(func, slot)->name, "buf");
	slot = ir_slot_new(func, 0, 1, NULL);
	CHECK_U64(slot, 1);
	CHECK(ir_slot_at(func, slot)->name == NULL);

	/* A scalar parameter gets a new register. */
	param = ir_param_add(func, IR_I64, NULL);
	CHECK_U64(param, 0);
	CHECK_U64(ir_param_at(func, param)->type, IR_I64);
	CHECK_U64(ir_param_at(func, param)->vreg, 3);
	CHECK(ir_param_at(func, param)->agg == NULL);
	CHECK_U64(ir_vreg_type(func, 3), IR_I64);
	CHECK_U64(func->vreg_count, 3);

	/* An aggregate parameter gets a new address-taken slot of the aggregate's size and alignment. */
	memset(&leaf, 0, sizeof(leaf));
	leaf.offset = 0;
	leaf.type = IR_I64;
	agg = ir_agg_new(&module, 24, 8, 1, &leaf);
	param = ir_param_add(func, IR_BLK, agg);
	CHECK_U64(param, 1);
	CHECK_U64(ir_param_at(func, param)->type, IR_BLK);
	CHECK_U64(ir_param_at(func, param)->vreg, 0);
	CHECK(ir_param_at(func, param)->agg == agg);
	CHECK_U64(ir_param_at(func, param)->slot, 2);
	CHECK_U64(ir_slot_at(func, 2)->size, 24);
	CHECK_U64(ir_slot_at(func, 2)->align, 8);
	CHECK_U64(ir_slot_at(func, 2)->address_taken, 1);
	CHECK_U64(func->vreg_count, 3);

	/* Blocks are numbered in creation order, hold no instructions and are reachable by number. */
	block = ir_block_new(func);
	other = ir_block_new(func);
	CHECK_U64(block->index, 0);
	CHECK_U64(other->index, 1);
	CHECK_U64(ir_block_count(func), 2);
	CHECK(ir_block_at(func, 0) == block);
	CHECK(ir_block_at(func, 1) == other);
	CHECK_U64(ir_inst_count(block), 0);
	CHECK(ir_block_terminator(block) == NULL);

	/* A function that returns an aggregate keeps its layout. */
	function = ir_symbol_get(&module, "g", IR_SYM_FUNCTION);
	func = ir_func_new(&module, function, IR_BLK, agg, 0);
	CHECK(func->ret_agg == agg);
	CHECK_U64(func->variadic, 0);

	ir_module_free(&module);
}

/*
 * Checks one emitted instruction's operation, type and result register.
 */
static struct ir_inst *
expect_inst(const struct ir_block *block, uint32_t index, enum ir_op op, enum ir_type type, ir_vreg result)
{
	struct ir_inst *inst;

	/* Reads the instruction and compares its three identifying fields. */
	inst = ir_inst_at(block, index);
	CHECK_U64(inst->op, op);
	CHECK_U64(inst->type, type);
	CHECK_U64(inst->result, result);

	/* Hands the instruction back for the operand checks. */
	return inst;
}

/* Checks builder emit all ops. */
static void
test_builder_emit_all_ops(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *entry;
	struct ir_block *other;
	struct ir_inst *inst;
	struct ir_call *call;
	struct ir_switch *table;
	uint32_t function;
	uint32_t object;
	uint32_t slot;
	uint32_t index;
	ir_vreg v_const;
	ir_vreg v_copy;
	ir_vreg v_add;
	ir_vreg v_neg;
	ir_vreg v_icmp;
	ir_vreg v_fcmp;
	ir_vreg v_sext;
	ir_vreg v_slot;
	ir_vreg v_global;
	ir_vreg v_load;
	ir_vreg v_alloca;
	ir_vreg v_save;
	ir_vreg v_frame;
	ir_vreg v_return;
	ir_vreg v_aload;
	ir_vreg v_rmw;
	ir_vreg v_cmpxchg;
	ir_vreg v_call;
	ir_vreg v_vaarg;
	ir_vreg v_blk;
	struct ir_agg_leaf leaf;
	const struct ir_agg *agg;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	object = ir_symbol_get(&module, "obj", IR_SYM_OBJECT);
	func = ir_func_new(&module, function, IR_VOID, NULL, 1);
	slot = ir_slot_new(func, 8, 8, "s");
	entry = ir_block_new(func);
	other = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, entry);
	memset(&leaf, 0, sizeof(leaf));
	leaf.offset = 0;
	leaf.type = IR_I64;
	agg = ir_agg_new(&module, 8, 8, 1, &leaf);
	index = 0;

	/* Constants carry their object bits in imm_low and imm_high. */
	v_const = ir_emit_const(&builder, IR_F80, BITS64(0x80000000UL, 0), 0x3fff);
	inst = expect_inst(entry, index++, IR_CONST, IR_F80, v_const);
	CHECK_U64(inst->imm_low, BITS64(0x80000000UL, 0));
	CHECK_U64(inst->imm_high, 0x3fff);
	CHECK_U64(ir_vreg_type(func, v_const), IR_F80);

	/* A copy takes a register, an immediate or a symbol address. */
	v_copy = ir_emit_copy(&builder, IR_I64, ir_opd_global(object, 8));
	inst = expect_inst(entry, index++, IR_COPY, IR_I64, v_copy);
	CHECK_U64(inst->a[0].kind, IR_OPD_GLOBAL);
	CHECK_U64(inst->a[0].u.global.symbol, object);
	CHECK_I64(inst->a[0].u.global.offset, 8);

	/* Binary and unary operations take their operands in order and result in the operand type. */
	v_add = ir_emit_binary(&builder, IR_ADD, IR_I32, ir_opd_imm(5), ir_opd_imm(6));
	inst = expect_inst(entry, index++, IR_ADD, IR_I32, v_add);
	CHECK_U64(inst->a[0].kind, IR_OPD_IMM);
	CHECK_U64(inst->a[0].u.imm, 5);
	CHECK_U64(inst->a[1].u.imm, 6);
	v_neg = ir_emit_unary(&builder, IR_NEG, IR_I32, ir_opd_vreg(v_add));
	inst = expect_inst(entry, index++, IR_NEG, IR_I32, v_neg);
	CHECK_U64(inst->a[0].kind, IR_OPD_VREG);
	CHECK_U64(inst->a[0].u.vreg, v_add);

	/* Comparisons give an I32 whatever the operand type is. */
	v_icmp = ir_emit_compare(&builder, IR_ICMP, IR_SLT, IR_I64, ir_opd_imm(1), ir_opd_imm(2));
	inst = expect_inst(entry, index++, IR_ICMP, IR_I64, v_icmp);
	CHECK_U64(inst->cond, IR_SLT);
	CHECK_U64(ir_vreg_type(func, v_icmp), IR_I32);
	v_fcmp = ir_emit_compare(&builder, IR_FCMP, IR_FNE, IR_F64, ir_opd_vreg(v_const), ir_opd_vreg(v_const));
	inst = expect_inst(entry, index++, IR_FCMP, IR_F64, v_fcmp);
	CHECK_U64(inst->cond, IR_FNE);
	CHECK_U64(ir_vreg_type(func, v_fcmp), IR_I32);

	/* A conversion has the result type as its type and the operand type as from_type. */
	v_sext = ir_emit_convert(&builder, IR_SEXT, IR_I64, IR_I32, ir_opd_vreg(v_add));
	inst = expect_inst(entry, index++, IR_SEXT, IR_I64, v_sext);
	CHECK_U64(inst->from_type, IR_I32);
	CHECK_U64(ir_vreg_type(func, v_sext), IR_I64);

	/* Address operations give I64 registers. */
	v_slot = ir_emit_slotaddr(&builder, slot);
	inst = expect_inst(entry, index++, IR_SLOTADDR, IR_I64, v_slot);
	CHECK_U64(inst->slot, slot);
	v_global = ir_emit_globaladdr(&builder, object, -4);
	inst = expect_inst(entry, index++, IR_GLOBALADDR, IR_I64, v_global);
	CHECK_U64(inst->a[0].u.global.symbol, object);
	CHECK_I64(inst->a[0].u.global.offset, -4);

	/* Loads and stores keep offset, alignment and flags. */
	v_load = ir_emit_load(&builder, IR_I16, ir_opd_vreg(v_slot), 6, 2, IR_FLAG_VOLATILE);
	inst = expect_inst(entry, index++, IR_LOAD, IR_I16, v_load);
	CHECK_U64(inst->a[0].u.vreg, v_slot);
	CHECK_I64(inst->offset, 6);
	CHECK_U64(inst->align, 2);
	CHECK_U64(inst->flags, IR_FLAG_VOLATILE);
	ir_emit_store(&builder, IR_I16, ir_opd_vreg(v_slot), -2, ir_opd_vreg(v_load), 2, 0);
	inst = expect_inst(entry, index++, IR_STORE, IR_I16, 0);
	CHECK_U64(inst->a[1].u.vreg, v_load);
	CHECK_I64(inst->offset, -2);
	CHECK_U64(inst->flags, 0);

	/* Block copy and fill keep size and alignment. */
	ir_emit_memcpy(&builder, ir_opd_vreg(v_slot), ir_opd_global(object, 0), 24, 8);
	inst = expect_inst(entry, index++, IR_MEMCPY, IR_VOID, 0);
	CHECK_U64(inst->size, 24);
	CHECK_U64(inst->align, 8);
	CHECK_U64(inst->a[1].kind, IR_OPD_GLOBAL);
	ir_emit_memset(&builder, ir_opd_vreg(v_slot), ir_opd_imm(0xab), 9, 1);
	inst = expect_inst(entry, index++, IR_MEMSET, IR_VOID, 0);
	CHECK_U64(inst->size, 9);
	CHECK_U64(inst->a[1].u.imm, 0xab);

	/* Alloca, stack save and restore mark the function. */
	CHECK_U64(func->calls_alloca, 0);
	v_alloca = ir_emit_alloca(&builder, ir_opd_imm(64), 16);
	inst = expect_inst(entry, index++, IR_ALLOCA, IR_I64, v_alloca);
	CHECK_U64(inst->align, 16);
	CHECK_U64(func->calls_alloca, 1);
	v_save = ir_emit_stacksave(&builder);
	expect_inst(entry, index++, IR_STACKSAVE, IR_I64, v_save);
	ir_emit_stackrestore(&builder, ir_opd_vreg(v_save));
	inst = expect_inst(entry, index++, IR_STACKRESTORE, IR_VOID, 0);
	CHECK_U64(inst->a[0].u.vreg, v_save);

	/* The frame address has no operand and leaves no mark on the function. */
	v_frame = ir_emit_frameaddr(&builder);
	inst = expect_inst(entry, index++, IR_FRAMEADDR, IR_I64, v_frame);
	CHECK_U64(inst->a[0].kind, IR_OPD_NONE);
	CHECK_U64(func->saves_all_callee_saved, 0);

	/* The return address is the same: no operand and no mark on the function. */
	v_return = ir_emit_retaddr(&builder);
	inst = expect_inst(entry, index++, IR_RETADDR, IR_I64, v_return);
	CHECK_U64(inst->a[0].kind, IR_OPD_NONE);
	CHECK_U64(func->saves_all_callee_saved, 0);

	/* Atomics keep their orders and operation. */
	v_aload = ir_emit_atomic_load(&builder, IR_I32, ir_opd_vreg(v_slot), IR_ORDER_ACQUIRE);
	inst = expect_inst(entry, index++, IR_ATOMIC_LOAD, IR_I32, v_aload);
	CHECK_U64(inst->order, IR_ORDER_ACQUIRE);
	ir_emit_atomic_store(&builder, IR_I32, ir_opd_vreg(v_slot), ir_opd_imm(3), IR_ORDER_RELEASE);
	inst = expect_inst(entry, index++, IR_ATOMIC_STORE, IR_I32, 0);
	CHECK_U64(inst->order, IR_ORDER_RELEASE);
	CHECK_U64(inst->a[1].u.imm, 3);
	v_rmw = ir_emit_atomic_rmw(&builder, IR_RMW_XOR, IR_I64, ir_opd_vreg(v_slot), ir_opd_imm(1), IR_ORDER_ACQ_REL);
	inst = expect_inst(entry, index++, IR_ATOMIC_RMW, IR_I64, v_rmw);
	CHECK_U64(inst->rmw_op, IR_RMW_XOR);
	CHECK_U64(inst->order, IR_ORDER_ACQ_REL);
	v_cmpxchg = ir_emit_cmpxchg(&builder, IR_I8, ir_opd_vreg(v_slot), ir_opd_vreg(v_slot), ir_opd_imm(9), IR_ORDER_SEQ_CST, IR_ORDER_ACQUIRE);
	inst = expect_inst(entry, index++, IR_CMPXCHG, IR_I8, v_cmpxchg);
	CHECK_U64(inst->order, IR_ORDER_SEQ_CST);
	CHECK_U64(inst->failure_order, IR_ORDER_ACQUIRE);
	CHECK_U64(inst->a[2].u.imm, 9);
	CHECK_U64(ir_vreg_type(func, v_cmpxchg), IR_I32);
	ir_emit_fence(&builder, IR_ORDER_SEQ_CST, 0);
	inst = expect_inst(entry, index++, IR_FENCE, IR_VOID, 0);
	CHECK_U64(inst->flags, 0);
	ir_emit_fence(&builder, IR_ORDER_ACQUIRE, 1);
	inst = expect_inst(entry, index++, IR_FENCE, IR_VOID, 0);
	CHECK_U64(inst->flags, IR_FLAG_SIGNAL_FENCE);
	CHECK_U64(inst->order, IR_ORDER_ACQUIRE);

	/* A call with a scalar result gets a register; one that returns a void or an aggregate gets none. */
	call = ir_call_new(&module, 2);
	call->callee = ir_opd_global(ir_symbol_get(&module, "callee", IR_SYM_FUNCTION), 0);
	call->args[0].value = ir_opd_imm(1);
	call->args[0].type = IR_I32;
	call->args[1].value = ir_opd_vreg(v_slot);
	call->args[1].type = IR_I64;
	call->ret_type = IR_I32;
	v_call = ir_emit_call(&builder, call);
	inst = expect_inst(entry, index++, IR_CALL, IR_I32, v_call);
	CHECK(inst->call == call);
	CHECK_U64(call->fixed_count, 2);
	CHECK_U64(ir_vreg_type(func, v_call), IR_I32);
	call = ir_call_new(&module, 0);
	call->callee = ir_opd_vreg(v_slot);
	call->ret_type = IR_VOID;
	CHECK_U64(ir_emit_call(&builder, call), 0);
	expect_inst(entry, index++, IR_CALL, IR_VOID, 0);
	call = ir_call_new(&module, 0);
	call->callee = ir_opd_vreg(v_slot);
	call->ret_type = IR_BLK;
	call->ret_agg = agg;
	call->ret_address = ir_opd_vreg(v_slot);
	CHECK_U64(ir_emit_call(&builder, call), 0);
	expect_inst(entry, index++, IR_CALL, IR_BLK, 0);

	/* Variable arguments: a scalar fetch gives a register, an aggregate fetch copies and gives none. */
	ir_emit_vastart(&builder, ir_opd_vreg(v_slot));
	expect_inst(entry, index++, IR_VASTART, IR_VOID, 0);
	v_vaarg = ir_emit_vaarg(&builder, IR_F64, ir_opd_vreg(v_slot), ir_opd_none(), NULL);
	inst = expect_inst(entry, index++, IR_VAARG, IR_F64, v_vaarg);
	CHECK_U64(inst->a[1].kind, IR_OPD_NONE);
	v_blk = ir_emit_vaarg(&builder, IR_BLK, ir_opd_vreg(v_slot), ir_opd_vreg(v_slot), agg);
	CHECK_U64(v_blk, 0);
	inst = expect_inst(entry, index++, IR_VAARG, IR_BLK, 0);
	CHECK(inst->agg == agg);
	CHECK_U64(inst->a[1].u.vreg, v_slot);
	ir_emit_vacopy(&builder, ir_opd_vreg(v_slot), ir_opd_vreg(v_slot));
	expect_inst(entry, index++, IR_VACOPY, IR_VOID, 0);
	ir_emit_vaend(&builder, ir_opd_vreg(v_slot));
	expect_inst(entry, index++, IR_VAEND, IR_VOID, 0);

	/* The conditional branch names both blocks by number. */
	ir_emit_cbr(&builder, ir_opd_vreg(v_icmp), other, entry);
	inst = expect_inst(entry, index++, IR_CBR, IR_VOID, 0);
	CHECK_U64(inst->a[1].kind, IR_OPD_BLOCK);
	CHECK_U64(inst->a[1].u.block, 1);
	CHECK_U64(inst->a[2].u.block, 0);
	CHECK_U64(ir_inst_count(entry), index);

	/* The other block ends with each of the remaining terminators in turn: br, switch, ret, unreachable. */
	ir_builder_set_block(&builder, other);
	ir_emit_br(&builder, entry);
	inst = expect_inst(other, 0, IR_BR, IR_VOID, 0);
	CHECK_U64(inst->a[0].u.block, 0);

	table = ir_switch_new(&module, 1);
	table->cases[0].value = 3;
	table->cases[0].block = 1;
	table->default_block = 0;
	other = ir_block_new(func);
	ir_builder_set_block(&builder, other);
	ir_emit_switch(&builder, IR_I32, ir_opd_vreg(v_add), table);
	inst = expect_inst(other, 0, IR_SWITCH, IR_I32, 0);
	CHECK(inst->switch_table == table);

	other = ir_block_new(func);
	ir_builder_set_block(&builder, other);
	ir_emit_ret(&builder, ir_opd_none());
	inst = expect_inst(other, 0, IR_RET, IR_VOID, 0);
	CHECK_U64(inst->a[0].kind, IR_OPD_NONE);

	other = ir_block_new(func);
	ir_builder_set_block(&builder, other);
	ir_emit_unreachable(&builder);
	expect_inst(other, 0, IR_UNREACHABLE, IR_VOID, 0);

	ir_module_free(&module);
}

/* Checks builder closes block. */
static void
test_builder_closes_block(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *first;
	struct ir_block *second;
	struct ir_inst *inst;
	struct ir_inst *terminator;
	struct ir_switch *table;
	struct ir_operand cond;
	ir_vreg value;
	uint32_t function;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, function, IR_VOID, NULL, 0);
	first = ir_block_new(func);
	second = ir_block_new(func);
	ir_builder_init(&builder, &module, func);

	/* A new builder has no current block, no location and points at its module and function. */
	CHECK(builder.module == &module);
	CHECK(builder.func == func);
	CHECK(builder.block == NULL);
	CHECK(builder.loc.file == NULL);
	CHECK_U64(builder.loc.line, 0);

	/* Instructions that are not terminators keep the block open and carry the builder's location. */
	ir_builder_set_block(&builder, first);
	CHECK(builder.block == first);
	builder.loc.file = "f.c";
	builder.loc.line = 12;
	builder.loc.column = 5;
	value = ir_emit_const(&builder, IR_I32, 1, 0);
	CHECK(builder.block == first);
	CHECK(ir_block_terminator(first) == NULL);
	inst = ir_inst_at(first, 0);
	CHECK_STR(inst->loc.file, "f.c");
	CHECK_U64(inst->loc.line, 12);
	CHECK_U64(inst->loc.column, 5);

	/* A later instruction takes the location current when it is emitted. */
	builder.loc.line = 13;
	ir_emit_unary(&builder, IR_NEG, IR_I32, ir_opd_vreg(value));
	CHECK_U64(ir_inst_at(first, 1)->loc.line, 13);
	CHECK_U64(ir_inst_at(first, 0)->loc.line, 12);

	/* ir_emit appends a zero-filled instruction without a result and with the location. */
	inst = ir_emit(&builder, IR_COPY, IR_I8);
	CHECK_U64(inst->op, IR_COPY);
	CHECK_U64(inst->type, IR_I8);
	CHECK_U64(inst->result, 0);
	CHECK_U64(inst->a[0].kind, IR_OPD_NONE);
	CHECK_U64(inst->loc.line, 13);
	CHECK_U64(ir_inst_count(first), 3);
	CHECK_U64(func->vreg_count, 2);

	/* The branch closes the block: the builder lets go of it and the block reports the terminator. */
	ir_emit_br(&builder, second);
	CHECK(builder.block == NULL);
	terminator = ir_block_terminator(first);
	CHECK(terminator != NULL);
	CHECK_U64(terminator->op, IR_BR);
	CHECK(terminator == ir_inst_at(first, 3));
	CHECK_U64(ir_inst_count(first), 4);

	/* Each other terminator also closes the block it ends. */
	ir_builder_set_block(&builder, second);
	cond = ir_opd_vreg(value);
	ir_emit_cbr(&builder, cond, first, second);
	CHECK(builder.block == NULL);
	CHECK_U64(ir_block_terminator(second)->op, IR_CBR);

	second = ir_block_new(func);
	table = ir_switch_new(&module, 0);
	ir_builder_set_block(&builder, second);
	ir_emit_switch(&builder, IR_I32, cond, table);
	CHECK(builder.block == NULL);
	CHECK_U64(ir_block_terminator(second)->op, IR_SWITCH);

	second = ir_block_new(func);
	ir_builder_set_block(&builder, second);
	ir_emit_ret(&builder, ir_opd_none());
	CHECK(builder.block == NULL);
	CHECK_U64(ir_block_terminator(second)->op, IR_RET);

	second = ir_block_new(func);
	ir_builder_set_block(&builder, second);
	ir_emit_unreachable(&builder);
	CHECK(builder.block == NULL);
	CHECK_U64(ir_block_terminator(second)->op, IR_UNREACHABLE);

	ir_module_free(&module);
}

/* Checks switch sorts cases. */
static void
test_switch_sorts_cases(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *block;
	struct ir_switch *table;
	struct ir_inst *inst;
	uint32_t function;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, function, IR_VOID, NULL, 0);
	block = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, block);

	/* A new table has zeroed cases. */
	table = ir_switch_new(&module, 5);
	CHECK_U64(table->case_count, 5);
	CHECK_U64(table->cases[4].value, 0);
	CHECK_U64(table->cases[4].block, 0);
	CHECK_U64(table->default_block, 0);

	/* Emission sorts the cases by unsigned value, and each target block moves with its value. */
	table->cases[0].value = 5;
	table->cases[0].block = 10;
	table->cases[1].value = BITS64(0, 0xFFFFFFFFUL);
	table->cases[1].block = 11;
	table->cases[2].value = 1;
	table->cases[2].block = 12;
	table->cases[3].value = BITS64(0x80000000UL, 0);
	table->cases[3].block = 13;
	table->cases[4].value = 300;
	table->cases[4].block = 14;
	table->default_block = 7;
	ir_emit_switch(&builder, IR_I64, ir_opd_imm(0), table);
	inst = ir_block_terminator(block);
	CHECK(inst->switch_table == table);
	CHECK_U64(table->cases[0].value, 1);
	CHECK_U64(table->cases[0].block, 12);
	CHECK_U64(table->cases[1].value, 5);
	CHECK_U64(table->cases[1].block, 10);
	CHECK_U64(table->cases[2].value, 300);
	CHECK_U64(table->cases[2].block, 14);
	CHECK_U64(table->cases[3].value, BITS64(0, 0xFFFFFFFFUL));
	CHECK_U64(table->cases[3].block, 11);
	CHECK_U64(table->cases[4].value, BITS64(0x80000000UL, 0));
	CHECK_U64(table->cases[4].block, 13);
	CHECK_U64(table->default_block, 7);

	/* An empty table and a one-case table are accepted. */
	block = ir_block_new(func);
	ir_builder_set_block(&builder, block);
	table = ir_switch_new(&module, 0);
	ir_emit_switch(&builder, IR_I32, ir_opd_imm(0), table);
	CHECK_U64(table->case_count, 0);

	block = ir_block_new(func);
	ir_builder_set_block(&builder, block);
	table = ir_switch_new(&module, 1);
	table->cases[0].value = 9;
	ir_emit_switch(&builder, IR_I32, ir_opd_imm(0), table);
	CHECK_U64(table->cases[0].value, 9);

	ir_module_free(&module);
}

/* Checks type helpers. */
static void
test_type_helpers(void)
{
	unsigned op;
	unsigned other;
	unsigned terminators;
	unsigned expected;
	enum ir_type type;
	const char *name;
	const char *other_name;
	static const unsigned sizes[10] = { 0, 1, 2, 4, 8, 4, 8, 16, 16, 0 };
	static const char *const names[10] = { "void", "i8", "i16", "i32", "i64", "f32", "f64", "f80", "f128", "blk" };
	static const char *const conditions[16] = {
		"eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge",
		"feq", "fne", "flt", "fle", "fgt", "fge"
	};
	static const char *const orders[6] = { "relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst" };
	static const char *const rmws[6] = { "xchg", "add", "sub", "and", "or", "xor" };

	/* Sizes, integer and float classes and names of the ten types, from the type table. */
	for (type = IR_VOID; type <= IR_BLK; type = (enum ir_type)(type + 1)) {
		CHECK_U64(ir_type_size(type), sizes[type]);
		CHECK_STR(ir_type_name(type), names[type]);
		expected = 0;
		if (type >= IR_I8 && type <= IR_I64)
			expected = 1;

		CHECK_U64(ir_type_is_int(type), expected);
		expected = 0;
		if (type >= IR_F32 && type <= IR_F128)
			expected = 1;

		CHECK_U64(ir_type_is_float(type), expected);
	}

	/* The names of the 16 conditions, 6 orders and 6 read-modify-write operations. */
	for (op = 0; op < 16; op++)
		CHECK_STR(ir_cond_name((enum ir_cond)op), conditions[op]);
	for (op = 0; op < 6; op++) {
		CHECK_STR(ir_order_name((enum ir_memory_order)op), orders[op]);
		CHECK_STR(ir_rmw_name((enum ir_rmw_op)op), rmws[op]);
	}

	/* Spot names at both ends and in the middle of the operation table fix its alignment with the enum. */
	CHECK_STR(ir_op_name(IR_COPY), "copy");
	CHECK_STR(ir_op_name(IR_ADD), "add");
	CHECK_STR(ir_op_name(IR_ASHR), "ashr");
	CHECK_STR(ir_op_name(IR_FNEG), "fneg");
	CHECK_STR(ir_op_name(IR_ICMP), "icmp");
	CHECK_STR(ir_op_name(IR_FPTRUNC), "fptrunc");
	CHECK_STR(ir_op_name(IR_LOAD), "load");
	CHECK_STR(ir_op_name(IR_STACKRESTORE), "stackrestore");
	CHECK_STR(ir_op_name(IR_ATOMIC_LOAD), "atomic.load");
	CHECK_STR(ir_op_name(IR_ATOMIC_STORE), "atomic.store");
	CHECK_STR(ir_op_name(IR_ATOMIC_RMW), "atomic.rmw");
	CHECK_STR(ir_op_name(IR_CMPXCHG), "cmpxchg");
	CHECK_STR(ir_op_name(IR_FENCE), "fence");
	CHECK_STR(ir_op_name(IR_CALL), "call");
	CHECK_STR(ir_op_name(IR_VAEND), "vaend");
	CHECK_STR(ir_op_name(IR_ASM), "asm");
	CHECK_STR(ir_op_name(IR_BR), "br");
	CHECK_STR(ir_op_name(IR_UNREACHABLE), "unreachable");

	/* Every operation has a name of its own, and exactly five operations terminate a block. */
	terminators = 0;
	for (op = 0; op <= (unsigned)IR_UNREACHABLE; op++) {
		name = ir_op_name((enum ir_op)op);
		CHECK(name != NULL);
		for (other = 0; other < op; other++) {
			other_name = ir_op_name((enum ir_op)other);
			CHECK(strcmp(name, other_name) != 0);
		}

		if (ir_op_is_terminator((enum ir_op)op))
			terminators++;
	}

	CHECK_U64(terminators, 5);
	CHECK_U64(ir_op_is_terminator(IR_BR), 1);
	CHECK_U64(ir_op_is_terminator(IR_CBR), 1);
	CHECK_U64(ir_op_is_terminator(IR_SWITCH), 1);
	CHECK_U64(ir_op_is_terminator(IR_RET), 1);
	CHECK_U64(ir_op_is_terminator(IR_UNREACHABLE), 1);
	CHECK_U64(ir_op_is_terminator(IR_CALL), 0);
	CHECK_U64(ir_op_is_terminator(IR_VAEND), 0);
	CHECK_U64(ir_op_is_terminator(IR_ASM), 0);
	CHECK_U64(ir_op_is_terminator(IR_ADD), 0);
}

/*
 * Checks the IR type of an address: the target's pointer width decides, and
 * the builder gives the address-producing operations a register of it.
 */
static void
test_pointer_type(void)
{
	struct pointer_case {
		const struct zc_target *target;
		enum ir_type pointer;
	};
	static const struct pointer_case cases[] = {
		{ &zc_target_x86_64, IR_I64 },
		{ &zc_target_arm64, IR_I64 },
		{ &zc_target_riscv64, IR_I64 },
		{ &zc_target_ppc64, IR_I64 },
		{ &zc_target_i386, IR_I32 },
		{ &zc_target_ppc32, IR_I32 },
		{ &zc_target_m68k, IR_I32 }
	};
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_inst *inst;
	struct ir_block *block;
	uint32_t function;
	ir_vreg slot_register;
	ir_vreg global_register;
	ir_vreg alloca_register;
	ir_vreg save_register;
	size_t index;

	zc_diag_init(&diag, "test_ir_core", stderr);
	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		ir_module_init(&module, cases[index].target, &diag);
		CHECK_I64(ir_pointer_type(&module), cases[index].pointer);

		/* The four address-producing operations take the pointer type for the instruction and the register. */
		function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
		func = ir_func_new(&module, function, IR_VOID, NULL, 0);
		block = ir_block_new(func);
		ir_builder_init(&builder, &module, func);
		ir_builder_set_block(&builder, block);
		slot_register = ir_emit_slotaddr(&builder, ir_slot_new(func, 8, 8, NULL));
		global_register = ir_emit_globaladdr(&builder, function, 4);
		alloca_register = ir_emit_alloca(&builder, ir_opd_imm(8), 8);
		save_register = ir_emit_stacksave(&builder);
		CHECK_I64(ir_vreg_type(func, slot_register), cases[index].pointer);
		CHECK_I64(ir_vreg_type(func, global_register), cases[index].pointer);
		CHECK_I64(ir_vreg_type(func, alloca_register), cases[index].pointer);
		CHECK_I64(ir_vreg_type(func, save_register), cases[index].pointer);
		inst = ir_inst_at(block, 0);
		CHECK_I64(inst->type, cases[index].pointer);
		inst = ir_inst_at(block, 1);
		CHECK_I64(inst->type, cases[index].pointer);
		inst = ir_inst_at(block, 2);
		CHECK_I64(inst->type, cases[index].pointer);
		inst = ir_inst_at(block, 3);
		CHECK_I64(inst->type, cases[index].pointer);
		ir_module_free(&module);
	}
}

/* Checks an inline assembly statement: its shape, its operand positions and its copy. */
static void
test_inline_asm(void)
{
	static const char *const names[] = { "rbx", "xmm1" };
	struct zc_diag diag;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *entry;
	struct ir_asm *inline_asm;
	struct ir_inst *inst;
	struct ir_inst copy;
	uint32_t function;
	ir_vreg first;
	ir_vreg second;

	zc_diag_init(&diag, "test_ir_core", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	function = ir_symbol_get(&module, "f", IR_SYM_FUNCTION);
	func = ir_func_new(&module, function, IR_VOID, NULL, 1);
	entry = ir_block_new(func);
	ir_builder_init(&builder, &module, func);
	ir_builder_set_block(&builder, entry);
	first = ir_emit_const(&builder, IR_I32, 5, 0);
	second = ir_emit_const(&builder, IR_I32, 6, 0);

	/* An asm of two operands and two clobbers: an output and an input. */
	inline_asm = ir_asm_new(&module, 2, 2);
	CHECK_U64(inline_asm->operand_count, 2);
	CHECK_U64(inline_asm->clobber_count, 2);
	CHECK(inline_asm->operands != NULL);
	CHECK(inline_asm->clobbers != NULL);
	inline_asm->text = "nop";
	inline_asm->flags = IR_ASM_MEMORY;
	inline_asm->output_count = 1;
	inline_asm->operands[0].letter = 'r';
	inline_asm->operands[0].flags = IR_ASM_OPD_OUT;
	inline_asm->operands[0].type = IR_I32;
	inline_asm->operands[0].value = ir_opd_vreg(first);
	inline_asm->operands[1].letter = 'r';
	inline_asm->operands[1].flags = 0;
	inline_asm->operands[1].type = IR_I32;
	inline_asm->operands[1].value = ir_opd_vreg(second);
	inline_asm->clobbers[0] = names[0];
	inline_asm->clobbers[1] = names[1];
	ir_emit_asm(&builder, inline_asm, IR_FLAG_VOLATILE);

	/* The statement has no result, keeps its flags, and is not a terminator. */
	inst = expect_inst(entry, ir_inst_count(entry) - 1, IR_ASM, IR_VOID, 0);
	CHECK_U64(inst->flags, IR_FLAG_VOLATILE);
	CHECK(inst->inline_asm == inline_asm);

	/* The operand positions are the three inline ones, then the value of every asm operand in order. */
	CHECK_U64(ir_inst_operand_count(inst), 5);
	CHECK(ir_inst_operand_at(inst, 0) == &inst->a[0]);
	CHECK(ir_inst_operand_at(inst, 2) == &inst->a[2]);
	CHECK(ir_inst_operand_at(inst, 3) == &inline_asm->operands[0].value);
	CHECK(ir_inst_operand_at(inst, 4) == &inline_asm->operands[1].value);

	/* A copy has its own operand array with the same values; the text and the clobbers are shared. */
	memset(&copy, 0, sizeof(copy));
	ir_inst_copy(&module, &copy, inst);
	CHECK_U64(copy.op, IR_ASM);
	CHECK_U64(copy.flags, IR_FLAG_VOLATILE);
	CHECK(copy.inline_asm != NULL);
	CHECK(copy.inline_asm != inline_asm);
	CHECK(copy.inline_asm->operands != inline_asm->operands);
	CHECK_U64(copy.inline_asm->operand_count, 2);
	CHECK_U64(copy.inline_asm->output_count, 1);
	CHECK_U64(copy.inline_asm->flags, IR_ASM_MEMORY);
	CHECK_U64(copy.inline_asm->operands[0].value.kind, inline_asm->operands[0].value.kind);
	CHECK_U64(copy.inline_asm->operands[0].value.u.vreg, first);
	CHECK_U64(copy.inline_asm->operands[1].value.u.vreg, second);
	CHECK_STR(copy.inline_asm->text, "nop");
	CHECK_STR(copy.inline_asm->clobbers[1], "xmm1");

	/* Changing the copy's operand leaves the original alone. */
	copy.inline_asm->operands[0].value = ir_opd_vreg(second);
	CHECK_U64(inline_asm->operands[0].value.u.vreg, first);

	/* An asm with no operands and no clobbers has no arrays. */
	inline_asm = ir_asm_new(&module, 0, 0);
	CHECK(inline_asm->operands == NULL);
	CHECK(inline_asm->clobbers == NULL);

	ir_module_free(&module);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_module_init_free();
	test_symbol_get_find();
	test_symbol_order();
	test_data_new_and_reloc();
	test_agg_sort_and_drop_large();
	test_func_vreg_slot_param();
	test_builder_emit_all_ops();
	test_builder_closes_block();
	test_switch_sorts_cases();
	test_type_helpers();
	test_pointer_type();
	test_inline_asm();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_core");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
