/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the atomic types of the front end (C17 6.7.2.4, 6.7.3,
 * 6.5.16.2, 7.17): the type rules, the atomic loads and stores of an
 * lvalue, the compound assignments, the __zcc_atomic builtins, the GNU
 * __atomic_ and __sync_ builtins, the calls for the sizes without lock-free
 * instructions, and the results in the IR interpreter.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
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
 * The IR text of one function of a translated unit, for the tests that look at the instructions.
 */
struct ir_text {
	struct fe_test_unit unit;
	struct zc_buf text;
	int ok;
};

static int open_c17(struct fe_test_unit *unit, const char *target, const char *source, unsigned flags);
static unsigned long count_c17_errors(const char *source);
static unsigned long count_c17_errors_on(const char *target, const char *source);
static unsigned long count_c99_errors(const char *source);
static unsigned long count_errors_with_features(const char *target, unsigned features, const char *source);
static int compile_function(struct ir_text *result, const char *source, const char *name);
static int compile_function_on(struct ir_text *result, const char *target, const char *source, const char *name);
static void close_function(struct ir_text *result);
static unsigned long count_substring(const char *text, const char *needle);
static void expect_text(const char *source, const char *name, const char *needle, unsigned long count);
static void expect_text_on(const char *target, const char *source, const char *name, const char *needle, unsigned long count);
static void expect_write_back_on_failure(const char *source);
static void expect_errors(const char *source, unsigned long errors);
static void expect_errors_on(const char *target, const char *source, unsigned long errors);
static void expect_error(const char *source, const char *message);
static void expect_type(const char *source, const char *name, const char *text);
static void expect_returns_result_of(const char *source, const char *name, const char *producer);
static void expect_run_everywhere(const char *source, int expected);
static void expect_calls(const char *source, const char *name, unsigned long count);
static void expect_copy_from_temporary(const char *source, const char *name);
static void expect_expression_type(const char *declarations, const char *expression, const char *type_text);
static void expect_diagnostic_absent(const char *source, const char *message);
static void expect_order_text(const char *source, const char *name, const char *order);
static void expect_builtin_orders(const char *prefix, const char *suffix, int raw, const char *order);
static void expect_warning(const char *source, const char *message);
static void expect_sync_fetch_widths(const char *type);

/*
 * Opens source as C17 for a translation: 0, or -1.
 *
 * The test library opens every unit as C90, so the preprocessor options are
 * set and the keyword table is built again.
 */
static int
open_c17(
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
	unit->options.standard = FE_STD_C17;
	unit->pp_options.standard = PP_STD_C17;
	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/*
 * Parses source as C17 and counts the errors it reports.
 */
static unsigned long
count_c17_errors(
	const char *source)
{
	return count_c17_errors_on("x86_64", source);
}

/*
 * Parses source as C17 for a target and counts the errors it reports.
 */
static unsigned long
count_c17_errors_on(
	const char *target,
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Parses and types the whole unit without code generation. */
	status = open_c17(&unit, target, source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return 999;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	if (errors != 0 && getenv("P056_SHOW") != NULL) {
		char chunk[1024];
		size_t got;

		fflush(unit.diag.stream);
		fseek(unit.diag.stream, 0, SEEK_SET);
		got = fread(chunk, 1, sizeof(chunk) - 1, unit.diag.stream);
		chunk[got] = '\0';
		printf("diagnostics of %s\n%s\n", source, chunk);
	}

	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Parses source as C99 and counts the errors it reports.
 */
static unsigned long
count_c99_errors(
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Opens the unit as C90 and switches it to C99. */
	status = fe_test_open(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	CHECK_I64(status, 0);
	if (status != 0)
		return 999;

	unit.options.standard = FE_STD_C99;
	unit.pp_options.standard = PP_STD_C99;
	fe_lexer_init(&unit.ctx.lexer, unit.pp, &unit.ctx.arena, unit.target, &unit.options, &unit.diag);

	/* Parses the whole unit. */
	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Translates source as C17 for x86_64 and prints the IR of the function name into result->text: result->ok is 1 when it did.
 */
static int
compile_function(
	struct ir_text *result,
	const char *source,
	const char *name)
{
	return compile_function_on(result, "x86_64", source, name);
}

/*
 * Translates the source as C17 for a target and prints the IR of one function.
 */
static int
compile_function_on(
	struct ir_text *result,
	const char *target,
	const char *source,
	const char *name)
{
	const struct ir_symbol *symbol;
	uint32_t index;
	int status;

	result->ok = 0;
	zc_buf_init(&result->text);

	/* Opens and translates the unit. */
	status = open_c17(&result->unit, target, source, 0);
	if (status != 0)
		return -1;

	status = fe_test_compile(&result->unit);
	CHECK_I64(status, 0);
	if (status != 0) {
		printf("does not translate: %s\n%s\n", source, (const char *)result->unit.diag_text.data);
		fe_test_close(&result->unit);
		return -1;
	}

	/* The IR obeys the rules of the IR. */
	status = ir_verify(&result->unit.module, &result->unit.diag);
	CHECK_I64(status, 0);

	/* The function is a symbol of the module. */
	index = ir_symbol_find(&result->unit.module, name);
	CHECK(index != IR_NONE);
	if (index == IR_NONE) {
		fe_test_close(&result->unit);
		return -1;
	}

	symbol = ir_symbol_at(&result->unit.module, index);
	ir_print_func(&result->unit.module, symbol->func, &result->text);
	zc_buf_putc(&result->text, 0);
	result->ok = 1;

	/* Succeeded: the text is ready; the caller closes it. */
	return 0;
}

/*
 * Frees what compile_function made.
 */
static void
close_function(
	struct ir_text *result)
{
	/* The text and the unit were made together. */
	zc_buf_free(&result->text);
	fe_test_close(&result->unit);
}

/*
 * Counts the places the needle occurs in the text.
 */
static unsigned long
count_substring(
	const char *text,
	const char *needle)
{
	const char *found;
	unsigned long count;
	size_t length;

	count = 0;
	length = strlen(needle);

	/* Looks for the next place after the last one found. */
	found = strstr(text, needle);
	while (found != NULL) {
		count++;
		found = strstr(found + length, needle);
	}

	/* Succeeded: the number of places. */
	return count;
}

/*
 * Checks that the IR of the function name of source has the needle count times.
 */
static void
expect_text(
	const char *source,
	const char *name,
	const char *needle,
	unsigned long count)
{
	struct ir_text result;
	unsigned long found;
	int status;

	/* Translates the unit and prints the function. */
	status = compile_function(&result, source, name);
	if (status != 0)
		return;

	/* Counts the needle. */
	found = count_substring((const char *)result.text.data, needle);
	CHECK_U64(found, count);
	if (found != count)
		printf("--- %s: %s expected %lu found %lu\n%s\n", name, needle, count, found, (const char *)result.text.data);

	close_function(&result);
}

/*
 * Checks how often needle is in the IR of one function translated for a target.
 */
static void
expect_text_on(
	const char *target,
	const char *source,
	const char *name,
	const char *needle,
	unsigned long count)
{
	struct ir_text result;
	unsigned long found;
	int status;

	/* Translates the unit and prints the function. */
	status = compile_function_on(&result, target, source, name);
	if (status != 0)
		return;

	/* Counts the needle. */
	found = count_substring((const char *)result.text.data, needle);
	CHECK_U64(found, count);
	if (found != count)
		printf("--- %s %s: %s expected %lu found %lu\n%s\n", target, name, needle, count, found, (const char *)result.text.data);

	close_function(&result);
}

/*
 * Checks that the compare-exchange of the function f writes its volatile expected value only after a branch on the outcome.
 *
 * Nothing volatile is written between the compare-exchange and the branch,
 * and the one write-back is in the code the branch leads to.
 */
static void
expect_write_back_on_failure(
	const char *source)
{
	struct ir_text result;
	const char *text;
	const char *exchange;
	const char *branch;
	const char *written;
	int status;

	/* Translates the unit and prints the function. */
	status = compile_function(&result, source, "f");
	if (status != 0)
		return;

	/* The branch follows the compare-exchange. */
	text = (const char *)result.text.data;
	branch = NULL;
	written = NULL;
	exchange = strstr(text, "cmpxchg");
	if (exchange != NULL)
		branch = strstr(exchange, "cbr ");

	CHECK(branch != NULL);

	/* The first volatile access after the compare-exchange is past the branch. */
	if (branch != NULL) {
		written = strstr(exchange, "!volatile");
		CHECK(written != NULL && written > branch);
	}

	if (branch == NULL || written == NULL || written < branch)
		printf("--- write-back is not on the failure path:\n%s\n", text);

	close_function(&result);
}

/*
 * Checks how many errors source reports as C17.
 */
static void
expect_errors(
	const char *source,
	unsigned long errors)
{
	unsigned long found;

	/* Parses and types the unit. */
	found = count_c17_errors(source);
	CHECK_U64(found, errors);
	if (found != errors)
		printf("expected %lu errors, found %lu:\n%s\n", errors, found, source);
}

/*
 * Checks how many errors source reports as C17 for a target.
 */
static void
expect_errors_on(
	const char *target,
	const char *source,
	unsigned long errors)
{
	unsigned long found;

	/* Parses and types the unit. */
	found = count_c17_errors_on(target, source);
	CHECK_U64(found, errors);
	if (found != errors)
		printf("%s: expected %lu errors, found %lu:\n%s\n", target, errors, found, source);
}

/*
 * Checks that source reports one error, which says message.
 */
static void
expect_error(
	const char *source,
	const char *message)
{
	struct fe_test_unit unit;
	unsigned long found;
	int has_message;
	int status;

	/* Parses and types the unit without code generation. */
	status = open_c17(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	CHECK_U64(found, 1);

	/* The error is the one asked for. */
	has_message = fe_test_diag_contains(&unit, message);
	CHECK(has_message != 0);
	if (found != 1 || has_message == 0)
		printf("expected one error '%s' for:\n%s\n", message, source);

	fe_test_close(&unit);
}

/*
 * Checks the printed type of the object name declared by source.
 */
static void
expect_type(
	const char *source,
	const char *name,
	const char *text)
{
	struct fe_test_unit unit;
	const char *printed;
	int status;

	/* Parses the declarations. */
	status = open_c17(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);

	/* Prints the type of the name. */
	printed = fe_test_type_of(&unit, name);
	CHECK(printed != NULL);
	if (printed != NULL)
		CHECK_STR(printed, text);

	fe_test_close(&unit);
}

/*
 * Checks that the function name returns the register the first line holding the producer defines.
 */
static void
expect_returns_result_of(
	const char *source,
	const char *name,
	const char *producer)
{
	struct ir_text result;
	const char *line;
	const char *start;
	char register_name[32];
	char needle[64];
	size_t length;
	int status;

	/* Translates the unit and prints the function. */
	status = compile_function(&result, source, name);
	if (status != 0)
		return;

	/* The line with the producer starts with the register it defines. */
	line = strstr((const char *)result.text.data, producer);
	CHECK(line != NULL);
	if (line == NULL) {
		close_function(&result);
		return;
	}

	start = line;
	while (start > (const char *)result.text.data && start[-1] != '\n')
		start--;

	while (*start == ' ')
		start++;

	length = 0;
	while (start[length] != ' ' && length < sizeof(register_name) - 1) {
		register_name[length] = start[length];
		length++;
	}

	register_name[length] = '\0';

	/* The return names that register. */
	sprintf(needle, "ret %s ", register_name);
	CHECK(strstr((const char *)result.text.data, needle) != NULL);
	if (strstr((const char *)result.text.data, needle) == NULL)
		printf("--- %s: no '%s' in\n%s\n", name, needle, (const char *)result.text.data);

	close_function(&result);
}

/*
 * Checks the calls of the function name: how many there are, and that each is a direct call of a prototyped function of no variable arguments, with its arguments all fixed.
 */
static void
expect_calls(
	const char *source,
	const char *name,
	unsigned long count)
{
	struct ir_text result;
	const struct ir_symbol *symbol;
	const struct ir_block *block;
	const struct ir_inst *inst;
	uint32_t block_number;
	uint32_t index;
	uint32_t found;
	unsigned long calls;
	int status;

	/* Translates the unit. */
	status = compile_function(&result, source, name);
	if (status != 0)
		return;

	/* Walks every instruction of the function. */
	symbol = ir_symbol_at(&result.unit.module, ir_symbol_find(&result.unit.module, name));
	calls = 0;
	for (block_number = 0;
	     block_number < ir_block_count(symbol->func);
	     block_number++) {
		block = ir_block_at(symbol->func, block_number);
		for (index = 0;
		     index < ir_inst_count(block);
		     index++) {
			inst = ir_inst_at(block, index);
			if (inst->op != IR_CALL)
				continue;

			calls++;
			CHECK_I64(inst->call->unprototyped, 0);
			CHECK_I64(inst->call->variadic, 0);
			CHECK_U64(inst->call->fixed_count, inst->call->arg_count);

			/* The size and the objects are pointer wide and the orders are int, which the call sign extends. */
			found = 0;
			while (found < inst->call->arg_count) {
				CHECK_I64(inst->call->args[found].type == IR_I64 || inst->call->args[found].type == IR_I32, 1);
				if (inst->call->args[found].type == IR_I32)
					CHECK_I64(inst->call->args[found].ext, IR_EXT_SIGN);
				else
					CHECK_I64(inst->call->args[found].ext, IR_EXT_NONE);

				found++;
			}

			/* A _Bool result is an I8 that is zero extended. */
			if (inst->call->ret_type != IR_VOID) {
				CHECK_I64(inst->call->ret_type, IR_I8);
				CHECK_I64(inst->call->ret_ext, IR_EXT_ZERO);
			}
		}
	}

	CHECK_U64(calls, count);
	close_function(&result);
}

/*
 * Checks that the copy of an aggregate that was read atomically takes it from the temporary the read made, not from the atomic object.
 */
static void
expect_copy_from_temporary(
	const char *source,
	const char *name)
{
	struct ir_text result;
	const char *line;
	const char *start;
	const char *end;
	char register_name[32];
	char needle[64];
	size_t length;
	int status;

	/* Translates the unit and prints the function. */
	status = compile_function(&result, source, name);
	if (status != 0)
		return;

	/* The second operand of the copy is where it reads from. */
	line = strstr((const char *)result.text.data, "memcpy [");
	CHECK(line != NULL);
	if (line == NULL) {
		close_function(&result);
		return;
	}

	start = strstr(line, "], [");
	CHECK(start != NULL);
	if (start == NULL) {
		close_function(&result);
		return;
	}

	start += 4;
	end = strchr(start, ']');
	length = (size_t)(end - start);
	if (length >= sizeof(register_name))
		length = sizeof(register_name) - 1;

	memcpy(register_name, start, length);
	register_name[length] = '\0';

	/* That register holds the address of a slot. */
	sprintf(needle, "%s = slotaddr", register_name);
	CHECK(strstr((const char *)result.text.data, needle) != NULL);
	if (strstr((const char *)result.text.data, needle) == NULL)
		printf("--- %s: the copy does not read from a temporary:\n%s\n", name, (const char *)result.text.data);

	close_function(&result);
}

/*
 * Checks that the expression of the declarations has the type type_text, by a generic selection that picks the 1 only for that type.
 */
static void
expect_expression_type(
	const char *declarations,
	const char *expression,
	const char *type_text)
{
	char source[1024];
	int length;

	/* The selection is an error unless the expression has the type. */
	length = snprintf(source, sizeof(source), "%s\n_Static_assert(_Generic(%s, %s: 1, default: 0), \"type\");\n", declarations, expression, type_text);
	CHECK(length > 0 && (size_t)length < sizeof(source));
	expect_errors(source, 0);
}

/*
 * Checks that the unit reports no diagnostic that says message.
 */
static void
expect_diagnostic_absent(
	const char *source,
	const char *message)
{
	struct fe_test_unit unit;
	int has_message;
	int status;

	/* Parses and types the unit without code generation. */
	status = open_c17(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	has_message = fe_test_diag_contains(&unit, message);
	CHECK(has_message == 0);
	if (has_message != 0)
		printf("unexpected '%s' for:\n%s\n", message, source);

	fe_test_close(&unit);
}

/*
 * Checks that the function name has exactly one memory order in its IR, and that it is order.
 */
static void
expect_order_text(
	const char *source,
	const char *name,
	const char *order)
{
	static const char *const orders[] = {" relaxed", " consume", " acquire", " release", " acq_rel", " seq_cst"};
	char needle[32];
	unsigned index;

	/* The order asked for is there once, and no other order is. */
	for (index = 0;
	     index < sizeof(orders) / sizeof(orders[0]);
	     index++) {
		sprintf(needle, " %s", order);
		if (strcmp(needle, orders[index]) == 0)
			expect_text(source, name, orders[index], 1);
		else
			expect_text(source, name, orders[index], 0);
	}
}

/*
 * Checks the order a builtin call is given: the source is prefix, the raw order as a decimal number, then suffix.
 */
static void
expect_builtin_orders(
	const char *prefix,
	const char *suffix,
	int raw,
	const char *order)
{
	char source[512];
	int length;

	/* Builds the program with the order written as an integer constant expression. */
	length = snprintf(source, sizeof(source), "%s%d%s", prefix, raw, suffix);
	CHECK(length > 0 && (size_t)length < sizeof(source));
	expect_order_text(source, "f", order);
}

/*
 * Checks the exit status of a program on the three targets that matter.
 */
static void
expect_run_everywhere(
	const char *source,
	int expected)
{
	static const char *const target_names[] = {"x86_64", "arm64", "riscv64"};
	struct fe_test_unit unit;
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned target;
	int status;

	/* The same program is translated and run for each target. */
	for (target = 0; target < 3; target++) {
		status = open_c17(&unit, target_names[target], source, 0);
		if (status != 0)
			continue;

		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		if (status != 0) {
			printf("does not translate: %s\n%s\n", source, (const char *)unit.diag_text.data);
			fe_test_close(&unit);
			continue;
		}

		status = ir_verify(&unit.module, &unit.diag);
		CHECK_I64(status, 0);

		ir_interp_options_init(&options);
		status = ir_interp_run(&unit.module, &options, &result);
		CHECK_I64(status, 0);
		if (status != 0) {
			fe_test_close(&unit);
			continue;
		}

		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code & 255, expected);
		if (result.status != IR_INTERP_EXIT || (result.exit_code & 255) != expected)
			printf("%s: expected %d (status %d, code %d, %s):\n%s\n", target_names[target], expected, (int)result.status, (int)result.exit_code, result.message, source);

		ir_interp_result_free(&result);
		fe_test_close(&unit);
	}
}

/*
 * Checks the types of atomic declarations, their sizes and alignments.
 *
 * Expected values: the specifier and the qualifier make the same type
 * (C17 6.7.2.4p5), printed with the qualifier; the size of an atomic type
 * is that of its type and its alignment is the size for a size of 1, 2, 4,
 * 8 or 16 and that of the type otherwise (the layout is implementation-
 * defined, C17 6.2.5p27).
 */
static void
test_atomic_types(void)
{
	/* The specifier and the qualifier name the same type. */
	expect_type("_Atomic int a;", "a", "_Atomic int");
	expect_type("_Atomic(int) b;", "b", "_Atomic int");
	expect_type("_Atomic(int *) p;", "p", "_Atomic pointer to int");
	expect_type("int *_Atomic q;", "q", "_Atomic pointer to int");
	expect_type("_Atomic int *r;", "r", "pointer to _Atomic int");
	expect_type("const _Atomic int c = 1;", "c", "const _Atomic int");
	expect_type("typedef _Atomic(int) ai; ai x;", "x", "_Atomic int");

	/* Sizes and alignments by the size of the type. */
	expect_errors("_Static_assert(sizeof(_Atomic(char)) == 1 && _Alignof(_Atomic(char)) == 1, \"char\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(short)) == 2 && _Alignof(_Atomic(short)) == 2, \"short\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[2]; })) == 2 && _Alignof(_Atomic(struct { char c[2]; })) == 2, \"two\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[3]; })) == 3 && _Alignof(_Atomic(struct { char c[3]; })) == 1, \"three\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[4]; })) == 4 && _Alignof(_Atomic(struct { char c[4]; })) == 4, \"four\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[5]; })) == 5 && _Alignof(_Atomic(struct { char c[5]; })) == 1, \"five\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[8]; })) == 8 && _Alignof(_Atomic(struct { char c[8]; })) == 8, \"eight\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[12]; })) == 12 && _Alignof(_Atomic(struct { char c[12]; })) == 1, \"twelve\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { char c[16]; })) == 16 && _Alignof(_Atomic(struct { char c[16]; })) == 16, \"sixteen\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(long double)) == 16 && _Alignof(_Atomic(long double)) == 16, \"long double\");", 0);
	expect_errors("_Static_assert(sizeof(_Atomic(struct { short s; char c; })) == 4 && _Alignof(_Atomic(struct { short s; char c; })) == 4, \"padded\");", 0);

	/* A type that is not atomic keeps its own alignment. */
	expect_errors("_Static_assert(_Alignof(struct { char c[4]; }) == 1 && _Alignof(struct { char c[16]; }) == 1 && _Alignof(char[8]) == 1, \"plain\");", 0);

	/* The assertions can fail: a wrong alignment is an error. */
	expect_error("_Static_assert(_Alignof(_Atomic(struct { char c[4]; })) == 1, \"plain\");", "static assertion failed");

	/* The layout of a structure follows the alignment of an atomic member. */
	expect_errors("struct s { char c; _Atomic(struct { char d[4]; }) t; }; _Static_assert(sizeof(struct s) == 8, \"layout\");", 0);

	/* A floating atomic is stored through a temporary as an integer of its width. */
	expect_text("_Atomic float f; void g(void) { f = 1.5f; }", "g", "atomic.store.i32", 1);
	expect_text("_Atomic float f; void g(void) { f = 1.5f; }", "g", "store.f32", 1);
	expect_text("_Atomic float f; void g(void) { f = 1.5f; }", "g", "load.i32", 1);
	expect_text("_Atomic float f; void g(void) { f = 1.5f; }", "g", "seq_cst", 1);
	expect_text("_Atomic float f; float g(void) { return f; }", "g", "atomic.load.i32 [v1] seq_cst", 1);
	expect_text("_Atomic float f; float g(void) { return f; }", "g", "= load.f32", 1);
	expect_text("_Atomic float f; float g(void) { return f; }", "g", "volatile", 0);
}

/*
 * Checks the alignment of atomic types on every target.
 *
 * Expected values: [C17] 6.2.5p27 lets an atomic type differ from its type.
 * Every target but m68k aligns an atomic type of 1, 2, 4, 8 or 16 bytes to
 * its size, so _Atomic long long is 8-aligned on all of them (i386 included,
 * though its long long is 4-aligned) and _Atomic long and a pointer follow
 * the word size.  m68k keeps the alignment of the type, which is 2 for every
 * type above char (the System V practice, as the GCC m68k ABI does), so
 * struct { short; _Atomic int; } holds the int at offset 2 and is 6 bytes,
 * and struct { char; _Atomic long long; } holds the long long at offset 2 and
 * is 10 bytes.
 */
static void
test_atomic_align_targets(void)
{
	static const char *const wide[] = { "x86_64", "arm64", "riscv64", "ppc64" };
	static const char *const narrow[] = { "i386", "ppc32" };
	unsigned index;

	/* m68k: the alignment of the type: char 1, everything else 2. */
	expect_errors_on("m68k", "_Static_assert(_Alignof(_Atomic char) == 1 && _Alignof(_Atomic short) == 2 && _Alignof(_Atomic int) == 2, \"m68k small\");", 0);
	expect_errors_on("m68k", "_Static_assert(_Alignof(_Atomic long) == 2 && _Alignof(_Atomic long long) == 2 && _Alignof(_Atomic(char *)) == 2, \"m68k wide\");", 0);
	expect_errors_on("m68k", "_Static_assert(_Alignof(_Atomic double) == 2 && _Alignof(_Atomic float) == 2, \"m68k float\");", 0);
	expect_errors_on("m68k", "_Static_assert(sizeof(_Atomic long long) == 8 && sizeof(_Atomic int) == 4, \"m68k size\");", 0);
	expect_errors_on("m68k", "struct s { short s; _Atomic int a; }; _Static_assert(__builtin_offsetof(struct s, a) == 2 && sizeof(struct s) == 6, \"m68k int\");", 0);
	expect_errors_on("m68k", "struct s { char c; _Atomic long long a; }; _Static_assert(__builtin_offsetof(struct s, a) == 2 && sizeof(struct s) == 10, \"m68k long long\");", 0);
	expect_errors_on("m68k", "_Static_assert(_Alignof(_Atomic(struct { char c[4]; })) == 1 && _Alignof(_Atomic(struct { short s[2]; })) == 2, \"m68k struct\");", 0);

	/* The assertions can fail on m68k: the alignment is not the size. */
	expect_errors_on("m68k", "_Static_assert(_Alignof(_Atomic int) == 4, \"not the size\");", 1);

	/* The 64-bit targets: the size of the type, as before. */
	for (index = 0; index < sizeof(wide) / sizeof(wide[0]); index++) {
		expect_errors_on(wide[index], "_Static_assert(_Alignof(_Atomic char) == 1 && _Alignof(_Atomic short) == 2 && _Alignof(_Atomic int) == 4, \"small\");", 0);
		expect_errors_on(wide[index], "_Static_assert(_Alignof(_Atomic long) == 8 && _Alignof(_Atomic long long) == 8 && _Alignof(_Atomic(char *)) == 8, \"wide\");", 0);
		expect_errors_on(wide[index], "struct s { char c; _Atomic long long a; }; _Static_assert(__builtin_offsetof(struct s, a) == 8 && sizeof(struct s) == 16, \"layout\");", 0);
	}

	/* The 32-bit targets: long and a pointer are 4, long long 8 (even on i386, whose long long is 4-aligned). */
	for (index = 0; index < sizeof(narrow) / sizeof(narrow[0]); index++) {
		expect_errors_on(narrow[index], "_Static_assert(_Alignof(_Atomic char) == 1 && _Alignof(_Atomic short) == 2 && _Alignof(_Atomic int) == 4, \"small\");", 0);
		expect_errors_on(narrow[index], "_Static_assert(_Alignof(_Atomic long) == 4 && _Alignof(_Atomic long long) == 8 && _Alignof(_Atomic(char *)) == 4, \"wide\");", 0);
		expect_errors_on(narrow[index], "struct s { char c; _Atomic long long a; }; _Static_assert(__builtin_offsetof(struct s, a) == 8 && sizeof(struct s) == 16, \"layout\");", 0);
	}
}

/*
 * Checks the alignment of an atomic type made from a typedef that lowered it.
 *
 * Expected values: what GCC 14 (x86_64) and clang 19 (x86_64, arm64 and
 * riscv64) both print for the same declarations: _Atomic gives the type the
 * alignment of its size, a typedef of the atomic type itself has the
 * alignment it asks for, and the plain type stays as it is.  A 12-byte
 * structure keeps the lowered alignment, as in GCC.
 */
static void
test_atomic_align_typedef(void)
{
	static const char *const targets[] = { "x86_64", "arm64", "riscv64", "i386" };
	static const char *const types =
		"#define A(n) __attribute__((aligned(n)))\n"
		"typedef long long l4 A(4); typedef long long l1 A(1); typedef int i2 A(2); typedef int i16 A(16); typedef double d4 A(4);\n"
		"typedef struct { int a, b; } s1 A(1); typedef struct { int a[3]; } t2 A(2);\n"
		"typedef _Atomic l4 r4 A(4); typedef _Atomic l4 r2 A(2); typedef const l4 c4;\n";
	static const char *const conditions[] = {
		"_Alignof(_Atomic l4) == 8 && _Alignof(_Atomic(l4)) == 8 && _Alignof(_Atomic l1) == 8",
		"_Alignof(const _Atomic l4) == 8 && _Alignof(_Atomic c4) == 8 && sizeof(_Atomic l1) == 8",
		"_Alignof(_Atomic i2) == 4 && _Alignof(_Atomic i16) == 16 && _Alignof(_Atomic d4) == 8",
		"_Alignof(_Atomic s1) == 8 && _Alignof(_Atomic t2) == 2",
		"_Alignof(r4) == 4 && _Alignof(r2) == 2 && _Alignof(const r4) == 4",
		"_Alignof(l4) == 4 && _Alignof(c4) == 4 && _Alignof(l1) == 1 && _Alignof(s1) == 1",
		"__builtin_offsetof(struct { char c; _Atomic l4 v; }, v) == 8 && __builtin_offsetof(struct { char c; _Atomic l1 v[2]; }, v) == 8"
	};
	char source[1024];
	unsigned target;
	unsigned index;

	for (target = 0; target < sizeof(targets) / sizeof(targets[0]); target++) {
		for (index = 0; index < sizeof(conditions) / sizeof(conditions[0]); index++) {
			snprintf(source, sizeof(source), "%s_Static_assert(%s, \"\");\n", types, conditions[index]);
			expect_errors_on(targets[target], source, 0);
		}
	}

	/* m68k does not raise the alignment of an atomic type, so a lowered one stays. */
	snprintf(source, sizeof(source), "%s_Static_assert(_Alignof(_Atomic l1) == 1 && _Alignof(_Atomic l4) == 4, \"\");\n", types);
	expect_errors_on("m68k", source, 0);

	/* An operator on such an object is one instruction, and not a call. */
	expect_calls("typedef long long __attribute__((aligned(4))) l4; _Atomic l4 a; void f(void) { a += 1; }", "f", 0);
	expect_calls("typedef long long __attribute__((aligned(4))) l4; typedef _Atomic l4 __attribute__((aligned(4))) r4; r4 a; long long f(void) { return a; }", "f", 1);
}

/*
 * Checks the diagnostics of the atomic type specifier and qualifier.
 *
 * Expected values: C17 6.7.2.4p3 (the type name shall not be an array,
 * function, atomic or qualified type) and 6.7.3p3 (the qualifier is not
 * applied to an array or function type) are constraints, one diagnostic
 * each; in C99 _Atomic is no keyword.
 */
static void
test_atomic_type_errors(void)
{
	unsigned long found;

	/* The type names the specifier refuses. */
	expect_error("_Atomic(int[2]) x;", "_Atomic cannot name an array or a function type");
	expect_error("_Atomic(int(void)) f;", "_Atomic cannot name an array or a function type");
	expect_error("_Atomic(const int) y;", "_Atomic cannot name a qualified type");
	expect_error("_Atomic(volatile int) y;", "_Atomic cannot name a qualified type");
	expect_error("_Atomic(_Atomic int) z;", "_Atomic cannot name an atomic type");
	expect_error("typedef int A[2]; _Atomic(A) x;", "_Atomic cannot name an array or a function type");

	/* The qualifier is refused on the types of arrays and functions. */
	expect_error("typedef int A[2]; _Atomic A x;", "the _Atomic qualifier cannot apply to an array or a function type");
	expect_error("typedef void F(void); _Atomic F f;", "the _Atomic qualifier cannot apply to an array or a function type");

	/* A missing parenthesis or type name is reported. */
	found = count_c17_errors("_Atomic(int x;");
	CHECK(found > 0);
	expect_error("_Atomic() x;", "expected a type name after '_Atomic('");

	/* The atomic qualifier counts in the compatibility of two declarations (C17 6.7.3p10). */
	expect_errors("extern _Atomic int a; extern _Atomic int a;", 0);
	expect_errors("extern _Atomic int a; extern int a;", 1);
	expect_errors("void f(_Atomic int *p); void f(int *p);", 1);

	/* Declarations that are allowed. */
	expect_errors("_Atomic int a; _Atomic(int) b; _Atomic(int *) p; int *_Atomic q; const _Atomic int c = 1;", 0);
	expect_errors("_Atomic _Atomic int twice; _Atomic(int) _Atomic again;", 0);
	expect_errors("_Atomic int *_Atomic r; _Atomic(_Atomic(int) *) s;", 0);
	expect_errors("int *_Atomic pointers[3]; _Atomic int values[4];", 0);

	/* In C99 _Atomic is an identifier, so the declaration is a syntax error. */
	found = count_c99_errors("_Atomic int a;");
	CHECK(found > 0);
}

/*
 * Checks fe_type_atomic on the types the callers have diagnosed.
 *
 * Expected values: the other qualifiers stay, and an array, a function or an
 * atomic type is returned as it is (the contract of the function).
 */
static void
test_atomic_type_function(void)
{
	struct fe_test_unit unit;
	const struct fe_symbol *array;
	const struct fe_symbol *function;
	const struct fe_symbol *atomic;
	const struct fe_symbol *constant;
	const struct fe_type *type;
	struct zc_buf text;
	int status;

	/* Opens the declarations. */
	status = open_c17(&unit, "x86_64", "int arr[2]; void fn(void); _Atomic int a; const int c; volatile char v;", FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	array = fe_scope_lookup(&unit.ctx, "arr");
	function = fe_scope_lookup(&unit.ctx, "fn");
	atomic = fe_scope_lookup(&unit.ctx, "a");
	constant = fe_scope_lookup(&unit.ctx, "c");

	/* The types the function does not change. */
	type = fe_type_atomic(&unit.ctx, array->type);
	CHECK(type == array->type);
	type = fe_type_atomic(&unit.ctx, function->type);
	CHECK(type == function->type);
	type = fe_type_atomic(&unit.ctx, atomic->type);
	CHECK(type == atomic->type);

	/* The other qualifiers are kept. */
	type = fe_type_atomic(&unit.ctx, constant->type);
	zc_buf_init(&text);
	fe_type_print(type, &text);
	zc_buf_putc(&text, 0);
	CHECK_STR((const char *)text.data, "const _Atomic int");
	zc_buf_free(&text);

	/* The result differs from its operand only by the qualifier. */
	type = fe_type_atomic(&unit.ctx, unit.ctx.basic[FE_TY_INT]);
	CHECK(type != unit.ctx.basic[FE_TY_INT]);
	CHECK_U64(type->quals, FE_QUAL_ATOMIC);
	CHECK(type->unqualified == unit.ctx.basic[FE_TY_INT]);

	fe_test_close(&unit);
}

/*
 * Checks the code of the reads and writes of atomic objects.
 *
 * Expected values: an lvalue of atomic type is read by an atomic load
 * (C17 6.3.2.1p2) and assigned by an atomic store (6.5.16.1), both with the
 * sequentially consistent order that is the default (7.17.7.2, 7.17.7.1);
 * the width of the instruction is the size of the object.
 */
static void
test_atomic_lvalue_ir(void)
{
	/* A read and a write of an int. */
	expect_text("_Atomic int a; int f(void) { return a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a; }", "f", "seq_cst", 1);
	expect_text("_Atomic int a; void g(int v) { a = v; }", "g", "atomic.store.i32", 1);
	expect_text("_Atomic int a; void g(int v) { a = v; }", "g", "seq_cst", 1);

	/* The width follows the object. */
	expect_text("_Atomic char c; char f(void) { return c; }", "f", "atomic.load.i8", 1);
	expect_text("_Atomic short s; short f(void) { return s; }", "f", "atomic.load.i16", 1);
	expect_text("_Atomic long long l; long long f(void) { return l; }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic(int *) p; int *f(void) { return p; }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic _Bool b; _Bool f(void) { return b; }", "f", "atomic.load.i8", 1);

	/* The object reached through a pointer, a member and an array element is atomic too. */
	expect_text("int f(_Atomic int *p) { return *p; }", "f", "atomic.load.i32", 1);
	expect_text("void g(_Atomic int *p) { *p = 3; }", "g", "atomic.store.i32", 1);
	expect_text("struct s { int pad; _Atomic int x; } v; int f(struct s *p) { return p->x; }", "f", "atomic.load.i32", 1);
	expect_text("struct s { int pad; _Atomic int x; } v; void g(void) { v.x = 4; }", "g", "atomic.store.i32", 1);
	expect_text("_Atomic int a[4]; int f(int i) { return a[i]; }", "f", "atomic.load.i32", 1);

	/* The value of an assignment is the value written, not a second read. */
	expect_text("_Atomic int a; int g(int v) { return a = v; }", "g", "atomic.load", 0);

	/* The structure of 4 bytes is read into a temporary and copied from it, and the temporary is what a copy of the read value takes. */
	expect_copy_from_temporary("struct t { char c[4]; }; _Atomic struct t s; struct t v; void g(void) { v = s; }", "g");
	expect_copy_from_temporary("struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { v = s; }", "g");

	/* An object that is not atomic is read by a plain load. */
	expect_text("int b; int h(void) { return b; }", "h", "atomic.", 0);
	expect_text("int b; int h(void) { return b; }", "h", "= load.i32", 1);

	/* Each use of an atomic object is a read: two uses are two loads. */
	expect_text("_Atomic int a; int f(void) { return a + a; }", "f", "atomic.load.i32", 2);
}

/*
 * Checks the code of the compound assignments and the increments of atomic objects.
 *
 * Expected values: + - & | ^ ++ -- of an integer or pointer of a size of 1,
 * 2, 4 or 8 bytes are one atomic read-modify-write (C17 6.5.16.2p3 and its
 * footnote), with the pointer step scaled by the size of the pointee; the
 * value of the expression is the old value operated on again, and of a
 * postfix form the old value; every other operator is the loop of the
 * footnote: read relaxed, compute, compare-exchange, again on failure.
 */
static void
test_atomic_compound_ir(void)
{
	/* The operators an instruction has. */
	expect_text("_Atomic int a; int f(void) { return a += 2; }", "f", "atomic.rmw.add.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a -= 2; }", "f", "atomic.rmw.sub.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a &= 6; }", "f", "atomic.rmw.and.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a |= 4; }", "f", "atomic.rmw.or.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a ^= 1; }", "f", "atomic.rmw.xor.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a += 2; }", "f", "seq_cst", 1);
	expect_text("_Atomic int a; int f(void) { return a += 2; }", "f", "cmpxchg", 0);

	/* The increments are additions and subtractions of 1. */
	expect_text("_Atomic int a; int f(void) { return a++; }", "f", "atomic.rmw.add.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a--; }", "f", "atomic.rmw.sub.i32", 1);
	expect_text("_Atomic int a; int f(void) { return ++a; }", "f", "atomic.rmw.add.i32", 1);
	expect_text("_Atomic int a; int f(void) { return --a; }", "f", "atomic.rmw.sub.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a++; }", "f", "], 1 seq_cst", 1);

	/* The value of a postfix form is the old value, of the other forms the operated one. */
	expect_returns_result_of("_Atomic int a; int f(void) { return a++; }", "f", "atomic.rmw.add.i32");
	expect_returns_result_of("_Atomic int a; int f(void) { return a--; }", "f", "atomic.rmw.sub.i32");
	expect_returns_result_of("_Atomic int a; int f(void) { return ++a; }", "f", "= add.i32 ");
	expect_returns_result_of("_Atomic int a; int f(void) { return --a; }", "f", "= sub.i32 ");
	expect_returns_result_of("_Atomic int a; int f(void) { return a += 2; }", "f", "= add.i32 ");
	expect_returns_result_of("_Atomic int a; int f(void) { return a |= 4; }", "f", "= or.i32 ");

	/* The width follows the object. */
	expect_text("_Atomic char c; void f(void) { c += 1; }", "f", "atomic.rmw.add.i8", 1);
	expect_text("_Atomic short s; void f(void) { s -= 1; }", "f", "atomic.rmw.sub.i16", 1);
	expect_text("_Atomic long long l; void f(void) { l ^= 1; }", "f", "atomic.rmw.xor.i64", 1);

	/* The operators without an instruction are the loop. */
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "atomic.load.i32 [v1] relaxed", 1);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "seq_cst relaxed", 1);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "\nb1:", 1);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "atomic.rmw", 0);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "mul.i32", 1);
	expect_text("_Atomic int a; void f(void) { a /= 3; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; void f(void) { a %= 3; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; void f(void) { a <<= 3; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; void f(void) { a >>= 3; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; void f(void) { a += 2.5; }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; void f(void) { a += 2.5; }", "f", "atomic.rmw", 0);
	expect_text("_Atomic _Bool b; void f(void) { b++; }", "f", "cmpxchg.i8", 1);

	/* The temporary of the old value is written before the first round. */
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "store.i32", 1);

	/* The loop ends when the exchange succeeds and starts again when it fails. */
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "cbr v7, b2, b1", 1);
	expect_text("_Atomic int a; int f(void) { return a *= 3; }", "f", "br b1", 1);

	/* The loop's value is the value it stored, or the old one for a postfix form. */
	expect_returns_result_of("_Atomic double d; double f(void) { return d++; }", "f", "= load.f64 ");
	expect_returns_result_of("_Atomic double d; double f(void) { return ++d; }", "f", "= fadd.f64 ");
	expect_returns_result_of("_Atomic double d; double f(void) { return d--; }", "f", "= load.f64 ");
	expect_returns_result_of("_Atomic int a; int f(void) { return a *= 3; }", "f", "= mul.i32 ");

	/* A pointer moves by the size of what it points to. */
	expect_text("_Atomic(int *) p; int *f(void) { return p += 1; }", "f", "atomic.rmw.add.i64", 1);
	expect_text("_Atomic(int *) p; int *f(void) { return p += 1; }", "f", "], 4 seq_cst", 1);
	expect_text("_Atomic(int *) p; int *f(void) { return p += 1; }", "f", "= add.i64 v", 1);
	expect_text("_Atomic(int *) p; void f(void) { p += 2; }", "f", "], 8 seq_cst", 1);
	expect_text("_Atomic(int *) p; void f(void) { p--; }", "f", "atomic.rmw.sub.i64 [v1], 4 seq_cst", 1);
	expect_text("_Atomic(char *) p; void f(void) { p++; }", "f", "], 1 seq_cst", 1);
	expect_text("_Atomic(long *) p; void f(void) { p++; }", "f", "], 8 seq_cst", 1);
}

/*
 * Checks the compare-exchange loop of the floating atomics.
 *
 * Expected values: there is no atomic floating instruction, so the loop
 * (C17 6.5.16.2 footnote) reads and exchanges the integer of the same
 * width and reads the floating value back through a temporary.
 */
static void
test_atomic_float_compound_ir(void)
{
	/* A double: the integer of 8 bytes is read and exchanged, the value goes through memory as f64. */
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "atomic.load.i64 [v1] relaxed", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "cmpxchg.i64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "= load.f64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "fadd.f64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "store.f64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "atomic.rmw", 0);

	/* The first read goes to the old value's temporary, which is plain memory, and no access is marked volatile. */
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "store.i64", 1);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "volatile", 0);
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "seq_cst relaxed", 1);

	/* The other operators of the floating types. */
	expect_text("_Atomic double d; void f(void) { d *= 2.0; }", "f", "fmul.f64", 1);
	expect_text("_Atomic double d; void f(void) { d -= 2.0; }", "f", "fsub.f64", 1);
	expect_text("_Atomic double d; void f(void) { d /= 2.0; }", "f", "fdiv.f64", 1);

	/* The loop ends when the exchange succeeds. */
	expect_text("_Atomic double d; void f(void) { d += 1.0; }", "f", "cbr v9, b2, b1", 1);

	/* The increments of a float, with its 4 byte integer. */
	expect_text("_Atomic float f; void g(void) { f++; }", "g", "cmpxchg.i32", 1);
	expect_text("_Atomic float f; void g(void) { f++; }", "g", "fadd.f32", 1);
	expect_text("_Atomic float f; void g(void) { --f; }", "g", "fsub.f32", 1);
	expect_text("_Atomic float f; void g(void) { f++; }", "g", "atomic.rmw", 0);
}

/*
 * Checks the generic functions of the library the sizes without an instruction use.
 *
 * Expected values: an atomic object of a size other than 1, 2, 4 and 8 is
 * read, written and exchanged by __atomic_load(size, object, result, order),
 * __atomic_store(size, object, value, order) and
 * __atomic_compare_exchange(size, object, expected, desired, success,
 * failure), with the order 5 (seq_cst) of C17 7.17.3.
 */
static void
test_atomic_large_calls(void)
{
	const char *sixteen;
	const char *long_double;
	const char *three;
	struct ir_text result;
	int status;

	sixteen = "struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { v = s; }";
	long_double = "_Atomic long double l; long double g(void) { return l += 1.0L; }";
	three = "struct t { char c[3]; }; _Atomic struct t s; struct t v; void g(void) { v = s; }";

	/* The read of 16 bytes is one call into a temporary. */
	expect_text(sixteen, "g", "$__atomic_load(i64 16, i64 v", 1);
	expect_text(sixteen, "g", ", i32 5)", 1);
	expect_text(sixteen, "g", "volatile", 0);
	expect_calls(sixteen, "g", 1);
	expect_text(sixteen, "g", "atomic.load", 0);

	/* The write of 16 bytes. */
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { s = v; }", "g", "$__atomic_store(i64 16, i64 v", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { s = v; }", "g", "atomic.store", 0);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { s = v; }", "g", "call.void $__atomic_store(i64 16, i64 v1, i64 v2, i32 5)", 1);
	expect_calls("struct t { char c[16]; }; _Atomic struct t s; struct t v; void g(void) { s = v; }", "g", 1);

	/* The sizes in between are no better off. */
	expect_text(three, "g", "$__atomic_load(i64 3, i64 v", 1);

	/* A long double is read and written by the library, and the compound assignment is a loop around the exchange. */
	expect_text("_Atomic long double l; long double g(void) { return l; }", "g", "$__atomic_load(i64 16, i64 v", 1);
	expect_text("_Atomic long double l; void g(void) { l = 2.0L; }", "g", "$__atomic_store(i64 16, i64 v", 1);
	expect_text(long_double, "g", "$__atomic_load(i64 16, i64 v", 1);
	expect_text(long_double, "g", "$__atomic_compare_exchange(i64 16, i64 v", 1);
	expect_text(long_double, "g", ", i32 5, i32 0)", 1);
	expect_text(long_double, "g", "\nb1:", 1);
	expect_text(long_double, "g", "cbr v8, b2, b1", 1);
	expect_text(long_double, "g", "i64 v3, i32 5)", 1);
	expect_calls(long_double, "g", 2);
	expect_text(long_double, "g", "fadd.f80", 1);
	expect_text(long_double, "g", "cmpxchg", 0);
	expect_text(long_double, "g", "= zext.i32.i8", 1);
	expect_returns_result_of(long_double, "g", "= fadd.f80 ");

	/* The builtins on a size the hardware has no instruction for go to the library, with the order that was written (the compare-exchange keeps both orders after the reading of the orders). */
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 2); }", "f", "$__atomic_load(i64 16, i64 v", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 2); }", "f", ", i32 2)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 3); }", "f", ", i32 5)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { __zcc_atomic_store(&s, v, 3); }", "f", "call.void $__atomic_store(i64 16, i64 v", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { __zcc_atomic_store(&s, v, 3); }", "f", ", i32 3)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_exchange(&s, v, 5); }", "f", "$__atomic_exchange(i64 16, i64 v", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v, e; int f(void) { return __zcc_atomic_compare_exchange_strong(&s, &e, v, 4, 2); }", "f", "$__atomic_compare_exchange(i64 16, i64 v", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v, e; int f(void) { return __zcc_atomic_compare_exchange_strong(&s, &e, v, 4, 2); }", "f", ", i32 4, i32 2)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v, e; int f(void) { return __zcc_atomic_compare_exchange_weak(&s, &e, v, 0, 2); }", "f", ", i32 5, i32 5)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v, e; int f(void) { return __zcc_atomic_compare_exchange_strong(&s, &e, v, 4, 2); }", "f", "cmpxchg", 0);
	expect_text("struct t { char c[3]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", "$__atomic_load(i64 3, i64 v", 1);
	expect_text("_Atomic long double l; long double f(void) { return __zcc_atomic_load(&l, 5); }", "f", "$__atomic_load(i64 16, i64 v", 1);
	expect_text("_Atomic long double l; void f(long double v) { __zcc_atomic_store(&l, v, 5); }", "f", "$__atomic_store(i64 16, i64 v", 1);
	expect_text("_Atomic long double l; long double f(long double v) { return __zcc_atomic_exchange(&l, v, 5); }", "f", "$__atomic_exchange(i64 16, i64 v", 1);
	expect_text("_Atomic long double l; long double e; int f(long double v) { return __zcc_atomic_compare_exchange_strong(&l, &e, v, 5, 5); }", "f", "$__atomic_compare_exchange(i64 16, i64 v", 1);
	expect_calls("_Atomic long double l; long double e; int f(long double v) { return __zcc_atomic_compare_exchange_strong(&l, &e, v, 5, 5); }", "f", 1);
	expect_calls("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", 1);
	expect_calls("_Atomic int a; int f(void) { return __zcc_atomic_load(&a, 5) + __zcc_atomic_fetch_add(&a, 1, 5); }", "f", 0);

	/* The library functions are undefined symbols of the module. */
	status = compile_function(&result, long_double, "g");
	if (status == 0) {
		CHECK(ir_symbol_find(&result.unit.module, "__atomic_load") != IR_NONE);
		CHECK(ir_symbol_find(&result.unit.module, "__atomic_compare_exchange") != IR_NONE);
		close_function(&result);
	}
}

/*
 * Checks the refusal of a member access of an atomic structure or union.
 *
 * Expected values: C17 6.5.2.3p5 makes it undefined, the compiler gives one
 * diagnostic for each access; a member that is atomic by itself is fine.
 */
static void
test_atomic_member_access_error(void)
{
	/* The access through the object and through a pointer. */
	expect_error("_Atomic struct { int x; } s; void f(void) { s.x = 1; }", "accessing a member of an atomic structure or union");
	expect_error("_Atomic struct { int x; } s; int f(void) { return (&s)->x; }", "accessing a member of an atomic structure or union");
	expect_error("struct t { int x; }; _Atomic struct t s; int f(void) { return (&s)->x; }", "accessing a member of an atomic structure or union");
	expect_error("_Atomic union { int x; float y; } u; int f(void) { return u.x; }", "accessing a member of an atomic structure or union");

	/* The whole atomic structure can be copied. */
	expect_errors("struct t { int x; }; _Atomic struct t s; void f(struct t v) { s = v; }", 0);

	/* A compound assignment with a complex operand has no atomic form. */
	expect_error("_Atomic _Complex float z; void f(void) { z += 1.0f; }", "complex operand");
	expect_error("_Atomic double d; void f(_Complex double c) { d += c; }", "complex operand");
	expect_errors("_Atomic double d; void f(double c) { d += c; }", 0);

	/* A member that is itself atomic can be accessed. */
	expect_errors("struct t { _Atomic int x; } s; void f(void) { s.x = 1; }", 0);
	expect_errors("struct t { _Atomic int x; } s; int f(struct t *p) { return p->x; }", 0);
	expect_text("struct t { _Atomic int x; } s; void f(void) { s.x = 1; }", "f", "atomic.store.i32", 1);
}

/*
 * Checks that every place that reads or writes an atomic object as a value makes an atomic instruction or a library call, not a plain load or store.
 *
 * Expected values: each use of an lvalue of atomic type as a value is an
 * atomic read of the object (C17 6.3.2.1p2), each assignment to it an
 * atomic write (6.5.16.1), wherever the expression stands: the operands of
 * every operator, a call argument, the callee, a returned value, an
 * initializer, a condition, an arm of ?:, the right operand of a comma, a
 * switch, a subscript, a cast and the operands of an assignment.
 */
static void
test_atomic_use_sites(void)
{
	/* The operands of the operators. */
	expect_text("_Atomic int a; int f(void) { return -a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return ~a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return !a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a + 1; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a << 1; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a == 1; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; long f(void) { return (long)a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a && 1; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { return a || 1; }", "f", "atomic.load.i32", 1);

	/* A condition, a loop, a switch and a subscript. */
	expect_text("_Atomic int a; int f(void) { if (a) return 1; return 0; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { while (a) a = 0; return 0; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { for (; a < 3;) a = 3; return 0; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(void) { switch (a) { case 1: return 5; default: return 6; } }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int arr[4]; int f(void) { return arr[a]; }", "f", "atomic.load.i32", 1);

	/* The comma, the conditional operator and the call. */
	expect_text("_Atomic int a; int f(void) { return (0, a); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int f(int c) { return c ? a : 0; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int g(int); int f(void) { return g(a); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic(int (*)(void)) fp; int f(void) { return fp(); }", "f", "atomic.load.i64", 1);

	/* An initializer and the two sides of an assignment. */
	expect_text("_Atomic int a; int f(void) { int x = a; return x; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int b; void f(void) { b = a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; _Atomic int b; void f(void) { b = a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; _Atomic int b; void f(void) { b = a; }", "f", "atomic.store.i32", 1);
	expect_text("_Atomic int a; _Atomic int b; void f(void) { b += a; }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; _Atomic int b; void f(void) { b += a; }", "f", "atomic.rmw.add.i32", 1);
	expect_text("_Atomic int a; _Atomic int b; void f(void) { a = b = 3; }", "f", "atomic.store.i32", 2);

	/* A pointer that is atomic is read atomically, and what it points to plainly. */
	expect_text("_Atomic(int *) p; int f(void) { return *p; }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic(int *) p; int f(void) { return *p; }", "f", "= load.i32", 1);

	/* The complex atomic of 8 bytes is read as the integer of 8 bytes. */
	expect_text("_Atomic _Complex float z; _Complex float f(void) { return z + 1.0f; }", "f", "atomic.load.i64", 1);

	/* A structure of 16 bytes: returned, passed, copied, initialized from, chosen by ?: and written. */
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t f(void) { return s; }", "f", "$__atomic_load(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; void h(struct t); void f(void) { h(s); }", "f", "$__atomic_load(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; void f(void) { struct t u = s; (void)u; }", "f", "$__atomic_load(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; _Atomic struct t s2; struct t v; void f(int c) { v = c ? s : s2; }", "f", "$__atomic_load(i64 16", 2);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { s = v; }", "f", "$__atomic_store(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; _Atomic struct t s2; void f(void) { s = s2; }", "f", "$__atomic_store(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; _Atomic struct t s2; void f(void) { s = s2; }", "f", "$__atomic_load(i64 16", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = (0, s); }", "f", "$__atomic_load(i64 16", 1);

	/* A structure of a lock-free size: the same through the integer of its width. */
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t f(void) { return s; }", "f", "atomic.load.i32", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; void h(struct t); void f(void) { h(s); }", "f", "atomic.load.i32", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { s = v; }", "f", "atomic.store.i32", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { s = v; }", "f", "seq_cst", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(int c) { v = c ? s : s; }", "f", "atomic.load.i32", 2);

	/* A local of atomic type stays in memory, where the instructions find it, and one that is not atomic can live in a register. */
	expect_text("int f(void) { _Atomic int x = 1; return x; }", "f", " taken", 1);
	expect_text("int f(void) { int x = 1; return x; }", "f", " taken", 0);

	/* The parameter of an atomic type lives in memory and is read atomically. */
	expect_text("int f(_Atomic int x) { return x; }", "f", "atomic.load.i32", 1);
	expect_text("int f(void) { _Atomic int x = 1; return x; }", "f", "atomic.load.i32", 1);
}

/*
 * Checks the results of atomic operations in the interpreter, on the three targets.
 *
 * Expected values are worked out by hand from the C rules.
 */
static void
test_atomic_run(void)
{
	/* 5 + 3 = 8, * 2 = 16, - 1 = 15. */
	expect_run_everywhere("int main(void) { _Atomic int a = 5; a += 3; a *= 2; a--; return a; }", 15);

	/* 1.5 + 2.0 = 3.5, times 2 = 7. */
	expect_run_everywhere("int main(void) { _Atomic double d = 1.5; d += 2.0; return (int)(d * 2); }", 7);

	/* The values of the four forms: 10 then 11 (post), 12 (pre), 12 then 11 (post), 10 (pre); the object ends at 10. */
	expect_run_everywhere("int main(void) { _Atomic int a = 10; int x = a++; int y = ++a; int z = a--; int w = --a; return x + y + z + w + (a == 10 ? 100 : 0); }", 144);

	/* 6 & 3 = 2; 2 | 8 = 10; 10 ^ 1 = 11; the values are the new ones: 2 + 10 + 11 = 23, times 3 plus 11 is 80. */
	expect_run_everywhere("int main(void) { _Atomic int a = 6; int r = (a &= 3); r += (a |= 8); r += (a ^= 1); return r * 3 + a; }", 80);

	/* 127 + 1 wraps to -128 in a signed char; 250 + 10 = 260 wraps to 4. */
	expect_run_everywhere("int main(void) { _Atomic signed char c = 127; c++; return c < 0; }", 1);
	expect_run_everywhere("int main(void) { _Atomic unsigned char u = 250; u += 10; return u; }", 4);

	/* 1 << 4 = 16, >> 1 = 8; 17 / 3 = 5, % 4 = 1; 5 - 7 wraps to 4294967294. */
	expect_run_everywhere("int main(void) { _Atomic unsigned x = 1; x <<= 4; x >>= 1; return x; }", 8);
	expect_run_everywhere("int main(void) { _Atomic int a = 17; a /= 3; a %= 4; return a; }", 1);
	expect_run_everywhere("int main(void) { _Atomic unsigned u = 5; u -= 7; return u == 4294967294u; }", 1);

	/* The pointer moves by elements: arr + 2 holds 30, then one back holds 20. */
	expect_run_everywhere("int main(void) { int arr[4] = {10, 20, 30, 40}; _Atomic(int *) p = arr; p += 2; int v = *p; p--; return v + *p; }", 50);

	/* 10 * 2.5 = 25, - 1 = 24, / 4 = 6; float 1.5 + 1 + 1 = 3.5, times 2 = 7. */
	expect_run_everywhere("int main(void) { _Atomic double d = 10.0; d *= 2.5; d -= 1.0; d /= 4.0; return (int)d; }", 6);
	expect_run_everywhere("int main(void) { _Atomic float f = 1.5f; f++; ++f; return (int)(f * 2); }", 7);

	/* The postfix forms of a floating object give the old value: 1.5 -> r = 1.5 (15), d = 2.5 (2); and the prefix of 1.5 is 2.5. */
	expect_run_everywhere("int main(void) { _Atomic double d = 1.5; double r = d++; return (int)(r * 10) + (int)d; }", 17);
	expect_run_everywhere("int main(void) { _Atomic double d = 1.5; double r = ++d; return (int)(r * 10) + (int)d; }", 27);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 0; _Bool r = b++; return r * 10 + b; }", 1);

	/* An integer object with a floating operand: 5 + 2.5 = 7.5 becomes 7. */
	expect_run_everywhere("int main(void) { _Atomic int a = 5; a += 2.5; return a; }", 7);

	/* A _Bool becomes 1 for any nonzero result, and the steps of 0 and 1. */
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 0; b += 5; return b; }", 1);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 0; b++; int r = b; b--; return r * 10 + b; }", 10);

	/* The value of an assignment to an atomic object: the scalar written, and the structure written. */
	expect_run_everywhere("_Atomic int a; int main(void) { int r = (a = 7); return r + a; }", 14);
	expect_run_everywhere("struct p { char c[4]; }; int main(void) { _Atomic struct p s; struct p u = {{7, 8, 9, 10}}; struct p t; t = (s = u); return t.c[1] + t.c[3]; }", 18);

	/* A shift by a count of another type, and a _Bool stepped from 1 and from 0 downwards (1 + 1 is true, 1 - 1 is false, 0 - 1 is true). */
	expect_run_everywhere("int main(void) { _Atomic long long x = 1; int n = 40; x <<= n; return (int)(x >> 38); }", 4);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 1; b++; return b; }", 1);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 1; b--; return b; }", 0);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 0; b--; return b; }", 1);

	/* A structure of 4 bytes is copied in and out by one integer access. */
	expect_run_everywhere("struct p { char c[4]; }; int main(void) { _Atomic struct p s = {{1, 2, 3, 4}}; struct p t; struct p u = {{7, 8, 9, 10}}; t = s; s = u; struct p w; w = s; return t.c[0] + t.c[3] + w.c[1]; }", 13);

	/* An element of an array, a member and a member reached through a pointer. */
	expect_run_everywhere("int main(void) { _Atomic int arr[3]; arr[1] = 5; arr[1] += 4; return arr[1]; }", 9);
	expect_run_everywhere("struct s { int pad; _Atomic int x; }; int main(void) { struct s v; v.x = 3; v.x *= 4; struct s *p = &v; p->x += 1; return p->x; }", 13);

	/* An atomic object as a condition and as an operand: the loop runs 3 times, then a is -1. */
	expect_run_everywhere("int main(void) { _Atomic int a = 3; int n = 0; while (a-- > 0) n++; return n * 10 + (a == -1); }", 31);
	expect_run_everywhere("int main(void) { _Atomic int a = 4; return a ? a + 1 : 100; }", 5);

	/* Through a pointer to the object. */
	expect_run_everywhere("int main(void) { _Atomic int a = 1; _Atomic int *p = &a; *p += 4; return a; }", 5);

	/* An atomic structure returned by value, an atomic with static storage, and an atomic loop counter: 7; 7 + 1 = 8; 2.5 * 2 = 5; 0 + 1 + 2 + 3 + 4 = 10. */
	expect_run_everywhere("struct p { char c[4]; }; _Atomic struct p g = {{5, 6, 7, 8}}; struct p get(void) { return g; } int main(void) { struct p t = get(); return t.c[2]; }", 7);
	expect_run_everywhere("static _Atomic int g = 7; int main(void) { g += 1; return g; }", 8);
	expect_run_everywhere("_Atomic double gd = 2.5; int main(void) { gd *= 2; return (int)gd; }", 5);
	expect_run_everywhere("int main(void) { int n = 0; for (_Atomic int i = 0; i < 5; i++) n += i; return n; }", 10);

	/* The type of an atomic lvalue in a generic selection is the type without the qualifier (C17 6.5.1.1p2), and sizeof is the size of the object. */
	expect_run_everywhere("int main(void) { _Atomic int a = 1; return _Generic(a, int: 1, default: 2) * 10 + (int)sizeof(a); }", 14);

	/* A 64 bit integer: 1 << 40, then right by 38 is 4. */
	expect_run_everywhere("int main(void) { _Atomic long long x = 1; x <<= 40; return (int)(x >> 38); }", 4);

	/* The builtins: 5 + 3 = 8, * 2 = 16, - 1 = 15; the exchange of 15 for 20 succeeds, so the result is 1 and the object 20: 1 * 100 + 20. */
	expect_run_everywhere("int main(void) { _Atomic int a = 5; a += 3; a *= 2; a--; int e = 15; int r = __zcc_atomic_compare_exchange_strong(&a, &e, 20, 5, 5); return r * 100 + a; }", 120);
	expect_run_everywhere("int main(void) { _Atomic int a = 5; a += 3; a *= 2; a--; int e = 15; int r = __zcc_atomic_compare_exchange_weak(&a, &e, 20, 5, 0); return r * 100 + a; }", 120);

	/* The same object holds 20, and 7 is expected: the exchange fails, the result is 0, the expected value becomes 20, the object stays 20: 0 * 100 + 20 + 40. */
	expect_run_everywhere("int main(void) { _Atomic int a = 20; int e = 7; int r = __zcc_atomic_compare_exchange_strong(&a, &e, 99, 5, 5); return r * 100 + e + (a == 20 ? 40 : 0); }", 60);

	/* An order that is a variable, and one that is computed once: the exchange of 1 for 2 with orders 2 and 0 gives 1 * 100 + 2; the load with n++ reads 6 and n is 1: 6 * 10 + 1. */
	expect_run_everywhere("int main(void) { _Atomic int a = 1; int e = 1; int s = 2; int t = 0; int r = __zcc_atomic_compare_exchange_strong(&a, &e, 2, s, t); return r * 100 + a; }", 102);
	expect_run_everywhere("int main(void) { _Atomic int a = 6; int o = 0; int v = __zcc_atomic_load(&a, o++); return v * 10 + o; }", 61);

	/* Store 9, exchange for 4 gives 9, load gives 4: 9 * 10 + 4. */
	expect_run_everywhere("int main(void) { _Atomic int a = 3; __zcc_atomic_store(&a, 9, 5); int old = __zcc_atomic_exchange(&a, 4, 5); return old * 10 + __zcc_atomic_load(&a, 5); }", 94);

	/* The fetch operations return the old value: 12 (a = 17), 17 (a = 15), 15 (a = 15 & 6 = 6), 6 (a = 6 | 9 = 15), 15 (a = 15 ^ 5 = 10); 12 + 17 + 15 + 6 + 15 = 65, plus 10. */
	expect_run_everywhere("int main(void) { _Atomic int a = 12; int s = 0; s += __zcc_atomic_fetch_add(&a, 5, 5); s += __zcc_atomic_fetch_sub(&a, 2, 5); s += __zcc_atomic_fetch_and(&a, 6, 5); s += __zcc_atomic_fetch_or(&a, 9, 5); s += __zcc_atomic_fetch_xor(&a, 5, 5); return s + a; }", 75);

	/* A pointer moves by elements: the old values are arr (10) and arr + 2 (30), and p ends at arr + 1 (20). */
	expect_run_everywhere("int main(void) { int arr[4] = {10, 20, 30, 40}; _Atomic(int *) p = arr; int *old = __zcc_atomic_fetch_add(&p, 2, 5); int *older = __zcc_atomic_fetch_sub(&p, 1, 5); return *old + *older + *p; }", 60);

	/* A floating object: store 2.5, exchange for 4.0 gives 2.5, load gives 4: 25 + 4; the exchange of 4.0 for 8.0 succeeds: 1 * 10 + 8; a float of 1.5 against 2.0 fails, so e becomes 1.5 and f stays: 0 * 100 + 1 * 10 + 1. */
	expect_run_everywhere("int main(void) { _Atomic double d = 1.5; __zcc_atomic_store(&d, 2.5, 5); double o = __zcc_atomic_exchange(&d, 4.0, 5); return (int)(o * 10) + (int)__zcc_atomic_load(&d, 5); }", 29);
	expect_run_everywhere("int main(void) { _Atomic double d = 4.0; double e = 4.0; int r = __zcc_atomic_compare_exchange_strong(&d, &e, 8.0, 5, 5); return r * 10 + (int)d; }", 18);
	expect_run_everywhere("int main(void) { _Atomic float f = 1.5f; float e = 2.0f; int r = __zcc_atomic_compare_exchange_strong(&f, &e, 8.0f, 5, 5); return r * 100 + (int)e * 10 + (int)f; }", 11);

	/* A narrow unsigned object: 3 - 5 wraps to 254 and the old value is 3: 1 * 10 + 3. */
	expect_run_everywhere("int main(void) { _Atomic unsigned char c = 3; unsigned char o = __zcc_atomic_fetch_sub(&c, 5, 5); return (c == 254) * 10 + o; }", 13);

	/* A 64 bit object: 1 | 1 << 40 is shifted right by 38 to 4. */
	expect_run_everywhere("int main(void) { _Atomic long long x = 1; __zcc_atomic_fetch_or(&x, 1LL << 40, 5); return (int)(x >> 38); }", 4);

	/* A structure of 4 bytes, exchanged and loaded: the old one gives 1 and 4, the new one 6 and 7. */
	expect_run_everywhere("struct p { char c[4]; }; int main(void) { _Atomic struct p s = {{1, 2, 3, 4}}; struct p n = {{5, 6, 7, 8}}; struct p o = __zcc_atomic_exchange(&s, n, 5); struct p now = __zcc_atomic_load(&s, 5); return o.c[0] + o.c[3] + now.c[1] + now.c[2]; }", 18);

	/* An object that is not atomic: 5 + 2 = 7. A _Bool: the exchange of 0 for 1 gives 0: 0 * 10 + 1. */
	expect_run_everywhere("int main(void) { int x = 5; __zcc_atomic_fetch_add(&x, 2, 5); return x; }", 7);
	expect_run_everywhere("int main(void) { _Atomic _Bool b = 0; _Bool o = __zcc_atomic_exchange(&b, 1, 5); return o * 10 + b; }", 1);

	/* The value is converted to the type of the object: 3 becomes 3.0; 300 becomes 300 - 256 = 44 in a char. */
	expect_run_everywhere("int main(void) { _Atomic double d = 0.5; __zcc_atomic_store(&d, 3, 5); return (int)d; }", 3);
	expect_run_everywhere("int main(void) { _Atomic unsigned char c = 0; __zcc_atomic_store(&c, 300, 5); return c; }", 44);

	/* A structure that is a member of another one, with an offset: 5 + 8. */
	expect_run_everywhere("struct u { char c[4]; }; struct t { int pad; struct u u; }; int main(void) { struct t v = {1, {{5, 6, 7, 8}}}; _Atomic struct u s; __zcc_atomic_store(&s, v.u, 5); struct u r = __zcc_atomic_load(&s, 5); return r.c[0] + r.c[3]; }", 13);

	/* The value is converted to the width of the object: -1 added to a long 10 is 9, compared as a 64 bit number; an int 8 for a double 4.0 object. */
	expect_run_everywhere("int main(void) { _Atomic long x = 10; __zcc_atomic_fetch_add(&x, -1, 5); return x == 9; }", 1);
	expect_run_everywhere("int main(void) { _Atomic double d = 4.0; double e = 4.0; int r = __zcc_atomic_compare_exchange_strong(&d, &e, 8, 5, 5); return r * 10 + (int)d; }", 18);

	/* Code after a return does not run, and the builtins in it are still translated. */
	expect_run_everywhere("int main(void) { _Atomic int a = 1; return a; __zcc_atomic_store(&a, 5, 5); __zcc_atomic_thread_fence(5); }", 1);

	/* The query: 8 bytes are lock free (1), 3 are not (0): 1 * 10 + 0. The fences change nothing: the object is 1. */
	expect_run_everywhere("int main(void) { return __zcc_atomic_is_lock_free(8) * 10 + __zcc_atomic_is_lock_free(3); }", 10);
	expect_run_everywhere("int main(void) { _Atomic int a = 1; __zcc_atomic_thread_fence(5); __zcc_atomic_signal_fence(2); return a; }", 1);
}

/*
 * Parses source as C17 for a target with the CPU features of a module and counts the errors it reports.
 */
static unsigned long
count_errors_with_features(
	const char *target,
	unsigned features,
	const char *source)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Opens the unit and gives its module the features the options would. */
	status = open_c17(&unit, target, source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return 999;

	unit.module.features = features;

	/* Parses and types the whole unit. */
	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Checks the lock-free query on one target with one set of CPU features.
 *
 * sizes are the arguments 1, 2, 4, 8, 3 and 16, expected their answers.
 */
static void
expect_lock_free_sizes(
	const char *target,
	unsigned features,
	const int *expected)
{
	static const int sizes[6] = { 1, 2, 4, 8, 3, 16 };
	char source[128];
	unsigned long found;
	size_t index;

	/* One assertion per size: the answer is a constant that 7.17.5.2 makes 1 for lock-free and 0 otherwise. */
	for (index = 0; index < 6; index++) {
		sprintf(source, "_Static_assert(__zcc_atomic_is_lock_free(%d) == %d, \"size\");", sizes[index], expected[index]);
		found = count_errors_with_features(target, features, source);
		CHECK_U64(found, 0);
		if (found != 0)
			printf("%s features %u: size %d is not %d\n", target, features, sizes[index], expected[index]);
	}
}

/*
 * Checks the lock-free query of every target and CPU level.
 *
 * Expected values: an object of 1, 2, 4 or 8 bytes is lock-free when it is
 * no wider than the CPU's own atomic instructions reach, and the other
 * sizes never are.  The widths: x86_64, arm64, riscv64 and ppc64 8 bytes
 * ([ELFV2] ldarx and stdcx.: [PEM64] 8); an i386 386 none (CMPXCHG and XADD
 * are from the 486), a 486 4 bytes (CMPXCHG8B is from the 586), a 586 8
 * bytes ([SDM2]); ppc32 4 bytes (lwarx and stwcx.: [PEM32] 8); m68k 4 bytes
 * ([M68KPRM] CAS).
 */
static void
test_atomic_lock_free_targets(void)
{
	static const int wide[6] = { 1, 1, 1, 1, 0, 0 };
	static const int none[6] = { 0, 0, 0, 0, 0, 0 };
	static const int word[6] = { 1, 1, 1, 0, 0, 0 };

	/* The 8-byte targets answer as before. */
	expect_lock_free_sizes("x86_64", 0, wide);
	expect_lock_free_sizes("arm64", 0, wide);
	expect_lock_free_sizes("riscv64", 0, wide);
	expect_lock_free_sizes("ppc64", ZC_FEAT_PPC_FSQRT, wide);

	/* The i386 levels. */
	expect_lock_free_sizes("i386", 0, none);
	expect_lock_free_sizes("i386", ZC_FEAT_SOFT_FLOAT, none);
	expect_lock_free_sizes("i386", ZC_FEAT_X86_486, word);
	expect_lock_free_sizes("i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586, wide);
	expect_lock_free_sizes("i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586 | ZC_FEAT_X86_686, wide);

	/* The 4-byte targets. */
	expect_lock_free_sizes("ppc32", 0, word);
	expect_lock_free_sizes("m68k", ZC_FEAT_M68K_881, word);
	expect_lock_free_sizes("m68k", ZC_FEAT_M68K_040, word);

	/* The answer is a constant of the module's features: a size computed from sizeof follows the same rule. */
	CHECK_U64(count_errors_with_features("i386", 0, "_Static_assert(__zcc_atomic_is_lock_free(sizeof(int)) == 0, \"int\");"), 0);
	CHECK_U64(count_errors_with_features("i386", ZC_FEAT_X86_486, "_Static_assert(__zcc_atomic_is_lock_free(sizeof(int)) == 1, \"int\");"), 0);
	CHECK_U64(count_errors_with_features("ppc32", 0, "_Static_assert(__zcc_atomic_is_lock_free(sizeof(long long)) == 0, \"ll\");"), 0);
	CHECK_U64(count_errors_with_features("ppc64", 0, "_Static_assert(__zcc_atomic_is_lock_free(sizeof(long long)) == 1, \"ll\");"), 0);
}

/*
 * Checks the typing of the builtins.
 *
 * Expected values: [C17] 7.17.7 gives the types: a load, an exchange and a
 * fetch operation have the type of the object without qualifiers, a
 * compare-exchange is _Bool, a store and a fence are void; 7.17.5.2 makes
 * the lock-free query a constant that is 1 for the sizes of the integers
 * (1, 2, 4 and 8) and 0 for the rest of the sizes of the three targets.
 */
static void
test_atomic_builtins_sema(void)
{
	const char *declarations;
	unsigned long found;

	declarations = "_Atomic int a; int e; int plain; _Atomic double d; _Atomic(int *) p; _Atomic _Bool b; const volatile int cv; struct s { int x; } st; _Atomic(struct s) as; _Atomic(long double) ld;";

	/* The types of the results, by object type. */
	expect_expression_type(declarations, "__zcc_atomic_load(&a, 0)", "int");
	expect_expression_type(declarations, "__zcc_atomic_load(&plain, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_load(&cv, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_load(&d, 5)", "double");
	expect_expression_type(declarations, "__zcc_atomic_load(&p, 5)", "int *");
	expect_expression_type(declarations, "__zcc_atomic_load(&b, 5)", "_Bool");
	expect_expression_type(declarations, "__zcc_atomic_load(&as, 5)", "struct s");
	expect_expression_type(declarations, "__zcc_atomic_load(&ld, 5)", "long double");
	expect_expression_type(declarations, "__zcc_atomic_exchange(&a, 1, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_exchange(&d, 1, 5)", "double");
	expect_expression_type(declarations, "__zcc_atomic_exchange(&p, 0, 5)", "int *");
	expect_expression_type(declarations, "__zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5)", "_Bool");
	expect_expression_type(declarations, "__zcc_atomic_compare_exchange_weak(&a, &e, 1, 5, 0)", "_Bool");
	expect_expression_type(declarations, "__zcc_atomic_fetch_add(&a, 1, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_fetch_sub(&p, 1, 5)", "int *");
	expect_expression_type(declarations, "__zcc_atomic_fetch_and(&a, 1, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_fetch_or(&a, 1, 5)", "int");
	expect_expression_type(declarations, "__zcc_atomic_fetch_xor(&a, 1, 5)", "int");

	/* The size query is a constant: 1 for 1, 2, 4 and 8 bytes, 0 for the other sizes and for what is wider. */
	expect_errors("_Static_assert(__zcc_atomic_is_lock_free(8) == 1, \"8\"); _Static_assert(__zcc_atomic_is_lock_free(1) == 1, \"1\");", 0);
	expect_errors("_Static_assert(__zcc_atomic_is_lock_free(2) == 1, \"2\"); _Static_assert(__zcc_atomic_is_lock_free(4) == 1, \"4\");", 0);
	expect_errors("_Static_assert(__zcc_atomic_is_lock_free(3) == 0, \"3\"); _Static_assert(__zcc_atomic_is_lock_free(16) == 0, \"16\");", 0);
	expect_errors("_Static_assert(__zcc_atomic_is_lock_free(0) == 0, \"0\"); _Static_assert(__zcc_atomic_is_lock_free(7) == 0, \"7\");", 0);
	expect_errors("_Static_assert(__zcc_atomic_is_lock_free(sizeof(int)) == 1, \"int\"); _Static_assert(__zcc_atomic_is_lock_free(sizeof(long double)) == 0, \"ld\");", 0);
	expect_expression_type("", "__zcc_atomic_is_lock_free(8)", "int");
	expect_errors("int t[__zcc_atomic_is_lock_free(4) + 1];", 0);

	/* The operations that are valid. */
	expect_errors("_Atomic int a; int e; void f(void) { __zcc_atomic_store(&a, 3, 5); __zcc_atomic_thread_fence(5); __zcc_atomic_signal_fence(2); }", 0);
	expect_errors("_Atomic int a; void f(int order) { __zcc_atomic_load(&a, order); __zcc_atomic_thread_fence(order); }", 0);
	expect_errors("_Atomic(int *) p; void f(void) { __zcc_atomic_store(&p, 0, 5); __zcc_atomic_store(&p, &p, 5); }", 1);
	expect_errors("struct s { int x; }; _Atomic(struct s) as; struct s v; void f(void) { __zcc_atomic_store(&as, v, 5); }", 0);
	expect_errors("int arr[2]; void f(void) { __zcc_atomic_load(arr, 5); }", 0);

	/* The number of arguments. */
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_load(&a); }", 1);
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_load(&a, 0, 0); }", 1);
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_store(&a, 0); }", 1);
	expect_errors("_Atomic int a; int e; void f(void) { __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5); }", 1);
	expect_errors("void f(void) { __zcc_atomic_thread_fence(); }", 1);
	expect_errors("void f(void) { __zcc_atomic_is_lock_free(1, 2); }", 1);

	/* The first argument is a pointer to a complete object. */
	expect_errors("int x; void f(void) { __zcc_atomic_load(x, 5); }", 1);
	expect_errors("void *v; void f(void) { __zcc_atomic_load(v, 5); }", 1);
	expect_errors("int fn(void); void f(void) { __zcc_atomic_load(fn, 5); }", 1);
	expect_errors("int arr[2]; void f(void) { __zcc_atomic_load(&arr, 5); }", 1);
	expect_errors("struct incomplete *q; void f(void) { __zcc_atomic_load(q, 5); }", 1);
	expect_errors("double dd; void f(void) { __zcc_atomic_fetch_add(dd, 1, 5); }", 1);

	/* The value has to fit the object. */
	expect_errors("_Atomic int a; struct s { int x; } v; void f(void) { __zcc_atomic_store(&a, v, 5); }", 1);
	expect_errors("_Atomic int a; int *q; void f(void) { __zcc_atomic_store(&a, q, 5); }", 1);
	expect_errors("_Atomic(int *) p; void f(void) { __zcc_atomic_store(&p, 1, 5); }", 1);
	expect_errors("struct s { int x; }; struct t { int y; }; _Atomic(struct s) as; struct t v; void f(void) { __zcc_atomic_store(&as, v, 5); }", 1);
	expect_errors("_Atomic double d; void f(void) { __zcc_atomic_store(&d, 1, 5); __zcc_atomic_store(&d, 1.5f, 5); }", 0);

	/* The expected value is a pointer to an object of the type of the object. */
	expect_errors("_Atomic int a; long e; void f(void) { __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", 1);
	expect_errors("_Atomic int a; int e; void f(void) { __zcc_atomic_compare_exchange_strong(&a, e, 1, 5, 5); }", 1);
	expect_errors("_Atomic int a; const int e = 0; void f(void) { __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", 0);

	/* The orders are integers. */
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_load(&a, 1.5); }", 1);
	expect_errors("_Atomic int a; int e; void f(void) { __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 2.0); }", 1);
	expect_errors("void f(void) { __zcc_atomic_thread_fence(1.0); }", 1);
	expect_errors("void f(void) { __zcc_atomic_is_lock_free(1.0); }", 1);
	expect_errors("void f(unsigned n) { __zcc_atomic_is_lock_free(n); }", 1);

	/* The fetch operations: an integer, or a pointer for add and subtract; not _Bool, not a floating number. */
	expect_errors("_Atomic double d; void f(void) { __zcc_atomic_fetch_add(&d, 1, 5); }", 1);
	expect_errors("_Atomic _Bool b; void f(void) { __zcc_atomic_fetch_or(&b, 1, 5); }", 1);
	expect_errors("_Atomic(int *) p; void f(void) { __zcc_atomic_fetch_and(&p, 1, 5); }", 1);
	expect_errors("_Atomic(int *) p; void f(void) { __zcc_atomic_fetch_xor(&p, 1, 5); }", 1);
	expect_errors("_Atomic(void *) p; void f(void) { __zcc_atomic_fetch_add(&p, 1, 5); }", 1);
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_fetch_add(&a, 1.5, 5); }", 1);
	expect_errors("_Atomic(int *) p; void f(void) { __zcc_atomic_fetch_add(&p, 1.5, 5); }", 1);
	expect_errors("_Atomic(long double) ld; void f(void) { __zcc_atomic_fetch_add(&ld, 1, 5); }", 1);
	expect_errors("_Atomic char c; _Atomic long l; _Atomic unsigned short u; void f(void) { __zcc_atomic_fetch_add(&c, 1, 5); __zcc_atomic_fetch_sub(&l, 2, 5); __zcc_atomic_fetch_or(&u, 3, 5); }", 0);

	/* A pointer object takes a pointer to void, and a pointer to void object takes any pointer, but a pointer to another type is refused. */
	expect_errors("_Atomic(int *) p; void *v; void f(void) { __zcc_atomic_store(&p, v, 5); }", 0);
	expect_errors("_Atomic(void *) q; int *ip; void f(void) { __zcc_atomic_store(&q, ip, 5); }", 0);
	expect_errors("_Atomic(int *) p; long *lp; void f(void) { __zcc_atomic_store(&p, lp, 5); }", 1);

	/* The result of a builtin is a value, not an lvalue. */
	expect_errors("_Atomic int a; void f(void) { int *q = &__zcc_atomic_load(&a, 5); }", 1);
	expect_errors("_Atomic int a; void f(void) { int *q = &__zcc_atomic_fetch_add(&a, 1, 5); }", 1);
	expect_errors("_Atomic int a; int e; void f(void) { int *q = &__zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", 1);
	expect_errors("_Atomic int a; void f(void) { int *q = &__zcc_atomic_is_lock_free(4); }", 1);
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_load(&a, 5) = 3; }", 1);
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_fetch_or(&a, 1, 5)++; }", 1);

	/* The compare-exchange checks its value too. */
	expect_errors("_Atomic int a; int e; struct s { int x; } v; void f(void) { __zcc_atomic_compare_exchange_strong(&a, &e, v, 5, 5); }", 1);

	/* A mistake leaves an operand that causes no more diagnostics, wherever the builtin stands. */
	{
		static const char *const bad_calls[] = {
			"__zcc_atomic_load(&a)", "__zcc_atomic_load(x, 5)", "__zcc_atomic_load(&a, 1.5)", "__zcc_atomic_load(v, 5)",
			"__zcc_atomic_load(&arr, 5)", "__zcc_atomic_load(fn, 5)", "__zcc_atomic_load(q, 5)",
			"__zcc_atomic_store(&a, st, 5)", "__zcc_atomic_store(&a, 1, 1.5)", "__zcc_atomic_store(&p, 1, 5)",
			"__zcc_atomic_exchange(&a, st, 5)", "__zcc_atomic_exchange(&a, 1, 1.5)",
			"__zcc_atomic_compare_exchange_strong(&a, &le, 1, 5, 5)", "__zcc_atomic_compare_exchange_strong(&a, x, 1, 5, 5)",
			"__zcc_atomic_compare_exchange_strong(&a, &e, st, 5, 5)", "__zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 1.5)",
			"__zcc_atomic_fetch_add(&d, 1, 5)", "__zcc_atomic_fetch_add(&a, 1.5, 5)", "__zcc_atomic_fetch_add(&a, 1, 1.5)",
			"__zcc_atomic_fetch_and(&p, 1, 5)", "__zcc_atomic_fetch_add(&vp, 1, 5)", "__zcc_atomic_fetch_add(&p, 1.5, 5)",
			"__zcc_atomic_fetch_or(&b, 1, 5)", "__zcc_atomic_is_lock_free(1.0)", "__zcc_atomic_is_lock_free(n)"
		};
		char source[1024];
		unsigned index;
		int length;

		/* Each bad call is the operand of an addition, and gives exactly one diagnostic. */
		for (index = 0;
		     index < sizeof(bad_calls) / sizeof(bad_calls[0]);
		     index++) {
			length = snprintf(source, sizeof(source), "_Atomic int a; int e; long le; int x; void *v; int arr[2]; int fn(void); struct incomplete *q; struct s { int x; } st; _Atomic(int *) p; _Atomic(void *) vp; _Atomic double d; _Atomic _Bool b; unsigned n; int g(void) { return 1 + %s; }", bad_calls[index]);
			CHECK(length > 0 && (size_t)length < sizeof(source));
			expect_errors(source, 1);
		}
	}

	/* A _Bool object takes any scalar, and a void result cannot be used as a value. */
	expect_errors("_Atomic _Bool b; int *q; void f(void) { __zcc_atomic_store(&b, q, 5); __zcc_atomic_store(&b, 2.5, 5); }", 0);
	expect_errors("_Atomic int a; void f(void) { int x = __zcc_atomic_store(&a, 1, 5); }", 1);
	expect_errors("_Atomic int a; _Static_assert(_Generic(__zcc_atomic_store(&a, 1, 5), int: 0, default: 1), \"void\");", 0);

	/* The order of a fetch operation is an integer, and the size argument of the query is not a floating number. */
	expect_errors("_Atomic int a; void f(void) { __zcc_atomic_fetch_add(&a, 1, 1.5); }", 1);
	expect_diagnostic_absent("int x = __zcc_atomic_is_lock_free(1.0);", "integer constant expression");
	expect_diagnostic_absent("int x = __zcc_atomic_is_lock_free(1.0);", "unsupported builtin");

	/* The pointee of a pointer object has a size, so a function pointer cannot be moved. */
	expect_errors("_Atomic(int (*)(void)) fp; void f(void) { __zcc_atomic_fetch_add(&fp, 1, 5); }", 1);

	/* A name that begins like the builtins and is none is refused as an unknown builtin, as a __builtin_ name is. */
	found = count_c17_errors("int g(void) { return __zcc_atomic_nothing(1); }");
	CHECK_U64(found, 1);
	expect_error("int g(void) { return __zcc_atomic_nothing(1); }", "unsupported builtin");
	expect_error("int g(void) { return __builtin_nothing(1); }", "unsupported builtin");

	/* A function the program declares with such a name is an ordinary function, and so is a name that only looks like the start. */
	expect_errors("int __zcc_atomic_nothing(int); int g(void) { return __zcc_atomic_nothing(1); }", 0);
	expect_errors("int __zcc_atomic_load(int); int g(void) { return __zcc_atomic_load(1); }", 0);
	expect_errors("int __zcc_atomicx(int); int g(void) { return __zcc_atomicx(1); }", 0);
	expect_errors("int __zcc_atomic(int); int g(void) { return __zcc_atomic(1); }", 0);
	expect_diagnostic_absent("int __zcc_atomicx(int); int g(void) { return __zcc_atomicx(1); }", "unsupported builtin");

	/* Only the names that begin with __zcc_atomic_ are looked up: a name without the last underscore, and the other __zcc_ names, are ordinary names. */
	expect_diagnostic_absent("int g(void) { return __zcc_atomicx(1); }", "unsupported builtin");
	expect_diagnostic_absent("int g(void) { return __zcc_atomic(1); }", "unsupported builtin");
	expect_diagnostic_absent("int g(void) { return __zcc_other(1); }", "unsupported builtin");
}

/*
 * Checks the code of the builtins.
 *
 * Expected values: the order is the constant 0 to 5 of [C17] 7.17.3 (relaxed,
 * consume, acquire, release, acq_rel, seq_cst); a constant outside that
 * range, an order that is not a constant and an order that has no meaning for
 * the operation (7.17.7.2: a load is not release or acq_rel; 7.17.7.1: a store
 * is not acquire, consume or acq_rel; 7.17.7.4: a failure is not release or
 * acq_rel and not stronger than the success) are seq_cst, which orders at
 * least as much as any of them.  A size of 1, 2, 4 or 8 bytes is one
 * instruction of that width; a floating number or a structure is read and
 * written as the integer of that width through a temporary.
 */
static void
test_atomic_builtins_ir(void)
{
	static const char *const load_prefix = "_Atomic int a; int f(void) { return __zcc_atomic_load(&a, ";
	static const char *const store_prefix = "_Atomic int a; void f(void) { __zcc_atomic_store(&a, 7, ";
	static const char *const exchange_prefix = "_Atomic int a; int f(void) { return __zcc_atomic_exchange(&a, 7, ";
	static const char *const fence_prefix = "void f(void) { __zcc_atomic_thread_fence(";
	static const char *const names[] = {"relaxed", "consume", "acquire", "release", "acq_rel", "seq_cst"};
	unsigned order;

	/* The load: relaxed, consume, acquire; release, acq_rel and every other value are seq_cst. */
	expect_builtin_orders(load_prefix, "); }", 0, "relaxed");
	expect_builtin_orders(load_prefix, "); }", 1, "consume");
	expect_builtin_orders(load_prefix, "); }", 2, "acquire");
	expect_builtin_orders(load_prefix, "); }", 3, "seq_cst");
	expect_builtin_orders(load_prefix, "); }", 4, "seq_cst");
	expect_builtin_orders(load_prefix, "); }", 5, "seq_cst");
	expect_builtin_orders(load_prefix, "); }", 6, "seq_cst");
	expect_builtin_orders(load_prefix, "); }", -1, "seq_cst");
	expect_builtin_orders(load_prefix, "); }", 1000, "seq_cst");
	expect_order_text("_Atomic int a; int f(int o) { return __zcc_atomic_load(&a, o); }", "f", "seq_cst");
	expect_order_text("_Atomic int a; int f(void) { return __zcc_atomic_load(&a, 1 + 1); }", "f", "acquire");
	expect_order_text("enum { O = 2 }; _Atomic int a; int f(void) { return __zcc_atomic_load(&a, O); }", "f", "acquire");

	/* The store: relaxed, release, seq_cst; the others are seq_cst. */
	expect_builtin_orders(store_prefix, "); }", 0, "relaxed");
	expect_builtin_orders(store_prefix, "); }", 1, "seq_cst");
	expect_builtin_orders(store_prefix, "); }", 2, "seq_cst");
	expect_builtin_orders(store_prefix, "); }", 3, "release");
	expect_builtin_orders(store_prefix, "); }", 4, "seq_cst");
	expect_builtin_orders(store_prefix, "); }", 5, "seq_cst");
	expect_builtin_orders(store_prefix, "); }", 6, "seq_cst");
	expect_order_text("_Atomic int a; void f(int o) { __zcc_atomic_store(&a, 7, o); }", "f", "seq_cst");

	/* The exchange and the fence take every order; one outside 0 to 5 is seq_cst. */
	for (order = 0; order < 6; order++) {
		expect_builtin_orders(exchange_prefix, "); }", (int)order, names[order]);
		expect_builtin_orders(fence_prefix, "); }", (int)order, names[order]);
	}

	expect_builtin_orders(exchange_prefix, "); }", 6, "seq_cst");
	expect_builtin_orders(fence_prefix, "); }", -2, "seq_cst");

	/* One instruction of the width of the object, the same for an object that is not atomic. */
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i32 [v1] seq_cst", 1);
	expect_text("int a; int f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic char a; char f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i8", 1);
	expect_text("_Atomic short a; short f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i16", 1);
	expect_text("_Atomic long long a; long long f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic(int *) a; int *f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic _Bool a; _Bool f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i8", 1);
	expect_text("_Atomic int a; void f(void) { __zcc_atomic_store(&a, 7, 5); }", "f", "atomic.store.i32 [v1], 7 seq_cst", 1);
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_exchange(&a, 7, 5); }", "f", "atomic.rmw.xchg.i32 [v1], 7 seq_cst", 1);
	expect_returns_result_of("_Atomic int a; int f(void) { return __zcc_atomic_exchange(&a, 7, 5); }", "f", "atomic.rmw.xchg.i32");
	expect_returns_result_of("_Atomic int a; int f(void) { return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i32");

	/* A value that is converted to the type of the object: 300 does not fit a char, and the store takes the char. */
	expect_text("_Atomic char c; void f(void) { __zcc_atomic_store(&c, 300, 5); }", "f", "atomic.store.i8", 1);

	/* A floating number goes through a temporary as the integer of its width. */
	expect_text("_Atomic double d; double f(void) { return __zcc_atomic_load(&d, 5); }", "f", "atomic.load.i64", 1);
	expect_text("_Atomic double d; double f(void) { return __zcc_atomic_load(&d, 5); }", "f", "= load.f64", 1);
	expect_text("_Atomic float d; float f(void) { return __zcc_atomic_load(&d, 5); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic float d; float f(void) { return __zcc_atomic_load(&d, 5); }", "f", "= load.f32", 1);
	expect_text("_Atomic double d; double g; void f(void) { __zcc_atomic_store(&d, g, 5); }", "f", "atomic.store.i64", 1);
	expect_text("_Atomic double d; double g; void f(void) { __zcc_atomic_store(&d, g, 5); }", "f", "= load.i64", 1);
	expect_text("_Atomic double d; double g; void f(void) { __zcc_atomic_store(&d, g, 5); }", "f", "store.f64", 1);
	expect_text("_Atomic double d; double g; double f(void) { return __zcc_atomic_exchange(&d, g, 5); }", "f", "atomic.rmw.xchg.i64", 1);
	expect_text("_Atomic double d; double g; double f(void) { return __zcc_atomic_exchange(&d, g, 5); }", "f", "= load.f64", 2);

	/* A structure of 4 bytes is the integer of 4 bytes. */
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", "atomic.load.i32", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { __zcc_atomic_store(&s, v, 5); }", "f", "atomic.store.i32", 1);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_exchange(&s, v, 5); }", "f", "atomic.rmw.xchg.i32", 1);

	/* The temporary that holds a structure of 4 bytes read as an integer is aligned to 4, though the structure is not. */
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", " size 4 align 4", 1);

	/* A structure read into a temporary is copied with the alignment of its type. */
	expect_text("struct t { int i[4]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", "] size 16 align 4 @", 1);

	/* The compare-exchange: the expected value is passed by its address, and the result is the truth of the exchange as a _Bool. */
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", "f", "= trunc.i8.i32", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_weak(&a, &e, 1, 5, 5); }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", "f", "\nb1:", 0);
	expect_text("_Atomic double d; double e; int f(void) { return __zcc_atomic_compare_exchange_strong(&d, &e, 2.0, 5, 5); }", "f", "cmpxchg.i64", 1);

	/* The orders of the compare-exchange: the failure is no stronger than the success and is no release or acq_rel. */
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 2, 0); }", "f", "acquire relaxed", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 0, 2); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 3, 0); }", "f", "release relaxed", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 3); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 4); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 4, 2); }", "f", "acq_rel acquire", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 1, 1); }", "f", "consume consume", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 0, 0); }", "f", "relaxed relaxed", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 0); }", "f", "seq_cst relaxed", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 2, 5); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 9, 0); }", "f", "seq_cst relaxed", 1);
	expect_text("_Atomic int a; int e; int f(int s) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, s, 0); }", "f", "seq_cst relaxed", 1);
	expect_text("_Atomic int a; int e; int f(int t) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 2, t); }", "f", "seq_cst seq_cst", 1);

	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 3, 2); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 3, 1); }", "f", "release consume", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 0, 1); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 4, 5); }", "f", "seq_cst seq_cst", 1);
	expect_text("_Atomic int a; int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 2, 2); }", "f", "acquire acquire", 1);

	/* The fetch operations are one read-modify-write each, and the value is the old one. */
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_fetch_add(&a, 3, 5); }", "f", "atomic.rmw.add.i32 [v1], 3 seq_cst", 1);
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_fetch_sub(&a, 3, 5); }", "f", "atomic.rmw.sub.i32", 1);
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_fetch_and(&a, 3, 5); }", "f", "atomic.rmw.and.i32", 1);
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_fetch_or(&a, 3, 5); }", "f", "atomic.rmw.or.i32", 1);
	expect_text("_Atomic int a; int f(void) { return __zcc_atomic_fetch_xor(&a, 3, 5); }", "f", "atomic.rmw.xor.i32", 1);
	expect_returns_result_of("_Atomic int a; int f(void) { return __zcc_atomic_fetch_add(&a, 3, 5); }", "f", "atomic.rmw.add.i32");
	expect_text("_Atomic char a; char f(void) { return __zcc_atomic_fetch_add(&a, 1, 5); }", "f", "atomic.rmw.add.i8", 1);
	expect_text("_Atomic long a; long f(void) { return __zcc_atomic_fetch_or(&a, 1, 0); }", "f", "atomic.rmw.or.i64 [v1], 1 relaxed", 1);
	expect_text("_Atomic long a; long f(void) { return __zcc_atomic_fetch_or(&a, 1, 0); }", "f", "atomic.rmw", 1);

	/* A pointer moves by whole elements: 3 elements of 4 bytes are 12, of 1 byte are 3. */
	expect_text("_Atomic(int *) p; int *f(void) { return __zcc_atomic_fetch_add(&p, 3, 5); }", "f", "atomic.rmw.add.i64 [v1], v", 1);
	expect_text("_Atomic(int *) p; int *f(void) { return __zcc_atomic_fetch_add(&p, 3, 5); }", "f", "= mul.i64", 1);
	expect_text("_Atomic(int *) p; int *f(void) { return __zcc_atomic_fetch_sub(&p, 3, 5); }", "f", "atomic.rmw.sub.i64", 1);
	expect_text("_Atomic(char *) p; char *f(void) { return __zcc_atomic_fetch_add(&p, 3, 5); }", "f", "= mul", 0);
	expect_text("_Atomic(char *) p; char *f(void) { return __zcc_atomic_fetch_add(&p, 3, 5); }", "f", "atomic.rmw.add.i64 [v1], 3 seq_cst", 1);

	/* The fences. */
	expect_text("void f(void) { __zcc_atomic_thread_fence(5); }", "f", "fence seq_cst", 1);
	expect_text("void f(void) { __zcc_atomic_thread_fence(2); }", "f", "fence acquire", 1);
	expect_text("void f(void) { __zcc_atomic_thread_fence(2); }", "f", ".signal", 0);
	expect_text("void f(void) { __zcc_atomic_signal_fence(3); }", "f", "fence.signal release", 1);
	expect_text("void f(void) { __zcc_atomic_signal_fence(5); }", "f", "fence.signal seq_cst", 1);
	expect_text("void f(int o) { __zcc_atomic_signal_fence(o); }", "f", "fence.signal seq_cst", 1);

	/* No access is marked volatile. */
	expect_text("_Atomic double d; double f(void) { return __zcc_atomic_load(&d, 5); }", "f", "volatile", 0);
	expect_text("_Atomic double d; double g; void f(void) { __zcc_atomic_store(&d, g, 5); }", "f", "volatile", 0);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 5); }", "f", "volatile", 0);
	expect_text("struct t { char c[4]; }; _Atomic struct t s; struct t v; void f(void) { __zcc_atomic_store(&s, v, 5); }", "f", "volatile", 0);
	expect_text("_Atomic float d; float f(void) { return __zcc_atomic_exchange(&d, 1.0f, 5); }", "f", "volatile", 0);

	/* Code that follows a return has no block of its own, and each builtin opens one. */
	expect_text("_Atomic int a; int f(void) { return 1; return __zcc_atomic_load(&a, 5); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; void f(void) { return; __zcc_atomic_store(&a, 1, 5); }", "f", "atomic.store.i32", 1);
	expect_text("_Atomic int a; int f(void) { return 1; return __zcc_atomic_exchange(&a, 1, 5); }", "f", "atomic.rmw.xchg.i32", 1);
	expect_text("_Atomic int a; int e; int f(void) { return 1; return __zcc_atomic_compare_exchange_strong(&a, &e, 1, 5, 5); }", "f", "cmpxchg.i32", 1);
	expect_text("_Atomic int a; int f(void) { return 1; return __zcc_atomic_fetch_add(&a, 1, 5); }", "f", "atomic.rmw.add.i32", 1);
	expect_text("void f(void) { return; __zcc_atomic_thread_fence(5); }", "f", "fence seq_cst", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { return; v = __zcc_atomic_load(&s, 5); }", "f", "$__atomic_load(", 1);

	/* An object named by a constant address emits nothing before the builtin, which then opens the block. */
	expect_text("int f(void) { return 1; return __zcc_atomic_load((_Atomic int *)4096, 5); }", "f", "atomic.load.i32", 1);
	expect_text("void f(void) { return; __zcc_atomic_store((_Atomic int *)4096, 1, 5); }", "f", "atomic.store.i32", 1);
	expect_text("int f(void) { return 1; return __zcc_atomic_exchange((_Atomic int *)4096, 1, 5); }", "f", "atomic.rmw.xchg.i32", 1);
	expect_text("int f(void) { return 1; return __zcc_atomic_fetch_or((_Atomic int *)4096, 1, 5); }", "f", "atomic.rmw.or.i32", 1);
	expect_text("int f(void) { return 1; return __zcc_atomic_compare_exchange_strong((_Atomic int *)4096, (int *)8192, 1, 5, 5); }", "f", "cmpxchg.i32", 1);

	/* The library functions that read and exchange have no result; the one that compares has a _Bool. */
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 2); }", "f", "call.void $__atomic_load(", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_exchange(&s, v, 5); }", "f", "call.void $__atomic_exchange(", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v, e; int f(void) { return __zcc_atomic_compare_exchange_strong(&s, &e, v, 5, 5); }", "f", "call.void", 0);

	/* The value of a fetch operation is converted to the type of the object: 300 is 44 in an unsigned char. */
	expect_text("_Atomic unsigned char c; void f(void) { __zcc_atomic_fetch_add(&c, 300, 5); }", "f", "atomic.rmw.add.i8 [v1], 44 seq_cst", 1);
	expect_text("_Atomic unsigned char c; void f(void) { __zcc_atomic_compare_exchange_strong(&c, &c, 300, 5, 5); }", "f", "atomic.rmw", 0);

	/* The library function that exchanges takes the size, the object, the new value, the old one and the order. */
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_exchange(&s, v, 5); }", "f", "$__atomic_exchange(i64 16, i64 v2, i64 v3, i64 v4, i32 5)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { __zcc_atomic_store(&s, v, 3); }", "f", "$__atomic_store(i64 16, i64 v1, i64 v2, i32 3)", 1);
	expect_text("struct t { char c[16]; }; _Atomic struct t s; struct t v; void f(void) { v = __zcc_atomic_load(&s, 2); }", "f", "$__atomic_load(i64 16, i64 v2, i64 v3, i32 2)", 1);

	/* An order that is computed is evaluated once, and the result is seq_cst. */
	expect_text("_Atomic int a; int n; int f(void) { return __zcc_atomic_load(&a, n++); }", "f", "atomic.load.i32", 1);
	expect_text("_Atomic int a; int n; int f(void) { return __zcc_atomic_load(&a, n++); }", "f", "seq_cst", 1);
	expect_text("_Atomic int a; int n; int f(void) { return __zcc_atomic_load(&a, n++); }", "f", "= add.i32", 1);
}

/*
 * Checks the GNU memory order macros.
 *
 * Expected values: the six names have the values of the memory_order
 * enumeration of [C17] 7.17.1, relaxed 0 up to seq_cst 5.
 */
static void
test_gnu_atomic_macros(void)
{
	/* A true condition leaves the unit without an error. */
	expect_errors("#if __ATOMIC_RELAXED == 0 && __ATOMIC_SEQ_CST == 5 && __ATOMIC_ACQ_REL == 4\nint ok;\n#else\n#error wrong values\n#endif\n", 0);
	expect_errors("#if __ATOMIC_CONSUME == 1 && __ATOMIC_ACQUIRE == 2 && __ATOMIC_RELEASE == 3\nint ok;\n#else\n#error wrong values\n#endif\n", 0);
}

/*
 * Checks __atomic_load_n, __atomic_store_n, __atomic_exchange_n and the fences.
 *
 * Expected values: they are the loads, stores and fences of <stdatomic.h> with
 * the order given, on an object that is not _Atomic.
 */
static void
test_gnu_atomic_load_store_ir(void)
{
	static const char *const source = "unsigned x; unsigned f(void) { __atomic_store_n(&x, 3u, __ATOMIC_RELEASE); return __atomic_load_n(&x, __ATOMIC_ACQUIRE); }";

	expect_errors(source, 0);
	expect_text(source, "f", "atomic.store.i32 ", 1);
	expect_text(source, "f", " release", 1);
	expect_text(source, "f", "atomic.load.i32 ", 1);
	expect_text(source, "f", " acquire", 1);

	/* The exchange and the fences. */
	expect_text("int x; int f(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); return __atomic_exchange_n(&x, 5, __ATOMIC_ACQ_REL); }", "f", "atomic.rmw.xchg.i32", 1);
	expect_text("int x; int f(void) { __atomic_thread_fence(__ATOMIC_SEQ_CST); return __atomic_exchange_n(&x, 5, __ATOMIC_ACQ_REL); }", "f", "fence", 1);
	expect_text("int x; int f(void) { __atomic_signal_fence(__ATOMIC_ACQUIRE); return x; }", "f", "fence", 1);
}

/*
 * Checks the fetch and op_fetch forms.
 *
 * Expected values: op_fetch is the read-modify-write of fetch_op, whose result
 * is the old value, followed by the operation on the old value and the
 * argument, which is the new value.
 */
static void
test_gnu_atomic_op_fetch_ir(void)
{
	static const char *const add = "int c; int f(void) { return __atomic_add_fetch(&c, 2, __ATOMIC_ACQ_REL); }";

	expect_text(add, "f", "atomic.rmw.add.i32", 1);
	expect_text(add, "f", "= add.i32", 1);
	expect_returns_result_of(add, "f", "= add.i32");
	expect_text("int c; int f(void) { return __atomic_fetch_add(&c, 2, __ATOMIC_ACQ_REL); }", "f", "= add.i32", 0);
	expect_text("int c; int f(void) { return __atomic_sub_fetch(&c, 2, 5); }", "f", "atomic.rmw.sub.i32", 1);
	expect_text("int c; int f(void) { return __atomic_sub_fetch(&c, 2, 5); }", "f", "= sub.i32", 1);
	expect_text("int c; int f(void) { return __atomic_and_fetch(&c, 6, 5); }", "f", "= and.i32", 1);
	expect_text("int c; int f(void) { return __atomic_or_fetch(&c, 6, 5); }", "f", "= or.i32", 1);
	expect_text("int c; int f(void) { return __atomic_xor_fetch(&c, 6, 5); }", "f", "= xor.i32", 1);
	expect_text("char c; char f(void) { return __atomic_add_fetch(&c, 1, 5); }", "f", "atomic.rmw.add.i8", 1);

	/* 10 + 5 = 15 is the new value, the next fetch gives the old 15 and leaves 16: 15 + 15 + 16 = 46. */
	expect_run_everywhere("int main(void) { int c = 10; int n = __atomic_add_fetch(&c, 5, __ATOMIC_SEQ_CST); int o = __atomic_fetch_add(&c, 1, 0); return n + o + c; }", 46);

	/* 12 & 10 = 8, 8 | 1 = 9, 9 ^ 3 = 10, 10 - 1 = 9: the values are 8, 9, 10 and 9. */
	expect_run_everywhere("int main(void) { unsigned c = 12; unsigned a = __atomic_and_fetch(&c, 10u, 5); unsigned b = __atomic_or_fetch(&c, 1u, 5); unsigned d = __atomic_xor_fetch(&c, 3u, 5); unsigned e = __atomic_sub_fetch(&c, 1u, 5); return a + b + d + e; }", 36);

	/* 250 + 10 = 260 wraps to 4 in an unsigned char, for the object and for the value. */
	expect_run_everywhere("int main(void) { unsigned char c = 250; unsigned char n = __atomic_add_fetch(&c, 10, 5); return n == 4 && c == 4; }", 1);
}

/*
 * Checks __atomic_compare_exchange_n.
 *
 * Expected values: a weak flag of 0 is the strong compare-exchange and any
 * other constant the weak one, which is the same instruction here; a flag that
 * is not a constant is taken as the strong one, as GCC takes it.
 */
static void
test_gnu_atomic_cmpxchg_n(void)
{
	static const char *const strong = "int x; int e; int f(void) { return __atomic_compare_exchange_n(&x, &e, 5, 0, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED); }";
	static const char *const weak = "int x; int e; int f(void) { return __atomic_compare_exchange_n(&x, &e, 5, 1, __ATOMIC_SEQ_CST, __ATOMIC_RELAXED); }";

	expect_errors(strong, 0);
	expect_errors(weak, 0);
	expect_text(strong, "f", "cmpxchg.i32", 1);
	expect_text(weak, "f", "cmpxchg.i32", 1);
	expect_text(strong, "f", " relaxed", 1);
	expect_errors("int x; int e; int w; int f(void) { return __atomic_compare_exchange_n(&x, &e, 5, w, 5, 0); }", 0);
	expect_text("int x; int e; int w; int f(void) { return __atomic_compare_exchange_n(&x, &e, 5, w, 5, 0); }", "f", "cmpxchg.i32", 1);
	expect_error("int x; int e; int f(void) { return __atomic_compare_exchange_n(&x, &e, 5, 0, 5); }", "takes 6 argument(s), not 5");

	/* 7 matches, so the exchange happens and gives 1 and x is 9; 8 does not match 9, so the second gives 0 and the expected value becomes 9: 100 + 0 + 18 + 1. */
	expect_run_everywhere("int main(void) { int x = 7; int e = 7; int r = __atomic_compare_exchange_n(&x, &e, 9, 0, 5, 5); int e2 = 8; int r2 = __atomic_compare_exchange_n(&x, &e2, 1, 1, 5, 5); return r * 100 + r2 * 50 + x * 2 + (e2 == 9); }", 119);
}

/*
 * Checks a pointer object of the GNU spellings.
 *
 * Expected values: the value is added to the pointer as it is, in bytes, as
 * GCC and clang generate it, so no multiplication by the element size.
 */
static void
test_gnu_atomic_pointer_fetch(void)
{
	static const char *const add = "int *p; void f(void) { __atomic_fetch_add(&p, 3, 0); }";
	static const char *const sync = "int *p; void f(void) { __sync_fetch_and_add(&p, 3); }";

	expect_errors(add, 0);
	expect_errors("int *p; void f(void) { __atomic_sub_fetch(&p, 1, 0); __atomic_fetch_and(&p, -1, 0); __sync_fetch_and_xor(&p, 0); }", 0);
	expect_text(add, "f", "= mul", 0);
	expect_text(add, "f", "atomic.rmw.add.i64 [v1], 3 relaxed", 1);
	expect_text(sync, "f", "= mul", 0);
	expect_text(sync, "f", "atomic.rmw.add.i64 [v1], 3 seq_cst", 1);

	/* 8 bytes are 2 ints, 4 more are 3 and 12 less are the array again; a pointer value of 4 is one int. */
	expect_run_everywhere("int main(void) { int a[10]; int *p = a; void *v = a; if (__sync_fetch_and_add(&p, 8) != a || p != a + 2) return 1; if (__atomic_add_fetch(&p, 4, 5) != a + 3) return 2; if (__atomic_fetch_sub(&p, 12, 5) != a + 3 || p != a) return 3; __atomic_fetch_add(&p, (int *)4, 5); if (p != a + 1) return 4; if (__sync_add_and_fetch(&v, 4) != (char *)a + 4) return 5; __sync_and_and_fetch(&p, -1); if (p != a + 1) return 6; return 42; }", 42);
}

/*
 * Checks that a declared name is an ordinary function.
 *
 * Expected values: a name the program declares is called as a function, and an
 * undeclared name that the table does not have is an unsupported builtin.
 */
static void
test_gnu_atomic_declared_name(void)
{
	static const char *const source = "int __atomic_load_n(int); int f(void) { return __atomic_load_n(1); }";

	expect_errors(source, 0);
	expect_text(source, "f", "atomic.load", 0);
	expect_text(source, "f", "call.", 1);
	expect_error("int f(void) { return __atomic_foo(1); }", "unsupported builtin '__atomic_foo'");
	expect_error("int f(void) { int x = 0; return __atomic_fetch_min(&x, 1, 5); }", "unsupported builtin '__atomic_fetch_min'");
}

/*
 * Checks __atomic_always_lock_free and __atomic_is_lock_free.
 *
 * Expected values: the answer is the constant of the size query of the target:
 * 1 for 4 bytes and 0 for 3, and the pointer argument is not evaluated.
 */
static void
test_gnu_atomic_lock_free(void)
{
	expect_run_everywhere("int main(void) { int v = 0; return __atomic_always_lock_free(4, 0) * 2 + __atomic_is_lock_free(3, &v); }", 2);
	expect_run_everywhere("int main(void) { int k = 0; int v = 0; return __atomic_always_lock_free(4, (k++, &v)) * 10 + k; }", 10);
}

/*
 * Checks that a lock-free query looks at the type its pointer has, and that the operations agree with it.
 *
 * Expected values: what GCC 14 and clang 19 both answer on x86_64 for the
 * same types.  A pointer whose type tells less than the size is 0, and a null
 * pointer asks about the size alone.  An operation on an object of the type
 * and the size calls the library exactly where the answer is 0.
 */
static void
test_atomic_lock_free_object(void)
{
	static const char *const types =
		"struct s4 { int a, b; }; struct s8 { long long a; }; union u4 { int i[2]; char c[8]; }; struct s1 { char c[4]; };\n"
		"typedef long long __attribute__((aligned(4))) l4; typedef long long __attribute__((aligned(16))) l16; typedef struct s4 __attribute__((aligned(8))) s48;\n"
		"struct s4 v; struct s8 w; union u4 u; struct s1 s; long long l; l4 m; l16 o; s48 q; char c[16] __attribute__((aligned(16))); int ai[2]; short h;\n"
		"_Atomic(struct s4) as; long double big; float _Complex z; const volatile long long cv; int *ip;\n";
	static const struct {
		const char *query;
		int answer;
	} queries[] = {
		{"8, 0", 1}, {"8, (void *)0", 1}, {"8, (char *)0", 1}, {"8, (struct s4 *)0", 1}, {"8, 1L - 1", 1}, {"3, 0", 0}, {"16, 0", 0},
		{"8, &v", 0}, {"4, &v", 1}, {"8, &w", 1}, {"8, &u", 0}, {"4, &s", 0}, {"8, &l", 1}, {"8, &m", 0}, {"4, &m", 1}, {"8, &o", 1}, {"8, &q", 1},
		{"8, c", 0}, {"1, c", 1}, {"8, &c", 0}, {"4, &h", 0}, {"2, &h", 1}, {"8, ai", 0}, {"8, &ai", 0}, {"4, ai", 1}, {"8, &as", 1}, {"16, &big", 0},
		{"8, (void *)&v", 0}, {"8, (void *)c", 0}, {"8, &cv", 1}, {"8, (struct inc *)&v", 0}, {"8, &z", 0}, {"8, &ip", 1}
	};
	static const struct {
		const char *object;
		int answer;
	} objects[] = {
		{"v", 0}, {"w", 1}, {"u", 0}, {"l", 1}, {"m", 0}, {"o", 1}, {"q", 1}, {"as", 1}, {"z", 0}, {"ip", 1}
	};
	static const struct {
		const char *call;
		const char *instruction;
	} syncs[] = {
		{"__sync_fetch_and_add(&m, 1)", "atomic.rmw.add.i64"}, {"__sync_sub_and_fetch(&m, 1)", "atomic.rmw.sub.i64"},
		{"__sync_fetch_and_or(&m, 1)", "atomic.rmw.or.i64"}, {"__sync_and_and_fetch(&m, 1)", "atomic.rmw.and.i64"},
		{"__sync_fetch_and_xor(&m, 1)", "atomic.rmw.xor.i64"}, {"__sync_fetch_and_nand(&m, 1)", "cmpxchg.i64"},
		{"__sync_nand_and_fetch(&m, 1)", "cmpxchg.i64"}, {"__sync_bool_compare_and_swap(&m, 1, 2)", "cmpxchg.i64"},
		{"__sync_val_compare_and_swap(&m, 1, 2)", "cmpxchg.i64"}, {"__sync_lock_test_and_set(&m, 1)", "atomic.rmw.xchg.i64"},
		{"__sync_lock_release(&m)", "atomic.store.i64"}, {"__sync_fetch_and_add_8(&m, 1)", "atomic.rmw.add.i64"}
	};
	static const char *const targets[] = {"x86_64", "arm64", "riscv64"};
	char source[1536];
	unsigned index;
	unsigned target;

	for (target = 0; target < 3; target++) {
		/* Both names give the answer as a constant. */
		for (index = 0;
		     index < sizeof(queries) / sizeof(queries[0]);
		     index++) {
			snprintf(source, sizeof(source), "%s_Static_assert(__atomic_always_lock_free(%s) == %d && __atomic_is_lock_free(%s) == %d, \"\");\n",
			    types, queries[index].query, queries[index].answer, queries[index].query, queries[index].answer);
			expect_errors_on(targets[target], source, 0);
		}

		/* The operations call the library where the answer is 0. */
		for (index = 0;
		     index < sizeof(objects) / sizeof(objects[0]);
		     index++) {
			snprintf(source, sizeof(source), "%svoid f(void *p) { __typeof__(%s) t; __atomic_load(&%s, &t, 5); __atomic_store(&%s, &t, 5); }\n",
			    types, objects[index].object, objects[index].object, objects[index].object);
			expect_text_on(targets[target], source, "f", "atomic.", 2 * (unsigned long)objects[index].answer);
			expect_text_on(targets[target], source, "f", "$__atomic_", 2 - 2 * (unsigned long)objects[index].answer);
		}

		/* The __sync_ operations are instructions on an object a typedef aligns to less than its size too. */
		for (index = 0;
		     index < sizeof(syncs) / sizeof(syncs[0]);
		     index++) {
			snprintf(source, sizeof(source), "%svoid f(void) { %s; }\n", types, syncs[index].call);
			expect_text_on(targets[target], source, "f", syncs[index].instruction, 1);
			expect_text_on(targets[target], source, "f", "$__atomic_", 0);
		}

		/* The fetch of such an object and the operators of an atomic type that a typedef lowered go to the library as well. */
		snprintf(source, sizeof(source), "%slong long f(void) { return __atomic_add_fetch(&m, 2, 5); }\n", types);
		expect_text_on(targets[target], source, "f", "atomic.rmw", 0);
		expect_text_on(targets[target], source, "f", "cmpxchg", 0);
		expect_text_on(targets[target], source, "f", "$__atomic_compare_exchange(i64 8, ", 1);
		snprintf(source, sizeof(source), "%stypedef _Atomic long long __attribute__((aligned(4))) a4; a4 a; void f(void) { a += 1; a = a + 1; }\n", types);
		expect_text_on(targets[target], source, "f", "atomic.rmw", 0);
		expect_text_on(targets[target], source, "f", "$__atomic_compare_exchange(i64 8, ", 1);
		expect_text_on(targets[target], source, "f", "$__atomic_store(i64 8, ", 1);
	}

	/* The ABI of i386 aligns a long long to 4, which its instruction takes. */
	CHECK_U64(count_errors_with_features("i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "long long v; _Static_assert(__atomic_always_lock_free(8, &v) == 1, \"\");"), 0);
	CHECK_U64(count_errors_with_features("i386", ZC_FEAT_X86_486, "long long v; _Static_assert(__atomic_always_lock_free(8, &v) == 0, \"\");"), 0);
	CHECK_U64(count_errors_with_features("i386", ZC_FEAT_X86_486 | ZC_FEAT_X86_586, "struct { int a, b; } v; _Static_assert(__atomic_always_lock_free(8, &v) == 0, \"\");"), 0);

	/* The argument is a pointer. */
	expect_errors("double d; int f(void) { return __atomic_always_lock_free(8, d); }", 1);
	expect_warning("int f(int k) { return __atomic_always_lock_free(8, k); }", "makes a pointer from an integer without a cast");
}

/*
 * Checks the use of the GNU spellings through the portable header.
 *
 * Expected values: the macros of the header translate with no error and no
 * warning.
 */
static void
test_gnu_atomic_portable_h(void)
{
	struct fe_test_unit unit;
	char *directory;
	char *header;
	char source[1024];
	unsigned long errors;
	int has_warning;
	int status;

	/* The header is in the tree, found from this file. */
	directory = zc_path_dirname(__FILE__);
	header = zc_path_join(directory, "../../../../desktop/portable.h");
	free(directory);
	snprintf(source, sizeof(source), "#include \"%s\"\nint x;\nint f(void) { portable_atomic_store(&x, 1, PORTABLE_RELEASE); return portable_atomic_load(&x, PORTABLE_ACQUIRE) + portable_atomic_fetch_add(&x, 2, PORTABLE_SEQ_CST) + portable_atomic_add_fetch(&x, 1, PORTABLE_ACQ_REL); }\n", header);
	free(header);

	status = open_c17(&unit, "x86_64", source, FE_TEST_WALL);
	if (status != 0)
		return;

	status = fe_test_compile(&unit);
	errors = fe_test_error_count(&unit);
	CHECK_U64(errors, 0);
	CHECK_I64(status, 0);
	has_warning = fe_test_diag_contains(&unit, "warning");
	CHECK(has_warning == 0);
	if (errors != 0 || has_warning != 0)
		printf("portable.h: %s\n", (const char *)unit.diag_text.data);

	fe_test_close(&unit);
}

/*
 * Checks that source reports no error and a warning that says message.
 */
static void
expect_warning(
	const char *source,
	const char *message)
{
	struct fe_test_unit unit;
	unsigned long found;
	int has_message;
	int status;

	/* Parses and types the unit without code generation. */
	status = open_c17(&unit, "x86_64", source, FE_TEST_NO_CODEGEN);
	if (status != 0)
		return;

	fe_test_parse(&unit);
	found = fe_test_error_count(&unit);
	CHECK_U64(found, 0);

	/* The warning is the one asked for. */
	has_message = fe_test_diag_contains(&unit, message);
	CHECK(has_message != 0);
	if (found != 0 || has_message == 0)
		printf("expected the warning '%s' for:\n%s\n", message, source);

	fe_test_close(&unit);
}

/*
 * Checks the types of the __sync_ operations and of the new __atomic_ ones.
 *
 * Expected values: the result of a __sync_ fetch or swap has the type of the
 * object without qualifiers, bool_compare_and_swap and test_and_set are
 * _Bool, and a name with a size has the unsigned type of that many bytes
 * (GCC manual, the __sync and __atomic builtins).
 */
static void
test_sync_types(void)
{
	const char *declarations;

	declarations = "int x; unsigned char uc; long l; int *p; _Atomic int a; volatile short vs;";

	expect_expression_type(declarations, "__sync_fetch_and_add(&x, 1)", "int");
	expect_expression_type(declarations, "__sync_add_and_fetch(&uc, 1)", "unsigned char");
	expect_expression_type(declarations, "__sync_fetch_and_nand(&vs, 1)", "short");
	expect_expression_type(declarations, "__sync_val_compare_and_swap(&p, 0, 0)", "int *");
	expect_expression_type(declarations, "__sync_bool_compare_and_swap(&x, 0, 1)", "_Bool");
	expect_expression_type(declarations, "__sync_lock_test_and_set(&a, 1)", "int");
	expect_expression_type(declarations, "__sync_fetch_and_add_4(&x, 1)", "unsigned int");
	expect_expression_type(declarations, "__sync_fetch_and_add_1(&x, 1)", "unsigned char");
	expect_expression_type(declarations, "__sync_val_compare_and_swap_8(&l, 0, 1)", "unsigned long");
	expect_expression_type(declarations, "__atomic_test_and_set(&x, 5)", "_Bool");
	expect_expression_type(declarations, "__atomic_fetch_nand(&l, 1, 5)", "long");
	expect_expression_type(declarations, "__atomic_add_fetch(&p, 4, 5)", "int *");
}

/*
 * Checks the instructions of the __sync_ operations and of the generic forms.
 *
 * Expected values: the __sync_ operations are seq_cst but lock_test_and_set,
 * which acquires, and lock_release, which releases; the generic forms of a
 * size without an instruction (16 and 3 bytes) call the library with the
 * size, the pointers and the orders; a volatile value is stored as volatile.
 */
static void
test_sync_ir(void)
{
	static const char *const tas = "int x; void f(void) { __sync_lock_test_and_set(&x, 1); }";
	static const char *const release = "int x; void f(void) { __sync_lock_release(&x); }";
	static const char *const fence = "void f(void) { __sync_synchronize(); }";
	static const char *const fetch = "int x; void f(void) { __sync_fetch_and_add(&x, 2); }";
	static const char *const loaded = "struct t { char c[16]; } s, v; void f(void) { __atomic_load(&s, &v, 5); }";
	static const char *const stored = "struct t { char c[16]; } s, v; void f(void) { __atomic_store(&s, &v, 3); }";
	static const char *const exchanged = "struct t { char c[3]; } s, v, w; void f(void) { __atomic_exchange(&s, &v, &w, 5); }";
	static const char *const compared = "struct t { char c[3]; } s, v, w; int f(void) { return __atomic_compare_exchange(&s, &v, &w, 0, 5, 0); }";

	expect_text(tas, "f", "atomic.rmw.xchg.i32", 1);
	expect_order_text(tas, "f", "acquire");
	expect_text(release, "f", "atomic.store.i32", 1);
	expect_order_text(release, "f", "release");
	expect_text(fence, "f", "fence seq_cst", 1);
	expect_text(fetch, "f", "atomic.rmw.add.i32 [v1], 2 seq_cst", 1);

	/* The library calls. */
	expect_text(loaded, "f", "$__atomic_load(i64 16, ", 1);
	expect_calls(loaded, "f", 1);
	expect_text(stored, "f", "$__atomic_store(i64 16, ", 1);
	expect_calls(stored, "f", 1);
	expect_text(exchanged, "f", "$__atomic_exchange(i64 3, ", 1);
	expect_calls(exchanged, "f", 1);
	expect_text(compared, "f", "$__atomic_compare_exchange(i64 3, ", 1);
	expect_text(compared, "f", "i32 5, i32 0)", 1);
	expect_calls(compared, "f", 1);

	/* The value a load writes to a volatile object is a volatile store. */
	expect_text("int x; volatile int o; void f(void) { __atomic_load(&x, &o, 5); }", "f", "!volatile", 1);
}

/*
 * Checks the values of the __sync_ operations in the interpreter.
 *
 * Expected values, by hand from 10: fetch_and_add 5 gives 10 and leaves 15,
 * sub 3 gives 15 and leaves 12, or 1 gives 12 and leaves 13, and 14 gives 13
 * and leaves 12, xor 6 gives 12 and leaves 10; the op_and_fetch forms give
 * 15, 12, 13, 12 and 10.  nand of 12 and 10 is ~8 = -9 (247 in an unsigned
 * char), and of -9 and 5 is ~5 = -6.
 */
static void
test_sync_run(void)
{
	/* The fetch forms on every width. */
	expect_sync_fetch_widths("signed char");
	expect_sync_fetch_widths("unsigned char");
	expect_sync_fetch_widths("short");
	expect_sync_fetch_widths("unsigned short");
	expect_sync_fetch_widths("int");
	expect_sync_fetch_widths("unsigned");
	expect_sync_fetch_widths("long long");
	expect_sync_fetch_widths("unsigned long long");

	/* The nand forms. */
	expect_run_everywhere("int main(void) { int x = 12; if (__sync_fetch_and_nand(&x, 10) != 12 || x != -9) return 1; if (__sync_nand_and_fetch(&x, 5) != -6 || x != -6) return 2; return 42; }", 42);
	expect_run_everywhere("int main(void) { unsigned char c = 12; if (__atomic_nand_fetch(&c, 10, 5) != 247 || c != 247) return 3; long long y = 12; if (__atomic_fetch_nand(&y, 10, 0) != 12 || y != -9) return 4; return 42; }", 42);

	/* A swap happens when the object holds the old value; val gives what it held. */
	expect_run_everywhere("int main(void) { int x = 5; if (!__sync_bool_compare_and_swap(&x, 5, 7) || x != 7) return 1; if (__sync_bool_compare_and_swap(&x, 5, 9) || x != 7) return 2; if (__sync_val_compare_and_swap(&x, 7, 11) != 7 || x != 11) return 3; if (__sync_val_compare_and_swap(&x, 7, 13) != 11 || x != 11) return 4; return 42; }", 42);
	expect_run_everywhere("int main(void) { long long y = 1LL << 40; if (__sync_val_compare_and_swap(&y, 1LL << 40, 3) != 1LL << 40 || y != 3) return 5; unsigned char c = 200; if (!__sync_bool_compare_and_swap(&c, 200, 300) || c != 44) return 6; _Bool g = 0; if (__sync_val_compare_and_swap(&g, 0, 1) != 0 || g != 1) return 7; return 42; }", 42);
	expect_run_everywhere("int main(void) { int a = 0, b = 0; int *p = &a; if (!__sync_bool_compare_and_swap(&p, &a, &b) || p != &b) return 8; int x = 11; if (__sync_lock_test_and_set(&x, 3) != 11 || x != 3) return 9; __sync_lock_release(&x); __sync_synchronize(); if (x != 0) return 10; return 42; }", 42);

	/* A type less aligned than its size takes the same way: 5 becomes 7, the second swap finds no 5, and ~(7 & 3) is -4. */
	expect_run_everywhere("typedef long long __attribute__((aligned(4))) l4; int main(void) { long long y = 5; l4 *p = (l4 *)&y; if (__sync_val_compare_and_swap(p, 5, 7) != 5 || __sync_bool_compare_and_swap(p, 5, 9) || __sync_fetch_and_nand(p, 3) != 7) return 1; return y == -4 ? 42 : 2; }", 42);

	/* A name with a size takes that many bytes: 0x1ff + 1 in its low byte is 0x100, the byte 0; a short -1 + 1 leaves the next short. */
	expect_run_everywhere("int main(void) { int x = 0x1ff; if (__sync_add_and_fetch_1(&x, 1) != 0 || x != 0x100) return 1; short s[2] = { -1, 5 }; if (__sync_fetch_and_add_2(&s[0], 1) != 0xffff || s[0] != 0 || s[1] != 5) return 2; long long q = 0; __sync_fetch_and_add_8(&q, 1LL << 40); if (q != 1LL << 40) return 3; return 42; }", 42);

	/* The arguments beyond the ones taken are not evaluated: x is 1, 2 and then released, and n stays 0. */
	expect_run_everywhere("int main(void) { int x = 0; int n = 0; __sync_fetch_and_add(&x, 1, n++); __sync_bool_compare_and_swap(&x, 1, 2, n++); int y = x; __sync_lock_release(&x, n++); return y * 10 + x + n * 100; }", 20);
}

/*
 * Checks the fetch_and_op and op_and_fetch forms of __sync_ on an object of the type.
 *
 * Expected values, by hand from 10: add 5 gives 15, sub 3 gives 12, or 1
 * gives 13, and 14 gives 12, xor 6 gives 10.  The fetch_and_op forms give the
 * values before each step (10, 15, 12, 13, 12), the others the ones after.
 */
static void
expect_sync_fetch_widths(
	const char *type)
{
	char source[512];
	int length;

	length = snprintf(source, sizeof(source), "typedef %s T; int main(void) { T x = 10; T a = __sync_fetch_and_add(&x, 5); T b = __sync_fetch_and_sub(&x, 3); T c = __sync_fetch_and_or(&x, 1); T d = __sync_fetch_and_and(&x, 14); T e = __sync_fetch_and_xor(&x, 6); return a == 10 && b == 15 && c == 12 && d == 13 && e == 12 && x == 10; }", type);
	CHECK(length > 0 && (size_t)length < sizeof(source));
	expect_run_everywhere(source, 1);

	length = snprintf(source, sizeof(source), "typedef %s T; int main(void) { T y = 10; T a = __sync_add_and_fetch(&y, 5); T b = __sync_sub_and_fetch(&y, 3); T c = __sync_or_and_fetch(&y, 1); T d = __sync_and_and_fetch(&y, 14); T e = __sync_xor_and_fetch(&y, 6); return a == 15 && b == 12 && c == 13 && d == 12 && e == 10 && y == 10; }", type);
	CHECK(length > 0 && (size_t)length < sizeof(source));
	expect_run_everywhere(source, 1);
}

/*
 * Checks the values of the generic forms and the flag builtins in the interpreter.
 *
 * Expected values: a load copies the object, a store the value, an exchange
 * copies the value in and the old one out, and a failed compare-exchange
 * writes what the object held to the expected value.  A weak flag that is a
 * variable is evaluated once: the two calls give 1 and 1, k is 2 and x is 3,
 * so 1 + 1 * 2 + 2 * 10 + 3 * 40 = 143.
 */
static void
test_generic_run(void)
{
	static const char *const bytes =
		"struct p { _Alignas(8) char c[8]; }; struct p s = {{1, 2, 3, 4, 5, 6, 7, 8}}; struct p n = {{11, 12, 13, 14, 15, 16, 17, 18}};"
		"struct p m = {{21, 22, 23, 24, 25, 26, 27, 28}}; struct p r, o, e;";
	static const char *const steps =
		"int main(void) { __atomic_load(&s, &r, 5); if (r.c[0] != 1 || r.c[7] != 8) return 1; __atomic_store(&s, &n, 5); if (s.c[0] != 11 || s.c[7] != 18) return 2;"
		" __atomic_exchange(&s, &m, &o, 5); if (o.c[0] != 11 || o.c[7] != 18 || s.c[0] != 21) return 3;";
	static const char *const swaps =
		" e = o; if (__atomic_compare_exchange(&s, &e, &n, 0, 5, 5) || e.c[0] != 21 || e.c[7] != 28) return 4;"
		" if (!__atomic_compare_exchange(&s, &e, &n, 1, 5, 5) || s.c[0] != 11 || s.c[7] != 18) return 5; return 42; }";
	char source[1024];
	int length;

	expect_run_everywhere("int main(void) { int x = 5, v = 9, o = 0, r = 0; __atomic_load(&x, &r, 5); __atomic_store(&x, &v, 5); if (r != 5 || x != 9) return 1; v = 13; __atomic_exchange(&x, &v, &o, 5); if (o != 9 || x != 13) return 2; int e = 13, d = 20; if (!__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || x != 20) return 3; e = 1; if (__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || e != 20 || x != 20) return 4; return 42; }", 42);
	expect_run_everywhere("int main(void) { double x = 1.5, v = 2.5, o = 0, r = 0; __atomic_load(&x, &r, 5); __atomic_store(&x, &v, 5); if (r != 1.5 || x != 2.5) return 1; v = 3.5; __atomic_exchange(&x, &v, &o, 5); if (o != 2.5 || x != 3.5) return 2; double e = 3.5, d = 4.5; if (!__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || x != 4.5) return 3; e = 1.0; if (__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || e != 4.5) return 4; return 42; }", 42);
	/* A structure of 8 bytes aligned to them, which one instruction moves. */
	length = snprintf(source, sizeof(source), "%s%s%s", bytes, steps, swaps);
	CHECK(length > 0 && (size_t)length < sizeof(source));
	expect_run_everywhere(source, 42);

	/* An object of 8 bytes with an expected value of alignment 1 takes it through a temporary. */
	expect_run_everywhere("struct p { char c[8]; }; int main(void) { long long x = 0x0807060504030201LL, d = 9; struct p e = {{0}}; if (__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || e.c[0] != 1 || e.c[7] != 8) return 1; if (!__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || x != 9 || e.c[0] != 1) return 2; return 42; }", 42);

	/* A volatile expected value goes through a temporary and is written back. */
	expect_run_everywhere("int main(void) { volatile int e = 3; int x = 4, d = 9; if (__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || e != 4 || x != 4) return 1; if (!__atomic_compare_exchange(&x, &e, &d, 0, 5, 5) || x != 9) return 2; return 42; }", 42);

	expect_run_everywhere("int main(void) { int x = 1, e = 1, d = 2, k = 0; int r = __atomic_compare_exchange(&x, &e, &d, k++, 5, 5); int e2 = 2; int r2 = __atomic_compare_exchange_n(&x, &e2, 3, k++, 5, 5); return r + r2 * 2 + k * 10 + x * 40; }", 143);

	/* A clear changes its byte only; test_and_set says whether the byte was set: 0 then 1, and the bytes are 1, 1, 1. */
	expect_run_everywhere("int main(void) { char a[3] = { 1, 1, 1 }; __atomic_clear(&a[1], 5); if (a[0] != 1 || a[1] != 0 || a[2] != 1) return 1; if (__atomic_test_and_set(&a[1], 5) != 0) return 2; if (__atomic_test_and_set((void *)&a[1], 5) != 1 || a[0] != 1 || a[1] != 1 || a[2] != 1) return 3; return 42; }", 42);
}

/*
 * Checks the errors of the __sync_ operations and of the new __atomic_ ones.
 *
 * Expected values: the operations take an integer or a pointer of 1, 2, 4 or
 * 8 bytes, the generic forms objects of one fixed size; each mistake is one
 * error.
 */
static void
test_gnu_atomic_errors(void)
{
	expect_error("int x; void f(void) { __sync_fetch_and_add(&x); }", "'__sync_fetch_and_add' takes at least 2 argument(s), not 1");
	expect_error("int x; void f(void) { __sync_bool_compare_and_swap(&x, 1); }", "'__sync_bool_compare_and_swap' takes at least 3 argument(s), not 2");
	expect_error("void f(void *p) { __sync_synchronize(p); }", "'__sync_synchronize' takes 0 argument(s), not 1");
	expect_error("float x; void f(void) { __sync_fetch_and_add(&x, 1); }", "the object of '__sync_fetch_and_add' is not an integer or a pointer");
	expect_error("struct s { int a; } s; void f(void) { __sync_lock_release(&s); }", "the object of '__sync_lock_release' is not an integer or a pointer");
	expect_error("_Bool b; void f(void) { __sync_fetch_and_add(&b, 1); }", "the object of '__sync_fetch_and_add' is not an integer or a pointer");
	expect_error("void f(void *p) { __sync_fetch_and_add(p, 1); }", "argument 1 of '__sync_fetch_and_add' does not point to an object that can be atomic");
	expect_error("int x; void f(void) { __sync_fetch_and_add_16(&x, 1); }", "'__sync_fetch_and_add_16' needs an object that is accessed by one instruction");
	expect_error("void f(void) { __sync_fetch_and_add_4(f, 1); }", "argument 1 of '__sync_fetch_and_add_4' is not a pointer to an object");
	expect_error("int x; void f(void) { __atomic_test_and_set(x, 5); }", "argument 1 of '__atomic_test_and_set' is not a pointer to an object");
	expect_error("int x; void f(void) { __atomic_exchange(&x, 1, &x, 5); }", "argument 2 of '__atomic_exchange' is not a pointer to an object");
	expect_error("int x; short y; void f(void) { __atomic_load(&x, &y, 5); }", "argument 2 of '__atomic_load' points to an object of another size");
	expect_error("void f(int n) { int a[n]; int b[2]; __atomic_load(&a, &b, 5); }", "argument 1 of '__atomic_load' does not point to an object that can be atomic");
	expect_error("struct s; void f(struct s *p, struct s *q) { __atomic_store(p, q, 5); }", "argument 1 of '__atomic_store' points to an incomplete type");
	expect_error("int x, y; struct s { int a; } o; void f(void) { __atomic_store(&x, &y, o); }", "the argument of '__atomic_store' is not an integer");
	expect_error("int x, e, d; struct s { int a; } w; void f(void) { __atomic_compare_exchange(&x, &e, &d, w, 5, 5); }", "the weak argument of '__atomic_compare_exchange' is not a scalar");

	/* A void * holds a value of any size, and an array is moved as its bytes. */
	expect_errors("int x; void *v; int a[2], b[2]; void f(void) { __atomic_load(&x, v, 5); __atomic_load(&a, &b, 5); }", 0);
}

/*
 * Checks the warnings for a const object or value that a GNU operation writes.
 *
 * Expected values: the object, the value a load or an exchange writes and the
 * expected value of a compare-exchange are written; a load from a const
 * object is not warned about.
 */
static void
test_gnu_atomic_const_warnings(void)
{
	expect_warning("const int c; void f(void) { __sync_fetch_and_add(&c, 1); }", "argument 1 of '__sync_fetch_and_add' discards the const qualifier of the pointed-to type");
	expect_warning("const int c; void f(void) { __atomic_store_n(&c, 1, 5); }", "argument 1 of '__atomic_store_n' discards the const qualifier of the pointed-to type");
	expect_warning("int x; const int o; void f(void) { __atomic_load(&x, &o, 5); }", "argument 2 of '__atomic_load' discards the const qualifier of the pointed-to type");
	expect_warning("int x, v; const int o; void f(void) { __atomic_exchange(&x, &v, &o, 5); }", "argument 3 of '__atomic_exchange' discards the const qualifier of the pointed-to type");
	expect_warning("int x; const int e; int f(void) { return __atomic_compare_exchange_n(&x, &e, 1, 0, 5, 5); }", "argument 2 of '__atomic_compare_exchange_n' discards the const qualifier of the pointed-to type");
	expect_warning("const char c; void f(void) { __atomic_clear(&c, 5); }", "argument 1 of '__atomic_clear' discards the const qualifier of the pointed-to type");
	expect_diagnostic_absent("const int c; int f(void) { int x; __atomic_load(&c, &x, 5); return __atomic_load_n(&c, 5) + x; }", "discards the const qualifier");
}

/*
 * Checks which __sync_ names are builtins.
 *
 * Expected values: a name the program declares is its function, and an
 * undeclared name that is not an operation is an ordinary implicit
 * declaration, as a function of the runtime would be.
 */
static void
test_sync_names(void)
{
	static const char *const declared = "int __sync_fetch_and_add(int); int f(void) { return __sync_fetch_and_add(1); }";

	expect_errors(declared, 0);
	expect_text(declared, "f", "atomic.", 0);
	expect_text(declared, "f", "call.", 1);
	expect_error("int f(void) { return __sync_foo(1); }", "implicit declaration of function '__sync_foo'");
	expect_error("int x; int f(void) { return __sync_synchronize_4(); }", "implicit declaration of function '__sync_synchronize_4'");
}

/*
 * Checks that the expected value of a compare-exchange is written on the failure path only, and read as it is aligned.
 *
 * Expected values: the operation writes the expected value only when it fails,
 * so the store to a volatile expected value comes after the branch on the
 * outcome; a volatile expected value and one less aligned than the object
 * take the temporary, under every name of the operation.
 */
static void
test_generic_cmpxchg_write_back(void)
{
	static const char *const unaligned[] = {
		"struct p { int a, b; }; _Atomic struct p x; int f(struct p *e, struct p d) { return __zcc_atomic_compare_exchange_strong(&x, e, d, 5, 5); }",
		"struct p { int a, b; }; _Atomic struct p x; int f(struct p *e, struct p d) { return __zcc_atomic_compare_exchange_weak(&x, e, d, 5, 5); }",
		"typedef long long __attribute__((aligned(1))) u; long long x; int f(u *e) { return __atomic_compare_exchange_n(&x, e, 1, 0, 5, 5); }",
		"typedef long long __attribute__((aligned(4))) u; _Atomic long long x; int f(u *e) { return __zcc_atomic_compare_exchange_strong(&x, e, 1, 5, 5); }"
	};
	unsigned index;

	expect_write_back_on_failure("int x, d; volatile int e; int f(void) { return __atomic_compare_exchange(&x, &e, &d, 0, 5, 5); }");
	expect_text("long long x, d; struct p { char c[8]; } e; int f(void) { return __atomic_compare_exchange(&x, &e, &d, 0, 5, 5); }", "f", "cbr ", 1);
	expect_write_back_on_failure("int x; volatile int e; int f(void) { return __atomic_compare_exchange_n(&x, &e, 1, 0, 5, 5); }");
	expect_write_back_on_failure("_Atomic int x; volatile int e; int f(void) { return __zcc_atomic_compare_exchange_strong(&x, &e, 1, 5, 5); }");

	/* An exchange that succeeds leaves the expected value alone, which shows where it is the object itself. */
	expect_run_everywhere("typedef long long __attribute__((aligned(4))) l4; int main(void) { long long x = 1; if (!__atomic_compare_exchange_n(&x, (l4 *)&x, 7, 0, 5, 5)) return 1; return x == 7 ? 42 : 2; }", 42);

	/* An atomic structure of two int is aligned to 8, and the plain one the expected value is in to 4. */
	for (index = 0;
	     index < sizeof(unaligned) / sizeof(unaligned[0]);
	     index++) {
		expect_text(unaligned[index], "f", "cmpxchg.i64", 1);
		expect_text(unaligned[index], "f", "cbr ", 1);
	}

	/* The instruction uses an aligned expected value in place. */
	expect_text("_Atomic long long x; int f(long long *e) { return __zcc_atomic_compare_exchange_strong(&x, e, 1, 5, 5); }", "f", "cbr ", 0);
	expect_text("long long x; int f(long long *e) { return __atomic_compare_exchange_n(&x, e, 1, 0, 5, 5); }", "f", "cbr ", 0);

	/* The value is right on both paths: the first exchange fails and brings 3 and 4 back, and the second one exchanges. */
	expect_run_everywhere("struct p { int a, b; }; int main(void) { _Atomic struct p x; struct p v = { 3, 4 }, e = { 0, 0 }, d = { 5, 6 }; int n; "
	    "__zcc_atomic_store(&x, v, 5); n = __zcc_atomic_compare_exchange_strong(&x, &e, d, 5, 5); n = n * 10 + e.a; n = n * 10 + e.b; "
	    "n += __zcc_atomic_compare_exchange_strong(&x, &e, d, 5, 5) * 100; v = __zcc_atomic_load(&x, 5); return n + v.a + v.b; }", 145);
}

/*
 * Checks that a structure, a union or an array less aligned than its size goes through the library.
 *
 * Expected values: one instruction needs the alignment of the size, so a
 * struct of two unsigned (alignment 4, size 8) calls the library for every
 * operation, as does an array of two int; _Atomic raises the alignment to the
 * size, so an atomic struct takes the instruction, and so does a scalar less
 * aligned than its size (long long on i386).
 */
static void
test_atomic_unaligned_aggregates(void)
{
	static const char *const compare =
		"struct T { unsigned i, t; }; int c = 1; struct T h = { 1, 2 }; int f(struct T *e, struct T *d) { return __atomic_compare_exchange(&h, e, d, 0, 5, 5); }";
	static const char *const local =
		"struct T { unsigned i, t; }; int f(struct T *e, struct T *d) { int a = 1; struct T l = *e; return a + __atomic_compare_exchange(&l, e, d, 0, 5, 5); }";
	static const char *const by_value =
		"struct T { unsigned i, t; }; struct T h; void f(struct T *p) { struct T v = __atomic_load_n(&h, 5); __atomic_store_n(&h, v, 5); *p = __atomic_exchange_n(&h, v, 5); }";
	static const char *const moved =
		"struct T { unsigned i, t; }; struct T h; void f(struct T *v, struct T *o) { __atomic_load(&h, o, 5); __atomic_store(&h, v, 5); __atomic_exchange(&h, v, o, 5); }";
	static const char *const array = "int h[2], d[2], e[2]; int f(void) { return __atomic_compare_exchange(&h, &e, &d, 0, 5, 5); }";
	static const char *const atomic =
		"struct T { unsigned i, t; }; _Atomic struct T h; int f(struct T *e, struct T d) { return __zcc_atomic_compare_exchange_strong(&h, e, d, 5, 5); }";
	static const char *const scalar = "long long h, d, e; int f(void) { return __atomic_compare_exchange(&h, &e, &d, 0, 5, 5); }";
	static const char *const targets[] = { "aarch64", "riscv64" };
	unsigned index;

	for (index = 0;
	     index < sizeof(targets) / sizeof(targets[0]);
	     index++) {
		expect_text_on(targets[index], compare, "f", "$__atomic_compare_exchange(i64 8, ", 1);
		expect_text_on(targets[index], compare, "f", "cmpxchg", 0);
		expect_text_on(targets[index], local, "f", "$__atomic_compare_exchange(i64 8, ", 1);
		expect_text_on(targets[index], local, "f", "cmpxchg", 0);
		expect_text_on(targets[index], by_value, "f", "atomic.", 0);
		expect_text_on(targets[index], by_value, "f", "$__atomic_load(i64 8, ", 1);
		expect_text_on(targets[index], by_value, "f", "$__atomic_store(i64 8, ", 1);
		expect_text_on(targets[index], by_value, "f", "$__atomic_exchange(i64 8, ", 1);
		expect_text_on(targets[index], moved, "f", "atomic.", 0);
		expect_text_on(targets[index], array, "f", "$__atomic_compare_exchange(i64 8, ", 1);
		expect_text_on(targets[index], atomic, "f", "cmpxchg.i64", 1);
		expect_text_on(targets[index], scalar, "f", "cmpxchg.i64", 1);
	}

	expect_text_on("i386", scalar, "f", "cmpxchg.i64", 1);
}

/*
 * Checks the conversions the GNU names make of values the C11 names refuse.
 *
 * Expected values: GCC and clang convert an incompatible pointer or a mix of
 * an integer and a pointer (with a warning from one of them) and a floating
 * value given to an integer (without one); the C11 names keep their errors,
 * and the weak flag may be any scalar.
 */
static void
test_gnu_atomic_value_conversions(void)
{
	static const char *const pointer = "has a pointer type incompatible with the object";
	static const char *const mixed = "mixes an integer and a pointer";

	expect_warning("char *p; int *q; void f(void) { __sync_bool_compare_and_swap(&p, q, q); }", pointer);
	expect_warning("char *p; int *q; void f(void) { __atomic_store_n(&p, q, 5); }", pointer);
	expect_warning("char *p; void f(void) { __sync_lock_test_and_set(&p, 1); }", mixed);
	expect_warning("int i; int *p; void f(void) { __sync_fetch_and_add(&i, p); }", mixed);
	expect_warning("int i; int *p; void f(void) { __atomic_store_n(&i, p, 5); }", mixed);
	expect_diagnostic_absent("int i; void f(void) { __sync_fetch_and_add(&i, 1.5); __atomic_fetch_add(&i, 2.5, 5); __atomic_store_n(&i, 1.5, 5); }", "warning");
	expect_diagnostic_absent("int i; void f(void) { __sync_fetch_and_add(&i, 1.5); __atomic_fetch_add(&i, 2.5, 5); __atomic_store_n(&i, 1.5, 5); }", "error");
	expect_diagnostic_absent("int *p; void *v; void f(void) { __atomic_store_n(&p, v, 5); __sync_lock_test_and_set(&p, 0); }", "warning");
	expect_run_everywhere("int main(void) { int i = 10; if (__sync_fetch_and_add(&i, 1.5) != 10 || i != 11) return 1; if (__atomic_fetch_add(&i, 2.5, 5) != 11 || i != 13) return 2; int a[2]; char *p = 0; __atomic_store_n(&p, &a[0], 5); if (p != (char *)&a[0]) return 3; return 42; }", 42);

	/* The C11 names take no such value. */
	expect_errors("_Atomic(char *) p; int *q; void f(void) { __zcc_atomic_store(&p, q, 5); }", 1);
	expect_errors("_Atomic int i; void f(void) { __zcc_atomic_fetch_add(&i, 1.5, 5); }", 1);

	/* A weak flag that is a floating value or a pointer is evaluated and the exchange is the strong one. */
	expect_run_everywhere("int main(void) { int x = 1, e = 1, d = 2, k = 0; double w = 1.0; if (!__atomic_compare_exchange(&x, &e, &d, w, 5, 5) || x != 2) return 1; int e2 = 2; if (!__atomic_compare_exchange_n(&x, &e2, 3, (k++, &x), 5, 5) || x != 3 || k != 1) return 2; if (!__atomic_compare_exchange(&x, &e2, &d, 1.0, 5, 5) && e2 != 3) return 3; return 42; }", 42);
}

/*
 * Checks the fetch operations of the header on an integer of 16 bytes.
 *
 * No instruction works on 16 bytes, so the object is read and exchanged by the library in a loop.
 */
static void
test_atomic_fetch_large(void)
{
	static const char *const lowered = "typedef long long __attribute__((aligned(4))) l4; l4 m; long long f(void) { return __atomic_fetch_add(&m, 2, 4); }";

	/* One call reads the object and one exchanges it. */
	expect_calls("_Atomic __int128 a; __int128 f(void) { return __zcc_atomic_fetch_add(&a, 1, 5); }", "f", 2);
	expect_calls("_Atomic unsigned __int128 a; void f(void) { __zcc_atomic_fetch_xor(&a, 1, 5); }", "f", 2);

	/* The object, the expected value and the new one go to the library in that order, with the order of the call for the exchange and relaxed for the rest. */
	expect_text(lowered, "f", "call.void $__atomic_load(i64 8, i64 v1, i64 v2, i32 0)", 1);
	expect_text(lowered, "f", "v3 = load.i64 [v2+0]", 1);
	expect_text(lowered, "f", "v4 = add.i64 v3, 2 ", 1);
	expect_text(lowered, "f", "store.i64 [v5+0], v4", 1);
	expect_text(lowered, "f", "call.i8 $__atomic_compare_exchange(i64 8, i64 v1, i64 v2, i64 v5, i32 4, i32 0)", 1);

	/* The other sizes make no call. */
	expect_calls("_Atomic long long a; long long f(void) { return __zcc_atomic_fetch_add(&a, 1, 5); }", "f", 0);

	/* The GNU names stay with the sizes of an instruction. */
	expect_errors("__int128 a; void f(void) { __atomic_fetch_add(&a, 1, 5); }", 1);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_atomic_types();
	test_atomic_align_targets();
	test_atomic_align_typedef();
	test_atomic_type_errors();
	test_atomic_type_function();
	test_atomic_lvalue_ir();
	test_atomic_compound_ir();
	test_atomic_float_compound_ir();
	test_atomic_lock_free_targets();
	test_atomic_builtins_sema();
	test_atomic_builtins_ir();
	test_atomic_large_calls();
	test_atomic_member_access_error();
	test_atomic_use_sites();
	test_atomic_run();
	test_gnu_atomic_macros();
	test_gnu_atomic_load_store_ir();
	test_gnu_atomic_op_fetch_ir();
	test_gnu_atomic_cmpxchg_n();
	test_gnu_atomic_pointer_fetch();
	test_gnu_atomic_declared_name();
	test_sync_types();
	test_sync_ir();
	test_sync_run();
	test_generic_run();
	test_gnu_atomic_errors();
	test_gnu_atomic_const_warnings();
	test_generic_cmpxchg_write_back();
	test_atomic_unaligned_aggregates();
	test_gnu_atomic_value_conversions();
	test_sync_names();
	test_gnu_atomic_lock_free();
	test_atomic_lock_free_object();
	test_gnu_atomic_portable_h();
	test_atomic_fetch_large();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_atomic");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
