/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of assembler symbols and fixups.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"

/*
 * One assembly run: the object it built, the diagnostics it wrote to a
 * stream the test can read back, and the status as_assemble_ops returned.
 */
struct run {
	struct zc_obj obj;
	struct zc_diag diag;
	FILE *stream;
	int status;
};

/* Assembles text with an operation table into result. */
static void
run_with(
	struct run *result,
	const struct as_target_ops *ops,
	const char *text)
{
	/* Starts diagnostics that write to a stream the test reads back. */
	result->stream = tmpfile();
	zc_diag_init(&result->diag, "as", result->stream);

	/* Assembles the text into a fresh object. */
	zc_obj_init(&result->obj, ops->target);
	result->status = as_assemble_ops("t.s", text, strlen(text), ops->target, ops, &result->obj, &result->diag);
}

/* Assembles text with the toy target (which borrows the x86_64 description). */
static void
run_toy(
	struct run *result,
	const char *text)
{
	run_with(result, &as_toy_ops, text);
}

/* Frees what a run holds. */
static void
run_free(
	struct run *result)
{
	zc_obj_free(&result->obj);
	fclose(result->stream);
}

/* Tells whether the diagnostics of a run contain the text: 1 or 0. */
static int
run_said(
	struct run *result,
	const char *needle)
{
	char buffer[8192];
	size_t count;
	const char *found;

	/* Reads back everything written so far. */
	fflush(result->stream);
	rewind(result->stream);
	count = fread(buffer, 1, sizeof(buffer) - 1, result->stream);
	buffer[count] = '\0';
	fseek(result->stream, 0, SEEK_END);

	/* Looks for the text. */
	found = strstr(buffer, needle);
	if (found == NULL)
		return 0;

	/* Succeeded: the text is in the messages. */
	return 1;
}

/* Returns the section called name, or NULL. */
static const struct zc_obj_section *
run_section(
	struct run *result,
	const char *name)
{
	uint32_t index;

	index = zc_obj_find_section(&result->obj, name);
	if (index == ZC_OBJ_NONE)
		return NULL;

	/* Succeeded: the section. */
	return zc_obj_section_at(&result->obj, index);
}

/* Returns the symbol called name, or NULL. */
static const struct zc_obj_symbol *
run_symbol(
	struct run *result,
	const char *name)
{
	uint32_t index;

	index = zc_obj_find_symbol(&result->obj, name);
	if (index == ZC_OBJ_NONE)
		return NULL;

	/* Succeeded: the symbol. */
	return zc_obj_symbol_at(&result->obj, index);
}

/* Returns the relocation index of a section, or NULL. */
static const struct zc_obj_reloc *
section_reloc(
	const struct zc_obj_section *section,
	size_t index)
{
	/* A section with fewer relocations has none at the index. */
	if (index >= section->relocs.count)
		return NULL;

	/* Succeeded: the relocation. */
	return zc_vec_at(&section->relocs, index);
}

/* Checks that a section of a finished run holds exactly the bytes. */
static void
expect_bytes(
	struct run *result,
	const char *name,
	const unsigned char *expected,
	size_t size)
{
	const struct zc_obj_section *section;

	section = run_section(result, name);
	CHECK(section != NULL);
	if (section == NULL)
		return;
	CHECK_U64(section->data.length, size);
	if (section->data.length == size && size > 0)
		CHECK_MEM(section->data.data, expected, size);
}

/* Checks that assembling text fails with a message containing needle. */
static void
expect_failure(
	const char *source,
	const char *needle)
{
	struct run result;
	int said;

	run_toy(&result, source);
	CHECK_I64(result.status, -1);
	said = run_said(&result, needle);
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks a relocation against a named symbol. */
static void
expect_reloc(
	struct run *result,
	const char *section_name,
	size_t index,
	uint64_t offset,
	uint32_t type,
	const char *symbol_name,
	int64_t addend)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;

	section = run_section(result, section_name);
	CHECK(section != NULL);
	if (section == NULL)
		return;
	reloc = section_reloc(section, index);
	CHECK(reloc != NULL);
	if (reloc == NULL)
		return;
	CHECK_U64(reloc->offset, offset);
	CHECK_U64(reloc->type, type);
	CHECK_I64(reloc->addend, addend);
	symbol = zc_obj_symbol_at(&result->obj, reloc->symbol);
	CHECK_STR(symbol->name, symbol_name);
}

/* Checks a relocation against the section symbol of a section. */
static void
expect_reloc_section(
	struct run *result,
	const char *section_name,
	size_t index,
	uint64_t offset,
	uint32_t type,
	const char *target_name,
	int64_t addend)
{
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	uint32_t target_index;

	section = run_section(result, section_name);
	CHECK(section != NULL);
	if (section == NULL)
		return;
	reloc = section_reloc(section, index);
	CHECK(reloc != NULL);
	if (reloc == NULL)
		return;
	CHECK_U64(reloc->offset, offset);
	CHECK_U64(reloc->type, type);
	CHECK_I64(reloc->addend, addend);

	/* The symbol is the nameless section symbol of the target section. */
	symbol = zc_obj_symbol_at(&result->obj, reloc->symbol);
	target_index = zc_obj_find_section(&result->obj, target_name);
	CHECK_U64(symbol->type, ZC_STT_SECTION);
	CHECK_U64(symbol->binding, ZC_STB_LOCAL);
	CHECK_U64(symbol->section, target_index);
	CHECK_STR(symbol->name, "");
}

/* Checks the binding, section and value of a symbol. */
static void
expect_symbol(
	struct run *result,
	const char *name,
	unsigned binding,
	uint32_t section,
	uint64_t value)
{
	const struct zc_obj_symbol *symbol;

	symbol = run_symbol(result, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return;
	CHECK_U64(symbol->binding, binding);
	CHECK_U64(symbol->section, section);
	CHECK_U64(symbol->value, value);
}

/* Checks sym local resolution. */
static void
test_sym_local_resolution(void)
{
	static const unsigned char forward[] = { 0, 5, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
	static const unsigned char backward[] = { 0, 0, 0xfa, 0xff, 0xff, 0xff };
	struct run result;

	/* A PC-relative reference to a label of the same section is a value, not a relocation:
	 * the nop is at 0, the field at 1 to 4, the label at 10, so the value is 10 - 4 - 1 = 5. */
	run_toy(&result, "t.nop\nt.rel32 L\n.byte 0,0,0,0,0\nL: t.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", forward, sizeof(forward));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	expect_symbol(&result, "L", ZC_STB_LOCAL, 1, 10);
	run_free(&result);

	/* The assembler's own labels work the same and are not written to the symbol table. */
	run_toy(&result, "t.nop\nt.rel32 .Lend\n.byte 0,0,0,0,0\n.Lend: t.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", forward, sizeof(forward));
	CHECK(run_symbol(&result, ".Lend") == NULL);
	run_free(&result);

	/* A label behind the field gives a negative value: 0 - 4 - 2 = -6. */
	run_toy(&result, "L2: t.nop\nt.nop\nt.rel32 L2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", backward, sizeof(backward));
	run_free(&result);
}

/* Checks that a difference of two labels of one section is written when the field holds a difference. */
static void
test_sym_difference_flag(void)
{
	static const unsigned char forward[] = { 0, 7, 0, 0, 0, 0, 0, 0 };
	static const unsigned char backward[] = { 0, 0, 0, 0, 0xfd, 0xff, 0xff, 0xff };
	struct run result;

	/* The label 1 is at 0 and the label 2 at 7, so 2f - 1b is 7, and there is no relocation. */
	run_toy(&result, "1: t.nop\nt.reldiff 2f-1b\n.byte 0,0\n2: t.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", forward, sizeof(forward));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	run_free(&result);

	/* A difference that is negative is written as a negative value: 0 - 3. */
	run_toy(&result, "1: t.nop\n.byte 0,0\n2: t.nop\nt.reldiff 1b-2b\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", backward, sizeof(backward));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	run_free(&result);
}

/* Checks sym global same section relocates. */
static void
test_sym_global_same_section_relocates(void)
{
	static const unsigned char zeros[] = { 0, 0, 0, 0, 0 };
	struct run result;

	/* A global symbol may be replaced when the program is linked, so even here the field is a relocation. */
	run_toy(&result, ".globl g\ng: t.nop\nt.rel32 g\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", zeros, sizeof(zeros));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 1);
	expect_reloc(&result, ".text", 0, 1, 102, "g", -4);
	expect_symbol(&result, "g", ZC_STB_GLOBAL, 1, 0);
	run_free(&result);

	/* A weak symbol too. */
	run_toy(&result, ".weak w\nw: t.nop\nt.rel32 w\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 1, 102, "w", -4);
	run_free(&result);
}

/* Checks sym temporary to section symbol. */
static void
test_sym_temporary_to_section_symbol(void)
{
	struct run result;

	/* A relocation to a local label is written against its section's symbol, with the label's offset in the addend. */
	run_toy(&result, ".data\npad: .quad 0\n.Lx: .long 0\nloc: .long 0\n.text\nt.abs32 .Lx\nt.abs32 .Lx+3\nt.abs32 loc\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".text")->relocs.count, 3);
	expect_reloc_section(&result, ".text", 0, 0, 101, ".data", 8);
	expect_reloc_section(&result, ".text", 1, 4, 101, ".data", 11);
	expect_reloc_section(&result, ".text", 2, 8, 101, ".data", 12);
	CHECK(run_symbol(&result, ".Lx") == NULL);
	expect_symbol(&result, "loc", ZC_STB_LOCAL, 2, 12);
	run_free(&result);
}

/* Checks sym thread-local label keeps its name. */
static void
test_sym_tls_label_keeps_name(void)
{
	struct run result;

	/* A relocation to a local label of a thread-local section names the label, not the section, with the offset left to the symbol. */
	run_toy(&result, ".section .tdata,\"awT\",@progbits\na: .long 1\nb: .long 2\n.text\nt.abs32 a\nt.abs32 b\nt.abs32 b+3\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".text")->relocs.count, 3);
	expect_reloc(&result, ".text", 0, 0, 101, "a", 0);
	expect_reloc(&result, ".text", 1, 4, 101, "b", 0);
	expect_reloc(&result, ".text", 2, 8, 101, "b", 3);
	expect_symbol(&result, "a", ZC_STB_LOCAL, zc_obj_find_section(&result.obj, ".tdata"), 0);
	expect_symbol(&result, "b", ZC_STB_LOCAL, zc_obj_find_section(&result.obj, ".tdata"), 4);
	run_free(&result);

	/* The same in a thread-local section without contents. */
	run_toy(&result, ".section .tbss,\"awT\",@nobits\na: .zero 4\nb: .zero 4\n.text\nt.abs32 a\nt.abs32 b+1\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".text")->relocs.count, 2);
	expect_reloc(&result, ".text", 0, 0, 101, "a", 0);
	expect_reloc(&result, ".text", 1, 4, 101, "b", 1);
	expect_symbol(&result, "b", ZC_STB_LOCAL, zc_obj_find_section(&result.obj, ".tbss"), 4);
	run_free(&result);

	/* A label of an ordinary section next to them is still named by its section's symbol. */
	run_toy(&result, ".section .tdata,\"awT\",@progbits\na: .long 1\n.data\n.quad 0\nd: .long 0\n.text\nt.abs32 a\nt.abs32 d+1\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".text")->relocs.count, 2);
	expect_reloc(&result, ".text", 0, 0, 101, "a", 0);
	expect_reloc_section(&result, ".text", 1, 4, 101, ".data", 9);
	run_free(&result);

	/* An assembler label of a thread-local section that a relocation names is written to the table, one nobody names is not. */
	run_toy(&result, ".section .tdata,\"awT\",@progbits\n.long 0\n.Lt: .long 1\n.Lu: .long 2\n.text\nt.abs32 .Lt+2\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 0, 101, ".Lt", 2);
	expect_symbol(&result, ".Lt", ZC_STB_LOCAL, zc_obj_find_section(&result.obj, ".tdata"), 4);
	CHECK(run_symbol(&result, ".Lu") == NULL);
	run_free(&result);

	/* A global symbol of a thread-local section is named itself, as before. */
	run_toy(&result, ".section .tdata,\"awT\",@progbits\n.globl g\n.long 0\ng: .long 1\n.text\nt.abs32 g\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 0, 101, "g", 0);
	expect_symbol(&result, "g", ZC_STB_GLOBAL, zc_obj_find_section(&result.obj, ".tdata"), 4);
	run_free(&result);
}

/* Checks sym mergeable label keeps its name when there is an addend. */
static void
test_sym_mergeable_label_keeps_name(void)
{
	struct run result;
	uint32_t strings;

	/* With an addend, which a PC-relative field always has, the relocation names the label; without one it names the section. */
	run_toy(&result,
		".section .rodata.str1.1,\"aMS\",@progbits,1\n.La: .asciz \"abc\"\n.Lb: .asciz \"xyz\"\nn: .asciz \"n\"\n.Lc: .asciz \"c\"\n.Lu: .asciz \"u\"\n"
		".text\nt.rel32 .Lb\nt.abs32 .Lb+1\nt.abs32 .Lb\nt.abs32 n+1\nt.abs32 n\nt.abs32 .Lc\n");
	CHECK_I64(result.status, 0);
	strings = zc_obj_find_section(&result.obj, ".rodata.str1.1");
	CHECK_U64(run_section(&result, ".text")->relocs.count, 6);
	expect_reloc(&result, ".text", 0, 0, 102, ".Lb", -4);
	expect_reloc(&result, ".text", 1, 4, 101, ".Lb", 1);
	expect_reloc_section(&result, ".text", 2, 8, 101, ".rodata.str1.1", 4);
	expect_reloc(&result, ".text", 3, 12, 101, "n", 1);
	expect_reloc_section(&result, ".text", 4, 16, 101, ".rodata.str1.1", 8);
	expect_reloc_section(&result, ".text", 5, 20, 101, ".rodata.str1.1", 10);
	expect_symbol(&result, ".Lb", ZC_STB_LOCAL, strings, 4);
	CHECK(run_symbol(&result, ".La") == NULL);
	CHECK(run_symbol(&result, ".Lc") == NULL);
	CHECK(run_symbol(&result, ".Lu") == NULL);
	run_free(&result);

	/* Mergeable constants are the same, whether the label comes before its use or after. */
	run_toy(&result,
		".text\nt.rel32 .Lk\n.section .rodata.cst4,\"aM\",@progbits,4\n.long 5\n.Lk: .long 6\n"
		".data\n.long .Lk-.\n.long .Lk+4-.\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 0, 102, ".Lk", -4);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 2);
	expect_reloc_section(&result, ".data", 0, 0, 114, ".rodata.cst4", 4);
	expect_reloc(&result, ".data", 1, 4, 114, ".Lk", 4);
	run_free(&result);

	/* A difference from a label before the place has the distance between them as its addend. */
	run_toy(&result, ".section .rodata.cst4,\"aM\",@progbits,4\n.long 5\n.Lk: .long 6\n.data\n.Lo: .long 0\n.long .Lk-.Lo\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".data", 0, 4, 114, ".Lk", 4);
	run_free(&result);

	/* A name set to a place in the section is named itself too. */
	run_toy(&result,
		".section .rodata.cst4,\"aM\",@progbits,4\n.long 5\n.Lk: .long 6\n.set .Ls, .Lk\n.text\nt.rel32 .Ls\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 0, 102, ".Ls", -4);
	run_free(&result);
}

/* Checks sym keep symbol. */
static void
test_sym_keep_symbol(void)
{
	struct run result;

	/* A fixup that asks for its symbol keeps even an assembler label in the table, as a local. */
	run_toy(&result, ".data\n.quad 0\n.Lk: .long 0\n.Ln: .long 0\n.text\nt.keep .Lk\nt.abs32 .Ln\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 0, 103, ".Lk", 0);
	expect_symbol(&result, ".Lk", ZC_STB_LOCAL, 2, 8);
	expect_reloc_section(&result, ".text", 1, 4, 101, ".data", 12);
	CHECK(run_symbol(&result, ".Ln") == NULL);
	run_free(&result);
}

/* Checks sym local fixup kept by target. */
static void
test_sym_local_fixup_kept_by_target(void)
{
	static const unsigned char zeros[] = { 0, 0, 0, 0, 0 };
	struct run result;

	/* The target answers 1 for a type it wants as a relocation: the bytes stay zero and the section symbol is named. */
	run_toy(&result, "a: t.nop\nt.relkeep a\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", zeros, sizeof(zeros));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 1);
	expect_reloc_section(&result, ".text", 0, 1, 104, ".text", -4);
	run_free(&result);

	/* A label ahead of the field is the same, with its offset in the addend: 4 - 4 = 0. */
	run_toy(&result, "t.relkeep b\nb: t.nop\n");
	CHECK_I64(result.status, 0);
	expect_reloc_section(&result, ".text", 0, 0, 104, ".text", 0);
	run_free(&result);
}

/* Checks sym constant fixup range. */
static void
test_sym_constant_fixup_range(void)
{
	static const unsigned char in_range[] = { 0xff, 0x80, 0xff, 0xff, 0xff, 0xff };
	struct run result;

	/* Constants at the ends of the range are written. */
	run_toy(&result, "t.abs8 255\nt.abs8 -128\nt.abs32 4294967295\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", in_range, sizeof(in_range));
	run_free(&result);

	/* The target's range check refuses the others. */
	expect_failure("t.abs8 300\n", "does not fit");
	expect_failure("t.abs8 256\n", "does not fit");
	expect_failure("t.abs8 -129\n", "does not fit");
	expect_failure("t.abs32 4294967296\n", "does not fit");

	/* A PC-relative field with no symbol is an error of the assembler. */
	expect_failure("t.rel32 5\n", "absolute value in a PC-relative field");
	expect_failure("1: t.nop\nt.rel32 2f-1b\n2: t.nop\n", "absolute value in a PC-relative field");
	expect_failure("t.relkeep 7\n", "absolute value in a PC-relative field");
}

/* Checks sym numeric labels. */
static void
test_sym_numeric_labels(void)
{
	static const unsigned char expected[] = {
		0,
		0xfb, 0xff, 0xff, 0xff,
		0, 0, 0, 0,
		0,
		0xfb, 0xff, 0xff, 0xff
	};
	struct run result;

	/* The same number is defined three times; "b" is the last definition before, "f" the first after. */
	run_toy(&result, "1: t.nop\nt.rel32 1b\nt.rel32 1f\n1: t.nop\nt.rel32 1b\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, sizeof(expected));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	CHECK(run_symbol(&result, ".L1$0") == NULL);
	CHECK(run_symbol(&result, ".L1$1") == NULL);
	run_free(&result);

	/* Label 0 is a label like any, and two numbers do not mix. */
	run_toy(&result, "0: 1: t.nop\nt.rel32 0b\nt.rel32 1b\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".text")->data.length, 9);
	run_free(&result);

	/* A reference with no label before it, and a forward label never defined, are errors. */
	expect_failure("t.rel32 3b\n", "no previous definition");
	expect_failure("t.rel32 4f\nt.nop\n", "undefined local label");
	expect_failure("1: t.nop\nt.rel32 2b\n", "no previous definition");
}

/* Checks sym undefined becomes global. */
static void
test_sym_undefined_becomes_global(void)
{
	struct run result;
	const struct zc_obj_symbol *symbol;

	/* A symbol that is only used is an external reference. */
	run_toy(&result, "t.abs32 ext\n");
	CHECK_I64(result.status, 0);
	symbol = run_symbol(&result, "ext");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
		CHECK_U64(symbol->type, ZC_STT_NOTYPE);
	}
	expect_reloc(&result, ".text", 0, 0, 101, "ext", 0);
	run_free(&result);
}

/* Checks sym weak undefined. */
static void
test_sym_weak_undefined(void)
{
	struct run result;

	/* A weak declaration keeps an undefined symbol weak. */
	run_toy(&result, ".weak w\nt.abs32 w\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "w", ZC_STB_WEAK, ZC_OBJ_UNDEF, 0);
	expect_reloc(&result, ".text", 0, 0, 101, "w", 0);
	run_free(&result);
}

/* Checks sym pc relative data. */
static void
test_sym_pc_relative_data(void)
{
	struct run result;

	/* "S - ." in data is a PC-relative relocation: the addend counts from the place back to ".". */
	run_toy(&result, ".data\n.long 0\n.long ext - .\n.quad ext - . + 8\n.long ext - (. + 4)\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 3);
	expect_reloc(&result, ".data", 0, 4, 114, "ext", 0);
	expect_reloc(&result, ".data", 1, 8, 115, "ext", 8);
	expect_reloc(&result, ".data", 2, 16, 114, "ext", -4);
	run_free(&result);

	/* A local label of another section is named by its section symbol, with its offset added: 1. */
	run_toy(&result, ".text\nt.nop\ntgt: t.nop\n.data\n.long tgt - .\n");
	CHECK_I64(result.status, 0);
	expect_reloc_section(&result, ".data", 0, 0, 114, ".text", 1);
	run_free(&result);
}

/* Checks sym data label difference. */
static void
test_sym_data_label_difference(void)
{
	static const unsigned char backward[] = { 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x01, 0x00, 0x00, 0x00 };
	static const unsigned char forward[] = { 0x01, 0x00, 0x00, 0x00, 0xff, 0xff, 0xff, 0xff, 0x00, 0x00 };
	static const unsigned char quad[] = { 0xd4, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	const struct zc_obj_section *section;
	struct run result;

	/* A difference of two labels of one section is a number, so a backward one is negative: a - b = 0 - 1 = -1 as four bytes, b - a = 1. */
	run_toy(&result, ".text\na: t.nop\nb: t.nop\n.long a-b\n.long b-a\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", backward, sizeof(backward));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	run_free(&result);

	/* The labels may be defined after the directive: g at 8 and f at 9 give f - g = 1 and g - f = -1. */
	run_toy(&result, ".text\n.long f-g\n.long g-f\ng: t.nop\nf: t.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", forward, sizeof(forward));
	CHECK_U64(run_section(&result, ".text")->relocs.count, 0);
	run_free(&result);

	/* A quad takes the whole 64 bits: 0 - 300 is 0xfffffffffffffed4 (little endian d4 fe ff ff ff ff ff ff). */
	run_toy(&result, ".data\na: .space 300\nb: .quad a-b\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	CHECK(section != NULL);
	if (section != NULL && section->data.length == 308)
		CHECK_MEM(section->data.data + 300, quad, sizeof(quad));
	run_free(&result);

	/* One byte takes -128 to 255: 255 and -128 are written, 256 and -129 are errors. */
	run_toy(&result, ".data\na: .space 255\nb: .byte b-a\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	if (section != NULL && section->data.length == 256)
		CHECK_U64(section->data.data[255], 0xff);
	run_free(&result);
	run_toy(&result, ".data\na: .space 128\nb: .byte a-b\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	if (section != NULL && section->data.length == 129)
		CHECK_U64(section->data.data[128], 0x80);
	run_free(&result);
	expect_failure(".data\na: .space 256\nb: .byte b-a\n", "does not fit in 1 bytes");
	expect_failure(".data\na: .space 129\nb: .byte a-b\n", "does not fit in 1 bytes");

	/* Two bytes take -32768 to 65535. */
	run_toy(&result, ".data\na: .space 32768\nb: .short a-b\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	if (section != NULL && section->data.length == 32770) {
		CHECK_U64(section->data.data[32768], 0x00);
		CHECK_U64(section->data.data[32769], 0x80);
	}
	run_free(&result);
	run_toy(&result, ".data\na: .space 65535\nb: .short b-a\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	if (section != NULL && section->data.length == 65537) {
		CHECK_U64(section->data.data[65535], 0xff);
		CHECK_U64(section->data.data[65536], 0xff);
	}
	run_free(&result);
	expect_failure(".data\na: .space 65536\nb: .short b-a\n", "does not fit in 2 bytes");
	expect_failure(".data\na: .space 32769\nb: .short a-b\n", "does not fit in 2 bytes");

	/* A difference with a label of the place's section and a symbol of another section is still a relocation: tgt - lab, with lab at 0 of .data and tgt at 1 of .text, is a PC-relative one against .text with addend 1. */
	run_toy(&result, ".text\nt.nop\ntgt: t.nop\n.data\nlab: .long tgt-lab\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 1);
	expect_reloc_section(&result, ".data", 0, 0, 114, ".text", 1);
	run_free(&result);

	/* A difference whose subtracted label is in another section than the place cannot be represented. */
	expect_failure(".text\nx: t.nop\n.data\ny: .long y-x\n", "different sections");
}

/* Checks sym equated chain and cycle. */
static void
test_sym_equated_chain_and_cycle(void)
{
	static const unsigned char seven[] = { 7 };
	static const unsigned char one[] = { 1 };
	struct run result;

	/* Symbols set to others resolve at the end: a = b + 1 = c + 3, with c at 0. */
	run_toy(&result, ".set a, b+1\n.set b, c+2\nc: t.nop\nt.nop\n.data\n.long a\n.text\nt.abs32 b\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "a", ZC_STB_LOCAL, 1, 3);
	expect_symbol(&result, "b", ZC_STB_LOCAL, 1, 2);
	expect_reloc_section(&result, ".data", 0, 0, 112, ".text", 3);
	expect_reloc_section(&result, ".text", 0, 2, 101, ".text", 2);
	run_free(&result);

	/* A chain that ends in a constant is a constant, even when its end is set later. */
	run_toy(&result, ".set x, y\n.set y, 7\n.data\n.byte x\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", seven, 1);
	expect_symbol(&result, "x", ZC_STB_LOCAL, ZC_OBJ_ABS, 7);
	run_free(&result);

	/* A difference of labels of one section is a constant. */
	run_toy(&result, "a: t.nop\nb: t.nop\n.set d, b-a\n.data\n.byte d\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "d", ZC_STB_LOCAL, ZC_OBJ_ABS, 1);
	run_free(&result);

	/* An equated symbol that is subtracted counts too: d2 = h2 - f2 with f2 = g2 + 2 is 3 - 2 = 1. */
	run_toy(&result, ".set d2, h2-f2\n.set f2, g2+2\ng2: t.nop\nt.nop\nt.nop\nh2: t.nop\n.data\n.byte d2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", one, 1);
	run_free(&result);

	/* Cycles, and symbols set to what is not defined, are errors. */
	expect_failure(".set p, q\n.set q, p\n", "equated symbol cycle");
	expect_failure(".set s, s+1\n", "equated symbol cycle");
	expect_failure(".set u, nowhere+1\n", "undefined symbol");
}

/* Checks sym size eval. */
static void
test_sym_size_eval(void)
{
	struct run result;

	/* A size is evaluated at the end, so it may use symbols that are defined later or set to constants. */
	run_toy(&result, "f: t.nop\nt.nop\n.size f, .-f\ng: .byte 0\n.size g, 8\n.set K, 3\nh: .byte 0\n.size h, K*2\n.size k, end-k\nk: t.nop\nt.nop\nt.nop\nend:\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_symbol(&result, "f")->size, 2);
	CHECK_U64(run_symbol(&result, "g")->size, 8);
	CHECK_U64(run_symbol(&result, "h")->size, 6);
	CHECK_U64(run_symbol(&result, "k")->size, 3);
	run_free(&result);
}

/* Checks sym symbol order. */
static void
test_sym_symbol_order(void)
{
	static const char *const names[] = {
		"", "o.s", "", "", "", "l1", "l2", "g1", "w1", "g2", "ext1", "ext2"
	};
	static const unsigned types[] = {
		ZC_STT_NOTYPE, ZC_STT_FILE, ZC_STT_SECTION, ZC_STT_SECTION, ZC_STT_SECTION,
		ZC_STT_NOTYPE, ZC_STT_NOTYPE, ZC_STT_NOTYPE, ZC_STT_NOTYPE, ZC_STT_NOTYPE, ZC_STT_NOTYPE, ZC_STT_NOTYPE
	};
	static const unsigned bindings[] = {
		ZC_STB_LOCAL, ZC_STB_LOCAL, ZC_STB_LOCAL, ZC_STB_LOCAL, ZC_STB_LOCAL,
		ZC_STB_LOCAL, ZC_STB_LOCAL, ZC_STB_GLOBAL, ZC_STB_WEAK, ZC_STB_GLOBAL, ZC_STB_GLOBAL, ZC_STB_GLOBAL
	};
	const struct zc_obj_symbol *symbol;
	struct zc_buf image;
	struct zc_obj reread;
	struct run result;
	size_t index;
	int status;

	/* The order is the file symbol, the section symbols, the locals, the globals and weak ones, then the undefined references. */
	run_toy(&result,
		".file \"o.s\"\n.globl g1\n.weak w1\nl1: t.nop\n.globl g2\ng1: t.nop\ng2: t.nop\nl2: t.nop\n"
		"t.abs32 ext1\n.Ltemp: t.nop\nt.abs32 ext2\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.symbols.count, ZC_COUNTOF(names));
	for (index = 0;
	     index < ZC_COUNTOF(names) && index < result.obj.symbols.count;
	     index++) {
		symbol = zc_obj_symbol_at(&result.obj, (uint32_t)index);
		CHECK_STR(symbol->name, names[index]);
		CHECK_U64(symbol->type, types[index]);
		CHECK_U64(symbol->binding, bindings[index]);
	}

	/* The object is one the ELF writer accepts, and reading it back gives the same symbols and relocations. */
	zc_buf_init(&image);
	status = zc_elf_write_rel(&result.obj, &image, &result.diag);
	CHECK_I64(status, 0);
	zc_obj_init(&reread, NULL);
	status = zc_elf_read(image.data, image.length, "o.o", &zc_target_x86_64, &reread, &result.diag);
	CHECK_I64(status, 0);
	CHECK_U64(reread.symbols.count, result.obj.symbols.count);
	CHECK_U64(zc_obj_section_at(&reread, 1)->relocs.count, 2);
	zc_obj_free(&reread);
	zc_buf_free(&image);
	run_free(&result);
}

/* Checks sym errors continue. */
static void
test_sym_errors_continue(void)
{
	struct run result;

	/* Every fault is reported once, and the statements around them are assembled. */
	run_toy(&result, "t.nop\n.bogus\nt.abs8 300\nundefined_mnemonic\na: t.nop\na: t.nop\nt.nop\n");
	CHECK_I64(result.status, -1);
	CHECK_U64(result.diag.error_count, 4);
	CHECK_U64(run_section(&result, ".text")->data.length, 4);
	run_free(&result);

	/* Faults from different phases (the statements, the end) are counted together. */
	run_toy(&result, "t.abs32 -foo\n.set c1, c2\n.set c2, c1\n.size z, nothing\nz: t.nop\n");
	CHECK_I64(result.status, -1);
	CHECK_U64(result.diag.error_count, 3);
	run_free(&result);
}

/* Checks keep symbol names. */
static void
test_keep_symbol_names(void)
{
	struct run result;

	/* A kept assembler label keeps its name, and a kept numeric label is named from its number and place. */
	run_toy(&result, ".data\n.quad 0\n1: .long 0\n.Lz: .long 0\n.text\nt.keep 1b\nt.keep .Lz\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, ".L1$0", ZC_STB_LOCAL, 2, 8);
	expect_symbol(&result, ".Lz", ZC_STB_LOCAL, 2, 12);
	expect_reloc(&result, ".text", 0, 0, 103, ".L1$0", 0);
	expect_reloc(&result, ".text", 1, 4, 103, ".Lz", 0);
	run_free(&result);
}

/* Helper: assembles source for target and checks the st_type of symbol name. */
static void
check_sym_type_for(
	const struct zc_target *target,
	const char *source,
	const char *sym_name,
	unsigned expected_type)
{
	struct zc_obj obj;
	struct zc_diag diag;
	uint32_t sym_index;
	const struct zc_obj_symbol *sym;
	FILE *sink;
	int status;

	sink = tmpfile();
	CHECK(sink != NULL);
	zc_diag_init(&diag, "as", sink);
	zc_obj_init(&obj, target);
	status = as_assemble("tls.s", source, strlen(source), target, &obj, &diag);
	CHECK_I64(status, 0);
	if (status == 0) {
		sym_index = zc_obj_find_symbol(&obj, sym_name);
		CHECK(sym_index != ZC_OBJ_NONE);
		if (sym_index != ZC_OBJ_NONE) {
			sym = zc_obj_symbol_at(&obj, sym_index);
			CHECK_U64(sym->type, expected_type);
		}
	}
	zc_obj_free(&obj);
	fclose(sink);
}

/* Checks STT_TLS on SHF_TLS definitions and TLS relocations across all targets, with negative guards. */
static void
test_tls_symbol_types(void)
{
	static const char x64_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\n.type tdef,@object\ntdef:\n\t.long 1\n"
		".globl tdef2\ntdef2:\n\t.long 2\n.type tdef2,@notype\n"
		".text\n"
		"\tmovq text@GOTTPOFF(%rip), %rax\n"
		"\tdata16 leaq tgd@TLSGD(%rip), %rdi\n"
		"\t.word 0x6666\n"
		"\trex64 call __tls_get_addr@PLT\n"
		"\tmovq pgot@GOTPCREL(%rip), %rcx\n"
		".data\n.quad pdata\n.set abs_v, 4\n";
	static const char i386_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\ntdef:\n\t.long 1\n"
		".text\n"
		"\tmovl text@gotntpoff(%ebx), %eax\n"
		"\tleal tgd@tlsgd(,%ebx,1), %eax\n"
		"\tcall ___tls_get_addr@PLT\n"
		"\tmovl pgot@GOT(%ebx), %ecx\n"
		".data\n.long pdata\n";
	static const char a64_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\n.type tdef,%object\ntdef:\n\t.word 1\n"
		".text\n"
		"\tadrp x0, :gottprel:text\n"
		"\tldr x0, [x0, :gottprel_lo12:text]\n"
		"\tadrp x0, :tlsdesc:tdesc\n"
		"\tldr x1, [x0, :tlsdesc_lo12:tdesc]\n"
		"\tadd x0, x0, :tlsdesc_lo12:tdesc\n"
		"\t.tlsdesccall tdesc\n\tblr x1\n"
		"\tadrp x0, :got:pgot\n"
		".data\n.xword pdata\n";
	static const char rv_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\ntdef:\n\t.word 1\n"
		".text\n"
		"\tlui a0, %tprel_hi(tle)\n"
		"\tadd a0, a0, tp, %tprel_add(tle)\n"
		"\taddi a0, a0, %tprel_lo(tle)\n"
		"\tauipc a1, %tls_ie_pcrel_hi(tie)\n"
		"\tauipc a2, %tls_gd_pcrel_hi(tgd)\n"
		"\tcall __tls_get_addr@plt\n"
		".data\n.dword pdata\n";
	static const char ppc32_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\ntdef:\n\t.long 1\n"
		".text\n"
		"\taddis 3, 2, tle@tprel@ha\n"
		"\taddi 3, 3, tle@tprel@l\n"
		"\taddi 3, 30, tgd@got@tlsgd\n"
		"\tbl __tls_get_addr(tgd@tlsgd)@plt\n"
		".data\n.long pdata\n";
	static const char ppc64_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\ntdef:\n\t.long 1\n"
		".text\n"
		"\taddis 3, 13, tle@tprel@ha\n"
		"\taddi 3, 3, tle@tprel@l\n"
		"\taddis 3, 2, tgd@got@tlsgd@ha\n"
		"\taddi 3, 3, tgd@got@tlsgd@l\n"
		"\tbl __tls_get_addr(tgd@tlsgd)\n"
		".data\n.quad pdata\n";
	static const char m68k_src[] =
		".section .tdata,\"awT\",@progbits\n"
		".globl tdef\ntdef:\n\t.long 1\n"
		".text\n"
		"\tmove.l #tle@TLSLE, %d0\n"
		".data\n.long pdata\n";

	/* x86_64: TLS def (overrides .type), TLS refs, and 3 negative guards. */
	check_sym_type_for(&zc_target_x86_64, x64_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_x86_64, x64_src, "tdef2", ZC_STT_TLS);
	check_sym_type_for(&zc_target_x86_64, x64_src, "text", ZC_STT_TLS);
	check_sym_type_for(&zc_target_x86_64, x64_src, "tgd", ZC_STT_TLS);
	check_sym_type_for(&zc_target_x86_64, x64_src, "__tls_get_addr", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_x86_64, x64_src, "pgot", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_x86_64, x64_src, "pdata", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_x86_64, x64_src, "abs_v", ZC_STT_NOTYPE);

	/* i386 */
	check_sym_type_for(&zc_target_i386, i386_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_i386, i386_src, "text", ZC_STT_TLS);
	check_sym_type_for(&zc_target_i386, i386_src, "tgd", ZC_STT_TLS);
	check_sym_type_for(&zc_target_i386, i386_src, "___tls_get_addr", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_i386, i386_src, "pgot", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_i386, i386_src, "pdata", ZC_STT_NOTYPE);

	/* arm64 */
	check_sym_type_for(&zc_target_arm64, a64_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_arm64, a64_src, "text", ZC_STT_TLS);
	check_sym_type_for(&zc_target_arm64, a64_src, "tdesc", ZC_STT_TLS);
	check_sym_type_for(&zc_target_arm64, a64_src, "pgot", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_arm64, a64_src, "pdata", ZC_STT_NOTYPE);

	/* riscv64 */
	check_sym_type_for(&zc_target_riscv64, rv_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_riscv64, rv_src, "tle", ZC_STT_TLS);
	check_sym_type_for(&zc_target_riscv64, rv_src, "tie", ZC_STT_TLS);
	check_sym_type_for(&zc_target_riscv64, rv_src, "tgd", ZC_STT_TLS);
	check_sym_type_for(&zc_target_riscv64, rv_src, "__tls_get_addr", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_riscv64, rv_src, "pdata", ZC_STT_NOTYPE);

	/* ppc32 */
	check_sym_type_for(&zc_target_ppc32, ppc32_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc32, ppc32_src, "tle", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc32, ppc32_src, "tgd", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc32, ppc32_src, "__tls_get_addr", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_ppc32, ppc32_src, "pdata", ZC_STT_NOTYPE);

	/* ppc64 */
	check_sym_type_for(&zc_target_ppc64, ppc64_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc64, ppc64_src, "tle", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc64, ppc64_src, "tgd", ZC_STT_TLS);
	check_sym_type_for(&zc_target_ppc64, ppc64_src, "__tls_get_addr", ZC_STT_NOTYPE);
	check_sym_type_for(&zc_target_ppc64, ppc64_src, "pdata", ZC_STT_NOTYPE);

	/* m68k */
	check_sym_type_for(&zc_target_m68k, m68k_src, "tdef", ZC_STT_TLS);
	check_sym_type_for(&zc_target_m68k, m68k_src, "tle", ZC_STT_TLS);
	check_sym_type_for(&zc_target_m68k, m68k_src, "pdata", ZC_STT_NOTYPE);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_sym_local_resolution();
	test_sym_difference_flag();
	test_sym_global_same_section_relocates();
	test_sym_temporary_to_section_symbol();
	test_sym_keep_symbol();
	test_sym_tls_label_keeps_name();
	test_sym_mergeable_label_keeps_name();
	test_sym_local_fixup_kept_by_target();
	test_sym_constant_fixup_range();
	test_sym_numeric_labels();
	test_sym_undefined_becomes_global();
	test_sym_weak_undefined();
	test_sym_pc_relative_data();
	test_sym_data_label_difference();
	test_sym_equated_chain_and_cycle();
	test_sym_size_eval();
	test_sym_symbol_order();
	test_sym_errors_continue();
	test_keep_symbol_names();
	test_tls_symbol_types();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_sym");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
