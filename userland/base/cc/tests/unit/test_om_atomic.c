/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the atomic builder: each form of read, write, update and
 * capture for each type class, and the lowering of the memory order
 * ([OMP52] 4.3.1.3, 15.8.4).
 *
 * Each form and type is built in a small function and run with the
 * interpreter; the values are computed by hand.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. Integers of 8 to 64 bits: add, sub, and, or, xor with x on the left as
 *    an atomic read-modify-write; the others as a compare-exchange loop;
 *    read and write as atomic load and store.
 * 2. _Bool: every update as a compare-exchange loop, the result 0 or 1.
 * 3. Pointers: add and sub scaled by the element size.
 * 4. float and double: a compare-exchange loop on the integer of the same
 *    width.
 * 5. om_atomic_lock_enter and om_atomic_lock_exit (the front end's path
 *    for long double and complex): __zomp_atomic_enter and
 *    __zomp_atomic_exit, with a seq_cst fence before the enter and after
 *    the exit only for seq_cst.  om_atomic with a long double or complex
 *    type is an internal error (checked by the description, not run).
 * 6. Capture of the old and of the new value: the result register holds the
 *    right value.
 * 7. value on the left (x = value - x): computed in that order.
 * 8. The memory order table: seq_cst everywhere; acq_rel gives acquire for
 *    read, release for write and acq_rel for update; release on read and
 *    acquire on write become relaxed; the failure order is relaxed.
 * 9. op_type: signed char x = -128 with x /= -1 and op_type int: x becomes
 *    -128 (128 converted back to signed char, the wrap of the target), and
 *    no I8 division is emitted (an I8 sdiv of -128 by -1 traps on x86_64).
 * 10. int x = 1 with x += 0.5 and op_type double: x stays 1 (1.5 truncated);
 *     x = 3 with x -= 0.5: 2.
 * 11. _Bool x = 0 with x += 2 and op_type int: x becomes 1; x = 1 with
 *     x -= 1: 0.
 * 12. Shifts: unsigned char x = 0x81 with x <<= 1 and op_type int: x
 *     becomes 0x02 (0x102 converted back); int x = -8 with x >>= 1: -4
 *     (the arithmetic shift the compiler documents for negative values).
 */


#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* A 64-bit constant from its halves (C89 has no 64-bit literal). */
#define BITS64(high, low) (((uint64_t)(high) << 32) | (uint64_t)(low))

/* The flags of the types in the tables below, short. */
#define S OM_T_SIGNED
#define B OM_T_BOOL
#define P OM_T_POINTER

/* The messages of the internal errors. */
#define MSG_TYPE "OpenMP atomic on a type the builder does not take"
#define MSG_OP "OpenMP atomic operation does not suit its types"
#define MSG_KIND "OpenMP atomic with an unknown kind or memory order"

/* The instruction steps one case may run, so a loop that does not end stops. */
#define STEP_LIMIT 100000

/* What a row of the value table does. */
enum row_mode {
	ROW_UPDATE,
	ROW_READ,
	ROW_WRITE
};

/* Extra checks of a row on the form of the function. */
enum row_extra {
	EXTRA_NONE,
	EXTRA_COPY_POSITION,
	EXTRA_NO_NARROW_DIVISION
};

/*
 * A module with one function and a builder in its entry block, and the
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
	uint32_t x_symbol;
};

/*
 * One case of the value table: an atomic operation on an object $x of the
 * type x_ir, the operation's description, the initial bytes of $x and the
 * bytes and the result expected.
 */
struct row {
	const char *name;
	int i386;			/* 1 for the 32-bit target, else x86_64 */
	enum row_mode mode;
	enum ir_type x_ir;
	unsigned x_flags;
	uint64_t elem_size;
	uint64_t init;			/* the bits of x before */
	uint64_t expect;		/* the bits of x after */
	enum om_op op;
	int left;			/* the form x = value op x */
	enum ir_type op_ir;
	unsigned op_flags;
	int vreg;			/* the value is a constant register, else an immediate */
	uint64_t value;			/* the bits of the value */
	enum row_extra extra;
};

/*
 * The kinds of description an internal-error child process is given.
 */
enum error_case {
	ERR_F80_READ,
	ERR_COMPLEX_UPDATE,
	ERR_POINTER_MUL,
	ERR_POINTER_LEFT,
	ERR_F64_OP_I32,
	ERR_F64_AND,
	ERR_I32_OP_I16,
	ERR_CONSUME,
	ERR_OP_COMPLEX,
	ERR_NARROW_SHIFT_X_LEFT,
	ERR_KIND_RANGE,
	ERR_ORDER_RANGE,
	ERR_AGG,
	ERR_POINTER_WIDTH,
	ERR_POINTER_ELEM_ZERO,
	ERR_OP_RANGE,
	ERR_OP_TYPE_POINTER_FLAG,
	ERR_OP_TYPE_VOID,
	ERR_POINTER_OP_TYPE,
	ERR_F64_OP_F32,
	ERR_I32_AND_F64,
	ERR_BOOL_FLOAT,
	ERR_X_COMPLEX_FLAG,
	ERR_OP_COMPLEX_FLAG,
	ERR_OP_AGG,
	ERR_F32_OP_I64,
	ERR_COUNT
};

/*
 * The value table, x86_64 unless a row says i386.  Every update row is run
 * as an update, as a capture of the old value and as a capture of the new
 * one.  Each expected value is computed by hand from C17 and [OMP52].
 */
static const struct row rows[] = {
	/* Expected from [C17] 6.5.16.2 and 6.3.1.3: 0x7f + 1 = 0x80 in signed char (the target's wrap). */
	{ "1a", 0, ROW_UPDATE, IR_I8, S, 0, 0x7f, 0x80, OM_OP_ADD, 0, IR_I8, S, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.3: signed char x += int 0x101; the low 8 bits of the sum are 0x7f + 1 = 0x80. */
	{ "1b", 0, ROW_UPDATE, IR_I8, S, 0, 0x7f, 0x80, OM_OP_ADD, 0, IR_I32, S, 0, 0x101, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.3: the same sum with the int in a register. */
	{ "1b'", 0, ROW_UPDATE, IR_I8, S, 0, 0x7f, 0x80, OM_OP_ADD, 0, IR_I32, S, 1, 0x101, EXTRA_NONE },
	/* Expected from [C17] 6.2.5 (unsigned arithmetic wraps): 0 - 1 = 0xffff in 16 bits.  Only the API form; the C front end passes the promoted int. */
	{ "1c", 0, ROW_UPDATE, IR_I16, 0, 0, 0x0000, 0xffff, OM_OP_SUB, 0, IR_I16, 0, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.5.10: 0xf0f0f0f0 & 0x0ff00ff0 = 0x00f000f0. */
	{ "1d-and", 0, ROW_UPDATE, IR_I32, 0, 0, 0xf0f0f0f0, 0x00f000f0, OM_OP_AND, 0, IR_I32, 0, 0, 0x0ff00ff0, EXTRA_NONE },
	/* Expected from [C17] 6.5.12: 0xf0f0f0f0 | 0x0ff00ff0 = 0xfff0fff0. */
	{ "1d-or", 0, ROW_UPDATE, IR_I32, 0, 0, 0xf0f0f0f0, 0xfff0fff0, OM_OP_OR, 0, IR_I32, 0, 0, 0x0ff00ff0, EXTRA_NONE },
	/* Expected from [C17] 6.5.11: 0xf0f0f0f0 ^ 0x0ff00ff0 = 0xff00ff00. */
	{ "1d-xor", 0, ROW_UPDATE, IR_I32, 0, 0, 0xf0f0f0f0, 0xff00ff00, OM_OP_XOR, 0, IR_I32, 0, 0, 0x0ff00ff0, EXTRA_NONE },
	/* Expected from [C17] 6.2.5: -1 + 2 = 1 in 64 bits. */
	{ "1e", 0, ROW_UPDATE, IR_I64, S, 0, BITS64(0xffffffff, 0xffffffff), 0x1, OM_OP_ADD, 0, IR_I64, S, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.5.5: 6 * 7 = 42. */
	{ "1f", 0, ROW_UPDATE, IR_I32, S, 0, 6, 42, OM_OP_MUL, 0, IR_I32, S, 0, 7, EXTRA_NONE },
	/* Expected from [C17] 6.5.5: -7 / 2 truncates toward 0 to -3 (0xfffffffd). */
	{ "1g", 0, ROW_UPDATE, IR_I32, S, 0, 0xfffffff9, 0xfffffffd, OM_OP_DIV, 0, IR_I32, S, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.5.5: 4294967289 / 2 = 2147483644 = 0x7ffffffc as unsigned. */
	{ "1h", 0, ROW_UPDATE, IR_I32, 0, 0, 0xfffffff9, 0x7ffffffc, OM_OP_DIV, 0, IR_I32, 0, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.1, 6.5.5: signed char -2 is promoted to int, -2 / 2 = -1, converted back to 0xff. */
	{ "1k", 0, ROW_UPDATE, IR_I8, S, 0, 0xfe, 0xff, OM_OP_DIV, 0, IR_I32, S, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.1, 6.5.5: unsigned char 254 is promoted to int 254, 254 / 2 = 127 = 0x7f. */
	{ "1l", 0, ROW_UPDATE, IR_I8, 0, 0, 0xfe, 0x7f, OM_OP_DIV, 0, IR_I32, S, 0, 2, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 (v = x): the object is not changed. */
	{ "1i-32", 0, ROW_READ, IR_I32, 0, 0, 0x12345678, 0x12345678, OM_OP_ADD, 0, IR_I32, 0, 0, 0, EXTRA_NONE },
	{ "1i-64", 0, ROW_READ, IR_I64, 0, 0, BITS64(0x01234567, 0x89abcdef), BITS64(0x01234567, 0x89abcdef), OM_OP_ADD, 0, IR_I64, 0, 0, 0, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 (x = expr): x takes the value. */
	{ "1j", 0, ROW_WRITE, IR_I16, 0, 0, 0x1234, 0xbeef, OM_OP_ADD, 0, IR_I16, 0, 0, 0xbeef, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.2: _Bool x = 0; x += 2 is 2, converted to _Bool 1. */
	{ "2a", 0, ROW_UPDATE, IR_I8, B, 0, 0, 1, OM_OP_ADD, 0, IR_I32, S, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.2: 1 - 1 = 0 is _Bool 0. */
	{ "2b", 0, ROW_UPDATE, IR_I8, B, 0, 1, 0, OM_OP_SUB, 0, IR_I32, S, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.2: 1 * 0 = 0 is _Bool 0. */
	{ "2c", 0, ROW_UPDATE, IR_I8, B, 0, 1, 0, OM_OP_MUL, 0, IR_I32, S, 0, 0, EXTRA_NONE },
	/* Expected from [C17] 6.5.10: 1 & 2 = 0 is _Bool 0. */
	{ "2d", 0, ROW_UPDATE, IR_I8, B, 0, 1, 0, OM_OP_AND, 0, IR_I32, S, 0, 2, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.2: _Bool x = 0; x += 0.5 is 0.5, which is not 0, so 1. */
	{ "2e", 0, ROW_UPDATE, IR_I8, B, 0, 0, 1, OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x3fe00000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.5.6: 0x1000 + 3 * 4 = 0x100c. */
	{ "3a", 0, ROW_UPDATE, IR_I64, P, 4, 0x1000, 0x100c, OM_OP_ADD, 0, IR_I64, P, 0, 3, EXTRA_NONE },
	/* Expected from [C17] 6.5.6: 0x1000 - 2 * 4 = 0x0ff8. */
	{ "3b", 0, ROW_UPDATE, IR_I64, P, 4, 0x1000, 0x0ff8, OM_OP_SUB, 0, IR_I64, P, 1, 2, EXTRA_NONE },
	/* Expected from [C17] 6.5.6: 0x1000 + 1 * 8 = 0x1008 for a 32-bit pointer. */
	{ "3c", 1, ROW_UPDATE, IR_I32, P, 8, 0x1000, 0x1008, OM_OP_ADD, 0, IR_I32, P, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.5.6 and 6.3.1.3: a 32-bit pointer plus the sign-extended int -1 scaled by 8 is 0x1000 - 8 = 0x0ff8. */
	{ "3d", 1, ROW_UPDATE, IR_I32, P, 8, 0x1000, 0x0ff8, OM_OP_ADD, 0, IR_I32, P, 0, 0xffffffff, EXTRA_NONE },
	/* Expected from IEEE 754: 1.5 + 2.25 = 3.75 (0x400e000000000000). */
	{ "4a", 0, ROW_UPDATE, IR_F64, 0, 0, BITS64(0x3ff80000, 0x00000000), BITS64(0x400e0000, 0x00000000), OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x40020000, 0x00000000), EXTRA_NONE },
	/* Expected from IEEE 754: 1.5f * 2.0f = 3.0f (0x40400000). */
	{ "4b", 0, ROW_UPDATE, IR_F32, 0, 0, 0x3fc00000, 0x40400000, OM_OP_MUL, 0, IR_F32, 0, 1, 0x40000000, EXTRA_NONE },
	/* Expected from [C17] 6.3.1.5 and IEEE 754: float x += double 0.25 is 1.75 narrowed to float 0x3fe00000. */
	{ "4c", 0, ROW_UPDATE, IR_F32, 0, 0, 0x3fc00000, 0x3fe00000, OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x3fd00000, 0x00000000), EXTRA_NONE },
	/* Expected from IEEE 754: 1.0 / 4.0 = 0.25 (0x3fd0000000000000). */
	{ "4d", 0, ROW_UPDATE, IR_F64, 0, 0, BITS64(0x3ff00000, 0x00000000), BITS64(0x3fd00000, 0x00000000), OM_OP_DIV, 0, IR_F64, 0, 1, BITS64(0x40100000, 0x00000000), EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 (v = x): a double and a float read keep their bits. */
	{ "4e-64", 0, ROW_READ, IR_F64, 0, 0, BITS64(0x40040000, 0x00000000), BITS64(0x40040000, 0x00000000), OM_OP_ADD, 0, IR_F64, 0, 0, 0, EXTRA_NONE },
	{ "4e-32", 0, ROW_READ, IR_F32, 0, 0, 0x40200000, 0x40200000, OM_OP_ADD, 0, IR_F32, 0, 0, 0, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 (x = expr): float x = 2.5f stores 0x40200000. */
	{ "4f", 0, ROW_WRITE, IR_F32, 0, 0, 0, 0x40200000, OM_OP_ADD, 0, IR_F32, 0, 1, 0x40200000, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 (x = expr binop x): 10 - 3 = 7, and the first block ends slotaddr, load, store, copy, br. */
	{ "7a", 0, ROW_UPDATE, IR_I32, S, 0, 3, 7, OM_OP_SUB, 1, IR_I32, S, 0, 10, EXTRA_COPY_POSITION },
	/* Expected from [OMP52] 4.3.1.3: 100 / 7 = 14. */
	{ "7b", 0, ROW_UPDATE, IR_I32, S, 0, 7, 14, OM_OP_DIV, 1, IR_I32, S, 0, 100, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 and [C17] 6.5.7: 1 << 5 = 32. */
	{ "7c", 0, ROW_UPDATE, IR_I32, S, 0, 5, 32, OM_OP_SHL, 1, IR_I32, S, 0, 1, EXTRA_NONE },
	/* Expected from [OMP52] 4.3.1.3 and IEEE 754: 10.0 - 2.5 = 7.5 (0x401e000000000000). */
	{ "7d", 0, ROW_UPDATE, IR_F64, 0, 0, BITS64(0x40040000, 0x00000000), BITS64(0x401e0000, 0x00000000), OM_OP_SUB, 1, IR_F64, 0, 1, BITS64(0x40240000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.5.7 and 6.3.1.3: long x = 4; x = 1 << x computes int 1 << 4 = 16, stored as long 0x10. */
	{ "7e", 0, ROW_UPDATE, IR_I64, S, 0, 4, 0x10, OM_OP_SHL, 1, IR_I32, S, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.5.7 and 6.3.1.3: x = 0x80000000u >> 0 is unsigned int 0x80000000, stored as long 0x0000000080000000. */
	{ "7f", 0, ROW_UPDATE, IR_I64, S, 0, 0, BITS64(0x00000000, 0x80000000), OM_OP_SHR, 1, IR_I32, 0, 0, BITS64(0x00000000, 0x80000000), EXTRA_NONE },
	/* Expected from [C17] 6.5.7 and 6.3.1.3: x = -32 >> 4 is int -2 (the arithmetic shift the compiler documents), stored as long -2. */
	{ "7g", 0, ROW_UPDATE, IR_I64, S, 0, 4, BITS64(0xffffffff, 0xfffffffe), OM_OP_SHR, 1, IR_I32, S, 0, BITS64(0x00000000, 0xffffffe0), EXTRA_NONE },
	/* Expected from [C17] 6.3.1.1 and 6.5.5: signed char -128 / -1 is int 128, converted back to signed char as 0x80; no I8 division is emitted. */
	{ "9", 0, ROW_UPDATE, IR_I8, S, 0, 0x80, 0x80, OM_OP_DIV, 0, IR_I32, S, 0, BITS64(0x00000000, 0xffffffff), EXTRA_NO_NARROW_DIVISION },
	/* Expected from [C17] 6.3.1.4 and 6.5.6: int x = 1; x += 0.5 is 1.5, truncated to 1. */
	{ "10a", 0, ROW_UPDATE, IR_I32, S, 0, 1, 1, OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x3fe00000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.3.1.4: 3 - 0.5 = 2.5, truncated to 2. */
	{ "10b", 0, ROW_UPDATE, IR_I32, S, 0, 3, 2, OM_OP_SUB, 0, IR_F64, 0, 1, BITS64(0x3fe00000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.3.1.4: -3 + 0.5 = -2.5, truncated toward 0 to -2 (0xfffffffe). */
	{ "10c", 0, ROW_UPDATE, IR_I32, S, 0, 0xfffffffd, 0xfffffffe, OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x3fe00000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.3.1.4: unsigned 3221225472 + 0.5 = 3221225472.5, truncated to 0xc0000000. */
	{ "10d", 0, ROW_UPDATE, IR_I32, 0, 0, 0xc0000000, 0xc0000000, OM_OP_ADD, 0, IR_F64, 0, 1, BITS64(0x3fe00000, 0x00000000), EXTRA_NONE },
	/* Expected from [C17] 6.3.1.1, 6.5.7: unsigned char 0x81 is promoted to int 129, 129 << 1 = 258 = 0x102, converted back to 0x02. */
	{ "12a", 0, ROW_UPDATE, IR_I8, 0, 0, 0x81, 0x02, OM_OP_SHL, 0, IR_I32, S, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.5.7: -8 >> 1 is -4 (the arithmetic shift the compiler documents). */
	{ "12b", 0, ROW_UPDATE, IR_I32, S, 0, 0xfffffff8, 0xfffffffc, OM_OP_SHR, 0, IR_I32, S, 0, 1, EXTRA_NONE },
	/* Expected from [C17] 6.5.7: unsigned 0xfffffff8 >> 1 = 0x7ffffffc. */
	{ "12c", 0, ROW_UPDATE, IR_I32, 0, 0, 0xfffffff8, 0x7ffffffc, OM_OP_SHR, 0, IR_I32, 0, 0, 1, EXTRA_NONE }
};

/* The orders of the order tests: every order an atomic construct may have. */
static const enum ir_memory_order five_orders[5] = {
	IR_ORDER_SEQ_CST, IR_ORDER_ACQ_REL, IR_ORDER_RELEASE, IR_ORDER_ACQUIRE, IR_ORDER_RELAXED
};

/* A layout that stands for a complex number in the internal error cases. */
static struct ir_agg dummy_agg;

/* Static functions. */
static enum ir_type word_of(enum ir_type type);
static const struct zc_target *target_of(int i386);
static void fixture_open(struct fixture *f, const struct zc_target *target, const char *name, enum ir_type ret_type, uint64_t x_init, unsigned x_size);
static void fixture_close(struct fixture *f);
static void expect_text(struct fixture *f, const char *expected);
static void expect_verified(struct fixture *f);
static void describe_row(const struct row *row, enum om_atomic_kind kind, struct om_atomic *a, struct ir_builder *b, struct ir_operand x);
static void check_extra(const struct row *row, const struct fixture *f);
static void run_row_kind(const struct row *row, enum om_atomic_kind kind, uint64_t result);
static void run_rows(void);
static void ops_text(const struct fixture *f, char *out, size_t size);
static void expect_ops(const struct fixture *f, const char *expected);
static void order_run(enum om_atomic_kind kind, enum ir_type x_ir, const enum ir_memory_order *orders, unsigned count, const char *expected);
static void check_orders(void);
static void check_text(void);
static void check_locks(void);
static void fill_error(enum error_case which, struct om_atomic *a);
static int child_aborts(enum error_case which, const char *message);
static void check_errors(void);

/*
 * Returns the integer type of the same width as type, which an atomic
 * instruction takes.
 */
static enum ir_type
word_of(
	enum ir_type type)
{
	if (type == IR_F32)
		return IR_I32;

	if (type == IR_F64)
		return IR_I64;

	return type;
}

/*
 * Returns the 32-bit target for 1, else x86_64.
 */
static const struct zc_target *
target_of(
	int i386)
{
	if (i386)
		return &zc_target_i386;

	return &zc_target_x86_64;
}

/*
 * Opens a module for target with an object $x of x_size bytes holding
 * x_init (little endian), a function name returning ret_type and a builder
 * in its entry block, and the memory stream the diagnostics go to.
 */
static void
fixture_open(
	struct fixture *f,
	const struct zc_target *target,
	const char *name,
	enum ir_type ret_type,
	uint64_t x_init,
	unsigned x_size)
{
	struct ir_block *entry;
	struct ir_symbol *symbol;
	struct ir_data *data;
	uint32_t number;

	/* The diagnostics go to memory. */
	f->log_text = NULL;
	f->log_size = 0;
	f->log = open_memstream(&f->log_text, &f->log_size);
	CHECK(f->log != NULL);
	zc_diag_init(&f->diag, "test_om_atomic", f->log);
	ir_module_init(&f->module, target, &f->diag);

	/* The object the operations work on. */
	f->x_symbol = ir_symbol_get(&f->module, "x", IR_SYM_OBJECT);
	data = ir_data_new(&f->module, f->x_symbol, x_size, x_size);
	zc_buf_put_le(&data->bytes, x_init, x_size);
	symbol = ir_symbol_at(&f->module, f->x_symbol);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 0;
	symbol->discardable = 0;

	/* The function and its entry block. */
	number = ir_symbol_get(&f->module, name, IR_SYM_FUNCTION);
	f->func = ir_func_new(&f->module, number, ret_type, NULL, 0);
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
 * Checks that the text of the function is the expected one.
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
 * Fills the description of row for kind, making the value register in the
 * builder when the row has one.
 */
static void
describe_row(
	const struct row *row,
	enum om_atomic_kind kind,
	struct om_atomic *a,
	struct ir_builder *b,
	struct ir_operand x)
{
	enum ir_type value_type;

	memset(a, 0, sizeof(*a));
	a->kind = kind;
	a->op = row->op;
	a->value_on_left = row->left;
	a->type.ir = row->x_ir;
	a->type.flags = row->x_flags;
	a->type.elem_size = row->elem_size;
	a->op_type.ir = row->op_ir;
	a->op_type.flags = row->op_flags;
	a->op_type.elem_size = row->elem_size;
	a->x = x;
	a->order = IR_ORDER_SEQ_CST;

	/* The value is an immediate or a constant register of the type it is in. */
	a->value = ir_opd_imm(row->value);
	if (row->vreg) {
		value_type = row->op_ir;
		if (row->mode == ROW_WRITE)
			value_type = row->x_ir;

		a->value = ir_opd_vreg(ir_emit_const(b, value_type, row->value, 0));
	}
}

/*
 * Checks the shape of the function of a row that has an extra check.
 */
static void
check_extra(
	const struct row *row,
	const struct fixture *f)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	unsigned blocks;
	unsigned position;
	unsigned wide;
	unsigned narrow;

	block = ir_block_at(f->func, 0);

	/* A value on the left in an immediate is made a register after the first load and before the branch. */
	if (row->extra == EXTRA_COPY_POSITION) {
		CHECK_U64(ir_inst_count(block), 5);
		if (ir_inst_count(block) == 5) {
			CHECK_I64(ir_inst_at(block, 0)->op, IR_SLOTADDR);
			CHECK_I64(ir_inst_at(block, 1)->op, IR_ATOMIC_LOAD);
			CHECK_I64(ir_inst_at(block, 2)->op, IR_STORE);
			CHECK_I64(ir_inst_at(block, 3)->op, IR_COPY);
			CHECK_I64(ir_inst_at(block, 4)->op, IR_BR);
		}
	}

	/* The division of signed char is made in int: no I8 division and one I32 one. */
	if (row->extra == EXTRA_NO_NARROW_DIVISION) {
		wide = 0;
		narrow = 0;
		for (blocks = 0;
		     blocks < ir_block_count(f->func);
		     blocks++) {
			block = ir_block_at(f->func, blocks);
			for (position = 0;
			     position < ir_inst_count(block);
			     position++) {
				inst = ir_inst_at(block, position);
				if (inst->op == IR_SDIV && inst->type == IR_I8)
					narrow++;

				if (inst->op == IR_SDIV && inst->type == IR_I32)
					wide++;
			}
		}

		CHECK_U64(narrow, 0);
		CHECK_U64(wide, 1);
	}
}

/*
 * Builds main for one kind of one row, runs it in the interpreter and
 * checks the object and the result register.
 *
 * result is the bits the result register must hold, when the kind has one.
 */
static void
run_row_kind(
	const struct row *row,
	enum om_atomic_kind kind,
	uint64_t result)
{
	struct fixture f;
	struct om_atomic a;
	struct ir_interp_options options;
	struct ir_interp_result outcome;
	enum ir_type word;
	unsigned width;
	unsigned has_result;
	uint32_t slot;
	ir_vreg r;
	ir_vreg loaded;
	ir_vreg flags;
	ir_vreg second;
	ir_vreg scaled;
	ir_vreg slot_address;
	ir_vreg bits;
	struct ir_operand x;
	int ran;

	width = ir_type_size(row->x_ir);
	word = word_of(row->x_ir);
	has_result = kind == OM_ATOMIC_READ || kind == OM_ATOMIC_CAPTURE_OLD || kind == OM_ATOMIC_CAPTURE_NEW;
	fixture_open(&f, target_of(row->i386), "main", IR_I32, row->init, width);
	x = ir_opd_global(f.x_symbol, 0);

	/* The operation. */
	describe_row(row, kind, &a, &f.builder, x);
	r = om_atomic(&f.builder, &a);
	if (has_result)
		CHECK(r != 0);
	else
		CHECK_U64(r, 0);

	/* The object is compared with the expected bits: 1 when it differs. */
	loaded = ir_emit_load(&f.builder, word, x, 0, width, 0);
	flags = ir_emit_compare(&f.builder, IR_ICMP, IR_NE, word, ir_opd_vreg(loaded), ir_opd_imm(row->expect));

	/* The result register is compared with the expected bits: 2 when it differs. */
	if (has_result && r != 0) {
		if (row->x_ir == IR_F32 || row->x_ir == IR_F64) {
			slot = ir_slot_new(f.func, width, width, NULL);
			slot_address = ir_emit_slotaddr(&f.builder, slot);
			ir_emit_store(&f.builder, row->x_ir, ir_opd_vreg(slot_address), 0, ir_opd_vreg(r), width, 0);
			bits = ir_emit_load(&f.builder, word, ir_opd_vreg(slot_address), 0, width, 0);
			second = ir_emit_compare(&f.builder, IR_ICMP, IR_NE, word, ir_opd_vreg(bits), ir_opd_imm(result));
		} else {
			second = ir_emit_compare(&f.builder, IR_ICMP, IR_NE, row->x_ir, ir_opd_vreg(r), ir_opd_imm(result));
		}

		scaled = ir_emit_binary(&f.builder, IR_MUL, IR_I32, ir_opd_vreg(second), ir_opd_imm(2));
		flags = ir_emit_binary(&f.builder, IR_ADD, IR_I32, ir_opd_vreg(flags), ir_opd_vreg(scaled));
	}

	ir_emit_ret(&f.builder, ir_opd_vreg(flags));
	check_extra(row, &f);

	/* The module is well formed and the interpreter ends with no difference. */
	expect_verified(&f);
	ir_interp_options_init(&options);
	options.step_limit = STEP_LIMIT;
	memset(&outcome, 0, sizeof(outcome));
	zc_buf_init(&outcome.output);
	ran = ir_interp_run(&f.module, &options, &outcome);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(outcome.status, IR_INTERP_EXIT);
		CHECK_I64(outcome.exit_code, 0);
		if (outcome.status != IR_INTERP_EXIT || outcome.exit_code != 0)
			printf("  case %s kind %d: status %d exit %d %s\n", row->name, (int)kind, (int)outcome.status, (int)outcome.exit_code, outcome.message);
	}

	ir_interp_result_free(&outcome);
	fixture_close(&f);
}

/*
 * Runs every row of the value table.
 */
static void
run_rows(void)
{
	unsigned i;

	for (i = 0;
	     i < sizeof(rows) / sizeof(rows[0]);
	     i++) {
		if (rows[i].mode == ROW_READ) {
			run_row_kind(&rows[i], OM_ATOMIC_READ, rows[i].init);
		} else if (rows[i].mode == ROW_WRITE) {
			run_row_kind(&rows[i], OM_ATOMIC_WRITE, 0);
		} else {
			/* An update leaves the old and the new value to the captures. */
			run_row_kind(&rows[i], OM_ATOMIC_UPDATE, 0);
			run_row_kind(&rows[i], OM_ATOMIC_CAPTURE_OLD, rows[i].init);
			run_row_kind(&rows[i], OM_ATOMIC_CAPTURE_NEW, rows[i].expect);
		}
	}
}

/*
 * Writes into out the atomic instructions, fences and calls of the
 * function in order, one short entry each: "L.i32.seq_cst;" for an atomic
 * load, S for a store, "R.add.i32.order;" for a read-modify-write,
 * "X.i32.order.failure;" for a compare-exchange, "F.order;" for a fence
 * and "C.name;" for a call.
 */
static void
ops_text(
	const struct fixture *f,
	char *out,
	size_t size)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_symbol *callee;
	unsigned blocks;
	unsigned position;
	size_t used;
	int written;

	out[0] = '\0';
	used = 0;
	for (blocks = 0;
	     blocks < ir_block_count(f->func);
	     blocks++) {
		block = ir_block_at(f->func, blocks);
		for (position = 0;
		     position < ir_inst_count(block);
		     position++) {
			inst = ir_inst_at(block, position);
			written = 0;
			switch (inst->op) {
			case IR_ATOMIC_LOAD:
				written = snprintf(out + used, size - used, "L.%s.%s;", ir_type_name(inst->type), ir_order_name(inst->order));
				break;
			case IR_ATOMIC_STORE:
				written = snprintf(out + used, size - used, "S.%s.%s;", ir_type_name(inst->type), ir_order_name(inst->order));
				break;
			case IR_ATOMIC_RMW:
				written = snprintf(out + used, size - used, "R.%s.%s.%s;", ir_rmw_name(inst->rmw_op), ir_type_name(inst->type), ir_order_name(inst->order));
				break;
			case IR_CMPXCHG:
				written = snprintf(out + used, size - used, "X.%s.%s.%s;", ir_type_name(inst->type), ir_order_name(inst->order), ir_order_name(inst->failure_order));
				break;
			case IR_FENCE:
				written = snprintf(out + used, size - used, "F.%s;", ir_order_name(inst->order));
				break;
			case IR_CALL:
				callee = ir_symbol_at(&f->module, inst->call->callee.u.global.symbol);
				written = snprintf(out + used, size - used, "C.%s;", callee->name);
				break;
			default:
				break;
			}

			if (written > 0 && used + (size_t)written < size)
				used += (size_t)written;
		}
	}
}

/*
 * Checks the atomic instructions of the function against the expected
 * entries.
 */
static void
expect_ops(
	const struct fixture *f,
	const char *expected)
{
	char text[2048];
	unsigned long before;

	before = check_failures;
	ops_text(f, text, sizeof(text));
	CHECK_STR(text, expected);
	if (check_failures != before)
		printf("  actual ops: %s\n", text);
}

/*
 * Runs one operation once for each of count orders in one function and
 * checks the atomic instructions against expected, then ir_verify.
 */
static void
order_run(
	enum om_atomic_kind kind,
	enum ir_type x_ir,
	const enum ir_memory_order *orders,
	unsigned count,
	const char *expected)
{
	struct fixture f;
	struct om_atomic a;
	unsigned i;
	unsigned width;
	int is_float;
	enum ir_type op_ir;

	width = ir_type_size(x_ir);
	is_float = x_ir == IR_F32 || x_ir == IR_F64;
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, width);
	for (i = 0;
	     i < count;
	     i++) {
		memset(&a, 0, sizeof(a));
		a.kind = kind;
		a.op = OM_OP_ADD;
		a.type.ir = x_ir;
		a.type.flags = S;
		op_ir = x_ir;
		a.op_type.ir = op_ir;
		a.op_type.flags = S;
		a.x = ir_opd_global(f.x_symbol, 0);
		a.value = ir_opd_imm(3);
		if (is_float)
			a.value = ir_opd_vreg(ir_emit_const(&f.builder, x_ir, 0, 0));

		a.order = orders[i];
		om_atomic(&f.builder, &a);
	}

	ir_emit_ret(&f.builder, ir_opd_none());
	expect_ops(&f, expected);
	expect_verified(&f);
	fixture_close(&f);
}

/*
 * Checks the lowering of the memory order (cases 8a to 8g).
 */
static void
check_orders(void)
{
	static const enum ir_memory_order two_a[2] = { IR_ORDER_ACQ_REL, IR_ORDER_RELEASE };
	static const enum ir_memory_order two_b[2] = { IR_ORDER_ACQ_REL, IR_ORDER_ACQUIRE };
	struct fixture f;
	struct om_atomic a;
	unsigned i;

	/*
	 * Expected from [OMP52] 15.8.4 (printed page 311, lines 28 to 35): seq_cst
	 * everywhere; a read acquires for acq_rel and acquire; a write releases for
	 * acq_rel and release; the rest is relaxed.
	 */
	order_run(OM_ATOMIC_READ, IR_I32, five_orders, 5,
		"L.i32.seq_cst;L.i32.acquire;L.i32.relaxed;L.i32.acquire;L.i32.relaxed;");
	order_run(OM_ATOMIC_WRITE, IR_I32, five_orders, 5,
		"S.i32.seq_cst;S.i32.release;S.i32.release;S.i32.relaxed;S.i32.relaxed;");

	/* Expected from [OMP52] 15.8.4: an update keeps the order of the construct. */
	order_run(OM_ATOMIC_UPDATE, IR_I32, five_orders, 5,
		"R.add.i32.seq_cst;R.add.i32.acq_rel;R.add.i32.release;R.add.i32.acquire;R.add.i32.relaxed;");

	/*
	 * Expected from [OMP52] 15.8.4 and the loop's design: the first read is
	 * relaxed, the exchange has the order of the construct and fails relaxed.
	 */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	for (i = 0;
	     i < 5;
	     i++) {
		memset(&a, 0, sizeof(a));
		a.kind = OM_ATOMIC_UPDATE;
		a.op = OM_OP_MUL;
		a.type.ir = IR_I32;
		a.type.flags = S;
		a.op_type.ir = IR_I32;
		a.op_type.flags = S;
		a.x = ir_opd_global(f.x_symbol, 0);
		a.value = ir_opd_imm(3);
		a.order = five_orders[i];
		om_atomic(&f.builder, &a);
	}

	ir_emit_ret(&f.builder, ir_opd_none());
	expect_ops(&f,
		"L.i32.relaxed;X.i32.seq_cst.relaxed;"
		"L.i32.relaxed;X.i32.acq_rel.relaxed;"
		"L.i32.relaxed;X.i32.release.relaxed;"
		"L.i32.relaxed;X.i32.acquire.relaxed;"
		"L.i32.relaxed;X.i32.relaxed.relaxed;");
	expect_verified(&f);
	fixture_close(&f);

	/* Expected from [OMP52] 15.8.4: a double read keeps the acquire half of acq_rel and drops release. */
	order_run(OM_ATOMIC_READ, IR_F64, two_a, 2, "L.i64.acquire;L.i64.relaxed;");

	/* Expected from [OMP52] 15.8.4: a float write keeps the release half of acq_rel and drops acquire. */
	order_run(OM_ATOMIC_WRITE, IR_F32, two_b, 2, "S.i32.release;S.i32.relaxed;");
}

/*
 * Checks the text of three updates (cases T1 to T3).
 */
static void
check_text(void)
{
	struct fixture f;
	struct om_atomic a;
	ir_vreg value;

	/*
	 * Expected from the form of the update: x += 5 on an int is one
	 * read-modify-write add, with the order of the construct.
	 */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	memset(&a, 0, sizeof(a));
	a.kind = OM_ATOMIC_UPDATE;
	a.op = OM_OP_ADD;
	a.type.ir = IR_I32;
	a.type.flags = S;
	a.op_type.ir = IR_I32;
	a.op_type.flags = S;
	a.x = ir_opd_global(f.x_symbol, 0);
	a.value = ir_opd_imm(5);
	a.order = IR_ORDER_SEQ_CST;
	om_atomic(&f.builder, &a);
	ir_emit_ret(&f.builder, ir_opd_none());
	expect_text(&f,
		"func $f global () -> void {\n"
		"b0:\n"
		"  v1 = atomic.rmw.add.i32 [$x], 5 seq_cst\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Expected from the design of the loop: x *= 7 on an int keeps the
	 * expected value in a slot, reads it back each time round, multiplies and
	 * exchanges with acq_rel and a relaxed failure.
	 */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	a.op = OM_OP_MUL;
	a.value = ir_opd_imm(7);
	a.x = ir_opd_global(f.x_symbol, 0);
	a.order = IR_ORDER_ACQ_REL;
	om_atomic(&f.builder, &a);
	ir_emit_ret(&f.builder, ir_opd_none());
	expect_text(&f,
		"func $f global () -> void {\n"
		"  slot s0 size 4 align 4 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = atomic.load.i32 [$x] relaxed\n"
		"  store.i32 [v1+0], v2 align 4\n"
		"  br b1\n"
		"b1:\n"
		"  v3 = load.i32 [v1+0] align 4\n"
		"  v4 = mul.i32 v3, 7\n"
		"  v5 = cmpxchg.i32 [$x], [v1], v4 acq_rel relaxed\n"
		"  cbr v5, b2, b1\n"
		"b2:\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);

	/*
	 * Expected from the design of the loop: x += 2.25 on a double goes
	 * through the integer of its width, with a slot for the expected bits and
	 * one that moves the new value between the types.
	 */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 8);
	value = ir_emit_const(&f.builder, IR_F64, BITS64(0x40020000, 0x00000000), 0);
	memset(&a, 0, sizeof(a));
	a.kind = OM_ATOMIC_UPDATE;
	a.op = OM_OP_ADD;
	a.type.ir = IR_F64;
	a.op_type.ir = IR_F64;
	a.x = ir_opd_global(f.x_symbol, 0);
	a.value = ir_opd_vreg(value);
	a.order = IR_ORDER_SEQ_CST;
	om_atomic(&f.builder, &a);
	ir_emit_ret(&f.builder, ir_opd_none());
	expect_text(&f,
		"func $f global () -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"  slot s1 size 8 align 8 taken\n"
		"b0:\n"
		"  v1 = const.f64 0x4002000000000000\n"
		"  v2 = slotaddr s0\n"
		"  v3 = slotaddr s1\n"
		"  v4 = atomic.load.i64 [$x] relaxed\n"
		"  store.i64 [v2+0], v4 align 8\n"
		"  br b1\n"
		"b1:\n"
		"  v5 = load.f64 [v2+0] align 8\n"
		"  v6 = fadd.f64 v5, v1\n"
		"  store.f64 [v3+0], v6 align 8\n"
		"  v7 = load.i64 [v3+0] align 8\n"
		"  v8 = cmpxchg.i64 [$x], [v2], v7 seq_cst relaxed\n"
		"  cbr v8, b2, b1\n"
		"b2:\n"
		"  ret\n"
		"}\n");
	expect_verified(&f);
	fixture_close(&f);
}

/*
 * Checks the lock path and the builders after a return (cases 5a to 5c).
 */
static void
check_locks(void)
{
	static const enum ir_memory_order others[4] = {
		IR_ORDER_RELAXED, IR_ORDER_ACQUIRE, IR_ORDER_RELEASE, IR_ORDER_ACQ_REL
	};
	struct fixture f;
	struct om_atomic a;
	unsigned i;

	/*
	 * Expected from [OMP52] 15.8.4 (printed page 311): a seq_cst atomic
	 * operation flushes before it begins and after it ends; the lock is the
	 * operation in between.
	 */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	CHECK_I64(f.module.omp_runtime_used, 0);
	om_atomic_lock_enter(&f.builder, IR_ORDER_SEQ_CST);
	om_atomic_lock_exit(&f.builder, IR_ORDER_SEQ_CST);
	ir_emit_ret(&f.builder, ir_opd_none());
	expect_ops(&f, "F.seq_cst;C.__zomp_atomic_enter;C.__zomp_atomic_exit;F.seq_cst;");
	CHECK_I64(f.module.omp_runtime_used, 1);
	expect_verified(&f);
	fixture_close(&f);

	/* Expected from the same text: the other orders are given by the lock itself, so no fence. */
	for (i = 0;
	     i < 4;
	     i++) {
		fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
		om_atomic_lock_enter(&f.builder, others[i]);
		om_atomic_lock_exit(&f.builder, others[i]);
		ir_emit_ret(&f.builder, ir_opd_none());
		expect_ops(&f, "C.__zomp_atomic_enter;C.__zomp_atomic_exit;");
		expect_verified(&f);
		fixture_close(&f);
	}

	/* Expected from the builders' convention: after a return a new block is made and the calls go there. */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	ir_emit_ret(&f.builder, ir_opd_none());
	om_atomic_lock_enter(&f.builder, IR_ORDER_SEQ_CST);
	om_atomic_lock_exit(&f.builder, IR_ORDER_SEQ_CST);
	memset(&a, 0, sizeof(a));
	a.kind = OM_ATOMIC_UPDATE;
	a.op = OM_OP_ADD;
	a.type.ir = IR_I32;
	a.type.flags = S;
	a.op_type.ir = IR_I32;
	a.op_type.flags = S;
	a.x = ir_opd_global(f.x_symbol, 0);
	a.value = ir_opd_imm(5);
	a.order = IR_ORDER_SEQ_CST;
	om_atomic(&f.builder, &a);
	CHECK_U64(ir_block_count(f.func), 2);
	if (ir_block_count(f.func) == 2)
		CHECK_U64(ir_inst_count(ir_block_at(f.func, 1)), 5);

	ir_emit_ret(&f.builder, ir_opd_none());
	expect_verified(&f);
	fixture_close(&f);

	/* Expected from the same convention: an atomic update alone after a return makes the block too. */
	fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 4);
	ir_emit_ret(&f.builder, ir_opd_none());
	a.x = ir_opd_global(f.x_symbol, 0);
	om_atomic(&f.builder, &a);
	CHECK_U64(ir_block_count(f.func), 2);
	ir_emit_ret(&f.builder, ir_opd_none());
	expect_verified(&f);
	fixture_close(&f);
}

/*
 * Fills the description a child process is made to reject.
 */
static void
fill_error(
	enum error_case which,
	struct om_atomic *a)
{
	/* A valid update of an int: x += 1 in int, relaxed; each case breaks one thing. */
	memset(a, 0, sizeof(*a));
	a->kind = OM_ATOMIC_UPDATE;
	a->op = OM_OP_ADD;
	a->type.ir = IR_I32;
	a->type.flags = S;
	a->op_type.ir = IR_I32;
	a->op_type.flags = S;
	a->value = ir_opd_imm(1);
	a->order = IR_ORDER_RELAXED;

	switch (which) {
	case ERR_F80_READ:
		a->kind = OM_ATOMIC_READ;
		a->type.ir = IR_F80;
		a->type.flags = 0;
		break;
	case ERR_COMPLEX_UPDATE:
		a->type.ir = IR_BLK;
		a->type.flags = OM_T_COMPLEX;
		a->type.agg = &dummy_agg;
		break;
	case ERR_POINTER_MUL:
		a->type.ir = IR_I64;
		a->type.flags = P;
		a->type.elem_size = 4;
		a->op_type.ir = IR_I64;
		a->op_type.flags = P;
		a->op = OM_OP_MUL;
		break;
	case ERR_POINTER_LEFT:
		a->type.ir = IR_I64;
		a->type.flags = P;
		a->type.elem_size = 4;
		a->op_type.ir = IR_I64;
		a->op_type.flags = P;
		a->value_on_left = 1;
		break;
	case ERR_F64_OP_I32:
		a->type.ir = IR_F64;
		a->type.flags = 0;
		break;
	case ERR_F64_AND:
		a->type.ir = IR_F64;
		a->type.flags = 0;
		a->op_type.ir = IR_F64;
		a->op_type.flags = 0;
		a->op = OM_OP_AND;
		break;
	case ERR_I32_OP_I16:
		a->op_type.ir = IR_I16;
		break;
	case ERR_CONSUME:
		a->order = IR_ORDER_CONSUME;
		break;
	case ERR_OP_COMPLEX:
		a->op_type.ir = IR_BLK;
		a->op_type.flags = OM_T_COMPLEX;
		break;
	case ERR_NARROW_SHIFT_X_LEFT:
		a->type.ir = IR_I64;
		a->op = OM_OP_SHL;
		break;
	case ERR_KIND_RANGE:
		a->kind = (enum om_atomic_kind)(OM_ATOMIC_CAPTURE_NEW + 1);
		break;
	case ERR_ORDER_RANGE:
		a->order = (enum ir_memory_order)(IR_ORDER_SEQ_CST + 1);
		break;
	case ERR_AGG:
		a->type.agg = &dummy_agg;
		break;
	case ERR_POINTER_WIDTH:
		a->type.flags = P;
		a->type.elem_size = 4;
		a->op_type.flags = P;
		break;
	case ERR_POINTER_ELEM_ZERO:
		a->type.ir = IR_I64;
		a->type.flags = P;
		a->op_type.ir = IR_I64;
		a->op_type.flags = P;
		break;
	case ERR_OP_RANGE:
		a->op = OM_OP_LAND;
		break;
	case ERR_OP_TYPE_POINTER_FLAG:
		a->op_type.flags = S | P;
		break;
	case ERR_OP_TYPE_VOID:
		a->op_type.ir = IR_VOID;
		break;
	case ERR_POINTER_OP_TYPE:
		a->type.ir = IR_I64;
		a->type.flags = P;
		a->type.elem_size = 4;
		a->op_type.ir = IR_I32;
		a->op_type.flags = P;
		break;
	case ERR_F64_OP_F32:
		a->type.ir = IR_F64;
		a->type.flags = 0;
		a->op_type.ir = IR_F32;
		a->op_type.flags = 0;
		break;
	case ERR_I32_AND_F64:
		a->op = OM_OP_AND;
		a->op_type.ir = IR_F64;
		a->op_type.flags = 0;
		break;
	case ERR_BOOL_FLOAT:
		a->type.ir = IR_F32;
		a->type.flags = B;
		a->op_type.ir = IR_F32;
		break;
	case ERR_X_COMPLEX_FLAG:
		a->type.flags = OM_T_COMPLEX;
		break;
	case ERR_OP_COMPLEX_FLAG:
		a->op_type.flags = S | OM_T_COMPLEX;
		break;
	case ERR_OP_AGG:
		a->op_type.agg = &dummy_agg;
		break;
	case ERR_F32_OP_I64:
		a->type.ir = IR_F32;
		a->type.flags = 0;
		a->op_type.ir = IR_I64;
		a->op_type.flags = S;
		break;
	case ERR_COUNT:
		break;
	}
}

/*
 * Runs a description in a child process and tells whether it aborted with
 * an internal error that says message.
 */
static int
child_aborts(
	enum error_case which,
	const char *message)
{
	struct fixture f;
	struct om_atomic a;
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

		fixture_open(&f, &zc_target_x86_64, "f", IR_VOID, 0, 8);
		fill_error(which, &a);
		a.x = ir_opd_global(f.x_symbol, 0);
		om_atomic(&f.builder, &a);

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
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(text, message) != NULL;
}

/*
 * Checks the descriptions the builder refuses (cases 5d, 5e and E1 to E8,
 * and one for each check of the description).
 */
static void
check_errors(void)
{
	/* Expected from the description of the builder: a type it does not take is an internal error. */
	CHECK(child_aborts(ERR_F80_READ, MSG_TYPE));
	CHECK(child_aborts(ERR_COMPLEX_UPDATE, MSG_TYPE));
	CHECK(child_aborts(ERR_AGG, MSG_TYPE));
	CHECK(child_aborts(ERR_POINTER_WIDTH, MSG_TYPE));
	CHECK(child_aborts(ERR_POINTER_ELEM_ZERO, MSG_TYPE));
	CHECK(child_aborts(ERR_BOOL_FLOAT, MSG_TYPE));
	CHECK(child_aborts(ERR_X_COMPLEX_FLAG, MSG_TYPE));

	/* Expected from [OMP52] 4.3.1.3 and [C17] 6.5: an operation that has no meaning on its types is an internal error. */
	CHECK(child_aborts(ERR_POINTER_MUL, MSG_OP));
	CHECK(child_aborts(ERR_POINTER_LEFT, MSG_OP));
	CHECK(child_aborts(ERR_F64_OP_I32, MSG_OP));
	CHECK(child_aborts(ERR_F64_AND, MSG_OP));
	CHECK(child_aborts(ERR_I32_OP_I16, MSG_OP));
	CHECK(child_aborts(ERR_OP_COMPLEX, MSG_OP));
	CHECK(child_aborts(ERR_NARROW_SHIFT_X_LEFT, MSG_OP));
	CHECK(child_aborts(ERR_OP_RANGE, MSG_OP));
	CHECK(child_aborts(ERR_OP_TYPE_POINTER_FLAG, MSG_OP));
	CHECK(child_aborts(ERR_OP_TYPE_VOID, MSG_OP));
	CHECK(child_aborts(ERR_POINTER_OP_TYPE, MSG_OP));
	CHECK(child_aborts(ERR_F64_OP_F32, MSG_OP));
	CHECK(child_aborts(ERR_I32_AND_F64, MSG_OP));
	CHECK(child_aborts(ERR_OP_COMPLEX_FLAG, MSG_OP));
	CHECK(child_aborts(ERR_OP_AGG, MSG_OP));
	CHECK(child_aborts(ERR_F32_OP_I64, MSG_OP));

	/* Expected from [OMP52] 15.8.4: consume is not an order of an atomic construct. */
	CHECK(child_aborts(ERR_CONSUME, MSG_KIND));
	CHECK(child_aborts(ERR_KIND_RANGE, MSG_KIND));
	CHECK(child_aborts(ERR_ORDER_RANGE, MSG_KIND));
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	int status;

	/* The value of every form, the lowering of the order, the text, the lock path and the refused descriptions. */
	run_rows();
	check_orders();
	check_text();
	check_locks();
	check_errors();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_om_atomic");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
