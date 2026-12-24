/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the shared assembly text.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "tests/unit/cg_fake.h"

/*
 * Reads an expected text of tests/cg into contents; the directory is found
 * from the path of this source file.
 */
static int
read_expected(
	const char *name,
	struct zc_buf *contents)
{
	char *directory;
	char *relative;
	char *path;
	int error;

	/* The expected texts sit next to the directory of this source file. */
	directory = zc_path_dirname(__FILE__);
	relative = zc_path_join(directory, "../cg");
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

/* Compares an emitted text with an expected one, byte by byte, and reports the first difference. */
static void
check_text(
	const struct zc_buf *actual,
	const struct zc_buf *expected)
{
	size_t common;

	/* The lengths must agree, and the common part must be the same. */
	CHECK_U64(actual->length, expected->length);
	common = actual->length;
	if (expected->length < common)
		common = expected->length;

	if (common > 0)
		CHECK_MEM(actual->data, expected->data, common);
}

/* Starts a module of a target with a diagnostic sink that writes to stderr. */
static void
start_module(
	struct ir_module *module,
	struct zc_diag *diag,
	const struct zc_target *target)
{
	/* The diagnostic sink, then the module. */
	zc_diag_init(diag, "test_cg_emit", stderr);
	ir_module_init(module, target, diag);
}

/*
 * Adds a defined object of size bytes: with an image of the bytes given, or
 * a zero-filled one when none are given.  Returns its symbol number.
 */
static uint32_t
add_object(
	struct ir_module *module,
	const char *name,
	uint64_t size,
	unsigned align,
	const unsigned char *bytes)
{
	uint32_t symbol;
	struct ir_data *data;

	/* Defines the symbol as an object with a body. */
	symbol = ir_symbol_get(module, name, IR_SYM_OBJECT);
	data = ir_data_new(module, symbol, size, align);

	/* The image is the bytes, or empty for a zero-filled object. */
	if (bytes != NULL)
		zc_buf_append(&data->bytes, bytes, (size_t)size);

	/* Succeeded: the symbol. */
	return symbol;
}

/* Adds a defined function with no body to write; returns its symbol number. */
static uint32_t
add_function(
	struct ir_module *module,
	const char *name)
{
	uint32_t symbol;

	/* Defines the symbol as a function with an empty body. */
	symbol = ir_symbol_get(module, name, IR_SYM_FUNCTION);
	ir_func_new(module, symbol, IR_VOID, NULL, 0);

	/* Succeeded: the symbol. */
	return symbol;
}

/* Writes the text of one symbol the way the whole-module writer does, but with an empty body for a function. */
static void
emit_one(
	const struct ir_module *module,
	uint32_t number,
	struct zc_buf *out)
{
	const struct ir_symbol *symbol;

	/* A defined function, a defined object, an alias, or a reference to an undefined symbol. */
	symbol = ir_symbol_at(module, number);
	if (symbol->defined && symbol->kind == IR_SYM_FUNCTION) {
		cg_emit_function_begin(module, number, out);
		cg_emit_function_end(module, number, out);
	} else if (symbol->defined) {
		cg_emit_data(module, number, out);
	} else if (symbol->alias != NULL) {
		cg_emit_alias(module, number, out);
	} else {
		cg_emit_reference(module, number, out);
	}
}

/* Writes the text of a module the way the whole-module writer does, but with an empty body for every function. */
static void
emit_all(
	const struct ir_module *module,
	struct zc_buf *out)
{
	uint32_t number;

	/* Walks the symbols in order. */
	for (number = 0;
	     number < ir_symbol_count(module);
	     number++)
		emit_one(module, number, out);
}

/* Checks section choice. */
static void
test_section_choice(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct zc_buf expected;
	struct ir_symbol *symbol;
	static const unsigned char four[4] = { 0x2a, 0, 0, 0 };
	static const unsigned char tls_four[4] = { 0x07, 0, 0, 0 };
	static const unsigned char one[4] = { 0x01, 0, 0, 0 };
	static const unsigned char eight[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
	static const unsigned char text[4] = { 'a', 'b', 0, 0 };
	static const unsigned char pointer[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	uint32_t number;
	uint32_t bss_symbol;
	struct ir_data *data;

	/* One object or function for each row of the table of sections. */
	start_module(&module, &diag, &zc_target_x86_64);
	bss_symbol = add_object(&module, "bss_obj", 16, 8, NULL);

	number = add_object(&module, "str_lit", 4, 1, text);
	symbol = ir_symbol_at(&module, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 1;
	symbol->string_literal = 1;

	number = add_object(&module, "ro_table", 8, 4, eight);
	symbol = ir_symbol_at(&module, number);
	symbol->read_only = 1;

	number = add_object(&module, "ro_ptrs", 8, 8, pointer);
	symbol = ir_symbol_at(&module, number);
	symbol->read_only = 1;
	data = symbol->data;
	ir_data_add_reloc(&module, data, 0, bss_symbol, 0);

	add_object(&module, "data_obj", 4, 4, four);

	number = add_object(&module, "tls_zero", 4, 4, NULL);
	ir_symbol_at(&module, number)->thread_local = 1;

	number = add_object(&module, "tls_init", 4, 4, tls_four);
	ir_symbol_at(&module, number)->thread_local = 1;

	number = add_object(&module, "named_rw", 4, 4, one);
	ir_symbol_at(&module, number)->section = ".mydata";

	number = add_object(&module, "named_ro", 4, 4, one);
	symbol = ir_symbol_at(&module, number);
	symbol->section = ".myro";
	symbol->read_only = 1;

	number = add_object(&module, "named_zero", 8, 8, NULL);
	ir_symbol_at(&module, number)->section = ".mybss";

	number = add_function(&module, "fn_in_section");
	ir_symbol_at(&module, number)->section = ".init_text";
	add_function(&module, "fn_plain");

	/* The text of the whole module is the hand-written one. */
	zc_buf_init(&out);
	zc_buf_init(&expected);
	emit_all(&module, &out);
	CHECK_I64(read_expected("sections.s", &expected), 0);
	check_text(&out, &expected);

	/* The same object written twice gives the same text: nothing depends on what was written before. */
	zc_buf_reset(&expected);
	cg_emit_data(&module, bss_symbol, &expected);
	zc_buf_reset(&out);
	cg_emit_data(&module, bss_symbol, &out);
	check_text(&out, &expected);
	zc_buf_free(&out);
	zc_buf_free(&expected);
	ir_module_free(&module);
}

/* Checks that a const object with pointers is in .rodata only when the position is stated to be fixed, and that a named section keeps its flags. */
static void
test_fixed_address_constants(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct ir_symbol *symbol;
	struct ir_data *data;
	static const unsigned char pointer[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	uint32_t target;
	uint32_t number;
	uint32_t named;

	/* A const pointer table and one in a named section. */
	start_module(&module, &diag, &zc_target_x86_64);
	target = add_object(&module, "target", 8, 8, NULL);

	number = add_object(&module, "ro_ptrs", 8, 8, pointer);
	symbol = ir_symbol_at(&module, number);
	symbol->read_only = 1;
	data = symbol->data;
	ir_data_add_reloc(&module, data, 0, target, 0);

	named = add_object(&module, "named_ptrs", 8, 8, pointer);
	symbol = ir_symbol_at(&module, named);
	symbol->read_only = 1;
	symbol->section = ".myro";
	data = symbol->data;
	ir_data_add_reloc(&module, data, 0, target, 0);

	/* Without a fixed position the dynamic linker writes the pointer first. */
	zc_buf_init(&out);
	cg_emit_data(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.section .data.rel.ro,\"aw\",@progbits\n") != NULL);

	/* With one, the pointer is a constant of the program. */
	module.fixed_address = 1;
	zc_buf_reset(&out);
	cg_emit_data(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.section .rodata,\"a\",@progbits\n") != NULL);

	/* A named section holds writable bytes either way, so one name never has two sets of flags. */
	zc_buf_reset(&out);
	cg_emit_data(&module, named, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.section .myro,\"aw\",@progbits\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks -ffunction-sections and -fdata-sections: each symbol that names no section gets one of its own, a string literal stays shared, and a named section is kept as it is. */
static void
test_own_sections(void)
{
	static const unsigned char four[4] = { 1, 0, 0, 0 };
	static const unsigned char text[4] = { 'a', 'b', 0, 0 };
	static const unsigned char pointer[8] = { 0, 0, 0, 0, 0, 0, 0, 0 };
	static const char *const expected[] = {
		"\t.section .text.fn,\"ax\",@progbits\n",
		"\t.section .text.local_fn,\"ax\",@progbits\n",
		"\t.section .init_text,\"ax\",@progbits\n",
		"\t.section .rodata.constant,\"a\",@progbits\n",
		"\t.section .data.rel.ro.table,\"aw\",@progbits\n",
		"\t.section .data.counter,\"aw\",@progbits\n",
		"\t.section .bss.zero,\"aw\",@nobits\n",
		"\t.section .tdata.per_thread,\"awT\",@progbits\n",
		"\t.section .tbss.per_thread_zero,\"awT\",@nobits\n",
		"\t.section .rodata.str,\"a\",@progbits\n",
		"\t.section .myro,\"a\",@progbits\n"
	};
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct ir_symbol *symbol;
	struct ir_data *data;
	uint32_t number;
	uint32_t zero;
	size_t index;

	/* One function or object of every kind of section, and one of each that names its own. */
	start_module(&module, &diag, &zc_target_x86_64);
	module.function_sections = 1;
	module.data_sections = 1;
	add_function(&module, "fn");
	number = add_function(&module, "local_fn");
	ir_symbol_at(&module, number)->linkage = IR_LINK_INTERNAL;
	number = add_function(&module, "named_fn");
	ir_symbol_at(&module, number)->section = ".init_text";

	number = add_object(&module, "constant", 4, 4, four);
	ir_symbol_at(&module, number)->read_only = 1;

	zero = add_object(&module, "zero", 16, 8, NULL);
	number = add_object(&module, "table", 8, 8, pointer);
	symbol = ir_symbol_at(&module, number);
	symbol->read_only = 1;
	data = symbol->data;
	ir_data_add_reloc(&module, data, 0, zero, 0);

	add_object(&module, "counter", 4, 4, four);

	number = add_object(&module, "per_thread", 4, 4, four);
	ir_symbol_at(&module, number)->thread_local = 1;
	number = add_object(&module, "per_thread_zero", 4, 4, NULL);
	ir_symbol_at(&module, number)->thread_local = 1;

	number = add_object(&module, ".str.0", 4, 1, text);
	symbol = ir_symbol_at(&module, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 1;
	symbol->string_literal = 1;

	number = add_object(&module, "named_ro", 4, 4, four);
	symbol = ir_symbol_at(&module, number);
	symbol->section = ".myro";
	symbol->read_only = 1;

	/* Each section line is in the text of the module. */
	zc_buf_init(&out);
	emit_all(&module, &out);
	zc_buf_putc(&out, 0);
	for (index = 0; index < ZC_COUNTOF(expected); index++) {
		if (strstr((const char *)out.data, expected[index]) == NULL)
			printf("  missing: %s", expected[index]);
		CHECK(strstr((const char *)out.data, expected[index]) != NULL);
	}
	CHECK(strstr((const char *)out.data, ".myro.") == NULL);
	CHECK(strstr((const char *)out.data, ".init_text.") == NULL);
	CHECK(strstr((const char *)out.data, ".rodata.str.") == NULL);
	zc_buf_free(&out);

	/* With a fixed position the table is in .rodata, still under its own name. */
	module.fixed_address = 1;
	zc_buf_init(&out);
	number = ir_symbol_find(&module, "table");
	cg_emit_data(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.section .rodata.table,\"a\",@progbits\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);

	/* The two options act alone: functions without data, data without functions. */
	start_module(&module, &diag, &zc_target_x86_64);
	module.function_sections = 1;
	add_function(&module, "fn");
	add_object(&module, "counter", 4, 4, four);
	zc_buf_init(&out);
	emit_all(&module, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.section .text.fn,") != NULL);
	CHECK(strstr((const char *)out.data, "\t.data\n") != NULL);
	zc_buf_free(&out);

	module.function_sections = 0;
	module.data_sections = 1;
	zc_buf_init(&out);
	emit_all(&module, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.text\n") != NULL);
	CHECK(strstr((const char *)out.data, "\t.section .data.counter,") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks tls type marker. */
static void
test_tls_type_marker(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	uint32_t number;
	static const unsigned char four[4] = { 1, 0, 0, 0 };

	/* A thread-local object is typed as a TLS object and an ordinary one as an object. */
	start_module(&module, &diag, &zc_target_x86_64);
	number = add_object(&module, "tdata", 4, 4, four);
	ir_symbol_at(&module, number)->thread_local = 1;
	add_object(&module, "plain", 4, 4, four);
	zc_buf_init(&out);
	cg_emit_data(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.type tdata, @tls_object\n") != NULL);
	CHECK(strstr((const char *)out.data, "\t.section .tdata,\"awT\",@progbits\n") != NULL);
	CHECK(strstr((const char *)out.data, "@object") == NULL);
	zc_buf_reset(&out);
	cg_emit_data(&module, number + 1, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.type plain, @object\n") != NULL);
	CHECK(strstr((const char *)out.data, "tls") == NULL);
	zc_buf_free(&out);
	ir_module_free(&module);

	/* The riscv64 target spells the marker like x86_64. */
	start_module(&module, &diag, &zc_target_riscv64);
	number = add_object(&module, "tdata", 4, 4, four);
	ir_symbol_at(&module, number)->thread_local = 1;
	zc_buf_init(&out);
	cg_emit_data(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.type tdata, @tls_object\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks data bytes and zero runs. */
static void
test_data_bytes_and_zero_runs(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct zc_buf expected;
	struct ir_symbol *symbol;
	struct ir_data *data;
	unsigned char bytes[64];
	uint32_t zeros;
	uint32_t mixed;
	uint32_t long_line;
	uint32_t number;
	unsigned position;

	/* Objects of every shape of bytes: all zero, long zero runs between other bytes, more than one line of bytes, a zero run just below and at the length where it becomes a .zero line. */
	start_module(&module, &diag, &zc_target_x86_64);
	memset(bytes, 0, sizeof(bytes));
	zeros = add_object(&module, "zeros", 40, 8, bytes);

	memset(bytes, 0, sizeof(bytes));
	bytes[0] = 0x01;
	bytes[1] = 0x02;
	bytes[2] = 0x03;
	bytes[3] = 0x04;
	bytes[24] = 0xaa;
	bytes[25] = 0xbb;
	bytes[26] = 0xcc;
	mixed = add_object(&module, "mixed", 40, 8, bytes);

	for (position = 0;
	     position < 20;
	     position++)
		bytes[position] = (unsigned char)(position + 1);

	long_line = add_object(&module, "long_line", 20, 1, bytes);

	memset(bytes, 0, sizeof(bytes));
	bytes[0] = 0x01;
	bytes[16] = 0x02;
	bytes[33] = 0x03;
	add_object(&module, "runs", 34, 1, bytes);

	/* Four objects whose pointer words are written in an order other than their offsets; they stay in the order of the offsets in the text. */
	memset(bytes, 0, sizeof(bytes));
	number = add_object(&module, "relocs", 40, 8, bytes);
	symbol = ir_symbol_at(&module, number);
	data = symbol->data;
	data->bytes.data[24] = 0xde;
	data->bytes.data[25] = 0xad;
	data->bytes.data[26] = 0xbe;
	data->bytes.data[27] = 0xef;
	ir_data_add_reloc(&module, data, 16, long_line, -4);
	ir_data_add_reloc(&module, data, 0, mixed, 0);
	ir_data_add_reloc(&module, data, 32, zeros, 16);
	ir_data_add_reloc(&module, data, 8, zeros, 8);

	memset(bytes, 0, sizeof(bytes));
	number = add_object(&module, "pad", 40, 8, bytes);
	symbol = ir_symbol_at(&module, number);
	ir_data_add_reloc(&module, symbol->data, 24, mixed, 0);

	memset(bytes, 0, sizeof(bytes));
	memcpy(bytes, "hello", 6);
	number = add_object(&module, "msg", 6, 1, bytes);
	symbol = ir_symbol_at(&module, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->read_only = 1;
	symbol->string_literal = 1;

	add_object(&module, "empty_bss", 8, 8, NULL);

	/* The text is the hand-written one. */
	zc_buf_init(&out);
	zc_buf_init(&expected);
	emit_all(&module, &out);
	CHECK_I64(read_expected("data.s", &expected), 0);
	check_text(&out, &expected);
	zc_buf_free(&out);
	zc_buf_free(&expected);
	ir_module_free(&module);
}

/* Checks data relocs. */
static void
test_data_relocs(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct ir_data *data;
	unsigned char bytes[24];
	uint32_t target;
	uint32_t holder;

	/* An address, the address plus eight and the address minus four, each as one pointer word in its place. */
	start_module(&module, &diag, &zc_target_x86_64);
	memset(bytes, 0, sizeof(bytes));
	target = add_object(&module, "target", 8, 8, NULL);
	holder = add_object(&module, "holder", 24, 8, bytes);
	data = ir_symbol_at(&module, holder)->data;
	ir_data_add_reloc(&module, data, 0, target, 0);
	ir_data_add_reloc(&module, data, 8, target, 8);
	ir_data_add_reloc(&module, data, 16, target, -4);
	zc_buf_init(&out);
	cg_emit_data(&module, holder, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data,
		  "\t.data\n"
		  "\t.globl holder\n"
		  "\t.type holder, @object\n"
		  "\t.p2align 3\n"
		  "holder:\n"
		  "\t.quad target\n"
		  "\t.quad target+8\n"
		  "\t.quad target-4\n"
		  "\t.size holder, 24\n");
	zc_buf_free(&out);
	ir_module_free(&module);

	/* The smallest addend is written with its magnitude, not negated. */
	start_module(&module, &diag, &zc_target_x86_64);
	memset(bytes, 0, sizeof(bytes));
	target = add_object(&module, "target", 8, 8, NULL);
	holder = add_object(&module, "holder", 8, 8, bytes);
	data = ir_symbol_at(&module, holder)->data;
	ir_data_add_reloc(&module, data, 0, target, (-9223372036854775807L) - 1);
	zc_buf_init(&out);
	cg_emit_data(&module, holder, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.quad target-9223372036854775808\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks that a pointer word is .long on a target whose pointers are four bytes and .quad on the others, and that the bytes are written as they are. */
static void
test_data_relocs_pointer_size(void)
{
	/* Two bytes, a pointer, a pointer plus eight, two bytes, a pointer minus four; the bytes are in the order of the target and are never turned over. */
	static const unsigned char image[] = {
		0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0x03, 0x04, 0, 0, 0, 0
	};
	static const unsigned char image64[] = {
		0x01, 0x02, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x03, 0x04
	};
	static const struct zc_target *const targets32[] = { &zc_target_i386, &zc_target_ppc32, &zc_target_m68k };
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct ir_data *data;
	uint32_t target;
	uint32_t holder;
	size_t index;

	/* Four-byte pointers at offsets 2, 6 and 12 of a 16-byte image. */
	for (index = 0; index < ZC_COUNTOF(targets32); index++) {
		start_module(&module, &diag, targets32[index]);
		target = add_object(&module, "target", 4, 4, NULL);
		holder = add_object(&module, "holder", sizeof(image), 4, image);
		data = ir_symbol_at(&module, holder)->data;
		ir_data_add_reloc(&module, data, 2, target, 0);
		ir_data_add_reloc(&module, data, 6, target, 8);
		ir_data_add_reloc(&module, data, 12, target, -4);
		zc_buf_init(&out);
		cg_emit_data(&module, holder, &out);
		zc_buf_putc(&out, 0);
		CHECK_STR((const char *)out.data,
			  "\t.data\n"
			  "\t.globl holder\n"
			  "\t.type holder, @object\n"
			  "\t.p2align 2\n"
			  "holder:\n"
			  "\t.byte 0x01,0x02\n"
			  "\t.long target\n"
			  "\t.long target+8\n"
			  "\t.byte 0x03,0x04\n"
			  "\t.long target-4\n"
			  "\t.size holder, 16\n");
		zc_buf_free(&out);
		ir_module_free(&module);
	}

	/* A pointer of eight bytes on a big-endian target is still .quad, with its two bytes before and after. */
	start_module(&module, &diag, &zc_target_ppc64);
	target = add_object(&module, "target", 8, 8, NULL);
	holder = add_object(&module, "holder", sizeof(image64), 8, image64);
	data = ir_symbol_at(&module, holder)->data;
	ir_data_add_reloc(&module, data, 2, target, 0);
	ir_data_add_reloc(&module, data, 10, target, 8);
	zc_buf_init(&out);
	cg_emit_data(&module, holder, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "\t.byte 0x01,0x02\n\t.quad target\n\t.quad target+8\n") != NULL);
	CHECK(strstr((const char *)out.data, ".long") == NULL);
	zc_buf_free(&out);
	ir_module_free(&module);

	/* A pointer word that fills the whole image has nothing before or after it. */
	start_module(&module, &diag, &zc_target_i386);
	target = add_object(&module, "target", 4, 4, NULL);
	holder = add_object(&module, "holder", 4, 4, image);
	data = ir_symbol_at(&module, holder)->data;
	ir_data_add_reloc(&module, data, 0, target, 0);
	zc_buf_init(&out);
	cg_emit_data(&module, holder, &out);
	zc_buf_putc(&out, 0);
	CHECK(strstr((const char *)out.data, "holder:\n\t.long target\n\t.size holder, 4\n") != NULL);
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks linkage directives. */
static void
test_linkage_directives(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct zc_buf expected;
	struct ir_symbol *symbol;
	uint32_t number;

	/* Functions and objects of every linkage: global, weak, hidden, protected, internal visibility, and internal linkage with the visibility ignored. */
	start_module(&module, &diag, &zc_target_x86_64);
	add_function(&module, "g_func");
	number = add_function(&module, "w_func");
	ir_symbol_at(&module, number)->weak = 1;

	number = add_object(&module, "h_obj", 4, 4, NULL);
	ir_symbol_at(&module, number)->visibility = ZC_STV_HIDDEN;

	number = add_object(&module, "p_obj", 4, 4, NULL);
	ir_symbol_at(&module, number)->visibility = ZC_STV_PROTECTED;

	number = add_object(&module, "i_obj", 4, 4, NULL);
	ir_symbol_at(&module, number)->visibility = ZC_STV_INTERNAL;

	number = add_object(&module, "l_obj", 4, 4, NULL);
	symbol = ir_symbol_at(&module, number);
	symbol->linkage = IR_LINK_INTERNAL;
	symbol->visibility = ZC_STV_HIDDEN;

	number = add_object(&module, "w_obj", 4, 4, NULL);
	ir_symbol_at(&module, number)->weak = 1;

	number = add_object(&module, "wh_obj", 4, 4, NULL);
	symbol = ir_symbol_at(&module, number);
	symbol->weak = 1;
	symbol->visibility = ZC_STV_HIDDEN;

	/* An undefined weak function is a .weak line and an undefined ordinary one is nothing; a visibility is a line of its own. */
	number = ir_symbol_get(&module, "ext_weak", IR_SYM_FUNCTION);
	ir_symbol_at(&module, number)->weak = 1;
	ir_symbol_get(&module, "ext_plain", IR_SYM_FUNCTION);
	number = ir_symbol_get(&module, "ext_hidden", IR_SYM_FUNCTION);
	ir_symbol_at(&module, number)->visibility = ZC_STV_HIDDEN;
	number = ir_symbol_get(&module, "ext_protected", IR_SYM_OBJECT);
	symbol = ir_symbol_at(&module, number);
	symbol->weak = 1;
	symbol->visibility = ZC_STV_PROTECTED;

	/* The text is the hand-written one. */
	zc_buf_init(&out);
	zc_buf_init(&expected);
	emit_all(&module, &out);
	CHECK_I64(read_expected("linkage.s", &expected), 0);
	check_text(&out, &expected);
	zc_buf_free(&out);
	zc_buf_free(&expected);
	ir_module_free(&module);
}

/* Checks block label. */
static void
test_block_label(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	uint32_t number;

	/* A block's label is .L, the function's symbol number, a dot and the block number; it is a name, with no colon. */
	start_module(&module, &diag, &zc_target_x86_64);
	zc_buf_init(&out);
	cg_emit_block_label(&module, 12, 3, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, ".L12.3");
	zc_buf_reset(&out);
	cg_emit_block_label(&module, 0, 0, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, ".L0.0");
	zc_buf_reset(&out);
	cg_emit_block_label(&module, 4000, 123456, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, ".L4000.123456");

	/* A symbol's name is looked up by its number plus one. */
	number = add_function(&module, "some_function");
	zc_buf_reset(&out);
	cg_emit_symbol_name(&module, number + 1, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, "some_function");
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks local label. */
static void
test_local_label(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;

	/* A function-local label has a kind letter between the dot and the number, so it cannot be a block's label. */
	start_module(&module, &diag, &zc_target_x86_64);
	zc_buf_init(&out);
	cg_emit_local_label(&module, 12, 'j', 0, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, ".L12.j0");
	zc_buf_reset(&out);
	cg_emit_local_label(&module, 12, 't', 17, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data, ".L12.t17");
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks arm64 type marker. */
static void
test_arm64_type_marker(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	uint32_t number;
	static const unsigned char eight[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };

	/* On arm64 the type words after .type and .section start with %, since the assembler reads @ as the start of a comment. */
	start_module(&module, &diag, &zc_target_arm64);
	number = add_function(&module, "f");
	zc_buf_init(&out);
	emit_one(&module, number, &out);
	number = add_object(&module, "o", 8, 8, eight);
	ir_symbol_at(&module, number)->read_only = 1;
	emit_one(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data,
		  "\t.text\n"
		  "\t.globl f\n"
		  "\t.type f, %function\n"
		  "\t.p2align 4\n"
		  "f:\n"
		  "\t.size f, .-f\n"
		  "\t.section .rodata,\"a\",%progbits\n"
		  "\t.globl o\n"
		  "\t.type o, %object\n"
		  "\t.p2align 3\n"
		  "o:\n"
		  "\t.byte 0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08\n"
		  "\t.size o, 8\n");

	/* A thread-local zero-filled object is a no-bits section with the TLS flag and a zero-filled ordinary one is the short .bss. */
	number = add_object(&module, "t", 4, 4, NULL);
	ir_symbol_at(&module, number)->thread_local = 1;
	zc_buf_reset(&out);
	emit_one(&module, number, &out);
	number = add_object(&module, "z", 4, 4, NULL);
	emit_one(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data,
		  "\t.section .tbss,\"awT\",%nobits\n"
		  "\t.globl t\n"
		  "\t.type t, %tls_object\n"
		  "\t.p2align 2\n"
		  "t:\n"
		  "\t.zero 4\n"
		  "\t.size t, 4\n"
		  "\t.bss\n"
		  "\t.globl z\n"
		  "\t.type z, %object\n"
		  "\t.p2align 2\n"
		  "z:\n"
		  "\t.zero 4\n"
		  "\t.size z, 4\n");
	zc_buf_free(&out);
	ir_module_free(&module);
}

/* Checks that an alias is its linkage, its type and a .set of its target. */
static void
test_alias(void)
{
	struct ir_module module;
	struct zc_diag diag;
	struct zc_buf out;
	struct ir_symbol *symbol;
	uint32_t number;

	/* A function alias and an object alias of the x86_64 target: global, weak with hidden visibility, and internal linkage. */
	start_module(&module, &diag, &zc_target_x86_64);
	add_function(&module, "target_func");
	add_object(&module, "target_obj", 4, 4, NULL);
	number = ir_symbol_get(&module, "alias_func", IR_SYM_FUNCTION);
	ir_symbol_at(&module, number)->alias = "target_func";
	zc_buf_init(&out);
	emit_one(&module, number, &out);
	number = ir_symbol_get(&module, "alias_obj", IR_SYM_OBJECT);
	symbol = ir_symbol_at(&module, number);
	symbol->alias = "target_obj";
	symbol->weak = 1;
	symbol->visibility = ZC_STV_HIDDEN;
	emit_one(&module, number, &out);
	number = ir_symbol_get(&module, "alias_local", IR_SYM_FUNCTION);
	symbol = ir_symbol_at(&module, number);
	symbol->alias = "target_func";
	symbol->linkage = IR_LINK_INTERNAL;
	emit_one(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data,
		  "\t.globl alias_func\n"
		  "\t.type alias_func, @function\n"
		  "\t.set alias_func, target_func\n"
		  "\t.weak alias_obj\n"
		  "\t.hidden alias_obj\n"
		  "\t.type alias_obj, @object\n"
		  "\t.set alias_obj, target_obj\n"
		  "\t.type alias_local, @function\n"
		  "\t.set alias_local, target_func\n");
	zc_buf_free(&out);
	ir_module_free(&module);

	/* On arm64 the type word starts with %. */
	start_module(&module, &diag, &zc_target_arm64);
	add_function(&module, "t");
	number = ir_symbol_get(&module, "a", IR_SYM_FUNCTION);
	ir_symbol_at(&module, number)->alias = "t";
	zc_buf_init(&out);
	emit_one(&module, number, &out);
	zc_buf_putc(&out, 0);
	CHECK_STR((const char *)out.data,
		  "\t.globl a\n"
		  "\t.type a, %function\n"
		  "\t.set a, t\n");
	zc_buf_free(&out);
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
	test_section_choice();
	test_fixed_address_constants();
	test_own_sections();
	test_tls_type_marker();
	test_data_bytes_and_zero_runs();
	test_data_relocs();
	test_data_relocs_pointer_size();
	test_linkage_directives();
	test_block_label();
	test_local_label();
	test_arm64_type_marker();
	test_alias();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_cg_emit");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
