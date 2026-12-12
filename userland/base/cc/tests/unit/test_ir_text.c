/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the IR text form.
 *
 * The expected text of the printing test is written by hand from the
 * grammar of the text form; the sample files in tests/ir are written by hand
 * in the printer's own canonical form, so reading a file and printing it
 * again must give the file back byte for byte.  The error tests give the
 * reader broken text and check that it refuses it with exactly one
 * diagnostic of the expected kind; the fuzz test breaks bytes of valid text
 * and requires that the reader, the verifier and the printer always end
 * without touching memory outside their input (the sanitizers watch).
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"

/*
 * The sample files of tests/ir that carry the whole text form.
 */
static const char *const sample_files[] = {
	"arith.ir", "memory.ir", "calls.ir", "varargs.ir",
	"switch.ir", "data.ir", "floats.ir", "atomics.ir"
};

/*
 * Reads a sample file of tests/ir into contents; the directory is found
 * from the path of this source file.
 */
static int
read_sample(const char *name, struct zc_buf *contents)
{
	char *directory;
	char *relative;
	char *path;
	int error;

	/* The sample directory sits next to the directory of this source file. */
	directory = zc_path_dirname(__FILE__);
	relative = zc_path_join(directory, "../ir");
	path = zc_path_join(relative, name);
	error = zc_file_read(path, contents);
	if (error != 0)
		printf("cannot read %s\n", path);

	free(directory);
	free(relative);
	free(path);

	/* Reports whether the file was read. */
	return error;
}

/*
 * Prints a module into a new NUL-terminated buffer.
 */
static void
print_module(const struct ir_module *module, struct zc_buf *out)
{
	/* The text, then a NUL that is not part of the length. */
	zc_buf_init(out);
	ir_print(module, out);
	zc_buf_putc(out, 0);
	out->length--;
}

/* Checks print example. */
static void
test_print_example(void)
{
	static const char *const expected_lines[] = {
		"agg A0 size 16 align 8 leaves 0:i64 8:f64",
		"object $count size 4 align 4 global {",
		"  bytes 2a 00 00 00",
		"}",
		"object $msg size 6 align 1 local readonly string {",
		"  bytes 68 65 6c 6c 6f 00",
		"}",
		"object $table size 32 align 8 global {",
		"  bytes 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00",
		"  ptr $count+0",
		"  ptr $msg+2",
		"}",
		"declare func $printf",
		"func $main global (i32 v1, i64 v2) -> i32 {",
		"  slot s0 size 4 align 4 local \"i\"",
		"b0:",
		"  v3 = slotaddr s0",
		"  store.i32 [v3+0], 0 align 4",
		"  br b1",
		"b1:",
		"  v4 = load.i32 [v3+0] align 4",
		"  v5 = icmp.slt.i32 v4, 10",
		"  cbr v5, b2, b3",
		"b2:",
		"  v6 = add.i32 v4, 1",
		"  store.i32 [v3+0], v6 align 4",
		"  br b1",
		"b3:",
		"  v7 = globaladdr $msg",
		"  v8 = call.i32 $printf(i64 v7) fixed 1 variadic",
		"  call.void $take(blk A0 v7)",
		"  ret 0 @\"f.c\":12:5",
		"}",
		"declare func $take"
	};
	struct zc_diag diag;
	struct ir_module module;
	struct ir_module again;
	struct ir_func *func;
	struct ir_builder builder;
	struct ir_block *block[4];
	struct ir_data *data;
	struct ir_call *call;
	struct ir_agg_leaf leaves[2];
	const struct ir_agg *agg;
	struct ir_symbol *symbol;
	uint32_t count;
	uint32_t msg;
	uint32_t table;
	uint32_t printf_symbol;
	uint32_t main_symbol;
	uint32_t take;
	uint32_t slot;
	ir_vreg address;
	ir_vreg loaded;
	ir_vreg compared;
	ir_vreg sum;
	ir_vreg msg_address;
	struct zc_buf text;
	struct zc_buf second;
	struct zc_buf expected;
	unsigned line;

	zc_diag_init(&diag, "test_ir_text", stderr);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	/* The expected text is joined from its lines, since one C90 string literal is limited to 509 characters. */
	zc_buf_init(&expected);
	for (line = 0; line < ZC_COUNTOF(expected_lines); line++) {
		zc_buf_puts(&expected, expected_lines[line]);
		zc_buf_putc(&expected, '\n');
	}

	/* The symbols in the order of the printed text. */
	count = ir_symbol_get(&module, "count", IR_SYM_OBJECT);
	msg = ir_symbol_get(&module, "msg", IR_SYM_OBJECT);
	table = ir_symbol_get(&module, "table", IR_SYM_OBJECT);
	printf_symbol = ir_symbol_get(&module, "printf", IR_SYM_FUNCTION);
	main_symbol = ir_symbol_get(&module, "main", IR_SYM_FUNCTION);
	take = ir_symbol_get(&module, "take", IR_SYM_FUNCTION);

	/* $count: a global with the bytes of 42. */
	data = ir_data_new(&module, count, 4, 4);
	zc_buf_put_le(&data->bytes, 42, 4);

	/* $msg: an internal read-only string. */
	data = ir_data_new(&module, msg, 6, 1);
	zc_buf_append(&data->bytes, "hello", 6);
	symbol = ir_symbol_at(&module, msg);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 1;
	symbol->string_literal = 1;

	/* $table: sixteen zero bytes and two pointers. */
	data = ir_data_new(&module, table, 32, 8);
	zc_buf_zero(&data->bytes, 32);
	ir_data_add_reloc(&module, data, 16, count, 0);
	ir_data_add_reloc(&module, data, 24, msg, 2);

	/* The layout the call passes. */
	leaves[0].offset = 8;
	leaves[0].type = IR_F64;
	leaves[1].offset = 0;
	leaves[1].type = IR_I64;
	agg = ir_agg_new(&module, 16, 8, 2, leaves);

	/* $main: a loop that counts a local to ten, then prints. */
	func = ir_func_new(&module, main_symbol, IR_I32, NULL, 0);
	ir_param_add(func, IR_I32, NULL);
	ir_param_add(func, IR_I64, NULL);
	slot = ir_slot_new(func, 4, 4, "i");
	ir_slot_at(func, slot)->address_taken = 0;
	block[0] = ir_block_new(func);
	block[1] = ir_block_new(func);
	block[2] = ir_block_new(func);
	block[3] = ir_block_new(func);
	ir_builder_init(&builder, &module, func);

	ir_builder_set_block(&builder, block[0]);
	address = ir_emit_slotaddr(&builder, slot);
	ir_emit_store(&builder, IR_I32, ir_opd_vreg(address), 0, ir_opd_imm(0), 4, 0);
	ir_emit_br(&builder, block[1]);

	ir_builder_set_block(&builder, block[1]);
	loaded = ir_emit_load(&builder, IR_I32, ir_opd_vreg(address), 0, 4, 0);
	compared = ir_emit_compare(&builder, IR_ICMP, IR_SLT, IR_I32, ir_opd_vreg(loaded), ir_opd_imm(10));
	ir_emit_cbr(&builder, ir_opd_vreg(compared), block[2], block[3]);

	ir_builder_set_block(&builder, block[2]);
	sum = ir_emit_binary(&builder, IR_ADD, IR_I32, ir_opd_vreg(loaded), ir_opd_imm(1));
	ir_emit_store(&builder, IR_I32, ir_opd_vreg(address), 0, ir_opd_vreg(sum), 4, 0);
	ir_emit_br(&builder, block[1]);

	ir_builder_set_block(&builder, block[3]);
	msg_address = ir_emit_globaladdr(&builder, msg, 0);
	call = ir_call_new(&module, 1);
	call->callee = ir_opd_global(printf_symbol, 0);
	call->args[0].value = ir_opd_vreg(msg_address);
	call->args[0].type = IR_I64;
	call->variadic = 1;
	call->fixed_count = 1;
	call->ret_type = IR_I32;
	ir_emit_call(&builder, call);
	call = ir_call_new(&module, 1);
	call->callee = ir_opd_global(take, 0);
	call->args[0].value = ir_opd_vreg(msg_address);
	call->args[0].type = IR_BLK;
	call->args[0].agg = agg;
	call->ret_type = IR_VOID;
	ir_emit_call(&builder, call);
	builder.loc.file = "f.c";
	builder.loc.line = 12;
	builder.loc.column = 5;
	ir_emit_ret(&builder, ir_opd_imm(0));

	/* The printed text is the hand-written text, character for character. */
	CHECK_U64(ir_verify(&module, &diag), 0);
	print_module(&module, &text);
	CHECK_U64(text.length, expected.length);
	if (text.length == expected.length)
		CHECK_MEM(text.data, expected.data, text.length);

	/* Reading the expected text and printing it again gives the same text. */
	ir_module_init(&again, &zc_target_x86_64, &diag);
	CHECK_I64(ir_parse((const char *)expected.data, expected.length, "example.ir", &again), 0);
	print_module(&again, &second);
	CHECK_U64(second.length, text.length);
	if (second.length == text.length)
		CHECK_MEM(second.data, text.data, text.length);

	/* A single function prints its layouts first and then itself. */
	zc_buf_free(&second);
	zc_buf_init(&second);
	ir_print_func(&module, func, &second);
	CHECK(second.length > 0);
	CHECK_U64(second.data[0], 'a');

	zc_buf_free(&second);
	zc_buf_free(&text);
	zc_buf_free(&expected);
	ir_module_free(&again);
	ir_module_free(&module);
}

/*
 * Reads text into a fresh module on target, prints it and returns the
 * printed text; the module is freed before returning.
 */
static int
read_and_print(const struct zc_target *target, const char *text, size_t length, struct zc_buf *printed)
{
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	char message[1024];
	size_t size;
	int status;
	int verified;

	/* The messages go to a file so that an expected verification failure does not clutter the output. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, target, &diag);

	/* Reads, verifies (the samples are valid IR) and prints. */
	status = ir_parse(text, length, "sample.ir", &module);
	if (status == 0) {
		verified = ir_verify(&module, &diag);
		if (verified != 0)
			status = -2;

		print_module(&module, printed);
	}

	/* A text that does not read is a failure of the test: shows why. */
	if (status == -1) {
		fflush(log);
		size = (size_t)ftell(log);
		if (size >= sizeof(message))
			size = sizeof(message) - 1;

		rewind(log);
		size = fread(message, 1, size, log);
		message[size] = '\0';
		printf("%s", message);
	}

	ir_module_free(&module);
	fclose(log);

	/* Reports the reading's status: 0, -1 for a parse error, -2 for a verification error. */
	return status;
}

/* Checks roundtrip files. */
static void
test_roundtrip_files(void)
{
	unsigned index;
	struct zc_buf contents;
	struct zc_buf first;
	struct zc_buf second;
	int status;
	static const char big[] =
		"func $big global () -> f128 {\n"
		"b0:\n"
		"  v1 = const.f128 0x3fff000000000000:0x0000000000000000\n"
		"  v2 = fadd.f128 v1, v1\n"
		"  ret v2\n"
		"}\n";

	/* Each sample is read, prints as itself, and the printed text reads and prints as itself again. */
	for (index = 0; index < ZC_COUNTOF(sample_files); index++) {
		zc_buf_init(&contents);
		CHECK_U64(read_sample(sample_files[index], &contents), 0);
		CHECK(contents.length > 0);
		status = read_and_print(&zc_target_x86_64, (const char *)contents.data, contents.length, &first);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_U64(first.length, contents.length);
			if (first.length == contents.length)
				CHECK_MEM(first.data, contents.data, contents.length);

			status = read_and_print(&zc_target_x86_64, (const char *)first.data, first.length, &second);
			CHECK_I64(status, 0);
			if (status == 0) {
				CHECK_U64(second.length, first.length);
				if (second.length == first.length)
					CHECK_MEM(second.data, first.data, first.length);

				zc_buf_free(&second);
			}

			zc_buf_free(&first);
		}

		zc_buf_free(&contents);
	}

	/* A binary128 constant reads and prints on a target whose long double is binary128. */
	status = read_and_print(&zc_target_arm64, big, sizeof(big) - 1, &first);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(first.length, sizeof(big) - 1);
		if (first.length == sizeof(big) - 1)
			CHECK_MEM(first.data, big, first.length);

		zc_buf_free(&first);
	}

	/* The arm64 module of the same text on x86_64 is refused by the verifier, not by the reader. */
	status = read_and_print(&zc_target_x86_64, big, sizeof(big) - 1, &first);
	CHECK_I64(status, -2);
	zc_buf_free(&first);
}

/*
 * One broken text and the fragment of the message the reader must give.
 */
struct bad_case {
	const char *name;
	const char *text;
	size_t length;			/* 0: the length of the NUL-terminated text */
	const char *fragment;
};

/* Checks parse errors. */
static void
test_parse_errors(void)
{
	static const struct bad_case cases[] = {
		{ "unknown operation", "func $f global () -> void {\nb0:\n  frobnicate.i32 v1\n}\n", 0, "unknown operation 'frobnicate.i32'" },
		{ "type mismatch", "func $f global (i32 v1) -> void {\nb0:\n  v2 = zext.i64.i32 v1\n  v3 = add.i32 v2, 1\n  ret\n}\n", 0, "register v2 is i32 here but was i64 before" },
		{ "unclosed object", "object $o size 4 align 4 global {\n  bytes 00 00 00 00\n", 0, "ends inside an object body" },
		{ "object size", "object $o size 8 align 4 global {\n  bytes 00 00 00 00\n}\n", 0, "body is 4 bytes" },
		{ "undefined block", "func $f global () -> void {\nb0:\n  br b3\n}\n", 0, "has no label" },
		{ "cut line", "func $f global (i32 v1) -> i32 {\nb0:\n  v2 = add.i32 v1,", 0, "expected an operand" },
		{ "huge number", "func $f global () -> i64 {\nb0:\n  v1 = const.i64 99999999999999999999999\n  ret v1\n}\n", 0, "out of range" },
		{ "empty text", "", 0, "no declarations" },
		{ "nul byte", "func $f global () -> void {\nb0:\n  ret\0\n}\n", sizeof("func $f global () -> void {\nb0:\n  ret\0\n}\n") - 1, "NUL byte" },
		{ "label order", "func $f global () -> void {\nb1:\n  ret\n}\n", 0, "out of order" },
		{ "no block", "func $f global () -> void {\n  ret\n}\n", 0, "outside a block" },
		{ "after terminator", "func $f global () -> void {\nb0:\n  ret\n  ret\n}\n", 0, "outside a block" },
		{ "undefined symbol", "func $f global () -> void {\nb0:\n  call.void $nosuch()\n  ret\n}\n", 0, "undefined symbol $nosuch" },
		{ "kind conflict", "declare func $x\ndeclare object $x\n", 0, "both a function and an object" },
		{ "defined twice", "func $f global () -> void {\nb0:\n  ret\n}\nfunc $f global () -> void {\nb0:\n  ret\n}\n", 0, "defined twice" },
		{ "bad attribute", "func $f global bogus () -> void {\nb0:\n  ret\n}\n", 0, "expected '('" },
		{ "open string", "func $f global () -> void {\n  slot s0 size 4 align 4 taken \"abc\nb0:\n  ret\n}\n", 0, "not closed" },
		{ "bad escape", "func $f global () -> void {\n  slot s0 size 4 align 4 taken \"a\\q\"\nb0:\n  ret\n}\n", 0, "unknown escape" },
		{ "huge register", "func $f global () -> i32 {\nb0:\n  v999999 = const.i32 1\n  ret v999999\n}\n", 0, "too large" },
		{ "trailing junk", "func $f global () -> i32 {\nb0:\n  ret 0 garbage\n}\n", 0, "unexpected text at the end" },
		{ "equal cases", "func $f global (i32 v1) -> void {\nb0:\n  switch.i32 v1 [3: b0, 3: b0] default b0\n}\n", 0, "rise strictly" },
		{ "unsorted cases", "func $f global (i32 v1) -> void {\nb0:\n  switch.i32 v1 [5: b0, 3: b0] default b0\n}\n", 0, "rise strictly" },
		{ "undefined layout", "declare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(blk A3 v1)\n  ret\n}\n", 0, "layout A3 is not defined" },
		{ "bad byte", "object $o size 1 align 1 global {\n  bytes zz\n}\n", 0, "two hexadecimal digits" },
		{ "result of br", "func $f global () -> void {\nb0:\n  v1 = br b0\n}\n", 0, "gives no result" },
		{ "missing result", "func $f global (i32 v1) -> void {\nb0:\n  add.i32 v1, v1\n  ret\n}\n", 0, "needs a result register" },
		{ "only a comment", "; nothing here\n", 0, "no declarations" },
		{ "volatile add", "func $f global (i32 v1) -> void {\nb0:\n  v2 = add.i32 v1, v1 !volatile\n  ret\n}\n", 0, "only a load or a store" },
		{ "open function", "func $f global () -> void {\nb0:\n  ret\n", 0, "ends inside a function body" },
		{ "pointer too long", "declare func $g\nobject $o size 4 align 4 global {\n  ptr $g+0\n}\n", 0, "does not fit" },
		{ "wide case", "func $f global (i8 v1) -> void {\nb0:\n  switch.i8 v1 [300: b0] default b0\n}\n", 0, "does not fit the type" },
		{ "condition kind", "func $f global (i32 v1) -> void {\nb0:\n  v2 = icmp.feq.i32 v1, v1\n  ret\n}\n", 0, "condition of the comparison's kind" },
		{ "parameter register", "func $f global (i32 v5) -> void {\nb0:\n  ret\n}\n", 0, "parameter register must be v1" },
		{ "memory order", "func $f global (i64 v1) -> void {\nb0:\n  v2 = atomic.load.i32 [v1] mostly\n  ret\n}\n", 0, "memory order" },
		{ "void returns a value", "func $f global () -> void {\nb0:\n  ret 1\n}\n", 0, "returns no value" },
		{ "aggregate return", "declare func $g\nfunc $f global () -> void {\nb0:\n  call.blk $g()\n  ret\n}\n", 0, "needs ret" }
	};
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	char message[2048];
	size_t size;
	unsigned index;
	size_t length;
	int status;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);

	/* Each broken text is refused with exactly one diagnostic that names the file and the problem. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		rewind(log);
		diag.error_count = 0;
		length = cases[index].length;
		if (length == 0)
			length = strlen(cases[index].text);

		ir_module_init(&module, &zc_target_x86_64, &diag);
		status = ir_parse(cases[index].text, length, "bad.ir", &module);
		fflush(log);
		size = (size_t)ftell(log);
		if (size >= sizeof(message))
			size = sizeof(message) - 1;

		rewind(log);
		size = fread(message, 1, size, log);
		message[size] = '\0';
		if (status != -1 || diag.error_count != 1 || strstr(message, cases[index].fragment) == NULL || strstr(message, "bad.ir:") == NULL)
			printf("case '%s': status %d, %lu errors, message: %s\n", cases[index].name, status, diag.error_count, message);

		CHECK_I64(status, -1);
		CHECK_U64(diag.error_count, 1);
		CHECK(strstr(message, cases[index].fragment) != NULL);
		CHECK(strstr(message, "bad.ir:") != NULL);
		ir_module_free(&module);
	}

	fclose(log);
}

/*
 * Advances a xorshift generator: the test's own source of repeatable
 * "random" numbers.
 */
static uint32_t
next_random(uint32_t *state)
{
	uint32_t value;

	/* The 32-bit xorshift of Marsaglia, with shifts 13, 17 and 5. */
	value = *state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	*state = value;

	/* Reports the new state as the number. */
	return value;
}

/* Checks parse fuzz. */
static void
test_parse_fuzz(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct zc_buf corpus[8];
	struct zc_buf mutated;
	struct zc_buf printed;
	FILE *log;
	uint32_t seed;
	unsigned round;
	unsigned changes;
	unsigned change;
	unsigned which;
	size_t position;
	unsigned accepted;
	int status;
	static const char alphabet[] = "vb$ \n\t,:[]()+-=!@;\"\\0123456789abcxfi.";

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	for (which = 0; which < ZC_COUNTOF(sample_files); which++) {
		zc_buf_init(&corpus[which]);
		CHECK_U64(read_sample(sample_files[which], &corpus[which]), 0);
	}

	/* 2000 texts, each a sample with one to three bytes replaced; the reader, the verifier and the printer must all end. */
	seed = 0x2545f491U;
	accepted = 0;
	for (round = 0; round < 2000; round++) {
		which = next_random(&seed) % (unsigned)ZC_COUNTOF(sample_files);
		zc_buf_init(&mutated);
		zc_buf_append(&mutated, corpus[which].data, corpus[which].length);
		changes = 1 + next_random(&seed) % 3;
		for (change = 0; change < changes; change++) {
			position = next_random(&seed) % mutated.length;
			mutated.data[position] = (unsigned char)alphabet[next_random(&seed) % (sizeof(alphabet) - 1)];
		}

		/* One round in eight also cuts the text short. */
		if ((round % 8) == 7)
			mutated.length = next_random(&seed) % mutated.length;

		rewind(log);
		ir_module_init(&module, &zc_target_x86_64, &diag);
		status = ir_parse((const char *)mutated.data, mutated.length, "fuzz.ir", &module);
		CHECK(status == 0 || status == -1);
		if (status == 0) {
			accepted++;
			ir_verify(&module, &diag);
			zc_buf_init(&printed);
			ir_print(&module, &printed);
			zc_buf_free(&printed);
		}

		ir_module_free(&module);
		zc_buf_free(&mutated);
	}

	/* Some mutations land on blanks or digits and keep the text valid, so both outcomes occur. */
	CHECK(accepted > 0);
	CHECK(accepted < 2000);

	for (which = 0; which < ZC_COUNTOF(sample_files); which++)
		zc_buf_free(&corpus[which]);

	fclose(log);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_print_example();
	test_roundtrip_files();
	test_parse_errors();
	test_parse_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_text");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
