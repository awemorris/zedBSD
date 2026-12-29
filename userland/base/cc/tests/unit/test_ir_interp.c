/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR interpreter.
 *
 * Each test writes a small program in the IR text form, reads and verifies
 * it, runs it in the interpreter and looks at how the run ended, the exit
 * code and the output.  A program reports a result either through its exit
 * code (usually 1 when a value matched its expected bits) or through printf.
 * The expected values are worked out by hand from the two's-complement
 * rules, IEEE 754 and the x87 and binary128 object layouts, or computed by
 * a reference written here with plain unsigned arithmetic that shares no
 * code with the interpreter.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/* The room for the text of one generated program. */
#define TEXT_SIZE 8192

/*
 * Copies what a diagnostic file holds to the test's output, so that a program
 * that does not read or verify says why.
 */
static void
show_log(
	FILE *log)
{
	char line[256];
	char *got;

	/* Reads the file again from its start, a line at a time. */
	fflush(log);
	rewind(log);
	got = fgets(line, sizeof(line), log);
	while (got != NULL) {
		printf("  %s", line);
		got = fgets(line, sizeof(line), log);
	}
}

/*
 * Reads, verifies and runs one program on target; returns 1 when it started.
 *
 * The diagnostics go to a temporary file; a program that does not read or
 * verify is a failed check, and its diagnostics and text are shown.
 */
static int
run_text(
	const struct zc_target *target,
	const struct ir_interp_options *options,
	const char *text,
	struct ir_interp_result *result)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_options defaults;
	FILE *log;
	int parsed;
	int verified;
	int ran;

	/* Starts with an empty result, which is safe to free whatever happens next. */
	memset(result, 0, sizeof(*result));
	zc_buf_init(&result->output);
	result->status = IR_INTERP_TRAP;

	/* The diagnostics are written to a temporary file. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_interp", log);
	ir_module_init(&module, target, &diag);

	/* Reads the program. */
	parsed = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed != 0) {
		show_log(log);
		printf("  program did not read:\n%s\n", text);
		ir_module_free(&module);
		fclose(log);
		return 0;
	}

	/* Checks it against the IR rules. */
	verified = ir_verify(&module, &diag);
	CHECK_I64(verified, 0);
	if (verified != 0) {
		show_log(log);
		printf("  program did not verify:\n%s\n", text);
		ir_module_free(&module);
		fclose(log);
		return 0;
	}

	/* Runs it with the options, or the defaults. */
	if (options == NULL) {
		ir_interp_options_init(&defaults);
		options = &defaults;
	}

	ran = ir_interp_run(&module, options, result);
	CHECK_I64(ran, 0);
	ir_module_free(&module);
	fclose(log);

	/* Reports whether the run started. */
	if (ran != 0)
		return 0;

	return 1;
}

/*
 * Runs a program on x86_64 with the default options and checks that it exits
 * with the code.
 */
static void
expect_exit(
	const char *label,
	const char *text,
	int code)
{
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	started = run_text(&zc_target_x86_64, NULL, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, code);
	if (check_failures != before)
		printf("  case: %s\n  message: %s\n", label, result.message);

	ir_interp_result_free(&result);
}

/*
 * Runs a program on target with options and checks how it ended: the status,
 * and for a trap or a limit that the message holds reason.
 */
static void
expect_end(
	const struct zc_target *target,
	const struct ir_interp_options *options,
	const char *label,
	const char *text,
	enum ir_interp_status status,
	const char *reason)
{
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	started = run_text(target, options, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, status);
	if (reason != NULL)
		CHECK(strstr(result.message, reason) != NULL);

	if (check_failures != before)
		printf("  case: %s\n  message: %s\n", label, result.message);

	ir_interp_result_free(&result);
}

/*
 * Runs a program on target with options and checks the output and the exit
 * code.
 */
static void
expect_output_on(
	const struct zc_target *target,
	const struct ir_interp_options *options,
	const char *label,
	const char *text,
	const char *output,
	int code)
{
	struct ir_interp_result result;
	unsigned long before;
	size_t length;
	int started;

	before = check_failures;
	length = strlen(output);
	started = run_text(target, options, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, code);
	CHECK_U64(result.output.length, length);
	if (result.output.length == length && length > 0)
		CHECK_MEM(result.output.data, output, length);

	if (check_failures != before)
		printf("  case: %s\n  message: %s\n", label, result.message);

	ir_interp_result_free(&result);
}

/*
 * Runs a program on x86_64 with options and checks the output and the exit
 * code.
 */
static void
expect_output(
	const struct ir_interp_options *options,
	const char *label,
	const char *text,
	const char *output,
	int code)
{
	expect_output_on(&zc_target_x86_64, options, label, text, output, code);
}

/*
 * Writes a 64-bit value as 0x followed by 16 hexadecimal digits, without
 * relying on a 64-bit printf conversion.
 */
static void
format_hex(
	char *buffer,
	uint64_t value)
{
	sprintf(buffer, "0x%08lx%08lx", (unsigned long)(value >> 32), (unsigned long)(value & 0xffffffffUL));
}

/*
 * Returns the 64-bit value with the given high and low 32 bits, without a
 * 64-bit integer constant (which C90 does not have).
 */
static uint64_t
make64(
	unsigned long high,
	unsigned long low)
{
	/* The halves are joined by a shift and an or. */
	return ((uint64_t)high << 32) | (uint64_t)low;
}

/*
 * The scratch buffer of join: one program text, which no string literal can
 * hold (C90 guarantees only 509 characters in a literal).
 */
static char joined[TEXT_SIZE];

/*
 * Returns the three pieces of a program text joined in one buffer that stays
 * valid until the next call.
 */
static const char *
join(
	const char *first,
	const char *second,
	const char *third)
{
	/* The pieces are copied one after another. */
	joined[0] = '\0';
	strcat(joined, first);
	if (second != NULL)
		strcat(joined, second);

	if (third != NULL)
		strcat(joined, third);

	return joined;
}

/*
 * Returns the mask of the low width bits.
 */
static uint64_t
width_mask(
	unsigned width)
{
	/* A shift by 64 would be undefined, so the full width is its own case. */
	if (width == 64)
		return ~(uint64_t)0;

	return ((uint64_t)1 << width) - 1;
}

/*
 * Returns value, which holds width bits, sign-extended to 64 bits.
 */
static uint64_t
sign_extend(
	uint64_t value,
	unsigned width)
{
	uint64_t sign;

	/* A set top bit is copied into every bit above it. */
	sign = (uint64_t)1 << (width - 1);
	if ((value & sign) != 0)
		return value | ~width_mask(width);

	return value;
}

/*
 * The names of the binary integer operations, in the order the reference
 * below numbers them.
 */
static const char *const binary_names[] = {
	"add", "sub", "mul", "sdiv", "udiv", "srem", "urem",
	"and", "or", "xor", "shl", "lshr", "ashr"
};

/*
 * Computes what a binary integer operation gives at a width, from the
 * two's-complement rules, with plain unsigned arithmetic.
 *
 * Division and remainder take operands that are not zero divisors or the
 * minimum divided by -1, and shifts take a count below the width.
 */
static uint64_t
reference_binary(
	unsigned operation,
	unsigned width,
	uint64_t a,
	uint64_t b)
{
	uint64_t mask;
	uint64_t sa;
	uint64_t sb;
	uint64_t quotient;
	uint64_t remainder;
	uint64_t magnitude_a;
	uint64_t magnitude_b;
	int negative_a;
	int negative_b;

	/* Works on the sign-extended values and, for division, on their magnitudes. */
	mask = width_mask(width);
	sa = sign_extend(a, width);
	sb = sign_extend(b, width);
	negative_a = ((sa >> 63) != 0);
	negative_b = ((sb >> 63) != 0);
	magnitude_a = sa;
	if (negative_a)
		magnitude_a = (uint64_t)0 - sa;

	magnitude_b = sb;
	if (negative_b)
		magnitude_b = (uint64_t)0 - sb;

	/* Computes by operation; signed division truncates toward zero. */
	switch (operation) {
	case 0:
		return (a + b) & mask;

	case 1:
		return (a - b) & mask;

	case 2:
		return (a * b) & mask;

	case 3:
		quotient = magnitude_a / magnitude_b;
		if (negative_a != negative_b)
			quotient = (uint64_t)0 - quotient;

		return quotient & mask;

	case 4:
		return (a / b) & mask;

	case 5:
		remainder = magnitude_a % magnitude_b;
		if (negative_a)
			remainder = (uint64_t)0 - remainder;

		return remainder & mask;

	case 6:
		return (a % b) & mask;

	case 7:
		return a & b;

	case 8:
		return a | b;

	case 9:
		return a ^ b;

	case 10:
		return (a << b) & mask;

	case 11:
		return a >> b;

	default:
		break;
	}

	/* An arithmetic right shift of a negative value shifts the complement and complements again. */
	if (negative_a)
		return ~(~sa >> b) & mask;

	return (sa >> b) & mask;
}

/*
 * Runs "result = operation a, b" at a width and checks that it equals the
 * expected value.
 */
static void
check_binary_case(
	const char *name,
	unsigned width,
	uint64_t a,
	uint64_t b,
	uint64_t expected)
{
	char text[TEXT_SIZE];
	char label[128];
	char hex_a[24];
	char hex_b[24];
	char hex_expected[24];

	/* Writes the program: compute, compare with the expected bits, return the comparison. */
	format_hex(hex_a, a);
	format_hex(hex_b, b);
	format_hex(hex_expected, expected);
	sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = %s.i%u %s, %s\n  v2 = icmp.eq.i%u v1, %s\n  ret v2\n}\n", name, width, hex_a, hex_b, width, hex_expected);
	sprintf(label, "%s.i%u %s, %s expected %s", name, width, hex_a, hex_b, hex_expected);
	expect_exit(label, text, 1);
}

/*
 * Runs a unary or conversion program whose body is one instruction on a
 * constant and checks the result against the expected bits.
 */
static void
check_unary_case(
	const char *opcode,
	uint64_t a,
	unsigned result_width,
	uint64_t expected)
{
	char text[TEXT_SIZE];
	char label[128];
	char hex_a[24];
	char hex_expected[24];

	format_hex(hex_a, a);
	format_hex(hex_expected, expected);
	sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = %s %s\n  v2 = icmp.eq.i%u v1, %s\n  ret v2\n}\n", opcode, hex_a, result_width, hex_expected);
	sprintf(label, "%s %s expected %s", opcode, hex_a, hex_expected);
	expect_exit(label, text, 1);
}

/*
 * Checks every integer operation at every width over the boundary values,
 * against the reference, and a few results worked out by hand.
 */
static void
test_int_ops(void)
{
	static const unsigned widths[] = { 8, 16, 32, 64 };
	unsigned width_index;
	unsigned operation;
	unsigned a_index;
	unsigned b_index;
	unsigned width;
	unsigned b_count;
	uint64_t values[7];
	uint64_t counts[3];
	uint64_t a;
	uint64_t b;
	uint64_t mask;
	uint64_t minimum;
	const uint64_t *b_values;
	char opcode[32];

	/* The operations over each width and over the boundary values: 0, 1, 2, 3, the largest signed, the smallest signed and all ones. */
	for (width_index = 0;
	     width_index < ZC_COUNTOF(widths);
	     width_index++) {
		width = widths[width_index];
		mask = width_mask(width);
		minimum = (uint64_t)1 << (width - 1);
		values[0] = 0;
		values[1] = 1;
		values[2] = 2;
		values[3] = 3;
		values[4] = minimum - 1;
		values[5] = minimum;
		values[6] = mask;
		counts[0] = 0;
		counts[1] = 1;
		counts[2] = width - 1;

		for (operation = 0;
		     operation < ZC_COUNTOF(binary_names);
		     operation++) {
			/* A shift takes a count below the width; the others take any boundary value. */
			if (operation >= 10) {
				b_values = counts;
				b_count = 3;
			} else {
				b_values = values;
				b_count = 7;
			}

			for (a_index = 0;
			     a_index < 7;
			     a_index++) {
				for (b_index = 0;
				     b_index < b_count;
				     b_index++) {
					a = values[a_index];
					b = b_values[b_index];

					/* A zero divisor, and the smallest signed value divided by -1, trap and are tested elsewhere. */
					if (operation >= 3 && operation <= 6 && b == 0)
						continue;

					if ((operation == 3 || operation == 5) && a == minimum && b == mask)
						continue;

					check_binary_case(binary_names[operation], width, a, b, reference_binary(operation, width, a, b));
				}
			}
		}
	}

	/* Results worked out by hand. */
	check_binary_case("add", 8, 0xff, 1, 0x00);
	check_binary_case("add", 8, 0x7f, 1, 0x80);
	check_binary_case("sub", 16, 0, 1, 0xffff);
	check_binary_case("mul", 32, 0x10000, 0x10000, 0);
	check_binary_case("mul", 64, 0xffffffffUL, 0xffffffffUL, make64(0xfffffffeUL, 0x00000001UL));
	check_binary_case("sdiv", 32, 0xfffffff9, 2, 0xfffffffd);
	check_binary_case("sdiv", 32, 7, 0xfffffffe, 0xfffffffd);
	check_binary_case("srem", 32, 0xfffffff9, 2, 0xffffffff);
	check_binary_case("srem", 32, 7, 0xfffffffe, 1);
	check_binary_case("udiv", 8, 0xff, 2, 0x7f);
	check_binary_case("urem", 8, 0xff, 16, 0x0f);
	check_binary_case("shl", 16, 0x8001, 1, 0x0002);
	check_binary_case("lshr", 8, 0x80, 7, 0x01);
	check_binary_case("ashr", 8, 0x80, 7, 0xff);
	check_binary_case("ashr", 32, 0x40000000, 30, 1);
	check_binary_case("ashr", 64, make64(0x80000000UL, 0), 63, ~(uint64_t)0);

	/* Negation and complement at each width. */
	for (width_index = 0;
	     width_index < ZC_COUNTOF(widths);
	     width_index++) {
		width = widths[width_index];
		mask = width_mask(width);
		minimum = (uint64_t)1 << (width - 1);
		values[0] = 0;
		values[1] = 1;
		values[2] = minimum;
		values[3] = mask;

		for (a_index = 0;
		     a_index < 4;
		     a_index++) {
			a = values[a_index];
			sprintf(opcode, "neg.i%u", width);
			check_unary_case(opcode, a, width, ((uint64_t)0 - a) & mask);
			sprintf(opcode, "not.i%u", width);
			check_unary_case(opcode, a, width, ~a & mask);
		}
	}

	check_unary_case("neg.i8", 0x80, 8, 0x80);
	check_unary_case("not.i16", 0x00ff, 16, 0xff00);
}

/*
 * Checks the conversions between integer widths and the ten integer
 * comparisons, against the reference.
 */
static void
test_int_convert_compare(void)
{
	static const unsigned widths[] = { 8, 16, 32, 64 };
	static const char *const conditions[] = { "eq", "ne", "slt", "sle", "sgt", "sge", "ult", "ule", "ugt", "uge" };
	unsigned from_index;
	unsigned to_index;
	unsigned from_width;
	unsigned to_width;
	unsigned a_index;
	unsigned b_index;
	unsigned condition;
	uint64_t values[5];
	uint64_t a;
	uint64_t b;
	uint64_t sa;
	uint64_t sb;
	uint64_t mask;
	uint64_t minimum;
	char opcode[32];
	char text[TEXT_SIZE];
	char label[128];
	char hex_a[24];
	char hex_b[24];
	int truth;

	/* Each width pair: sign extension and zero extension widen, truncation narrows. */
	for (from_index = 0;
	     from_index < ZC_COUNTOF(widths);
	     from_index++) {
		from_width = widths[from_index];
		mask = width_mask(from_width);
		minimum = (uint64_t)1 << (from_width - 1);
		values[0] = 0;
		values[1] = 1;
		values[2] = minimum - 1;
		values[3] = minimum;
		values[4] = mask;

		for (to_index = 0;
		     to_index < ZC_COUNTOF(widths);
		     to_index++) {
			to_width = widths[to_index];
			for (a_index = 0;
			     a_index < 5;
			     a_index++) {
				a = values[a_index];
				if (to_width > from_width) {
					sprintf(opcode, "sext.i%u.i%u", to_width, from_width);
					check_unary_case(opcode, a, to_width, sign_extend(a, from_width) & width_mask(to_width));
					sprintf(opcode, "zext.i%u.i%u", to_width, from_width);
					check_unary_case(opcode, a, to_width, a);
				} else if (to_width < from_width) {
					sprintf(opcode, "trunc.i%u.i%u", to_width, from_width);
					check_unary_case(opcode, a, to_width, a & width_mask(to_width));
				}
			}
		}
	}

	/* Each comparison at each width: signed ones order the sign-extended values, unsigned ones the raw ones. */
	for (from_index = 0;
	     from_index < ZC_COUNTOF(widths);
	     from_index++) {
		from_width = widths[from_index];
		mask = width_mask(from_width);
		minimum = (uint64_t)1 << (from_width - 1);
		values[0] = 0;
		values[1] = 1;
		values[2] = minimum - 1;
		values[3] = minimum;
		values[4] = mask;

		for (condition = 0;
		     condition < ZC_COUNTOF(conditions);
		     condition++) {
			for (a_index = 0;
			     a_index < 5;
			     a_index++) {
				for (b_index = 0;
				     b_index < 5;
				     b_index++) {
					a = values[a_index];
					b = values[b_index];

					/* Flipping the top bit of a sign-extended value turns the signed order into an unsigned one. */
					sa = sign_extend(a, from_width) ^ ((uint64_t)1 << 63);
					sb = sign_extend(b, from_width) ^ ((uint64_t)1 << 63);
					truth = 0;
					switch (condition) {
					case 0:
						truth = (a == b);
						break;

					case 1:
						truth = (a != b);
						break;

					case 2:
						truth = (sa < sb);
						break;

					case 3:
						truth = (sa <= sb);
						break;

					case 4:
						truth = (sa > sb);
						break;

					case 5:
						truth = (sa >= sb);
						break;

					case 6:
						truth = (a < b);
						break;

					case 7:
						truth = (a <= b);
						break;

					case 8:
						truth = (a > b);
						break;

					default:
						truth = (a >= b);
						break;
					}

					format_hex(hex_a, a);
					format_hex(hex_b, b);
					sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = icmp.%s.i%u %s, %s\n  ret v1\n}\n", conditions[condition], from_width, hex_a, hex_b);
					sprintf(label, "icmp.%s.i%u %s, %s", conditions[condition], from_width, hex_a, hex_b);
					expect_exit(label, text, truth);
				}
			}
		}
	}
}

/*
 * Checks that a zero divisor, the smallest signed value divided by -1 and a
 * shift count at or above the width stop the run with a trap.
 */
static void
test_div_traps(void)
{
	static const char *const division[] = { "sdiv", "udiv", "srem", "urem" };
	static const char *const shifts[] = { "shl", "lshr", "ashr" };
	static const unsigned widths[] = { 8, 16, 32, 64 };
	char text[TEXT_SIZE];
	char label[64];
	char hex[24];
	unsigned index;
	unsigned width_index;
	unsigned width;

	/* A zero divisor traps for each of the four operations at each width. */
	for (width_index = 0;
	     width_index < ZC_COUNTOF(widths);
	     width_index++) {
		width = widths[width_index];
		for (index = 0;
		     index < ZC_COUNTOF(division);
		     index++) {
			sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = %s.i%u 5, 0\n  ret 0\n}\n", division[index], width);
			sprintf(label, "%s.i%u by zero", division[index], width);
			expect_end(&zc_target_x86_64, NULL, label, text, IR_INTERP_TRAP, "division by zero");
		}
	}

	/* The smallest signed value divided by -1 overflows, for the signed operations only. */
	for (width_index = 0;
	     width_index < ZC_COUNTOF(widths);
	     width_index++) {
		width = widths[width_index];
		format_hex(hex, (uint64_t)1 << (width - 1));
		sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = sdiv.i%u %s, -1\n  ret 0\n}\n", width, hex);
		expect_end(&zc_target_x86_64, NULL, "sdiv minimum by -1", text, IR_INTERP_TRAP, "division overflow");
		sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = srem.i%u %s, -1\n  ret 0\n}\n", width, hex);
		expect_end(&zc_target_x86_64, NULL, "srem minimum by -1", text, IR_INTERP_TRAP, "division overflow");

		/* The unsigned operation takes the same bits as an ordinary dividend and divisor. */
		sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = udiv.i%u %s, -1\n  v2 = icmp.eq.i%u v1, 0\n  ret v2\n}\n", width, hex, width);
		expect_exit("udiv minimum by all ones", text, 1);
	}

	/* A shift count equal to the width, or above it, traps for each shift. */
	for (width_index = 0;
	     width_index < ZC_COUNTOF(widths);
	     width_index++) {
		width = widths[width_index];
		for (index = 0;
		     index < ZC_COUNTOF(shifts);
		     index++) {
			sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = %s.i%u 1, %u\n  ret 0\n}\n", shifts[index], width, width);
			sprintf(label, "%s.i%u by the width", shifts[index], width);
			expect_end(&zc_target_x86_64, NULL, label, text, IR_INTERP_TRAP, "shift count out of range");
		}
	}

	/* A trap names the function and, with no source location, the block and instruction. */
	expect_end(&zc_target_x86_64, NULL, "trap place", "func $main global () -> i32 {\nb0:\n  v1 = udiv.i32 1, 0\n  ret 0\n}\n", IR_INTERP_TRAP, "trap: division by zero in main at b0.0");
}

/*
 * Runs a floating-point program that computes v1 in the prelude, stores it
 * and compares the stored bits with the expected ones.
 */
static void
check_float_program(
	const char *label,
	const char *type,
	const char *prelude,
	const char *expected_bits)
{
	char text[TEXT_SIZE];
	const char *integer;
	unsigned size;

	/* The result is stored and read back as the integer of the same size, so that its bits can be compared. */
	integer = "i32";
	size = 4;
	if (strcmp(type, "f64") == 0) {
		integer = "i64";
		size = 8;
	}

	sprintf(text, "func $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n%s  v90 = slotaddr s0\n  store.%s [v90+0], v1 align %u\n  v91 = load.%s [v90+0] align %u\n  v92 = icmp.eq.%s v91, %s\n  ret v92\n}\n", prelude, type, size, integer, size, integer, expected_bits);
	expect_exit(label, text, 1);
}

/*
 * Checks one binary floating operation on two constants of a type against the
 * expected result bits.
 */
static void
check_float_binary(
	const char *operation,
	const char *type,
	const char *a_bits,
	const char *b_bits,
	const char *expected_bits)
{
	char prelude[512];
	char label[160];

	sprintf(prelude, "  v2 = const.%s %s\n  v3 = const.%s %s\n  v1 = %s.%s v2, v3\n", type, a_bits, type, b_bits, operation, type);
	sprintf(label, "%s.%s %s, %s", operation, type, a_bits, b_bits);
	check_float_program(label, type, prelude, expected_bits);
}

/*
 * Checks one floating comparison of two operands, each a constant or, when its
 * bits are written "nan", a NaN made by dividing zero by zero.
 */
static void
check_float_compare(
	const char *condition,
	const char *type,
	const char *a_bits,
	const char *b_bits,
	int expected)
{
	char text[TEXT_SIZE];
	char label[160];
	const char *a_name;
	const char *b_name;
	const char *a_value;
	const char *b_value;

	/* A NaN operand reads the register that holds the quotient; any other one reads its own constant. */
	a_name = "v2";
	a_value = a_bits;
	if (strcmp(a_bits, "nan") == 0) {
		a_name = "v11";
		a_value = "0x0";
	}

	b_name = "v3";
	b_value = b_bits;
	if (strcmp(b_bits, "nan") == 0) {
		b_name = "v11";
		b_value = "0x0";
	}

	sprintf(text, "func $main global () -> i32 {\nb0:\n  v10 = const.%s 0x0\n  v11 = fdiv.%s v10, v10\n  v2 = const.%s %s\n  v3 = const.%s %s\n  v4 = fcmp.%s.%s %s, %s\n  ret v4\n}\n", type, type, type, a_value, type, b_value, condition, type, a_name, b_name);
	sprintf(label, "fcmp.%s.%s %s, %s", condition, type, a_bits, b_bits);
	expect_exit(label, text, expected);
}

/*
 * Checks the floating operations and comparisons on binary32 and binary64,
 * with results given as the bits of IEEE 754.
 */
static void
test_float_ops(void)
{
	static const char *const conditions[] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	unsigned index;

	/* binary32: 1.0 + 2.0 = 3.0, and a sum that must be rounded: 0.1f + 0.2f = 0x3e99999a. */
	check_float_binary("fadd", "f32", "0x3f800000", "0x40000000", "0x40400000");
	check_float_binary("fadd", "f32", "0x3dcccccd", "0x3e4ccccd", "0x3e99999a");
	check_float_binary("fsub", "f32", "0x3f800000", "0x3f800000", "0x00000000");
	check_float_binary("fsub", "f32", "0x40400000", "0x40000000", "0x3f800000");
	check_float_binary("fmul", "f32", "0x40400000", "0x3f000000", "0x3fc00000");
	check_float_binary("fdiv", "f32", "0x3f800000", "0x40400000", "0x3eaaaaab");

	/* binary32 rounding: halfway cases go to the even neighbour, a tiny value stays subnormal. */
	check_float_binary("fadd", "f32", "0x4b800000", "0x3f800000", "0x4b800000");
	check_float_binary("fadd", "f32", "0x4b800000", "0x40400000", "0x4b800002");
	check_float_binary("fadd", "f32", "0x00000001", "0x00000001", "0x00000002");

	/* binary32 overflow and division by zero give infinities. */
	check_float_binary("fmul", "f32", "0x7f7fffff", "0x40000000", "0x7f800000");
	check_float_binary("fdiv", "f32", "0x3f800000", "0x00000000", "0x7f800000");
	check_float_binary("fdiv", "f32", "0xbf800000", "0x00000000", "0xff800000");

	/* binary64: the same kinds of results. */
	check_float_binary("fadd", "f64", "0x3ff0000000000000", "0x4000000000000000", "0x4008000000000000");
	check_float_binary("fadd", "f64", "0x3fb999999999999a", "0x3fc999999999999a", "0x3fd3333333333334");
	check_float_binary("fdiv", "f64", "0x3ff0000000000000", "0x4008000000000000", "0x3fd5555555555555");
	check_float_binary("fmul", "f64", "0x8000000000000000", "0x3ff0000000000000", "0x8000000000000000");
	check_float_binary("fmul", "f64", "0x0000000000000000", "0xbff0000000000000", "0x8000000000000000");
	check_float_binary("fsub", "f64", "0x4008000000000000", "0x3ff0000000000000", "0x4000000000000000");

	/* A negation flips the sign bit, of zero too. */
	check_float_program("fneg of +0.0", "f64", "  v2 = const.f64 0x0\n  v1 = fneg.f64 v2\n", "0x8000000000000000");
	check_float_program("fneg of 1.0f", "f32", "  v2 = const.f32 0x3f800000\n  v1 = fneg.f32 v2\n", "0xbf800000");

	/* Comparisons of ordinary values and of a NaN. */
	for (index = 0;
	     index < ZC_COUNTOF(conditions);
	     index++) {
		/* 1.0 against 2.0 is less, so only ne, lt and le hold. */
		check_float_compare(conditions[index], "f64", "0x3ff0000000000000", "0x4000000000000000", index == 1 || index == 2 || index == 3);

		/* Equal values: eq, le and ge hold. */
		check_float_compare(conditions[index], "f64", "0x3ff0000000000000", "0x3ff0000000000000", index == 0 || index == 3 || index == 5);

		/* A NaN is unordered: only not-equal holds, whichever side it is on. */
		check_float_compare(conditions[index], "f64", "nan", "0x3ff0000000000000", index == 1);
		check_float_compare(conditions[index], "f32", "0x3f800000", "nan", index == 1);
		check_float_compare(conditions[index], "f64", "nan", "nan", index == 1);
	}

	/* Positive and negative zero are equal. */
	check_float_compare("feq", "f64", "0x0000000000000000", "0x8000000000000000", 1);
	check_float_compare("flt", "f64", "0x8000000000000000", "0x0000000000000000", 0);

	/* Conversions: integer to floating (rounding when the integer has too many bits), and between formats. */
	check_float_program("sitofp.f64.i32 -2", "f64", "  v2 = const.i32 0xfffffffe\n  v1 = sitofp.f64.i32 v2\n", "0xc000000000000000");
	check_float_program("uitofp.f32.i32 4294967295", "f32", "  v2 = const.i32 0xffffffff\n  v1 = uitofp.f32.i32 v2\n", "0x4f800000");
	check_float_program("sitofp.f32.i64 16777217", "f32", "  v2 = const.i64 16777217\n  v1 = sitofp.f32.i64 v2\n", "0x4b800000");
	check_float_program("fpext.f64.f32 1.0", "f64", "  v2 = const.f32 0x3f800000\n  v1 = fpext.f64.f32 v2\n", "0x3ff0000000000000");
	check_float_program("fptrunc.f32.f64 0.1", "f32", "  v2 = const.f64 0x3fb999999999999a\n  v1 = fptrunc.f32.f64 v2\n", "0x3dcccccd");
	check_float_program("fptrunc.f32.f64 the largest float", "f32", "  v2 = const.f64 0x47efffffe0000000\n  v1 = fptrunc.f32.f64 v2\n", "0x7f7fffff");
	check_float_program("fptrunc.f32.f64 2^128", "f32", "  v2 = const.f64 0x47f0000000000000\n  v1 = fptrunc.f32.f64 v2\n", "0x7f800000");
	check_float_program("fptrunc then fpext 0.1", "f64", "  v2 = const.f64 0x3fb999999999999a\n  v3 = fptrunc.f32.f64 v2\n  v1 = fpext.f64.f32 v3\n", "0x3fb99999a0000000");
	check_float_program("fpext.f64.f32 -inf", "f64", "  v2 = const.f32 0xff800000\n  v1 = fpext.f64.f32 v2\n", "0xfff0000000000000");

	/* Float to integer truncates toward zero. */
	expect_exit("fptosi.i32.f64 -2.9", "func $main global () -> i32 {\nb0:\n  v1 = const.f64 0xc007333333333333\n  v2 = fptosi.i32.f64 v1\n  v3 = icmp.eq.i32 v2, 0xfffffffe\n  ret v3\n}\n", 1);
	expect_exit("fptoui.i8.f64 255.0", "func $main global () -> i32 {\nb0:\n  v1 = const.f64 0x406fe00000000000\n  v2 = fptoui.i8.f64 v1\n  v3 = icmp.eq.i8 v2, 0xff\n  ret v3\n}\n", 1);
	expect_exit("fptoui.i32.f32 0.5", "func $main global () -> i32 {\nb0:\n  v1 = const.f32 0x3f000000\n  v2 = fptoui.i32.f32 v1\n  ret v2\n}\n", 0);

	/* An out-of-range value or a NaN traps. */
	expect_end(&zc_target_x86_64, NULL, "fptoui 256 to i8", "func $main global () -> i32 {\nb0:\n  v1 = const.f64 0x4070000000000000\n  v2 = fptoui.i8.f64 v1\n  ret 0\n}\n", IR_INTERP_TRAP, "float to integer out of range");
	expect_end(&zc_target_x86_64, NULL, "fptosi nan", "func $main global () -> i32 {\nb0:\n  v1 = const.f64 0x0\n  v2 = fdiv.f64 v1, v1\n  v3 = fptosi.i32.f64 v2\n  ret 0\n}\n", IR_INTERP_TRAP, "float to integer out of range");
	expect_end(&zc_target_x86_64, NULL, "fptosi 2^31", "func $main global () -> i32 {\nb0:\n  v1 = const.f64 0x41e0000000000000\n  v2 = fptosi.i32.f64 v1\n  ret 0\n}\n", IR_INTERP_TRAP, "float to integer out of range");
}

/*
 * Runs an extended-precision program on x86_64: the stored object's bytes are
 * read back as the 8-byte significand, the 2-byte sign and exponent and the
 * six padding bytes, and compared with the expected ones.
 */
static void
check_f80_program(
	const char *label,
	const char *prelude,
	const char *significand,
	const char *sign_exponent)
{
	char text[TEXT_SIZE];

	sprintf(text, "func $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n%s  v90 = slotaddr s0\n  store.f80 [v90+0], v1 align 16\n  v91 = load.i64 [v90+0] align 8\n  v92 = load.i16 [v90+8] align 2\n  v93 = load.i16 [v90+10] align 2\n  v94 = load.i32 [v90+12] align 4\n  v95 = icmp.eq.i64 v91, %s\n  v96 = icmp.eq.i16 v92, %s\n  v97 = icmp.eq.i16 v93, 0\n  v98 = icmp.eq.i32 v94, 0\n  v99 = and.i32 v95, v96\n  v100 = and.i32 v99, v97\n  v101 = and.i32 v100, v98\n  ret v101\n}\n", prelude, significand, sign_exponent);
	expect_exit(label, text, 1);
}

/*
 * Runs a binary128 program on arm64, whose long double it is: the stored
 * object's two 8-byte halves are compared with the expected ones.
 */
static void
check_f128_program(
	const char *label,
	const char *prelude,
	const char *low,
	const char *high)
{
	char text[TEXT_SIZE];
	struct ir_interp_result result;
	unsigned long before;
	int started;

	sprintf(text, "func $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n%s  v90 = slotaddr s0\n  store.f128 [v90+0], v1 align 16\n  v91 = load.i64 [v90+0] align 8\n  v92 = load.i64 [v90+8] align 8\n  v93 = icmp.eq.i64 v91, %s\n  v94 = icmp.eq.i64 v92, %s\n  v95 = and.i32 v93, v94\n  ret v95\n}\n", prelude, low, high);
	before = check_failures;
	started = run_text(&zc_target_arm64, NULL, text, &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, 1);
	if (check_failures != before)
		printf("  case: %s\n  message: %s\n", label, result.message);

	ir_interp_result_free(&result);
}

/*
 * Checks the x87 extended and binary128 formats: the bytes of 1.0, sums and
 * quotients that need rounding, and conversions to and from other types.
 */
static void
test_f80_f128(void)
{
	/* x87: 1.0 is significand 0x8000000000000000, exponent 0x3fff, six zero bytes after the ten. */
	check_f80_program("f80 1.0", "  v1 = const.f80 0x3fff:0x8000000000000000\n", "0x8000000000000000", "0x3fff");
	check_f80_program("f80 1.0 + 1.0", "  v2 = const.f80 0x3fff:0x8000000000000000\n  v1 = fadd.f80 v2, v2\n", "0x8000000000000000", "0x4000");
	check_f80_program("f80 -2.0", "  v2 = const.f80 0x3fff:0x8000000000000000\n  v3 = fadd.f80 v2, v2\n  v1 = fneg.f80 v3\n", "0x8000000000000000", "0xc000");
	check_f80_program("f80 1/3", "  v2 = const.f80 0x3fff:0x8000000000000000\n  v3 = const.f80 0x4000:0xc000000000000000\n  v1 = fdiv.f80 v2, v3\n", "0xaaaaaaaaaaaaaaab", "0x3ffd");
	check_f80_program("f80 from f64 1.0", "  v2 = const.f64 0x3ff0000000000000\n  v1 = fpext.f80.f64 v2\n", "0x8000000000000000", "0x3fff");
	check_f80_program("f80 from i32 -3, negated", "  v2 = const.i32 0xfffffffd\n  v3 = sitofp.f80.i32 v2\n  v1 = fneg.f80 v3\n", "0xc000000000000000", "0x4000");

	/* x87 to binary64, and to an integer. */
	expect_exit("fptrunc f80 to f64", "func $main global () -> i32 {\nb0:\n  v1 = const.f80 0x3fff:0x8000000000000000\n  v2 = fptrunc.f64.f80 v1\n  v3 = const.f64 0x3ff0000000000000\n  v4 = fcmp.feq.f64 v2, v3\n  ret v4\n}\n", 1);
	expect_exit("fptosi f80", "func $main global () -> i32 {\nb0:\n  v1 = const.f80 0x4000:0xc000000000000000\n  v2 = fptosi.i32.f80 v1\n  ret v2\n}\n", 3);

	/* binary128: 1.0 is the high half 0x3fff000000000000 and a zero low half. */
	check_f128_program("f128 1.0", "  v1 = const.f128 0x3fff000000000000:0x0000000000000000\n", "0x0000000000000000", "0x3fff000000000000");
	check_f128_program("f128 1.0 + 1.0", "  v2 = const.f128 0x3fff000000000000:0x0000000000000000\n  v1 = fadd.f128 v2, v2\n", "0x0000000000000000", "0x4000000000000000");
	check_f128_program("f128 1/3", "  v2 = const.f128 0x3fff000000000000:0x0000000000000000\n  v3 = const.f128 0x4000800000000000:0x0000000000000000\n  v1 = fdiv.f128 v2, v3\n", "0x5555555555555555", "0x3ffd555555555555");
	check_f128_program("f128 from f64 -2.0", "  v2 = const.f64 0xc000000000000000\n  v1 = fpext.f128.f64 v2\n", "0x0000000000000000", "0xc000000000000000");
	check_f128_program("f128 from i64 5", "  v2 = const.i64 5\n  v1 = sitofp.f128.i64 v2\n", "0x0000000000000000", "0x4001400000000000");
}

/*
 * The text of a module with a 16-byte object $buf holding the bytes 1 to 16
 * and a read-only object $rom, with the built-ins a test may call declared,
 * to be followed by the body of $main.
 */
#define MEMORY_PRELUDE \
	"object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\n" \
	"object $rom size 8 align 8 local readonly {\n  bytes 01 02 03 04 05 06 07 08\n}\n" \
	"declare func $malloc\ndeclare func $free\ndeclare func $memcpy\n"

/*
 * Checks that every access outside a live region traps with the reason that
 * fits it: the bytes just past an object, null, a freed block, read-only
 * data, a returned frame; and that a stack of calls reuses its addresses.
 */
static void
test_memory_bounds(void)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	const struct zc_target *target;
	unsigned long before;
	int started;

	target = &zc_target_x86_64;

	/* The last byte of an object can be read, the byte after it cannot. */
	expect_exit("load of the last byte", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i8 [$buf+15] align 1\n  v2 = zext.i32.i8 v1\n  ret v2\n}\n", 16);
	expect_end(target, NULL, "load past the end", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i8 [$buf+16] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "load before the start", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i8 [$buf-1] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "load across the end", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i64 [$buf+12] align 4\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "load across the end by one byte", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i32 [$buf+13] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "store past the end", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  store.i8 [$buf+16], 1 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "store out of bounds");
	expect_exit("a wide load in bounds", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i32 [$buf+12] align 4\n  v2 = icmp.eq.i32 v1, 0x100f0e0d\n  ret v2\n}\n", 1);

	/* Addresses near null are in no region. */
	expect_end(target, NULL, "load of null", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i32 [0+0] align 4\n  ret v1\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "store near null", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  store.i32 [0+8], 1 align 4\n  ret 0\n}\n", IR_INTERP_TRAP, "store out of bounds");

	/* A read-only object can be read and not written. */
	expect_exit("read of a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = load.i8 [$rom+7] align 1\n  v2 = zext.i32.i8 v1\n  ret v2\n}\n", 8);
	expect_end(target, NULL, "write of a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  store.i8 [$rom+0], 1 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");

	/* A heap block: usable inside, trapping past its end, after free and on a second free. */
	expect_exit("heap block", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  store.i64 [v1+0], 0x0102030405060708 align 8\n  v2 = load.i8 [v1+7] align 1\n  call.void $free(i64 v1)\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", 1);
	expect_end(target, NULL, "heap overflow", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  v2 = load.i8 [v1+8] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
	expect_end(target, NULL, "use after free", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  call.void $free(i64 v1)\n  v2 = load.i8 [v1+0] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "use after free");
	expect_end(target, NULL, "double free", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  call.void $free(i64 v1)\n  call.void $free(i64 v1)\n  ret 0\n}\n", IR_INTERP_TRAP, "double free");
	expect_end(target, NULL, "free of an interior pointer", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  v2 = add.i64 v1, 1\n  call.void $free(i64 v2)\n  ret 0\n}\n", IR_INTERP_TRAP, "invalid free");
	expect_end(target, NULL, "free of a global", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf\n  call.void $free(i64 v1)\n  ret 0\n}\n", IR_INTERP_TRAP, "invalid free");
	expect_exit("free of null", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  call.void $free(i64 0)\n  ret 0\n}\n", 0);
	expect_exit("freed addresses are not reused", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  call.void $free(i64 v1)\n  v2 = call.i64 $malloc(i64 8)\n  v3 = icmp.ne.i64 v1, v2\n  ret v3\n}\n", 1);
	expect_exit("malloc of zero bytes", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 0)\n  v2 = icmp.ne.i64 v1, 0\n  ret v2\n}\n", 1);

	/* A block from alloca can be used up to its size. */
	expect_exit("alloca block", "func $main global () -> i32 {\nb0:\n  v1 = alloca 16 align 8\n  store.i8 [v1+15], 9 align 1\n  v2 = load.i8 [v1+15] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", 9);
	expect_end(target, NULL, "alloca overflow", "func $main global () -> i32 {\nb0:\n  v1 = alloca 16 align 8\n  store.i8 [v1+16], 9 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "store out of bounds");

	/* memcpy and memset check their ranges, and a copy of overlapping ranges traps. */
	expect_exit("memcpy and memset", join(MEMORY_PRELUDE, "func $main global () -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = globaladdr $buf\n  memcpy [v1], [v2] size 16 align 8\n  v6 = add.i64 v1, 4\n  memset [v6], 0xaa size 4 align 1\n  v3 = load.i32 [v1+4] align 4\n  v4 = load.i8 [v1+8] align 1\n  v5 = icmp.eq.i32 v3, 0xaaaaaaaa\n  v7 = icmp.eq.i8 v4, 9\n  v8 = and.i32 v5, v7\n  ret v8\n}\n", NULL), 1);
	expect_end(target, NULL, "memcpy past the end", MEMORY_PRELUDE "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = globaladdr $buf\n  memcpy [v1], [v2] size 16 align 8\n  ret 0\n}\n", IR_INTERP_TRAP, "store out of bounds");
	expect_end(target, NULL, "memcpy of overlapping ranges", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf\n  v2 = add.i64 v1, 4\n  memcpy [v2], [v1] size 8 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "overlapping memcpy");
	expect_end(target, NULL, "builtin memcpy of overlapping ranges", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf\n  v2 = add.i64 v1, 4\n  v3 = call.i64 $memcpy(i64 v2, i64 v1, i64 8)\n  ret 0\n}\n", IR_INTERP_TRAP, "overlapping memcpy");
	expect_end(target, NULL, "memset of a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $rom\n  memset [v1], 0 size 4 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");

	/* The slots of one frame are apart: one byte past a slot is in no slot. */
	expect_end(target, NULL, "past a slot", "func $main global () -> i32 {\n  slot s0 size 16 align 16 taken\n  slot s1 size 16 align 16 taken\nb0:\n  v1 = slotaddr s0\n  v2 = load.i8 [v1+16] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");

	/* A frame's slot is gone once the call returns: a pointer kept past the return reads outside every region. */
	expect_end(target, NULL, "returned frame", "func $leak local () -> i64 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  ret v1\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i64 $leak()\n  v2 = load.i32 [v1+0] align 4\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");

	/* The stack is reused: a million calls that each use a slot run within a memory limit of 64 KiB, so no call leaks its frame. */
	ir_interp_options_init(&options);
	options.memory_limit = 65536;
	before = check_failures;
	started = run_text(target, &options,
		"func $leaf local (i32 v1) -> i32 {\n  slot s0 size 64 align 8 local\nb0:\n  v2 = slotaddr s0\n  store.i32 [v2+0], v1 align 4\n  v3 = load.i32 [v2+0] align 4\n  ret v3\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = const.i32 0\n  br b1\nb1:\n  v2 = icmp.ult.i32 v1, 1000000\n  cbr v2, b2, b3\nb2:\n  v3 = call.i32 $leaf(i32 v1)\n  v1 = add.i32 v1, 1\n  br b1\nb3:\n  ret 0\n}\n",
		&result);
	if (started) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 0);
		CHECK(result.steps > 5000000);
		if (check_failures != before)
			printf("  case: a million calls\n  message: %s\n", result.message);

		ir_interp_result_free(&result);
	}
}

/*
 * Checks calls: arguments, results, recursion, calls through a function
 * pointer, aggregates passed and returned by value, floating arguments, and
 * the traps for a bad callee.
 */
static void
test_calls_and_blk(void)
{
	const struct zc_target *target;

	target = &zc_target_x86_64;

	/* A direct call returns its result; recursion reaches fib(15) = 610 (the exit code is the value). */
	expect_exit("fib", "func $fib local (i32 v1) -> i32 {\nb0:\n  v2 = icmp.slt.i32 v1, 2\n  cbr v2, b1, b2\nb1:\n  ret v1\nb2:\n  v3 = sub.i32 v1, 1\n  v4 = call.i32 $fib(i32 v3)\n  v5 = sub.i32 v1, 2\n  v6 = call.i32 $fib(i32 v5)\n  v7 = add.i32 v4, v6\n  ret v7\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i32 $fib(i32 15)\n  ret v1\n}\n", 610);

	/* A narrow parameter and a narrow result keep their width. */
	expect_exit("narrow parameter", "func $low local (i8 v1) -> i8 {\nb0:\n  v2 = add.i8 v1, 1\n  ret v2\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i8 $low(i8 255)\n  v2 = zext.i32.i8 v1\n  ret v2\n}\n", 0);

	/* A call through a function pointer made from a symbol's address. */
	expect_exit("indirect call", "func $double local (i32 v1) -> i32 {\nb0:\n  v2 = add.i32 v1, v1\n  ret v2\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $double\n  v2 = call.i32 v1(i32 21)\n  ret v2\n}\n", 42);

	/* A function that is discardable is defined like any other. */
	expect_exit("discardable function", "func $helper local discardable () -> i32 {\nb0:\n  ret 7\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i32 $helper()\n  ret v1\n}\n", 7);

	/* Floating arguments and results: half of 42.0 converted back to an integer. */
	expect_exit("floating argument", "func $half local (f64 v1) -> f64 {\nb0:\n  v2 = const.f64 0x4000000000000000\n  v3 = fdiv.f64 v1, v2\n  ret v3\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = const.f64 0x4045000000000000\n  v2 = call.f64 $half(f64 v1)\n  v3 = fptosi.i32.f64 v2\n  ret v3\n}\n", 21);

	/* A callee that is not a function, or has no body and is no built-in, traps. */
	expect_end(target, NULL, "call of a data address", "object $data size 16 align 8 local {\n  bytes 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $data\n  v2 = call.i32 v1()\n  ret 0\n}\n", IR_INTERP_TRAP, "call through non-function pointer");
	expect_end(target, NULL, "call into the middle of a function", "func $f local () -> i32 {\nb0:\n  ret 0\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $f+8\n  v2 = call.i32 v1()\n  ret 0\n}\n", IR_INTERP_TRAP, "call through non-function pointer");
	expect_end(target, NULL, "call of null", "func $main global () -> i32 {\nb0:\n  v1 = const.i64 0\n  v2 = call.i32 v1()\n  ret 0\n}\n", IR_INTERP_TRAP, "call through non-function pointer");
	expect_end(target, NULL, "call of an unknown function", "declare func $nosuch\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i32 $nosuch()\n  ret 0\n}\n", IR_INTERP_TRAP, "undefined function nosuch");

	/* An aggregate passed by value is copied: the callee's writes do not reach the caller's object. */
	expect_exit("blk by value",
		"agg A0 size 16 align 8 leaves 0:i64 8:i64\n"
		"func $modify local (blk A0 s0) -> i64 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 99 align 8\n  v2 = load.i64 [v1+8] align 8\n  ret v2\n}\n"
		"func $main global () -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 5 align 8\n  store.i64 [v1+8], 7 align 8\n  v2 = call.i64 $modify(blk A0 v1)\n  v3 = load.i64 [v1+0] align 8\n  v4 = mul.i64 v3, 10\n  v5 = add.i64 v4, v2\n  v6 = trunc.i32.i64 v5\n  ret v6\n}\n", 57);

	/* An aggregate returned by value is copied to the caller's object. */
	expect_exit("blk return",
		"agg A0 size 16 align 8 leaves 0:i64 8:i64\n"
		"func $make local (i64 v1) -> blk A0 {\n  slot s0 size 16 align 8 taken\nb0:\n  v2 = slotaddr s0\n  store.i64 [v2+0], v1 align 8\n  v3 = add.i64 v1, 1\n  store.i64 [v2+8], v3 align 8\n  ret v2\n}\n"
		"func $main global () -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  call.blk $make(i64 40) ret A0 [v1]\n  v2 = load.i64 [v1+0] align 8\n  v3 = load.i64 [v1+8] align 8\n  v4 = add.i64 v2, v3\n  v5 = trunc.i32.i64 v4\n  ret v5\n}\n", 81);

	/* exit stops the run from a nested call; abort has its own status. */
	expect_exit("exit from a nested call", "declare func $exit\nfunc $inner local () -> void {\nb0:\n  call.void $exit(i32 33)\n  ret\n}\nfunc $outer local () -> void {\nb0:\n  call.void $inner()\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  call.void $outer()\n  ret 1\n}\n", 33);
	expect_end(target, NULL, "abort", "declare func $abort\nfunc $main global () -> i32 {\nb0:\n  call.void $abort()\n  ret 1\n}\n", IR_INTERP_ABORT, NULL);
}

/*
 * Checks variable arguments: integers, floating values and aggregates read in
 * order, va_copy, an argument read past the end, and va_start with none.
 */
static void
test_varargs(void)
{
	const struct zc_target *target;

	target = &zc_target_x86_64;

	/* int, long, double and a 16-byte aggregate come back in order: 1 + 2 + 3 + 40 + 5 plus the fixed 100. */
	expect_exit("mixed varargs", join(
		"agg A0 size 16 align 8 leaves 0:i64 8:i64\n"
		"func $sum local (i32 v1, ...) -> i64 {\n  slot s0 size 24 align 8 taken\n  slot s1 size 16 align 8 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = slotaddr s1\n  vastart [v2]\n"
		"  v4 = vaarg.i32 [v2]\n  v5 = vaarg.i64 [v2]\n  v6 = vaarg.f64 [v2]\n  vaarg.blk A0 [v2], [v3]\n  v7 = vaarg.i32 [v2]\n  vaend [v2]\n",
		"  v8 = zext.i64.i32 v4\n  v9 = add.i64 v8, v5\n  v10 = fptosi.i64.f64 v6\n  v11 = add.i64 v9, v10\n  v12 = load.i64 [v3+0] align 8\n  v13 = add.i64 v11, v12\n  v14 = zext.i64.i32 v7\n  v15 = add.i64 v13, v14\n  v16 = zext.i64.i32 v1\n  v17 = add.i64 v15, v16\n  ret v17\n}\n",
		"func $main global () -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 40 align 8\n  store.i64 [v1+8], 99 align 8\n  v2 = const.f64 0x4008000000000000\n  v3 = call.i64 $sum(i32 100, i32 1, i64 2, f64 v2, blk A0 v1, i32 5) fixed 1 variadic\n  v4 = trunc.i32.i64 v3\n  ret v4\n}\n"), 151);

	/* va_copy makes an independent cursor: the copy reads what the original reads next. */
	expect_exit("va_copy",
		"func $f local (i32 v1, ...) -> i32 {\n  slot s0 size 24 align 8 taken\n  slot s1 size 24 align 8 taken\nb0:\n"
		"  v2 = slotaddr s0\n  v3 = slotaddr s1\n  vastart [v2]\n"
		"  v4 = vaarg.i32 [v2]\n  vacopy [v3], [v2]\n  v5 = vaarg.i32 [v2]\n  v6 = vaarg.i32 [v3]\n  v7 = vaarg.i32 [v2]\n  vaend [v3]\n  vaend [v2]\n"
		"  v8 = add.i32 v4, v5\n  v9 = add.i32 v8, v6\n  v10 = add.i32 v9, v7\n  ret v10\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = call.i32 $f(i32 0, i32 10, i32 20, i32 30) fixed 1 variadic\n  ret v1\n}\n", 80);

	/* Reading more arguments than were passed traps. */
	expect_end(target, NULL, "va_arg past the end",
		"func $f local (i32 v1, ...) -> i32 {\n  slot s0 size 24 align 8 taken\nb0:\n  v2 = slotaddr s0\n  vastart [v2]\n  v3 = vaarg.i32 [v2]\n  v4 = vaarg.i32 [v2]\n  ret v4\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = call.i32 $f(i32 0, i32 10) fixed 1 variadic\n  ret v1\n}\n", IR_INTERP_TRAP, "va_arg past the end");
	expect_end(target, NULL, "va_arg with no arguments",
		"func $f local (i32 v1, ...) -> i32 {\n  slot s0 size 24 align 8 taken\nb0:\n  v2 = slotaddr s0\n  vastart [v2]\n  v3 = vaarg.i32 [v2]\n  ret v3\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = call.i32 $f(i32 0) fixed 1 variadic\n  ret v1\n}\n", IR_INTERP_TRAP, "va_arg past the end");

	/* A variadic function called many times does not leak: the run ends within a small memory limit. */
	expect_exit("variadic calls in a loop",
		"func $f local (i32 v1, ...) -> i32 {\n  slot s0 size 24 align 8 taken\nb0:\n  v2 = slotaddr s0\n  vastart [v2]\n  v3 = vaarg.i32 [v2]\n  vaend [v2]\n  ret v3\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = const.i32 0\n  br b1\nb1:\n  v2 = icmp.ult.i32 v1, 200000\n  cbr v2, b2, b3\nb2:\n  v3 = call.i32 $f(i32 0, i32 7) fixed 1 variadic\n  v1 = add.i32 v1, 1\n  br b1\nb3:\n  ret 3\n}\n", 3);
}

/*
 * Runs a program that prints one format with the arguments and checks the
 * output and the count of bytes printf returned.
 *
 * Objects $fmt (the format) and $str ("hello") are in the module; main passes
 * v2, the address of $str, so that a case can name it.
 */
static void
check_printf_on(
	const struct zc_target *target,
	const char *pointer,
	const char *format,
	const char *arguments,
	const char *expected)
{
	char text[TEXT_SIZE];
	char bytes[512];
	char label[200];
	const char *separator;
	unsigned index;
	size_t length;

	/* The format is written out as hexadecimal bytes with a NUL. */
	length = strlen(format);
	bytes[0] = '\0';
	for (index = 0;
	     index <= length;
	     index++)
		sprintf(bytes + strlen(bytes), " %02x", (unsigned)(unsigned char)format[index]);

	/* The arguments, if any, follow the format with a comma. */
	separator = "";
	if (arguments[0] != '\0')
		separator = ", ";

	sprintf(text, "object $fmt size %lu align 1 local readonly string {\n  bytes%s\n}\nobject $str size 6 align 1 local readonly string {\n  bytes 68 65 6c 6c 6f 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v2 = globaladdr $str\n  v3 = call.i32 $printf(%s v1%s%s) fixed 1 variadic\n  ret v3\n}\n", (unsigned long)length + 1, bytes, pointer, separator, arguments);
	sprintf(label, "printf(\"%s\", %s)", format, arguments);
	expect_output_on(target, NULL, label, text, expected, (int)strlen(expected));
}

/*
 * Runs check_printf on x86_64, where an address is an i64.
 */
static void
check_printf(
	const char *format,
	const char *arguments,
	const char *expected)
{
	check_printf_on(&zc_target_x86_64, "i64", format, arguments, expected);
}

/*
 * Checks the printf subset: each conversion, flags, width, precision and the
 * "l" length, with outputs written by hand from the C90 rules; the other
 * built-ins; and the conversions that are refused.
 */
static void
test_builtins_printf(void)
{
	const struct zc_target *target;

	target = &zc_target_x86_64;

	/* The conversions. */
	check_printf("plain text", "", "plain text");
	check_printf("%d", "i32 42", "42");
	check_printf("%d", "i32 0xffffffd6", "-42");
	check_printf("%i", "i32 7", "7");
	check_printf("%d", "i32 0x80000000", "-2147483648");
	check_printf("%u", "i32 0xffffffff", "4294967295");
	check_printf("%x", "i32 255", "ff");
	check_printf("%x", "i32 0xffffffff", "ffffffff");
	check_printf("%X", "i32 0xbeef", "BEEF");
	check_printf("%o", "i32 8", "10");
	check_printf("%c", "i32 65", "A");
	check_printf("%s", "i64 v2", "hello");
	check_printf("%%", "", "%");
	check_printf("100%%", "", "100%");
	check_printf("%p", "i64 0x1234", "0x1234");
	check_printf("%d %d", "i32 1, i32 2", "1 2");

	/* The "l" length reads 64 bits; without it only the low 32 are read. */
	check_printf("%ld", "i64 0xffffffffffffffff", "-1");
	check_printf("%lu", "i64 0xffffffffffffffff", "18446744073709551615");
	check_printf("%lx", "i64 0x123456789abcdef0", "123456789abcdef0");
	check_printf("%lo", "i64 0x8000000000000000", "1000000000000000000000");
	check_printf("%lu", "i64 0x100000000", "4294967296");
	check_printf("%u", "i64 0x100000001", "1");

	/* On an ILP32 target "l" reads 32 bits, and a negative long is sign-extended from them. */
	{
		static const struct {
			const struct zc_target *target;
			const char *name;
		} narrow[] = {
			{ &zc_target_i386, "i386" },
			{ &zc_target_ppc32, "ppc32" },
			{ &zc_target_m68k, "m68k" }
		};
		unsigned index;

		for (index = 0;
		     index < sizeof narrow / sizeof narrow[0];
		     index++) {
			const struct zc_target *narrow_target;

			narrow_target = narrow[index].target;
			check_printf_on(narrow_target, "i32", "%ld", "i32 0xfffffffe", "-2");
			check_printf_on(narrow_target, "i32", "%li", "i32 0xfffffffe", "-2");
			check_printf_on(narrow_target, "i32", "%ld", "i32 0x80000000", "-2147483648");
			check_printf_on(narrow_target, "i32", "%ld", "i32 0x7fffffff", "2147483647");
			check_printf_on(narrow_target, "i32", "%5ld", "i32 0xfffffffe", "   -2");
			check_printf_on(narrow_target, "i32", "%05ld", "i32 0xfffffffe", "-0002");
			check_printf_on(narrow_target, "i32", "%.3ld", "i32 0xfffffffe", "-002");
			check_printf_on(narrow_target, "i32", "%lu", "i32 0xfffffffe", "4294967294");
			check_printf_on(narrow_target, "i32", "%lu", "i32 0x80000000", "2147483648");
			check_printf_on(narrow_target, "i32", "%lx", "i32 0xfffffffe", "fffffffe");
			check_printf_on(narrow_target, "i32", "%d", "i32 0xfffffffe", "-2");

			/* A value wider than the target's long is cut to it, so a mismatched argument cannot set bit 63. */
			check_printf_on(narrow_target, "i32", "%ld", "i64 0x1fffffffe", "-2");
		}
	}

	/* Width, the "-" and "0" flags and precision. */
	check_printf("%5d", "i32 42", "   42");
	check_printf("%-5d|", "i32 42", "42   |");
	check_printf("%05d", "i32 42", "00042");
	check_printf("%05d", "i32 0xffffffd6", "-0042");
	check_printf("%.3d", "i32 5", "005");
	check_printf("%8.3d", "i32 5", "     005");
	check_printf("%08.3d", "i32 5", "     005");
	check_printf("%.0d", "i32 0", "");
	check_printf("%5s", "i64 v2", "hello");
	check_printf("%8s", "i64 v2", "   hello");
	check_printf("%-8s|", "i64 v2", "hello   |");
	check_printf("%.3s", "i64 v2", "hel");
	check_printf("%.10s", "i64 v2", "hello");
	check_printf("%6.2s|", "i64 v2", "    he|");
	check_printf("%3c|", "i32 120", "  x|");
	check_printf("%-3c|", "i32 120", "x  |");
	check_printf("%08lx", "i64 0xabc", "00000abc");
	check_printf("%10p", "i64 0x10", "      0x10");
	check_printf("%2d", "i32 12345", "12345");

	/* The conversions that are not supported trap, as does a format that stops in the middle of one. */
	expect_end(target, NULL, "%f", "object $fmt size 3 align 1 local readonly string {\n  bytes 25 66 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v2 = const.f64 0x3ff0000000000000\n  v3 = call.i32 $printf(i64 v1, f64 v2) fixed 1 variadic\n  ret 0\n}\n", IR_INTERP_TRAP, "unsupported printf conversion");
	expect_end(target, NULL, "%+d", "object $fmt size 4 align 1 local readonly string {\n  bytes 25 2b 64 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v3 = call.i32 $printf(i64 v1, i32 1) fixed 1 variadic\n  ret 0\n}\n", IR_INTERP_TRAP, "unsupported printf conversion");
	expect_end(target, NULL, "%#x", "object $fmt size 4 align 1 local readonly string {\n  bytes 25 23 78 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v3 = call.i32 $printf(i64 v1, i32 1) fixed 1 variadic\n  ret 0\n}\n", IR_INTERP_TRAP, "unsupported printf conversion");
	expect_end(target, NULL, "trailing %", "object $fmt size 3 align 1 local readonly string {\n  bytes 61 25 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v3 = call.i32 $printf(i64 v1) fixed 1 variadic\n  ret 0\n}\n", IR_INTERP_TRAP, "unsupported printf conversion");
	expect_end(target, NULL, "%s of null", "object $fmt size 3 align 1 local readonly string {\n  bytes 25 73 00\n}\ndeclare func $printf\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt\n  v3 = call.i32 $printf(i64 v1, i64 0) fixed 1 variadic\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");

	/* putchar writes a byte, returns it, and converts to unsigned char first. */
	expect_output(NULL, "putchar", "declare func $putchar\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i32 $putchar(i32 72)\n  v2 = call.i32 $putchar(i32 0x169)\n  ret v1\n}\n", "Hi", 72);

	/* strlen counts up to the NUL and traps if there is none inside the object. */
	expect_exit("strlen", MEMORY_PRELUDE "declare func $strlen\nobject $s size 6 align 1 local readonly string {\n  bytes 68 65 6c 6c 6f 00\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $s\n  v2 = call.i64 $strlen(i64 v1)\n  v3 = trunc.i32.i64 v2\n  ret v3\n}\n", 5);
	expect_end(target, NULL, "strlen without a NUL", MEMORY_PRELUDE "declare func $strlen\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf\n  v2 = call.i64 $strlen(i64 v1)\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");

	/* memset and memcpy through the built-ins, and malloc'd memory read back with printf. */
	expect_output(NULL, "builtin memset and memcpy", "declare func $malloc\ndeclare func $memset\ndeclare func $printf\nobject $fmt size 4 align 1 local readonly string {\n  bytes 25 73 0a 00\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 8)\n  v2 = call.i64 $memset(i64 v1, i32 0x41, i64 7)\n  v3 = add.i64 v1, 7\n  store.i8 [v3+0], 0 align 1\n  v4 = globaladdr $fmt\n  v5 = call.i32 $printf(i64 v4, i64 v1) fixed 1 variadic\n  ret v5\n}\n", "AAAAAAA\n", 8);

	/* exit sets the exit code. */
	expect_exit("exit(3)", "declare func $exit\nfunc $main global () -> i32 {\nb0:\n  call.void $exit(i32 3)\n  ret 9\n}\n", 3);
	expect_exit("exit(-1)", "declare func $exit\nfunc $main global () -> i32 {\nb0:\n  call.void $exit(i32 0xffffffff)\n  ret 9\n}\n", -1);

	/* A malloc larger than the memory limit returns null. */
	expect_exit("malloc beyond the limit", "declare func $malloc\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i64 $malloc(i64 0x40000000)\n  v2 = icmp.eq.i64 v1, 0\n  ret v2\n}\n", 1);
}

/*
 * Checks the limits: steps, call depth, memory and output.
 */
static void
test_limits(void)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	const struct zc_target *target;
	int started;

	target = &zc_target_x86_64;

	/* A loop that never ends stops at the step limit, having counted one step past it. */
	ir_interp_options_init(&options);
	options.step_limit = 1000;
	started = run_text(target, &options, "func $main global () -> i32 {\nb0:\n  br b0\n}\n", &result);
	if (started) {
		CHECK_I64(result.status, IR_INTERP_LIMIT);
		CHECK(strstr(result.message, "step limit exceeded") != NULL);
		CHECK_U64(result.steps, 1001);
		ir_interp_result_free(&result);
	}

	/* A program of exactly the limit's steps is not stopped; one more step is. */
	options.step_limit = 3;
	expect_end(target, &options, "within the step limit", "func $main global () -> i32 {\nb0:\n  v1 = const.i32 1\n  v2 = add.i32 v1, v1\n  ret v2\n}\n", IR_INTERP_EXIT, NULL);
	options.step_limit = 2;
	expect_end(target, &options, "one step over", "func $main global () -> i32 {\nb0:\n  v1 = const.i32 1\n  v2 = add.i32 v1, v1\n  ret v2\n}\n", IR_INTERP_LIMIT, "step limit exceeded");

	/* A call that never ends stops at the depth limit (or, below it, when the host stack is used up). */
	expect_end(target, NULL, "infinite recursion", "func $f local () -> void {\nb0:\n  call.void $f()\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  call.void $f()\n  ret 0\n}\n", IR_INTERP_LIMIT, "call depth limit exceeded");

	/* A chosen depth limit is exact: 40 nested calls fit in 50, 100 do not. */
	ir_interp_options_init(&options);
	options.depth_limit = 50;
	expect_end(target, &options, "recursion of 40 under a limit of 50", "func $down local (i32 v1) -> void {\nb0:\n  v2 = icmp.eq.i32 v1, 0\n  cbr v2, b1, b2\nb1:\n  ret\nb2:\n  v3 = sub.i32 v1, 1\n  call.void $down(i32 v3)\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  call.void $down(i32 40)\n  ret 0\n}\n", IR_INTERP_EXIT, NULL);
	expect_end(target, &options, "recursion of 100 under a limit of 50", "func $down local (i32 v1) -> void {\nb0:\n  v2 = icmp.eq.i32 v1, 0\n  cbr v2, b1, b2\nb1:\n  ret\nb2:\n  v3 = sub.i32 v1, 1\n  call.void $down(i32 v3)\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  call.void $down(i32 100)\n  ret 0\n}\n", IR_INTERP_LIMIT, "call depth limit exceeded");

	/* A deep recursion that is within the default limit runs to the end, whatever the host's stack is. */
	expect_end(target, NULL, "recursion of 9000 under the default limit", "func $down local (i32 v1) -> void {\nb0:\n  v2 = icmp.eq.i32 v1, 0\n  cbr v2, b1, b2\nb1:\n  ret\nb2:\n  v3 = sub.i32 v1, 1\n  call.void $down(i32 v3)\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  call.void $down(i32 9000)\n  ret 0\n}\n", IR_INTERP_EXIT, NULL);

	/* Memory: allocas that add up past the limit stop the run, and so does one that is larger than the limit. */
	ir_interp_options_init(&options);
	options.memory_limit = 4 * 1024 * 1024;
	expect_end(target, &options, "alloca beyond the memory limit", "func $main global () -> i32 {\nb0:\n  br b1\nb1:\n  v1 = alloca 1048576 align 16\n  br b1\n}\n", IR_INTERP_LIMIT, "memory limit exceeded");
	expect_end(target, &options, "an object beyond the memory limit", "func $main global () -> i32 {\nb0:\n  v1 = alloca 0x100000000 align 16\n  ret 0\n}\n", IR_INTERP_LIMIT, "memory limit exceeded");

	/* Output: a program that prints without end stops at the memory limit. */
	ir_interp_options_init(&options);
	options.memory_limit = 100;
	expect_end(target, &options, "endless output", "declare func $putchar\nfunc $main global () -> i32 {\nb0:\n  br b1\nb1:\n  v1 = call.i32 $putchar(i32 65)\n  br b1\n}\n", IR_INTERP_LIMIT, "output limit exceeded");
}

/*
 * Checks main(argc, argv): the argument strings and the null at the end.
 */
static void
test_argv(void)
{
	static const char *const arguments[] = { "prog", "hello", "x" };
	struct ir_interp_options options;
	struct ir_interp_result result;
	int started;

	ir_interp_options_init(&options);
	options.argc = 3;
	options.argv = arguments;

	/* argc is the first parameter, and the second names an array of the strings' addresses ending in null. */
	started = run_text(&zc_target_x86_64, &options,
		"declare func $printf\nobject $fmt size 10 align 1 local readonly string {\n  bytes 25 73 20 25 73 20 25 63 0a 00\n}\n"
		"func $main global (i32 v1, i64 v2) -> i32 {\nb0:\n  v3 = load.i64 [v2+8] align 8\n  v4 = load.i64 [v2+16] align 8\n  v5 = load.i8 [v4+0] align 1\n  v12 = zext.i32.i8 v5\n  v6 = load.i64 [v2+24] align 8\n  v7 = globaladdr $fmt\n  v8 = call.i32 $printf(i64 v7, i64 v3, i64 v3, i32 v12) fixed 1 variadic\n  v9 = icmp.eq.i64 v6, 0\n  v10 = mul.i32 v1, 10\n  v11 = add.i32 v10, v9\n  ret v11\n}\n",
		&result);
	if (started) {
		CHECK_I64(result.status, IR_INTERP_EXIT);

		/* argc is 3 and the final pointer is null: 3 * 10 + 1. */
		CHECK_I64(result.exit_code, 31);
		CHECK_U64(result.output.length, 14);
		if (result.output.length == 14)
			CHECK_MEM(result.output.data, "hello hello x\n", 14);

		ir_interp_result_free(&result);
	}

	/* A program that takes no parameters runs the same with arguments given. */
	expect_exit("main without parameters", "func $main global () -> i32 {\nb0:\n  ret 4\n}\n", 4);

	/* The argument strings can be written: they are ordinary memory. */
	started = run_text(&zc_target_x86_64, &options,
		"func $main global (i32 v1, i64 v2) -> i32 {\nb0:\n  v3 = load.i64 [v2+8] align 8\n  store.i8 [v3+0], 72 align 1\n  v4 = load.i8 [v3+0] align 1\n  v5 = zext.i32.i8 v4\n  ret v5\n}\n",
		&result);
	if (started) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, 72);
		ir_interp_result_free(&result);
	}
}

/*
 * Checks that a thread-local object, which a single run treats as an
 * ordinary global, can be read and written.
 */
static void
test_thread_local_as_global(void)
{
	/* The object starts with its image and keeps what is stored in it; a zero-filled one starts at 0. */
	expect_exit("thread-local object",
		"object $t size 4 align 4 global tls {\n  bytes 07 00 00 00\n}\nobject $z size 8 align 8 global tls zero\n"
		"func $main global () -> i32 {\nb0:\n  v1 = globaladdr $t\n  v2 = load.i32 [v1+0] align 4\n  v3 = add.i32 v2, 5\n  store.i32 [v1+0], v3 align 4\n  v4 = globaladdr $z\n  v5 = load.i64 [v4+0] align 8\n  v6 = trunc.i32.i64 v5\n  v7 = load.i32 [v1+0] align 4\n  v8 = add.i32 v7, v6\n  ret v8\n}\n", 12);
}

/*
 * Checks branches and switches: each form of terminator, case values that
 * are the unsigned low bits of the type, and the default.
 */
static void
test_control_flow(void)
{
	static const unsigned long inputs[] = { 0, 7, 0xffffffffUL, 5, 100 };
	static const int expected[] = { 10, 20, 30, 40, 40 };
	char text[TEXT_SIZE];
	unsigned index;

	/* A conditional branch takes its first block for any nonzero value and its second for zero. */
	expect_exit("cbr true", "func $main global () -> i32 {\nb0:\n  v1 = const.i32 0x100\n  cbr v1, b1, b2\nb1:\n  ret 1\nb2:\n  ret 2\n}\n", 1);
	expect_exit("cbr false", "func $main global () -> i32 {\nb0:\n  v1 = const.i32 0\n  cbr v1, b1, b2\nb1:\n  ret 1\nb2:\n  ret 2\n}\n", 2);

	/* A switch on 32 bits: -1 is the case 0xffffffff, and anything else goes to the default. */
	for (index = 0;
	     index < ZC_COUNTOF(inputs);
	     index++) {
		sprintf(text, "func $main global () -> i32 {\nb0:\n  v1 = const.i32 %lu\n  switch.i32 v1 [0: b1, 7: b2, 0xffffffff: b3] default b4\nb1:\n  ret 10\nb2:\n  ret 20\nb3:\n  ret 30\nb4:\n  ret 40\n}\n", inputs[index]);
		expect_exit("switch.i32", text, expected[index]);
	}

	/* A switch on 8 bits compares the low 8 bits of the value: 0x1ff truncated is 0xff. */
	expect_exit("switch.i8", "func $main global () -> i32 {\nb0:\n  v1 = const.i16 0x1ff\n  v2 = trunc.i8.i16 v1\n  switch.i8 v2 [1: b1, 0xff: b2] default b3\nb1:\n  ret 1\nb2:\n  ret 2\nb3:\n  ret 3\n}\n", 2);

	/* A switch with no cases goes to its default; a switch on 64 bits uses all of them. */
	expect_exit("empty switch", "func $main global () -> i32 {\nb0:\n  v1 = const.i64 5\n  switch.i64 v1 [] default b1\nb1:\n  ret 6\n}\n", 6);
	expect_exit("switch.i64", "func $main global () -> i32 {\nb0:\n  v1 = const.i64 0x8000000000000000\n  switch.i64 v1 [1: b1, 0x8000000000000000: b2] default b3\nb1:\n  ret 1\nb2:\n  ret 2\nb3:\n  ret 3\n}\n", 2);

	/* A loop sums 1 to 10 through a stack slot. */
	expect_exit("loop",
		"func $main global () -> i32 {\n  slot s0 size 4 align 4 local\nb0:\n  v1 = slotaddr s0\n  store.i32 [v1+0], 0 align 4\n  v2 = const.i32 1\n  br b1\nb1:\n  v3 = icmp.sle.i32 v2, 10\n  cbr v3, b2, b3\nb2:\n  v4 = load.i32 [v1+0] align 4\n  v5 = add.i32 v4, v2\n  store.i32 [v1+0], v5 align 4\n  v2 = add.i32 v2, 1\n  br b1\nb3:\n  v6 = load.i32 [v1+0] align 4\n  ret v6\n}\n", 55);

	/* unreachable traps when it is reached. */
	expect_end(&zc_target_x86_64, NULL, "unreachable", "func $main global () -> i32 {\nb0:\n  unreachable\n}\n", IR_INTERP_TRAP, "unreachable executed");
}

/*
 * Checks inline assembly: an empty statement does nothing, and any other
 * cannot be interpreted.
 */
static void
test_inline_asm(void)
{
	/* An empty template with no operands, even one that clobbers memory, runs as no instruction. */
	expect_exit("empty asm", "func $main global () -> i32 {\nb0:\n  asm \"\" () memory !volatile\n  ret 7\n}\n", 7);

	/* A template with an instruction traps, with a message that says why. */
	expect_end(&zc_target_x86_64, NULL, "pause", "func $main global () -> i32 {\nb0:\n  asm \"pause\" () basic !volatile\n  ret 0\n}\n", IR_INTERP_TRAP, "asm cannot be interpreted");

	/* An empty template with an operand traps too: the operand would have to get a value. */
	expect_end(&zc_target_x86_64, NULL, "empty with operand", "func $main global () -> i32 {\n  slot s0 size 4 align 4 taken\nb0:\n  v1 = slotaddr s0\n  asm \"\" (out r.i32 [v1]) !volatile\n  ret 0\n}\n", IR_INTERP_TRAP, "asm cannot be interpreted");
}

/*
 * Checks global objects: their images, pointers written by relocations to
 * objects and functions, and a symbol's address plus an offset.
 */
static void
test_globals(void)
{
	/* A table of two pointers (an object and a function) and a counter that keeps its value between calls: 42, 43, then 44. */
	expect_exit("relocations", join(
		"object $count size 4 align 4 global {\n  bytes 2a 00 00 00\n}\n"
		"object $table size 24 align 8 global {\n  ptr $count+0\n  ptr $get+0\n  bytes 01 02 03 04 05 06 07 08\n}\n"
		"func $get local () -> i32 {\nb0:\n  v1 = load.i32 [$count+0] align 4\n  v2 = add.i32 v1, 1\n  store.i32 [$count+0], v2 align 4\n  ret v1\n}\n",
		"func $main global () -> i32 {\nb0:\n  v1 = load.i64 [$table+0] align 8\n  v2 = load.i64 [$table+8] align 8\n  v3 = call.i32 v2()\n  v4 = call.i32 v2()\n  v5 = load.i32 [v1+0] align 4\n  v6 = icmp.eq.i32 v3, 42\n  v7 = icmp.eq.i32 v4, 43\n  v8 = icmp.eq.i32 v5, 44\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n}\n", NULL), 1);

	/* A relocation with an addend and a symbol's address plus an offset name the same byte. */
	expect_exit("addend",
		"object $data size 16 align 8 global {\n  bytes 00 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f\n}\n"
		"object $ptr size 8 align 8 global {\n  ptr $data+9\n}\n"
		"func $main global () -> i32 {\nb0:\n  v1 = load.i64 [$ptr+0] align 8\n  v2 = load.i8 [v1+0] align 1\n  v3 = load.i8 [$data+9] align 1\n  v4 = icmp.eq.i8 v2, v3\n  v5 = icmp.eq.i8 v2, 9\n  v6 = and.i32 v4, v5\n  ret v6\n}\n", 1);

	/* A zero-filled object reads as zeros. */
	expect_exit("zero object", "object $zeros size 24 align 8 global zero\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i64 [$zeros+16] align 8\n  v2 = trunc.i32.i64 v1\n  v3 = add.i32 v2, 6\n  ret v3\n}\n", 6);

	/* Two globals are in different regions: the gap between them traps even though they are close. */
	expect_end(&zc_target_x86_64, NULL, "gap between objects", "object $a size 8 align 8 global zero\nobject $b size 8 align 8 global zero\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i8 [$a+8] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
}

/*
 * Checks the run that cannot start: no entry, an undefined object; the
 * entry's exit code; and the default options.
 */
static void
test_entry(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_options options;
	struct ir_interp_result result;
	FILE *log;
	const char *text;
	int parsed;
	int ran;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_interp", log);

	/* A module with no main cannot be started: the call fails with a diagnostic. */
	ir_module_init(&module, &zc_target_x86_64, &diag);
	text = "func $other global () -> i32 {\nb0:\n  ret 1\n}\n";
	parsed = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(parsed, 0);
	ir_interp_options_init(&options);
	ran = ir_interp_run(&module, &options, &result);
	CHECK_I64(ran, -1);
	CHECK_U64(diag.error_count, 1);
	ir_interp_result_free(&result);

	/* The entry can be named: the same module runs from "other". */
	options.entry = "other";
	ran = ir_interp_run(&module, &options, &result);
	CHECK_I64(ran, 0);
	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, 1);
	ir_interp_result_free(&result);
	ir_module_free(&module);

	/* An object that is declared but not defined cannot be laid out. */
	diag.error_count = 0;
	ir_module_init(&module, &zc_target_x86_64, &diag);
	text = "declare object $missing\nfunc $main global () -> i32 {\nb0:\n  ret 0\n}\n";
	parsed = ir_parse(text, strlen(text), "test.ir", &module);
	CHECK_I64(parsed, 0);
	ir_interp_options_init(&options);
	ran = ir_interp_run(&module, &options, &result);
	CHECK_I64(ran, -1);
	CHECK_U64(diag.error_count, 1);
	ir_interp_result_free(&result);
	ir_module_free(&module);
	fclose(log);

	/* A void main exits with 0, and a 64-bit result is cut to the 32 bits of an int. */
	expect_exit("void main", "func $main global () -> void {\nb0:\n  ret\n}\n", 0);
	expect_exit("main returning i64", "func $main global () -> i64 {\nb0:\n  ret 0x100000005\n}\n", 5);
	expect_exit("main returning a negative", "func $main global () -> i32 {\nb0:\n  ret 0xfffffffe\n}\n", -2);

	/* The default options are the documented ones. */
	ir_interp_options_init(&options);
	CHECK_STR(options.entry, "main");
	CHECK_I64(options.argc, 0);
	CHECK(options.argv == NULL);
	CHECK_U64(options.step_limit, 100000000);
	CHECK_U64(options.depth_limit, 10000);
	CHECK_U64(options.memory_limit, 256 * 1024 * 1024);
}

/*
 * One target of the stack and atomic tests: the IR type name of its pointer.
 * Both tests run the same program on each target, written with %s where the
 * pointer's type goes (at most four times in one program).
 */
struct pointer_target {
	const struct zc_target *target;
	const char *name;
	const char *pointer;
	int big_endian;
};

static const struct pointer_target pointer_targets[] = {
	{ &zc_target_x86_64, "x86_64", "i64", 0 },
	{ &zc_target_i386, "i386", "i32", 0 },
	{ &zc_target_ppc32, "ppc32", "i32", 1 },
	{ &zc_target_m68k, "m68k", "i32", 1 },
	{ &zc_target_ppc64, "ppc64", "i64", 1 }
};

/* The text of one program of the stack and atomic tests, after its pointer type is written in. */
static char pointer_text[TEXT_SIZE];

/*
 * Runs a program (a template; see pointer_target) on every target and checks
 * how each run ended: an exit with code (code_big on a most-significant-first
 * target), or when reason is not NULL a trap whose message holds reason.
 */
static void
expect_on_each(
	const char *label,
	const char *template_text,
	int code,
	int code_big,
	const char *reason)
{
	struct ir_interp_result result;
	const struct pointer_target *t;
	unsigned long before;
	size_t index;
	int started;

	for (index = 0;
	     index < ZC_COUNTOF(pointer_targets);
	     index++) {
		t = &pointer_targets[index];
		before = check_failures;
		sprintf(pointer_text, template_text, t->pointer, t->pointer, t->pointer, t->pointer);
		started = run_text(t->target, NULL, pointer_text, &result);
		if (!started)
			continue;

		if (reason != NULL) {
			CHECK_I64(result.status, IR_INTERP_TRAP);
			CHECK(strstr(result.message, reason) != NULL);
		} else {
			CHECK_I64(result.status, IR_INTERP_EXIT);
			CHECK_I64(result.exit_code, t->big_endian ? code_big : code);
		}

		if (check_failures != before)
			printf("  target: %s case: %s\n  message: %s\n", t->name, label, result.message);

		ir_interp_result_free(&result);
	}
}

/*
 * Checks that the stack save and restore operations work: a restore gives
 * back the blocks taken after the save (so the stack top is the saved one
 * and the blocks are out of bounds), a position that is not the current
 * call's or is past the top is a trap, and a loop that saves and restores
 * does not use up the memory.  The expected values are worked out from the
 * meaning of the two operations.
 */
static void
test_stack_save_restore(void)
{
	/* The restore puts the stack top back: a save after it equals the first, a save taken while the block is live is above it. */
	expect_on_each("top is restored",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 64 align 16\n  store.i8 [v2+0], 7 align 1\n  v5 = stacksave\n  stackrestore v1\n  v3 = stacksave\n  v4 = icmp.eq.%s v1, v3\n  v6 = icmp.ult.%s v1, v5\n  v7 = and.i32 v4, v6\n  ret v7\n}\n", 1, 1, NULL);

	/* The block is usable before the restore and keeps its value. */
	expect_on_each("block before the restore",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 64 align 16\n  store.i8 [v2+63], 7 align 1\n  v3 = load.i8 [v2+63] align 1\n  stackrestore v1\n  v4 = zext.i32.i8 v3\n  ret v4\n}\n", 7, 7, NULL);

	/* After the restore the block's address is out of bounds, for a load and for a store. */
	expect_on_each("load after the restore",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 64 align 16\n  store.i8 [v2+0], 7 align 1\n  stackrestore v1\n  v3 = load.i8 [v2+0] align 1\n  ret 0\n}\n", 0, 0, "load out of bounds");
	expect_on_each("store after the restore",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 64 align 16\n  stackrestore v1\n  store.i8 [v2+0], 7 align 1\n  ret 0\n}\n", 0, 0, "store out of bounds");

	/* Two nested scopes: restoring the inner one frees the inner block only; restoring the outer one frees the other. */
	expect_on_each("inner scope only",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 16 align 16\n  store.i8 [v2+0], 5 align 1\n  v3 = stacksave\n  v4 = alloca 16 align 16\n  store.i8 [v4+0], 6 align 1\n  stackrestore v3\n  v5 = load.i8 [v2+0] align 1\n  v6 = zext.i32.i8 v5\n  ret v6\n}\n", 5, 5, NULL);
	expect_on_each("inner block is gone",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 16 align 16\n  v3 = stacksave\n  v4 = alloca 16 align 16\n  stackrestore v3\n  v5 = load.i8 [v4+0] align 1\n  ret 0\n}\n", 0, 0, "load out of bounds");
	expect_on_each("outer restore frees both",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 16 align 16\n  v3 = stacksave\n  v4 = alloca 16 align 16\n  stackrestore v1\n  v5 = load.i8 [v2+0] align 1\n  ret 0\n}\n", 0, 0, "load out of bounds");

	/* The freed addresses are given out again: the same request after a restore returns the same block. */
	expect_on_each("addresses are reused",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 48 align 16\n  stackrestore v1\n  v3 = alloca 48 align 16\n  v4 = icmp.eq.%s v2, v3\n  ret v4\n}\n", 1, 1, NULL);

	/* The slots of the call are not touched by a restore. */
	expect_on_each("slot survives",
		"func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i8 [v1+0], 9 align 1\n  v2 = stacksave\n  v3 = alloca 32 align 16\n  stackrestore v2\n  v4 = load.i8 [v1+0] align 1\n  v5 = zext.i32.i8 v4\n  ret v5\n}\n", 9, 9, NULL);

	/* A position above the stack top is out of range. */
	expect_on_each("position above the top",
		"func $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = add.%s v1, 4096\n  stackrestore v2\n  ret 0\n}\n", 0, 0, "stackrestore out of range");

	/* A position of the caller, below the start of the callee, is out of range. */
	expect_on_each("position below the call",
		"func $f local (%s v1) -> void {\nb0:\n  stackrestore v1\n  ret\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = stacksave\n  v2 = alloca 64 align 16\n  call.void $f(%s v1)\n  ret 0\n}\n", 0, 0, "stackrestore out of range");

	/* A loop of 100000 scopes of 4096 bytes (about 410 MB without the restore) stays inside the default limit of 256 MiB, and without the restore it does not. */
	expect_on_each("100000 scopes",
		"func $main global () -> i32 {\nb0:\n  v1 = const.i32 0\n  br b1\nb1:\n  v2 = icmp.ult.i32 v1, 100000\n  cbr v2, b2, b3\nb2:\n  v3 = stacksave\n  v4 = alloca 4096 align 16\n  store.i8 [v4+4095], 1 align 1\n  stackrestore v3\n  v1 = add.i32 v1, 1\n  br b1\nb3:\n  v5 = icmp.eq.i32 v1, 100000\n  ret v5\n}\n", 1, 1, NULL);
	expect_end(&zc_target_x86_64, NULL, "100000 blocks without a restore",
		"func $main global () -> i32 {\nb0:\n  v1 = const.i32 0\n  br b1\nb1:\n  v2 = icmp.ult.i32 v1, 100000\n  cbr v2, b2, b3\nb2:\n  v4 = alloca 4096 align 16\n  store.i8 [v4+4095], 1 align 1\n  v1 = add.i32 v1, 1\n  br b1\nb3:\n  ret 0\n}\n", IR_INTERP_LIMIT, "memory limit exceeded");
}

/*
 * Runs the body of a program that has an object at v1 (16 bytes in a slot)
 * and the address of a second cell at v2 (v1 plus 8) on every target.
 */
static void
expect_atomic(
	const char *label,
	const char *body,
	int code,
	int code_big,
	const char *reason)
{
	static char template_text[TEXT_SIZE];

	strcpy(template_text, "func $main global () -> i32 {\n  slot s0 size 16 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = add.%s v1, 8\n");
	strcat(template_text, body);
	strcat(template_text, "}\n");
	expect_on_each(label, template_text, code, code_big, reason);
}

/*
 * Checks that the atomic operations behave as ordinary reads and writes in a
 * run of one thread: the old value comes back from a read-modify-write, the
 * new value is cut to the type's width, a compare-exchange copies the object
 * to the expected cell only on a mismatch, a fence changes nothing, and an
 * address outside the object is a trap.  The expected values are worked out
 * by hand from the meaning of the operations.
 */
static void
test_atomics_sequential(void)
{
	/* An 8-bit add of 1 to 0xff: the old value is 255 and the object wraps to 0 without a carry into the next byte (0x10). */
	expect_atomic("add i8, old value",
		"  atomic.store.i8 [v1], 0xff seq_cst\n  v3 = atomic.rmw.add.i8 [v1], 1 seq_cst\n  v4 = zext.i32.i8 v3\n  ret v4\n", 255, 255, NULL);
	expect_atomic("add i8, wrapped object, next byte kept",
		"  store.i8 [v1+0], 0xff align 1\n  store.i8 [v1+1], 0x10 align 1\n  v3 = atomic.rmw.add.i8 [v1], 1 acquire\n  v4 = load.i8 [v1+0] align 1\n  v5 = load.i8 [v1+1] align 1\n  v6 = zext.i32.i8 v4\n  v7 = zext.i32.i8 v5\n  v8 = shl.i32 v7, 4\n  v9 = add.i32 v8, v6\n  ret v9\n", 256, 256, NULL);
	expect_atomic("add i8, 0x7f plus 0x7f",
		"  atomic.store.i8 [v1], 0x7f relaxed\n  v3 = atomic.rmw.add.i8 [v1], 0x7f relaxed\n  v4 = atomic.load.i8 [v1] relaxed\n  v5 = zext.i32.i8 v4\n  ret v5\n", 254, 254, NULL);

	/* A 32-bit sub of 3 from 5: old 5, new 2; and 0 minus 1 wraps to 0xffffffff. */
	expect_atomic("sub i32, old value",
		"  atomic.store.i32 [v1], 5 seq_cst\n  v3 = atomic.rmw.sub.i32 [v1], 3 seq_cst\n  ret v3\n", 5, 5, NULL);
	expect_atomic("sub i32, new value",
		"  atomic.store.i32 [v1], 5 seq_cst\n  v3 = atomic.rmw.sub.i32 [v1], 3 seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  ret v4\n", 2, 2, NULL);
	expect_atomic("sub i32 wraps",
		"  atomic.store.i32 [v1], 0 seq_cst\n  v3 = atomic.rmw.sub.i32 [v1], 1 seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0xffffffff\n  ret v5\n", 1, 1, NULL);
	expect_atomic("sub i16 wraps",
		"  atomic.store.i16 [v1], 0 seq_cst\n  v3 = atomic.rmw.sub.i16 [v1], 1 seq_cst\n  v4 = atomic.load.i16 [v1] seq_cst\n  v5 = icmp.eq.i16 v4, 0xffff\n  ret v5\n", 1, 1, NULL);

	/* An exchange gives back the old value 0x1234 and leaves 0x5678. */
	expect_atomic("xchg i16, old value",
		"  atomic.store.i16 [v1], 0x1234 seq_cst\n  v3 = atomic.rmw.xchg.i16 [v1], 0x5678 seq_cst\n  v4 = icmp.eq.i16 v3, 0x1234\n  ret v4\n", 1, 1, NULL);
	expect_atomic("xchg i16, new value",
		"  atomic.store.i16 [v1], 0x1234 seq_cst\n  v3 = atomic.rmw.xchg.i16 [v1], 0x5678 seq_cst\n  v4 = atomic.load.i16 [v1] seq_cst\n  v5 = icmp.eq.i16 v4, 0x5678\n  ret v5\n", 1, 1, NULL);

	/* On 0xf0f0f0f0: and 0x0ff0ff00 gives 0x00f0f000, or 0x0000000f gives 0xf0f0f0ff, xor 0xffff0000 gives 0x0f0ff0f0; each returns the old value. */
	expect_atomic("and i32",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = atomic.rmw.and.i32 [v1], 0x0ff0ff00 seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0x00f0f000\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, 1, NULL);
	expect_atomic("or i32",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = atomic.rmw.or.i32 [v1], 0x0000000f seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0xf0f0f0ff\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, 1, NULL);
	expect_atomic("xor i32",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = atomic.rmw.xor.i32 [v1], 0xffff0000 seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0x0f0ff0f0\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, 1, NULL);

	/* A compare-exchange of 5 to 9 on an object that holds 5: it succeeds (1), the object is 9 and the expected cell stays 5. */
	expect_atomic("cmpxchg success, result",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 5 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst seq_cst\n  ret v3\n", 1, 1, NULL);
	expect_atomic("cmpxchg success, object",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 5 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst seq_cst\n  v4 = atomic.load.i32 [v1] seq_cst\n  ret v4\n", 9, 9, NULL);
	expect_atomic("cmpxchg success, expected kept",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 5 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst seq_cst\n  v4 = atomic.load.i32 [v2] seq_cst\n  ret v4\n", 5, 5, NULL);

	/* The same on an object that holds 5 against the expected 6: it fails (0), the object stays 5 and the expected cell becomes 5. */
	expect_atomic("cmpxchg failure, result",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 6 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst relaxed\n  v4 = add.i32 v3, 100\n  ret v4\n", 100, 100, NULL);
	expect_atomic("cmpxchg failure, object",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 6 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst relaxed\n  v4 = atomic.load.i32 [v1] seq_cst\n  ret v4\n", 5, 5, NULL);
	expect_atomic("cmpxchg failure, expected updated",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 6 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst relaxed\n  v4 = atomic.load.i32 [v2] seq_cst\n  ret v4\n", 5, 5, NULL);

	/* A compare-exchange compares the width of its type only: an 8-bit one ignores the byte next to the object (0x77 against 0x01). */
	expect_atomic("cmpxchg i8 compares one byte",
		"  store.i8 [v1+0], 3 align 1\n  store.i8 [v1+1], 0x77 align 1\n  store.i8 [v2+0], 3 align 1\n  store.i8 [v2+1], 0x01 align 1\n  v3 = cmpxchg.i8 [v1], [v2], 4 acq_rel acquire\n  ret v3\n", 1, 1, NULL);

	/* A 64-bit store and load keep all 64 bits (checked on the halves, since the program compares 64-bit values). */
	expect_atomic("i64 store and load",
		"  atomic.store.i64 [v1], 0x0123456789abcdef release\n  v3 = atomic.load.i64 [v1] acquire\n  v4 = icmp.eq.i64 v3, 0x0123456789abcdef\n  ret v4\n", 1, 1, NULL);

	/* The bytes are in the target's order: 0x11223344 starts with 0x44 (68) least significant first and 0x11 (17) otherwise. */
	expect_atomic("store byte order",
		"  atomic.store.i32 [v1], 0x11223344 seq_cst\n  v3 = load.i8 [v1+0] align 1\n  v4 = zext.i32.i8 v3\n  ret v4\n", 68, 17, NULL);
	expect_atomic("load byte order",
		"  store.i8 [v1+0], 1 align 1\n  store.i8 [v1+1], 2 align 1\n  store.i8 [v1+2], 3 align 1\n  store.i8 [v1+3], 4 align 1\n  v3 = atomic.load.i32 [v1] consume\n  v4 = icmp.eq.i32 v3, 0x01020304\n  ret v4\n", 0, 1, NULL);
	/* Bytes 0 0 0 1 are 0x01000000 least significant first and 1 otherwise; adding 0x100 gives bytes 00 01 00 01 and 00 00 01 01, so byte 2 is 0 and 1. */
	expect_atomic("rmw byte order",
		"  store.i8 [v1+0], 0 align 1\n  store.i8 [v1+1], 0 align 1\n  store.i8 [v1+2], 0 align 1\n  store.i8 [v1+3], 1 align 1\n  v3 = atomic.rmw.add.i32 [v1], 0x100 seq_cst\n  v4 = load.i8 [v1+2] align 1\n  v5 = zext.i32.i8 v4\n  ret v5\n", 0, 1, NULL);

	/* The result register of a compare-exchange is written on a failure too: a success (1) and then a failure into the same register leaves 0. */
	expect_atomic("cmpxchg success then failure in one register",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 5 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 9 seq_cst seq_cst\n  atomic.store.i32 [v2], 6 seq_cst\n  v3 = cmpxchg.i32 [v1], [v2], 7 seq_cst seq_cst\n  ret v3\n", 0, 0, NULL);

	/* A fence changes nothing, thread or signal. */
	expect_atomic("fences",
		"  atomic.store.i32 [v1], 77 seq_cst\n  fence seq_cst\n  fence.signal acquire\n  fence relaxed\n  v3 = atomic.load.i32 [v1] seq_cst\n  ret v3\n", 77, 77, NULL);

	/* An address past the object is out of bounds: the cell after the 16 bytes, and a 64-bit access that starts inside and ends outside. */
	expect_atomic("load out of bounds",
		"  v3 = add.%s v1, 16\n  v4 = atomic.load.i32 [v3] seq_cst\n  ret 0\n", 0, 0, "load out of bounds");
	expect_atomic("store out of bounds",
		"  v3 = add.%s v1, 16\n  atomic.store.i8 [v3], 1 seq_cst\n  ret 0\n", 0, 0, "store out of bounds");
	expect_atomic("rmw across the end",
		"  v3 = add.%s v1, 12\n  v4 = atomic.rmw.add.i64 [v3], 1 seq_cst\n  ret 0\n", 0, 0, "store out of bounds");
	/* A read-only object can be read atomically (its first byte is 1) but not written by a store, an exchange or a compare-exchange, and not used as the expected cell of one. */
	expect_end(&zc_target_x86_64, NULL, "atomic load of a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $rom\n  v2 = atomic.load.i8 [v1] seq_cst\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", IR_INTERP_EXIT, NULL);
	expect_end(&zc_target_x86_64, NULL, "atomic store to a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $rom\n  atomic.store.i8 [v1], 2 seq_cst\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");
	expect_end(&zc_target_x86_64, NULL, "atomic rmw on a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\nb0:\n  v1 = globaladdr $rom\n  v2 = atomic.rmw.add.i8 [v1], 2 seq_cst\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");
	expect_end(&zc_target_x86_64, NULL, "cmpxchg on a read-only object", MEMORY_PRELUDE "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = globaladdr $rom\n  v2 = slotaddr s0\n  store.i8 [v2+0], 1 align 1\n  v3 = cmpxchg.i8 [v1], [v2], 2 seq_cst seq_cst\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");
	expect_end(&zc_target_x86_64, NULL, "cmpxchg with a read-only expected cell", MEMORY_PRELUDE "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = globaladdr $rom\n  v2 = slotaddr s0\n  store.i8 [v2+0], 1 align 1\n  v3 = cmpxchg.i8 [v2], [v1], 2 seq_cst seq_cst\n  ret 0\n}\n", IR_INTERP_TRAP, "store to read-only");

	expect_atomic("cmpxchg expected out of bounds",
		"  v3 = add.%s v1, 16\n  v4 = cmpxchg.i32 [v1], [v3], 1 seq_cst seq_cst\n  ret 0\n", 0, 0, "store out of bounds");
}

/*
 * One target of the width and byte order tests: its pointer's IR type name
 * and byte count, and whether it stores the most significant byte first.
 */
struct width_case {
	const struct zc_target *target;
	const char *name;
	const char *pointer;		/* "i32" or "i64" */
	unsigned size;			/* the bytes of a pointer: 4 or 8 */
	int big_endian;
};

/* The room for the text of one program of the width tests. */
static char expanded[TEXT_SIZE];

/*
 * Writes into one buffer (valid until the next call) the program template
 * with its tokens replaced for the target: PTR by the pointer's IR type,
 * PSZ by the pointer's bytes, PSZ2, PSZ3 and PSZ4 by two, three and four
 * times that.
 */
static const char *
expand(
	const char *template_text,
	const struct width_case *c)
{
	static const char *const tokens[] = { "PSZ4", "PSZ3", "PSZ2", "PSZ", "PTR" };
	char values[5][8];
	size_t out;
	size_t token;
	size_t token_length;
	const char *value;
	int matched;

	sprintf(values[0], "%u", c->size * 4);
	sprintf(values[1], "%u", c->size * 3);
	sprintf(values[2], "%u", c->size * 2);
	sprintf(values[3], "%u", c->size);
	sprintf(values[4], "%s", c->pointer);

	/* Copies the template, writing a token's value where the token stands. */
	out = 0;
	while (*template_text != '\0') {
		matched = 0;
		for (token = 0;
		     token < 5;
		     token++) {
			token_length = strlen(tokens[token]);
			if (strncmp(template_text, tokens[token], token_length) == 0) {
				value = values[token];
				while (*value != '\0')
					expanded[out++] = *value++;

				template_text += token_length;
				matched = 1;
				break;
			}
		}

		if (!matched)
			expanded[out++] = *template_text++;
	}

	expanded[out] = '\0';
	return expanded;
}

/*
 * Runs a program (a template; see expand) on a target and checks that it
 * exits with the code, naming the target and the label otherwise.
 */
static void
expect_exit_on(
	const struct width_case *c,
	const char *label,
	const char *template_text,
	int code)
{
	struct ir_interp_result result;
	unsigned long before;
	int started;

	before = check_failures;
	started = run_text(c->target, NULL, expand(template_text, c), &result);
	if (!started)
		return;

	CHECK_I64(result.status, IR_INTERP_EXIT);
	CHECK_I64(result.exit_code, code);
	if (check_failures != before)
		printf("  target: %s case: %s\n  message: %s\n", c->name, label, result.message);

	ir_interp_result_free(&result);
}

/*
 * Checks the 32-bit and big endian targets: where the regions are, how wide
 * a pointer is in memory and in a register, and which byte of a stored
 * integer, floating value or pointer comes first.  The expected values are
 * worked out from the byte orders: a most-significant-first target stores
 * 0x11223344 as 11 22 33 44, a least-significant-first one as 44 33 22 11.
 */
static void
test_pointer_width_and_endian(void)
{
	static const struct width_case cases[] = {
		{ &zc_target_x86_64, "x86_64", "i64", 8, 0 },
		{ &zc_target_i386, "i386", "i32", 4, 0 },
		{ &zc_target_ppc32, "ppc32", "i32", 4, 1 },
		{ &zc_target_m68k, "m68k", "i32", 4, 1 },
		{ &zc_target_ppc64, "ppc64", "i64", 8, 1 }
	};
	static const char *const arguments[] = { "prog", "hello", "x" };
	struct ir_interp_options options;
	struct ir_interp_result result;
	const struct width_case *c;
	size_t index;
	int big;
	int started;
	int wide;

	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		c = &cases[index];
		big = c->big_endian;
		wide = c->size == 8;

		/* A 32-bit store: the first byte of 0x11223344 is 0x11 (17) most significant first and 0x44 (68) otherwise; the last is the other. */
		expect_exit_on(c, "i32 first byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i32 [v1+0], 0x11223344 align 4\n  v2 = load.i8 [v1+0] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", big ? 17 : 68);
		expect_exit_on(c, "i32 last byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i32 [v1+0], 0x11223344 align 4\n  v2 = load.i8 [v1+3] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", big ? 68 : 17);

		/* A 16-bit store of 0xa1b2: 0xa1 (161) first most significant first, 0xb2 (178) otherwise. */
		expect_exit_on(c, "i16 first byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i16 [v1+0], 0xa1b2 align 2\n  v2 = load.i8 [v1+0] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", big ? 161 : 178);

		/* A 64-bit store of 0x0102030405060708: byte 0 is 1 or 8, byte 7 the other, and the 32-bit word at 0 is 0x01020304 only most significant first. */
		expect_exit_on(c, "i64 first byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 0x0102030405060708 align 8\n  v2 = load.i8 [v1+0] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", big ? 1 : 8);
		expect_exit_on(c, "i64 last byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 0x0102030405060708 align 8\n  v2 = load.i8 [v1+7] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", big ? 8 : 1);
		expect_exit_on(c, "i64 low word", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i64 [v1+0], 0x0102030405060708 align 8\n  v2 = load.i32 [v1+0] align 4\n  v3 = icmp.eq.i32 v2, 0x01020304\n  ret v3\n}\n", big ? 1 : 0);

		/* Four bytes stored one by one as 1, 2, 3, 4 read back as 0x01020304 (32-bit) and 0x0102 (16-bit) only most significant first. */
		expect_exit_on(c, "bytes to i32", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i8 [v1+0], 1 align 1\n  store.i8 [v1+1], 2 align 1\n  store.i8 [v1+2], 3 align 1\n  store.i8 [v1+3], 4 align 1\n  v2 = load.i32 [v1+0] align 4\n  v3 = icmp.eq.i32 v2, 0x01020304\n  ret v3\n}\n", big ? 1 : 0);
		expect_exit_on(c, "bytes to i16", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  store.i8 [v1+0], 1 align 1\n  store.i8 [v1+1], 2 align 1\n  v2 = load.i16 [v1+0] align 2\n  v3 = icmp.eq.i16 v2, 0x0102\n  ret v3\n}\n", big ? 1 : 0);

		/* An initialized object is read the same way: bytes 01 02 03 04 05 06 07 08 are 0x0102030405060708 most significant first and 0x0807060504030201 otherwise. */
		expect_exit_on(c, "object to i64", "object $buf size 8 align 8 local {\n  bytes 01 02 03 04 05 06 07 08\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i64 [$buf+0] align 8\n  v2 = icmp.eq.i64 v1, 0x0102030405060708\n  ret v2\n}\n", big ? 1 : 0);
		expect_exit_on(c, "object to i64 reversed", "object $buf size 8 align 8 local {\n  bytes 01 02 03 04 05 06 07 08\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i64 [$buf+0] align 8\n  v2 = icmp.eq.i64 v1, 0x0807060504030201\n  ret v2\n}\n", big ? 0 : 1);

		/* A single-precision 1.0 is 0x3f800000: bytes 3f 80 00 00 (first byte 63) most significant first, 00 00 80 3f (first byte 0, last 63) otherwise; read as an integer it is 0x3f800000 on every target. */
		expect_exit_on(c, "f32 first byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f32 0x3f800000\n  store.f32 [v1+0], v2 align 4\n  v3 = load.i8 [v1+0] align 1\n  v4 = zext.i32.i8 v3\n  ret v4\n}\n", big ? 63 : 0);
		expect_exit_on(c, "f32 last byte", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f32 0x3f800000\n  store.f32 [v1+0], v2 align 4\n  v3 = load.i8 [v1+3] align 1\n  v4 = zext.i32.i8 v3\n  ret v4\n}\n", big ? 0 : 63);
		expect_exit_on(c, "f32 as integer", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f32 0x3f800000\n  store.f32 [v1+0], v2 align 4\n  v3 = load.i32 [v1+0] align 4\n  v4 = icmp.eq.i32 v3, 0x3f800000\n  ret v4\n}\n", 1);

		/* A double 2.5 is 0x4004000000000000: the word at 0 is 0x40040000 most significant first and 0 otherwise. */
		expect_exit_on(c, "f64 high word", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f64 0x4004000000000000\n  store.f64 [v1+0], v2 align 8\n  v3 = load.i32 [v1+0] align 4\n  v4 = icmp.eq.i32 v3, 0x40040000\n  ret v4\n}\n", big ? 1 : 0);

		/* A floating value stored and loaded again keeps its value: 2.5 is 2 as an integer. */
		expect_exit_on(c, "f64 round trip", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = const.f64 0x4004000000000000\n  store.f64 [v1+0], v2 align 8\n  v3 = load.f64 [v1+0] align 8\n  v4 = fptosi.i32.f64 v3\n  ret v4\n}\n", 2);

		/* A pointer in data is as wide as the target's pointer, holds the address 0x1000000 of the first object, and is stored in the target's byte order: byte 3 is 1 least significant first, the byte 4 bytes before the end is 1 most significant first. */
		expect_exit_on(c, "pointer in data", "object $count size 4 align 4 global {\n  bytes 2a 00 00 00\n}\nobject $table size PSZ align 8 global {\n  ptr $count+0\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $table+0\n  v2 = load.PTR [v1+0] align PSZ\n  v3 = globaladdr $count+0\n  v4 = icmp.eq.PTR v2, v3\n  v5 = icmp.eq.PTR v3, 0x1000000\n  v6 = and.i32 v4, v5\n  ret v6\n}\n", 1);
		expect_exit_on(c, "pointer in data, byte 3", "object $count size 4 align 4 global {\n  bytes 2a 00 00 00\n}\nobject $table size PSZ align 8 global {\n  ptr $count+0\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i8 [$table+3] align 1\n  v2 = zext.i32.i8 v1\n  ret v2\n}\n", big ? 0 : 1);
		expect_exit_on(c, "pointer in data, byte 4 from the end", "object $count size 4 align 4 global {\n  bytes 2a 00 00 00\n}\nobject $table size PSZ align 8 global {\n  ptr $count+0\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = load.i8 [$table+PSZ-4] align 1\n  v2 = zext.i32.i8 v1\n  ret v2\n}\n", big ? 1 : 0);

		/* The regions: a stack slot is in [0x40000000, 0x80000000), the first heap block at 0x90000000 or above (32-bit) or 2^32 or above (64-bit), below the variable-argument area. */
		expect_exit_on(c, "stack address", "func $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = icmp.uge.PTR v1, 0x40000000\n  v3 = icmp.ult.PTR v1, 0x80000000\n  v4 = and.i32 v2, v3\n  ret v4\n}\n", 1);
		if (wide)
			expect_exit_on(c, "heap address", "declare func $malloc\nfunc $main global () -> i32 {\nb0:\n  v1 = call.PTR $malloc(PTR 8)\n  v2 = icmp.uge.PTR v1, 0x100000000\n  v3 = icmp.ult.PTR v1, 0x1000000000\n  v4 = and.i32 v2, v3\n  ret v4\n}\n", 1);
		else
			expect_exit_on(c, "heap address", "declare func $malloc\nfunc $main global () -> i32 {\nb0:\n  v1 = call.PTR $malloc(PTR 8)\n  v2 = icmp.uge.PTR v1, 0x90000000\n  v3 = icmp.ult.PTR v1, 0xe0000000\n  v4 = and.i32 v2, v3\n  ret v4\n}\n", 1);

		/* A heap block stores and loads a word of the pointer's width. */
		expect_exit_on(c, "heap word", "declare func $malloc\nfunc $main global () -> i32 {\nb0:\n  v1 = call.PTR $malloc(PTR 16)\n  store.PTR [v1+PSZ], v1 align PSZ\n  v2 = load.PTR [v1+PSZ] align PSZ\n  v3 = icmp.eq.PTR v2, v1\n  ret v3\n}\n", 1);

		/* Address arithmetic wraps at the pointer's width: buf - 1 + 2 is buf + 1 (byte 2 of 01 02 03 ...). */
		expect_exit_on(c, "address wrap", "object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf+0\n  v2 = add.PTR v1, -1\n  v3 = add.PTR v2, 2\n  v4 = load.i8 [v3+0] align 1\n  v5 = zext.i32.i8 v4\n  ret v5\n}\n", 2);
		expect_exit_on(c, "all ones plus one", "func $main global () -> i32 {\nb0:\n  v1 = const.PTR -1\n  v2 = add.PTR v1, 1\n  v3 = icmp.eq.PTR v2, 0\n  ret v3\n}\n", 1);

		/* An access address of base plus offset wraps at 32 bits: $buf + 2^32 is $buf, which a 64-bit target does not do. */
		if (wide)
			expect_end(c->target, NULL, "offset past 32 bits", "object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf+0\n  v2 = load.i8 [v1+4294967296] align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
		else
			expect_exit_on(c, "offset past 32 bits", "object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $buf+0\n  v2 = load.i8 [v1+4294967296] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", 1);

		/* A symbol's address plus an offset wraps at the pointer's width too: $buf + 2^32 is $buf on a 32-bit target and past every object on a 64-bit one. */
		if (wide)
			expect_end(c->target, NULL, "symbol offset past 32 bits", "object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\nfunc $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = globaladdr $buf+4294967296\n  v2 = slotaddr s0\n  memcpy [v2], [v1] size 4 align 1\n  ret 0\n}\n", IR_INTERP_TRAP, "load out of bounds");
		else
			expect_exit_on(c, "symbol offset past 32 bits", "object $buf size 16 align 8 local {\n  bytes 01 02 03 04 05 06 07 08 09 0a 0b 0c 0d 0e 0f 10\n}\nfunc $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = globaladdr $buf+4294967296\n  v2 = slotaddr s0\n  memcpy [v2], [v1] size 4 align 1\n  v3 = load.i8 [v2+0] align 1\n  v4 = zext.i32.i8 v3\n  ret v4\n}\n", 1);

		/* Calls: through a function's address, with an aggregate by value, and an aggregate returned. */
		expect_exit_on(c, "indirect call", "func $double local (i32 v1) -> i32 {\nb0:\n  v2 = add.i32 v1, v1\n  ret v2\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $double+0\n  v2 = call.i32 v1(i32 21)\n  ret v2\n}\n", 42);
		expect_exit_on(c, "blk by value", "agg A0 size 8 align 4 leaves 0:i32 4:i32\nfunc $modify local (blk A0 s0) -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n  v1 = slotaddr s0\n  store.i32 [v1+0], 99 align 4\n  v2 = load.i32 [v1+4] align 4\n  ret v2\n}\nfunc $main global () -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n  v1 = slotaddr s0\n  store.i32 [v1+0], 5 align 4\n  store.i32 [v1+4], 7 align 4\n  v2 = call.i32 $modify(blk A0 v1)\n  v3 = load.i32 [v1+0] align 4\n  v4 = mul.i32 v3, 10\n  v5 = add.i32 v4, v2\n  ret v5\n}\n", 57);
		expect_exit_on(c, "blk return", "agg A0 size 8 align 4 leaves 0:i32 4:i32\nfunc $make local (i32 v1) -> blk A0 {\n  slot s0 size 8 align 4 taken\nb0:\n  v2 = slotaddr s0\n  store.i32 [v2+0], v1 align 4\n  v3 = add.i32 v1, 1\n  store.i32 [v2+4], v3 align 4\n  ret v2\n}\nfunc $main global () -> i32 {\n  slot s0 size 8 align 4 taken\nb0:\n  v1 = slotaddr s0\n  call.blk $make(i32 40) ret A0 [v1]\n  v2 = load.i32 [v1+0] align 4\n  v3 = load.i32 [v1+4] align 4\n  v4 = add.i32 v2, v3\n  ret v4\n}\n", 81);
		expect_exit_on(c, "memcpy and memset", "object $buf size 8 align 8 local {\n  bytes 01 02 03 04 05 06 07 08\n}\nfunc $main global () -> i32 {\n  slot s0 size 8 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = globaladdr $buf+0\n  memcpy [v1], [v2] size 8 align 4\n  v3 = add.PTR v1, 4\n  memset [v3], 0xaa size 4 align 1\n  v4 = load.i8 [v1+3] align 1\n  v5 = load.i8 [v1+5] align 1\n  v6 = zext.i32.i8 v4\n  v7 = zext.i32.i8 v5\n  v8 = shl.i32 v6, 8\n  v9 = or.i32 v8, v7\n  ret v9\n}\n", 4 * 256 + 170);
		expect_exit_on(c, "alloca", "func $main global () -> i32 {\nb0:\n  v1 = alloca 16 align 8\n  store.i8 [v1+15], 9 align 1\n  v2 = load.i8 [v1+15] align 1\n  v3 = zext.i32.i8 v2\n  ret v3\n}\n", 9);

		/* A va_list object holds one pointer: a slot of exactly the pointer's size works; the cells read back in order and a copy made after the first read continues from there: 10 + 20 + 20 + 30 = 80. */
		expect_exit_on(c, "varargs", "func $sum local (i32 v1, ...) -> i32 {\n  slot s0 size PSZ align PSZ taken\n  slot s1 size PSZ align PSZ taken\nb0:\n  v2 = slotaddr s0\n  v8 = slotaddr s1\n  vastart [v2]\n  v3 = vaarg.i32 [v2]\n  vacopy [v8], [v2]\n  v4 = vaarg.i32 [v2]\n  v5 = vaarg.i32 [v8]\n  v9 = vaarg.i32 [v2]\n  vaend [v8]\n  vaend [v2]\n  v6 = add.i32 v3, v4\n  v7 = add.i32 v6, v5\n  v10 = add.i32 v7, v9\n  ret v10\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = call.i32 $sum(i32 0, i32 10, i32 20, i32 30) fixed 1 variadic\n  ret v1\n}\n", 80);

		/* The argument block: argc, an array of argc + 1 pointers each PSZ bytes (the last null) and the strings; argv[1][1] is 'e' (101), the final pointer is null: 101 + 1. */
		ir_interp_options_init(&options);
		options.argc = 3;
		options.argv = arguments;
		started = run_text(c->target, &options, expand("func $main global (i32 v1, PTR v2) -> i32 {\nb0:\n  v3 = load.PTR [v2+PSZ] align PSZ\n  v4 = load.i8 [v3+1] align 1\n  v5 = zext.i32.i8 v4\n  v6 = load.PTR [v2+PSZ3] align PSZ\n  v7 = icmp.eq.PTR v6, 0\n  v8 = add.i32 v5, v7\n  ret v8\n}\n", c), &result);
		if (started) {
			CHECK_I64(result.status, IR_INTERP_EXIT);
			CHECK_I64(result.exit_code, 102);
			if (result.status != IR_INTERP_EXIT || result.exit_code != 102)
				printf("  target: %s case: argv\n  message: %s\n", c->name, result.message);

			ir_interp_result_free(&result);
		}

		/* The array has exactly argc + 1 pointers: the slot after the final null is outside it. */
		started = run_text(c->target, &options, expand("func $main global (i32 v1, PTR v2) -> i32 {\nb0:\n  v3 = load.PTR [v2+PSZ4] align PSZ\n  ret 0\n}\n", c), &result);
		if (started) {
			CHECK_I64(result.status, IR_INTERP_TRAP);
			CHECK(strstr(result.message, "load out of bounds") != NULL);
			ir_interp_result_free(&result);
		}

		/* printf reads a string and a number from a 32-bit or 64-bit program the same way. */
		started = run_text(c->target, NULL, expand("declare func $printf\nobject $fmt size 7 align 1 local readonly string {\n  bytes 25 73 20 25 64 0a 00\n}\nobject $word size 3 align 1 local readonly string {\n  bytes 68 69 00\n}\nfunc $main global () -> i32 {\nb0:\n  v1 = globaladdr $fmt+0\n  v2 = globaladdr $word+0\n  v3 = call.i32 $printf(PTR v1, PTR v2, i32 42) fixed 1 variadic\n  ret v3\n}\n", c), &result);
		if (started) {
			CHECK_I64(result.status, IR_INTERP_EXIT);
			CHECK_I64(result.exit_code, 6);
			CHECK_U64(result.output.length, 6);
			if (result.output.length == 6)
				CHECK_MEM(result.output.data, "hi 42\n", 6);

			ir_interp_result_free(&result);
		}
	}
}

/*
 * Writes a program that calls the runtime function name with one or two
 * constant arguments and, when expected_bits is not NULL, returns 1 when the
 * result has exactly those bits.
 *
 * An argument written "nan" is a NaN made by dividing zero by zero in the
 * argument's type.  A floating result is stored and read back as the integer
 * of the same size so that its bits can be compared.
 */
static void
helper_text(
	char *text,
	const char *name,
	const char *result_type,
	const char *left_type,
	const char *left_bits,
	const char *right_type,
	const char *right_bits,
	const char *expected_bits)
{
	char prelude[512];
	char arguments[128];
	char tail[512];
	const char *left_name;
	const char *right_name;
	const char *integer;
	unsigned size;

	/* A NaN argument reads the register that holds the quotient; any other reads its own constant. */
	prelude[0] = '\0';
	left_name = "v3";
	if (strcmp(left_bits, "nan") == 0) {
		left_name = "v11";
		sprintf(prelude + strlen(prelude), "  v10 = const.%s 0x0\n  v11 = fdiv.%s v10, v10\n", left_type, left_type);
	} else {
		sprintf(prelude + strlen(prelude), "  v3 = const.%s %s\n", left_type, left_bits);
	}

	sprintf(arguments, "%s %s", left_type, left_name);
	if (right_type != NULL) {
		right_name = "v4";
		if (strcmp(right_bits, "nan") == 0) {
			right_name = "v11";
			sprintf(prelude + strlen(prelude), "  v10 = const.%s 0x0\n  v11 = fdiv.%s v10, v10\n", right_type, right_type);
		} else {
			sprintf(prelude + strlen(prelude), "  v4 = const.%s %s\n", right_type, right_bits);
		}

		sprintf(arguments + strlen(arguments), ", %s %s", right_type, right_name);
	}

	/* A trap test has no expected bits and returns 0 when the call comes back. */
	tail[0] = '\0';
	if (expected_bits == NULL) {
		sprintf(tail, "  ret 0\n");
	} else if (result_type[0] == 'i') {
		sprintf(tail, "  v2 = icmp.eq.%s v1, %s\n  ret v2\n", result_type, expected_bits);
	} else {
		integer = "i32";
		size = 4;
		if (strcmp(result_type, "f64") == 0) {
			integer = "i64";
			size = 8;
		}

		sprintf(tail, "  v90 = slotaddr s0\n  store.%s [v90+0], v1 align %u\n  v91 = load.%s [v90+0] align %u\n  v92 = icmp.eq.%s v91, %s\n  ret v92\n", result_type, size, integer, size, integer, expected_bits);
	}

	sprintf(text, "declare func $%s\nfunc $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n%s  v1 = call.%s $%s(%s)\n%s}\n", name, prelude, result_type, name, arguments, tail);
}

/*
 * Checks that a call of a runtime function on a target returns the expected
 * bits.
 */
static void
check_helper(
	const struct width_case *c,
	const char *name,
	const char *result_type,
	const char *left_type,
	const char *left_bits,
	const char *right_type,
	const char *right_bits,
	const char *expected_bits)
{
	char text[TEXT_SIZE];
	char label[160];

	helper_text(text, name, result_type, left_type, left_bits, right_type, right_bits, expected_bits);
	sprintf(label, "%s(%s, %s) expected %s", name, left_bits, right_bits == NULL ? "-" : right_bits, expected_bits);
	expect_exit_on(c, label, text, 1);
}

/*
 * Checks that a runtime function with a binary32 result gives a value that is
 * already rounded to binary32: the result is widened by an instruction and
 * the bits of the binary64 value are compared.
 */
static void
check_helper_rounded(
	const struct width_case *c,
	const char *name,
	const char *left_type,
	const char *left_bits,
	const char *expected_bits)
{
	char text[TEXT_SIZE];
	char label[160];

	sprintf(text, "declare func $%s\nfunc $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n  v3 = const.%s %s\n  v1 = call.f32 $%s(%s v3)\n  v5 = fpext.f64.f32 v1\n  v90 = slotaddr s0\n  store.f64 [v90+0], v5 align 8\n  v91 = load.i64 [v90+0] align 8\n  v92 = icmp.eq.i64 v91, %s\n  ret v92\n}\n", name, left_type, left_bits, name, left_type, expected_bits);
	sprintf(label, "%s(%s) widened expected %s", name, left_bits, expected_bits);
	expect_exit_on(c, label, text, 1);
}

/*
 * Checks that a call of a runtime function on a target traps with the reason.
 */
static void
check_helper_trap(
	const struct width_case *c,
	const char *name,
	const char *result_type,
	const char *left_type,
	const char *left_bits,
	const char *right_type,
	const char *right_bits,
	const char *reason)
{
	char text[TEXT_SIZE];
	char label[160];

	helper_text(text, name, result_type, left_type, left_bits, right_type, right_bits, NULL);
	sprintf(label, "%s on %s traps: %s", name, c->name, reason);
	expect_end(c->target, NULL, label, text, IR_INTERP_TRAP, reason);
}

/*
 * Checks the comparison helpers of one format on a target: for each of the
 * four pairs (1.0 and 2.0, 2.0 and 2.0, 2.0 and 1.0, a NaN and 1.0) the
 * returned int.  An ordered pair gives -1, 0 or 1 (1 for any unequal pair
 * for eq and ne); an unordered pair gives 1 for eq, ne, le and lt and -1 for
 * ge and gt, so that the caller's test against 0 is false (true for ne).
 */
static void
check_helper_compares(
	const struct width_case *c,
	const char *type,
	const char *suffix,
	const char *one,
	const char *two)
{
	static const char *const names[] = { "eq", "ne", "ge", "gt", "le", "lt" };
	static const char *const expected[6][4] = {
		{ "1", "0", "1", "1" },
		{ "1", "0", "1", "1" },
		{ "0xffffffff", "0", "1", "0xffffffff" },
		{ "0xffffffff", "0", "1", "0xffffffff" },
		{ "0xffffffff", "0", "1", "1" },
		{ "0xffffffff", "0", "1", "1" }
	};
	char name[32];
	size_t index;

	for (index = 0;
	     index < ZC_COUNTOF(names);
	     index++) {
		sprintf(name, "__%s%s2", names[index], suffix);
		check_helper(c, name, "i32", type, one, type, two, expected[index][0]);
		check_helper(c, name, "i32", type, two, type, two, expected[index][1]);
		check_helper(c, name, "i32", type, two, type, one, expected[index][2]);
		check_helper(c, name, "i32", type, "nan", type, one, expected[index][3]);
		check_helper(c, name, "i32", type, one, type, "nan", expected[index][3]);
	}
}

/*
 * Checks the runtime helpers the interpreter runs (64-bit integer
 * arithmetic and software floating point) on the 32-bit and big endian
 * targets and on x86_64.  The expected values are worked out by hand from the
 * two's-complement rules and IEEE 754.
 */
static void
test_runtime_helpers(void)
{
	static const struct width_case cases[] = {
		{ &zc_target_x86_64, "x86_64", "i64", 8, 0 },
		{ &zc_target_i386, "i386", "i32", 4, 0 },
		{ &zc_target_ppc32, "ppc32", "i32", 4, 1 },
		{ &zc_target_m68k, "m68k", "i32", 4, 1 },
		{ &zc_target_ppc64, "ppc64", "i64", 8, 1 }
	};
	const struct width_case *c;
	size_t index;

	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		c = &cases[index];

		/* Signed division truncates toward zero: -7 / 2 = -3, 7 / -2 = -3, -7 / -2 = 3, 2^32 / 3 = 0x55555555. */
		check_helper(c, "__divdi3", "i64", "i64", "0xfffffffffffffff9", "i64", "2", "0xfffffffffffffffd");
		check_helper(c, "__divdi3", "i64", "i64", "7", "i64", "0xfffffffffffffffe", "0xfffffffffffffffd");
		check_helper(c, "__divdi3", "i64", "i64", "0xfffffffffffffff9", "i64", "0xfffffffffffffffe", "3");
		check_helper(c, "__divdi3", "i64", "i64", "0x0000000100000000", "i64", "3", "0x0000000055555555");

		/* Unsigned division: (2^64 - 1) / 16 = 0x0fff...f; (2^64 - 7) / 2 = 0x7fff...fc. */
		check_helper(c, "__udivdi3", "i64", "i64", "0xffffffffffffffff", "i64", "16", "0x0fffffffffffffff");
		check_helper(c, "__udivdi3", "i64", "i64", "0xfffffffffffffff9", "i64", "2", "0x7ffffffffffffffc");

		/* The signed remainder has the sign of the dividend: -7 % 2 = -1, 7 % -2 = 1, -7 % -2 = -1. */
		check_helper(c, "__moddi3", "i64", "i64", "0xfffffffffffffff9", "i64", "2", "0xffffffffffffffff");
		check_helper(c, "__moddi3", "i64", "i64", "7", "i64", "0xfffffffffffffffe", "1");
		check_helper(c, "__moddi3", "i64", "i64", "0xfffffffffffffff9", "i64", "0xfffffffffffffffe", "0xffffffffffffffff");

		/* (2^64 - 1) mod 10 = 18446744073709551615 mod 10 = 5. */
		check_helper(c, "__umoddi3", "i64", "i64", "0xffffffffffffffff", "i64", "10", "5");

		/* Multiplication wraps at 64 bits: (2^32 + 1)^2 = 2^64 + 2^33 + 1, -3 * 7 = -21, (2^32 - 1)^2 = 0xfffffffe00000001. */
		check_helper(c, "__muldi3", "i64", "i64", "0x0000000100000001", "i64", "0x0000000100000001", "0x0000000200000001");
		check_helper(c, "__muldi3", "i64", "i64", "0xfffffffffffffffd", "i64", "7", "0xffffffffffffffeb");
		check_helper(c, "__muldi3", "i64", "i64", "0x00000000ffffffff", "i64", "0x00000000ffffffff", "0xfffffffe00000001");

		/* Shifts by 0, 4, 36 and 63 of a value whose halves differ. */
		check_helper(c, "__ashldi3", "i64", "i64", "0x0123456789abcdef", "i32", "0", "0x0123456789abcdef");
		check_helper(c, "__ashldi3", "i64", "i64", "0x0123456789abcdef", "i32", "4", "0x123456789abcdef0");
		check_helper(c, "__ashldi3", "i64", "i64", "0x0123456789abcdef", "i32", "36", "0x9abcdef000000000");
		check_helper(c, "__ashldi3", "i64", "i64", "0x0123456789abcdef", "i32", "63", "0x8000000000000000");
		check_helper(c, "__lshrdi3", "i64", "i64", "0xfedcba9876543210", "i32", "4", "0x0fedcba987654321");
		check_helper(c, "__lshrdi3", "i64", "i64", "0xfedcba9876543210", "i32", "36", "0x000000000fedcba9");
		check_helper(c, "__lshrdi3", "i64", "i64", "0x8000000000000000", "i32", "63", "1");
		check_helper(c, "__ashrdi3", "i64", "i64", "0xfedcba9876543210", "i32", "4", "0xffedcba987654321");
		check_helper(c, "__ashrdi3", "i64", "i64", "0xfedcba9876543210", "i32", "36", "0xffffffffffedcba9");
		check_helper(c, "__ashrdi3", "i64", "i64", "0x7edcba9876543210", "i32", "4", "0x07edcba987654321");
		check_helper(c, "__ashrdi3", "i64", "i64", "0x8000000000000000", "i32", "63", "0xffffffffffffffff");

		/* A zero divisor, the minimum divided by -1 and a count of 64 trap, as the instructions do. */
		check_helper_trap(c, "__divdi3", "i64", "i64", "5", "i64", "0", "division by zero");
		check_helper_trap(c, "__udivdi3", "i64", "i64", "5", "i64", "0", "division by zero");
		check_helper_trap(c, "__moddi3", "i64", "i64", "5", "i64", "0", "division by zero");
		check_helper_trap(c, "__umoddi3", "i64", "i64", "5", "i64", "0", "division by zero");
		check_helper_trap(c, "__divdi3", "i64", "i64", "0x8000000000000000", "i64", "0xffffffffffffffff", "division overflow");
		check_helper_trap(c, "__moddi3", "i64", "i64", "0x8000000000000000", "i64", "0xffffffffffffffff", "division overflow");
		check_helper_trap(c, "__ashldi3", "i64", "i64", "1", "i32", "64", "shift count out of range");
		check_helper_trap(c, "__lshrdi3", "i64", "i64", "1", "i32", "64", "shift count out of range");
		check_helper_trap(c, "__ashrdi3", "i64", "i64", "1", "i32", "64", "shift count out of range");

		/* Another result type than the helper's, and another argument type, are not the helper. */
		check_helper_trap(c, "__divdi3", "i32", "i32", "6", "i32", "3", "bad call of runtime function");
		check_helper_trap(c, "__ashldi3", "i64", "i64", "1", "i64", "1", "bad call of runtime function");
		check_helper_trap(c, "__adddf3", "f64", "f64", "0x3ff0000000000000", NULL, NULL, "bad call of runtime function");
		check_helper_trap(c, "__divdi3", "i32", "i64", "6", "i64", "3", "bad call of runtime function");
		check_helper_trap(c, "__extendsfdf2", "f32", "f32", "0x3f800000", NULL, NULL, "bad call of runtime function");
		check_helper_trap(c, "__extendsfdf2", "f64", "f32", "0x3f800000", "f32", "0x3f800000", "bad call of runtime function");

		/* binary32 arithmetic: 1.0 + 2.0 = 3.0, 0.1f + 0.2f = 0x3e99999a, 3.0 - 2.0 = 1.0, 3.0 * 0.5 = 1.5, 1.0 / 3.0 = 0x3eaaaaab, 1.0 / 0 = +inf. */
		check_helper(c, "__addsf3", "f32", "f32", "0x3f800000", "f32", "0x40000000", "0x40400000");
		check_helper(c, "__addsf3", "f32", "f32", "0x3dcccccd", "f32", "0x3e4ccccd", "0x3e99999a");
		check_helper(c, "__subsf3", "f32", "f32", "0x40400000", "f32", "0x40000000", "0x3f800000");
		check_helper(c, "__mulsf3", "f32", "f32", "0x40400000", "f32", "0x3f000000", "0x3fc00000");
		check_helper(c, "__divsf3", "f32", "f32", "0x3f800000", "f32", "0x40400000", "0x3eaaaaab");
		check_helper(c, "__divsf3", "f32", "f32", "0x3f800000", "f32", "0x00000000", "0x7f800000");

		/* binary64 arithmetic: 1.0 + 2.0 = 3.0, 3.0 - 1.0 = 2.0, 1.5 * 2.0 = 3.0, 1.0 / 3.0 = 0x3fd5555555555555, +-1.0 / 0 = +-inf. */
		check_helper(c, "__adddf3", "f64", "f64", "0x3ff0000000000000", "f64", "0x4000000000000000", "0x4008000000000000");
		check_helper(c, "__subdf3", "f64", "f64", "0x4008000000000000", "f64", "0x3ff0000000000000", "0x4000000000000000");
		check_helper(c, "__muldf3", "f64", "f64", "0x3ff8000000000000", "f64", "0x4000000000000000", "0x4008000000000000");
		check_helper(c, "__divdf3", "f64", "f64", "0x3ff0000000000000", "f64", "0x4008000000000000", "0x3fd5555555555555");
		check_helper(c, "__divdf3", "f64", "f64", "0x3ff0000000000000", "f64", "0x0000000000000000", "0x7ff0000000000000");
		check_helper(c, "__divdf3", "f64", "f64", "0xbff0000000000000", "f64", "0x0000000000000000", "0xfff0000000000000");

		/* Format changes: 1.0f is 1.0, -inf stays -inf; 0.1 narrows to 0x3dcccccd, 2^128 overflows to +inf. */
		check_helper(c, "__extendsfdf2", "f64", "f32", "0x3f800000", NULL, NULL, "0x3ff0000000000000");
		check_helper(c, "__extendsfdf2", "f64", "f32", "0xff800000", NULL, NULL, "0xfff0000000000000");
		check_helper(c, "__truncdfsf2", "f32", "f64", "0x3fb999999999999a", NULL, NULL, "0x3dcccccd");
		check_helper(c, "__truncdfsf2", "f32", "f64", "0x47f0000000000000", NULL, NULL, "0x7f800000");

		/* A binary32 result is rounded to binary32 itself: 0.1 narrows to 0x3dcccccd, which widens to 0x3fb99999a0000000, and 2^24 + 1 converts to 2^24, which widens to 0x4170000000000000 (not 0x4170000010000000). */
		check_helper_rounded(c, "__truncdfsf2", "f64", "0x3fb999999999999a", "0x3fb99999a0000000");
		check_helper_rounded(c, "__floatdisf", "i64", "16777217", "0x4170000000000000");
		check_helper_rounded(c, "__floatundisf", "i64", "16777217", "0x4170000000000000");
		check_helper_rounded(c, "__floatsisf", "i32", "16777217", "0x4170000000000000");

		/* Signed integer to floating: -2 and 2^31 - 1 from 32 bits; -1, 2^24 + 1 (a tie, to even), 2^53 + 1 (a tie, to even) and -2^63 from 64 bits. */
		check_helper(c, "__floatsisf", "f32", "i32", "0xfffffffe", NULL, NULL, "0xc0000000");
		check_helper(c, "__floatsidf", "f64", "i32", "0xfffffffe", NULL, NULL, "0xc000000000000000");
		check_helper(c, "__floatsidf", "f64", "i32", "0x7fffffff", NULL, NULL, "0x41dfffffffc00000");
		check_helper(c, "__floatdisf", "f32", "i64", "0xffffffffffffffff", NULL, NULL, "0xbf800000");
		check_helper(c, "__floatdisf", "f32", "i64", "16777217", NULL, NULL, "0x4b800000");
		check_helper(c, "__floatdidf", "f64", "i64", "0xffffffffffffffff", NULL, NULL, "0xbff0000000000000");
		check_helper(c, "__floatdidf", "f64", "i64", "0x0020000000000001", NULL, NULL, "0x4340000000000000");
		check_helper(c, "__floatdidf", "f64", "i64", "0x8000000000000000", NULL, NULL, "0xc3e0000000000000");

		/* Unsigned integer to floating: 2^32 - 1 from 32 bits (2^32 in binary32, exact in binary64); 2^64 - 1 from 64 bits (2^64 in both). */
		check_helper(c, "__floatunsisf", "f32", "i32", "0xffffffff", NULL, NULL, "0x4f800000");
		check_helper(c, "__floatunsidf", "f64", "i32", "0xffffffff", NULL, NULL, "0x41efffffffe00000");
		check_helper(c, "__floatundisf", "f32", "i64", "0xffffffffffffffff", NULL, NULL, "0x5f800000");
		check_helper(c, "__floatundidf", "f64", "i64", "0xffffffffffffffff", NULL, NULL, "0x43f0000000000000");

		/* Floating to signed integer truncates toward zero: -2.5f and -2.9 give -2; 2^40 and -2^40 from 64 bits. */
		check_helper(c, "__fixsfsi", "i32", "f32", "0xc0200000", NULL, NULL, "0xfffffffe");
		check_helper(c, "__fixdfsi", "i32", "f64", "0xc007333333333333", NULL, NULL, "0xfffffffe");
		check_helper(c, "__fixsfdi", "i64", "f32", "0x53800000", NULL, NULL, "0x0000010000000000");
		check_helper(c, "__fixdfdi", "i64", "f64", "0x4270000000000000", NULL, NULL, "0x0000010000000000");
		check_helper(c, "__fixdfdi", "i64", "f64", "0xc270000000000000", NULL, NULL, "0xffffff0000000000");

		/* Floating to unsigned integer: 0.5f gives 0, 2^32 - 1 fits 32 bits, 2^63 fits 64 bits. */
		check_helper(c, "__fixunssfsi", "i32", "f32", "0x3f000000", NULL, NULL, "0");
		check_helper(c, "__fixunsdfsi", "i32", "f64", "0x41efffffffe00000", NULL, NULL, "0xffffffff");
		check_helper(c, "__fixunssfdi", "i64", "f32", "0x5f000000", NULL, NULL, "0x8000000000000000");
		check_helper(c, "__fixunsdfdi", "i64", "f64", "0x43e0000000000000", NULL, NULL, "0x8000000000000000");

		/* A value outside the integer type, and a NaN, trap as the instructions do. */
		check_helper_trap(c, "__fixdfsi", "i32", "f64", "0x41e0000000000000", NULL, NULL, "float to integer out of range");
		check_helper_trap(c, "__fixsfsi", "i32", "f32", "nan", NULL, NULL, "float to integer out of range");
		check_helper_trap(c, "__fixunssfsi", "i32", "f32", "0xbf800000", NULL, NULL, "float to integer out of range");
		check_helper_trap(c, "__fixdfdi", "i64", "f64", "0x43e0000000000000", NULL, NULL, "float to integer out of range");

		/* Comparisons of binary32 and binary64. */
		check_helper_compares(c, "f32", "sf", "0x3f800000", "0x40000000");
		check_helper_compares(c, "f64", "df", "0x3ff0000000000000", "0x4000000000000000");
	}
}

/*
 * Runs a program on every target with a 32-byte object at v1 and a second
 * cell at v2 (16 bytes on), the body after it; it must end with exit code
 * code (the same on both byte orders), or with a trap holding reason.
 */
static void
expect_atomic_call(
	const char *label,
	const char *body,
	int code,
	const char *reason)
{
	static const char *const operations[9] = {
		"load", "store", "exchange", "compare_exchange", "fetch_add", "fetch_sub", "fetch_and", "fetch_or", "fetch_xor"
	};
	static const unsigned sizes[4] = { 1, 2, 4, 8 };
	static char template_text[TEXT_SIZE];
	char line[64];
	size_t operation;
	size_t size;

	/* Declares the nine functions of each of the four sizes. */
	template_text[0] = '\0';
	for (size = 0;
	     size < 4;
	     size++) {
		for (operation = 0;
		     operation < 9;
		     operation++) {
			sprintf(line, "declare func $__atomic_%s_%u\n", operations[operation], sizes[size]);
			strcat(template_text, line);
		}
	}

	strcat(template_text, "func $main global () -> i32 {\n  slot s0 size 32 align 8 taken\nb0:\n  v1 = slotaddr s0\n  v2 = add.%s v1, 16\n");
	strcat(template_text, body);
	strcat(template_text, "}\n");
	expect_on_each(label, template_text, code, code, reason);
}

/*
 * Checks the sized atomic functions of the C library, the calls an atomic
 * operation wider than the target's instructions is rewritten into: one
 * thread, the old value returned, the new one cut to the type's width, a
 * compare-exchange that writes the expected cell only on a mismatch, the
 * orders not looked at, and a call whose types are not the function's, or
 * whose object is out of bounds, a trap.  The values are worked out by hand.
 */
static void
test_atomic_runtime_helpers(void)
{
	/* fetch_add returns the old value and wraps: 0xffffffff + 2 = 1 (mod 2^32); the 8-byte one wraps the same way at 2^64. */
	expect_atomic_call("fetch_add_4 wraps",
		"  atomic.store.i32 [v1], 0xffffffff seq_cst\n  v3 = call.i32 $__atomic_fetch_add_4(%s v1, i32 2, i32 5)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v3, 0xffffffff\n  v6 = icmp.eq.i32 v4, 1\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);
	expect_atomic_call("fetch_add_8 wraps",
		"  atomic.store.i64 [v1], 0xffffffffffffffff seq_cst\n  v3 = call.i64 $__atomic_fetch_add_8(%s v1, i64 2, i32 0)\n  v4 = atomic.load.i64 [v1] seq_cst\n  v5 = icmp.eq.i64 v3, 0xffffffffffffffff\n  v6 = icmp.eq.i64 v4, 1\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);

	/* fetch_sub of 1 from 0 in one byte: the old value 0, the new 0xff, and the next byte (0x10) untouched; and in two bytes 0 - 1 = 0xffff. */
	expect_atomic_call("fetch_sub_1 wraps, next byte kept",
		"  store.i8 [v1+1], 0x10 align 1\n  atomic.store.i8 [v1], 0 relaxed\n  v3 = call.i8 $__atomic_fetch_sub_1(%s v1, i8 1, i32 5)\n  v4 = atomic.load.i8 [v1] seq_cst\n  v5 = load.i8 [v1+1] align 1\n  v6 = icmp.eq.i8 v3, 0\n  v7 = icmp.eq.i8 v4, 0xff\n  v8 = icmp.eq.i8 v5, 0x10\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n", 1, NULL);
	expect_atomic_call("fetch_sub_2 wraps",
		"  atomic.store.i16 [v1], 0 seq_cst\n  v3 = call.i16 $__atomic_fetch_sub_2(%s v1, i16 1, i32 5)\n  v4 = atomic.load.i16 [v1] seq_cst\n  v5 = icmp.eq.i16 v4, 0xffff\n  v6 = icmp.eq.i16 v3, 0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);

	/* The bitwise functions: 0xf0f0f0f0 & 0x0ff0ff00 = 0x00f0f000, | 0x0000000f = 0xf0f0f0ff, ^ 0xffff0000 = 0x0f0ff0f0. */
	expect_atomic_call("fetch_and_4",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = call.i32 $__atomic_fetch_and_4(%s v1, i32 0x0ff0ff00, i32 5)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0x00f0f000\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);
	expect_atomic_call("fetch_or_4",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = call.i32 $__atomic_fetch_or_4(%s v1, i32 0x0000000f, i32 5)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0xf0f0f0ff\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);
	expect_atomic_call("fetch_xor_4",
		"  atomic.store.i32 [v1], 0xf0f0f0f0 seq_cst\n  v3 = call.i32 $__atomic_fetch_xor_4(%s v1, i32 0xffff0000, i32 5)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = icmp.eq.i32 v4, 0x0f0ff0f0\n  v6 = icmp.eq.i32 v3, 0xf0f0f0f0\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);

	/* exchange returns the old value and stores the new one. */
	expect_atomic_call("exchange_2",
		"  atomic.store.i16 [v1], 0x1234 seq_cst\n  v3 = call.i16 $__atomic_exchange_2(%s v1, i16 0x5678, i32 5)\n  v4 = atomic.load.i16 [v1] seq_cst\n  v5 = icmp.eq.i16 v3, 0x1234\n  v6 = icmp.eq.i16 v4, 0x5678\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);

	/* load and store move the value, not the order argument (3 is not the 7 that is stored); the 8-byte ones keep both halves. */
	expect_atomic_call("store_4 stores the value, not the order",
		"  call.void $__atomic_store_4(%s v1, i32 7, i32 3)\n  v3 = atomic.load.i32 [v1] seq_cst\n  v4 = icmp.eq.i32 v3, 7\n  ret v4\n", 1, NULL);
	expect_atomic_call("store_8 and load_8 keep both halves",
		"  call.void $__atomic_store_8(%s v1, i64 0x0123456789abcdef, i32 5)\n  v3 = atomic.load.i64 [v1] seq_cst\n  v4 = call.i64 $__atomic_load_8(%s v1, i32 2)\n  v5 = icmp.eq.i64 v3, 0x0123456789abcdef\n  v6 = icmp.eq.i64 v4, 0x0123456789abcdef\n  v7 = and.i32 v5, v6\n  ret v7\n", 1, NULL);
	expect_atomic_call("load_1",
		"  atomic.store.i8 [v1], 0x5a seq_cst\n  v3 = call.i8 $__atomic_load_1(%s v1, i32 5)\n  v4 = icmp.eq.i8 v3, 0x5a\n  ret v4\n", 1, NULL);
	expect_atomic_call("load_2",
		"  atomic.store.i16 [v1], 0xbeef seq_cst\n  v3 = call.i16 $__atomic_load_2(%s v1, i32 5)\n  v4 = icmp.eq.i16 v3, 0xbeef\n  ret v4\n", 1, NULL);

	/* compare_exchange: a match writes the object and returns 1 (the expected cell is kept at 5); a mismatch returns 0, keeps the object and writes the object's value to the expected cell. */
	expect_atomic_call("compare_exchange_4 matches",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 5 seq_cst\n  v3 = call.i8 $__atomic_compare_exchange_4(%s v1, %s v2, i32 9, i32 5, i32 5)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = atomic.load.i32 [v2] seq_cst\n  v6 = icmp.eq.i8 v3, 1\n  v7 = icmp.eq.i32 v4, 9\n  v8 = icmp.eq.i32 v5, 5\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n", 1, NULL);
	expect_atomic_call("compare_exchange_4 differs",
		"  atomic.store.i32 [v1], 5 seq_cst\n  atomic.store.i32 [v2], 6 seq_cst\n  v3 = call.i8 $__atomic_compare_exchange_4(%s v1, %s v2, i32 9, i32 5, i32 0)\n  v4 = atomic.load.i32 [v1] seq_cst\n  v5 = atomic.load.i32 [v2] seq_cst\n  v6 = icmp.eq.i8 v3, 0\n  v7 = icmp.eq.i32 v4, 5\n  v8 = icmp.eq.i32 v5, 5\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n", 1, NULL);
	expect_atomic_call("compare_exchange_8 differs in the high half",
		"  atomic.store.i64 [v1], 0x0000000100000002 seq_cst\n  atomic.store.i64 [v2], 0x0000000200000002 seq_cst\n  v3 = call.i8 $__atomic_compare_exchange_8(%s v1, %s v2, i64 7, i32 5, i32 5)\n  v4 = atomic.load.i64 [v1] seq_cst\n  v5 = atomic.load.i64 [v2] seq_cst\n  v6 = icmp.eq.i8 v3, 0\n  v7 = icmp.eq.i64 v4, 0x0000000100000002\n  v8 = icmp.eq.i64 v5, 0x0000000100000002\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n", 1, NULL);
	expect_atomic_call("compare_exchange_1 compares one byte",
		"  store.i8 [v1+0], 3 align 1\n  store.i8 [v1+1], 0x77 align 1\n  store.i8 [v2+0], 3 align 1\n  store.i8 [v2+1], 0x01 align 1\n  v3 = call.i8 $__atomic_compare_exchange_1(%s v1, %s v2, i8 4, i32 4, i32 2)\n  v4 = load.i8 [v1+0] align 1\n  v5 = load.i8 [v1+1] align 1\n  v6 = icmp.eq.i8 v3, 1\n  v7 = icmp.eq.i8 v4, 4\n  v8 = icmp.eq.i8 v5, 0x77\n  v9 = and.i32 v6, v7\n  v10 = and.i32 v9, v8\n  ret v10\n", 1, NULL);

	/* A call with another result type, argument type or argument count than the function takes is not the function. */
	expect_atomic_call("load_4 with an i64 result",
		"  v3 = call.i64 $__atomic_load_4(%s v1, i32 5)\n  ret 0\n", 0, "bad call of runtime function");
	expect_atomic_call("fetch_add_4 with an i16 operand",
		"  v3 = call.i32 $__atomic_fetch_add_4(%s v1, i16 1, i32 5)\n  ret 0\n", 0, "bad call of runtime function");
	expect_atomic_call("load_4 with the order missing",
		"  v3 = call.i32 $__atomic_load_4(%s v1)\n  ret 0\n", 0, "bad call of runtime function");
	expect_atomic_call("store_4 with an i8 address",
		"  call.void $__atomic_store_4(i8 1, i32 1, i32 5)\n  ret 0\n", 0, "bad call of runtime function");

	/* An object or an expected cell out of bounds is a trap: the slot is 32 bytes. */
	expect_atomic_call("load_4 past the object",
		"  v3 = add.%s v1, 30\n  v4 = call.i32 $__atomic_load_4(%s v3, i32 5)\n  ret 0\n", 0, "load out of bounds");
	expect_atomic_call("fetch_add_8 past the object",
		"  v3 = add.%s v1, 28\n  v4 = call.i64 $__atomic_fetch_add_8(%s v3, i64 1, i32 5)\n  ret 0\n", 0, "store out of bounds");
	expect_atomic_call("compare_exchange_4 with the expected cell past the object",
		"  v3 = add.%s v1, 30\n  v4 = call.i8 $__atomic_compare_exchange_4(%s v1, %s v3, i32 1, i32 5, i32 5)\n  ret 0\n", 0, "store out of bounds");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_int_ops();
	/* Checks rotl.i32 and rotl.i64 execution in the interpreter, including modulo counts and negative counts. */
	expect_output(NULL, "rotl.i32",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = rotl.i32 0x12345678, 8\n"
	    "  v2 = rotl.i32 0x12345678, 0\n"
	    "  v3 = rotl.i32 0x12345678, -8\n"
	    "  v4 = icmp.eq.i32 v1, 0x34567812\n"
	    "  v5 = icmp.eq.i32 v2, 0x12345678\n"
	    "  v6 = icmp.eq.i32 v3, 0x78123456\n"
	    "  v7 = and.i32 v4, v5\n"
	    "  v8 = and.i32 v7, v6\n"
	    "  ret v8\n"
	    "}\n",
	    "", 1);
	expect_output(NULL, "rotl.i64",
	    "func $main global () -> i32 {\n"
	    "b0:\n"
	    "  v1 = rotl.i64 0x0123456789abcdef, 16\n"
	    "  v2 = rotl.i64 0x0123456789abcdef, 64\n"
	    "  v3 = rotl.i64 0x0123456789abcdef, -16\n"
	    "  v4 = icmp.eq.i64 v1, 0x456789abcdef0123\n"
	    "  v5 = icmp.eq.i64 v2, 0x0123456789abcdef\n"
	    "  v6 = icmp.eq.i64 v3, 0xcdef0123456789ab\n"
	    "  v7 = and.i32 v4, v5\n"
	    "  v8 = and.i32 v7, v6\n"
	    "  ret v8\n"
	    "}\n",
	    "", 1);
	test_int_convert_compare();
	test_div_traps();
	test_float_ops();
	test_f80_f128();
	test_memory_bounds();
	test_calls_and_blk();
	test_varargs();
	test_builtins_printf();
	test_limits();
	test_argv();
	test_thread_local_as_global();
	test_control_flow();
	test_inline_asm();
	test_globals();
	test_entry();
	test_stack_save_restore();
	test_atomics_sequential();
	test_pointer_width_and_endian();
	test_runtime_helpers();
	test_atomic_runtime_helpers();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_interp");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
