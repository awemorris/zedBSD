/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the code of variable length arrays: the IR the front end
 * makes for their declarations, sizes, scopes and jumps (C99 6.7.5.2,
 * 6.5.3.4, 6.8.6.1), and the results of running the units in the IR
 * interpreter.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"
#include "tests/unit/fe_testlib.h"


/*
 * One program and the exit status of its main.
 */
struct run_case {
	const char *source;
	int status;
};

/* A counter, a log of the sizes in the order they are evaluated, and a function that logs its argument and gives 3. */
#define PARAM_PRELUDE "int c;\nint lg;\nint g(void)\n{\n\treturn ++c;\n}\nint r(int v)\n{\n\tlg = lg * 10 + v;\n\treturn 3;\n}\n"

/*
 * The targets every program runs on: the three that matter.
 */
static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};

static int open_standard(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);
static int run_program(const char *target, const char *source, int *exit_status);
static void run_cases(const struct run_case *cases, unsigned count);
static unsigned long count_op(const struct ir_func *func, enum ir_op op);
static const struct ir_func *find_function(const struct fe_test_unit *unit, const char *name);
static unsigned long count_empty_slots(const struct fe_test_unit *unit);
static void expect_refused(const char *source);
static unsigned long count_results(const struct ir_func *func, ir_vreg vreg);

/*
 * Opens source as C99 for a translation: 0, or -1.
 *
 * The test library opens every unit as C90, so the lexer is made again after
 * the standard is set.
 */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *target,
	const char *source,
	unsigned flags)
{
	int status;

	/* Opens the unit with the flags. */
	status = fe_test_open(unit, target, source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor and the lexer follow the standard. */
	unit->options.standard = FE_STD_C99;
	unit->pp_options.standard = PP_STD_C99;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Compiles source as C99 for target and runs main in the interpreter: 0, or -1 when the program does not translate or does not exit.
 */
static int
run_program(
	const char *target,
	const char *source,
	int *exit_status)
{
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	int status;
	int outcome;

	*exit_status = -1;

	/* Translates the unit. */
	status = open_standard(&unit, target, source, 0);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	/* Runs main; only a normal exit counts, so a run that hits a limit or a trap is a failure. */
	ir_interp_options_init(&options);
	status = ir_interp_run(&unit.module, &options, &result);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	outcome = -1;
	if (result.status == IR_INTERP_EXIT) {
		*exit_status = result.exit_code & 255;
		outcome = 0;
	} else {
		printf("the run did not exit: %s\n", result.message);
	}

	ir_interp_result_free(&result);
	fe_test_close(&unit);

	/* Succeeded when main exited. */
	return outcome;
}

/*
 * Runs every case on every target and checks the exit status.
 */
static void
run_cases(
	const struct run_case *cases,
	unsigned count)
{
	unsigned index;
	unsigned target;
	int status;
	int result;

	/* Each program is translated and run for each target. */
	for (index = 0;
	     index < count;
	     index++) {
		for (target = 0;
		     target < 3;
		     target++) {
			status = -1;
			result = run_program(target_names[target], cases[index].source, &status);
			if (result != 0)
				printf("case %u on %s did not run: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(result, 0);

			if (result == 0 && status != cases[index].status)
				printf("case %u on %s: %s\n", index, target_names[target], cases[index].source);

			CHECK_I64(status, cases[index].status);
		}
	}
}

/*
 * Counts the instructions of op in a function.
 */
static unsigned long
count_op(
	const struct ir_func *func,
	enum ir_op op)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;
	unsigned long count;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op == op)
				count++;
		}
	}

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Counts the instructions of a function that have vreg as their result.
 */
static unsigned long
count_results(
	const struct ir_func *func,
	ir_vreg vreg)
{
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;
	unsigned long count;

	/* Walks every instruction of every block. */
	count = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->result == vreg)
				count++;
		}
	}

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Finds the body the module holds for a function, or NULL.
 */
static const struct ir_func *
find_function(
	const struct fe_test_unit *unit,
	const char *name)
{
	const struct ir_symbol *symbol;
	uint32_t index;

	index = ir_symbol_find(&unit->module, name);
	if (index == IR_NONE)
		return NULL;

	symbol = ir_symbol_at(&unit->module, index);

	/* Succeeded: the body, or NULL for a function that is not defined. */
	return symbol->func;
}

/*
 * Counts the frame slots of every function of the unit that have no size.
 *
 * A variable length array whose code was not made would be left as an object with a slot of size 0.
 */
static unsigned long
count_empty_slots(
	const struct fe_test_unit *unit)
{
	const struct ir_symbol *symbol;
	const struct ir_slot *slot;
	size_t symbol_index;
	size_t slot_index;
	unsigned long count;

	/* Walks the slots of every function the module defines. */
	count = 0;
	for (symbol_index = 0;
	     symbol_index < unit->module.symbols.count;
	     symbol_index++) {
		symbol = ir_symbol_at(&unit->module, (uint32_t)symbol_index);
		if (symbol->func == NULL)
			continue;

		for (slot_index = 0;
		     slot_index < symbol->func->slots.count;
		     slot_index++) {
			slot = ir_slot_at(symbol->func, (uint32_t)slot_index);
			if (slot->size == 0)
				count++;
		}
	}

	/* Succeeded: how many there are. */
	return count;
}

/*
 * Checks that a program is refused with a diagnostic and no code is made for it.
 */
static void
expect_refused(
	const char *source)
{
	struct fe_test_unit unit;
	int status;

	status = open_standard(&unit, "x86_64", source, 0);
	if (status != 0)
		return;

	/* The translation fails and reports at least one error. */
	status = fe_test_compile(&unit);
	if (status == 0)
		printf("a program that must be refused was accepted: %s\n", source);

	CHECK_I64(status, -1);
	CHECK(fe_test_error_count(&unit) >= 1);
	fe_test_close(&unit);
}

/*
 * Checks the code a block with an array of variable length gets: the stack is saved before the allocation and restored at the end of the block.
 *
 * Values referenced: [C99] 6.2.4p5 (the lifetime of a variable length array
 * lasts until its block ends), 6.7.5.2p5.
 */
static void
test_vla_ir_shape(void)
{
	static const unsigned expected_align[4] = {4, 1, 8, 16};
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_inst *saved;
	const struct ir_inst *restored;
	const struct ir_inst *allocated;
	uint32_t block_number;
	uint32_t index;
	unsigned long position;
	unsigned long save_position;
	unsigned long alloca_position;
	unsigned long restore_position;
	unsigned long return_position;
	int status;
	int verified;

	/* Compiles a function whose inner block has the array and whose outer block has none. */
	status = open_standard(&unit, "x86_64", "int f(int n) { int s = 0; { int a[n]; a[0] = 1; s = a[0]; } return s; }\n", 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit, "f");
	CHECK(func != NULL);
	if (func == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* The IR passes the verifier, and the function is marked as one that moves the stack. */
	verified = ir_verify_func(&unit.module, func, &unit.diag);
	CHECK_I64(verified, 0);
	CHECK_I64(func->calls_alloca, 1);

	/* There is one save, one allocation and one restore: the outer block has no array and does nothing. */
	CHECK_U64(count_op(func, IR_STACKSAVE), 1);
	CHECK_U64(count_op(func, IR_ALLOCA), 1);
	CHECK_U64(count_op(func, IR_STACKRESTORE), 1);

	/* Finds each of them and its place in the order of the blocks. */
	saved = NULL;
	allocated = NULL;
	restored = NULL;
	position = 0;
	save_position = 0;
	alloca_position = 0;
	restore_position = 0;
	return_position = 0;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			position++;
			if (inst->op == IR_STACKSAVE) {
				saved = inst;
				save_position = position;
			} else if (inst->op == IR_ALLOCA) {
				allocated = inst;
				alloca_position = position;
			} else if (inst->op == IR_STACKRESTORE) {
				restored = inst;
				restore_position = position;
			} else if (inst->op == IR_RET) {
				return_position = position;
			}
		}
	}

	CHECK(saved != NULL);
	CHECK(allocated != NULL);
	CHECK(restored != NULL);
	if (saved != NULL && allocated != NULL && restored != NULL) {
		/* The save comes before the allocation, and the restore comes after it and before the return. */
		CHECK(save_position < alloca_position);
		CHECK(alloca_position < restore_position);
		CHECK(restore_position < return_position);

		/* The restore gives back the position the save took. */
		CHECK_I64(restored->a[0].kind, IR_OPD_VREG);
		CHECK_U64(restored->a[0].u.vreg, saved->result);
	}

	fe_test_close(&unit);

	/* The storage of an array is aligned as its elements are, up to 16 bytes: int 4, char 1, double 8, long double 16 on x86_64. */
	status = open_standard(&unit, "x86_64", "void g(int n) { int a[n]; char c[n]; double d[n]; long double l[n]; a[0] = 1; c[0] = 1; d[0] = 1; l[0] = 1; }\n", 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit, "g");
	CHECK(func != NULL);
	if (func != NULL) {
		/* One block holds four arrays: four saves and allocations and one restore, to the position saved before the first. */
		CHECK_U64(count_op(func, IR_STACKSAVE), 4);
		CHECK_U64(count_op(func, IR_ALLOCA), 4);
		CHECK_U64(count_op(func, IR_STACKRESTORE), 1);
		position = 0;
		saved = NULL;
		for (block_number = 0;
		     block_number < ir_block_count(func);
		     block_number++) {
			block = ir_block_at(func, block_number);
			for (index = 0;
			     index < ir_inst_count(block);
			     index++) {
				inst = ir_inst_at(block, index);
				if (inst->op == IR_ALLOCA) {
					CHECK_U64(inst->align, expected_align[position]);
					position++;
				}

				if (inst->op == IR_STACKSAVE && position == 0)
					saved = inst;

				if (inst->op == IR_STACKRESTORE && saved != NULL)
					CHECK_U64(inst->a[0].u.vreg, saved->result);
			}
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks that the storage of an array of variable length gets the alignment its declaration asks for with _Alignas or the aligned attribute, not only that of its elements.
 *
 * m68k aligns char to 1 and int and double to 2 and keeps its stack to less
 * than 16 bytes, so every request is visible in the allocation.
 *
 * Values referenced: [C11] 6.7.5p6 (the strictest alignment specifier of a
 * declaration is the object's alignment requirement).
 */
static void
test_vla_declared_alignment(void)
{
	static const unsigned expected_align[4] = {16, 8, 4, 2};
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;
	unsigned position;
	int status;

	/* Compiles as C11, where _Alignas is a keyword. */
	status = open_standard(&unit, "m68k", "void h(int n) { _Alignas(16) char a[n]; char b[n] __attribute__((aligned(8))); _Alignas(4) int c[n]; double d[n]; a[0] = 1; b[0] = 1; c[0] = 1; d[0] = 1; }\n", 0);
	if (status != 0)
		return;

	unit.options.standard = FE_STD_C11;
	unit.pp_options.standard = PP_STD_C11;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);
	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit, "h");
	CHECK(func != NULL);
	if (func != NULL) {
		/* The four allocations come in the order of the declarations, each with the strictest alignment asked for. */
		CHECK_U64(count_op(func, IR_ALLOCA), 4);
		position = 0;
		for (block_number = 0;
		     block_number < ir_block_count(func);
		     block_number++) {
			block = ir_block_at(func, block_number);
			for (index = 0;
			     index < ir_inst_count(block);
			     index++) {
				inst = ir_inst_at(block, index);
				if (inst->op == IR_ALLOCA && position < 4) {
					CHECK_U64(inst->align, expected_align[position]);
					position++;
				}
			}
		}
	}

	fe_test_close(&unit);
}

/*
 * Checks that an array of variable length can be written and read.
 *
 * Values referenced: [C99] 6.7.5.2p5.
 */
static void
test_vla_basic_run(void)
{
	static const struct run_case cases[] = {
		/* The squares of 0 to 4 are 0, 1, 4, 9 and 16: 30. */
		{"int f(int n) { int a[n]; int i, s = 0; for (i = 0; i < n; i++) a[i] = i * i; for (i = 0; i < n; i++) s += a[i]; return s; }\nint main(void) { return f(5); }\n", 30},
		/* The squares of 0 to 6 add up to 91. */
		{"int f(int n) { int a[n]; int i, s = 0; for (i = 0; i < n; i++) a[i] = i * i; for (i = 0; i < n; i++) s += a[i]; return s; }\nint main(void) { return f(7); }\n", 91},
		/* One element. */
		{"int f(int n) { int a[n]; a[0] = 9; return a[0]; }\nint main(void) { return f(1); }\n", 9},
		/* A length of a wider or narrower integer type is brought to the size type. */
		{"int f(long n) { char a[n]; a[n - 1] = 3; return sizeof a + a[n - 1]; }\nint main(void) { return f(6L); }\n", 9},
		{"int f(unsigned char n) { short a[n]; return sizeof a; }\nint main(void) { return f(5); }\n", 10},
		/* Two arrays in one declaration are separate, and each takes its own length. */
		{"int f(int n) { int a[n], b[n * 2]; a[0] = 1; b[2 * n - 1] = 2; return sizeof a + sizeof b + a[0] + b[2 * n - 1]; }\nint main(void) { return f(3); }\n", 39},
		/* The count of the elements is the size over the size of one. */
		{"int f(int n) { double a[n]; return sizeof a / sizeof a[0]; }\nint main(void) { return f(6); }\n", 6},
		/* A recursive call has its own array: 4 + 3 + 2 + 1 = 10. */
		{"int f(int n) { int a[n + 1]; if (n == 0) return 0; a[0] = n; return a[0] + f(n - 1); }\nint main(void) { return f(4); }\n", 10},
		/* An array in each branch of an if. */
		{"int f(int n, int c) { if (c) { int a[n]; a[0] = 5; return a[0]; } else { int b[n + 1]; b[n] = 6; return b[n]; } }\nint main(void) { return f(2, 1) * 10 + f(2, 0); }\n", 56},
		/* An array nested in another one's block; the outer one is still there afterwards. */
		{"int f(int n) { int a[n]; a[1] = 4; { int b[n + 1]; b[2] = 5; a[0] = b[2]; } return a[0] * 10 + a[1] + sizeof a; }\nint main(void) { return f(2); }\n", 62},
		/* An array that is passed to a function as a pointer. */
		{"int sum(int n, int *p) { int i, s = 0; for (i = 0; i < n; i++) s += p[i]; return s; }\nint f(int n) { int a[n]; int i; for (i = 0; i < n; i++) a[i] = i + 1; return sum(n, a); }\nint main(void) { return f(4); }\n", 10},
		/* A three-dimensional array and the position of an element: (1 * 3 + 2) * 4 + 3 = 23 elements in. */
		{"int f(int n, int m, int k) { int a[n][m][k]; int *base = &a[0][0][0]; *(base + (1 * m + 2) * k + 3) = 5; return a[1][2][3] + sizeof a; }\nint main(void) { return f(2, 3, 4); }\n", 101},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks sizeof of an array of variable length and of a type name with a variable size.
 *
 * Values referenced: [C99] 6.5.3.4p2 (a variable length array operand is
 * evaluated and the size is the size at run time), 6.5.4 (the size of a cast's
 * type name is evaluated with the cast).
 */
static void
test_vla_sizeof_run(void)
{
	static const struct run_case cases[] = {
		/* Five ints are 20 bytes. */
		{"int f(int n) { int a[n]; return sizeof a; }\nint main(void) { return f(5); }\n", 20},
		/* An array of 3 arrays of n ints is variable too: 3 * 2 * 4 = 24. */
		{"int f(int n) { int b[3][n]; return sizeof b; }\nint main(void) { return f(2); }\n", 24},
		/* The type name of a cast is evaluated: n + 1 = 3 ints are 12 bytes. */
		{"int f(int n) { int (*q)[n] = 0; return (int)sizeof *(int (*)[n + 1])q; }\nint main(void) { return f(2); }\n", 12},
		/* A type name of sizeof: (5 + 1) * 4 = 24. */
		{"int f(int n) { return (int)sizeof(int[n + 1]); }\nint main(void) { return f(5); }\n", 24},
		/* The size expression of a type name is evaluated: n is 3 when it is read for the size and 4 afterwards. */
		{"int g(int n) { int s = (int)sizeof(char[n++]); return s + n; }\nint main(void) { return g(3); }\n", 7},
		/* The operand of sizeof is not evaluated when its type is not variable: i stays 0 and the size is that of an int. */
		{"int f(int n) { int a[n]; int i = 0; int s = (int)sizeof a[i++ + 0]; return s + i; }\nint main(void) { return f(3); }\n", 4},
		{"int f(int n) { int a[2][n]; int i = 0; int s = (int)sizeof a[i++]; return s + i; }\nint main(void) { return f(3); }\n", 13},
		/* A pointer to an array of variable length has a size that does not depend on it. */
		{"int f(int n) { int (*p)[n]; return sizeof p; }\nint main(void) { return f(3) == sizeof(void *) ? 7 : 1; }\n", 7},
		/* The size has an unsigned type and compares with one. */
		{"int f(int n) { int a[n]; return sizeof a == 4 * (unsigned long)n ? 7 : 1; }\nint main(void) { return f(3); }\n", 7},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that the size of an array is the value of the expression where the array was declared.
 *
 * Values referenced: [C99] 6.7.5.2p5 (the size of each instance does not
 * change during its lifetime).
 */
static void
test_vla_size_fixed_at_declaration(void)
{
	static const struct run_case cases[] = {
		/* n was 3 when a was declared: 12. */
		{"int f(int n) { int a[n]; n = 10; return sizeof a; }\nint main(void) { return f(3); }\n", 12},
		/* The element count by pointer arithmetic follows the old size too. */
		{"int f(int n) { int a[n]; int (*p)[n]; n = 10; p = &a; return (int)((char *)(p + 1) - (char *)p); }\nint main(void) { return f(3); }\n", 12},
		/* A loop declares it again on each pass, with the length of that pass: 4 + 8 + 12. */
		{"int f(void) { int i, s = 0; for (i = 1; i <= 3; i++) { int a[i]; s += (int)sizeof a; } return s; }\nint main(void) { return f(); }\n", 24},
		/* An old-style parameter: the type of *p has the size taken on entry (3 ints), though n is 9 now (3 * 10 + 3). */
		{"int f(n, p) int n; int (*p)[n]; { n = 9; __typeof__(*p) w; return (int)(sizeof w / 4) * 10 + (int)(sizeof *p / 4); }\nint main(void) { int a[3]; return f(3, &a); }\n", 33},
		/* An old-style parameter whose typeof is of a cast: the size is taken on entry, though n is 9 now (3). */
		{"int f(n, p) int n; __typeof__(*(int (*)[n])0) *p; { n = 9; return (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 3},
		/*
		 * The operand of a typeof in the specifiers of an old-style parameter is evaluated on entry, before the sizes, as for a prototype
		 * (the rule of [C99] 6.9.1p10 for sizes, applied to the operand by analogy; typeof itself is an extension here): the call is
		 * counted once and the pointer is to 3 ints (1 * 10 + 3).  A compiler that delays the sizes to their first use gives another value.
		 */
		{"int c;\nint g(void) { return ++c; }\nint f(n, p) int n; __typeof__((g(), (int (*)[n])0)) p; { return c * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 13},
		/* Two declarators of one declaration share the operand, which is evaluated once: 1 * 100 + 4 * 10 + 3. */
		{"int c;\nint g(void) { return ++c; }\nint f(n, p, q) int n; __typeof__((g(), (int (*)[n++])0)) q, p; { return c * 100 + n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0, 0); }\n", 143},
		/* An operand that changes n: n is 4 afterwards and the pointer is to 3 ints (4 * 10 + 3). */
		{"int f(n, p) int n; __typeof__((int (*)[n++])0) p; { return n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f(3, 0); }\n", 43},
		/* A static pointer to a variable length array: the type of the pointer steps by the size where it was declared, 3 ints = 12 bytes. */
		{"int f(int n) { static int (*p)[n]; int a[n]; p = &a; n = 9; { __typeof__(p) q = p; q++; return (int)((char *)q - (char *)&a); } }\nint main(void) { return f(3); }\n", 12},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that typeof of a variable length array object reads the register of
 * the object's size, and does not write it again.
 *
 * Values referenced: [C99] 6.7.5.2p5 (the size is evaluated where the
 * declaration is reached), [C23] 6.7.3.6 (typeof of an expression has the
 * type of the operand).
 */
static void
test_vla_typeof_reads_size(void)
{
	struct fe_test_unit unit;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	const struct ir_inst *first;
	const struct ir_inst *second;
	uint32_t block_number;
	uint32_t index;
	int status;

	/* The second array is made from the type of the first, after the length changed. */
	status = open_standard(&unit, "x86_64", "int f(int n) { int vv[n]; n = 5; __typeof__(vv) w; return (int)sizeof w; }\n", 0);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	func = find_function(&unit, "f");
	CHECK(func != NULL);
	if (func == NULL) {
		fe_test_close(&unit);
		return;
	}

	/* Finds the two allocations. */
	first = NULL;
	second = NULL;
	for (block_number = 0;
	     block_number < ir_block_count(func);
	     block_number++) {
		block = ir_block_at(func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != IR_ALLOCA)
				continue;

			if (first == NULL)
				first = inst;
			else
				second = inst;
		}
	}

	CHECK_U64(count_op(func, IR_ALLOCA), 2);
	CHECK(first != NULL && second != NULL);
	if (first != NULL && second != NULL) {
		/* Both take the one size register, and one instruction fills it. */
		CHECK_I64(first->a[0].kind, IR_OPD_VREG);
		CHECK_I64(second->a[0].kind, IR_OPD_VREG);
		CHECK_U64(second->a[0].u.vreg, first->a[0].u.vreg);
		CHECK_U64(count_results(func, first->a[0].u.vreg), 1);
	}

	fe_test_close(&unit);
}

/*
 * Checks a two-dimensional array of variable length and pointers to its rows.
 *
 * Values referenced: [C99] 6.5.6p8 (adding an integer to a pointer scales it
 * by the size of the pointed-to type), 6.7.5.2p4.
 */
static void
test_vla_two_dimensions_run(void)
{
	static const struct run_case cases[] = {
		/* 7 + a row of 3 ints (12) + one row (1) + the bytes of one row (12) = 32. */
		{"int g(int n, int m) { int a[n][m]; int (*p)[m] = a; p[2][1] = 7; return a[2][1] + (int)sizeof a[0] + (int)(p + 1 - p) + (int)((char *)(p + 1) - (char *)p); }\nint main(void) { return g(4, 3); }\n", 32},
		/* An element is where the row and column put it: row 1, column 2 of 3 columns is the 6th element. */
		{"int g(int n, int m) { int a[n][m]; int *flat = &a[0][0]; flat[1 * m + 2] = 6; return a[1][2]; }\nint main(void) { return g(3, 3); }\n", 6},
		/* The integer may come first in a sum. */
		{"int g(int n) { int a[3][n]; int (*p)[n] = 1 + a; p[0][0] = 4; return a[1][0]; }\nint main(void) { return g(2); }\n", 4},
		/* A pointer to the whole array steps over all of it: 3 ints = 12 bytes. */
		{"int g(int n) { int a[n]; int (*p)[n] = &a; return (int)((char *)(p + 1) - (char *)p); }\nint main(void) { return g(3); }\n", 12},
		/* A cast to a pointer to an array of variable length and arithmetic on its value: 2 ints = 8 bytes. */
		{"int g(int n) { int a[3][n]; return (int)((char *)((int (*)[n])a + 1) - (char *)a); }\nint main(void) { return g(2); }\n", 8},
		/* A pointer to an array chosen by the conditional operator steps like either. */
		{"int g(int n, int c) { int a[3][n]; int b[3][n]; int (*p)[n] = c ? a : b; p++; return (int)((char *)p - (char *)(c ? a : b)); }\nint main(void) { return g(3, 1) + g(3, 0); }\n", 24},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks parameters of variably modified type: their sizes are taken when the function is entered.
 *
 * Values referenced: [C99] 6.7.5.3p7 and 6.9.1p10 (a parameter of array type
 * is adjusted to a pointer to the element type, whose size expression is
 * evaluated on entry).
 */
static void
test_vla_parameter_run(void)
{
	static const struct run_case cases[] = {
		/* A row of 3 ints is 12 bytes and the element at row 1, column 1 is 5: 17. */
		{"int h(int n, int a[n][n]) { return sizeof a[0] + a[1][1]; }\nint main(void) { int b[3][3] = { {0}, {0, 5} }; return h(3, b); }\n", 17},
		/* The element at row 2, column 1 is 6 and a row of 4 ints is 16: 6 * 10 + 16 = 76. */
		{"int h(int n, int m, int a[n][m]) { return a[2][1] * 10 + (int)sizeof a[0]; }\nint main(void) { int b[3][4]; b[2][1] = 6; return h(3, 4, b); }\n", 76},
		/* The size was taken on entry, so changing n inside does not change it: 12. */
		{"int h(int n, int a[n][n]) { n = 1; return (int)sizeof a[0]; }\nint main(void) { int b[3][3]; return h(3, b); }\n", 12},
		/* A pointer parameter of the same kind. */
		{"int h(int n, int (*p)[n]) { return (int)((char *)(p + 1) - (char *)p); }\nint main(void) { int b[2][3]; return h(3, b); }\n", 12},
		/* The parameter is a pointer: its rows are reached by stepping. */
		{"int h(int n, int a[][n]) { int (*p)[n] = a; p += 1; return p[0][0] * 10 + p[1][1]; }\nint main(void) { int b[3][2] = { {1, 2}, {3, 4}, {5, 6} }; return h(2, b); }\n", 36},
		/* A size that uses an earlier parameter and is called twice with other sizes: 8 and 20. */
		{"int h(int n, int a[n][n]) { return (int)sizeof a[0]; }\nint main(void) { int b[2][2]; int c[5][5]; return h(2, b) + h(5, c); }\n", 28},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that the size of the array a parameter was declared as is evaluated on entry, though the adjustment to a pointer took it away.
 *
 * Values referenced: [C99] 6.9.1p10 (the size expressions of a variably
 * modified parameter are evaluated on entry), 6.7.5.3p7 (an array
 * parameter is adjusted to a pointer), [C11] 6.7.6p3 (the type is variably
 * modified by the declarator as written).  Within one declarator the order
 * is not said; the outer size comes first here, as for a local array.  The
 * sizes of a prototype that is not a definition are not evaluated.
 */
static void
test_vla_parameter_dropped_length(void)
{
	static const struct run_case cases[] = {
		/* The size of the declared array is evaluated once: n is 4 afterwards. */
		{"int f(int n, int a[n++]) { return n; }\nint main(void) { return f(3, 0); }\n", 4},
		/* The outer size is evaluated before the size of the adjusted type (1, 2). */
		{PARAM_PRELUDE "int f(int a[r(1)][r(2)]) { return lg; }\nint main(void) { return f(0); }\n", 12},
		/* The qualifier and static inside the brackets do not change that. */
		{"int f(int n, int a[static n++]) { return n; }\nint main(void) { int b[8]; return f(3, b); }\n", 4},
		{"int f(int n, int a[const n++]) { return n; }\nint main(void) { return f(3, 0); }\n", 4},
		/* Parameters go in order (1, 2). */
		{PARAM_PRELUDE "int f(int a[r(1)], int b[r(2)]) { return lg; }\nint main(void) { return f(0, 0); }\n", 12},
		/* A call in the size is made once (1). */
		{PARAM_PRELUDE "int f(int a[g()]) { return c; }\nint main(void) { return f(0); }\n", 1},
		/* Each call to the function evaluates the size again (2). */
		{PARAM_PRELUDE "int f(int a[g()]) { return c; }\nint main(void) { f(0); return f(0); }\n", 2},
		/* The outer size of one parameter, the adjusted size of it, then the next parameter's (1, 2, 3). */
		{PARAM_PRELUDE "int f(int n, int a[r(1)][r(2)], int (*b)[r(3)]) { return lg; }\nint main(void) { return f(3, 0, 0); }\n", 123},
		/* The size of the declared array may use the parameters before it, and the parameters after it use the evaluated value (4 * 10 + 4). */
		{"int f(int n, int a[n++], int (*b)[n]) { return n * 10 + (int)(sizeof *b / 4); }\nint main(void) { return f(3, 0, 0); }\n", 44},
		/* The sizes of a prototype that is not a definition are not evaluated: n stays 3. */
		{"int main(void) { int n = 3; void h(int [n++]); return n; }\n", 3},
		/* The parameters of the type of a pointer to a function are not those of this function (0). */
		{PARAM_PRELUDE "int f(int n, int (*h)(int a[r(1)])) { return lg; }\nint main(void) { return f(3, 0); }\n", 0},
		/* A parameter with a pointer type has no size to evaluate (3). */
		{"int f(int n, int *a) { return n; }\nint main(void) { return f(3, 0); }\n", 3},
		/* An old-style definition evaluates the sizes of the declared arrays in the order of the declarations (1, 2). */
		{PARAM_PRELUDE "int f(n, p, q) int n; int q[r(1)]; int p[r(2)]; { return lg; }\nint main(void) { return f(3, (int *)0, (int *)0); }\n", 12},
		/* The size of a declared array of an old-style definition is evaluated once: n is 4 afterwards. */
		{"int f(p, n) int n; int p[n++]; { return n; }\nint main(void) { return f((int *)0, 3); }\n", 4},
		/* A typeof of an expression has the sizes its operand made: they are not evaluated again, and the call is made once (1 * 10 + 4). */
		{PARAM_PRELUDE "int f(int n, __typeof__(*(g(), (int (*)[n++])0)) a) { return c * 10 + n; }\nint main(void) { return f(3, 0); }\n", 14},
		/* A typeof of a type name has a size of its own: n is 4 afterwards. */
		{"int f(int n, __typeof__(int[n++]) a) { return n; }\nint main(void) { return f(3, 0); }\n", 4},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that the sizes of an old-style definition's parameters are evaluated in the order of their declarations.
 *
 * Values referenced: [C99] 6.9.1p10 (the sizes are evaluated on entry),
 * 6.2.1p7 (the scope of a parameter begins after its declarator, so a size
 * can only use the parameters declared before it).  The order of the
 * identifier list is not the order of the declarations: the sizes follow
 * the declarations, and every parameter is stored before any size is
 * evaluated.
 */
static void
test_vla_old_style_entry_order(void)
{
	static const struct run_case cases[] = {
		/* A size that takes the size of a parameter declared before it (1, 2, and the row is 3 ints). */
		{PARAM_PRELUDE "int f(p, q) int (*q)[r(1)]; int (*p)[(int)(sizeof *q / 4) + r(2) - 3]; { return lg == 12 && sizeof *p == 12 ? 12 : 1; }\nint main(void) { return f((void *)0, (void *)0); }\n", 12},
		/* The declarations are in the other order from the list (1, 2). */
		{PARAM_PRELUDE "int f(p, q) int (*q)[r(1)]; int (*p)[r(2)]; { return lg; }\nint main(void) { return f((void *)0, (void *)0); }\n", 12},
		/* A size that uses a parameter later in the list but declared before it: 3 ints. */
		{"int f(p, n) int n; int (*p)[n]; { return (int)(sizeof *p / 4); }\nint main(void) { return f((void *)0, 3); }\n", 3},
		/* Two declarators of one declaration go in order (1, 2). */
		{PARAM_PRELUDE "int f(p, q) int (*q)[r(1)], (*p)[r(2)]; { return lg; }\nint main(void) { return f((void *)0, (void *)0); }\n", 12},
		/* The size of one parameter changes n for the next: n is 4 for p (4 * 10 + 4). */
		{"int f(p, q, n) int n; int (*q)[n++]; int (*p)[n]; { return n * 10 + (int)(sizeof *p / 4); }\nint main(void) { return f((void *)0, (void *)0, 3); }\n", 44},
		/* The operand of a typeof goes with its parameter (1, 2). */
		{PARAM_PRELUDE "int f(n, p, q) int n; __typeof__((r(1), (int (*)[n])0)) q, (*p)[r(2)]; { return lg; }\nint main(void) { return f(3, (void *)0, (void *)0); }\n", 12},
		/* A prototype keeps the order of the parameters (1, 2, 3). */
		{PARAM_PRELUDE "int f(int (*a)[r(1)], int (*b)[r(2)], int (*d)[r(3)]) { return lg; }\nint main(void) { return f(0, 0, 0); }\n", 123},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that a block that runs again and again gives its array back each time.
 *
 * Values referenced: [C99] 6.2.4p5 (the lifetime of the array ends when its
 * block does).  The arrays of 100000 passes at 4000 bytes would be 400 MB,
 * more than the 256 MiB the interpreter allows, so a pass that does not give
 * its array back ends the run at the limit.
 */
static void
test_vla_loop_restores_stack(void)
{
	static const struct run_case cases[] = {
		/* The sum of i & 1 over 0 to 99999 is 50000. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { int a[m]; a[m - 1] = i & 1; s += a[m - 1]; } return s; }\nint main(void) { if (f(1000) == 50000) return 7; return 1; }\n", 7},
		/* The same with a while loop and a do loop. */
		{"int f(int m) { int i = 0, s = 0; while (i < 100000) { int a[m]; a[0] = 2; s += a[0]; i++; } return s; }\nint main(void) { if (f(1000) == 200000) return 7; return 1; }\n", 7},
		{"int f(int m) { int i = 0, s = 0; do { int a[m]; a[0] = 3; s += a[0]; i++; } while (i < 100000); return s; }\nint main(void) { if (f(1000) == 300000) return 7; return 1; }\n", 7},
		/* An array declared in the first clause of a for statement is given back when the statement ends, on each of the 100000 passes of the loop around it. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { for (int a[m], j = 0; j < 1; j++) { a[0] = 1; s += a[0]; } } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* An array of a declaration in the first clause of a for statement is given back when the statement ends. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { for (int (*p)[m] = 0, j = 0; j < 1; j++) { int a[m]; a[0] = 1; s += a[0]; } } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that break and continue give back the arrays of the blocks they leave.
 *
 * Values referenced: [C99] 6.2.4p5, 6.8.6.2 and 6.8.6.3 (continue and break
 * leave the blocks between them and the loop).
 */
static void
test_vla_break_continue_restore(void)
{
	static const struct run_case cases[] = {
		/* The even i up to 99998 are 50000, and the loop ends there by break. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { int a[m]; a[0] = i; if (i & 1) continue; s++; if (i == 99998) break; } return s; }\nint main(void) { if (f(1000) == 50000) return 7; return 1; }\n", 7},
		/* A continue on every pass: no pass reaches the end of its block. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { int a[m]; a[0] = i; s++; continue; } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A break out of the inner loop on every pass of the outer one. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { while (1) { int a[m]; a[0] = i; s++; break; } } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A break of a switch inside a block with an array: the even i count, which is 50000. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { switch (i & 1) { case 0: { int a[m]; a[0] = i; s++; break; } default: ; } } return s; }\nint main(void) { if (f(1000) == 50000) return 7; return 1; }\n", 7},
		/* A continue of a do loop jumps to its condition. */
		{"int f(int m) { int i = 0; do { int a[m]; a[0] = i; i++; if (i < 100000) continue; } while (i < 100000); return i; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A continue of a while loop. */
		{"int f(int m) { int i = 0; while (i < 100000) { int a[m]; a[0] = i; i++; continue; } return i; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* An array outside the loop stays after a break that leaves only the inner arrays: 4000 + 1 bytes are kept. */
		{"int f(int m) { int out[m]; int i, s = 0; out[3] = 5; for (i = 0; i < 3; i++) { int a[m]; a[0] = 1; if (i == 1) break; s += a[0]; } return out[3] * 10 + s + (int)sizeof out / 1000; }\nint main(void) { return f(1000); }\n", 55},
		/* A break in the middle of a nested pair of loops leaves only the inner one. */
		{"int f(int n) { int i, j, s = 0; for (i = 0; i < 3; i++) { int a[n]; a[0] = i; for (j = 0; j < 3; j++) { int b[n + 1]; b[0] = j; if (j == 1) break; s += b[0] + 1; } s += a[0]; } return s; }\nint main(void) { return f(2); }\n", 6},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that goto gives back the arrays of the scopes it leaves and only those.
 *
 * Values referenced: [C99] 6.8.6.1p1 (a jump out of the scope of a variable
 * length array ends its lifetime), 6.2.4p5.
 */
static void
test_vla_goto_out_restores(void)
{
	static const struct run_case cases[] = {
		/* Each pass jumps back out of the block; the 100000 arrays do not pile up. */
		{"int f(int m) { int i = 0; again: { int a[m]; a[0] = i; if (++i < 100000) goto again; } return i; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A jump out of two nested scopes at once gives back both. */
		{"int f(int m) { int i = 0; again: { int a[m]; { int b[m]; a[0] = i; b[0] = i; if (++i < 100000) goto again; } } return i; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A jump to a label in the scope of the array keeps it: the array holds the values of the earlier passes. */
		{"int f(int n) { int a[n]; int i = 0; again: a[i] = i * 2; i++; if (i < n) goto again; return a[n - 1] + a[1] + (int)sizeof a; }\nint main(void) { return f(4); }\n", 24},
		/* A jump out of a loop's block to a label after the loop. */
		{"int f(int n) { int s = 0; int i; for (i = 0; i < 100000; i++) { int a[n]; a[0] = i; if (i == 5) goto done; s += a[0]; } done: return s; }\nint main(void) { return f(1000); }\n", 10},
		/* A jump out from one scope and back to the label before the array: the array is made again each time. */
		{"int f(int n) { int i = 0, s = 0; top: if (i < 3) { int a[n + i]; a[i] = i + 1; s += (int)sizeof a + a[i]; i++; goto top; } return s; }\nint main(void) { return f(1); }\n", 30},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks a typedef name of a variable length array: its size is the one where the typedef was declared.
 *
 * Values referenced: [C99] 6.7.7p3 (the size expression of a typedef is
 * evaluated where the typedef is declared and the name stands for that type).
 */
static void
test_vla_typedef_run(void)
{
	static const struct run_case cases[] = {
		/* n was 4 at the typedef: 16, not the 4 of the later n. */
		{"int f(int n) { typedef int T[n]; n = 1; T x; return sizeof x; }\nint main(void) { return f(4); }\n", 16},
		/* Two objects of the one type have the one size, and a pointer to it steps by it. */
		{"int f(int n) { typedef int T[n]; T x, y; T *p = &x; return (int)sizeof x + (int)sizeof y + (int)((char *)(p + 1) - (char *)p); }\nint main(void) { return f(3); }\n", 36},
		/* The typedef declared in a loop takes the length of each pass: 4 + 8 + 12. */
		{"int f(void) { int s = 0, i; for (i = 1; i <= 3; i++) { typedef int T[i]; T x; s += (int)sizeof x; } return s; }\nint main(void) { return f(); }\n", 24},
		/* A qualified use of the typedef has the typedef's size. */
		{"int f(int n) { typedef int T[n]; const T c; return (int)sizeof c; }\nint main(void) { return f(5); }\n", 20},
		/* An array of the typedef: 2 of 3 ints is 24 bytes. */
		{"int f(int n) { typedef int T[n]; T x[2]; return (int)sizeof x; }\nint main(void) { return f(3); }\n", 24},
		/* A typedef of a pointer to an array of variable length steps by that array. */
		{"int f(int n) { typedef int (*P)[n]; int a[2][n]; P p = a; p++; n = 100; return (int)((char *)p - (char *)a); }\nint main(void) { return f(3); }\n", 12},
		/* The elements are written and read through the object. */
		{"int f(int n) { typedef int T[n]; T x; int i, s = 0; for (i = 0; i < n; i++) x[i] = i + 1; for (i = 0; i < n; i++) s += x[i]; return s; }\nint main(void) { return f(4); }\n", 10},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks += -= ++ -- and the difference on pointers to arrays of variable length.
 *
 * Values referenced: [C99] 6.5.2.4, 6.5.16.2 and 6.5.6p8-9 (pointer arithmetic
 * is by the size of the pointed-to type).
 */
static void
test_vla_pointer_compound_assign(void)
{
	static const struct run_case cases[] = {
		/* p moves two rows on, so p[0][1] is a[2][1]. */
		{"int g(int n) { int a[4][n]; int (*p)[n] = a; p += 2; p[0][1] = 9; return a[2][1]; }\nint main(void) { return g(3); }\n", 9},
		/* p starts at row 3 and moves two rows back: row 1. */
		{"int g(int n) { int a[4][n]; int (*p)[n] = a + 3; p -= 2; p[0][0] = 5; return a[1][0]; }\nint main(void) { return g(3); }\n", 5},
		/* Two steps on and two back return to row 0, and p[2][2] is a[2][2]. */
		{"int g(int n) { int a[4][n]; int (*p)[n] = a; p++; ++p; p[0][2] = 8; p--; --p; return p[2][2]; }\nint main(void) { return g(3); }\n", 8},
		/* The rows between row 3 and row 1 are two. */
		{"int g(int n) { int a[4][n]; int (*p)[n] = a + 3; int (*q)[n] = a + 1; return (int)(p - q); }\nint main(void) { return g(3); }\n", 2},
		/* An increment as a value: the old value for the post form, the new for the pre form: the byte distances are 0 and 12. */
		{"int g(int n) { int a[2][n]; int (*p)[n] = a; int (*old)[n] = p++; int (*now)[n] = ++p; return (int)((char *)old - (char *)a) + (int)((char *)now - (char *)a) / 2; }\nint main(void) { return g(3); }\n", 12},
		/* An index of a long type is converted before it is scaled. */
		{"int g(int n) { int a[4][n]; long k = 2; int (*p)[n] = a; p += k; p[0][0] = 7; return a[2][0]; }\nint main(void) { return g(2); }\n", 7},
		/* A negative index moves backwards. */
		{"int g(int n) { int a[4][n]; int (*p)[n] = a + 3; p[-2][1] = 6; return a[1][1]; }\nint main(void) { return g(2); }\n", 6},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks how the code keeps its count of the arrays in scope across blocks, loops and jumps that have none of their own.
 *
 * Values referenced: [C99] 6.2.4p5, 6.8.5p5, 6.8.6.1p1 (the scope of an array
 * of variable length is its block; a jump that leaves no such scope restores
 * nothing).
 */
static void
test_vla_scope_bookkeeping(void)
{
	static const struct run_case cases[] = {
		/* A for statement with a plain declaration inside a function that has an array: the loop adds 0 + 1 + 2 and the array is still readable. */
		{"int f(int n) { int a[n]; int s = 0; a[1] = 5; for (int i = 0; i < 3; i++) s += i; return s + a[1] + (int)sizeof a / 4; }\nint main(void) { return f(2); }\n", 10},
		/* The same with a break and a continue in a loop that declares no array: the array outside keeps its elements. */
		{"int f(int n) { int a[n]; int i, s = 0; a[1] = 5; for (i = 0; i < 6; i++) { if (i == 1) continue; if (i == 4) break; s += i; } return s + a[1]; }\nint main(void) { return f(2); }\n", 10},
		/* A goto where no array is in scope, after a block that had one: the count of arrays is back to 0. */
		{"int f(int n) { int i = 0; { int a[n]; a[0] = 1; i = a[0]; } top: i++; if (i < 3) goto top; return i; }\nint main(void) { return f(2); }\n", 3},
		/* A goto where no array is in scope, before the first array. */
		{"int f(int n) { int i = 0; top: i++; if (i < 3) goto top; { int a[n]; a[0] = i; return a[0]; } }\nint main(void) { return f(2); }\n", 3},
		/* The length is a global and the only object that has a slot of its own before the array: the array is still found. */
		{"int g = 3;\nint f(void) { int a[g]; a[0] = 4; a[2] = 5; return a[0] + a[2]; }\nint main(void) { return f(); }\n", 9},
		/* The size expression is evaluated once, where the array is declared: n goes from 3 to 4 and the size is 12. */
		{"int f(int n) { int a[n++]; return (int)sizeof a * 100 + n; }\nint main(void) { return f(3) == 1204 ? 7 : 1; }\n", 7},
		/* Both size expressions are evaluated once: 2 * 3 * 4 = 24 bytes, then n is 3 and m is 4. */
		{"int f(int n, int m) { int a[n++][m++]; return (int)sizeof a * 100 + n * 10 + m; }\nint main(void) { return f(2, 3) == 2434 ? 7 : 1; }\n", 7},
		/* A difference of int pointers into an array of variable length is in elements: 3. */
		{"int f(int n) { int a[n]; int *x = &a[3]; int *y = &a[0]; return (int)(x - y); }\nint main(void) { return f(5); }\n", 3},
		/* Code after a return is not reached but is still translated: a declaration, and a continue, a break and a goto in a block that has an array. */
		{"int f(int n) { return n; int a[n]; a[0] = 1; return a[0]; }\nint main(void) { return f(4); }\n", 4},
		{"int f(int n) { for (;;) { int a[n]; return 5; continue; } }\nint main(void) { return f(1); }\n", 5},
		{"int f(int n) { for (;;) { int a[n]; return 6; break; } }\nint main(void) { return f(1); }\n", 6},
		{"int f(int n) { { int a[n]; return 7; goto L; } L: return 0; }\nint main(void) { return f(1); }\n", 7},
		/* The inner loop's depth is dropped when it ends: a break of the outer loop after it still gives back the array. */
		{"int f(int m) { int k, s = 0; for (k = 0; k < 100000; k++) { while (1) { int a[m]; int j; for (j = 0; j < 1; j++) a[0] = j; s++; break; } } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* The same for continue. */
		{"int f(int m) { int k, s = 0; for (k = 0; k < 100000; k++) { int a[m]; int j; for (j = 0; j < 1; j++) a[0] = j; s++; continue; } return s; }\nint main(void) { if (f(1000) == 100000) return 7; return 1; }\n", 7},
		/* A break of a switch gives back only the arrays declared inside the switch: the one declared before it in the loop is still readable. */
		{"int f(int m) { int k, s = 0; for (k = 0; k < 4; k++) { int a[m]; a[0] = k; switch (k & 1) { case 0: { int b[m]; b[0] = 1; break; } default: ; } s += a[0]; } return s; }\nint main(void) { return f(3); }\n", 6},
		/* A continue inside a switch inside a loop leaves the loop's own arrays too, not only the switch's: both are given back on each of the 100000 passes. */
		{"int f(int m) { int k, s = 0; for (k = 0; k < 100000; k++) { int a[m]; a[0] = k; switch (1) { case 1: { int b[m]; b[0] = 1; continue; } } s += a[0]; } return s; }\nint main(void) { if (f(1000) == 0) return 7; return 1; }\n", 7},
		/* Two arrays in one block are both given back when it ends: the restore goes to the position before the first. */
		{"int f(int m) { int i, s = 0; for (i = 0; i < 100000; i++) { int a[m]; int b[m]; a[0] = 1; b[0] = 2; s += a[0] + b[0]; } return s; }\nint main(void) { if (f(1000) == 300000) return 7; return 1; }\n", 7},
		/* A typedef of a two-dimensional array used with const: both of its sizes are found: 2 * 3 * 4 bytes. */
		{"int f(int n, int m) { typedef int T[n][m]; const T x; return (int)sizeof x; }\nint main(void) { return f(2, 3); }\n", 24},
		/* The rows of a const-qualified use of a two-dimensional typedef are 3 ints apart: 12 bytes. */
		{"int f(int n, int m) { typedef int T[n][m]; const T x; return (int)((const char *)(x + 1) - (const char *)x); }\nint main(void) { return f(2, 3); }\n", 12},
		/* A goto after a for statement that declared an array: no array is in scope any more. */
		{"int f(int n) { int i = 0; for (int a[n], j = 0; j < 1; j++) a[0] = 1; top: i++; if (i < 3) goto top; return i; }\nint main(void) { return f(2); }\n", 3},
		/* A pointer to a const-qualified use of the typedef steps by its size. */
		{"int f(int n) { typedef int T[n]; const T c; const T *p = &c; return (int)((const char *)(p + 1) - (const char *)p); }\nint main(void) { return f(5); }\n", 20},
	};

	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));
}

/*
 * Checks that a program with variable length arrays is never translated into code that is silently wrong: it runs to the value the language gives, or it is refused with a diagnostic.
 *
 * Values referenced: [C99] 6.7.5.2, 6.5.3.4p2, 6.6p6 (an address constant is
 * computed from constant sizes), 6.5.2.5p1 (a compound literal is not of
 * variable length array type), 6.7.8p3.
 */
static void
test_vla_never_silently_wrong(void)
{
	static const struct run_case cases[] = {
		/* An array of structures: the size is 3 of 8 bytes and the member is where its element puts it: 5 + 24. */
		{"struct S { int x; char c; };\nint f(int n) { struct S a[n]; a[1].x = 5; a[1].c = 2; return a[1].x + (int)sizeof a; }\nint main(void) { return f(3); }\n", 29},
		/* An array of long double: the element is read back and the size is that of 2 elements, 32 bytes on these targets. */
		{"int f(int n) { long double a[n]; a[n - 1] = 2.0L; return (int)a[n - 1] + (int)sizeof a; }\nint main(void) { return f(2) == 2 + 2 * (int)sizeof(long double) ? 7 : 1; }\n", 7},
		/* An array declared in the first clause of a for statement: 0 + 1 + 2 plus 3 sizes of 12. */
		{"int f(int n) { int s = 0; for (int a[n], i = 0; i < n; i++) { a[i] = i; s += a[i] + (int)sizeof a; } return s; }\nint main(void) { return f(3); }\n", 39},
		/* An array that is made in a case's block and left by a return. */
		{"int f(int n, int k) { switch (k) { case 1: { int a[n]; a[0] = 4; return a[0]; } case 2: return 9; } return 0; }\nint main(void) { return f(2, 1) + f(2, 2); }\n", 13},
		/* The size of a type name with a variable size is a size of another array: 12 ints = 48 bytes. */
		{"int f(int n) { int b[sizeof(int[n])]; return sizeof b; }\nint main(void) { return f(3); }\n", 48},
		/* A variable length array object that is passed on to a function taking a pointer to rows: 4 + 12. */
		{"int h(int n, int a[n][n]) { return a[1][1] + (int)sizeof a[0]; }\nint f(int n) { int b[n][n]; b[1][1] = 4; return h(n, b); }\nint main(void) { return f(3); }\n", 16},
		/* A pointer to an array of variable length with a static duration steps by the size taken at its declaration: 12. */
		{"int f(int n) { static int (*p)[n]; int a[n]; p = &a; p++; return (int)((char *)p - (char *)&a); }\nint main(void) { return f(3); }\n", 12},
		/* An array of pointers to arrays of variable length: the elements are pointers and the pointee's size is the declared one. */
		{"int f(int n) { int a[n]; int (*pa[2])[n]; pa[1] = &a; pa[1]++; return (int)((char *)pa[1] - (char *)&a); }\nint main(void) { return f(3); }\n", 12},
		/* The size expression in the type name of a cast to a null pointer is still evaluated: n goes from 3 to 4. */
		{"int f(int n) { int (*p)[n] = (int (*)[n++])0; return n; }\nint main(void) { return f(3); }\n", 4},
	};
	static const char *const refused[] = {
		/* 6.7.8p3: no initializer for an array of variable length. */
		"int f(int n) { int a[n] = { 0 }; return 0; }\n",
		/* 6.7.5.2p2: a variable length array does not have static storage, and one is not declared at file scope. */
		"int f(int n) { static int a[n]; return 0; }\n",
		"int n;\nint a[n];\n",
		/* 6.7.5.2p2: an identifier of variably modified type has no linkage. */
		"int f(int n) { extern int (*p)[n]; return 0; }\n",
		/* 6.5.2.5p1: a compound literal is not an array of variable length. */
		"int f(int n) { int *p = (int[n]){ 0 }; return 0; }\n",
		/* 6.6p6: the size of the array is not constant, so the address that it moves is not an address constant. */
		"int f(int n) { static int (*p)[n] = (int (*)[n])0 + 1; return 0; }\n",
		/* 6.6: sizeof of a variable length array is not constant. */
		"int f(int n, int x) { switch (x) { case sizeof(int[n]): return 1; } return 0; }\n",
		/* 6.8.6.1: a jump into the scope of an array of variable length. */
		"int f(int n) { goto L; { int a[n]; L: ; } return 0; }\n",
	};
	struct fe_test_unit unit;
	unsigned index;
	int status;

	/* Each of these runs to the value the language gives. */
	run_cases(cases, (unsigned)(sizeof(cases) / sizeof(cases[0])));

	/* Each of the others is refused. */
	for (index = 0;
	     index < (unsigned)(sizeof(refused) / sizeof(refused[0]));
	     index++)
		expect_refused(refused[index]);

	/* No program leaves an object without storage: a slot of no size would be an array whose code was not made. */
	for (index = 0;
	     index < (unsigned)(sizeof(cases) / sizeof(cases[0]));
	     index++) {
		status = open_standard(&unit, "x86_64", cases[index].source, 0);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(count_empty_slots(&unit), 0);
		fe_test_close(&unit);
	}
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_vla_ir_shape();
	test_vla_declared_alignment();
	test_vla_basic_run();
	test_vla_sizeof_run();
	test_vla_size_fixed_at_declaration();
	test_vla_typeof_reads_size();
	test_vla_two_dimensions_run();
	test_vla_parameter_run();
	test_vla_parameter_dropped_length();
	test_vla_old_style_entry_order();
	test_vla_loop_restores_stack();
	test_vla_break_continue_restore();
	test_vla_goto_out_restores();
	test_vla_typedef_run();
	test_vla_pointer_compound_assign();
	test_vla_scope_bookkeeping();
	test_vla_never_silently_wrong();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_vla_gen");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
