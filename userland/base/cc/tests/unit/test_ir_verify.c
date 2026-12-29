/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR rules V1 to V25, each with a passing and a breaking example.
 *
 * Every test builds a small module with the builder, checks that it passes,
 * then breaks one thing (usually by writing a field the builder would have
 * filled correctly) and checks that the verifier reports that rule's number
 * in its diagnostic, counts an error and returns -1.  The diagnostics go to
 * a temporary file that the test reads back.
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

/*
 * One module under test: its diagnostic sink with the file it writes to, a
 * function "f" with one I32 parameter (register 1) and an entry block that
 * the builder appends to.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *entry;
	uint32_t function;
	char text[16384];
};

/*
 * Opens a fixture on target with a function of ret_type.
 */
static void
fixture_open(struct fixture *f, const struct zc_target *target, enum ir_type ret_type, int variadic)
{
	/* The sink writes to a temporary file so that the test can read the messages back. */
	f->log = tmpfile();
	zc_diag_init(&f->diag, "test_ir_verify", f->log);
	ir_module_init(&f->module, target, &f->diag);

	/* The function under test, with a parameter in register 1 and an entry block. */
	f->function = ir_symbol_get(&f->module, "f", IR_SYM_FUNCTION);
	f->func = ir_func_new(&f->module, f->function, ret_type, NULL, variadic);
	ir_param_add(f->func, IR_I32, NULL);
	f->entry = ir_block_new(f->func);
	ir_builder_init(&f->builder, &f->module, f->func);
	ir_builder_set_block(&f->builder, f->entry);
}

/*
 * Opens the usual fixture: x86_64, a function returning I32, not variadic.
 */
static void
fixture_open_default(struct fixture *f)
{
	/* Most rules do not depend on the target or the function's type. */
	fixture_open(f, &zc_target_x86_64, IR_I32, 0);
}

/*
 * Closes a fixture and frees its module.
 */
static void
fixture_close(struct fixture *f)
{
	/* Frees the module first; its free does not write diagnostics. */
	ir_module_free(&f->module);
	fclose(f->log);
}

/*
 * Ends the entry block with a return that suits the function, if it is still open.
 */
static void
finish(struct fixture *f)
{
	/* A block that already ends keeps its terminator. */
	if (f->builder.block == NULL)
		return;

	/* A void function returns nothing; any other returns the integer 0. */
	if (f->func->ret_type == IR_VOID)
		ir_emit_ret(&f->builder, ir_opd_none());
	else
		ir_emit_ret(&f->builder, ir_opd_imm(0));
}

/*
 * Runs the verifier and keeps its diagnostics in the fixture; returns its status.
 */
static int
run_verify(struct fixture *f)
{
	int status;
	long size;

	/* Overwrites the log from its start so that only this run's messages are in it. */
	rewind(f->log);
	f->diag.error_count = 0;
	status = ir_verify(&f->module, &f->diag);
	fflush(f->log);

	/* Reads back what the run wrote. */
	size = ftell(f->log);
	if (size < 0 || size >= (long)sizeof(f->text))
		size = (long)sizeof(f->text) - 1;

	rewind(f->log);
	size = (long)fread(f->text, 1, (size_t)size, f->log);
	f->text[size] = '\0';

	/* Reports the verifier's own answer. */
	return status;
}

/*
 * Tells whether the module passes: status 0, no error counted, no message.
 */
static int
is_clean(struct fixture *f)
{
	int status;

	/* A clean run writes nothing. */
	status = run_verify(f);
	if (status != 0) {
		printf("unexpected diagnostics:\n%s", f->text);
		return 0;
	}

	if (f->diag.error_count != 0)
		return 0;

	if (f->text[0] != '\0')
		return 0;

	/* Succeeded: the module is clean. */
	return 1;
}

/*
 * Tells whether the module fails with a diagnostic of the named rule.
 */
static int
has_rule(struct fixture *f, const char *rule)
{
	char needle[32];
	int status;

	/* The message begins "IR verify <rule>:". */
	sprintf(needle, "IR verify %s:", rule);
	status = run_verify(f);
	if (status != -1) {
		printf("expected %s but the module passed\n", rule);
		return 0;
	}

	if (f->diag.error_count == 0)
		return 0;

	if (strstr(f->text, needle) == NULL) {
		printf("expected %s, got:\n%s", rule, f->text);
		return 0;
	}

	/* Succeeded: the rule's diagnostic is present. */
	return 1;
}

/*
 * Returns the last instruction of the entry block.
 */
static struct ir_inst *
last_inst(struct fixture *f)
{
	/* The newest instruction is the one at the end of the list. */
	return ir_inst_at(f->entry, ir_inst_count(f->entry) - 1);
}

/*
 * Appends a raw instruction (no result, no operands) to the entry block.
 */
static struct ir_inst *
raw(struct fixture *f, enum ir_op op, enum ir_type type)
{
	/* The builder checks only the block state; the test fills the fields. */
	return ir_emit(&f->builder, op, type);
}

/*
 * Makes a one-slot function body fragment: the address of a new slot.
 */
static ir_vreg
slot_address(struct fixture *f)
{
	uint32_t slot;

	/* A 16-byte slot whose address escapes (the default). */
	slot = ir_slot_new(f->func, 16, 8, NULL);
	return ir_emit_slotaddr(&f->builder, slot);
}

/* Checks v01 names. */
static void
test_v01_names(void)
{
	struct fixture f;
	struct ir_symbol *symbol;
	uint32_t other;
	const char *saved;

	/* A module with a function and an object passes. */
	fixture_open_default(&f);
	other = ir_symbol_get(&f.module, "g", IR_SYM_OBJECT);
	finish(&f);
	CHECK(is_clean(&f));

	/* An empty name breaks V1. */
	symbol = ir_symbol_at(&f.module, other);
	saved = symbol->name;
	symbol->name = "";
	CHECK(has_rule(&f, "V1"));

	/* A name that finds another symbol (a duplicate of "f") breaks V1. */
	symbol->name = "f";
	CHECK(has_rule(&f, "V1"));

	/* A name the table does not know breaks V1. */
	symbol->name = "unknown";
	CHECK(has_rule(&f, "V1"));
	symbol->name = saved;
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/* Checks v02 symbol kinds. */
static void
test_v02_symbol_kinds(void)
{
	struct fixture f;
	struct ir_symbol *function;
	struct ir_symbol *object;
	uint32_t function_number;
	uint32_t object_number;
	struct ir_data *data;

	fixture_open_default(&f);
	function_number = ir_symbol_get(&f.module, "h", IR_SYM_FUNCTION);
	object_number = ir_symbol_get(&f.module, "o", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, object_number, 8, 8);
	finish(&f);

	/* A declared function and a defined object with data pass. */
	CHECK(is_clean(&f));
	function = ir_symbol_at(&f.module, function_number);
	object = ir_symbol_at(&f.module, object_number);

	/* A function marked defined with no body breaks V2. */
	function->defined = 1;
	CHECK(has_rule(&f, "V2"));
	function->defined = 0;

	/* A function with data breaks V2. */
	function->data = data;
	CHECK(has_rule(&f, "V2"));
	function->data = NULL;

	/* An object with a function body breaks V2. */
	object->func = f.func;
	CHECK(has_rule(&f, "V2"));
	object->func = NULL;

	/* A defined object without data breaks V2. */
	object->data = NULL;
	CHECK(has_rule(&f, "V2"));
	object->data = data;

	/* A body that belongs to another symbol breaks V2. */
	f.func->symbol = object_number;
	CHECK(has_rule(&f, "V2"));
	f.func->symbol = f.function;

	/* Data on an undefined object breaks V2. */
	object->defined = 0;
	CHECK(has_rule(&f, "V2"));
	object->defined = 1;
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/* Checks v03 data. */
static void
test_v03_data(void)
{
	struct fixture f;
	uint32_t table;
	struct ir_data *data;
	struct ir_data_reloc *reloc;

	fixture_open_default(&f);
	table = ir_symbol_get(&f.module, "t", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, table, 24, 8);
	finish(&f);

	/* An empty image (zero-filled) passes. */
	CHECK(is_clean(&f));

	/* An image of exactly the size, with pointers inside it that do not overlap, passes. */
	zc_buf_zero(&data->bytes, 24);
	ir_data_add_reloc(&f.module, data, 0, f.function, 0);
	ir_data_add_reloc(&f.module, data, 8, table, -8);
	ir_data_add_reloc(&f.module, data, 16, f.function, 4);
	CHECK(is_clean(&f));

	/* An image of another length breaks V3. */
	zc_buf_reset(&data->bytes);
	zc_buf_zero(&data->bytes, 8);
	CHECK(has_rule(&f, "V3"));
	zc_buf_zero(&data->bytes, 16);
	CHECK(is_clean(&f));

	/* A pointer that runs past the end breaks V3. */
	reloc = zc_vec_at(&data->relocs, 2);
	reloc->offset = 17;
	CHECK(has_rule(&f, "V3"));
	reloc->offset = 25;
	CHECK(has_rule(&f, "V3"));
	reloc->offset = 16;

	/* A pointer against a missing symbol breaks V3. */
	reloc->symbol = 9999;
	CHECK(has_rule(&f, "V3"));
	reloc->symbol = f.function;

	/* Two pointers that share bytes break V3. */
	reloc->offset = 12;
	CHECK(has_rule(&f, "V3"));
	reloc->offset = 16;
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/* Checks v04 align. */
static void
test_v04_align(void)
{
	struct fixture f;
	struct ir_symbol *object;
	uint32_t number;
	ir_vreg address;
	struct ir_call *call;
	const struct ir_agg *agg;
	struct ir_agg *mutable_agg;
	struct ir_agg_leaf leaf;

	/* An object with a bad alignment breaks V4. */
	fixture_open_default(&f);
	number = ir_symbol_get(&f.module, "o", IR_SYM_OBJECT);
	ir_data_new(&f.module, number, 4, 4);
	finish(&f);
	CHECK(is_clean(&f));
	object = ir_symbol_at(&f.module, number);
	object->align = 3;
	CHECK(has_rule(&f, "V4"));
	object->align = 0;
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	/* A slot with a bad alignment breaks V4. */
	fixture_open_default(&f);
	ir_slot_new(f.func, 4, 3, NULL);
	finish(&f);
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_slot_new(f.func, 4, 0, NULL);
	finish(&f);
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	/* A load or store with alignment 0 passes (natural alignment), with 3 breaks V4. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 0, 0, 0);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 4, ir_opd_imm(1), 4, 0);
	finish(&f);
	CHECK(is_clean(&f));
	ir_inst_at(f.entry, 2)->align = 3;
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 0, 3, 0);
	finish(&f);
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	/* A block copy, a fill and an alloca need an alignment of at least 1. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_memcpy(&f.builder, ir_opd_vreg(address), ir_opd_vreg(address), 4, 1);
	ir_emit_memset(&f.builder, ir_opd_vreg(address), ir_opd_imm(0), 4, 4);
	ir_emit_alloca(&f.builder, ir_opd_imm(8), 16);
	finish(&f);
	CHECK(is_clean(&f));
	ir_inst_at(f.entry, 1)->align = 0;
	CHECK(has_rule(&f, "V4"));
	ir_inst_at(f.entry, 1)->align = 1;
	ir_inst_at(f.entry, 2)->align = 6;
	CHECK(has_rule(&f, "V4"));
	ir_inst_at(f.entry, 2)->align = 4;
	ir_inst_at(f.entry, 3)->align = 0;
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);

	/* An aggregate layout with a bad alignment breaks V4. */
	fixture_open_default(&f);
	memset(&leaf, 0, sizeof(leaf));
	leaf.offset = 0;
	leaf.type = IR_I64;
	agg = ir_agg_new(&f.module, 8, 8, 1, &leaf);
	address = slot_address(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION), 0);
	call->args[0].value = ir_opd_vreg(address);
	call->args[0].type = IR_BLK;
	call->args[0].agg = agg;
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	mutable_agg = (struct ir_agg *)agg;
	mutable_agg->align = 5;
	CHECK(has_rule(&f, "V4"));
	fixture_close(&f);
}

/* Checks v05 terminators. */
static void
test_v05_terminators(void)
{
	struct fixture f;
	struct ir_block *second;
	struct ir_block *unreachable_block;
	struct ir_inst *extra;
	uint32_t other;
	struct ir_func *empty;

	/* Two blocks, an unreachable third one with its own return: all well formed. */
	fixture_open_default(&f);
	second = ir_block_new(f.func);
	unreachable_block = ir_block_new(f.func);
	ir_emit_br(&f.builder, second);
	ir_builder_set_block(&f.builder, second);
	finish(&f);
	ir_builder_set_block(&f.builder, unreachable_block);
	finish(&f);
	CHECK(is_clean(&f));
	CHECK_U64(ir_verify_func(&f.module, f.func, &f.diag), 0);

	/* A block whose last instruction is not a terminator breaks V5. */
	extra = zc_vec_push(&unreachable_block->insts);
	extra->op = IR_FENCE;
	CHECK(has_rule(&f, "V5"));
	CHECK_I64(ir_verify_func(&f.module, f.func, &f.diag), -1);
	fixture_close(&f);

	/* An empty block breaks V5. */
	fixture_open_default(&f);
	ir_block_new(f.func);
	finish(&f);
	CHECK(has_rule(&f, "V5"));
	fixture_close(&f);

	/* A terminator before the end of a block breaks V5. */
	fixture_open_default(&f);
	finish(&f);
	extra = zc_vec_push(&f.entry->insts);
	extra->op = IR_FENCE;
	CHECK(has_rule(&f, "V5"));
	fixture_close(&f);

	/* A function with no blocks breaks V5. */
	fixture_open_default(&f);
	finish(&f);
	other = ir_symbol_get(&f.module, "empty", IR_SYM_FUNCTION);
	empty = ir_func_new(&f.module, other, IR_VOID, NULL, 0);
	CHECK(has_rule(&f, "V5"));
	CHECK_I64(ir_verify_func(&f.module, empty, &f.diag), -1);
	fixture_close(&f);
}

/* Checks v06 ranges. */
static void
test_v06_ranges(void)
{
	struct fixture f;
	struct ir_block *target;
	struct ir_inst *inst;
	ir_vreg value;

	/* A branch to a block that exists passes. */
	fixture_open_default(&f);
	target = ir_block_new(f.func);
	ir_emit_br(&f.builder, target);
	ir_builder_set_block(&f.builder, target);
	finish(&f);
	CHECK(is_clean(&f));

	/* A branch to a block that does not exist breaks V6. */
	ir_inst_at(f.entry, 0)->a[0].u.block = 99;
	CHECK(has_rule(&f, "V6"));
	fixture_close(&f);

	/* An operand register out of range breaks V6 (0 and above the count). */
	fixture_open_default(&f);
	value = ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(1));
	finish(&f);
	CHECK(is_clean(&f));
	inst = ir_inst_at(f.entry, 0);
	inst->a[1] = ir_opd_vreg(77);
	CHECK(has_rule(&f, "V6"));
	inst->a[1] = ir_opd_vreg(0);
	CHECK(has_rule(&f, "V6"));
	inst->a[1] = ir_opd_imm(1);

	/* A result register out of range breaks V6. */
	inst->result = 99;
	CHECK(has_rule(&f, "V6"));
	inst->result = value;
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A slot address of a slot that does not exist breaks V6. */
	fixture_open_default(&f);
	slot_address(&f);
	finish(&f);
	CHECK(is_clean(&f));
	ir_inst_at(f.entry, 0)->slot = 5;
	CHECK(has_rule(&f, "V6"));
	fixture_close(&f);

	/* The address of a symbol that does not exist breaks V6. */
	fixture_open_default(&f);
	ir_emit_globaladdr(&f.builder, f.function, 0);
	finish(&f);
	CHECK(is_clean(&f));
	ir_inst_at(f.entry, 0)->a[0].u.global.symbol = 9999;
	CHECK(has_rule(&f, "V6"));
	fixture_close(&f);

	/* A register table of the wrong size breaks V6. */
	fixture_open_default(&f);
	finish(&f);
	f.func->vreg_count = 5;
	CHECK(has_rule(&f, "V6"));
	fixture_close(&f);
}

/* Checks v07 results. */
static void
test_v07_results(void)
{
	struct fixture f;
	struct ir_inst *inst;
	ir_vreg wide;

	/* An operation with a result of the right type passes. */
	fixture_open_default(&f);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(1));
	finish(&f);
	CHECK(is_clean(&f));

	/* An operation with no result register breaks V7. */
	inst = ir_inst_at(f.entry, 0);
	inst->result = 0;
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* A result register of another type breaks V7. */
	fixture_open_default(&f);
	wide = ir_vreg_new(f.func, IR_I64);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(1));
	ir_inst_at(f.entry, 0)->result = wide;
	finish(&f);
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* A comparison whose result is not an I32 breaks V7. */
	fixture_open_default(&f);
	wide = ir_vreg_new(f.func, IR_I64);
	ir_emit_compare(&f.builder, IR_ICMP, IR_EQ, IR_I32, ir_opd_vreg(1), ir_opd_imm(0));
	ir_inst_at(f.entry, 0)->result = wide;
	finish(&f);
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* An operation that gives no result but names one breaks V7. */
	fixture_open_default(&f);
	slot_address(&f);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(2), 0, ir_opd_imm(0), 4, 0);
	last_inst(&f)->result = 1;
	finish(&f);
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* A return that names a result breaks V7. */
	fixture_open_default(&f);
	finish(&f);
	last_inst(&f)->result = 1;
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* A parameter whose register has another type breaks V7. */
	fixture_open_default(&f);
	finish(&f);
	ir_param_at(f.func, 0)->type = IR_I64;
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);
}

/* Checks v08 operand types. */
static void
test_v08_operand_types(void)
{
	struct fixture f;
	ir_vreg wide;
	ir_vreg narrow;
	ir_vreg address;

	/* Operands of the type the operation needs pass. */
	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 5, 0);
	ir_emit_binary(&f.builder, IR_SHL, IR_I32, ir_opd_vreg(1), ir_opd_vreg(1));
	ir_emit_binary(&f.builder, IR_ROTL, IR_I32, ir_opd_vreg(1), ir_opd_imm(7));
	ir_emit_binary(&f.builder, IR_ROTL, IR_I64, ir_opd_vreg(wide), ir_opd_vreg(wide));
	ir_emit_compare(&f.builder, IR_ICMP, IR_ULT, IR_I64, ir_opd_vreg(wide), ir_opd_vreg(wide));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* ROTL rejects non-I32/I64 types and mismatched operand types. */
	fixture_open_default(&f);
	narrow = ir_emit_const(&f.builder, IR_I16, 5, 0);
	ir_emit_binary(&f.builder, IR_ROTL, IR_I16, ir_opd_vreg(narrow), ir_opd_imm(3));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 5, 0);
	ir_emit_binary(&f.builder, IR_ROTL, IR_I64, ir_opd_vreg(wide), ir_opd_vreg(1));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* An integer operation with an operand of another type breaks V8. */
	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 5, 0);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_vreg(wide));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A shift count of another type breaks V8. */
	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 5, 0);
	ir_emit_binary(&f.builder, IR_SHL, IR_I32, ir_opd_vreg(1), ir_opd_vreg(wide));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A branch condition that is not an I32 breaks V8. */
	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 5, 0);
	ir_emit_cbr(&f.builder, ir_opd_vreg(wide), ir_block_new(f.func), ir_block_new(f.func));
	ir_builder_set_block(&f.builder, ir_block_at(f.func, 1));
	finish(&f);
	ir_builder_set_block(&f.builder, ir_block_at(f.func, 2));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* An address that is not an I64 breaks V8. */
	fixture_open_default(&f);
	ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(1), 0, 4, 0);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A stored value of another type than the store's breaks V8. */
	fixture_open_default(&f);
	address = slot_address(&f);
	narrow = ir_emit_const(&f.builder, IR_I8, 1, 0);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 0, ir_opd_vreg(narrow), 4, 0);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A symbol address where an I32 is needed breaks V8, while an I64 copy of it passes. */
	fixture_open_default(&f);
	ir_emit_copy(&f.builder, IR_I64, ir_opd_global(f.function, 8));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_global(f.function, 0), ir_opd_imm(1));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A missing operand breaks V8. */
	fixture_open_default(&f);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_none());
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A condition of the wrong kind for the comparison breaks V8. */
	fixture_open_default(&f);
	ir_emit_compare(&f.builder, IR_ICMP, IR_FEQ, IR_I32, ir_opd_vreg(1), ir_opd_imm(0));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* An integer operation on a floating type breaks V8. */
	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_F64, 0, 0);
	ir_emit_binary(&f.builder, IR_ADD, IR_F64, ir_opd_vreg(wide), ir_opd_vreg(wide));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A jump with a value where a block is needed breaks V8. */
	fixture_open_default(&f);
	ir_emit_br(&f.builder, f.entry);
	ir_inst_at(f.entry, 0)->a[0] = ir_opd_imm(0);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);
}

/* Checks v09 immediates. */
static void
test_v09_immediates(void)
{
	struct fixture f;
	ir_vreg value;

	/* An immediate in an integer operation passes, whatever bits are above the type's width. */
	fixture_open_default(&f);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(0xFFFFFFFFUL));
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(~(uint64_t)0));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An immediate in a floating operation breaks V9. */
	fixture_open_default(&f);
	value = ir_emit_const(&f.builder, IR_F64, 0, 0);
	ir_emit_binary(&f.builder, IR_FADD, IR_F64, ir_opd_vreg(value), ir_opd_imm(1));
	finish(&f);
	CHECK(has_rule(&f, "V9"));
	fixture_close(&f);

	/* An immediate stored as a floating value breaks V9. */
	fixture_open_default(&f);
	value = slot_address(&f);
	ir_emit_store(&f.builder, IR_F32, ir_opd_vreg(value), 0, ir_opd_imm(0), 4, 0);
	finish(&f);
	CHECK(has_rule(&f, "V9"));
	fixture_close(&f);

	/* An immediate returned from a function that returns a floating value breaks V12 (the return check) and V9 is not used there. */
	fixture_open(&f, &zc_target_x86_64, IR_F64, 0);
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	CHECK(has_rule(&f, "V12"));
	fixture_close(&f);
}

/* Checks v10 conversions. */
static void
test_v10_conversions(void)
{
	struct fixture f;
	ir_vreg f32_value;
	ir_vreg f64_value;

	/* Well formed conversions pass: widening and narrowing integers, int-float, float-float. */
	fixture_open_default(&f);
	f32_value = ir_emit_const(&f.builder, IR_F32, 0, 0);
	f64_value = ir_emit_const(&f.builder, IR_F64, 0, 0);
	ir_emit_convert(&f.builder, IR_TRUNC, IR_I32, IR_I64, ir_opd_imm(1));
	ir_emit_convert(&f.builder, IR_SEXT, IR_I64, IR_I32, ir_opd_vreg(1));
	ir_emit_convert(&f.builder, IR_ZEXT, IR_I16, IR_I8, ir_opd_imm(1));
	ir_emit_convert(&f.builder, IR_SITOFP, IR_F64, IR_I32, ir_opd_vreg(1));
	ir_emit_convert(&f.builder, IR_UITOFP, IR_F32, IR_I64, ir_opd_imm(1));
	ir_emit_convert(&f.builder, IR_FPTOSI, IR_I32, IR_F64, ir_opd_vreg(f64_value));
	ir_emit_convert(&f.builder, IR_FPTOUI, IR_I8, IR_F32, ir_opd_vreg(f32_value));
	ir_emit_convert(&f.builder, IR_FPEXT, IR_F64, IR_F32, ir_opd_vreg(f32_value));
	ir_emit_convert(&f.builder, IR_FPTRUNC, IR_F32, IR_F64, ir_opd_vreg(f64_value));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A sign extension that narrows, a zero extension to the same width, and a truncation that widens break V10. */
	fixture_open_default(&f);
	ir_emit_convert(&f.builder, IR_SEXT, IR_I8, IR_I32, ir_opd_vreg(1));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_emit_convert(&f.builder, IR_ZEXT, IR_I32, IR_I32, ir_opd_vreg(1));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_emit_convert(&f.builder, IR_TRUNC, IR_I64, IR_I32, ir_opd_vreg(1));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	/* A conversion between the wrong classes breaks V10. */
	fixture_open_default(&f);
	f64_value = ir_emit_const(&f.builder, IR_F64, 0, 0);
	ir_emit_convert(&f.builder, IR_SITOFP, IR_F64, IR_F64, ir_opd_vreg(f64_value));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_emit_convert(&f.builder, IR_FPTOSI, IR_I32, IR_I32, ir_opd_vreg(1));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	/* A floating extension that narrows and a truncation that widens break V10. */
	fixture_open_default(&f);
	f64_value = ir_emit_const(&f.builder, IR_F64, 0, 0);
	ir_emit_convert(&f.builder, IR_FPEXT, IR_F32, IR_F64, ir_opd_vreg(f64_value));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	fixture_open_default(&f);
	f32_value = ir_emit_const(&f.builder, IR_F32, 0, 0);
	ir_emit_convert(&f.builder, IR_FPTRUNC, IR_F64, IR_F32, ir_opd_vreg(f32_value));
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	/* F80 belongs to x87 targets and F128 to binary128 targets: each on the other breaks V10, on its own passes. */
	fixture_open(&f, &zc_target_x86_64, IR_I32, 0);
	ir_emit_const(&f.builder, IR_F80, 0, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_I32, 0);
	ir_emit_const(&f.builder, IR_F128, 0, 0);
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);

	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	ir_emit_const(&f.builder, IR_F128, 0, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	ir_emit_const(&f.builder, IR_F80, 0, 0);
	finish(&f);
	CHECK(has_rule(&f, "V10"));
	fixture_close(&f);
}

/* Checks v11 calls. */
static void
test_v11_calls(void)
{
	struct fixture f;
	struct ir_call *call;
	uint32_t callee;
	uint32_t object;
	ir_vreg address;
	struct ir_agg_leaf leaf;
	const struct ir_agg *agg;

	/* A direct variadic call with a scalar result and a register callee call pass. */
	fixture_open_default(&f);
	callee = ir_symbol_get(&f.module, "printf", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 2);
	call->callee = ir_opd_global(callee, 0);
	call->args[0].value = ir_opd_global(f.function, 0);
	call->args[0].type = IR_I64;
	call->args[1].value = ir_opd_vreg(1);
	call->args[1].type = IR_I32;
	call->fixed_count = 1;
	call->variadic = 1;
	call->ret_type = IR_I32;
	ir_emit_call(&f.builder, call);
	address = ir_emit_const(&f.builder, IR_I64, 0, 0);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_vreg(address);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An argument of type void breaks V11. */
	fixture_open_default(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].type = IR_VOID;
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	/* An aggregate argument without a layout breaks V11. */
	fixture_open_default(&f);
	address = slot_address(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].value = ir_opd_vreg(address);
	call->args[0].type = IR_BLK;
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	/* A fixed count above the argument count, and a fixed count short of a call that is not variadic, break V11. */
	fixture_open_default(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].value = ir_opd_imm(1);
	call->args[0].type = IR_I32;
	call->ret_type = IR_VOID;
	call->fixed_count = 2;
	call->variadic = 1;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	fixture_open_default(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].value = ir_opd_imm(1);
	call->args[0].type = IR_I32;
	call->ret_type = IR_VOID;
	call->fixed_count = 0;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	/* An aggregate return needs a layout and a result address. */
	fixture_open_default(&f);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(f.function, 0);
	call->ret_type = IR_BLK;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	fixture_open_default(&f);
	memset(&leaf, 0, sizeof(leaf));
	leaf.offset = 0;
	leaf.type = IR_I64;
	agg = ir_agg_new(&f.module, 8, 8, 1, &leaf);
	address = slot_address(&f);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(f.function, 0);
	call->ret_type = IR_BLK;
	call->ret_agg = agg;
	call->ret_address = ir_opd_vreg(address);
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	call->ret_address = ir_opd_none();
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A callee that is an object, or called at an offset, or a register that is not an I64, breaks V11 or V8. */
	fixture_open_default(&f);
	object = ir_symbol_get(&f.module, "data", IR_SYM_OBJECT);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(object, 0);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	fixture_open_default(&f);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(f.function, 4);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	fixture_open_default(&f);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_vreg(1);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A call whose type differs from its return type breaks V11. */
	fixture_open_default(&f);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(f.function, 0);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	last_inst(&f)->type = IR_I32;
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);

	/* A call instruction without a description breaks V11. */
	fixture_open_default(&f);
	raw(&f, IR_CALL, IR_VOID);
	finish(&f);
	CHECK(has_rule(&f, "V11"));
	fixture_close(&f);
}

/* Checks v12 return. */
static void
test_v12_return(void)
{
	struct fixture f;
	ir_vreg wide;
	const struct ir_agg *agg;
	struct ir_agg_leaf leaf;
	uint32_t function;
	struct ir_func *aggregate_func;

	/* A void function returning nothing passes; with a value it breaks V12. */
	fixture_open(&f, &zc_target_x86_64, IR_VOID, 0);
	ir_emit_ret(&f.builder, ir_opd_none());
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_VOID, 0);
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	CHECK(has_rule(&f, "V12"));
	fixture_close(&f);

	/* A scalar function returning a value of its type passes; without a value or of another type breaks V12. */
	fixture_open_default(&f);
	ir_emit_ret(&f.builder, ir_opd_vreg(1));
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open_default(&f);
	ir_emit_ret(&f.builder, ir_opd_none());
	CHECK(has_rule(&f, "V12"));
	fixture_close(&f);

	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 1, 0);
	ir_emit_ret(&f.builder, ir_opd_vreg(wide));
	CHECK(has_rule(&f, "V12"));
	fixture_close(&f);

	/* An aggregate function returns the address: an I64 passes, an I32 and a missing layout break V12. */
	fixture_open_default(&f);
	finish(&f);
	memset(&leaf, 0, sizeof(leaf));
	leaf.offset = 0;
	leaf.type = IR_I64;
	agg = ir_agg_new(&f.module, 8, 8, 1, &leaf);
	function = ir_symbol_get(&f.module, "agg", IR_SYM_FUNCTION);
	aggregate_func = ir_func_new(&f.module, function, IR_BLK, agg, 0);
	ir_param_add(aggregate_func, IR_I64, NULL);
	ir_param_add(aggregate_func, IR_I32, NULL);
	ir_builder_init(&f.builder, &f.module, aggregate_func);
	ir_builder_set_block(&f.builder, ir_block_new(aggregate_func));
	ir_emit_ret(&f.builder, ir_opd_vreg(1));
	CHECK(is_clean(&f));
	ir_inst_at(ir_block_at(aggregate_func, 0), 0)->a[0] = ir_opd_vreg(2);
	CHECK(has_rule(&f, "V12"));
	ir_inst_at(ir_block_at(aggregate_func, 0), 0)->a[0] = ir_opd_vreg(1);
	aggregate_func->ret_agg = NULL;
	CHECK(has_rule(&f, "V12"));
	fixture_close(&f);
}

/* Checks v13 vastart. */
static void
test_v13_vastart(void)
{
	struct fixture f;
	ir_vreg list;

	/* va_start in a variadic function passes. */
	fixture_open(&f, &zc_target_x86_64, IR_I32, 1);
	list = slot_address(&f);
	ir_emit_vastart(&f.builder, ir_opd_vreg(list));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* va_start in a function that is not variadic breaks V13. */
	fixture_open_default(&f);
	list = slot_address(&f);
	ir_emit_vastart(&f.builder, ir_opd_vreg(list));
	finish(&f);
	CHECK(has_rule(&f, "V13"));
	fixture_close(&f);
}

/* Checks v14 switch. */
static void
test_v14_switch(void)
{
	struct fixture f;
	struct ir_switch *table;
	struct ir_inst *inst;
	struct ir_block *one;
	struct ir_block *two;

	/* A switch with sorted unique cases that fit the type, to blocks that exist, passes. */
	fixture_open_default(&f);
	one = ir_block_new(f.func);
	two = ir_block_new(f.func);
	table = ir_switch_new(&f.module, 3);
	table->cases[0].value = 1;
	table->cases[0].block = 1;
	table->cases[1].value = 7;
	table->cases[1].block = 2;
	table->cases[2].value = 0xFFFFFFFFUL;
	table->cases[2].block = 2;
	table->default_block = 1;
	ir_emit_switch(&f.builder, IR_I32, ir_opd_vreg(1), table);
	ir_builder_set_block(&f.builder, one);
	finish(&f);
	ir_builder_set_block(&f.builder, two);
	finish(&f);
	CHECK(is_clean(&f));
	inst = ir_inst_at(f.entry, 0);

	/* A case value wider than the type breaks V14. */
	table->cases[2].value = (uint64_t)1 << 32;
	CHECK(has_rule(&f, "V14"));
	table->cases[2].value = 0xFFFFFFFFUL;

	/* Cases out of order or equal break V14. */
	table->cases[0].value = 9;
	CHECK(has_rule(&f, "V14"));
	table->cases[0].value = 7;
	CHECK(has_rule(&f, "V14"));
	table->cases[0].value = 1;

	/* A case or default block that does not exist breaks V14. */
	table->cases[1].block = 50;
	CHECK(has_rule(&f, "V14"));
	table->cases[1].block = 2;
	table->default_block = 50;
	CHECK(has_rule(&f, "V14"));
	table->default_block = 1;

	/* A switch on a value of another type than its own, a floating type, or without a table breaks V14 or V8. */
	inst->type = IR_I64;
	CHECK(has_rule(&f, "V8"));
	inst->type = IR_F64;
	CHECK(has_rule(&f, "V14"));
	inst->type = IR_I32;
	inst->switch_table = NULL;
	CHECK(has_rule(&f, "V14"));
	inst->switch_table = table;
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An I8 switch takes values up to 255 only. */
	fixture_open_default(&f);
	one = ir_block_new(f.func);
	table = ir_switch_new(&f.module, 1);
	table->cases[0].value = 255;
	table->cases[0].block = 1;
	table->default_block = 1;
	ir_emit_switch(&f.builder, IR_I8, ir_opd_imm(0), table);
	ir_builder_set_block(&f.builder, one);
	finish(&f);
	CHECK(is_clean(&f));
	table->cases[0].value = 256;
	CHECK(has_rule(&f, "V14"));
	fixture_close(&f);
}

/* Checks v15 defined. */
static void
test_v15_defined(void)
{
	struct fixture f;
	ir_vreg never;
	struct ir_inst *inst;
	struct ir_call *call;

	/* A parameter and an instruction's result are defined; a register may be assigned again. */
	fixture_open_default(&f);
	never = ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(1), ir_opd_imm(1));
	inst = ir_emit(&f.builder, IR_COPY, IR_I32);
	inst->result = never;
	inst->a[0] = ir_opd_vreg(1);
	ir_emit_ret(&f.builder, ir_opd_vreg(never));
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A register that is read but never written breaks V15. */
	fixture_open_default(&f);
	never = ir_vreg_new(f.func, IR_I32);
	ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(never), ir_opd_imm(1));
	finish(&f);
	CHECK(has_rule(&f, "V15"));
	fixture_close(&f);

	/* A register created and never used is fine. */
	fixture_open_default(&f);
	ir_vreg_new(f.func, IR_I32);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A register read only in a call's arguments counts as read. */
	fixture_open_default(&f);
	never = ir_vreg_new(f.func, IR_I32);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].value = ir_opd_vreg(never);
	call->args[0].type = IR_I32;
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(has_rule(&f, "V15"));
	fixture_close(&f);
}

/* Checks v16 slot uses. */
static void
test_v16_slot_uses(void)
{
	struct fixture f;
	uint32_t slot;
	ir_vreg address;
	ir_vreg loaded;

	/* The address of a slot that does not escape, used only to load and store, passes. */
	fixture_open_default(&f);
	slot = ir_slot_new(f.func, 4, 4, "local");
	ir_slot_at(f.func, slot)->address_taken = 0;
	address = ir_emit_slotaddr(&f.builder, slot);
	ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 0, ir_opd_imm(3), 4, 0);
	loaded = ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 0, 4, 0);
	ir_emit_ret(&f.builder, ir_opd_vreg(loaded));
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* The same address stored as a value breaks V16. */
	fixture_open_default(&f);
	slot = ir_slot_new(f.func, 8, 8, "local");
	ir_slot_at(f.func, slot)->address_taken = 0;
	address = ir_emit_slotaddr(&f.builder, slot);
	ir_emit_store(&f.builder, IR_I64, ir_opd_vreg(address), 0, ir_opd_vreg(address), 8, 0);
	finish(&f);
	CHECK(has_rule(&f, "V16"));
	fixture_close(&f);

	/* The same address passed to an arithmetic operation breaks V16. */
	fixture_open_default(&f);
	slot = ir_slot_new(f.func, 8, 8, "local");
	ir_slot_at(f.func, slot)->address_taken = 0;
	address = ir_emit_slotaddr(&f.builder, slot);
	ir_emit_binary(&f.builder, IR_ADD, IR_I64, ir_opd_vreg(address), ir_opd_imm(4));
	finish(&f);
	CHECK(has_rule(&f, "V16"));
	fixture_close(&f);

	/* An address-taken slot may be used any way. */
	fixture_open_default(&f);
	slot = ir_slot_new(f.func, 8, 8, "escaping");
	address = ir_emit_slotaddr(&f.builder, slot);
	ir_emit_binary(&f.builder, IR_ADD, IR_I64, ir_opd_vreg(address), ir_opd_imm(4));
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/* Checks v17 load store type. */
static void
test_v17_load_store_type(void)
{
	struct fixture f;
	ir_vreg address;
	struct ir_inst *inst;

	/* A load and a store of scalars pass. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_load(&f.builder, IR_F64, ir_opd_vreg(address), 0, 8, 0);
	ir_emit_store(&f.builder, IR_I16, ir_opd_vreg(address), 0, ir_opd_imm(1), 2, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A load of an aggregate or void breaks V17. */
	fixture_open_default(&f);
	address = slot_address(&f);
	inst = raw(&f, IR_LOAD, IR_BLK);
	inst->a[0] = ir_opd_vreg(address);
	finish(&f);
	CHECK(has_rule(&f, "V17"));
	fixture_close(&f);

	/* A store of void breaks V17. */
	fixture_open_default(&f);
	address = slot_address(&f);
	inst = raw(&f, IR_STORE, IR_VOID);
	inst->a[0] = ir_opd_vreg(address);
	inst->a[1] = ir_opd_imm(0);
	finish(&f);
	CHECK(has_rule(&f, "V17"));
	fixture_close(&f);
}

/* Checks v18 memsize. */
static void
test_v18_memsize(void)
{
	struct fixture f;
	ir_vreg address;

	/* A block copy and a fill of 1 byte pass. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_memcpy(&f.builder, ir_opd_vreg(address), ir_opd_vreg(address), 1, 1);
	ir_emit_memset(&f.builder, ir_opd_vreg(address), ir_opd_imm(0), 1, 1);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A block copy and a fill of 0 bytes break V18. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_memcpy(&f.builder, ir_opd_vreg(address), ir_opd_vreg(address), 0, 1);
	finish(&f);
	CHECK(has_rule(&f, "V18"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_memset(&f.builder, ir_opd_vreg(address), ir_opd_imm(0), 0, 1);
	finish(&f);
	CHECK(has_rule(&f, "V18"));
	fixture_close(&f);
}

/* Checks v19 stack. */
static void
test_v19_stack(void)
{
	struct fixture f;
	ir_vreg saved;
	ir_vreg wide;

	/* Save and restore with the flag the builder sets pass. */
	fixture_open_default(&f);
	saved = ir_emit_stacksave(&f.builder);
	ir_emit_alloca(&f.builder, ir_opd_imm(16), 16);
	ir_emit_stackrestore(&f.builder, ir_opd_vreg(saved));
	finish(&f);
	CHECK(is_clean(&f));

	/* A function that saves the stack but does not say it calls alloca breaks V19. */
	f.func->calls_alloca = 0;
	CHECK(has_rule(&f, "V19"));
	fixture_close(&f);

	/* A restore of an immediate, or of a register that is not an I64, breaks V19 or V8. */
	fixture_open_default(&f);
	ir_emit_stacksave(&f.builder);
	ir_emit_stackrestore(&f.builder, ir_opd_imm(0));
	finish(&f);
	CHECK(has_rule(&f, "V19"));
	fixture_close(&f);

	fixture_open_default(&f);
	wide = ir_emit_const(&f.builder, IR_I32, 0, 0);
	ir_emit_stacksave(&f.builder);
	ir_emit_stackrestore(&f.builder, ir_opd_vreg(wide));
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);
}

/* Checks v20 atomic types. */
static void
test_v20_atomic_types(void)
{
	struct fixture f;
	ir_vreg address;
	ir_vreg word;
	struct ir_inst *inst;

	/* Atomics on each integer width pass. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_load(&f.builder, IR_I8, ir_opd_vreg(address), IR_ORDER_SEQ_CST);
	ir_emit_atomic_store(&f.builder, IR_I16, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST);
	ir_emit_atomic_rmw(&f.builder, IR_RMW_ADD, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_RELAXED);
	ir_emit_cmpxchg(&f.builder, IR_I64, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST, IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An atomic on a floating type breaks V20. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_load(&f.builder, IR_F32, ir_opd_vreg(address), IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(has_rule(&f, "V20"));
	fixture_close(&f);

	/* An address that is not an I64 breaks V8 for the operand. */
	fixture_open_default(&f);
	word = ir_emit_const(&f.builder, IR_I32, 0, 0);
	ir_emit_atomic_store(&f.builder, IR_I32, ir_opd_vreg(word), ir_opd_imm(1), IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A compare-exchange whose result register is not an I32 breaks V7. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_cmpxchg(&f.builder, IR_I64, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST, IR_ORDER_SEQ_CST);
	inst = last_inst(&f);
	inst->result = address;
	finish(&f);
	CHECK(has_rule(&f, "V7"));
	fixture_close(&f);

	/* A compare-exchange whose desired value has another type breaks V8. */
	fixture_open_default(&f);
	address = slot_address(&f);
	word = ir_emit_const(&f.builder, IR_I32, 1, 0);
	ir_emit_cmpxchg(&f.builder, IR_I64, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_vreg(word), IR_ORDER_SEQ_CST, IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);
}

/* Checks v21 memory order. */
static void
test_v21_memory_order(void)
{
	struct fixture f;
	ir_vreg address;

	/* Orders the standard allows pass. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_load(&f.builder, IR_I32, ir_opd_vreg(address), IR_ORDER_ACQUIRE);
	ir_emit_atomic_load(&f.builder, IR_I32, ir_opd_vreg(address), IR_ORDER_CONSUME);
	ir_emit_atomic_store(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_RELEASE);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_ACQ_REL, IR_ORDER_ACQUIRE);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_RELAXED, IR_ORDER_RELAXED);
	ir_emit_fence(&f.builder, IR_ORDER_ACQ_REL, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An atomic load with release or acquire-release breaks V21. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_load(&f.builder, IR_I32, ir_opd_vreg(address), IR_ORDER_RELEASE);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_load(&f.builder, IR_I32, ir_opd_vreg(address), IR_ORDER_ACQ_REL);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	/* An atomic store with consume, acquire or acquire-release breaks V21. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_store(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_ACQUIRE);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_store(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_CONSUME);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_atomic_store(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_ACQ_REL);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	/* A failure order of release or acquire-release, or stronger than the success order, breaks V21. */
	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST, IR_ORDER_RELEASE);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST, IR_ORDER_ACQ_REL);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_RELAXED, IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);

	fixture_open_default(&f);
	address = slot_address(&f);
	ir_emit_cmpxchg(&f.builder, IR_I32, ir_opd_vreg(address), ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_ACQUIRE, IR_ORDER_SEQ_CST);
	finish(&f);
	CHECK(has_rule(&f, "V21"));
	fixture_close(&f);
}

/* Checks v22 rmw op. */
static void
test_v22_rmw_op(void)
{
	struct fixture f;
	ir_vreg address;
	enum ir_rmw_op op;

	/* Each of the six operations passes. */
	fixture_open_default(&f);
	address = slot_address(&f);
	for (op = IR_RMW_XCHG; op <= IR_RMW_XOR; op = (enum ir_rmw_op)(op + 1))
		ir_emit_atomic_rmw(&f.builder, op, IR_I32, ir_opd_vreg(address), ir_opd_imm(1), IR_ORDER_SEQ_CST);

	finish(&f);
	CHECK(is_clean(&f));

	/* An operation outside the enumeration breaks V22. */
	ir_inst_at(f.entry, 1)->rmw_op = (enum ir_rmw_op)99;
	CHECK(has_rule(&f, "V22"));
	fixture_close(&f);
}

/* Checks v23 thread local. */
static void
test_v23_thread_local(void)
{
	struct fixture f;
	uint32_t tls;
	uint32_t table;
	struct ir_data *data;
	struct ir_symbol *symbol;
	struct ir_call *call;

	/* A thread-local object whose address is taken passes. */
	fixture_open_default(&f);
	tls = ir_symbol_get(&f.module, "tls", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, tls, 4, 4);
	(void)data;
	ir_symbol_at(&f.module, tls)->thread_local = 1;
	ir_emit_globaladdr(&f.builder, tls, 0);
	ir_emit_copy(&f.builder, IR_I64, ir_opd_global(tls, 0));
	finish(&f);
	CHECK(is_clean(&f));

	/* Its address stored in another object's initial value breaks V23. */
	table = ir_symbol_get(&f.module, "table", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, table, 8, 8);
	ir_data_add_reloc(&f.module, data, 0, tls, 0);
	CHECK(has_rule(&f, "V23"));
	fixture_close(&f);

	/* A thread-local function symbol breaks V23, and so does a call of it. */
	fixture_open_default(&f);
	tls = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	symbol = ir_symbol_at(&f.module, tls);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(tls, 0);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	symbol->thread_local = 1;
	CHECK(has_rule(&f, "V23"));
	fixture_close(&f);
}

/*
 * Checks v26: the Microsoft x64 convention belongs to a module for x86_64,
 * in the body of a function and in a call.
 */
static void
test_v26_call_conv(void)
{
	struct fixture f;
	struct ir_call *call;
	uint32_t callee;

	/* A function and a call of the convention in an x86_64 module pass. */
	fixture_open_default(&f);
	f.func->call_conv = IR_CC_MS_X64;
	callee = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(callee, 0);
	call->ret_type = IR_VOID;
	call->call_conv = IR_CC_MS_X64;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* The same function in an arm64 module breaks V26. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	f.func->call_conv = IR_CC_MS_X64;
	finish(&f);
	CHECK(has_rule(&f, "V26"));
	fixture_close(&f);

	/* And so does a call. */
	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	callee = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(callee, 0);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	call->call_conv = IR_CC_MS_X64;
	CHECK(has_rule(&f, "V26"));
	fixture_close(&f);
}

/*
 * Checks v29: the regparm convention belongs to a module for i386, and not to
 * a variadic function or call.
 */
static void
test_v29_regparm(void)
{
	struct fixture f;
	struct ir_call *call;
	uint32_t callee;

	/* A function and a call of regparm in an i386 module pass. */
	fixture_open(&f, &zc_target_i386, IR_I32, 0);
	f.func->call_conv = IR_CC_REGPARM2;
	callee = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(callee, 0);
	call->ret_type = IR_VOID;
	call->call_conv = IR_CC_REGPARM3;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* The same function in an x86_64 module breaks V29. */
	fixture_open_default(&f);
	f.func->call_conv = IR_CC_REGPARM1;
	finish(&f);
	CHECK(has_rule(&f, "V29"));
	fixture_close(&f);

	/* And so does a call. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	callee = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(callee, 0);
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	call->call_conv = IR_CC_REGPARM1;
	CHECK(has_rule(&f, "V29"));
	fixture_close(&f);

	/* A variadic function of regparm breaks V29. */
	fixture_open(&f, &zc_target_i386, IR_I32, 1);
	f.func->call_conv = IR_CC_REGPARM1;
	finish(&f);
	CHECK(has_rule(&f, "V29"));
	fixture_close(&f);

	/* A variadic call of regparm breaks V29. */
	fixture_open(&f, &zc_target_i386, IR_I32, 0);
	callee = ir_symbol_get(&f.module, "printf", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(callee, 0);
	call->args[0].value = ir_opd_vreg(1);
	call->args[0].type = IR_I32;
	call->fixed_count = 1;
	call->variadic = 1;
	call->ret_type = IR_I32;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));
	call->call_conv = IR_CC_REGPARM1;
	CHECK(has_rule(&f, "V29"));
	fixture_close(&f);
}

/* Checks v28 alias. */
static void
test_v28_alias(void)
{
	struct fixture f;
	uint32_t number;
	struct ir_symbol *symbol;

	/* An undefined function that names a defined function is an alias. */
	fixture_open_default(&f);
	finish(&f);
	number = ir_symbol_get(&f.module, "alias", IR_SYM_FUNCTION);
	symbol = ir_symbol_at(&f.module, number);
	symbol->alias = ir_symbol_at(&f.module, f.function)->name;
	CHECK(is_clean(&f));

	/* A target that does not exist, a target that is not defined, and a target of the other kind. */
	symbol->alias = "nowhere";
	CHECK(has_rule(&f, "V28"));
	ir_symbol_get(&f.module, "undefined", IR_SYM_FUNCTION);
	symbol->alias = "undefined";
	CHECK(has_rule(&f, "V28"));
	number = ir_symbol_get(&f.module, "object", IR_SYM_OBJECT);
	ir_data_new(&f.module, number, 4, 4);
	symbol->alias = "object";
	CHECK(has_rule(&f, "V28"));
	fixture_close(&f);

	/* A defined symbol is no alias. */
	fixture_open_default(&f);
	finish(&f);
	symbol = ir_symbol_at(&f.module, f.function);
	symbol->alias = symbol->name;
	CHECK(has_rule(&f, "V28"));
	fixture_close(&f);
}

/* Checks v24 discardable. */
static void
test_v24_discardable(void)
{
	struct fixture f;
	uint32_t helper;
	struct ir_symbol *symbol;
	struct ir_func *helper_func;
	struct ir_call *call;
	struct ir_agg_leaf leaves[2];
	const struct ir_agg *agg;
	struct ir_agg *mutable_agg;
	ir_vreg address;

	/* The runtime functions are undefined, discardable and external: allowed. */
	fixture_open_default(&f);
	finish(&f);
	CHECK(is_clean(&f));

	/* A defined discardable symbol must be internal. */
	helper = ir_symbol_get(&f.module, "helper", IR_SYM_FUNCTION);
	symbol = ir_symbol_at(&f.module, helper);
	helper_func = ir_func_new(&f.module, helper, IR_VOID, NULL, 0);
	ir_builder_init(&f.builder, &f.module, helper_func);
	ir_builder_set_block(&f.builder, ir_block_new(helper_func));
	ir_emit_ret(&f.builder, ir_opd_none());
	symbol->discardable = 1;
	symbol->linkage = IR_LINK_INTERNAL;
	CHECK(is_clean(&f));
	symbol->linkage = IR_LINK_EXTERNAL;
	CHECK(has_rule(&f, "V24"));
	fixture_close(&f);

	/* A complex aggregate has two leaves of one floating type. */
	fixture_open_default(&f);
	memset(leaves, 0, sizeof(leaves));
	leaves[0].offset = 0;
	leaves[0].type = IR_F64;
	leaves[1].offset = 8;
	leaves[1].type = IR_F64;
	agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
	mutable_agg = (struct ir_agg *)agg;
	mutable_agg->flags = IR_AGG_COMPLEX;
	address = slot_address(&f);
	call = ir_call_new(&f.module, 1);
	call->callee = ir_opd_global(f.function, 0);
	call->args[0].value = ir_opd_vreg(address);
	call->args[0].type = IR_BLK;
	call->args[0].agg = agg;
	call->ret_type = IR_VOID;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));

	/* Two leaves of different types, an integer pair, or three leaves break V24. */
	((struct ir_agg_leaf *)agg->leaves)[1].type = IR_F32;
	CHECK(has_rule(&f, "V24"));
	((struct ir_agg_leaf *)agg->leaves)[0].type = IR_I64;
	((struct ir_agg_leaf *)agg->leaves)[1].type = IR_I64;
	CHECK(has_rule(&f, "V24"));
	((struct ir_agg_leaf *)agg->leaves)[0].type = IR_F64;
	((struct ir_agg_leaf *)agg->leaves)[1].type = IR_F64;
	mutable_agg->leaf_count = 3;
	CHECK(has_rule(&f, "V24"));
	mutable_agg->leaf_count = 2;
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/*
 * Checks that every address, and the result of every address-producing
 * operation, has the target's pointer type: I64 on the 64-bit targets and
 * I32 on the 32-bit ones, and that a register of the other width is rejected.
 */
static void
test_pointer_type(void)
{
	struct pointer_case {
		const struct zc_target *target;
		enum ir_type pointer;
		enum ir_type other;
	};
	static const struct pointer_case cases[] = {
		{ &zc_target_x86_64, IR_I64, IR_I32 },
		{ &zc_target_arm64, IR_I64, IR_I32 },
		{ &zc_target_riscv64, IR_I64, IR_I32 },
		{ &zc_target_ppc64, IR_I64, IR_I32 },
		{ &zc_target_i386, IR_I32, IR_I64 },
		{ &zc_target_ppc32, IR_I32, IR_I64 },
		{ &zc_target_m68k, IR_I32, IR_I64 }
	};
	struct fixture f;
	struct ir_call *call;
	struct ir_data *data;
	struct ir_func *aggregate_func;
	struct ir_agg_leaf leaf;
	const struct ir_agg *agg;
	ir_vreg address;
	ir_vreg saved;
	ir_vreg wrong;
	uint32_t table;
	size_t index;

	for (index = 0;
	     index < sizeof(cases) / sizeof(cases[0]);
	     index++) {
		/* The parameter register 1 is an I32: an address on the 32-bit targets only. */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		CHECK_I64(ir_pointer_type(&f.module), cases[index].pointer);

		/* Every address operation with pointer-typed operands passes. */
		address = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 16, 8, NULL));
			ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(address), 4, ir_opd_imm(7), 4, 0);
		ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(address), 4, 4, 0);
		wrong = ir_emit_globaladdr(&f.builder, f.function, 8);
		ir_emit_copy(&f.builder, cases[index].pointer, ir_opd_global(f.function, 0));
		ir_emit_memcpy(&f.builder, ir_opd_vreg(address), ir_opd_vreg(wrong), 8, 4);
		ir_emit_memset(&f.builder, ir_opd_vreg(address), ir_opd_imm(0), 8, 4);
		saved = ir_emit_stacksave(&f.builder);
		ir_emit_alloca(&f.builder, ir_opd_imm(16), 16);
		ir_emit_stackrestore(&f.builder, ir_opd_vreg(saved));
		call = ir_call_new(&f.module, 0);
		call->callee = ir_opd_vreg(wrong);
		call->ret_type = IR_VOID;
		ir_emit_call(&f.builder, call);
		finish(&f);
		CHECK(is_clean(&f));
		fixture_close(&f);

		/* A load through a register of the other width breaks V8. */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		wrong = ir_emit_const(&f.builder, cases[index].other, 8, 0);
		ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(wrong), 0, 4, 0);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		/* The same for a store, a memcpy source, a memset and a call's callee. */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		wrong = ir_emit_const(&f.builder, cases[index].other, 8, 0);
		ir_emit_store(&f.builder, IR_I32, ir_opd_vreg(wrong), 0, ir_opd_imm(1), 4, 0);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		address = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 16, 8, NULL));
		wrong = ir_emit_const(&f.builder, cases[index].other, 8, 0);
		ir_emit_memcpy(&f.builder, ir_opd_vreg(address), ir_opd_vreg(wrong), 8, 4);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		wrong = ir_emit_const(&f.builder, cases[index].other, 8, 0);
		ir_emit_memset(&f.builder, ir_opd_vreg(wrong), ir_opd_imm(0), 8, 4);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		wrong = ir_emit_const(&f.builder, cases[index].other, 8, 0);
		call = ir_call_new(&f.module, 0);
		call->callee = ir_opd_vreg(wrong);
		call->ret_type = IR_VOID;
		ir_emit_call(&f.builder, call);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		/* The size of an alloca and the position a restore reads are pointer-typed too. */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		wrong = ir_emit_const(&f.builder, cases[index].other, 16, 0);
		ir_emit_alloca(&f.builder, ir_opd_vreg(wrong), 16);
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_stacksave(&f.builder);
		wrong = ir_emit_const(&f.builder, cases[index].other, 0, 0);
		ir_emit_stackrestore(&f.builder, ir_opd_vreg(wrong));
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		/* A result register of another width than the pointer breaks V7 (slotaddr, globaladdr, alloca, stacksave). */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 16, 8, NULL));
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_globaladdr(&f.builder, f.function, 0);
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_alloca(&f.builder, ir_opd_imm(16), 16);
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_stacksave(&f.builder);
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_frameaddr(&f.builder);
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_retaddr(&f.builder);
		ir_inst_at(f.entry, 0)->result = ir_vreg_new(f.func, cases[index].other);
		finish(&f);
		CHECK(has_rule(&f, "V7"));
		fixture_close(&f);

		/* An aggregate function returns its address: a register of the pointer type passes, one of the other width breaks V12. */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		finish(&f);
		memset(&leaf, 0, sizeof(leaf));
		leaf.offset = 0;
		leaf.type = IR_I32;
		agg = ir_agg_new(&f.module, 4, 4, 1, &leaf);
		table = ir_symbol_get(&f.module, "agg", IR_SYM_FUNCTION);
		aggregate_func = ir_func_new(&f.module, table, IR_BLK, agg, 0);
		ir_param_add(aggregate_func, cases[index].pointer, NULL);
		ir_param_add(aggregate_func, cases[index].other, NULL);
		ir_builder_init(&f.builder, &f.module, aggregate_func);
		ir_builder_set_block(&f.builder, ir_block_new(aggregate_func));
		ir_emit_ret(&f.builder, ir_opd_vreg(1));
		CHECK(is_clean(&f));
		ir_inst_at(ir_block_at(aggregate_func, 0), 0)->a[0] = ir_opd_vreg(2);
		CHECK(has_rule(&f, "V12"));
		fixture_close(&f);

		/* A symbol address is a value of the pointer type only (V8 for a copy, V12 for a return). */
		fixture_open(&f, cases[index].target, IR_I32, 0);
		ir_emit_copy(&f.builder, cases[index].other, ir_opd_global(f.function, 0));
		finish(&f);
		CHECK(has_rule(&f, "V8"));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, cases[index].pointer, 0);
		ir_emit_ret(&f.builder, ir_opd_global(f.function, 0));
		CHECK(is_clean(&f));
		fixture_close(&f);

		fixture_open(&f, cases[index].target, cases[index].other, 0);
		ir_emit_ret(&f.builder, ir_opd_global(f.function, 0));
		CHECK(has_rule(&f, "V12"));
		fixture_close(&f);
	}

	/* The register 1 (an I32) is an address on the 32-bit targets and not on the 64-bit ones. */
	fixture_open(&f, &zc_target_i386, IR_I32, 0);
	ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(1), 0, 4, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_I32, 0);
	ir_emit_load(&f.builder, IR_I32, ir_opd_vreg(1), 0, 4, 0);
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* A data relocation is as wide as the pointer: one in a 4-byte object fits on a 32-bit target only. */
	fixture_open(&f, &zc_target_i386, IR_I32, 0);
	table = ir_symbol_get(&f.module, "t", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, table, 4, 4);
	ir_data_add_reloc(&f.module, data, 0, f.function, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_x86_64, IR_I32, 0);
	table = ir_symbol_get(&f.module, "t", IR_SYM_OBJECT);
	data = ir_data_new(&f.module, table, 4, 4);
	ir_data_add_reloc(&f.module, data, 0, f.function, 0);
	finish(&f);
	CHECK(has_rule(&f, "V3"));
	fixture_close(&f);
}

/*
 * Sets one operand of an inline assembly description.
 */
static void
set_asm_operand(struct ir_asm *inline_asm, unsigned index, char letter, unsigned flags, enum ir_type type, struct ir_operand value)
{
	/* The four fields of the operand. */
	inline_asm->operands[index].letter = letter;
	inline_asm->operands[index].flags = flags;
	inline_asm->operands[index].type = type;
	inline_asm->operands[index].value = value;
}

/*
 * Emits an inline assembly statement with one output "r" (the address of a
 * new slot) and, when inputs is 1, one input "r" (the parameter), and returns
 * its description; the test then breaks one field of it.
 */
static struct ir_asm *
emit_simple_asm(struct fixture *f, const char *text, unsigned inputs)
{
	struct ir_asm *inline_asm;
	ir_vreg address;

	address = slot_address(f);
	inline_asm = ir_asm_new(&f->module, 1 + inputs, 0);
	inline_asm->text = text;
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'r', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(address));
	if (inputs == 1)
		set_asm_operand(inline_asm, 1, 'r', 0, IR_I32, ir_opd_vreg(1));

	ir_emit_asm(&f->builder, inline_asm, IR_FLAG_VOLATILE);
	return inline_asm;
}

/*
 * Checks the asm rules of a target with a table of its own: the letters, the
 * clobbers and the modifiers of riscv64, and the letters x86_64 does not
 * have.
 */
static void
test_v25_inline_asm_riscv64(void)
{
	struct fixture f;
	struct ir_asm *inline_asm;
	static const char *const bad_clobbers[] = { "rax", "xmm0", "x10", "sp", "zero", "tp" };
	static const char bad_i386_letters[] = "xfA";
	unsigned index;
	ir_vreg wide;
	ir_vreg single;

	/* An f output of a floating type, an r input and an a0 clobber are fine. */
	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "fmv.x.w %1, %0", 1);
	inline_asm->operands[0].letter = 'f';
	inline_asm->operands[0].type = IR_F32;
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	inline_asm = ir_asm_new(&f.module, 1, 3);
	inline_asm->text = "rdtime %0";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'r', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(slot_address(&f)));
	inline_asm->clobbers[0] = "a0";
	inline_asm->clobbers[1] = "s11";
	inline_asm->clobbers[2] = "fa7";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An f output with a matching input of the same floating type, as "+f" makes, is fine; an input of another type is not. */
	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	wide = slot_address(&f);
	single = ir_emit_const(&f.builder, IR_F64, 0, 0);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "fsqrt.d %0, %0";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'f', IR_ASM_OPD_OUT, IR_F64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 1, '0', 0, IR_F64, ir_opd_vreg(single));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	wide = slot_address(&f);
	single = ir_emit_const(&f.builder, IR_F32, 0, 0);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "fsqrt.d %0, %0";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'f', IR_ASM_OPD_OUT, IR_F64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 1, '0', 0, IR_F32, ir_opd_vreg(single));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "differs in type") != NULL);
	fixture_close(&f);

	/* The letter a is an x86_64 letter, f is a riscv64 letter: each is unknown to the other. */
	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'a';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "unknown letter 'a'") != NULL);
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'f';
	inline_asm->operands[0].type = IR_F32;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "unknown letter 'f'") != NULL);
	fixture_close(&f);

	/* The letter Q (a register of a, b, c or d) is a letter of x86_64 and of i386. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'Q';
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_i386, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'Q';
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* The letters i386 does not take: x of x86_64's vector registers, f and A of the other targets. */
	for (index = 0; index < sizeof(bad_i386_letters) - 1; index++) {
		fixture_open(&f, &zc_target_i386, IR_I32, 0);
		inline_asm = emit_simple_asm(&f, "nop", 0);
		inline_asm->operands[0].letter = bad_i386_letters[index];
		finish(&f);
		CHECK(has_rule(&f, "V25"));
		CHECK(strstr(f.text, "unknown letter") != NULL);
		fixture_close(&f);
	}

	/* A clobber of another target, a spelling that is not canonical and a register the compiler keeps. */
	for (index = 0; index < sizeof(bad_clobbers) / sizeof(bad_clobbers[0]); index++) {
		fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
		inline_asm = ir_asm_new(&f.module, 0, 1);
		inline_asm->text = "nop";
		inline_asm->clobbers[0] = bad_clobbers[index];
		ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
		finish(&f);
		CHECK(has_rule(&f, "V25"));
		CHECK(strstr(f.text, "unknown asm clobber") != NULL);
		fixture_close(&f);
	}

	/* The size modifiers of x86_64 are unknown here; c fits an immediate only, not the register input. */
	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	emit_simple_asm(&f, "nop %k0", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open(&f, &zc_target_riscv64, IR_I32, 0);
	emit_simple_asm(&f, "addi %0, %c1", 1);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);
}

/*
 * Checks the asm rules of arm64: the w letter, the clobbers of AAPCS64 and
 * the registers the compiler keeps.
 */
static void
test_v25_inline_asm_arm64(void)
{
	struct fixture f;
	struct ir_asm *inline_asm;
	static const char *const bad_clobbers[] = { "t0", "x18", "sp", "x29", "xzr", "rax", "w10", "d10" };
	unsigned index;
	ir_vreg wide;
	ir_vreg single;

	/* A w output of a double with w inputs, and the clobbers x10, x19, v8 and x30, are fine. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	wide = slot_address(&f);
	single = ir_emit_const(&f.builder, IR_F64, 0, 0);
	inline_asm = ir_asm_new(&f.module, 3, 4);
	inline_asm->text = "fadd %d0, %d1, %d2";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'w', IR_ASM_OPD_OUT, IR_F64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 1, 'w', 0, IR_F64, ir_opd_vreg(single));
	set_asm_operand(inline_asm, 2, 'w', 0, IR_F64, ir_opd_vreg(single));
	inline_asm->clobbers[0] = "x10";
	inline_asm->clobbers[1] = "x19";
	inline_asm->clobbers[2] = "v8";
	inline_asm->clobbers[3] = "x30";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A w output with an input that shares its register, as "+w" makes, is fine; an input of another type is not. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	wide = slot_address(&f);
	single = ir_emit_const(&f.builder, IR_F64, 0, 0);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "fneg %d0, %d0";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'w', IR_ASM_OPD_OUT, IR_F64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 1, '0', 0, IR_F64, ir_opd_vreg(single));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	wide = slot_address(&f);
	single = ir_emit_const(&f.builder, IR_F32, 0, 0);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "fneg %d0, %d0";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'w', IR_ASM_OPD_OUT, IR_F64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 1, '0', 0, IR_F32, ir_opd_vreg(single));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "differs in type") != NULL);
	fixture_close(&f);

	/* An r output with a matching input, as "+r" makes, is fine. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "add %w0, %w0, #1", 1);
	inline_asm->operands[1].letter = '0';
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* The letter f is a riscv64 letter: it is unknown here. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'f';
	inline_asm->operands[0].type = IR_F32;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "unknown letter 'f'") != NULL);
	fixture_close(&f);

	/* The letter w is unknown on the other targets. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'w';
	inline_asm->operands[0].type = IR_F32;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "unknown letter 'w'") != NULL);
	fixture_close(&f);

	/* A clobber of another target, a spelling that is not canonical and a register the compiler keeps. */
	for (index = 0; index < sizeof(bad_clobbers) / sizeof(bad_clobbers[0]); index++) {
		fixture_open(&f, &zc_target_arm64, IR_I32, 0);
		inline_asm = ir_asm_new(&f.module, 0, 1);
		inline_asm->text = "nop";
		inline_asm->clobbers[0] = bad_clobbers[index];
		ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
		finish(&f);
		CHECK(has_rule(&f, "V25"));
		CHECK(strstr(f.text, "unknown asm clobber") != NULL);
		fixture_close(&f);
	}

	/* The modifier w fits a register of a general letter, and the modifier d one of w. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	emit_simple_asm(&f, "add %w0, %x0, %w0", 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	emit_simple_asm(&f, "nop %d0", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);
}

/*
 * Checks the register of an operand that a register variable fixes: it has
 * to be a register an asm may use, of the class of the letter and the
 * register the letter fixes, and no other operand or clobber may use it.
 */
static void
test_v25_register_variable(void)
{
	struct fixture f;
	struct ir_asm *inline_asm;

	/* The output in x0 and the input in x1 are fine. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[0].reg = "x0";
	inline_asm->operands[1].reg = "x1";
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A register the compiler keeps is no register an asm may use. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].reg = "x18";
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "not a register an asm may use") != NULL);
	fixture_close(&f);

	/* A vector register for the letter r is of the other class. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].reg = "v0";
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "of the other class") != NULL);
	fixture_close(&f);

	/* An output and an input may share a register that is no early output, and a clobber may not be the register of an operand. */
	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[0].reg = "x0";
	inline_asm->operands[1].reg = "x0";
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	fixture_open(&f, &zc_target_arm64, IR_I32, 0);
	inline_asm = ir_asm_new(&f.module, 1, 1);
	inline_asm->text = "nop";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'r', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(slot_address(&f)));
	inline_asm->operands[0].reg = "x1";
	inline_asm->clobbers[0] = "x1";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "clobber") != NULL);
	fixture_close(&f);

	/* A letter that fixes a register has to get that register. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'a';
	inline_asm->operands[0].reg = "rbx";
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "is not in 'rbx'") != NULL);
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'a';
	inline_asm->operands[0].reg = "rax";
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);
}

/* Checks v25 inline assembly. */
static void
test_v25_inline_asm(void)
{
	struct fixture f;
	struct ir_asm *inline_asm;
	ir_vreg first;
	ir_vreg second;
	ir_vreg wide;
	ir_vreg single;
	uint32_t object;

	/* The cpuid form: two fixed outputs and two fixed inputs, one of them an immediate. */
	fixture_open_default(&f);
	first = slot_address(&f);
	second = slot_address(&f);
	inline_asm = ir_asm_new(&f.module, 4, 0);
	inline_asm->text = "cpuid";
	inline_asm->output_count = 2;
	set_asm_operand(inline_asm, 0, 'a', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(first));
	set_asm_operand(inline_asm, 1, 'b', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(second));
	set_asm_operand(inline_asm, 2, 'a', 0, IR_I32, ir_opd_vreg(1));
	set_asm_operand(inline_asm, 3, 'c', 0, IR_I32, ir_opd_imm(0));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* A basic statement with no operands, and one that clobbers memory, pass. */
	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 0, 0);
	inline_asm->text = "pause";
	inline_asm->flags = IR_ASM_BASIC;
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	inline_asm = ir_asm_new(&f.module, 0, 0);
	inline_asm->text = "";
	inline_asm->flags = IR_ASM_MEMORY;
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* An early output, a tied-in memory operand, a matching input and clobbers pass. */
	fixture_open_default(&f);
	first = slot_address(&f);
	wide = ir_emit_const(&f.builder, IR_I64, 1, 0);
	inline_asm = ir_asm_new(&f.module, 4, 2);
	inline_asm->text = "movq %2, %0; %3 %%";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'r', IR_ASM_OPD_OUT | IR_ASM_OPD_EARLY, IR_I64, ir_opd_vreg(first));
	set_asm_operand(inline_asm, 1, '0', 0, IR_I64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 2, 'r', 0, IR_I64, ir_opd_vreg(wide));
	set_asm_operand(inline_asm, 3, 'm', 0, IR_VOID, ir_opd_vreg(first));
	inline_asm->clobbers[0] = "rbx";
	inline_asm->clobbers[1] = "xmm1";
	ir_emit_asm(&f.builder, inline_asm, 0);
	finish(&f);
	CHECK(is_clean(&f));
	fixture_close(&f);

	/* 1: no description, a result, a type, or a flag other than volatile. */
	fixture_open_default(&f);
	raw(&f, IR_ASM, IR_VOID);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, "nop", 0);
	last_inst(&f)->flags = 4;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, "nop", 0);
	last_inst(&f)->result = 1;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 2: more outputs than operands, and no text. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->output_count = 2;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, NULL, 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 3: a basic statement with an operand or a clobber. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->flags = IR_ASM_BASIC;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 0, 1);
	inline_asm->text = "nop";
	inline_asm->flags = IR_ASM_BASIC;
	inline_asm->clobbers[0] = "rax";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 4: an output that is not marked, an output of the letter i, an input marked as an output or early, and an input of an unknown letter. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].flags = 0;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].letter = 'i';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].flags = IR_ASM_OPD_OUT;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].flags = IR_ASM_OPD_EARLY;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].letter = 'q';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 5: a register operand of a float type, an operand m with a type, and an x operand of an integer type. */
	fixture_open_default(&f);
	single = ir_emit_const(&f.builder, IR_F32, 0, 0);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	set_asm_operand(inline_asm, 1, 'r', 0, IR_F32, ir_opd_vreg(single));
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].letter = 'm';
	inline_asm->operands[1].type = IR_I32;
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].letter = 'x';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 5: a matching input of a number with no output, an input that ties to a memory output, and two inputs on one output. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].letter = '1';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[0].letter = 'm';
	inline_asm->operands[0].type = IR_VOID;
	inline_asm->operands[1].letter = '0';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 3, 0);
	inline_asm->text = "nop";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'r', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(slot_address(&f)));
	set_asm_operand(inline_asm, 1, '0', 0, IR_I32, ir_opd_vreg(1));
	set_asm_operand(inline_asm, 2, '0', 0, IR_I32, ir_opd_vreg(1));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 6: a register output given as an immediate or as a global, an i input given as a register, and an x input given as an immediate. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].value = ir_opd_imm(0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	object = ir_symbol_get(&f.module, "obj", IR_SYM_OBJECT);
	inline_asm = emit_simple_asm(&f, "nop", 0);
	inline_asm->operands[0].value = ir_opd_global(object, 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].letter = 'i';
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	set_asm_operand(inline_asm, 1, 'x', 0, IR_F32, ir_opd_imm(0));
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 6: a register of the wrong type for its operand. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	inline_asm->operands[1].type = IR_I64;
	finish(&f);
	CHECK(has_rule(&f, "V8"));
	fixture_close(&f);

	/* 7: a symbol outside the module. */
	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop", 1);
	set_asm_operand(inline_asm, 1, 'm', 0, IR_VOID, ir_opd_global(9999, 0));
	finish(&f);
	CHECK(has_rule(&f, "V6"));
	fixture_close(&f);

	/* 8: two outputs in the same register, two inputs in the same register, an early output and an input in one register, and a clobber of a register an input fixes. */
	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "nop";
	inline_asm->output_count = 2;
	set_asm_operand(inline_asm, 0, 'a', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(slot_address(&f)));
	set_asm_operand(inline_asm, 1, 'a', IR_ASM_OPD_OUT, IR_I32, ir_opd_vreg(slot_address(&f)));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "nop";
	set_asm_operand(inline_asm, 0, 'c', 0, IR_I32, ir_opd_vreg(1));
	set_asm_operand(inline_asm, 1, 'c', 0, IR_I32, ir_opd_vreg(1));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 2, 0);
	inline_asm->text = "nop";
	inline_asm->output_count = 1;
	set_asm_operand(inline_asm, 0, 'a', IR_ASM_OPD_OUT | IR_ASM_OPD_EARLY, IR_I32, ir_opd_vreg(slot_address(&f)));
	set_asm_operand(inline_asm, 1, 'a', 0, IR_I32, ir_opd_vreg(1));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 1, 1);
	inline_asm->text = "nop";
	set_asm_operand(inline_asm, 0, 'a', 0, IR_I32, ir_opd_vreg(1));
	inline_asm->clobbers[0] = "rax";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* 9: a clobber the target has no register of, and any asm on another target. */
	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 0, 1);
	inline_asm->text = "nop";
	inline_asm->clobbers[0] = "r16";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open(&f, &zc_target_m68k, IR_I32, 0);
	inline_asm = ir_asm_new(&f.module, 0, 0);
	inline_asm->text = "nop";
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	CHECK(strstr(f.text, "asm is not supported on this target") != NULL);
	fixture_close(&f);

	/* 10: a template with a lone percent sign, an operand number past the last, an unknown modifier, a register modifier on a memory operand, and c on a register. */
	fixture_open_default(&f);
	emit_simple_asm(&f, "nop %", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, "nop %1", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, "nop %z0", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	inline_asm = emit_simple_asm(&f, "nop %k1", 1);
	inline_asm->operands[1].letter = 'm';
	inline_asm->operands[1].type = IR_VOID;
	inline_asm->operands[1].value = ir_opd_vreg(slot_address(&f));
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	fixture_open_default(&f);
	emit_simple_asm(&f, "nop %c0", 0);
	finish(&f);
	CHECK(has_rule(&f, "V25"));
	fixture_close(&f);

	/* V16: the address of a slot that is not address-taken used as an asm operand. */
	fixture_open_default(&f);
	inline_asm = ir_asm_new(&f.module, 1, 0);
	inline_asm->text = "nop %0";
	first = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 4, 4, "local"));
	ir_slot_at(f.func, 0)->address_taken = 0;
	set_asm_operand(inline_asm, 0, 'm', 0, IR_VOID, ir_opd_vreg(first));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V16"));
	fixture_close(&f);

	/* V15: a register only the asm reads and nothing writes. */
	fixture_open_default(&f);
	single = ir_vreg_new(f.func, IR_I32);
	inline_asm = ir_asm_new(&f.module, 1, 0);
	inline_asm->text = "nop %0";
	set_asm_operand(inline_asm, 0, 'r', 0, IR_I32, ir_opd_vreg(single));
	ir_emit_asm(&f.builder, inline_asm, IR_FLAG_VOLATILE);
	finish(&f);
	CHECK(has_rule(&f, "V15"));
	fixture_close(&f);
}

/* Checks v30 scopes. */
static void
test_v30_scopes(void)
{
	struct fixture f;
	struct ir_call *call;
	struct ir_slot *slot;
	uint32_t *parents;
	uint32_t callee;
	uint32_t made;
	uint32_t scope;

	/* A slot and a call in a scope below the root pass. */
	fixture_open_default(&f);
	scope = ir_scope_new(f.func, 0);
	made = ir_slot_new(f.func, 8, 8, NULL);
	slot = ir_slot_at(f.func, made);
	slot->scope = scope;
	ir_emit_slotaddr(&f.builder, made);
	callee = ir_symbol_get(&f.module, "callee", IR_SYM_FUNCTION);
	call = ir_call_new(&f.module, 0);
	call->callee = ir_opd_global(callee, 0);
	call->ret_type = IR_VOID;
	f.builder.scope = scope;
	ir_emit_call(&f.builder, call);
	finish(&f);
	CHECK(is_clean(&f));

	/* A scope that is not below its parent, a slot and a call of a scope that does not exist. */
	parents = f.func->scopes.items;
	parents[1] = 1;
	CHECK(has_rule(&f, "V30"));
	parents[1] = 0;
	slot->scope = 2;
	CHECK(has_rule(&f, "V30"));
	slot->scope = scope;
	call->scope = 2;
	CHECK(has_rule(&f, "V30"));
	call->scope = scope;
	CHECK(is_clean(&f));

	/* A root that is not its own parent, and no scope at all. */
	parents[0] = 1;
	CHECK(has_rule(&f, "V30"));
	parents[0] = 0;
	zc_vec_truncate(&f.func->scopes, 0);
	CHECK(has_rule(&f, "V30"));
	fixture_close(&f);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_v01_names();
	test_v02_symbol_kinds();
	test_v03_data();
	test_v04_align();
	test_v05_terminators();
	test_v06_ranges();
	test_v07_results();
	test_v08_operand_types();
	test_v09_immediates();
	test_v10_conversions();
	test_v11_calls();
	test_v12_return();
	test_v13_vastart();
	test_v14_switch();
	test_v15_defined();
	test_v16_slot_uses();
	test_v17_load_store_type();
	test_v18_memsize();
	test_v19_stack();
	test_v20_atomic_types();
	test_v21_memory_order();
	test_v22_rmw_op();
	test_v23_thread_local();
	test_v24_discardable();
	test_v28_alias();
	test_v25_inline_asm();
	test_v25_inline_asm_riscv64();
	test_v25_inline_asm_arm64();
	test_v25_register_variable();
	test_v26_call_conv();
	test_v29_regparm();
	test_v30_scopes();
	test_pointer_type();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_verify");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
