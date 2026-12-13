/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the lowering of operations into runtime function calls.
 *
 * Two kinds of test.  The shape tests write a function in the IR text form,
 * lower it for a target and features, and compare the printed text with a
 * text written by hand from the design's rule table.  The equivalence tests
 * write a small program for one operation (or a loop of several), run it in
 * the interpreter before and after the lowering on seven combinations of
 * target and features, and require the same end: the same exit code, or the
 * same trap reason.  Each program compares the result with a constant
 * worked out by hand from the two's-complement rules and IEEE 754 (bit
 * patterns written in hexadecimal), so a wrong rule and a wrong interpreter
 * would not agree by accident.  The loop's expected value comes from a
 * reference written here with plain unsigned arithmetic.  Whether a rule
 * applies to a combination is part of each case: the lowered text has the
 * helper's call exactly where the design's table says, and is identical to
 * the original everywhere else.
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
#define TEXT_SIZE 4096

/* The combinations of target and features a case is run on, as bits of a mask. */
#define CONFIG_X86_64 0x01U
#define CONFIG_I386_HARD 0x02U
#define CONFIG_I386_SOFT 0x04U
#define CONFIG_PPC32 0x08U
#define CONFIG_M68K_HARD 0x10U
#define CONFIG_M68K_SOFT 0x20U
#define CONFIG_PPC64 0x40U

/* The combinations that lower a 64-bit integer division, remainder, multiplication or variable shift: every 32-bit target. */
#define MASK_INT64 (CONFIG_I386_HARD | CONFIG_I386_SOFT | CONFIG_PPC32 | CONFIG_M68K_HARD | CONFIG_M68K_SOFT)

/* The combinations that lower floating arithmetic, comparison, format changes and conversions with a 32-bit integer: soft float only. */
#define MASK_SOFT (CONFIG_I386_SOFT | CONFIG_M68K_SOFT)

/* The hard-float rows of the design's table: where a signed 64-bit integer to binary32 conversion is a helper. */
#define MASK_SIGNED64_TO_F32 (MASK_SOFT | CONFIG_PPC32 | CONFIG_PPC64 | CONFIG_M68K_HARD)

/* Where a conversion between a 64-bit integer and floating point (other than the unsigned ones and the signed one to binary32), and a floating value to unsigned 32 bits, is a helper. */
#define MASK_NO_INT64 (MASK_SOFT | CONFIG_PPC32 | CONFIG_M68K_HARD)

/* Where an unsigned 32-bit integer to floating conversion is a helper: the m68k's FPU has no such instruction. */
#define MASK_UNSIGNED32 (MASK_SOFT | CONFIG_M68K_HARD)

/* Where a conversion between an unsigned 64-bit integer and floating point is a helper. */
#define MASK_UNSIGNED64 (MASK_SOFT | CONFIG_I386_HARD | CONFIG_PPC32 | CONFIG_PPC64 | CONFIG_M68K_HARD)

/*
 * One combination of a target and its features.
 *
 * The features are the target's defaults without the soft-float bit, with
 * it added when soft is set.
 */
struct config {
	const struct zc_target *target;
	const char *name;
	unsigned bit;
	int soft;
};

/*
 * One program for one operation: what it sets up, the instruction under
 * test, how its result is compared, and which combinations lower it.
 *
 * The program defines v3 and v4 in setup, the instruction defines v1, and
 * the tail compares v1 with expected.  A trap case has no expected value
 * and names the reason the program must end with.
 */
struct op_case {
	const char *label;
	const char *setup;
	const char *op;
	const char *result;
	const char *expected;
	const char *trap;
	const char *helper;
	unsigned lowered;
};

/*
 * The seven combinations: x86_64 as the case that never lowers, i386 with
 * and without soft float, ppc32 (no soft float), m68k with the FPU and soft,
 * and ppc64.
 */
static const struct config configs[7] = {
	{ &zc_target_x86_64, "x86_64", CONFIG_X86_64, 0 },
	{ &zc_target_i386, "i386", CONFIG_I386_HARD, 0 },
	{ &zc_target_i386, "i386-soft", CONFIG_I386_SOFT, 1 },
	{ &zc_target_ppc32, "ppc32", CONFIG_PPC32, 0 },
	{ &zc_target_m68k, "m68k", CONFIG_M68K_HARD, 0 },
	{ &zc_target_m68k, "m68k-soft", CONFIG_M68K_SOFT, 1 },
	{ &zc_target_ppc64, "ppc64", CONFIG_PPC64, 0 }
};

static void show_log(FILE *log);
static int prepare(const struct config *config, const char *text, int lower, struct ir_module *module, struct zc_diag *diag, FILE *log);
static int lowered_text(const struct config *config, const char *text, int lower, struct zc_buf *printed);
static int run_program(const struct config *config, const char *text, int lower, struct ir_interp_result *result);
static void build_program(char *text, const struct op_case *c);
static void check_case(const struct op_case *c);
static void join_lines(char *out, const char *const *lines);
static void check_shape(const struct config *config, const char *label, const char *const *input, const char *const *expected);
static void check_fcmp_cases(const char *type, const char *one, const char *two, const char *suffix);

/*
 * Copies what a diagnostic file holds to the test's output, so that a
 * program that does not read, verify or lower says why.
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
 * Reads and verifies a program on a combination, lowers it when asked, and
 * verifies it again: 1 when all of that worked, 0 after a shown failure.
 *
 * The module is initialized in every case and must be freed by the caller.
 */
static int
prepare(
	const struct config *config,
	const char *text,
	int lower,
	struct ir_module *module,
	struct zc_diag *diag,
	FILE *log)
{
	int status;

	/* Starts a module of the target with the combination's features. */
	ir_module_init(module, config->target, diag);
	module->features = config->target->default_features & ~ZC_FEAT_SOFT_FLOAT;
	if (config->soft)
		module->features |= ZC_FEAT_SOFT_FLOAT;

	/* Reads the program. */
	status = ir_parse(text, strlen(text), "test.ir", module);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(log);
		printf("  on %s, program did not read:\n%s\n", config->name, text);
		return 0;
	}

	/* Checks it against the IR rules. */
	status = ir_verify(module, diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(log);
		printf("  on %s, program did not verify:\n%s\n", config->name, text);
		return 0;
	}

	/* Without a lowering the program is as it was read. */
	if (!lower)
		return 1;

	/* Lowers it. */
	status = ir_lower_run(module);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(log);
		printf("  on %s, program did not lower:\n%s\n", config->name, text);
		return 0;
	}

	/* The lowered module must still satisfy every IR rule. */
	status = ir_verify(module, diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		show_log(log);
		printf("  on %s, lowered program did not verify:\n%s\n", config->name, text);
		return 0;
	}

	/* Succeeded: a verified module, lowered when asked. */
	return 1;
}

/*
 * Prints the program as read, or as lowered, into a NUL-terminated buffer
 * the caller frees: 1 when it was made.
 */
static int
lowered_text(
	const struct config *config,
	const char *text,
	int lower,
	struct zc_buf *printed)
{
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	int prepared;

	/* Reads (and lowers) the program, with its diagnostics in a file. */
	zc_buf_init(printed);
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_lower", log);
	prepared = prepare(config, text, lower, &module, &diag, log);

	/* Prints it, then a NUL that is not part of the length. */
	if (prepared) {
		ir_print(&module, printed);
		zc_buf_putc(printed, 0);
		printed->length--;
	}

	ir_module_free(&module);
	fclose(log);

	/* Reports whether the text was made. */
	return prepared;
}

/*
 * Runs the program in the interpreter, as read or lowered: 1 when it
 * started.
 */
static int
run_program(
	const struct config *config,
	const char *text,
	int lower,
	struct ir_interp_result *result)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_interp_options options;
	FILE *log;
	int prepared;
	int ran;

	/* Starts with an empty result that is safe to free whatever happens next. */
	memset(result, 0, sizeof(*result));
	zc_buf_init(&result->output);
	result->status = IR_INTERP_TRAP;

	/* Reads (and lowers) the program. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_lower", log);
	prepared = prepare(config, text, lower, &module, &diag, log);
	if (!prepared) {
		ir_module_free(&module);
		fclose(log);
		return 0;
	}

	/* Runs it with the default options. */
	ir_interp_options_init(&options);
	ran = ir_interp_run(&module, &options, result);
	CHECK_I64(ran, 0);
	ir_module_free(&module);
	fclose(log);

	/* Reports whether the run started. */
	if (ran != 0)
		return 0;

	return 1;
}

/*
 * Writes the program of a case: main sets up v3 and v4, runs the
 * instruction into v1 and compares v1 with the expected bits.  A floating
 * result is compared as the integer of the same size it is stored as.
 */
static void
build_program(
	char *text,
	const struct op_case *c)
{
	char tail[512];
	const char *integer;
	unsigned size;

	/* A trap case returns 0 if the instruction comes back. */
	tail[0] = '\0';
	if (c->expected == NULL) {
		sprintf(tail, "  ret 0\n");
	} else if (c->result[0] == 'i') {
		/* An integer result is compared where it is. */
		sprintf(tail, "  v2 = icmp.eq.%s v1, %s\n  ret v2\n", c->result, c->expected);
	} else {
		/* A floating result goes through memory to be read as bits. */
		integer = "i32";
		size = 4;
		if (strcmp(c->result, "f64") == 0) {
			integer = "i64";
			size = 8;
		}

		sprintf(tail, "  v90 = slotaddr s0\n  store.%s [v90+0], v1 align %u\n  v91 = load.%s [v90+0] align %u\n  v92 = icmp.eq.%s v91, %s\n  ret v92\n", c->result, size, integer, size, integer, c->expected);
	}

	sprintf(text, "func $main global () -> i32 {\n  slot s0 size 16 align 16 taken\nb0:\n%s%s%s}\n", c->setup, c->op, tail);
}

/*
 * Runs one case on every combination, before and after the lowering.
 *
 * Both runs must end as the case says (exit code 1, or a trap with the
 * reason).  The lowered text has the helper's call exactly when the
 * combination is in the case's mask and equals the original text when not.
 */
static void
check_case(
	const struct op_case *c)
{
	char text[TEXT_SIZE];
	struct zc_buf plain;
	struct zc_buf lowered;
	struct ir_interp_result before;
	struct ir_interp_result after;
	char call[64];
	unsigned long failures_before;
	size_t index;
	int started_before;
	int started_after;
	int made_plain;
	int made_lowered;
	int differs;
	int has_call;
	int expect_lowered;

	build_program(text, c);

	/* Runs the same program on each combination. */
	for (index = 0;
	     index < ZC_COUNTOF(configs);
	     index++) {
		failures_before = check_failures;

		/* The program without and with the lowering must end the same way. */
		started_before = run_program(&configs[index], text, 0, &before);
		started_after = run_program(&configs[index], text, 1, &after);
		if (started_before && started_after) {
			if (c->trap == NULL) {
				CHECK_I64(before.status, IR_INTERP_EXIT);
				CHECK_I64(before.exit_code, 1);
				CHECK_I64(after.status, IR_INTERP_EXIT);
				CHECK_I64(after.exit_code, 1);
			} else {
				CHECK_I64(before.status, IR_INTERP_TRAP);
				CHECK(strstr(before.message, c->trap) != NULL);
				CHECK_I64(after.status, IR_INTERP_TRAP);
				CHECK(strstr(after.message, c->trap) != NULL);
			}
		}

		ir_interp_result_free(&before);
		ir_interp_result_free(&after);

		/* The rewrite happens where the table says and nowhere else. */
		made_plain = lowered_text(&configs[index], text, 0, &plain);
		made_lowered = lowered_text(&configs[index], text, 1, &lowered);
		if (made_plain && made_lowered) {
			expect_lowered = (c->lowered & configs[index].bit) != 0;
			differs = strcmp((const char *)plain.data, (const char *)lowered.data) != 0;
			CHECK_I64(differs, expect_lowered);

			/* A helper that is expected shows as a call of its symbol. */
			if (c->helper != NULL) {
				sprintf(call, "$%s(", c->helper);
				has_call = strstr((const char *)lowered.data, call) != NULL;
				CHECK_I64(has_call, expect_lowered);
			}
		}

		zc_buf_free(&plain);
		zc_buf_free(&lowered);

		if (check_failures != failures_before)
			printf("  case: %s on %s\n", c->label, configs[index].name);
	}
}

/*
 * Joins the lines of a text (a list ending in NULL) into one string.  A text
 * is written as lines because a string literal of the language standard may
 * not be longer than 509 characters.
 */
static void
join_lines(
	char *out,
	const char *const *lines)
{
	size_t index;

	/* Appends the lines in order. */
	out[0] = '\0';
	for (index = 0;
	     lines[index] != NULL;
	     index++)
		strcat(out, lines[index]);
}

/*
 * Lowers a function on a combination and compares the printed module with
 * the expected text, which was written by hand.
 */
static void
check_shape(
	const struct config *config,
	const char *label,
	const char *const *input,
	const char *const *expected)
{
	char input_text[TEXT_SIZE];
	char expected_text[TEXT_SIZE];
	struct zc_buf lowered;
	int made;

	/* Joins the lines of both texts. */
	join_lines(input_text, input);
	join_lines(expected_text, expected);

	/* Lowers the input and prints it. */
	made = lowered_text(config, input_text, 1, &lowered);
	if (!made) {
		zc_buf_free(&lowered);
		return;
	}

	CHECK_STR((const char *)lowered.data, expected_text);
	if (strcmp((const char *)lowered.data, expected_text) != 0)
		printf("  shape: %s on %s\n", label, config->name);

	zc_buf_free(&lowered);
}

/*
 * Checks the comparison of one format for every condition and the pairs
 * (1, 2), (2, 2), (2, 1), (NaN, 1) and (1, NaN).  Ordered pairs give the
 * usual truth values; a NaN makes every condition false except "not equal".
 */
static void
check_fcmp_cases(
	const char *type,
	const char *one,
	const char *two,
	const char *suffix)
{
	static const char *const conditions[6] = { "feq", "fne", "flt", "fle", "fgt", "fge" };
	static const char *const prefixes[6] = { "__eq", "__ne", "__lt", "__le", "__gt", "__ge" };

	/* The truth of each condition for the five pairs. */
	static const char *const truth[6][5] = {
		{ "0", "1", "0", "0", "0" },
		{ "1", "0", "1", "1", "1" },
		{ "1", "0", "0", "0", "0" },
		{ "1", "1", "0", "0", "0" },
		{ "0", "0", "1", "0", "0" },
		{ "0", "1", "1", "0", "0" }
	};
	char setup[256];
	char op[128];
	char label[96];
	char helper[16];
	struct op_case c;
	size_t pair;
	size_t condition;

	/* Every condition against every pair. */
	for (condition = 0;
	     condition < 6;
	     condition++) {
		for (pair = 0;
		     pair < 5;
		     pair++) {
			/* The pair's operands: constants, with a NaN made by dividing zero by zero in the last two. */
			sprintf(setup, "  v10 = const.%s 0x0\n", type);
			if (pair == 0)
				sprintf(setup + strlen(setup), "  v3 = const.%s %s\n  v4 = const.%s %s\n", type, one, type, two);
			else if (pair == 1)
				sprintf(setup + strlen(setup), "  v3 = const.%s %s\n  v4 = const.%s %s\n", type, two, type, two);
			else if (pair == 2)
				sprintf(setup + strlen(setup), "  v3 = const.%s %s\n  v4 = const.%s %s\n", type, two, type, one);
			else if (pair == 3)
				sprintf(setup + strlen(setup), "  v3 = fdiv.%s v10, v10\n  v4 = const.%s %s\n", type, type, one);
			else
				sprintf(setup + strlen(setup), "  v3 = const.%s %s\n  v4 = fdiv.%s v10, v10\n", type, one, type);

			sprintf(op, "  v1 = fcmp.%s.%s v3, v4\n", conditions[condition], type);
			sprintf(label, "fcmp.%s.%s pair %lu", conditions[condition], type, (unsigned long)pair);
			sprintf(helper, "%s%s", prefixes[condition], suffix);

			c.label = label;
			c.setup = setup;
			c.op = op;
			c.result = "i32";
			c.expected = truth[condition][pair];
			c.trap = NULL;
			c.helper = helper;
			c.lowered = MASK_SOFT;
			check_case(&c);
		}
	}
}

/*
 * The 64-bit integer operations: division, remainder, multiplication and
 * shifts by a count in a register become helper calls on the 32-bit
 * targets, whatever the features; a shift by a constant and everything on
 * x86_64 and ppc64 stay instructions.
 */
static void
test_lower_int64(void)
{
	static const struct op_case cases[] = {
		/* -7 / 2 truncates toward zero to -3. */
		{ "sdiv", "  v3 = const.i64 0xfffffffffffffff9\n  v4 = const.i64 2\n", "  v1 = sdiv.i64 v3, v4\n", "i64", "0xfffffffffffffffd", NULL, "__divdi3", MASK_INT64 },

		/* (2^64 - 1) / 16 = 0x0fffffffffffffff. */
		{ "udiv", "  v3 = const.i64 0xffffffffffffffff\n  v4 = const.i64 16\n", "  v1 = udiv.i64 v3, v4\n", "i64", "0x0fffffffffffffff", NULL, "__udivdi3", MASK_INT64 },

		/* The signed remainder has the sign of the dividend: -7 % 2 = -1. */
		{ "srem", "  v3 = const.i64 0xfffffffffffffff9\n  v4 = const.i64 2\n", "  v1 = srem.i64 v3, v4\n", "i64", "0xffffffffffffffff", NULL, "__moddi3", MASK_INT64 },

		/* (2^64 - 1) mod 10 = 18446744073709551615 mod 10 = 5. */
		{ "urem", "  v3 = const.i64 0xffffffffffffffff\n  v4 = const.i64 10\n", "  v1 = urem.i64 v3, v4\n", "i64", "5", NULL, "__umoddi3", MASK_INT64 },

		/* (2^32 + 1)^2 = 2^64 + 2^33 + 1, which wraps to 0x0000000200000001. */
		{ "mul", "  v3 = const.i64 0x0000000100000001\n  v4 = const.i64 0x0000000100000001\n", "  v1 = mul.i64 v3, v4\n", "i64", "0x0000000200000001", NULL, "__muldi3", MASK_INT64 },

		/* An immediate operand goes to the call as it is: 100 / 7 = 14. */
		{ "sdiv by an immediate", "  v3 = const.i64 100\n", "  v1 = sdiv.i64 v3, 7\n", "i64", "14", NULL, "__divdi3", MASK_INT64 },

		/* The low 28 bits of the value shifted by 36: 0x9abcdef << 36. */
		{ "shl by a register", "  v3 = const.i64 0x0123456789abcdef\n  v4 = const.i64 36\n", "  v1 = shl.i64 v3, v4\n", "i64", "0x9abcdef000000000", NULL, "__ashldi3", MASK_INT64 },

		/* 0xfedcba9876543210 >> 36 = 0xfedcba9. */
		{ "lshr by a register", "  v3 = const.i64 0xfedcba9876543210\n  v4 = const.i64 36\n", "  v1 = lshr.i64 v3, v4\n", "i64", "0x000000000fedcba9", NULL, "__lshrdi3", MASK_INT64 },

		/* The same value shifted with the sign: the top 36 bits are ones. */
		{ "ashr by a register", "  v3 = const.i64 0xfedcba9876543210\n  v4 = const.i64 36\n", "  v1 = ashr.i64 v3, v4\n", "i64", "0xffffffffffedcba9", NULL, "__ashrdi3", MASK_INT64 },

		/* A shift by a constant is done in registers: nothing is lowered. */
		{ "shl by a constant", "  v3 = const.i64 0x0123456789abcdef\n", "  v1 = shl.i64 v3, 36\n", "i64", "0x9abcdef000000000", NULL, "__ashldi3", 0 },
		{ "ashr by a constant", "  v3 = const.i64 0xfedcba9876543210\n", "  v1 = ashr.i64 v3, 36\n", "i64", "0xffffffffffedcba9", NULL, "__ashrdi3", 0 },

		/* 32-bit operations are never lowered. */
		{ "mul i32", "  v3 = const.i32 7\n  v4 = const.i32 6\n", "  v1 = mul.i32 v3, v4\n", "i32", "42", NULL, "__muldi3", 0 },

		/* The traps of the instructions are the traps of the helpers. */
		{ "sdiv by zero", "  v3 = const.i64 5\n  v4 = const.i64 0\n", "  v1 = sdiv.i64 v3, v4\n", "i64", NULL, "division by zero", "__divdi3", MASK_INT64 },
		{ "urem by zero", "  v3 = const.i64 5\n  v4 = const.i64 0\n", "  v1 = urem.i64 v3, v4\n", "i64", NULL, "division by zero", "__umoddi3", MASK_INT64 },
		{ "minimum sdiv -1", "  v3 = const.i64 0x8000000000000000\n  v4 = const.i64 0xffffffffffffffff\n", "  v1 = sdiv.i64 v3, v4\n", "i64", NULL, "division overflow", "__divdi3", MASK_INT64 },
		{ "shl by 64", "  v3 = const.i64 1\n  v4 = const.i64 64\n", "  v1 = shl.i64 v3, v4\n", "i64", NULL, "shift count out of range", "__ashldi3", MASK_INT64 }
	};
	size_t index;

	/* Runs each case on every combination, before and after. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++)
		check_case(&cases[index]);
}

/*
 * Floating arithmetic and format changes become helper calls only when the
 * module has soft float; a hard-float module keeps its instructions.
 */
static void
test_lower_float_soft(void)
{
	static const struct op_case cases[] = {
		/* binary32: 1.0 + 2.0 = 3.0, 3.0 - 0.5 = 2.5, 1.5 * 2.0 = 3.0, 1.0 / 4.0 = 0.25. */
		{ "fadd f32", "  v3 = const.f32 0x3f800000\n  v4 = const.f32 0x40000000\n", "  v1 = fadd.f32 v3, v4\n", "f32", "0x40400000", NULL, "__addsf3", MASK_SOFT },
		{ "fsub f32", "  v3 = const.f32 0x40400000\n  v4 = const.f32 0x3f000000\n", "  v1 = fsub.f32 v3, v4\n", "f32", "0x40200000", NULL, "__subsf3", MASK_SOFT },
		{ "fmul f32", "  v3 = const.f32 0x3fc00000\n  v4 = const.f32 0x40000000\n", "  v1 = fmul.f32 v3, v4\n", "f32", "0x40400000", NULL, "__mulsf3", MASK_SOFT },
		{ "fdiv f32", "  v3 = const.f32 0x3f800000\n  v4 = const.f32 0x40800000\n", "  v1 = fdiv.f32 v3, v4\n", "f32", "0x3e800000", NULL, "__divsf3", MASK_SOFT },

		/* binary64: 1.5 + 2.25 = 3.75, 3.75 - 1.5 = 2.25, 1.5 * 2.25 = 3.375, 3.375 / 1.5 = 2.25. */
		{ "fadd f64", "  v3 = const.f64 0x3ff8000000000000\n  v4 = const.f64 0x4002000000000000\n", "  v1 = fadd.f64 v3, v4\n", "f64", "0x400e000000000000", NULL, "__adddf3", MASK_SOFT },
		{ "fsub f64", "  v3 = const.f64 0x400e000000000000\n  v4 = const.f64 0x3ff8000000000000\n", "  v1 = fsub.f64 v3, v4\n", "f64", "0x4002000000000000", NULL, "__subdf3", MASK_SOFT },
		{ "fmul f64", "  v3 = const.f64 0x3ff8000000000000\n  v4 = const.f64 0x4002000000000000\n", "  v1 = fmul.f64 v3, v4\n", "f64", "0x400b000000000000", NULL, "__muldf3", MASK_SOFT },
		{ "fdiv f64", "  v3 = const.f64 0x400b000000000000\n  v4 = const.f64 0x3ff8000000000000\n", "  v1 = fdiv.f64 v3, v4\n", "f64", "0x4002000000000000", NULL, "__divdf3", MASK_SOFT },

		/* 1.5 as binary32 widens to the binary64 0x3ff8..., 2.25 narrows to binary32 0x40100000. */
		{ "fpext", "  v3 = const.f32 0x3fc00000\n", "  v1 = fpext.f64.f32 v3\n", "f64", "0x3ff8000000000000", NULL, "__extendsfdf2", MASK_SOFT },
		{ "fptrunc", "  v3 = const.f64 0x4002000000000000\n", "  v1 = fptrunc.f32.f64 v3\n", "f32", "0x40100000", NULL, "__truncdfsf2", MASK_SOFT },

		/* Negation stays an instruction even in soft float (it flips the sign bit): -1.5. */
		{ "fneg f64", "  v3 = const.f64 0x3ff8000000000000\n", "  v1 = fneg.f64 v3\n", "f64", "0xbff8000000000000", NULL, "__subdf3", 0 }
	};
	size_t index;

	/* Runs each case on every combination, before and after. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++)
		check_case(&cases[index]);

	/* Every condition on both formats, on ordered and unordered pairs. */
	check_fcmp_cases("f32", "0x3f800000", "0x40000000", "sf2");
	check_fcmp_cases("f64", "0x3ff0000000000000", "0x4000000000000000", "df2");
}

/*
 * Conversions between integers and floating point: the 32-bit integer ones
 * only in soft float (and unsigned 32-bit on the m68k, which has no
 * instruction for it), the 64-bit ones where the target lacks the
 * instruction.
 */
static void
test_lower_convert(void)
{
	static const struct op_case cases[] = {
		/* A signed 32-bit integer: -5 is -5.0, which is 0xc014... in binary64 and 0xc0a00000 in binary32. */
		{ "sitofp f64 i32", "  v3 = const.i32 0xfffffffb\n", "  v1 = sitofp.f64.i32 v3\n", "f64", "0xc014000000000000", NULL, "__floatsidf", MASK_SOFT },
		{ "sitofp f32 i32", "  v3 = const.i32 0xfffffffb\n", "  v1 = sitofp.f32.i32 v3\n", "f32", "0xc0a00000", NULL, "__floatsisf", MASK_SOFT },

		/* A signed 64-bit integer: 2^40 is 0x4270... in binary64 and 0x53800000 in binary32. */
		{ "sitofp f32 i64", "  v3 = const.i64 0x0000010000000000\n", "  v1 = sitofp.f32.i64 v3\n", "f32", "0x53800000", NULL, "__floatdisf", MASK_SIGNED64_TO_F32 },
		{ "sitofp f64 i64", "  v3 = const.i64 0x0000010000000000\n", "  v1 = sitofp.f64.i64 v3\n", "f64", "0x4270000000000000", NULL, "__floatdidf", MASK_NO_INT64 },

		/* An unsigned 32-bit integer: 2^32 - 1 is 0x41efffffffe00000 in binary64 and rounds to 2^32 = 0x4f800000 in binary32. */
		{ "uitofp f64 i32", "  v3 = const.i32 0xffffffff\n", "  v1 = uitofp.f64.i32 v3\n", "f64", "0x41efffffffe00000", NULL, "__floatunsidf", MASK_UNSIGNED32 },
		{ "uitofp f32 i32", "  v3 = const.i32 0xffffffff\n", "  v1 = uitofp.f32.i32 v3\n", "f32", "0x4f800000", NULL, "__floatunsisf", MASK_UNSIGNED32 },

		/* An unsigned 64-bit integer: 2^63 is 0x43e0... in binary64 and 0x5f000000 in binary32. */
		{ "uitofp f64 i64", "  v3 = const.i64 0x8000000000000000\n", "  v1 = uitofp.f64.i64 v3\n", "f64", "0x43e0000000000000", NULL, "__floatundidf", MASK_UNSIGNED64 },
		{ "uitofp f32 i64", "  v3 = const.i64 0x8000000000000000\n", "  v1 = uitofp.f32.i64 v3\n", "f32", "0x5f000000", NULL, "__floatundisf", MASK_UNSIGNED64 },

		/* Floating to signed 32 bits truncates toward zero: -2.5 is -2. */
		{ "fptosi i32 f64", "  v3 = const.f64 0xc004000000000000\n", "  v1 = fptosi.i32.f64 v3\n", "i32", "0xfffffffe", NULL, "__fixdfsi", MASK_SOFT },
		{ "fptosi i32 f32", "  v3 = const.f32 0xc0200000\n", "  v1 = fptosi.i32.f32 v3\n", "i32", "0xfffffffe", NULL, "__fixsfsi", MASK_SOFT },

		/* Floating to signed 64 bits: 2.5 is 2, -2^40 is 0xffffff0000000000. */
		{ "fptosi i64 f32", "  v3 = const.f32 0x40200000\n", "  v1 = fptosi.i64.f32 v3\n", "i64", "2", NULL, "__fixsfdi", MASK_NO_INT64 },
		{ "fptosi i64 f64", "  v3 = const.f64 0xc270000000000000\n", "  v1 = fptosi.i64.f64 v3\n", "i64", "0xffffff0000000000", NULL, "__fixdfdi", MASK_NO_INT64 },

		/* Floating to unsigned 32 bits: 4294967295.0 is 0xffffffff, 3.5 is 3. */
		{ "fptoui i32 f64", "  v3 = const.f64 0x41efffffffe00000\n", "  v1 = fptoui.i32.f64 v3\n", "i32", "0xffffffff", NULL, "__fixunsdfsi", MASK_NO_INT64 },
		{ "fptoui i32 f32", "  v3 = const.f32 0x40600000\n", "  v1 = fptoui.i32.f32 v3\n", "i32", "3", NULL, "__fixunssfsi", MASK_NO_INT64 },

		/* Floating to unsigned 64 bits: 2^40 is 0x10000000000, 2^63 is 0x8000000000000000. */
		{ "fptoui i64 f32", "  v3 = const.f32 0x53800000\n", "  v1 = fptoui.i64.f32 v3\n", "i64", "0x0000010000000000", NULL, "__fixunssfdi", MASK_UNSIGNED64 },
		{ "fptoui i64 f64", "  v3 = const.f64 0x43e0000000000000\n", "  v1 = fptoui.i64.f64 v3\n", "i64", "0x8000000000000000", NULL, "__fixunsdfdi", MASK_UNSIGNED64 },

		/* An 8- or 16-bit integer goes through the 32-bit helper: sign extension of 0xfd is -3, of 0xfffe is -2; zero extension of 0xfffe is 65534. */
		{ "sitofp f32 i8", "  v3 = const.i8 0xfd\n", "  v1 = sitofp.f32.i8 v3\n", "f32", "0xc0400000", NULL, "__floatsisf", MASK_SOFT },
		{ "sitofp f64 i16", "  v3 = const.i16 0xfffe\n", "  v1 = sitofp.f64.i16 v3\n", "f64", "0xc000000000000000", NULL, "__floatsidf", MASK_SOFT },
		{ "uitofp f64 i16", "  v3 = const.i16 0xfffe\n", "  v1 = uitofp.f64.i16 v3\n", "f64", "0x40efffc000000000", NULL, "__floatunsidf", MASK_UNSIGNED32 },

		/* The result narrower than 32 bits is cut from the 32-bit one: -100.5 is -100 = 0x9c, 40000.0 is 0x9c40. */
		{ "fptosi i8 f64", "  v3 = const.f64 0xc059200000000000\n", "  v1 = fptosi.i8.f64 v3\n", "i8", "0x9c", NULL, "__fixdfsi", MASK_SOFT },
		{ "fptoui i16 f32", "  v3 = const.f32 0x471c4000\n", "  v1 = fptoui.i16.f32 v3\n", "i16", "0x9c40", NULL, "__fixunssfsi", MASK_NO_INT64 },

		/* A value that does not fit the integer traps in the instruction and in the helper: 2^40 and NaN to 32 bits. */
		{ "fptosi i32 out of range", "  v3 = const.f64 0x4270000000000000\n", "  v1 = fptosi.i32.f64 v3\n", "i32", NULL, "float to integer out of range", "__fixdfsi", MASK_SOFT },
		{ "fptosi i32 of NaN", "  v4 = const.f64 0x0\n  v3 = fdiv.f64 v4, v4\n", "  v1 = fptosi.i32.f64 v3\n", "i32", NULL, "float to integer out of range", "__fixdfsi", MASK_SOFT }
	};
	size_t index;

	/* Runs each case on every combination, before and after. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++)
		check_case(&cases[index]);
}

/*
 * A loop of 64-bit integer operations and a loop with floating point, each
 * ending in a comparison with a value worked out outside the interpreter:
 * the lowered and the original program must both agree with it.
 */
static void
test_lower_loops(void)
{
	static const uint64_t multiplier_high = 0x5851f42dUL;
	static const uint64_t multiplier_low = 0x4c957f2dUL;
	static const uint64_t increment_high = 0x14057b7eUL;
	static const uint64_t increment_low = 0xf767814fUL;
	static const char *const loop_text[] = {
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = const.i64 1\n",
		"  v2 = const.i32 0\n",
		"  v3 = const.i64 0x5851f42d4c957f2d\n",
		"  v4 = const.i64 0x14057b7ef767814f\n",
		"  v5 = const.i64 0\n",
		"  v6 = const.i64 33\n",
		"  v7 = const.i64 1000003\n",
		"  v8 = const.i64 97\n",
		"  br b1\n",
		"b1:\n",
		"  v9 = icmp.slt.i32 v2, 20\n",
		"  cbr v9, b2, b3\n",
		"b2:\n",
		"  v1 = mul.i64 v1, v3\n",
		"  v1 = add.i64 v1, v4\n",
		"  v10 = lshr.i64 v1, v6\n",
		"  v11 = urem.i64 v10, v7\n",
		"  v12 = udiv.i64 v1, v8\n",
		"  v13 = sdiv.i64 v1, v8\n",
		"  v14 = srem.i64 v1, v7\n",
		"  v15 = ashr.i64 v1, v6\n",
		"  v16 = shl.i64 v11, v6\n",
		"  v17 = mul.i64 v11, v12\n",
		"  v5 = add.i64 v5, v11\n",
		"  v5 = xor.i64 v5, v12\n",
		"  v5 = add.i64 v5, v13\n",
		"  v5 = xor.i64 v5, v14\n",
		"  v5 = add.i64 v5, v15\n",
		"  v5 = xor.i64 v5, v16\n",
		"  v5 = add.i64 v5, v17\n",
		"  v2 = add.i32 v2, 1\n",
		"  br b1\n",
		"b3:\n",
		"  v18 = icmp.eq.i64 v5, %s\n",
		"  ret v18\n",
		"}\n",
		NULL
	};
	static const char *const float_program[] = {
		"func $main global () -> i32 {\n",
		"b0:\n",
		"  v1 = const.i32 0\n",
		"  v2 = const.f64 0x0\n",
		"  v3 = const.f64 0x3fe0000000000000\n",
		"  v4 = const.f64 0x4014000000000000\n",
		"  br b1\n",
		"b1:\n",
		"  v6 = fcmp.flt.f64 v2, v4\n",
		"  cbr v6, b2, b3\n",
		"b2:\n",
		"  v1 = add.i32 v1, 1\n",
		"  v7 = sitofp.f64.i32 v1\n",
		"  v8 = fmul.f64 v7, v3\n",
		"  v2 = fadd.f64 v2, v8\n",
		"  br b1\n",
		"b3:\n",
		"  v9 = icmp.eq.i32 v1, 4\n",
		"  ret v9\n",
		"}\n",
		NULL
	};
	char text[TEXT_SIZE];
	char format[TEXT_SIZE];
	char float_text_joined[TEXT_SIZE];
	char expected[32];
	uint64_t x;
	uint64_t acc;
	uint64_t multiplier;
	uint64_t increment;
	uint64_t t_lshr;
	uint64_t t_urem;
	uint64_t t_udiv;
	uint64_t t_sdiv;
	uint64_t t_srem;
	uint64_t t_ashr;
	uint64_t t_shl;
	uint64_t t_mul;
	unsigned iteration;
	size_t index;
	struct ir_interp_result before;
	struct ir_interp_result after;
	int started_before;
	int started_after;

	/* The reference: the same 20 iterations in plain unsigned arithmetic. */
	multiplier = (multiplier_high << 32) | multiplier_low;
	increment = (increment_high << 32) | increment_low;
	x = 1;
	acc = 0;
	for (iteration = 0;
	     iteration < 20;
	     iteration++) {
		x = x * multiplier + increment;
		t_lshr = x >> 33;
		t_urem = t_lshr % 1000003UL;
		t_udiv = x / 97UL;

		/* The signed quotient and remainder, by magnitude and sign (C89 leaves the sign of / and % with a negative operand open). */
		if ((x >> 63) != 0) {
			t_sdiv = 0 - ((0 - x) / 97UL);
			t_srem = 0 - ((0 - x) % 1000003UL);
			t_ashr = ~((~x) >> 33);
		} else {
			t_sdiv = x / 97UL;
			t_srem = x % 1000003UL;
			t_ashr = x >> 33;
		}

		t_shl = t_urem << 33;
		t_mul = t_urem * t_udiv;
		acc = acc + t_urem;
		acc = acc ^ t_udiv;
		acc = acc + t_sdiv;
		acc = acc ^ t_srem;
		acc = acc + t_ashr;
		acc = acc ^ t_shl;
		acc = acc + t_mul;
	}

	/* The integer loop, before and after the lowering, on every combination. */
	sprintf(expected, "0x%08lx%08lx", (unsigned long)(acc >> 32), (unsigned long)(acc & 0xffffffffUL));
	join_lines(format, loop_text);
	sprintf(text, format, expected);
	for (index = 0;
	     index < ZC_COUNTOF(configs);
	     index++) {
		started_before = run_program(&configs[index], text, 0, &before);
		started_after = run_program(&configs[index], text, 1, &after);
		if (started_before && started_after) {
			CHECK_I64(before.status, IR_INTERP_EXIT);
			CHECK_I64(before.exit_code, 1);
			CHECK_I64(after.status, IR_INTERP_EXIT);
			CHECK_I64(after.exit_code, 1);
		}

		ir_interp_result_free(&before);
		ir_interp_result_free(&after);
	}

	join_lines(float_text_joined, float_program);

	/*
	 * The floating loop: 0.5, 1.5, 3.0 and 5.0 are the sums after one to
	 * four iterations, and the loop stops when the sum reaches 5.0, so the
	 * counter is 4.  The helper of the comparison runs in every iteration
	 * of the soft-float programs.
	 */
	for (index = 0;
	     index < ZC_COUNTOF(configs);
	     index++) {
		started_before = run_program(&configs[index], float_text_joined, 0, &before);
		started_after = run_program(&configs[index], float_text_joined, 1, &after);
		if (started_before && started_after) {
			CHECK_I64(before.status, IR_INTERP_EXIT);
			CHECK_I64(before.exit_code, 1);
			CHECK_I64(after.status, IR_INTERP_EXIT);
			CHECK_I64(after.exit_code, 1);
		}

		ir_interp_result_free(&before);
		ir_interp_result_free(&after);
	}
}

/*
 * The printed text of a lowered function, on the shapes the design lists.
 */
static void
test_lower_shapes(void)
{
	static const char *const soft_input[] = {
		"func $f global (f64 v1, f64 v2, f32 v3, f32 v4) -> f64 {\n",
		"b0:\n",
		"  v5 = fadd.f64 v1, v2\n",
		"  v6 = fadd.f32 v3, v4\n",
		"  v7 = fmul.f32 v3, v4\n",
		"  v8 = fneg.f64 v5\n",
		"  ret v8\n",
		"}\n",
		NULL
	};
	static const char *const soft_expected[] = {
		"func $f global (f64 v1, f64 v2, f32 v3, f32 v4) -> f64 {\n",
		"b0:\n",
		"  v5 = call.f64 $__adddf3(f64 v1, f64 v2)\n",
		"  v6 = call.f32 $__addsf3(f32 v3, f32 v4)\n",
		"  v7 = call.f32 $__mulsf3(f32 v3, f32 v4)\n",
		"  v8 = fneg.f64 v5\n",
		"  ret v8\n",
		"}\n",
		NULL
	};
	static const char *const compare_input[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {\n",
		"b0:\n",
		"  v3 = fcmp.feq.f64 v1, v2\n",
		"  v4 = fcmp.fne.f64 v1, v2\n",
		"  v5 = fcmp.flt.f64 v1, v2\n",
		"  v6 = fcmp.fle.f64 v1, v2\n",
		"  v7 = fcmp.fgt.f64 v1, v2\n",
		"  v8 = fcmp.fge.f64 v1, v2\n",
		"  ret v3\n",
		"}\n",
		NULL
	};
	static const char *const compare_expected[] = {
		"func $f global (f64 v1, f64 v2) -> i32 {\n",
		"b0:\n",
		"  v9 = call.i32 $__eqdf2(f64 v1, f64 v2)\n",
		"  v3 = icmp.eq.i32 v9, 0\n",
		"  v10 = call.i32 $__nedf2(f64 v1, f64 v2)\n",
		"  v4 = icmp.ne.i32 v10, 0\n",
		"  v11 = call.i32 $__ltdf2(f64 v1, f64 v2)\n",
		"  v5 = icmp.slt.i32 v11, 0\n",
		"  v12 = call.i32 $__ledf2(f64 v1, f64 v2)\n",
		"  v6 = icmp.sle.i32 v12, 0\n",
		"  v13 = call.i32 $__gtdf2(f64 v1, f64 v2)\n",
		"  v7 = icmp.sgt.i32 v13, 0\n",
		"  v14 = call.i32 $__gedf2(f64 v1, f64 v2)\n",
		"  v8 = icmp.sge.i32 v14, 0\n",
		"  ret v3\n",
		"}\n",
		NULL
	};
	static const char *const div_input[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> i64 {\n",
		"b0:\n",
		"  v4 = sdiv.i64 v1, v2\n",
		"  v5 = udiv.i64 v4, v2\n",
		"  v6 = srem.i64 v5, 10\n",
		"  v7 = urem.i64 v6, v2\n",
		"  v8 = mul.i64 v7, v1\n",
		"  v9 = add.i64 v8, v1\n",
		"  v10 = sdiv.i32 v3, v3\n",
		"  ret v9\n",
		"}\n",
		NULL
	};
	static const char *const div_expected[] = {
		"func $f global (i64 v1, i64 v2, i32 v3) -> i64 {\n",
		"b0:\n",
		"  v4 = call.i64 $__divdi3(i64 v1, i64 v2)\n",
		"  v5 = call.i64 $__udivdi3(i64 v4, i64 v2)\n",
		"  v6 = call.i64 $__moddi3(i64 v5, i64 10)\n",
		"  v7 = call.i64 $__umoddi3(i64 v6, i64 v2)\n",
		"  v8 = call.i64 $__muldi3(i64 v7, i64 v1)\n",
		"  v9 = add.i64 v8, v1\n",
		"  v10 = sdiv.i32 v3, v3\n",
		"  ret v9\n",
		"}\n",
		NULL
	};
	static const char *const shift_input[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {\n",
		"b0:\n",
		"  v3 = shl.i64 v1, v2\n",
		"  v4 = lshr.i64 v3, v2\n",
		"  v5 = ashr.i64 v4, v2\n",
		"  ret v5\n",
		"}\n",
		NULL
	};
	static const char *const shift_expected[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {\n",
		"b0:\n",
		"  v6 = trunc.i32.i64 v2\n",
		"  v3 = call.i64 $__ashldi3(i64 v1, i32 v6)\n",
		"  v7 = trunc.i32.i64 v2\n",
		"  v4 = call.i64 $__lshrdi3(i64 v3, i32 v7)\n",
		"  v8 = trunc.i32.i64 v2\n",
		"  v5 = call.i64 $__ashrdi3(i64 v4, i32 v8)\n",
		"  ret v5\n",
		"}\n",
		NULL
	};
	static const char *const constant_shift_input[] = {
		"func $f global (i64 v1, i32 v2) -> i64 {\n",
		"b0:\n",
		"  v3 = shl.i64 v1, 3\n",
		"  v4 = lshr.i64 v3, 63\n",
		"  v5 = ashr.i64 v4, 1\n",
		"  v6 = shl.i32 v2, v2\n",
		"  ret v5\n",
		"}\n",
		NULL
	};
	static const char *const narrow_input[] = {
		"func $f global (i16 v1, i8 v2, f64 v3, f32 v4) -> i32 {\n",
		"b0:\n",
		"  v5 = sitofp.f32.i16 v1\n",
		"  v6 = uitofp.f64.i8 v2\n",
		"  v7 = fptosi.i16.f64 v3\n",
		"  v8 = fptoui.i8.f32 v4\n",
		"  ret 0\n",
		"}\n",
		NULL
	};
	static const char *const narrow_expected[] = {
		"func $f global (i16 v1, i8 v2, f64 v3, f32 v4) -> i32 {\n",
		"b0:\n",
		"  v9 = sext.i32.i16 v1\n",
		"  v5 = call.f32 $__floatsisf(i32 v9)\n",
		"  v10 = zext.i32.i8 v2\n",
		"  v6 = call.f64 $__floatunsidf(i32 v10)\n",
		"  v11 = call.i32 $__fixdfsi(f64 v3)\n",
		"  v7 = trunc.i16.i32 v11\n",
		"  v12 = call.i32 $__fixunssfsi(f32 v4)\n",
		"  v8 = trunc.i8.i32 v12\n",
		"  ret 0\n",
		"}\n",
		NULL
	};

	/* Soft float on i386 and the m68k lowers the arithmetic and keeps the negation. */
	check_shape(&configs[2], "fadd_soft", soft_input, soft_expected);
	check_shape(&configs[5], "fadd_soft", soft_input, soft_expected);

	/* Hard float keeps every floating instruction. */
	check_shape(&configs[1], "fadd_hard", soft_input, soft_input);
	check_shape(&configs[3], "fadd_hard", soft_input, soft_input);
	check_shape(&configs[4], "fadd_hard", soft_input, soft_input);

	/* Each condition has its own helper and its own test of the returned int. */
	check_shape(&configs[2], "fcmp_each_cond", compare_input, compare_expected);
	check_shape(&configs[5], "fcmp_each_cond", compare_input, compare_expected);
	check_shape(&configs[1], "fcmp_hard", compare_input, compare_input);

	/* 64-bit division, remainder and multiplication on the 32-bit targets, with or without soft float. */
	check_shape(&configs[1], "div64", div_input, div_expected);
	check_shape(&configs[2], "div64", div_input, div_expected);
	check_shape(&configs[3], "div64", div_input, div_expected);
	check_shape(&configs[4], "div64", div_input, div_expected);
	check_shape(&configs[5], "div64", div_input, div_expected);
	check_shape(&configs[0], "div64 on x86_64", div_input, div_input);
	check_shape(&configs[6], "div64 on ppc64", div_input, div_input);

	/* Each shift by a register truncates its own copy of the count. */
	check_shape(&configs[1], "shift_var64", shift_input, shift_expected);
	check_shape(&configs[3], "shift_var64", shift_input, shift_expected);
	check_shape(&configs[4], "shift_var64", shift_input, shift_expected);
	check_shape(&configs[0], "shift_var64 on x86_64", shift_input, shift_input);

	/* A shift by a constant and a shift of 32 bits stay. */
	check_shape(&configs[1], "shift_const64_kept", constant_shift_input, constant_shift_input);
	check_shape(&configs[3], "shift_const64_kept", constant_shift_input, constant_shift_input);
	check_shape(&configs[5], "shift_const64_kept", constant_shift_input, constant_shift_input);

	/* A narrow conversion goes through the 32-bit helper on soft float, and stays on hard float. */
	check_shape(&configs[2], "narrow_to_float", narrow_input, narrow_expected);
	check_shape(&configs[5], "narrow_to_float", narrow_input, narrow_expected);
	check_shape(&configs[1], "narrow_hard", narrow_input, narrow_input);
}

/*
 * The 64-bit targets x86_64, arm64 and riscv64 have no rule: nothing is
 * rewritten, even with the soft-float feature set by force.
 */
static void
test_lower_nothing_on_64bit(void)
{
	static const char *const input[] = {
		"func $f global (i64 v1, i64 v2, f64 v3, f32 v4) -> i32 {\n",
		"b0:\n",
		"  v5 = sdiv.i64 v1, v2\n",
		"  v6 = shl.i64 v1, v2\n",
		"  v7 = fadd.f64 v3, v3\n",
		"  v8 = fcmp.flt.f64 v3, v7\n",
		"  v9 = fptoui.i64.f32 v4\n",
		"  v10 = sitofp.f32.i16 0\n",
		"  ret v8\n",
		"}\n",
		NULL
	};
	static const char *const ppc64_integer[] = {
		"func $f global (i64 v1, i64 v2) -> i64 {\n",
		"b0:\n",
		"  v3 = sdiv.i64 v1, v2\n",
		"  v4 = shl.i64 v3, v2\n",
		"  ret v4\n",
		"}\n",
		NULL
	};
	static const char *const ppc64_convert_input[] = {
		"func $f global (f32 v1, f64 v2, i64 v3) -> i32 {\n",
		"b0:\n",
		"  v4 = fptoui.i64.f32 v1\n",
		"  v5 = uitofp.f64.i64 v3\n",
		"  v6 = sitofp.f32.i64 v3\n",
		"  v7 = sitofp.f64.i64 v3\n",
		"  v8 = fptosi.i64.f64 v2\n",
		"  ret 0\n",
		"}\n",
		NULL
	};
	static const char *const ppc64_convert_expected[] = {
		"func $f global (f32 v1, f64 v2, i64 v3) -> i32 {\n",
		"b0:\n",
		"  v4 = call.i64 $__fixunssfdi(f32 v1)\n",
		"  v5 = call.f64 $__floatundidf(i64 v3)\n",
		"  v6 = call.f32 $__floatdisf(i64 v3)\n",
		"  v7 = sitofp.f64.i64 v3\n",
		"  v8 = fptosi.i64.f64 v2\n",
		"  ret 0\n",
		"}\n",
		NULL
	};
	static const struct zc_target *const targets[3] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	struct config forced;
	size_t index;
	size_t soft;

	/* Each target, with and without the soft-float bit. */
	for (index = 0;
	     index < ZC_COUNTOF(targets);
	     index++) {
		for (soft = 0;
		     soft < 2;
		     soft++) {
			forced.target = targets[index];
			forced.name = targets[index]->name;
			forced.bit = 0;
			forced.soft = (int)soft;
			check_shape(&forced, "nothing_on_x86_64", input, input);
		}
	}

	/* ppc64 does not lower 64-bit integer operations, and lowers the conversions its hardware lacks. */
	check_shape(&configs[6], "ppc64 keeps the integer operations", ppc64_integer, ppc64_integer);
	check_shape(&configs[6], "ppc64 helpers", ppc64_convert_input, ppc64_convert_expected);
}

/*
 * A rule whose helper the target does not list is a diagnostic, not a
 * crash: a copy of the i386 target without __divdi3 cannot lower a division.
 */
static void
test_lower_missing_helper(void)
{
	static const char *const runtime[] = { "memcpy", "memset", NULL };
	static const char *const missing_text = "func $f global (i64 v1, i64 v2) -> i64 {\nb0:\n  v3 = sdiv.i64 v1, v2\n  ret v3\n}\n";
	struct zc_target fake;
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	int status;
	unsigned long errors;

	/* The target is i386 with a table that lists no helper. */
	fake = zc_target_i386;
	fake.runtime_functions = runtime;
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_lower", log);
	ir_module_init(&module, &fake, &diag);
	status = ir_parse(missing_text, strlen(missing_text), "test.ir", &module);
	CHECK_I64(status, 0);

	/* The lowering fails with one error and the function keeps its instruction. */
	status = ir_lower_run(&module);
	errors = diag.error_count;
	CHECK_I64(status, -1);
	CHECK_U64(errors, 1);
	status = ir_verify(&module, &diag);
	CHECK_I64(status, 0);

	ir_module_free(&module);
	fclose(log);
}

/*
 * What a lowered call says about itself: a direct call of a prototyped
 * function with a fixed argument list, arguments with no extension, the
 * helper's result type, and the location of the instruction it replaced.
 */
static void
test_lower_call_description(void)
{
	static const char *const input[] = {
		"func $f global (i64 v1, i64 v2, f64 v3, f32 v4) -> i32 {\n",
		"b0:\n",
		"  v5 = sdiv.i64 v1, v2\n",
		"  v6 = shl.i64 v1, v2\n",
		"  v7 = fadd.f64 v3, v3\n",
		"  v8 = fcmp.flt.f64 v3, v7\n",
		"  v9 = fptosi.i8.f32 v4\n",
		"  v10 = sitofp.f32.i64 v1\n",
		"  ret v8\n",
		"}\n",
		NULL
	};
	char text[TEXT_SIZE];
	struct zc_diag diag;
	struct ir_module module;
	struct ir_symbol *symbol;
	struct ir_block *block;
	struct ir_inst *inst;
	struct ir_call *call;
	FILE *log;
	uint32_t index;
	unsigned arg_number;
	unsigned calls;
	int prepared;
	int status;

	/* Reads the function on i386 with soft float and gives every instruction a location. */
	join_lines(text, input);
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_lower", log);
	prepared = prepare(&configs[2], text, 0, &module, &diag, log);
	if (!prepared) {
		ir_module_free(&module);
		fclose(log);
		return;
	}

	symbol = ir_symbol_at(&module, ir_symbol_find(&module, "f"));
	block = ir_block_at(symbol->func, 0);
	for (index = 0;
	     index < ir_inst_count(block);
	     index++) {
		inst = ir_inst_at(block, index);
		inst->loc.file = "lower.ir";
		inst->loc.line = 7;
		inst->loc.column = 3;
	}

	/* Lowers it. */
	status = ir_lower_run(&module);
	CHECK_I64(status, 0);

	/* Every instruction, new or copied, carries the location of the original. */
	block = ir_block_at(symbol->func, 0);
	calls = 0;
	for (index = 0;
	     index < ir_inst_count(block);
	     index++) {
		inst = ir_inst_at(block, index);
		CHECK_U64(inst->loc.line, 7);
		CHECK_U64(inst->loc.column, 3);
		CHECK_STR(inst->loc.file, "lower.ir");
		if (inst->op != IR_CALL)
			continue;

		/* A call of a helper: direct, prototyped, fixed, with plain arguments, typed as its result. */
		calls++;
		call = inst->call;
		CHECK_I64(call->callee.kind, IR_OPD_GLOBAL);
		CHECK_I64(call->callee.u.global.offset, 0);
		CHECK_I64(call->variadic, 0);
		CHECK_I64(call->unprototyped, 0);
		CHECK_U64(call->fixed_count, call->arg_count);
		CHECK_I64(inst->type, call->ret_type);
		CHECK_I64(ir_vreg_type(symbol->func, inst->result), call->ret_type);
		for (arg_number = 0;
		     arg_number < call->arg_count;
		     arg_number++) {
			CHECK_I64(call->args[arg_number].ext, IR_EXT_NONE);
			CHECK(call->args[arg_number].agg == NULL);
		}
	}

	/* The divide, the shift, the addition, the comparison, the narrow conversion and the 64-bit conversion are six calls. */
	CHECK_U64(calls, 6);

	ir_module_free(&module);
	fclose(log);
}

/*
 * Runs the tests in the order they are written and prints the summary.
 */
int
main(void)
{
	int status;

	/* The shapes first, then the equivalence runs. */
	test_lower_shapes();
	test_lower_nothing_on_64bit();
	test_lower_missing_helper();
	test_lower_call_description();
	test_lower_int64();
	test_lower_float_soft();
	test_lower_convert();
	test_lower_loops();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_lower");

	/* Reports PASS or FAIL as the exit status. */
	return status;
}
