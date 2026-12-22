/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the reduction identities and combiners ([OMP52] 5.5.3,
 * Table 5.1 and Table 5.2).
 *
 * Each operation and type is run with the interpreter; the values are
 * computed by hand.
 *
 * Cases:
 * 1. Identities: 0 for + - | ^ || and .neqv., 1 for * && and .eqv., all
 *    bits one for &, the least and greatest values of each integer type for
 *    max and min, minus and plus infinity for floating types.
 * 2. Combiners for each operation and integer, floating, _Bool (result 0 or
 *    1) and signed and unsigned max and min.
 * 3. om_reduce_lock and om_reduce_unlock emit the entry and exit calls.
 */

#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The most 64-bit words of a value: the low and high word of a part, for the real and imaginary parts. */
#define WORDS 4

/* The kinds of type a case uses. */
enum kind {
	KIND_INT,
	KIND_BOOL,
	KIND_FLOAT,
	KIND_COMPLEX
};

/*
 * The description of a type in a table row: the module-dependent parts of
 * struct om_type are made when the case runs.
 */
struct desc {
	enum kind kind;
	enum ir_type ir;		/* the integer or floating type; the part of a complex number */
	int is_signed;
};

/*
 * The bits of a value in memory: the low and the high word of the part, and
 * for a complex number the same for the imaginary part after them.  An
 * integer or a 32-bit or 64-bit floating value has only a low word.
 */
struct value {
	uint64_t w[WORDS];
};

/*
 * A type made for one module, with what the case needs to lay out a slot.
 */
struct spec {
	struct om_type type;
	enum ir_type part;		/* the type of a part */
	unsigned size;			/* the slot size */
	unsigned align;			/* the slot alignment */
	uint64_t imag;			/* where the imaginary part is */
	unsigned components;		/* 1, or 2 for a complex number */
};

/*
 * One row of a combine table: orig op priv gives result.
 */
struct combine_row {
	const char *label;
	const struct zc_target *target;
	const struct desc *desc;
	enum om_op op;
	struct value orig;
	struct value priv;
	struct value result;
};

/*
 * A module with one function $main and a builder in its entry block, and the
 * memory stream the diagnostics go to.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	char *log_text;
	size_t log_size;
	struct ir_module module;
	struct ir_func *func;
	struct ir_builder builder;
};

/* The descriptions of the types the tables use. */
static const struct desc d_i8s = { KIND_INT, IR_I8, 1 };
static const struct desc d_i8u = { KIND_INT, IR_I8, 0 };
static const struct desc d_i16s = { KIND_INT, IR_I16, 1 };
static const struct desc d_i16u = { KIND_INT, IR_I16, 0 };
static const struct desc d_i32s = { KIND_INT, IR_I32, 1 };
static const struct desc d_i32u = { KIND_INT, IR_I32, 0 };
static const struct desc d_i64s = { KIND_INT, IR_I64, 1 };
static const struct desc d_i64u = { KIND_INT, IR_I64, 0 };
static const struct desc d_bool = { KIND_BOOL, IR_I8, 0 };
static const struct desc d_f32 = { KIND_FLOAT, IR_F32, 0 };
static const struct desc d_f64 = { KIND_FLOAT, IR_F64, 0 };
static const struct desc d_f80 = { KIND_FLOAT, IR_F80, 0 };
static const struct desc d_f128 = { KIND_FLOAT, IR_F128, 0 };
static const struct desc d_c64 = { KIND_COMPLEX, IR_F64, 0 };
static const struct desc d_c32 = { KIND_COMPLEX, IR_F32, 0 };

/* The eight integer types in the order the identity tables use: each width signed then unsigned. */
static const struct desc *const int_descs[8] = {
	&d_i8s, &d_i8u, &d_i16s, &d_i16u, &d_i32s, &d_i32u, &d_i64s, &d_i64u
};

/*
 * The identity of & for the four widths (all bits one), of max for signed
 * types (the least value: the sign bit alone) and of min for signed types
 * (the greatest value: all bits but the sign bit).  An unsigned max is 0 and
 * an unsigned min is the same as &.
 */
static const uint64_t all_ones[4] = {
	0xff, 0xffff, 0xffffffff, 0xffffffffffffffff
};
static const uint64_t signed_least[4] = {
	0x80, 0x8000, 0x80000000, 0x8000000000000000
};
static const uint64_t signed_greatest[4] = {
	0x7f, 0x7fff, 0x7fffffff, 0x7fffffffffffffff
};

/* The operations that start from 0 and from 1 in every integer type. */
static const enum om_op zero_ops[6] = {
	OM_OP_ADD, OM_OP_SUB, OM_OP_OR, OM_OP_XOR, OM_OP_LOR, OM_OP_NEQV
};
static const enum om_op one_ops[3] = {
	OM_OP_MUL, OM_OP_LAND, OM_OP_EQV
};

/* The kinds of type an internal error is made with. */
enum abort_type {
	AT_POINTER,		/* a pointer type */
	AT_BLK_PLAIN,		/* an aggregate that is not a complex number */
	AT_COMPLEX_ONE_LEAF,	/* a complex number with one leaf */
	AT_COMPLEX_MIXED,	/* a complex number whose leaves differ in type */
	AT_COMPLEX_INT,		/* a complex number of integer leaves */
	AT_COMPLEX_OFFSET,	/* a complex number whose first leaf is not at 0 */
	AT_COMPLEX_NO_AGG,	/* a complex number without a layout */
	AT_COMPLEX_NOT_BLK,	/* a complex flag on a scalar type */
	AT_VOID,		/* void */
	AT_I32,
	AT_BOOL,
	AT_F64,
	AT_F32,
	AT_C64
};

/*
 * One internal error: the type, the operation and which builder.
 */
struct abort_row {
	enum abort_type type;
	enum om_op op;
	int combine;
	const char *message;
};

/* The internal-error messages. */
#define MESSAGE_TYPE "OpenMP reduction on a type the builder does not take"
#define MESSAGE_PAIR "OpenMP reduction operation does not suit its type"

/* Static functions. */
static void fixture_open(struct fixture *f, const struct zc_target *target);
static void fixture_close(struct fixture *f);
static void expect_text(struct fixture *f, const char *expected);
static void expect_verified(struct fixture *f);
static void run_main(struct fixture *f, int expected_exit, const char *label);
static void make_spec(struct ir_module *module, const struct desc *desc, struct spec *spec);
static void emit_put(struct ir_builder *b, ir_vreg address, const struct spec *spec, const struct value *value);
static ir_vreg emit_chunk(struct ir_builder *b, ir_vreg address, int64_t offset, enum ir_type type, uint64_t expected, unsigned weight, ir_vreg sum);
static ir_vreg emit_diff(struct ir_builder *b, ir_vreg address, const struct spec *spec, const struct value *value);
static void check_identity(const struct zc_target *target, const char *label, const struct desc *desc, enum om_op op, const struct value *expected);
static void check_scalar_identity(const struct zc_target *target, const char *label, const struct desc *desc, enum om_op op, uint64_t bits);
static void check_combine(const struct combine_row *row);
static void test_identity_integers(void);
static void test_identity_bool(void);
static void test_identity_float(void);
static void test_identity_complex(void);
static void test_combine_integers(void);
static void test_combine_bool(void);
static void test_combine_float(void);
static void test_combine_complex(void);
static void test_lock(void);
static void test_after_return(void);
static void test_text(void);
static int child_aborts(const struct abort_row *row);
static void test_aborts(void);

/*
 * Opens a module for target with a function $main returning I32 and a
 * builder in its entry block, and the memory stream the diagnostics go to.
 */
static void
fixture_open(
	struct fixture *f,
	const struct zc_target *target)
{
	struct ir_block *entry;
	uint32_t symbol;

	/* The diagnostics go to memory. */
	f->log_text = NULL;
	f->log_size = 0;
	f->log = open_memstream(&f->log_text, &f->log_size);
	CHECK(f->log != NULL);
	zc_diag_init(&f->diag, "test_om_reduce", f->log);
	ir_module_init(&f->module, target, &f->diag);

	/* The function and its entry block. */
	symbol = ir_symbol_get(&f->module, "main", IR_SYM_FUNCTION);
	f->func = ir_func_new(&f->module, symbol, IR_I32, NULL, 0);
	ir_builder_init(&f->builder, &f->module, f->func);
	entry = ir_block_new(f->func);
	ir_builder_set_block(&f->builder, entry);
}

/*
 * Frees what fixture_open made.
 */
static void
fixture_close(
	struct fixture *f)
{
	ir_module_free(&f->module);
	fclose(f->log);
	free(f->log_text);
}

/*
 * Checks that the text of $main is the expected one.
 */
static void
expect_text(
	struct fixture *f,
	const char *expected)
{
	struct zc_buf out;
	unsigned long before;

	before = check_failures;
	zc_buf_init(&out);
	ir_print_func(&f->module, f->func, &out);
	zc_buf_putc(&out, '\0');
	CHECK_STR((const char *)out.data, expected);
	if (check_failures != before)
		printf("  actual text:\n%s\n", (const char *)out.data);

	zc_buf_free(&out);
}

/*
 * Checks that the module passes ir_verify.
 */
static void
expect_verified(
	struct fixture *f)
{
	int status;

	status = ir_verify(&f->module, &f->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fflush(f->log);
		printf("  diagnostics: %s\n", f->log_text);
	}
}

/*
 * Verifies the module and runs main with the interpreter; the exit code
 * must be expected_exit.  label names the case in a failure.
 */
static void
run_main(
	struct fixture *f,
	int expected_exit,
	const char *label)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned long before;
	int status;
	int ran;

	/* The module is well formed. */
	before = check_failures;
	status = ir_verify(&f->module, &f->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fflush(f->log);
		printf("  case: %s\n  diagnostics: %s\n", label, f->log_text);
		return;
	}

	/* Runs it. */
	ir_interp_options_init(&options);
	memset(&result, 0, sizeof(result));
	zc_buf_init(&result.output);
	ran = ir_interp_run(&f->module, &options, &result);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, expected_exit);
		if (check_failures != before)
			printf("  case: %s\n  status: %d message: %s\n", label, (int)result.status, result.message);
	}

	ir_interp_result_free(&result);
}

/*
 * Makes the type of a description for a module, and the slot layout for it.
 */
static void
make_spec(
	struct ir_module *module,
	const struct desc *desc,
	struct spec *spec)
{
	struct ir_agg_leaf leaves[2];
	unsigned part_size;

	memset(spec, 0, sizeof(*spec));
	part_size = ir_type_size(desc->ir);
	spec->part = desc->ir;
	spec->components = 1;
	spec->size = part_size;
	spec->align = part_size;

	/* An integer, a boolean or a floating value is one part. */
	spec->type.ir = desc->ir;
	spec->type.agg = NULL;
	if (desc->kind == KIND_INT && desc->is_signed)
		spec->type.flags = OM_T_SIGNED;
	if (desc->kind == KIND_BOOL)
		spec->type.flags = OM_T_BOOL;
	if (desc->kind != KIND_COMPLEX)
		return;

	/* A complex number is two parts in memory, the imaginary part after the real one. */
	memset(leaves, 0, sizeof(leaves));
	leaves[0].offset = 0;
	leaves[0].type = desc->ir;
	leaves[1].offset = part_size;
	leaves[1].type = desc->ir;
	spec->type.ir = IR_BLK;
	spec->type.flags = OM_T_COMPLEX;
	spec->type.agg = ir_agg_new(module, 2 * part_size, part_size, 2, leaves);
	spec->components = 2;
	spec->size = 2 * part_size;
	spec->imag = part_size;
}

/*
 * Stores the bits of a value at address, each part with its own type.
 */
static void
emit_put(
	struct ir_builder *b,
	ir_vreg address,
	const struct spec *spec,
	const struct value *value)
{
	ir_vreg constant;
	int64_t offset;
	unsigned c;

	for (c = 0; c < spec->components; c++) {
		offset = (c == 0) ? 0 : (int64_t)spec->imag;
		if (ir_type_is_float(spec->part)) {
			/* A floating part is a constant of its bits, low word then high word. */
			constant = ir_emit_const(b, spec->part, value->w[2 * c], value->w[2 * c + 1]);
			ir_emit_store(b, spec->part, ir_opd_vreg(address), offset, ir_opd_vreg(constant), ir_type_size(spec->part), 0);
		} else {
			/* An integer part is an immediate. */
			ir_emit_store(b, spec->part, ir_opd_vreg(address), offset, ir_opd_imm(value->w[2 * c]), ir_type_size(spec->part), 0);
		}
	}
}

/*
 * Emits the comparison of one chunk of memory, read as the integer type,
 * with the expected bits; adds weight to sum when they differ.
 *
 * Returns the register of the new sum, or of the first term when sum is 0.
 */
static ir_vreg
emit_chunk(
	struct ir_builder *b,
	ir_vreg address,
	int64_t offset,
	enum ir_type type,
	uint64_t expected,
	unsigned weight,
	ir_vreg sum)
{
	ir_vreg loaded;
	ir_vreg differs;
	ir_vreg term;

	loaded = ir_emit_load(b, type, ir_opd_vreg(address), offset, ir_type_size(type), 0);
	differs = ir_emit_compare(b, IR_ICMP, IR_NE, type, ir_opd_vreg(loaded), ir_opd_imm(expected));

	/* The weight tells which chunk differs. */
	term = differs;
	if (weight != 1)
		term = ir_emit_binary(b, IR_MUL, IR_I32, ir_opd_vreg(differs), ir_opd_imm(weight));

	if (sum == 0)
		return term;

	return ir_emit_binary(b, IR_ADD, IR_I32, ir_opd_vreg(sum), ir_opd_vreg(term));
}

/*
 * Emits the comparison of the memory at address with the value, read as
 * integers.
 *
 * Returns an I32 register that is 0 when they are equal and otherwise the sum
 * of 1, 2, 4 and 8 for the low and high word of the real part and the low
 * and high word of the imaginary part that differ.
 */
static ir_vreg
emit_diff(
	struct ir_builder *b,
	ir_vreg address,
	const struct spec *spec,
	const struct value *value)
{
	enum ir_type low_type;
	enum ir_type high_type;
	int64_t offset;
	int64_t high_offset;
	ir_vreg sum;
	unsigned c;

	/* A floating part is read as the integers of its bytes. */
	low_type = spec->part;
	high_type = IR_VOID;
	high_offset = 0;
	if (spec->part == IR_F32) {
		low_type = IR_I32;
	} else if (spec->part == IR_F64) {
		low_type = IR_I64;
	} else if (spec->part == IR_F80) {
		low_type = IR_I64;
		high_type = IR_I16;
		high_offset = 8;
	} else if (spec->part == IR_F128) {
		low_type = IR_I64;
		high_type = IR_I64;
		high_offset = 8;
	}

	/* Each part compares the low word and, for the 80-bit and 128-bit types, the high word. */
	sum = 0;
	for (c = 0; c < spec->components; c++) {
		offset = (c == 0) ? 0 : (int64_t)spec->imag;
		sum = emit_chunk(b, address, offset, low_type, value->w[2 * c], 1U << (2 * c), sum);
		if (high_type != IR_VOID)
			sum = emit_chunk(b, address, offset + high_offset, high_type, value->w[2 * c + 1], 2U << (2 * c), sum);
	}

	return sum;
}

/*
 * Runs om_reduce_init of op on a slot of the type and checks the bits of
 * the slot.
 */
static void
check_identity(
	const struct zc_target *target,
	const char *label,
	const struct desc *desc,
	enum om_op op,
	const struct value *expected)
{
	struct fixture f;
	struct spec spec;
	uint32_t slot;
	ir_vreg address;
	ir_vreg diff;

	fixture_open(&f, target);
	make_spec(&f.module, desc, &spec);

	/* The identity is stored into a slot and the slot compared with the bits. */
	slot = ir_slot_new(f.func, spec.size, spec.align, NULL);
	address = ir_emit_slotaddr(&f.builder, slot);
	om_reduce_init(&f.builder, op, &spec.type, ir_opd_vreg(address));
	diff = emit_diff(&f.builder, address, &spec, expected);
	ir_emit_ret(&f.builder, ir_opd_vreg(diff));

	run_main(&f, 0, label);
	fixture_close(&f);
}

/*
 * check_identity for a type whose expected bits are one word.
 */
static void
check_scalar_identity(
	const struct zc_target *target,
	const char *label,
	const struct desc *desc,
	enum om_op op,
	uint64_t bits)
{
	struct value expected;

	memset(&expected, 0, sizeof(expected));
	expected.w[0] = bits;
	check_identity(target, label, desc, op, &expected);
}

/*
 * Runs om_reduce_combine of the row on two slots and checks the original.
 */
static void
check_combine(
	const struct combine_row *row)
{
	struct fixture f;
	struct spec spec;
	uint32_t slot;
	ir_vreg orig;
	ir_vreg priv;
	ir_vreg diff;

	fixture_open(&f, row->target);
	make_spec(&f.module, row->desc, &spec);

	/* The two values are stored, combined, and the original compared with the result. */
	slot = ir_slot_new(f.func, spec.size, spec.align, NULL);
	orig = ir_emit_slotaddr(&f.builder, slot);
	slot = ir_slot_new(f.func, spec.size, spec.align, NULL);
	priv = ir_emit_slotaddr(&f.builder, slot);
	emit_put(&f.builder, orig, &spec, &row->orig);
	emit_put(&f.builder, priv, &spec, &row->priv);
	om_reduce_combine(&f.builder, row->op, &spec.type, ir_opd_vreg(orig), ir_opd_vreg(priv));
	diff = emit_diff(&f.builder, orig, &spec, &row->result);
	ir_emit_ret(&f.builder, ir_opd_vreg(diff));

	run_main(&f, 0, row->label);
	fixture_close(&f);
}

/*
 * The identities of the integer types (1a to 1e).
 */
static void
test_identity_integers(void)
{
	const struct zc_target *target;
	unsigned i;
	unsigned w;

	target = &zc_target_x86_64;

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.1): the identity of + - | ^ ||
	 * and .neqv. is 0.
	 */
	for (i = 0; i < 8; i++) {
		for (w = 0; w < 6; w++)
			check_scalar_identity(target, "1a zero identities", int_descs[i], zero_ops[w], 0);
	}

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.1): the identity of * && and
	 * .eqv. is 1.
	 */
	for (i = 0; i < 8; i++) {
		for (w = 0; w < 3; w++)
			check_scalar_identity(target, "1b one identities", int_descs[i], one_ops[w], 1);
	}

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.1): the identity of & is all
	 * bits one, which is the width's mask whatever the signedness.
	 */
	for (i = 0; i < 8; i++)
		check_scalar_identity(target, "1c and identity", int_descs[i], OM_OP_AND, all_ones[i / 2]);

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.2): the identity of max is the
	 * least value of the type and of min the greatest; for a signed type
	 * they are 0x80..0 and 0x7f..f of the width.
	 */
	for (i = 0; i < 8; i += 2) {
		check_scalar_identity(target, "1d signed max", int_descs[i], OM_OP_MAX, signed_least[i / 2]);
		check_scalar_identity(target, "1d signed min", int_descs[i], OM_OP_MIN, signed_greatest[i / 2]);
	}

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.2): for an unsigned type the
	 * least value is 0 and the greatest has all bits one.
	 */
	for (i = 1; i < 8; i += 2) {
		check_scalar_identity(target, "1e unsigned max", int_descs[i], OM_OP_MAX, 0);
		check_scalar_identity(target, "1e unsigned min", int_descs[i], OM_OP_MIN, all_ones[i / 2]);
	}
}

/*
 * The identities of a boolean (1f).
 */
static void
test_identity_bool(void)
{
	static const enum om_op ones[5] = {
		OM_OP_AND, OM_OP_MUL, OM_OP_LAND, OM_OP_MIN, OM_OP_EQV
	};
	static const enum om_op zeros[7] = {
		OM_OP_ADD, OM_OP_SUB, OM_OP_OR, OM_OP_XOR, OM_OP_LOR, OM_OP_NEQV, OM_OP_MAX
	};
	unsigned i;

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.1 and Table 5.2) with a
	 * boolean's values 0 and 1: the identities that are all bits one or
	 * 1, and the greatest value for min, are 1 (.eqv. is .true.).
	 */
	for (i = 0; i < 5; i++)
		check_scalar_identity(&zc_target_x86_64, "1f bool one", &d_bool, ones[i], 1);

	/* Expected from the same tables: the others are 0, and the least value for max is 0. */
	for (i = 0; i < 7; i++)
		check_scalar_identity(&zc_target_x86_64, "1f bool zero", &d_bool, zeros[i], 0);
}

/*
 * The identities of the floating types (1g).
 */
static void
test_identity_float(void)
{
	static const enum om_op zero_ops_f[3] = { OM_OP_ADD, OM_OP_SUB, OM_OP_LOR };
	static const enum om_op one_ops_f[2] = { OM_OP_MUL, OM_OP_LAND };
	struct value zero;
	struct value one;
	struct value least;
	struct value greatest;
	unsigned i;

	memset(&zero, 0, sizeof(zero));
	memset(&one, 0, sizeof(one));
	memset(&least, 0, sizeof(least));
	memset(&greatest, 0, sizeof(greatest));

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.1 and Table 5.2) with IEEE
	 * 754-2008 binary32: 0 for + - ||, 1.0 (0x3f800000) for * &&, and
	 * for max and min minus infinity (0xff800000) and plus infinity
	 * (0x7f800000).
	 */
	one.w[0] = 0x3f800000;
	least.w[0] = 0xff800000;
	greatest.w[0] = 0x7f800000;
	for (i = 0; i < 3; i++)
		check_identity(&zc_target_x86_64, "1g f32 zero", &d_f32, zero_ops_f[i], &zero);
	for (i = 0; i < 2; i++)
		check_identity(&zc_target_x86_64, "1g f32 one", &d_f32, one_ops_f[i], &one);
	check_identity(&zc_target_x86_64, "1g f32 max", &d_f32, OM_OP_MAX, &least);
	check_identity(&zc_target_x86_64, "1g f32 min", &d_f32, OM_OP_MIN, &greatest);

	/* The same with binary64: 1.0 is 0x3ff0..., the infinities are 0xfff0... and 0x7ff0.... */
	one.w[0] = 0x3ff0000000000000;
	least.w[0] = 0xfff0000000000000;
	greatest.w[0] = 0x7ff0000000000000;
	for (i = 0; i < 3; i++)
		check_identity(&zc_target_x86_64, "1g f64 zero", &d_f64, zero_ops_f[i], &zero);
	for (i = 0; i < 2; i++)
		check_identity(&zc_target_x86_64, "1g f64 one", &d_f64, one_ops_f[i], &one);
	check_identity(&zc_target_x86_64, "1g f64 max", &d_f64, OM_OP_MAX, &least);
	check_identity(&zc_target_x86_64, "1g f64 min", &d_f64, OM_OP_MIN, &greatest);

	/*
	 * The x87 extended format: the significand (low 64 bits) has its
	 * integer bit set, 1.0 has the exponent 0x3fff, the infinities
	 * have the exponent 0x7fff with the sign in the top bit.
	 */
	one.w[0] = 0x8000000000000000;
	one.w[1] = 0x3fff;
	least.w[0] = 0x8000000000000000;
	least.w[1] = 0xffff;
	greatest.w[0] = 0x8000000000000000;
	greatest.w[1] = 0x7fff;
	for (i = 0; i < 3; i++)
		check_identity(&zc_target_x86_64, "1g f80 zero", &d_f80, zero_ops_f[i], &zero);
	for (i = 0; i < 2; i++)
		check_identity(&zc_target_x86_64, "1g f80 one", &d_f80, one_ops_f[i], &one);
	check_identity(&zc_target_x86_64, "1g f80 max", &d_f80, OM_OP_MAX, &least);
	check_identity(&zc_target_x86_64, "1g f80 min", &d_f80, OM_OP_MIN, &greatest);

	/* binary128: the high 64 bits hold the sign, the exponent 0x3fff or 0x7fff and a zero fraction; the low 64 bits are 0. */
	one.w[0] = 0;
	one.w[1] = 0x3fff000000000000;
	least.w[0] = 0;
	least.w[1] = 0xffff000000000000;
	greatest.w[0] = 0;
	greatest.w[1] = 0x7fff000000000000;
	for (i = 0; i < 3; i++)
		check_identity(&zc_target_riscv64, "1g f128 zero", &d_f128, zero_ops_f[i], &zero);
	for (i = 0; i < 2; i++)
		check_identity(&zc_target_riscv64, "1g f128 one", &d_f128, one_ops_f[i], &one);
	check_identity(&zc_target_riscv64, "1g f128 max", &d_f128, OM_OP_MAX, &least);
	check_identity(&zc_target_riscv64, "1g f128 min", &d_f128, OM_OP_MIN, &greatest);
}

/*
 * The identities of complex numbers (1h, 1i).
 */
static void
test_identity_complex(void)
{
	struct value value;

	/*
	 * Expected from the om_reduce_init contract and [OMP52] 5.5.3 (Table
	 * 5.1): the identity of + - || is 0 in the real part and the
	 * identity of * && is 1.0 (0x3ff0000000000000 for binary64); the
	 * imaginary part is +0.0.
	 */
	memset(&value, 0, sizeof(value));
	check_identity(&zc_target_x86_64, "1h c64 add", &d_c64, OM_OP_ADD, &value);
	check_identity(&zc_target_x86_64, "1h c64 sub", &d_c64, OM_OP_SUB, &value);
	check_identity(&zc_target_x86_64, "1h c64 lor", &d_c64, OM_OP_LOR, &value);
	value.w[0] = 0x3ff0000000000000;
	check_identity(&zc_target_x86_64, "1h c64 mul", &d_c64, OM_OP_MUL, &value);
	check_identity(&zc_target_x86_64, "1h c64 land", &d_c64, OM_OP_LAND, &value);

	/* The same for binary32: 1.0 is 0x3f800000. */
	memset(&value, 0, sizeof(value));
	value.w[0] = 0x3f800000;
	check_identity(&zc_target_x86_64, "1i c32 mul", &d_c32, OM_OP_MUL, &value);
	memset(&value, 0, sizeof(value));
	check_identity(&zc_target_x86_64, "1i c32 add", &d_c32, OM_OP_ADD, &value);
}

/*
 * The combiners of the integer types (2a to 2m).
 */
static void
test_combine_integers(void)
{
	static const struct combine_row rows[] = {
		/* Expected from [OMP52] 5.5.3 (Table 5.1): omp_out += omp_in, with wrap in 32 bits: 0x7fffffff + 1 is 0x80000000. */
		{ "2a add wrap", &zc_target_x86_64, &d_i32s, OM_OP_ADD, { { 0x7fffffff } }, { { 1 } }, { { 0x80000000 } } },
		/* The - identifier combines with +: 10 + 3 is 13. */
		{ "2b sub", &zc_target_x86_64, &d_i32s, OM_OP_SUB, { { 10 } }, { { 3 } }, { { 13 } } },
		/* omp_out *= omp_in: 6 * 7 is 42. */
		{ "2c mul", &zc_target_x86_64, &d_i32s, OM_OP_MUL, { { 6 } }, { { 7 } }, { { 42 } } },
		/* The bit operations of 0xf0 and 0x3c: and 0x30, or 0xfc, xor 0xcc. */
		{ "2d and", &zc_target_x86_64, &d_i32s, OM_OP_AND, { { 0xf0 } }, { { 0x3c } }, { { 0x30 } } },
		{ "2d or", &zc_target_x86_64, &d_i32s, OM_OP_OR, { { 0xf0 } }, { { 0x3c } }, { { 0xfc } } },
		{ "2d xor", &zc_target_x86_64, &d_i32s, OM_OP_XOR, { { 0xf0 } }, { { 0x3c } }, { { 0xcc } } },
		/* && compares each operand with 0 and gives 1 or 0. */
		{ "2e land 2 0", &zc_target_x86_64, &d_i32s, OM_OP_LAND, { { 2 } }, { { 0 } }, { { 0 } } },
		{ "2e land 2 5", &zc_target_x86_64, &d_i32s, OM_OP_LAND, { { 2 } }, { { 5 } }, { { 1 } } },
		{ "2e land 0 0", &zc_target_x86_64, &d_i32s, OM_OP_LAND, { { 0 } }, { { 0 } }, { { 0 } } },
		{ "2e land 0 5", &zc_target_x86_64, &d_i32s, OM_OP_LAND, { { 0 } }, { { 5 } }, { { 0 } } },
		/* || likewise. */
		{ "2f lor 0 0", &zc_target_x86_64, &d_i32s, OM_OP_LOR, { { 0 } }, { { 0 } }, { { 0 } } },
		{ "2f lor 0 7", &zc_target_x86_64, &d_i32s, OM_OP_LOR, { { 0 } }, { { 7 } }, { { 1 } } },
		{ "2f lor 3 0", &zc_target_x86_64, &d_i32s, OM_OP_LOR, { { 3 } }, { { 0 } }, { { 1 } } },
		{ "2f lor 3 5", &zc_target_x86_64, &d_i32s, OM_OP_LOR, { { 3 } }, { { 5 } }, { { 1 } } },
		/* .eqv. is true when both are true or both false, .neqv. when they differ. */
		{ "2g eqv 0 0", &zc_target_x86_64, &d_i32s, OM_OP_EQV, { { 0 } }, { { 0 } }, { { 1 } } },
		{ "2g eqv 2 0", &zc_target_x86_64, &d_i32s, OM_OP_EQV, { { 2 } }, { { 0 } }, { { 0 } } },
		{ "2g eqv 2 3", &zc_target_x86_64, &d_i32s, OM_OP_EQV, { { 2 } }, { { 3 } }, { { 1 } } },
		{ "2g neqv 0 0", &zc_target_x86_64, &d_i32s, OM_OP_NEQV, { { 0 } }, { { 0 } }, { { 0 } } },
		{ "2g neqv 2 0", &zc_target_x86_64, &d_i32s, OM_OP_NEQV, { { 2 } }, { { 0 } }, { { 1 } } },
		{ "2g neqv 2 3", &zc_target_x86_64, &d_i32s, OM_OP_NEQV, { { 2 } }, { { 3 } }, { { 0 } } },
		/* Table 5.2: a signed max or min compares as signed: -5 < 3. */
		{ "2h smax -5 3", &zc_target_x86_64, &d_i32s, OM_OP_MAX, { { 0xfffffffb } }, { { 3 } }, { { 3 } } },
		{ "2h smax 3 -5", &zc_target_x86_64, &d_i32s, OM_OP_MAX, { { 3 } }, { { 0xfffffffb } }, { { 3 } } },
		{ "2h smin -5 3", &zc_target_x86_64, &d_i32s, OM_OP_MIN, { { 0xfffffffb } }, { { 3 } }, { { 0xfffffffb } } },
		{ "2h smin 3 -5", &zc_target_x86_64, &d_i32s, OM_OP_MIN, { { 3 } }, { { 0xfffffffb } }, { { 0xfffffffb } } },
		/* An unsigned max or min compares as unsigned: 0xfffffffb > 3. */
		{ "2i umax", &zc_target_x86_64, &d_i32u, OM_OP_MAX, { { 0xfffffffb } }, { { 3 } }, { { 0xfffffffb } } },
		{ "2i umin", &zc_target_x86_64, &d_i32u, OM_OP_MIN, { { 0xfffffffb } }, { { 3 } }, { { 3 } } },
		{ "2i umax 3 big", &zc_target_x86_64, &d_i32u, OM_OP_MAX, { { 3 } }, { { 0xfffffffb } }, { { 0xfffffffb } } },
		/* In 8 bits 0x80 is -128 when signed and 128 when unsigned, and 0x7f is 127. */
		{ "2j i8 smax", &zc_target_x86_64, &d_i8s, OM_OP_MAX, { { 0x80 } }, { { 0x7f } }, { { 0x7f } } },
		{ "2j i8 umax", &zc_target_x86_64, &d_i8u, OM_OP_MAX, { { 0x80 } }, { { 0x7f } }, { { 0x80 } } },
		/* In 64 bits 0x8000000000000000 is the least signed value. */
		{ "2k i64 smin", &zc_target_x86_64, &d_i64s, OM_OP_MIN, { { 0 } }, { { 0x8000000000000000 } }, { { 0x8000000000000000 } } },
		{ "2k i64 umin", &zc_target_x86_64, &d_i64u, OM_OP_MIN, { { 0 } }, { { 0x8000000000000000 } }, { { 0 } } },
		/* In 16 bits 0x100 is not 0, so && with 1 is 1. */
		{ "2l i16 land", &zc_target_x86_64, &d_i16s, OM_OP_LAND, { { 0x100 } }, { { 1 } }, { { 1 } } },
		/* In 64 bits 0x100000000 is not 0, so || with 0 is 1. */
		{ "2m i64 lor", &zc_target_x86_64, &d_i64s, OM_OP_LOR, { { 0 } }, { { 0x100000000 } }, { { 1 } } },
		/* The narrow and wide types add in their own width: 0xff + 1 is 0 in 8 bits and 0x100 in 16. */
		{ "2n i8 add", &zc_target_x86_64, &d_i8u, OM_OP_ADD, { { 0xff } }, { { 1 } }, { { 0 } } },
		{ "2n i16 add", &zc_target_x86_64, &d_i16u, OM_OP_ADD, { { 0xff } }, { { 1 } }, { { 0x100 } } },
		{ "2n i64 add", &zc_target_x86_64, &d_i64u, OM_OP_ADD, { { 0xffffffff } }, { { 1 } }, { { 0x100000000 } } },
		{ "2n i64 mul", &zc_target_x86_64, &d_i64u, OM_OP_MUL, { { 0x100000000 } }, { { 3 } }, { { 0x300000000 } } },
		/* The bit operations in 8 bits: 0x0f and 0x3c is 0x0c, or is 0x3f, xor is 0x33. */
		{ "2o i8 and", &zc_target_x86_64, &d_i8u, OM_OP_AND, { { 0x0f } }, { { 0x3c } }, { { 0x0c } } },
		{ "2o i8 or", &zc_target_x86_64, &d_i8u, OM_OP_OR, { { 0x0f } }, { { 0x3c } }, { { 0x3f } } },
		{ "2o i8 xor", &zc_target_x86_64, &d_i8u, OM_OP_XOR, { { 0x0f } }, { { 0x3c } }, { { 0x33 } } },
		/* The logical operators in the other widths: 0x80 in 8 bits and 0x100000000 in 64 are not 0. */
		{ "2p i8 land", &zc_target_x86_64, &d_i8s, OM_OP_LAND, { { 0x80 } }, { { 0x01 } }, { { 1 } } },
		{ "2p i64 land", &zc_target_x86_64, &d_i64s, OM_OP_LAND, { { 0 } }, { { 5 } }, { { 0 } } },
		{ "2p i64 land high", &zc_target_x86_64, &d_i64s, OM_OP_LAND, { { 0x100000000 } }, { { 5 } }, { { 1 } } },
		{ "2p i16 lor", &zc_target_x86_64, &d_i16s, OM_OP_LOR, { { 0 } }, { { 0x8000 } }, { { 1 } } },
		{ "2p i64 eqv", &zc_target_x86_64, &d_i64s, OM_OP_EQV, { { 0x100000000 } }, { { 3 } }, { { 1 } } },
		{ "2p i64 neqv", &zc_target_x86_64, &d_i64s, OM_OP_NEQV, { { 0x100000000 } }, { { 0 } }, { { 1 } } },
		/* max in the other widths: 0x8000 is -32768 signed and 32768 unsigned. */
		{ "2q i16 smax", &zc_target_x86_64, &d_i16s, OM_OP_MAX, { { 0x8000 } }, { { 0x7fff } }, { { 0x7fff } } },
		{ "2q i16 umax", &zc_target_x86_64, &d_i16u, OM_OP_MAX, { { 0x8000 } }, { { 0x7fff } }, { { 0x8000 } } },
		{ "2q i64 smax", &zc_target_x86_64, &d_i64s, OM_OP_MAX, { { 0x8000000000000000 } }, { { 1 } }, { { 1 } } },
		{ "2q i64 umax", &zc_target_x86_64, &d_i64u, OM_OP_MAX, { { 0x8000000000000000 } }, { { 1 } }, { { 0x8000000000000000 } } },
		{ "2q i32 equal", &zc_target_x86_64, &d_i32s, OM_OP_MAX, { { 5 } }, { { 5 } }, { { 5 } } },
		/* The 32-bit target gives the same sum. */
		{ "2r i386 add", &zc_target_i386, &d_i32s, OM_OP_ADD, { { 0x7fffffff } }, { { 1 } }, { { 0x80000000 } } }
	};
	unsigned i;

	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
		check_combine(&rows[i]);
}

/*
 * The combiners of a boolean (3a to 3d).
 */
static void
test_combine_bool(void)
{
	static const struct combine_row rows[] = {
		/* Expected from C17 6.3.1.2: a _Bool result is 0 or 1, so 1 + 1 is 1, not 2. */
		{ "3a add", &zc_target_x86_64, &d_bool, OM_OP_ADD, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3a add 0 0", &zc_target_x86_64, &d_bool, OM_OP_ADD, { { 0 } }, { { 0 } }, { { 0 } } },
		/* The - identifier combines with +, * is the product, ^ differs: (0,1) gives 1, (1,0) gives 0, (1,1) gives 0. */
		{ "3b sub", &zc_target_x86_64, &d_bool, OM_OP_SUB, { { 0 } }, { { 1 } }, { { 1 } } },
		{ "3b mul", &zc_target_x86_64, &d_bool, OM_OP_MUL, { { 1 } }, { { 0 } }, { { 0 } } },
		{ "3b mul 1 1", &zc_target_x86_64, &d_bool, OM_OP_MUL, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3b xor", &zc_target_x86_64, &d_bool, OM_OP_XOR, { { 1 } }, { { 1 } }, { { 0 } } },
		/* max and min compare as unsigned: max(0,1) is 1 and min(1,0) is 0. */
		{ "3c max", &zc_target_x86_64, &d_bool, OM_OP_MAX, { { 0 } }, { { 1 } }, { { 1 } } },
		{ "3c min", &zc_target_x86_64, &d_bool, OM_OP_MIN, { { 1 } }, { { 0 } }, { { 0 } } },
		{ "3c max 1 0", &zc_target_x86_64, &d_bool, OM_OP_MAX, { { 1 } }, { { 0 } }, { { 1 } } },
		{ "3c min 0 1", &zc_target_x86_64, &d_bool, OM_OP_MIN, { { 0 } }, { { 1 } }, { { 0 } } },
		/* The logical and bit operations on 0 and 1. */
		{ "3d and", &zc_target_x86_64, &d_bool, OM_OP_AND, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3d or", &zc_target_x86_64, &d_bool, OM_OP_OR, { { 0 } }, { { 1 } }, { { 1 } } },
		{ "3d land", &zc_target_x86_64, &d_bool, OM_OP_LAND, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3d lor", &zc_target_x86_64, &d_bool, OM_OP_LOR, { { 0 } }, { { 0 } }, { { 0 } } },
		{ "3d lor 1 1", &zc_target_x86_64, &d_bool, OM_OP_LOR, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3d eqv", &zc_target_x86_64, &d_bool, OM_OP_EQV, { { 1 } }, { { 1 } }, { { 1 } } },
		{ "3d neqv", &zc_target_x86_64, &d_bool, OM_OP_NEQV, { { 1 } }, { { 1 } }, { { 0 } } },
		{ "3d eqv 0 1", &zc_target_x86_64, &d_bool, OM_OP_EQV, { { 0 } }, { { 1 } }, { { 0 } } },
		{ "3d neqv 0 1", &zc_target_x86_64, &d_bool, OM_OP_NEQV, { { 0 } }, { { 1 } }, { { 1 } } }
	};
	unsigned i;

	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
		check_combine(&rows[i]);
}

/*
 * The combiners of the floating types (4a to 4j).
 */
static void
test_combine_float(void)
{
	static const struct combine_row rows[] = {
		/* Expected from [OMP52] 5.5.3 (Table 5.1) with IEEE 754 binary64: 1.5 is 0x3ff8..., 2.25 is 0x4002..., 3.75 is 0x400e.... */
		{ "4a add", &zc_target_x86_64, &d_f64, OM_OP_ADD, { { 0x3ff8000000000000 } }, { { 0x4002000000000000 } }, { { 0x400e000000000000 } } },
		{ "4a sub", &zc_target_x86_64, &d_f64, OM_OP_SUB, { { 0x3ff8000000000000 } }, { { 0x4002000000000000 } }, { { 0x400e000000000000 } } },
		/* 1.5 * 2.0 is 3.0 (0x4008...). */
		{ "4b mul", &zc_target_x86_64, &d_f64, OM_OP_MUL, { { 0x3ff8000000000000 } }, { { 0x4000000000000000 } }, { { 0x4008000000000000 } } },
		/* Table 5.2: max(1.5, 2.25) and max(2.25, 1.5) are 2.25, min of both is 1.5. */
		{ "4c max", &zc_target_x86_64, &d_f64, OM_OP_MAX, { { 0x3ff8000000000000 } }, { { 0x4002000000000000 } }, { { 0x4002000000000000 } } },
		{ "4c max 2", &zc_target_x86_64, &d_f64, OM_OP_MAX, { { 0x4002000000000000 } }, { { 0x3ff8000000000000 } }, { { 0x4002000000000000 } } },
		{ "4c min", &zc_target_x86_64, &d_f64, OM_OP_MIN, { { 0x3ff8000000000000 } }, { { 0x4002000000000000 } }, { { 0x3ff8000000000000 } } },
		{ "4c min 2", &zc_target_x86_64, &d_f64, OM_OP_MIN, { { 0x4002000000000000 } }, { { 0x3ff8000000000000 } }, { { 0x3ff8000000000000 } } },
		/* Starting from the identity, max(-inf, 1.5) is 1.5 and min(+inf, 1.5) is 1.5. */
		{ "4d max", &zc_target_x86_64, &d_f64, OM_OP_MAX, { { 0xfff0000000000000 } }, { { 0x3ff8000000000000 } }, { { 0x3ff8000000000000 } } },
		{ "4d min", &zc_target_x86_64, &d_f64, OM_OP_MIN, { { 0x7ff0000000000000 } }, { { 0x3ff8000000000000 } }, { { 0x3ff8000000000000 } } },
		/* A comparison with NaN is false, so a NaN in the private copy does not replace the original. */
		{ "4e max nan", &zc_target_x86_64, &d_f64, OM_OP_MAX, { { 0x3ff8000000000000 } }, { { 0x7ff8000000000000 } }, { { 0x3ff8000000000000 } } },
		{ "4e min nan", &zc_target_x86_64, &d_f64, OM_OP_MIN, { { 0x3ff8000000000000 } }, { { 0x7ff8000000000000 } }, { { 0x3ff8000000000000 } } },
		/* The comparison is strict: +0.0 and -0.0 are equal, so the original +0.0 stays (omp_in > omp_out is false). */
		{ "4e max zeros", &zc_target_x86_64, &d_f64, OM_OP_MAX, { { 0 } }, { { 0x8000000000000000 } }, { { 0 } } },
		{ "4e min zeros", &zc_target_x86_64, &d_f64, OM_OP_MIN, { { 0 } }, { { 0x8000000000000000 } }, { { 0 } } },
		/* && compares each with 0.0 (NaN != 0 is true) and gives 1.0 or 0.0. */
		{ "4f land 0 2", &zc_target_x86_64, &d_f64, OM_OP_LAND, { { 0 } }, { { 0x4000000000000000 } }, { { 0 } } },
		{ "4f land 1.5 2", &zc_target_x86_64, &d_f64, OM_OP_LAND, { { 0x3ff8000000000000 } }, { { 0x4000000000000000 } }, { { 0x3ff0000000000000 } } },
		{ "4f land nan 1", &zc_target_x86_64, &d_f64, OM_OP_LAND, { { 0x7ff8000000000000 } }, { { 0x3ff0000000000000 } }, { { 0x3ff0000000000000 } } },
		{ "4f land 1 0", &zc_target_x86_64, &d_f64, OM_OP_LAND, { { 0x3ff0000000000000 } }, { { 0 } }, { { 0 } } },
		/* || likewise: -3.0 is 0xc008.... */
		{ "4g lor 0 0", &zc_target_x86_64, &d_f64, OM_OP_LOR, { { 0 } }, { { 0 } }, { { 0 } } },
		{ "4g lor 0 -3", &zc_target_x86_64, &d_f64, OM_OP_LOR, { { 0 } }, { { 0xc008000000000000 } }, { { 0x3ff0000000000000 } } },
		{ "4g lor 2 0", &zc_target_x86_64, &d_f64, OM_OP_LOR, { { 0x4000000000000000 } }, { { 0 } }, { { 0x3ff0000000000000 } } },
		{ "4g lor 2 3", &zc_target_x86_64, &d_f64, OM_OP_LOR, { { 0x4000000000000000 } }, { { 0x4008000000000000 } }, { { 0x3ff0000000000000 } } },
		/* binary32: 1.5f is 0x3fc00000, 2.25f is 0x40100000, 3.75f is 0x40700000, 2.0f is 0x40000000, 3.0f is 0x40400000. */
		{ "4h f32 add", &zc_target_x86_64, &d_f32, OM_OP_ADD, { { 0x3fc00000 } }, { { 0x40100000 } }, { { 0x40700000 } } },
		{ "4h f32 mul", &zc_target_x86_64, &d_f32, OM_OP_MUL, { { 0x3fc00000 } }, { { 0x40000000 } }, { { 0x40400000 } } },
		{ "4h f32 max", &zc_target_x86_64, &d_f32, OM_OP_MAX, { { 0x3fc00000 } }, { { 0x40100000 } }, { { 0x40100000 } } },
		{ "4h f32 min", &zc_target_x86_64, &d_f32, OM_OP_MIN, { { 0x40100000 } }, { { 0x3fc00000 } }, { { 0x3fc00000 } } },
		{ "4h f32 lor", &zc_target_x86_64, &d_f32, OM_OP_LOR, { { 0 } }, { { 0x40100000 } }, { { 0x3f800000 } } },
		/* x87 extended: 1.0 + 1.0 is 2.0, the exponent 0x4000 and the same significand. */
		{ "4i f80 add", &zc_target_x86_64, &d_f80, OM_OP_ADD, { { 0x8000000000000000, 0x3fff } }, { { 0x8000000000000000, 0x3fff } }, { { 0x8000000000000000, 0x4000 } } },
		{ "4i f80 max", &zc_target_x86_64, &d_f80, OM_OP_MAX, { { 0x8000000000000000, 0x3fff } }, { { 0x8000000000000000, 0x4000 } }, { { 0x8000000000000000, 0x4000 } } },
		{ "4i f80 lor", &zc_target_x86_64, &d_f80, OM_OP_LOR, { { 0, 0 } }, { { 0x8000000000000000, 0x4000 } }, { { 0x8000000000000000, 0x3fff } } },
		/* binary128: 1.0 + 1.0 is 2.0, the high word 0x4000.... */
		{ "4j f128 add", &zc_target_riscv64, &d_f128, OM_OP_ADD, { { 0, 0x3fff000000000000 } }, { { 0, 0x3fff000000000000 } }, { { 0, 0x4000000000000000 } } },
		{ "4j f128 min", &zc_target_riscv64, &d_f128, OM_OP_MIN, { { 0, 0x4000000000000000 } }, { { 0, 0x3fff000000000000 } }, { { 0, 0x3fff000000000000 } } }
	};
	unsigned i;

	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
		check_combine(&rows[i]);
}

/*
 * The combiners of complex numbers (5a, 5b).
 */
static void
test_combine_complex(void)
{
	static const struct combine_row rows[] = {
		/* Expected from [OMP52] 5.5.3 (Table 5.1): the parts are added; (1.5 + 2.0i) + (2.25 - 1.0i) is 3.75 + 1.0i. */
		{ "5a add", &zc_target_x86_64, &d_c64, OM_OP_ADD,
		  { { 0x3ff8000000000000, 0, 0x4000000000000000 } },
		  { { 0x4002000000000000, 0, 0xbff0000000000000 } },
		  { { 0x400e000000000000, 0, 0x3ff0000000000000 } } },
		{ "5a sub", &zc_target_x86_64, &d_c64, OM_OP_SUB,
		  { { 0x3ff8000000000000, 0, 0x4000000000000000 } },
		  { { 0x4002000000000000, 0, 0xbff0000000000000 } },
		  { { 0x400e000000000000, 0, 0x3ff0000000000000 } } },
		/* binary32: (1.5f + 0i) + (2.25f + 1.0f i) is 3.75f + 1.0f i. */
		{ "5b add", &zc_target_x86_64, &d_c32, OM_OP_ADD,
		  { { 0x3fc00000, 0, 0 } },
		  { { 0x40100000, 0, 0x3f800000 } },
		  { { 0x40700000, 0, 0x3f800000 } } }
	};
	unsigned i;

	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++)
		check_combine(&rows[i]);
}

/*
 * The lock and unlock (6a).
 */
static void
test_lock(void)
{
	struct fixture f;

	/*
	 * Expected from the runtime's entry names: om_reduce_lock calls
	 * __zomp_reduce_enter, om_reduce_unlock __zomp_reduce_exit, and the
	 * program then needs the runtime.
	 */
	fixture_open(&f, &zc_target_x86_64);
	CHECK_I64(f.module.omp_runtime_used, 0);
	om_reduce_lock(&f.builder);
	om_reduce_unlock(&f.builder);
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	CHECK_I64(f.module.omp_runtime_used, 1);
	expect_text(&f, "func $main global () -> i32 {\nb0:\n  call.void $__zomp_reduce_enter()\n  call.void $__zomp_reduce_exit()\n  ret 0\n}\n");
	expect_verified(&f);
	fixture_close(&f);
}

/*
 * Each builder with no current block (6b): a new block is made first.
 */
static void
test_after_return(void)
{
	struct fixture f;
	struct spec spec;
	ir_vreg address;
	ir_vreg other;
	unsigned which;

	for (which = 0; which < 4; which++) {
		fixture_open(&f, &zc_target_x86_64);
		make_spec(&f.module, &d_i32s, &spec);
		address = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 4, 4, NULL));
		other = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 4, 4, NULL));
		ir_emit_ret(&f.builder, ir_opd_imm(0));

		/* The builder has no block after the return; each builder makes one. */
		CHECK(f.builder.block == NULL);
		if (which == 0)
			om_reduce_init(&f.builder, OM_OP_ADD, &spec.type, ir_opd_vreg(address));
		else if (which == 1)
			om_reduce_combine(&f.builder, OM_OP_ADD, &spec.type, ir_opd_vreg(address), ir_opd_vreg(other));
		else if (which == 2)
			om_reduce_lock(&f.builder);
		else
			om_reduce_unlock(&f.builder);

		CHECK(f.builder.block != NULL);
		ir_emit_ret(&f.builder, ir_opd_imm(0));
		expect_verified(&f);
		fixture_close(&f);
	}
}

/*
 * The text of a few builders (6c to 6e).
 */
static void
test_text(void)
{
	struct fixture f;
	struct spec spec;
	ir_vreg orig;
	ir_vreg priv;

	/*
	 * Expected from the order the combiner is specified in: load of the
	 * original and of the private copy, the comparison of the private
	 * copy with the original (signed), the branch, the store in the block
	 * taken and the join.
	 */
	fixture_open(&f, &zc_target_x86_64);
	make_spec(&f.module, &d_i32s, &spec);
	orig = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 4, 4, NULL));
	priv = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 4, 4, NULL));
	om_reduce_combine(&f.builder, OM_OP_MAX, &spec.type, ir_opd_vreg(orig), ir_opd_vreg(priv));
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	expect_text(&f, "func $main global () -> i32 {\n  slot s0 size 4 align 4 taken\n  slot s1 size 4 align 4 taken\nb0:\n  v1 = slotaddr s0\n  v2 = slotaddr s1\n  v3 = load.i32 [v1+0] align 4\n  v4 = load.i32 [v2+0] align 4\n  v5 = icmp.sgt.i32 v4, v3\n  cbr v5, b1, b2\nb1:\n  store.i32 [v1+0], v4 align 4\n  br b2\nb2:\n  ret 0\n}\n");
	fixture_close(&f);

	/*
	 * Expected from C17 6.3.1.2: a boolean sum is added in I8, compared
	 * with 0 and the truth value converted back to I8 before the store.
	 */
	fixture_open(&f, &zc_target_x86_64);
	make_spec(&f.module, &d_bool, &spec);
	orig = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 1, 1, NULL));
	priv = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 1, 1, NULL));
	om_reduce_combine(&f.builder, OM_OP_ADD, &spec.type, ir_opd_vreg(orig), ir_opd_vreg(priv));
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	expect_text(&f, "func $main global () -> i32 {\n  slot s0 size 1 align 1 taken\n  slot s1 size 1 align 1 taken\nb0:\n  v1 = slotaddr s0\n  v2 = slotaddr s1\n  v3 = load.i8 [v1+0] align 1\n  v4 = load.i8 [v2+0] align 1\n  v5 = add.i8 v3, v4\n  v6 = icmp.ne.i8 v5, 0\n  v7 = trunc.i8.i32 v6\n  store.i8 [v1+0], v7 align 1\n  ret 0\n}\n");
	fixture_close(&f);

	/*
	 * Expected from [OMP52] 5.5.3 (Table 5.2): max of a double starts
	 * from minus infinity, the constant 0xfff0000000000000, stored as a
	 * double.
	 */
	fixture_open(&f, &zc_target_x86_64);
	make_spec(&f.module, &d_f64, &spec);
	orig = ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 8, 8, NULL));
	om_reduce_init(&f.builder, OM_OP_MAX, &spec.type, ir_opd_vreg(orig));
	ir_emit_ret(&f.builder, ir_opd_imm(0));
	expect_text(&f, "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f64 0xfff0000000000000\n  store.f64 [v1+0], v2 align 8\n  ret 0\n}\n");
	fixture_close(&f);
}

/*
 * Runs one internal error in a child process; returns 1 when the child dies
 * by SIGABRT and its message holds the row's message.
 */
static int
child_aborts(
	const struct abort_row *row)
{
	struct fixture f;
	struct om_type type;
	struct ir_agg_leaf leaves[2];
	char text[512];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	int status;
	int pipe_fds[2];

	/* The child's message is read through a pipe; its core dump is not wanted. */
	fflush(NULL);
	if (pipe(pipe_fds) != 0)
		return 0;

	child = fork();
	if (child < 0)
		return 0;

	if (child == 0) {
		check_child_no_core();
		close(pipe_fds[0]);
		dup2(pipe_fds[1], 2);

		fixture_open(&f, &zc_target_x86_64);
		memset(&type, 0, sizeof(type));
		type.ir = IR_I32;
		memset(leaves, 0, sizeof(leaves));
		leaves[0].offset = 0;
		leaves[0].type = IR_F64;
		leaves[1].offset = 8;
		leaves[1].type = IR_F64;
		switch (row->type) {
		case AT_POINTER:
			type.ir = IR_I64;
			type.flags = OM_T_POINTER;
			type.elem_size = 4;
			break;
		case AT_BLK_PLAIN:
			type.ir = IR_BLK;
			type.agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
			break;
		case AT_COMPLEX_ONE_LEAF:
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 8, 8, 1, leaves);
			break;
		case AT_COMPLEX_MIXED:
			leaves[1].type = IR_F32;
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
			break;
		case AT_COMPLEX_INT:
			leaves[0].type = IR_I64;
			leaves[1].type = IR_I64;
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
			break;
		case AT_COMPLEX_OFFSET:
			leaves[0].offset = 8;
			leaves[1].offset = 16;
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 24, 8, 2, leaves);
			break;
		case AT_COMPLEX_NO_AGG:
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			break;
		case AT_COMPLEX_NOT_BLK:
			type.ir = IR_F64;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
			break;
		case AT_VOID:
			type.ir = IR_VOID;
			break;
		case AT_I32:
			type.ir = IR_I32;
			break;
		case AT_BOOL:
			type.ir = IR_I8;
			type.flags = OM_T_BOOL;
			break;
		case AT_F64:
			type.ir = IR_F64;
			break;
		case AT_F32:
			type.ir = IR_F32;
			break;
		case AT_C64:
			type.ir = IR_BLK;
			type.flags = OM_T_COMPLEX;
			type.agg = ir_agg_new(&f.module, 16, 8, 2, leaves);
			break;
		}

		/* The address of a slot stands for both operands. */
		ir_emit_slotaddr(&f.builder, ir_slot_new(f.func, 16, 16, NULL));
		if (row->combine)
			om_reduce_combine(&f.builder, row->op, &type, ir_opd_vreg(1), ir_opd_vreg(1));
		else
			om_reduce_init(&f.builder, row->op, &type, ir_opd_vreg(1));

		/* Reaching here means no internal error was raised. */
		_exit(0);
	}

	/* Reads what the child said, then waits for it. */
	close(pipe_fds[1]);
	used = 0;
	while (used + 1 < sizeof(text)) {
		count = read(pipe_fds[0], text + used, sizeof(text) - 1 - used);
		if (count <= 0)
			break;

		used += (size_t)count;
	}

	text[used] = '\0';
	close(pipe_fds[0]);
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	/* Only an abort with that message counts. */
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(text, row->message) != NULL;
}

/*
 * The internal errors (7a to 7g).
 */
static void
test_aborts(void)
{
	static const struct abort_row rows[] = {
		/* A pointer is not an arithmetic type. */
		{ AT_POINTER, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_POINTER, OM_OP_ADD, 1, MESSAGE_TYPE },
		/* An aggregate that is not a complex number. */
		{ AT_BLK_PLAIN, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_BLK_PLAIN, OM_OP_ADD, 1, MESSAGE_TYPE },
		/* A complex number needs two leaves of one floating type, the first at 0, and a layout. */
		{ AT_COMPLEX_ONE_LEAF, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_COMPLEX_ONE_LEAF, OM_OP_ADD, 1, MESSAGE_TYPE },
		{ AT_COMPLEX_MIXED, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_COMPLEX_INT, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_COMPLEX_OFFSET, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_COMPLEX_NO_AGG, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_COMPLEX_NOT_BLK, OM_OP_ADD, 0, MESSAGE_TYPE },
		{ AT_VOID, OM_OP_ADD, 0, MESSAGE_TYPE },
		/* The operations that do not suit the type: & | ^ on a floating type, / and the shifts everywhere. */
		{ AT_F64, OM_OP_AND, 0, MESSAGE_PAIR },
		{ AT_F64, OM_OP_AND, 1, MESSAGE_PAIR },
		{ AT_F64, OM_OP_OR, 0, MESSAGE_PAIR },
		{ AT_F64, OM_OP_XOR, 1, MESSAGE_PAIR },
		{ AT_F64, OM_OP_EQV, 0, MESSAGE_PAIR },
		{ AT_F64, OM_OP_NEQV, 1, MESSAGE_PAIR },
		{ AT_F32, OM_OP_AND, 0, MESSAGE_PAIR },
		{ AT_I32, OM_OP_DIV, 0, MESSAGE_PAIR },
		{ AT_I32, OM_OP_DIV, 1, MESSAGE_PAIR },
		{ AT_I32, OM_OP_SHL, 0, MESSAGE_PAIR },
		{ AT_I32, OM_OP_SHL, 1, MESSAGE_PAIR },
		{ AT_I32, OM_OP_SHR, 1, MESSAGE_PAIR },
		{ AT_BOOL, OM_OP_DIV, 0, MESSAGE_PAIR },
		{ AT_F64, OM_OP_DIV, 1, MESSAGE_PAIR },
		/* A complex number: no * or logical operator in a combine, no max or min, no bit operations. */
		{ AT_C64, OM_OP_MUL, 1, MESSAGE_PAIR },
		{ AT_C64, OM_OP_LAND, 1, MESSAGE_PAIR },
		{ AT_C64, OM_OP_LOR, 1, MESSAGE_PAIR },
		{ AT_C64, OM_OP_MAX, 0, MESSAGE_PAIR },
		{ AT_C64, OM_OP_MIN, 1, MESSAGE_PAIR },
		{ AT_C64, OM_OP_AND, 0, MESSAGE_PAIR },
		{ AT_C64, OM_OP_EQV, 0, MESSAGE_PAIR },
		{ AT_C64, OM_OP_DIV, 0, MESSAGE_PAIR }
	};
	unsigned i;
	int aborted;

	for (i = 0; i < sizeof(rows) / sizeof(rows[0]); i++) {
		aborted = child_aborts(&rows[i]);
		CHECK(aborted);
		if (!aborted)
			printf("  abort row %u did not abort with its message\n", i);
	}
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* Identities. */
	test_identity_integers();
	test_identity_bool();
	test_identity_float();
	test_identity_complex();

	/* Combiners. */
	test_combine_integers();
	test_combine_bool();
	test_combine_float();
	test_combine_complex();

	/* The lock, the builders after a return, the text and the internal errors. */
	test_lock();
	test_after_return();
	test_text();
	test_aborts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_om_reduce");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
