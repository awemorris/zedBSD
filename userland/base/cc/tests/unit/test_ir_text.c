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
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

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
	memset(leaves, 0, sizeof(leaves));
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

/* The first part of the program of test_pointer_roundtrip; the object $link follows, as wide as a pointer plus 4 bytes. */
static const char pointer_program_head[] =
	"object $count size 4 align 4 global {\n"
	"  bytes 2a 00 00 00\n"
	"}\n";

/* The rest of the program: every address operation and an address written as an immediate. */
static const char pointer_program_tail[] =
	"func $f global (i32 v1) -> i32 {\n"
	"  slot s0 size 16 align 8 taken\n"
	"b0:\n"
	"  v2 = slotaddr s0\n"
	"  store.i32 [v2+4], v1 align 4\n"
	"  v3 = globaladdr $count+0\n"
	"  v4 = load.i32 [v3+0] align 4\n"
	"  v5 = alloca 8 align 8\n"
	"  v6 = stacksave\n"
	"  stackrestore v6\n"
	"  memcpy [v5], [v2] size 8 align 4\n"
	"  v7 = load.i8 [0xfffffffc+0] align 1\n"
	"  v8 = call.i32 v3(i32 v4)\n"
	"  ret v8\n"
	"}\n";

/* Checks that a layout whose calling alignment is above its objects' reads and prints as itself, and that one below is refused. */
static void
test_abi_align_roundtrip(void)
{
	static const char text[] = "agg A0 size 16 align 1 abi 16 leaves 0:i64 8:i64\ndeclare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n";
	static const char low[] = "agg A0 size 16 align 8 abi 4 leaves 0:i64 8:i64\ndeclare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The layout reads, and prints with the calling alignment. */
	status = read_and_print(&zc_target_riscv64, text, strlen(text), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "agg A0 size 16 align 1 abi 16 leaves 0:i64 8:i64\n") != NULL);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_riscv64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* A calling alignment below the objects' is refused by the verifier. */
	status = read_and_print(&zc_target_riscv64, low, strlen(low), &second);
	CHECK_I64(status, -2);
	if (status != -1)
		zc_buf_free(&second);
}

/* Checks that the leaf of a bit-field, offset:type/bytes, reads and prints as itself. */
static void
test_bitfield_leaf_roundtrip(void)
{
	static const char text[] = "agg A0 size 7 align 1 leaves 0:f32 4:i32/3\ndeclare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(blk A0 v1)\n  ret\n}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The layout reads, and prints with the bytes of the bit-field. */
	status = read_and_print(&zc_target_riscv64, text, strlen(text), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "agg A0 size 7 align 1 leaves 0:f32 4:i32/3\n") != NULL);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_riscv64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);
}

/*
 * Checks that a module of a 32-bit target reads, prints and reads again as
 * itself, with the address registers typed I32 and an address immediate
 * written at 32 bits (0xfffffffc is -4), while on a 64-bit target the same
 * immediate stays the large positive address.
 */
static void
test_pointer_roundtrip(void)
{
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	int status;
	int parsed;
	size_t index;
	size_t length;
	char pointer_program[1024];
	static const struct zc_target *const targets[] = {
		&zc_target_i386, &zc_target_ppc32, &zc_target_m68k, &zc_target_ppc64, &zc_target_x86_64
	};

	for (index = 0;
	     index < ZC_COUNTOF(targets);
	     index++) {
		/* The object $link holds one pointer and 4 bytes, so its size is 8 or 12. */
		sprintf(pointer_program, "%sobject $link size %u align 4 local {\n  ptr $count+0\n  bytes 01 02 03 04\n}\n%s",
			pointer_program_head, targets[index]->size[ZC_CT_POINTER] + 4, pointer_program_tail);
		length = strlen(pointer_program);

		/* The text reads and verifies, and prints. */
		status = read_and_print(targets[index], pointer_program, length, &first);
		CHECK_I64(status, 0);
		if (status != 0)
			continue;

		/* The address written 0xfffffffc is -4 at 32 bits and stays 0xfffffffc at 64 bits. */
		if (targets[index]->size[ZC_CT_POINTER] == 4)
			CHECK(strstr((const char *)first.data, "[-4+0]") != NULL);
		else
			CHECK(strstr((const char *)first.data, "[0xfffffffc+0]") != NULL);

		/* The printed text reads and prints as itself. */
		status = read_and_print(targets[index], (const char *)first.data, first.length, &second);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_U64(second.length, first.length);
			if (second.length == first.length)
				CHECK_MEM(second.data, first.data, first.length);

			zc_buf_free(&second);
		}

		zc_buf_free(&first);

		/* The registers of the address operations have the pointer's type. */
		log = tmpfile();
		zc_diag_init(&diag, "test_ir_text", log);
		ir_module_init(&module, targets[index], &diag);
		parsed = ir_parse(pointer_program, length, "sample.ir", &module);
		CHECK_I64(parsed, 0);
		if (parsed == 0) {
			CHECK_I64(ir_vreg_type(ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func, 2), ir_pointer_type(&module));
			CHECK_I64(ir_vreg_type(ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func, 3), ir_pointer_type(&module));
			CHECK_I64(ir_vreg_type(ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func, 5), ir_pointer_type(&module));
			CHECK_I64(ir_vreg_type(ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func, 6), ir_pointer_type(&module));
		}

		ir_module_free(&module);
		fclose(log);
	}
}

/*
 * Checks that the frame address and the saves_all attribute of a function read, print and read again as themselves,
 * that the attribute reaches the function, and that a declaration without a body is refused it.
 */
static void
test_frame_roundtrip(void)
{
	static const char program[] =
		"func $f global saves_all () -> i64 {\n"
		"b0:\n"
		"  v1 = frameaddr\n"
		"  v2 = retaddr\n"
		"  ret v1\n"
		"}\n"
		"func $g global () -> void {\n"
		"b0:\n"
		"  ret\n"
		"}\n";
	static const char bad_program[] = "declare func $h saves_all\n";
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	FILE *log;
	int status;
	int parsed;

	/* The text reads, verifies and prints with both words. */
	status = read_and_print(&zc_target_x86_64, program, strlen(program), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "saves_all") != NULL);
	CHECK(strstr((const char *)first.data, "v1 = frameaddr") != NULL);
	CHECK(strstr((const char *)first.data, "v2 = retaddr") != NULL);

	/* Only the function that asked has it. */
	CHECK(strstr(strstr((const char *)first.data, "func $g"), "saves_all") == NULL);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_x86_64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* The function holds the mark, and the other does not. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		CHECK_I64(ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func->saves_all_callee_saved, 1);
		CHECK_I64(ir_symbol_at(&module, ir_symbol_find(&module, "g"))->func->saves_all_callee_saved, 0);
	}

	ir_module_free(&module);
	fclose(log);

	/* A declaration has no body to save registers in. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(bad_program, strlen(bad_program), "sample.ir", &module);
	CHECK_I64(parsed, -1);

	ir_module_free(&module);
	fclose(log);
}

/*
 * Checks that the scopes of a function, and the scope of each slot and call,
 * read into the module and print as themselves.
 */
static void
test_scope_roundtrip(void)
{
	static const char program[] =
		"declare func $use\n"
		"func $f global () -> void {\n"
		"  scope 1 parent 0\n"
		"  scope 2 parent 1\n"
		"  scope 3 parent 1\n"
		"  slot s0 size 8 align 8 taken scope 2 \"a\"\n"
		"  slot s1 size 4 align 4 local scope 3\n"
		"  slot s2 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  call.void $use(i64 v1) scope 2\n"
		"  call.void $use()\n"
		"  ret\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	const struct ir_func *func;
	const struct ir_block *block;
	const uint32_t *parents;
	FILE *log;
	int status;
	int parsed;

	/* The text reads, verifies and prints the marks it read. */
	status = read_and_print(&zc_target_x86_64, program, strlen(program), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "scope 3 parent 1") != NULL);
	CHECK(strstr((const char *)first.data, "taken scope 2 \"a\"") != NULL);
	CHECK(strstr((const char *)first.data, "call.void $use(i64 v1) scope 2") != NULL);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_x86_64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* The module holds the tree and the marks. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func;
		CHECK_U64(func->scopes.count, 4);
		parents = func->scopes.items;
		if (func->scopes.count == 4) {
			CHECK_U64(parents[1], 0);
			CHECK_U64(parents[2], 1);
			CHECK_U64(parents[3], 1);
		}

		CHECK_U64(ir_slot_at(func, 0)->scope, 2);
		CHECK_U64(ir_slot_at(func, 1)->scope, 3);
		CHECK_U64(ir_slot_at(func, 2)->scope, 0);
		block = ir_block_at(func, 0);
		CHECK_U64(ir_inst_at(block, 1)->call->scope, 2);
		CHECK_U64(ir_inst_at(block, 2)->call->scope, 0);
	}

	ir_module_free(&module);
	fclose(log);
}

/*
 * Checks that the inline and returns-twice words read, print as themselves
 * and are refused on a declaration.
 */
static void
test_inline_words_roundtrip(void)
{
	static const char program[] =
		"func $a local inlinehint (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n"
		"func $b local noinline (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n"
		"func $c local alwaysinline (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n"
		"func $d local returnstwice (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n"
		"func $e local noinline returnstwice (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n"
		"func $f local (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n";
	static const char last_wins[] =
		"func $g local noinline alwaysinline (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n";
	static const char *const bad_programs[] = {
		"declare func $h noinline\n",
		"declare func $h inlinehint\n",
		"declare func $h alwaysinline\n",
		"declare func $h returnstwice\n"
	};
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	const struct ir_func *func;
	FILE *log;
	unsigned index;
	int status;
	int parsed;

	/* The text reads and prints each word where it was written, and prints as itself. */
	status = read_and_print(&zc_target_x86_64, program, strlen(program), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "func $a local inlinehint (") != NULL);
	CHECK(strstr((const char *)first.data, "func $b local noinline (") != NULL);
	CHECK(strstr((const char *)first.data, "func $c local alwaysinline (") != NULL);
	CHECK(strstr((const char *)first.data, "func $d local returnstwice (") != NULL);
	CHECK(strstr((const char *)first.data, "func $e local noinline returnstwice (") != NULL);
	CHECK(strstr((const char *)first.data, "func $f local (") != NULL);
	status = read_and_print(&zc_target_x86_64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* The words set the fields of the function. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "a"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_HINT);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "b"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_NEVER);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "c"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_ALWAYS);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "d"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_DEFAULT);
		CHECK_I64(func->calls_returns_twice, 1);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "e"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_NEVER);
		CHECK_I64(func->calls_returns_twice, 1);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_DEFAULT);
		CHECK_I64(func->calls_returns_twice, 0);
	}

	ir_module_free(&module);
	fclose(log);

	/* When two inline words are written, the last one is the mode. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(last_wins, strlen(last_wins), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "g"))->func;
		CHECK_I64(func->inline_mode, IR_INLINE_ALWAYS);
	}

	ir_module_free(&module);
	fclose(log);

	/* A declaration has no body to inline or to call setjmp in. */
	for (index = 0;
	     index < ZC_COUNTOF(bad_programs);
	     index++) {
		log = tmpfile();
		zc_diag_init(&diag, "test_ir_text", log);
		ir_module_init(&module, &zc_target_x86_64, &diag);
		parsed = ir_parse(bad_programs[index], strlen(bad_programs[index]), "sample.ir", &module);
		CHECK_I64(parsed, -1);
		ir_module_free(&module);
		fclose(log);
	}
}

/*
 * Checks the word msabi: on a function head and on a call it is read, set in
 * the function and the call, printed where it was written and read again as
 * itself; a declaration with no body refuses it; a module for another target
 * reads it and the verifier refuses it.
 */
static void
test_msabi_roundtrip(void)
{
	static const char program[] =
		"declare func $callee\n"
		"func $plain global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $callee(i32 v1)\n"
		"  ret v2\n"
		"}\n"
		"func $ms global msabi (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $callee(i32 v1) msabi\n"
		"  v3 = call.i32 $callee(i32 v1) unprototyped msabi\n"
		"  ret v3\n"
		"}\n"
		"func $both local noinline msabi (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	const struct ir_func *func;
	const struct ir_inst *inst;
	FILE *log;
	int status;
	int parsed;

	/* The text reads, keeps each word where it was written and prints as itself. */
	status = read_and_print(&zc_target_x86_64, program, strlen(program), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "func $plain global (") != NULL);
	CHECK(strstr((const char *)first.data, "func $ms global msabi (") != NULL);
	CHECK(strstr((const char *)first.data, "func $both local noinline msabi (") != NULL);
	CHECK(strstr((const char *)first.data, "call.i32 $callee(i32 v1) msabi\n") != NULL);
	CHECK(strstr((const char *)first.data, "call.i32 $callee(i32 v1) unprototyped msabi\n") != NULL);
	status = read_and_print(&zc_target_x86_64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* The words set the fields. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "plain"))->func;
		CHECK_I64(func->call_conv, IR_CC_DEFAULT);
		inst = ir_inst_at(*(struct ir_block **)zc_vec_at(&func->blocks, 0), 0);
		CHECK_I64(inst->call->call_conv, IR_CC_DEFAULT);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "ms"))->func;
		CHECK_I64(func->call_conv, IR_CC_MS_X64);
		inst = ir_inst_at(*(struct ir_block **)zc_vec_at(&func->blocks, 0), 0);
		CHECK_I64(inst->call->call_conv, IR_CC_MS_X64);
		inst = ir_inst_at(*(struct ir_block **)zc_vec_at(&func->blocks, 0), 1);
		CHECK_I64(inst->call->call_conv, IR_CC_MS_X64);
		CHECK_I64(inst->call->unprototyped, 1);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "both"))->func;
		CHECK_I64(func->call_conv, IR_CC_MS_X64);
		CHECK_I64(func->inline_mode, IR_INLINE_NEVER);
		CHECK_I64(ir_verify(&module, &diag), 0);
	}

	ir_module_free(&module);
	fclose(log);

	/* A declaration has no body whose convention it could name. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse("declare func $h msabi\n", 22, "sample.ir", &module);
	CHECK_I64(parsed, -1);
	ir_module_free(&module);
	fclose(log);

	/* Another target reads the word, and the verifier refuses the module. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_arm64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0)
		CHECK_I64(ir_verify(&module, &diag), -1);

	ir_module_free(&module);
	fclose(log);
}

/*
 * Checks the words regparm1 to regparm3: on a function head and on a call
 * they are read, set in the function and the call, printed where they were
 * written and read again as themselves; a declaration with no body refuses
 * them; a module for another target reads them and the verifier refuses it.
 */
static void
test_regparm_roundtrip(void)
{
	static const char program[] =
		"declare func $callee\n"
		"func $plain global (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $callee(i32 v1)\n"
		"  ret v2\n"
		"}\n"
		"func $one global regparm1 (i32 v1) -> i32 {\n"
		"b0:\n"
		"  v2 = call.i32 $callee(i32 v1) regparm2\n"
		"  v3 = call.i32 $callee(i32 v1) unprototyped regparm3\n"
		"  ret v3\n"
		"}\n"
		"func $three local noinline regparm3 (i32 v1) -> i32 {\n"
		"b0:\n"
		"  ret v1\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	struct zc_diag diag;
	struct ir_module module;
	const struct ir_func *func;
	const struct ir_inst *inst;
	FILE *log;
	int status;
	int parsed;

	/* The text reads, keeps each word where it was written and prints as itself. */
	status = read_and_print(&zc_target_i386, program, strlen(program), &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK(strstr((const char *)first.data, "func $plain global (") != NULL);
	CHECK(strstr((const char *)first.data, "func $one global regparm1 (") != NULL);
	CHECK(strstr((const char *)first.data, "func $three local noinline regparm3 (") != NULL);
	CHECK(strstr((const char *)first.data, "call.i32 $callee(i32 v1) regparm2\n") != NULL);
	CHECK(strstr((const char *)first.data, "call.i32 $callee(i32 v1) unprototyped regparm3\n") != NULL);
	status = read_and_print(&zc_target_i386, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);

	/* The words set the fields. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_i386, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "plain"))->func;
		CHECK_I64(func->call_conv, IR_CC_DEFAULT);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "one"))->func;
		CHECK_I64(func->call_conv, IR_CC_REGPARM1);
		inst = ir_inst_at(*(struct ir_block **)zc_vec_at(&func->blocks, 0), 0);
		CHECK_I64(inst->call->call_conv, IR_CC_REGPARM2);
		inst = ir_inst_at(*(struct ir_block **)zc_vec_at(&func->blocks, 0), 1);
		CHECK_I64(inst->call->call_conv, IR_CC_REGPARM3);
		CHECK_I64(inst->call->unprototyped, 1);
		func = ir_symbol_at(&module, ir_symbol_find(&module, "three"))->func;
		CHECK_I64(func->call_conv, IR_CC_REGPARM3);
		CHECK_I64(func->inline_mode, IR_INLINE_NEVER);
		CHECK_I64(ir_verify(&module, &diag), 0);
	}

	ir_module_free(&module);
	fclose(log);

	/* A declaration has no body whose convention it could name. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_i386, &diag);
	parsed = ir_parse("declare func $h regparm2\n", 25, "sample.ir", &module);
	CHECK_I64(parsed, -1);
	ir_module_free(&module);
	fclose(log);

	/* Another target reads the words, and the verifier refuses the module. */
	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	parsed = ir_parse(program, strlen(program), "sample.ir", &module);
	CHECK_I64(parsed, 0);
	if (parsed == 0)
		CHECK_I64(ir_verify(&module, &diag), -1);

	ir_module_free(&module);
	fclose(log);
}

/* Five asm inputs, to build a statement past the operand limit. */
#define ASM_FIVE_INPUTS "in r.i32 v1, in r.i32 v1, in r.i32 v1, in r.i32 v1, in r.i32 v1, "

/*
 * Checks that every form of inline assembly reads, verifies, prints as the
 * text below and reads again as itself.
 */
static void
test_asm_roundtrip(void)
{
	static const char text[] =
		"func $f global (i32 v1, i64 v2) -> void {\n"
		"  slot s0 size 4 align 4 taken\n"
		"  slot s1 size 4 align 4 taken\n"
		"  slot s2 size 8 align 8 taken\n"
		"b0:\n"
		"  v3 = slotaddr s0\n"
		"  v4 = slotaddr s1\n"
		"  v5 = slotaddr s2\n"
		"  asm \"cpuid\" (out a.i32 [v3], out b.i32 [v4], in a.i32 v1, in c.i32 0) !volatile\n"
		"  asm \"\" () memory !volatile\n"
		"  asm \"pause\" () basic !volatile\n"
		"  asm \"movq %1, %0\" (out& r.i64 [v5], in r.i64 v2, in m.void [v5]) clobber(\"rbx\", \"xmm1\")\n"
		"  asm \"movb %h1, %b0\" (out Q.i32 [v3], in Q@rdx.i32 v1)\n"
		"  ret\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The text reads and verifies, and prints as itself. */
	status = read_and_print(&zc_target_x86_64, text, sizeof(text) - 1, &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_U64(first.length, sizeof(text) - 1);
	if (first.length == sizeof(text) - 1)
		CHECK_MEM(first.data, text, first.length);

	/* The printed text reads and prints as itself. */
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

/*
 * Checks that the asm of riscv64 reads, verifies and prints as itself: the
 * letter f, the letter r with a clobber of a register of the psABI.
 */
static void
test_asm_roundtrip_riscv64(void)
{
	static const char text[] =
		"func $f global (i64 v1) -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"  slot s1 size 8 align 8 taken\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  v3 = slotaddr s1\n"
		"  asm \"rdtime %0\" (out r.i64 [v2]) !volatile\n"
		"  asm \"fmv.d.x %0, %1\" (out f.f64 [v3], in r.i64 v1) clobber(\"a0\", \"fs11\") !volatile\n"
		"  ret\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The text reads and verifies, and prints as itself. */
	status = read_and_print(&zc_target_riscv64, text, sizeof(text) - 1, &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_U64(first.length, sizeof(text) - 1);
	if (first.length == sizeof(text) - 1)
		CHECK_MEM(first.data, text, first.length);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_riscv64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);
}

/*
 * Checks that the asm of arm64 reads, verifies and prints as itself: the
 * letter w, the letter r with a clobber of a register of AAPCS64.
 */
static void
test_asm_roundtrip_arm64(void)
{
	static const char text[] =
		"func $f global (i64 v1) -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"  slot s1 size 8 align 8 taken\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  v3 = slotaddr s1\n"
		"  asm \"mrs %0, cntvct_el0\" (out r.i64 [v2]) !volatile\n"
		"  asm \"fmov %d0, %1\" (out w.f64 [v3], in r.i64 v1) clobber(\"x0\", \"v31\") !volatile\n"
		"  ret\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The text reads and verifies, and prints as itself. */
	status = read_and_print(&zc_target_arm64, text, sizeof(text) - 1, &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_U64(first.length, sizeof(text) - 1);
	if (first.length == sizeof(text) - 1)
		CHECK_MEM(first.data, text, first.length);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_arm64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);
}

/*
 * Checks that an alias, a declared symbol with the name of a defined one,
 * reads, verifies, prints as the text below and reads again as itself.
 */
static void
test_alias_roundtrip(void)
{
	static const char text[] =
		"declare func $f_alias hidden alias \"f\"\n"
		"declare object $o_alias weak alias \"o\"\n"
		/* The alignment an attribute asks of a function is one of its words. */
		"func $f global align 64 () -> void {\n"
		"b0:\n"
		"  ret\n"
		"}\n"
		"object $o size 4 align 4 global zero\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The text reads and verifies, and prints as itself. */
	status = read_and_print(&zc_target_x86_64, text, sizeof(text) - 1, &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_U64(first.length, sizeof(text) - 1);
	if (first.length == sizeof(text) - 1)
		CHECK_MEM(first.data, text, first.length);

	/* The printed text reads and prints as itself. */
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

/*
 * Checks that the asm operands of a register variable read, verify, print as
 * the text below, with the register after the letter, and read again as
 * themselves.
 */
static void
test_asm_roundtrip_register_variable(void)
{
	static const char text[] =
		"func $f global (i64 v1) -> void {\n"
		"  slot s0 size 8 align 8 taken\n"
		"b0:\n"
		"  v2 = slotaddr s0\n"
		"  asm \"smc #0\" (out r@x0.i64 [v2], in r@x1.i64 v1, in 0.i64 v1) clobber(\"x2\") !volatile\n"
		"  ret\n"
		"}\n";
	struct zc_buf first;
	struct zc_buf second;
	int status;

	/* The text reads and verifies, and prints as itself. */
	status = read_and_print(&zc_target_arm64, text, sizeof(text) - 1, &first);
	CHECK_I64(status, 0);
	if (status != 0)
		return;

	CHECK_U64(first.length, sizeof(text) - 1);
	if (first.length == sizeof(text) - 1)
		CHECK_MEM(first.data, text, first.length);

	/* The printed text reads and prints as itself. */
	status = read_and_print(&zc_target_arm64, (const char *)first.data, first.length, &second);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(second.length, first.length);
		if (second.length == first.length)
			CHECK_MEM(second.data, first.data, first.length);

		zc_buf_free(&second);
	}

	zc_buf_free(&first);
}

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
		{ "noinline on a declaration", "declare func $h noinline\n", 0, "noinline belongs to a function with a body" },
		{ "bad attribute", "func $f global bogus () -> void {\nb0:\n  ret\n}\n", 0, "expected '('" },
		{ "open string", "func $f global () -> void {\n  slot s0 size 4 align 4 taken \"abc\nb0:\n  ret\n}\n", 0, "not closed" },
		{ "bad escape", "func $f global () -> void {\n  slot s0 size 4 align 4 taken \"a\\q\"\nb0:\n  ret\n}\n", 0, "unknown escape" },
		{ "huge register", "func $f global () -> i32 {\nb0:\n  v999999 = const.i32 1\n  ret v999999\n}\n", 0, "too large" },
		{ "trailing junk", "func $f global () -> i32 {\nb0:\n  ret 0 garbage\n}\n", 0, "unexpected text at the end" },
		{ "equal cases", "func $f global (i32 v1) -> void {\nb0:\n  switch.i32 v1 [3: b0, 3: b0] default b0\n}\n", 0, "rise strictly" },
		{ "unsorted cases", "func $f global (i32 v1) -> void {\nb0:\n  switch.i32 v1 [5: b0, 3: b0] default b0\n}\n", 0, "rise strictly" },
		{ "undefined layout", "declare func $g\nfunc $f global (i64 v1) -> void {\nb0:\n  call.void $g(blk A3 v1)\n  ret\n}\n", 0, "layout A3 is not defined" },
		{ "bad byte", "object $o size 1 align 1 global {\n  bytes zz\n}\n", 0, "two hexadecimal digits" },
		{ "bit-field leaf past the layout", "agg A0 size 7 align 1 leaves 4:i32/4\ndeclare func $g\n", 0, "bit-field leaf out of range" },
		{ "bit-field leaf of a float", "agg A0 size 8 align 4 leaves 4:f32/2\ndeclare func $g\n", 0, "bit-field leaf out of range" },
		{ "bit-field leaf of 9 bytes", "agg A0 size 16 align 1 leaves 0:i64/9\ndeclare func $g\n", 0, "bit-field leaf out of range" },
		{ "result of br", "func $f global () -> void {\nb0:\n  v1 = br b0\n}\n", 0, "gives no result" },
		{ "missing result", "func $f global (i32 v1) -> void {\nb0:\n  add.i32 v1, v1\n  ret\n}\n", 0, "needs a result register" },
		{ "only a comment", "; nothing here\n", 0, "no declarations" },
		{ "volatile add", "func $f global (i32 v1) -> void {\nb0:\n  v2 = add.i32 v1, v1 !volatile\n  ret\n}\n", 0, "only a load, a store or an asm" },
		{ "open function", "func $f global () -> void {\nb0:\n  ret\n", 0, "ends inside a function body" },
		{ "pointer too long", "declare func $g\nobject $o size 4 align 4 global {\n  ptr $g+0\n}\n", 0, "does not fit" },
		{ "wide case", "func $f global (i8 v1) -> void {\nb0:\n  switch.i8 v1 [300: b0] default b0\n}\n", 0, "does not fit the type" },
		{ "condition kind", "func $f global (i32 v1) -> void {\nb0:\n  v2 = icmp.feq.i32 v1, v1\n  ret\n}\n", 0, "condition of the comparison's kind" },
		{ "parameter register zero", "func $f global (i32 v0) -> void {\nb0:\n  ret\n}\n", 0, "parameter register must be v1 or a larger number" },
		{ "parameter register falling", "func $f global (i32 v3, i32 v2) -> void {\nb0:\n  ret\n}\n", 0, "parameter register must be v4 or a larger number" },
		{ "parameter register twice", "func $f global (i32 v1, i32 v1) -> void {\nb0:\n  ret\n}\n", 0, "parameter register must be v2 or a larger number" },
		{ "parameter slot falling", "agg A0 size 8 align 8 leaves 0:i64\nfunc $f global (blk A0 s2, blk A0 s1) -> void {\nb0:\n  ret\n}\n", 0, "aggregate parameter slot must be s3 or a larger number" },
		{ "room slot without a line", "agg A0 size 8 align 8 leaves 0:i64\nfunc $f global (blk A0 s1) -> void {\n  slot s1 size 8 align 8 taken\nb0:\n  ret\n}\n", 0, "slot s0 has no line" },
		{ "room slot twice", "agg A0 size 8 align 8 leaves 0:i64\nfunc $f global (blk A0 s1) -> void {\n  slot s0 size 8 align 8 taken\n  slot s0 size 8 align 8 taken\n  slot s1 size 8 align 8 taken\nb0:\n  ret\n}\n", 0, "slot s0 is defined twice" },
		{ "huge parameter register", "func $f global (i32 v99999) -> void {\nb0:\n  ret\n}\n", 0, "parameter register must be v1 or a larger number" },
		{ "memory order", "func $f global (i64 v1) -> void {\nb0:\n  v2 = atomic.load.i32 [v1] mostly\n  ret\n}\n", 0, "memory order" },
		{ "void returns a value", "func $f global () -> void {\nb0:\n  ret 1\n}\n", 0, "returns no value" },
		{ "aggregate return", "declare func $g\nfunc $f global () -> void {\nb0:\n  call.blk $g()\n  ret\n}\n", 0, "needs ret" },
		{ "asm input before output", "func $f global (i32 v1, i64 v2) -> void {\nb0:\n  asm \"x\" (in r.i32 v1, out r.i32 [v2]) !volatile\n  ret\n}\n", 0, "asm outputs come before inputs" },
		{ "asm operand type", "func $f global (i32 v1, i64 v2) -> void {\nb0:\n  asm \"x\" (in r.f80 v1) !volatile\n  ret\n}\n", 0, "expected an asm operand type" },
		{ "asm operand letter", "func $f global (i32 v1, i64 v2) -> void {\nb0:\n  asm \"x\" (in q.i32 v1) !volatile\n  ret\n}\n", 0, "expected an asm operand letter" },
		{ "asm open clobbers", "func $f global (i32 v1, i64 v2) -> void {\nb0:\n  asm \"x\" () clobber(\"rax\"\n  ret\n}\n", 0, "expected ')'" },
		{ "scope out of order", "func $f global () -> void {\n  scope 2 parent 0\nb0:\n  ret\n}\n", 0, "scope 2 is out of order" },
		{ "scope under itself", "func $f global () -> void {\n  scope 1 parent 1\nb0:\n  ret\n}\n", 0, "parent has a lower number" },
		{ "slot of no scope", "func $f global () -> void {\n  slot s0 size 4 align 4 local scope 1\nb0:\n  ret\n}\n", 0, "there is no scope 1" },
		{ "call of no scope", "declare func $g\nfunc $f global () -> void {\nb0:\n  call.void $g() scope 4\n  ret\n}\n", 0, "there is no scope 4" },
		{ "asm too many operands", "func $f global (i32 v1, i64 v2) -> void {\nb0:\n  asm \"x\" (" ASM_FIVE_INPUTS ASM_FIVE_INPUTS ASM_FIVE_INPUTS ASM_FIVE_INPUTS ASM_FIVE_INPUTS ASM_FIVE_INPUTS "in r.i32 v1) !volatile\n  ret\n}\n", 0, "too many asm operands" }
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
 * Tells how two aggregate layouts differ, or NULL when they are the same
 * (they live in two modules, so the pointers are not compared).
 */
static const char *
diff_agg(const struct ir_agg *first, const struct ir_agg *second)
{
	unsigned index;

	/* Both absent is the same. */
	if (first == NULL || second == NULL) {
		if (first != second)
			return "aggregate present in one";

		return NULL;
	}

	/* The size, the alignment, the flags and the leaves. */
	if (first->size != second->size || first->align != second->align || first->flags != second->flags)
		return "aggregate size, alignment or flags";

	if (first->leaf_count != second->leaf_count)
		return "aggregate leaf count";

	for (index = 0; index < first->leaf_count; index++) {
		if (first->leaves[index].offset != second->leaves[index].offset)
			return "aggregate leaf offset";

		if (first->leaves[index].type != second->leaves[index].type)
			return "aggregate leaf type";
	}

	/* Same. */
	return NULL;
}

/*
 * Tells how two operands differ, or NULL when they are the same; a symbol
 * is compared by its name, since the two modules number them alike only by
 * accident.
 */
static const char *
diff_operand(const struct ir_module *first_module, const struct ir_operand *first, const struct ir_module *second_module, const struct ir_operand *second)
{
	const struct ir_symbol *first_symbol;
	const struct ir_symbol *second_symbol;

	/* The kind first. */
	if (first->kind != second->kind)
		return "operand kind";

	if (first->kind == IR_OPD_VREG && first->u.vreg != second->u.vreg)
		return "operand register";

	if (first->kind == IR_OPD_IMM && first->u.imm != second->u.imm)
		return "operand immediate";

	if (first->kind == IR_OPD_BLOCK && first->u.block != second->u.block)
		return "operand block";

	if (first->kind == IR_OPD_GLOBAL) {
		first_symbol = ir_symbol_at(first_module, first->u.global.symbol);
		second_symbol = ir_symbol_at(second_module, second->u.global.symbol);
		if (strcmp(first_symbol->name, second_symbol->name) != 0)
			return "operand symbol";

		if (first->u.global.offset != second->u.global.offset)
			return "operand symbol offset";
	}

	/* Same. */
	return NULL;
}

/*
 * Tells how two instructions differ, or NULL when they are the same.  The
 * extension marks (ext) are not in the text form and are not compared.
 */
static const char *
diff_inst(const struct ir_module *first_module, const struct ir_inst *first, const struct ir_module *second_module, const struct ir_inst *second)
{
	const struct ir_call *first_call;
	const struct ir_call *second_call;
	const char *reason;
	unsigned index;

	/* The fields every instruction has. */
	if (first->op != second->op)
		return "op";

	if (first->type != second->type || first->from_type != second->from_type || first->cond != second->cond)
		return "type or condition";

	if (first->result != second->result)
		return "result register";

	for (index = 0; index < 3; index++) {
		reason = diff_operand(first_module, &first->a[index], second_module, &second->a[index]);
		if (reason != NULL)
			return reason;
	}

	if (first->offset != second->offset || first->slot != second->slot)
		return "offset or slot";

	if (first->imm_low != second->imm_low || first->imm_high != second->imm_high)
		return "constant";

	if (first->size != second->size || first->align != second->align || first->flags != second->flags)
		return "size, alignment or flags";

	if (first->order != second->order || first->failure_order != second->failure_order || first->rmw_op != second->rmw_op)
		return "atomic fields";

	reason = diff_agg(first->agg, second->agg);
	if (reason != NULL)
		return reason;

	/* The position: the same line and column and the same file name. */
	if (first->loc.line != second->loc.line || first->loc.column != second->loc.column)
		return "position";

	if ((first->loc.file == NULL) != (second->loc.file == NULL))
		return "position file";

	if (first->loc.file != NULL && strcmp(first->loc.file, second->loc.file) != 0)
		return "position file";

	/* A call's description. */
	if ((first->call == NULL) != (second->call == NULL))
		return "call description";

	if (first->call != NULL) {
		first_call = first->call;
		second_call = second->call;
		reason = diff_operand(first_module, &first_call->callee, second_module, &second_call->callee);
		if (reason != NULL)
			return reason;

		if (first_call->arg_count != second_call->arg_count || first_call->fixed_count != second_call->fixed_count || first_call->variadic != second_call->variadic)
			return "call argument counts";

		if (first_call->ret_type != second_call->ret_type)
			return "call return type";

		reason = diff_agg(first_call->ret_agg, second_call->ret_agg);
		if (reason != NULL)
			return reason;

		for (index = 0; index < first_call->arg_count; index++) {
			if (first_call->args[index].type != second_call->args[index].type)
				return "call argument type";

			reason = diff_operand(first_module, &first_call->args[index].value, second_module, &second_call->args[index].value);
			if (reason != NULL)
				return reason;

			reason = diff_agg(first_call->args[index].agg, second_call->args[index].agg);
			if (reason != NULL)
				return reason;
		}

		if (first_call->ret_type == IR_BLK) {
			reason = diff_operand(first_module, &first_call->ret_address, second_module, &second_call->ret_address);
			if (reason != NULL)
				return reason;
		}
	}

	/* A switch's table. */
	if ((first->switch_table == NULL) != (second->switch_table == NULL))
		return "switch table";

	if (first->switch_table != NULL) {
		if (first->switch_table->case_count != second->switch_table->case_count || first->switch_table->default_block != second->switch_table->default_block)
			return "switch table size or default";

		for (index = 0; index < first->switch_table->case_count; index++) {
			if (first->switch_table->cases[index].value != second->switch_table->cases[index].value || first->switch_table->cases[index].block != second->switch_table->cases[index].block)
				return "switch case";
		}
	}

	/* Same. */
	return NULL;
}

/*
 * Marks the register of an operand, when it is one, in the table of the
 * registers the text of a function names.
 */
static void
mark_operand(unsigned char *named, const struct ir_operand *operand)
{
	/* Only a register operand names a register. */
	if (operand->kind == IR_OPD_VREG)
		named[operand->u.vreg] = 1;
}

/*
 * Marks every register an instruction names: its result and its operands,
 * the callee and arguments of a call.
 */
static void
mark_inst(unsigned char *named, const struct ir_inst *inst)
{
	unsigned index;

	/* The result and the three operands. */
	if (inst->result != 0)
		named[inst->result] = 1;

	for (index = 0; index < 3; index++)
		mark_operand(named, &inst->a[index]);

	/* A call's callee, arguments and the address of an aggregate result. */
	if (inst->call != NULL) {
		mark_operand(named, &inst->call->callee);
		for (index = 0; index < inst->call->arg_count; index++)
			mark_operand(named, &inst->call->args[index].value);

		if (inst->call->ret_type == IR_BLK)
			mark_operand(named, &inst->call->ret_address);
	}
}

/*
 * Tells how two functions differ, or NULL when they are the same: the
 * parameters, the slots, every register and its type, and every
 * instruction of every block.  The first function is the original, and a
 * register no parameter, result or operand of it names (the front end
 * leaves some unused) is not in the text, so only the registers the
 * original names are compared by type, and the second function has as many
 * registers as the highest one named.
 */
static const char *
diff_func(const struct ir_module *first_module, const struct ir_func *first, const struct ir_module *second_module, const struct ir_func *second)
{
	const struct ir_param *first_param;
	const struct ir_param *second_param;
	const struct ir_slot *first_slot;
	const struct ir_slot *second_slot;
	const struct ir_block *first_block;
	const struct ir_block *second_block;
	const struct ir_inst *first_inst;
	const struct ir_inst *second_inst;
	const char *reason;
	enum ir_type *first_type;
	enum ir_type *second_type;
	unsigned char *named;
	unsigned index;
	unsigned count;
	unsigned highest;

	/* The signature. */
	if (first->ret_type != second->ret_type || first->variadic != second->variadic)
		return "return type or variadic";

	reason = diff_agg(first->ret_agg, second->ret_agg);
	if (reason != NULL)
		return reason;

	if (first->params.count != second->params.count)
		return "parameter count";

	for (index = 0; index < first->params.count; index++) {
		first_param = zc_vec_at(&first->params, index);
		second_param = zc_vec_at(&second->params, index);
		if (first_param->type != second_param->type || first_param->vreg != second_param->vreg || first_param->slot != second_param->slot)
			return "parameter";

		reason = diff_agg(first_param->agg, second_param->agg);
		if (reason != NULL)
			return reason;
	}

	/* The registers the original names: the parameters, and what the instructions name. */
	named = calloc((size_t)first->vreg_count + 1, 1);
	CHECK(named != NULL);
	if (named == NULL)
		return "out of memory";

	for (index = 0; index < first->params.count; index++) {
		first_param = zc_vec_at(&first->params, index);
		if (first_param->type != IR_BLK)
			named[first_param->vreg] = 1;
	}

	for (index = 0; index < first->blocks.count; index++) {
		first_block = ir_block_at(first, index);
		for (count = 0; count < first_block->insts.count; count++)
			mark_inst(named, zc_vec_at(&first_block->insts, count));
	}

	/* The second has as many registers as the highest named, and a named register has the same type in both. */
	highest = 0;
	for (index = 1; index <= first->vreg_count; index++) {
		if (named[index])
			highest = index;
	}

	reason = NULL;
	if (second->vreg_count != highest)
		reason = "register count";

	for (index = 1; reason == NULL && index <= highest; index++) {
		if (!named[index])
			continue;

		first_type = zc_vec_at(&first->vreg_types, index);
		second_type = zc_vec_at(&second->vreg_types, index);
		if (*first_type != *second_type)
			reason = "register type";
	}

	free(named);
	if (reason != NULL)
		return reason;

	/* The slots. */
	if (first->slots.count != second->slots.count)
		return "slot count";

	for (index = 0; index < first->slots.count; index++) {
		first_slot = zc_vec_at(&first->slots, index);
		second_slot = zc_vec_at(&second->slots, index);
		if (first_slot->size != second_slot->size || first_slot->align != second_slot->align || first_slot->address_taken != second_slot->address_taken)
			return "slot";

		if ((first_slot->name == NULL) != (second_slot->name == NULL))
			return "slot name";

		if (first_slot->name != NULL && strcmp(first_slot->name, second_slot->name) != 0)
			return "slot name";
	}

	if (first->calls_alloca != second->calls_alloca)
		return "calls_alloca";

	/* The blocks. */
	if (first->blocks.count != second->blocks.count)
		return "block count";

	for (index = 0; index < first->blocks.count; index++) {
		first_block = ir_block_at(first, index);
		second_block = ir_block_at(second, index);
		if (first_block->insts.count != second_block->insts.count)
			return "instruction count";

		for (count = 0; count < first_block->insts.count; count++) {
			first_inst = zc_vec_at(&first_block->insts, count);
			second_inst = zc_vec_at(&second_block->insts, count);
			reason = diff_inst(first_module, first_inst, second_module, second_inst);
			if (reason != NULL)
				return reason;
		}
	}

	/* Same. */
	return NULL;
}

/*
 * Tells whether a function has a scalar parameter whose register is not the
 * one after the register of the parameter before it.
 */
static int
has_param_gap(const struct ir_func *func)
{
	const struct ir_param *param;
	unsigned index;
	ir_vreg expected;

	/* The first register of a parameter list would be v1 if the parameters were packed. */
	expected = 1;
	for (index = 0; index < func->params.count; index++) {
		param = zc_vec_at(&func->params, index);
		if (param->type == IR_BLK)
			continue;

		if (param->vreg != expected)
			return 1;

		expected = param->vreg + 1;
	}

	/* Packed. */
	return 0;
}

/*
 * The text of a function whose parameters sit on registers and slots with
 * numbers left between them, as the front end numbers them, in the
 * printer's own form.
 */
static const char *const gap_lines[] = {
	"agg A0 size 16 align 8 leaves 0:i64 8:i64",
	"func $g global (i32 v1, blk A0 s1, f64 v3, i64 v5) -> i64 {",
	"  slot s0 size 4 align 4 local \"a\"",
	"  slot s1 size 16 align 8 taken",
	"  slot s2 size 8 align 8 local \"d\"",
	"b0:",
	"  v2 = slotaddr s0",
	"  store.i32 [v2+0], v1 align 4",
	"  v4 = slotaddr s2",
	"  store.f64 [v4+0], v3 align 8",
	"  v6 = slotaddr s1",
	"  v7 = load.i64 [v6+8] align 8",
	"  v8 = load.i32 [v2+0] align 4",
	"  v9 = sext.i64.i32 v8",
	"  v10 = add.i64 v7, v9",
	"  v11 = add.i64 v10, v5",
	"  ret v11",
	"}",
	"func $h global (i32 v3, i64 v7) -> i32 {",
	"b0:",
	"  v1 = const.i32 1",
	"  v2 = add.i32 v3, v1",
	"  v4 = trunc.i32.i64 v7",
	"  v5 = add.i32 v2, v4",
	"  ret v5",
	"}"
};

/* Checks that parameters on registers and slots with gaps read back as the same function. */
static void
test_param_gaps(void)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_module again;
	const struct ir_func *func;
	const struct ir_param *param;
	struct zc_buf first;
	struct zc_buf second;
	struct zc_buf gap;
	const char *reason;
	FILE *log;
	uint32_t symbol;
	unsigned line;
	int status;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);

	/* The text is joined from its lines, since one C90 string literal is limited to 509 characters. */
	zc_buf_init(&gap);
	for (line = 0; line < ZC_COUNTOF(gap_lines); line++) {
		zc_buf_puts(&gap, gap_lines[line]);
		zc_buf_putc(&gap, '\n');
	}

	/* The text reads and passes the verifier. */
	status = ir_parse((const char *)gap.data, gap.length, "gap.ir", &module);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_I64(ir_verify(&module, &diag), 0);

		/* The parameters keep the numbers of the text, and the room between them is registers of the function. */
		symbol = ir_symbol_find(&module, "g");
		CHECK(symbol != IR_NONE);
		func = ir_symbol_at(&module, symbol)->func;
		CHECK_U64(func->params.count, 4);
		CHECK_U64(func->vreg_count, 11);
		CHECK_U64(func->slots.count, 3);
		param = zc_vec_at(&func->params, 0);
		CHECK_U64(param->vreg, 1);
		param = zc_vec_at(&func->params, 1);
		CHECK_I64(param->type, IR_BLK);
		CHECK_U64(param->slot, 1);
		param = zc_vec_at(&func->params, 2);
		CHECK_U64(param->vreg, 3);
		CHECK_I64(*(enum ir_type *)zc_vec_at(&func->vreg_types, 3), IR_F64);
		CHECK_I64(*(enum ir_type *)zc_vec_at(&func->vreg_types, 2), IR_I64);
		param = zc_vec_at(&func->params, 3);
		CHECK_U64(param->vreg, 5);
		CHECK_I64(*(enum ir_type *)zc_vec_at(&func->vreg_types, 5), IR_I64);

		/* The second function's first parameter is not v1. */
		symbol = ir_symbol_find(&module, "h");
		func = ir_symbol_at(&module, symbol)->func;
		param = zc_vec_at(&func->params, 0);
		CHECK_U64(param->vreg, 3);
		CHECK_I64(*(enum ir_type *)zc_vec_at(&func->vreg_types, 1), IR_I32);

		/* The text prints as itself, and the printed text reads back as the same module. */
		print_module(&module, &first);
		CHECK_U64(first.length, gap.length);
		if (first.length == gap.length)
			CHECK_MEM(first.data, gap.data, first.length);

		ir_module_init(&again, &zc_target_x86_64, &diag);
		status = ir_parse((const char *)first.data, first.length, "again.ir", &again);
		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(ir_verify(&again, &diag), 0);
			print_module(&again, &second);
			CHECK_U64(second.length, first.length);
			if (second.length == first.length)
				CHECK_MEM(second.data, first.data, first.length);

			zc_buf_free(&second);

			/* Both functions are the same, field by field. */
			reason = diff_func(&module, ir_symbol_at(&module, ir_symbol_find(&module, "g"))->func, &again, ir_symbol_at(&again, ir_symbol_find(&again, "g"))->func);
			CHECK(reason == NULL);
			reason = diff_func(&module, ir_symbol_at(&module, ir_symbol_find(&module, "h"))->func, &again, ir_symbol_at(&again, ir_symbol_find(&again, "h"))->func);
			CHECK(reason == NULL);
		}

		ir_module_free(&again);
		zc_buf_free(&first);
	}

	zc_buf_free(&gap);

	ir_module_free(&module);
	fclose(log);
}

/*
 * The C functions whose IR the front end numbers with gaps (a parameter is
 * stored into a slot of its own, which takes registers and slots between
 * the parameters), for the round trip through the text form.
 */
static const char *const frontend_sources[] = {
	"long f(int a, int b, long c) { return a + b + c; }\n",
	"struct S { long a; long b; };\n"
	"long g(int a, struct S s, double d, int *p) { return s.b + a + (long)d + *p; }\n",
	"struct S { long a; long b; };\n"
	"struct S pass(struct S x, struct S y, int k) { return k ? x : y; }\n"
	"long use(void) { struct S a; struct S b; struct S r; a.a = 1; a.b = 2; b.a = 3; b.b = 4; r = pass(a, b, 1); return r.a + r.b; }\n",
	"int printf(const char *, ...);\n"
	"int say(const char *fmt, int n, double x, char c) { int i; for (i = 0; i < n; i++) printf(fmt, i, x, c); return n; }\n",
	"int sw(int k, long m, unsigned char c) { switch (k) { case 1: return (int)m; case 7: return c; case 300: return k * 2; default: return -1; } }\n",
	"double fl(float a, double b, long double c, short s) { return a * b + (double)c - s; }\n",
	"static int counter;\n"
	"int bump(int *p, int step, void (*fn)(int)) { int local = step; int *q = &local; *p += *q; counter += step; if (fn) fn(local); return counter + *q; }\n",
	"int (*pick(int which, int (*a)(int), int (*b)(int)))(int) { return which ? a : b; }\n",
	"int va(int n, ...) { return n; }\n"
	"int callva(int a, double b) { return va(a, b, a, \"x\"); }\n",
	"unsigned long mix(char a, short b, unsigned c, unsigned long long d, float e) { return a + b + c + d + (unsigned long)e; }\n"
};

/*
 * Compiles text as C for target, optimizes it at level, prints it, reads
 * the print into a second module, and checks that the second module
 * verifies, prints the same text and holds the same functions.
 */
static void
check_frontend_roundtrip(const struct zc_target *target, const char *source, int level, int *saw_gap)
{
	struct zc_diag diag;
	struct ir_module module;
	struct ir_module again;
	struct pp_options pp_options;
	struct pp_state *pp;
	struct fe_options fe_options;
	struct ir_symbol *symbol;
	struct ir_symbol *other;
	struct zc_buf first;
	struct zc_buf second;
	const char *reason;
	FILE *log;
	uint32_t number;
	uint32_t other_number;
	int status;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, target, &diag);
	pp_options_init(&pp_options, target);
	pp_options.standard = PP_STD_C89;
	pp_options.no_standard_includes = 1;
	pp = pp_open_memory(&pp_options, "fe.c", source, strlen(source), &diag);
	CHECK(pp != NULL);
	if (pp == NULL) {
		ir_module_free(&module);
		pp_options_free(&pp_options);
		fclose(log);
		return;
	}

	/* The front end's own output for the source. */
	fe_options_init(&fe_options);
	status = fe_translate(&fe_options, pp, &module, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);
	if (status == 0 && level > 0)
		ir_opt_run(&module, level);

	if (status == 0) {
		CHECK_I64(ir_verify(&module, &diag), 0);
		print_module(&module, &first);
		for (number = 0; number < ir_symbol_count(&module); number++) {
			symbol = ir_symbol_at(&module, number);
			if (symbol->func != NULL && has_param_gap(symbol->func))
				*saw_gap = 1;
		}

		/* The printed text reads into a second module that verifies. */
		ir_module_init(&again, target, &diag);
		status = ir_parse((const char *)first.data, first.length, "printed.ir", &again);
		if (status != 0)
			printf("source: %s\n", source);

		CHECK_I64(status, 0);
		if (status == 0) {
			CHECK_I64(ir_verify(&again, &diag), 0);
			print_module(&again, &second);
			CHECK_U64(second.length, first.length);
			if (second.length == first.length)
				CHECK_MEM(second.data, first.data, first.length);

			zc_buf_free(&second);

			/* Every defined function of the first module is the same in the second. */
			for (number = 0; number < ir_symbol_count(&module); number++) {
				symbol = ir_symbol_at(&module, number);
				if (symbol->func == NULL)
					continue;

				other_number = ir_symbol_find(&again, symbol->name);
				CHECK(other_number != IR_NONE);
				if (other_number == IR_NONE)
					continue;

				other = ir_symbol_at(&again, other_number);
				CHECK(other->func != NULL);
				if (other->func == NULL)
					continue;

				reason = diff_func(&module, symbol->func, &again, other->func);
				if (reason != NULL)
					printf("function %s differs: %s\n", symbol->name, reason);

				CHECK(reason == NULL);
			}
		}

		ir_module_free(&again);
		zc_buf_free(&first);
	}

	ir_module_free(&module);
	pp_close(pp);
	pp_options_free(&pp_options);
	fclose(log);
}

/* Checks that the front end's functions print and read back as the same functions. */
static void
test_frontend_roundtrip(void)
{
	static const struct zc_target *const targets[] = { &zc_target_x86_64, &zc_target_arm64, &zc_target_riscv64 };
	unsigned source_index;
	unsigned target_index;
	int level;
	int saw_gap;

	/* Each source on each target, as the front end makes it and after the optimizer. */
	saw_gap = 0;
	for (source_index = 0; source_index < ZC_COUNTOF(frontend_sources); source_index++) {
		for (target_index = 0; target_index < ZC_COUNTOF(targets); target_index++) {
			for (level = 0; level <= 1; level++)
				check_frontend_roundtrip(targets[target_index], frontend_sources[source_index], level, &saw_gap);
		}
	}

	/* The sources do make parameters with numbers between them; without it this test would not test the reader's new rule. */
	CHECK(saw_gap);
}

/* Checks that a negative integer constant is held in its type's bits with the upper bits zero. */
static void
test_const_bits(void)
{
	static const char text[] =
		"func $f global () -> i32 {\n"
		"b0:\n"
		"  v1 = const.i32 -1\n"
		"  v2 = const.i8 -2\n"
		"  v3 = const.i64 -3\n"
		"  ret v1\n"
		"}\n";
	struct zc_diag diag;
	struct ir_module module;
	const struct ir_func *func;
	const struct ir_block *block;
	const struct ir_inst *inst;
	struct zc_buf printed;
	FILE *log;
	int status;

	log = tmpfile();
	zc_diag_init(&diag, "test_ir_text", log);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	status = ir_parse(text, sizeof(text) - 1, "const.ir", &module);
	CHECK_I64(status, 0);
	if (status == 0) {
		func = ir_symbol_at(&module, ir_symbol_find(&module, "f"))->func;
		block = ir_block_at(func, 0);
		inst = zc_vec_at(&block->insts, 0);
		CHECK_U64(inst->imm_low, 0xFFFFFFFFUL);
		inst = zc_vec_at(&block->insts, 1);
		CHECK_U64(inst->imm_low, 0xFEUL);
		inst = zc_vec_at(&block->insts, 2);
		CHECK_U64(inst->imm_low, (uint64_t)-3);

		/* The print still writes them as negative numbers. */
		print_module(&module, &printed);
		CHECK_U64(printed.length, sizeof(text) - 1);
		if (printed.length == sizeof(text) - 1)
			CHECK_MEM(printed.data, text, printed.length);

		zc_buf_free(&printed);
	}

	/* Checks round-trip of rotl.i32 and rotl.i64. */
	{
		static const char rotl_text[] =
		    "func $r global (i32 v1, i64 v2) -> i64 {\n"
		    "b0:\n"
		    "  v3 = rotl.i32 v1, 7\n"
		    "  v4 = zext.i64.i32 v3\n"
		    "  v5 = rotl.i64 v2, v4\n"
		    "  ret v5\n"
		    "}\n";
		struct ir_module rotl_mod;
		struct zc_buf rotl_out;

		ir_module_init(&rotl_mod, &zc_target_x86_64, &diag);
		status = ir_parse(rotl_text, sizeof(rotl_text) - 1, "rotl.ir", &rotl_mod);
		CHECK_I64(status, 0);
		if (status == 0) {
			print_module(&rotl_mod, &rotl_out);
			CHECK_U64(rotl_out.length, sizeof(rotl_text) - 1);
			if (rotl_out.length == sizeof(rotl_text) - 1)
				CHECK_MEM(rotl_out.data, rotl_text, rotl_out.length);

			zc_buf_free(&rotl_out);
		}
		ir_module_free(&rotl_mod);
	}

	ir_module_free(&module);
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
	test_param_gaps();
	test_const_bits();
	test_frontend_roundtrip();
	test_asm_roundtrip();
	test_asm_roundtrip_riscv64();
	test_asm_roundtrip_arm64();
	test_alias_roundtrip();
	test_asm_roundtrip_register_variable();
	test_parse_errors();
	test_pointer_roundtrip();
	test_bitfield_leaf_roundtrip();
	test_abi_align_roundtrip();
	test_frame_roundtrip();
	test_scope_roundtrip();
	test_inline_words_roundtrip();
	test_msabi_roundtrip();
	test_regparm_roundtrip();
	test_parse_fuzz();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ir_text");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
