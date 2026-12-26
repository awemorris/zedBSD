/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's directives.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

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

/* Assembles text with the toy target described as another CPU, with its comment characters. */
static void
run_cpu(
	struct run *result,
	const struct zc_target *target,
	const char *comment,
	const char *text)
{
	struct as_target_ops ops;

	/* Copies the toy table and changes what the CPU changes: its description and its comments. */
	ops = as_toy_ops;
	ops.target = target;
	ops.comment_chars = comment;
	run_with(result, &ops, text);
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

/* Assembles text with the toy target and checks the section's bytes. */
static void
expect_toy_bytes(
	const char *source,
	const char *name,
	const unsigned char *expected,
	size_t size)
{
	struct run result;

	run_toy(&result, source);
	CHECK_I64(result.status, 0);
	expect_bytes(&result, name, expected, size);
	run_free(&result);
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

/* Checks the type, flags and entry size of a section. */
static void
expect_section(
	struct run *result,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t entry_size)
{
	const struct zc_obj_section *section;

	section = run_section(result, name);
	CHECK(section != NULL);
	if (section == NULL)
		return;
	CHECK_U64(section->type, type);
	CHECK_U64(section->flags, flags);
	CHECK_U64(section->entry_size, entry_size);
}

/* Checks the binding, type, visibility, section and value of a symbol. */
static void
expect_symbol(
	struct run *result,
	const char *name,
	unsigned binding,
	unsigned type,
	unsigned visibility,
	uint32_t section,
	uint64_t value,
	uint64_t size)
{
	const struct zc_obj_symbol *symbol;

	symbol = run_symbol(result, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return;
	CHECK_U64(symbol->binding, binding);
	CHECK_U64(symbol->type, type);
	CHECK_U64(symbol->visibility, visibility);
	CHECK_U64(symbol->section, section);
	CHECK_U64(symbol->value, value);
	CHECK_U64(symbol->size, size);
}

/* Checks dir default sections order. */
static void
test_dir_default_sections_order(void)
{
	struct run result;

	/* An empty source still has .text, .data and .bss, in that order, after the null section. */
	run_toy(&result, "");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 4);
	CHECK_STR(zc_obj_section_at(&result.obj, 1)->name, ".text");
	CHECK_STR(zc_obj_section_at(&result.obj, 2)->name, ".data");
	CHECK_STR(zc_obj_section_at(&result.obj, 3)->name, ".bss");
	expect_section(&result, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 0);
	expect_section(&result, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	CHECK_U64(zc_obj_section_at(&result.obj, 1)->align, 1);
	CHECK_U64(result.obj.elf_flags, zc_target_x86_64.elf_flags);
	run_free(&result);

	/* Other sections are added in the order they first appear, once each. */
	run_toy(&result, ".bss\n.rodata\n.data\n.section .extra,\"a\"\n.rodata\n.text\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 6);
	CHECK_STR(zc_obj_section_at(&result.obj, 4)->name, ".rodata");
	CHECK_STR(zc_obj_section_at(&result.obj, 5)->name, ".extra");
	expect_section(&result, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 0);
	run_free(&result);
}

/* Checks dir section flags types. */
static void
test_dir_section_flags_types(void)
{
	struct run result;
	int accepted;

	run_toy(&result,
		".section .foo,\"aw\",@progbits\n"
		".section .bar,\"ax\",@nobits\n"
		".section .n1,\"a\",%note\n"
		".section .ia,\"aw\",@init_array\n"
		".section .fa,\"aw\",%fini_array\n"
		".section .pa,\"aw\",@preinit_array\n"
		".section .s1,\"aMS\",@progbits,1\n"
		".section .s4,\"aM\",@progbits,4\n"
		".section .t1,\"awT\",@progbits\n"
		".section .empty,\"\",@progbits\n"
		".section \".quoted\",\"a\"\n"
		".section .r,\"aR\"\n"
		".pushsection .pp,\"aw\",@progbits\n"
		".popsection\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 0);
	expect_section(&result, ".foo", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".bar", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 0);
	expect_section(&result, ".n1", ZC_SHT_NOTE, ZC_SHF_ALLOC, 0);
	expect_section(&result, ".ia", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".fa", ZC_SHT_FINI_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".pa", ZC_SHT_PREINIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".s1", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_MERGE | ZC_SHF_STRINGS, 1);
	expect_section(&result, ".s4", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_MERGE, 4);
	expect_section(&result, ".t1", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 0);
	expect_section(&result, ".empty", ZC_SHT_PROGBITS, 0, 0);
	expect_section(&result, ".quoted", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 0);
	expect_section(&result, ".r", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_GNU_RETAIN, 0);
	expect_section(&result, ".pp", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	run_free(&result);

	/* The section name of the GNU stack note holds a '-', which is not a name character. */
	run_toy(&result, ".section .note.GNU-stack,\"\",@progbits\n");
	CHECK_I64(result.status, 0);
	expect_section(&result, ".note.GNU-stack", ZC_SHT_PROGBITS, 0, 0);
	run_free(&result);

	/* Naming a section again with the same flags is fine and adds nothing. */
	run_toy(&result, ".section .text,\"ax\",@progbits\n.section .data,\"aw\"\n.section .bss,\"aw\",@nobits\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 4);
	run_free(&result);
	accepted = 1;
	CHECK_I64(accepted, 1);
}

/* Checks dir section redefine error. */
static void
test_dir_section_redefine_error(void)
{
	/* A section that exists cannot be named again with other flags or another type. */
	expect_failure(".section .text,\"aw\"\n", "section flags changed");
	expect_failure(".section .data,\"a\",@progbits\n", "section flags changed");
	expect_failure(".section .text,\"ax\",@nobits\n", "section flags changed");
	expect_failure(".section .foo,\"a\"\n.section .foo,\"aw\"\n", "section flags changed");

	/* Faulty .section directives. */
	expect_failure(".section .x,\"az\"\n", "unsupported section flag");
	expect_failure(".section .x,\"aZ\"\n", "unsupported section flag");
	expect_failure(".section .x,\"a\",@bogus\n", "unknown name");
	expect_failure(".section .x,\"aM\",@progbits\n", "entry size");
	expect_failure(".section .x,a\n", "quoted flags string");
	expect_failure(".section\n", "expected a section name");
	expect_failure(".section .x,\"a\",progbits\n", "expected '@'");
	expect_failure(".text 1\n", "subsections");
}

/*
 * Checks that a retained section and one that is not are two sections of one name.
 *
 * Expectations: the flag R (SHF_GNU_RETAIN) and the separate sections as GNU as
 * makes them; a directive without flags means the section that is not retained,
 * and makes one when every section of the name is retained.
 */
static void
test_dir_section_retain(void)
{
	static const unsigned char one[] = { 1 };
	static const unsigned char two[] = { 2 };
	static const unsigned char three[] = { 3 };
	static const unsigned char two_three[] = { 2, 3 };
	static const unsigned char one_three[] = { 1, 3 };
	static const unsigned char left[] = { 1, 5 };
	static const unsigned char other[] = { 9, 8 };
	static const unsigned char plain[] = { 2, 7, 6 };
	static const unsigned char text_bytes[] = { 1, 3, 4 };
	const struct zc_obj_section *section;
	struct run result;

	/* The retained section comes first; the one without R and the name without flags are the second. */
	run_toy(&result, ".section foo,\"awR\"\n.byte 1\n.section foo,\"aw\"\n.byte 2\n.section foo\n.byte 3\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 0);
	CHECK_U64(result.obj.sections.count, 6);
	section = zc_obj_section_at(&result.obj, 4);
	CHECK_STR(section->name, "foo");
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_GNU_RETAIN);
	CHECK_U64(section->data.length, 1);
	CHECK_MEM(section->data.data, one, 1);
	section = zc_obj_section_at(&result.obj, 5);
	CHECK_STR(section->name, "foo");
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_WRITE);
	CHECK_U64(section->data.length, 2);
	CHECK_MEM(section->data.data, two_three, 2);
	run_free(&result);

	/* In the other order the name without flags still means the section without R. */
	run_toy(&result, ".section foo,\"aw\"\n.byte 1\n.section foo,\"awR\"\n.byte 2\n.section foo\n.byte 3\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 6);
	section = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_WRITE);
	CHECK_U64(section->data.length, 2);
	CHECK_MEM(section->data.data, one_three, 2);
	section = zc_obj_section_at(&result.obj, 5);
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_GNU_RETAIN);
	CHECK_U64(section->data.length, 1);
	CHECK_MEM(section->data.data, two, 1);
	run_free(&result);

	/* Only the retained section exists: a name without flags makes a section of its own. */
	run_toy(&result, ".section foo,\"awR\"\n.byte 1\n.section foo\n.byte 3\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 6);
	section = zc_obj_section_at(&result.obj, 5);
	CHECK_STR(section->name, "foo");
	CHECK_U64(section->flags & ZC_SHF_GNU_RETAIN, 0);
	CHECK_U64(section->data.length, 1);
	CHECK_MEM(section->data.data, three, 1);
	run_free(&result);

	/* A retained .text is a second .text; .text and .section .text mean the first. */
	run_toy(&result, ".byte 1\n.section .text,\"axR\"\n.byte 2\n.text\n.byte 3\n.section .text\n.byte 4\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 5);
	section = zc_obj_section_at(&result.obj, 1);
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK_U64(section->data.length, 3);
	CHECK_MEM(section->data.data, text_bytes, 3);
	section = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(section->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GNU_RETAIN);
	CHECK_U64(section->data.length, 1);
	CHECK_MEM(section->data.data, two, 1);
	run_free(&result);

	/* .previous, .pushsection and .popsection come back to the very section left. */
	run_toy(&result,
		".section foo,\"awR\"\n.byte 1\n"
		".section bar,\"a\"\n.byte 9\n"
		".section foo,\"aw\"\n.byte 2\n"
		".previous\n.byte 8\n"
		".previous\n.byte 7\n"
		".pushsection foo,\"awR\"\n.byte 5\n.popsection\n"
		".byte 6\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 7);
	section = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(section->data.length, 2);
	CHECK_MEM(section->data.data, left, 2);
	section = zc_obj_section_at(&result.obj, 5);
	CHECK_U64(section->data.length, 2);
	CHECK_MEM(section->data.data, other, 2);
	section = zc_obj_section_at(&result.obj, 6);
	CHECK_U64(section->data.length, 3);
	CHECK_MEM(section->data.data, plain, 3);
	run_free(&result);

	/* In one group the two are both members, and the one of no group is a third section. */
	run_cpu(&result, &zc_target_i386, "#",
		".section foo,\"awGR\",@progbits,g,comdat\n.byte 1\n"
		".section foo,\"awG\",@progbits,g,comdat\n.byte 2\n"
		".section foo,\"awR\"\n.byte 3\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 8);
	CHECK_U64(zc_obj_section_at(&result.obj, 4)->size, 12);
	CHECK_U64(zc_obj_section_at(&result.obj, 5)->group, 4);
	CHECK_U64(zc_obj_section_at(&result.obj, 6)->group, 4);
	CHECK_U64(zc_obj_section_at(&result.obj, 7)->group, ZC_OBJ_NONE);
	run_free(&result);

	/* A merging section keeps its own entry size, retained or not. */
	run_toy(&result, ".section .s,\"aMSR\",@progbits,1\n.byte 0\n.section .s,\"aM\",@progbits,4\n.long 1\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 6);
	CHECK_U64(zc_obj_section_at(&result.obj, 4)->entry_size, 1);
	CHECK_U64(zc_obj_section_at(&result.obj, 5)->entry_size, 4);
	run_free(&result);

	/* Between two sections of one kind the flags and the type still have to agree. */
	expect_failure(".section foo,\"awR\"\n.section foo,\"axR\"\n", "section flags changed");
	expect_failure(".section foo,\"aw\"\n.section foo,\"awR\"\n.section foo,\"ax\"\n", "section flags changed");
	expect_failure(".section foo,\"awR\",@progbits\n.section foo,\"awR\",@nobits\n", "section flags changed");
}

/* Checks dir push pop previous. */
static void
test_dir_push_pop_previous(void)
{
	static const unsigned char text_nops[] = { 0, 0 };
	static const unsigned char one_byte[] = { 1 };
	static const unsigned char five[] = { 5 };
	static const unsigned char seven[] = { 7 };
	static const unsigned char eight[] = { 8 };
	static const unsigned char one_nop[] = { 0 };
	struct run result;
	char text[1024];
	size_t index;
	int said;

	/* .pushsection leaves a section and .popsection comes back to it. */
	run_toy(&result, ".text\nt.nop\n.pushsection .data\n.byte 1\n.popsection\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", text_nops, 2);
	expect_bytes(&result, ".data", one_byte, 1);
	run_free(&result);

	/* .previous swaps with the section before. */
	run_toy(&result, ".data\n.text\n.previous\n.byte 5\n.previous\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", five, 1);
	expect_bytes(&result, ".text", one_nop, 1);
	run_free(&result);

	/* Pushes nest. */
	run_toy(&result, ".pushsection .a,\"a\"\n.pushsection .b,\"a\"\n.popsection\n.byte 7\n.popsection\n.byte 8\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".a", seven, 1);
	expect_bytes(&result, ".text", eight, 1);
	run_free(&result);

	/* A pop without a push is an error. */
	expect_failure(".popsection\n", "without a matching");

	/* The stack holds 16: the seventeenth push is an error. */
	text[0] = '\0';
	for (index = 0;
	     index < 17;
	     index++)
		strcat(text, ".pushsection .x,\"a\"\n");
	expect_failure(text, "nests too deeply");

	/* Sixteen pushes are accepted, and an unbalanced push is a warning. */
	text[0] = '\0';
	for (index = 0;
	     index < 16;
	     index++)
		strcat(text, ".pushsection .x,\"a\"\n");
	run_toy(&result, text);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 1);
	said = run_said(&result, "unbalanced .pushsection");
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks dir binding visibility. */
static void
test_dir_binding_visibility(void)
{
	struct run result;

	/* The binding and the visibility are set by their directives, before or after the definition. */
	run_toy(&result,
		".globl a\n.global b\n.weak c\n.local d\n"
		".hidden a\n.protected b\n.internal c\n"
		"a: t.nop\nb: t.nop\nc: t.nop\nd: t.nop\n"
		".globl e, f\ne: .byte 0\nf: .byte 0\n.hidden e, f\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "a", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_HIDDEN, 1, 0, 0);
	expect_symbol(&result, "b", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_PROTECTED, 1, 1, 0);
	expect_symbol(&result, "c", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_STV_INTERNAL, 1, 2, 0);
	expect_symbol(&result, "d", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 1, 3, 0);
	expect_symbol(&result, "e", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_HIDDEN, 1, 4, 0);
	expect_symbol(&result, "f", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_HIDDEN, 1, 5, 0);
	run_free(&result);

	/* A global symbol that is declared and never defined is an undefined reference. */
	run_toy(&result, ".globl ext\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "ext", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_UNDEF, 0, 0);
	run_free(&result);

	/* A weak symbol cannot be made global, and a list needs names. */
	expect_failure(".weak x\n.globl x\n", "already weak");
	expect_failure(".globl 5\n", "expected a symbol name");
	expect_failure(".globl a,\n", "expected a symbol name");
	expect_failure(".hidden\n", "expected a symbol name");
}

/* Checks dir type size. */
static void
test_dir_type_size(void)
{
	struct run result;

	/* .type gives the symbol type, in both spellings, and .size a constant evaluated at the end. */
	run_toy(&result,
		"f: t.nop\nt.nop\n.type f, @function\n.size f, .-f\n"
		"o: .long 0\n.type o, %object\n.size o, 4\n"
		"t1: .byte 0\n.type t1, @tls_object\n"
		"n: .byte 0\n.type n,@notype\n"
		".size g, end-g\ng: t.nop\nt.nop\nt.nop\nend:\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "f", ZC_STB_LOCAL, ZC_STT_FUNC, ZC_STV_DEFAULT, 1, 0, 2);
	expect_symbol(&result, "o", ZC_STB_LOCAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, 1, 2, 4);
	expect_symbol(&result, "t1", ZC_STB_LOCAL, ZC_STT_TLS, ZC_STV_DEFAULT, 1, 6, 0);
	expect_symbol(&result, "n", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 1, 7, 0);
	expect_symbol(&result, "g", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 1, 8, 3);
	run_free(&result);

	/* Faulty forms. */
	expect_failure("f: t.nop\n.type f, @bogus\n", "unknown name");
	expect_failure("f: t.nop\n.type f @function\n", "expected ','");
	expect_failure("f: t.nop\n.type f, function\n", "expected '@'");
	expect_failure("f: t.nop\n.size f 4\n", "expected ','");
	expect_failure("f: t.nop\n.size f, undefined_sym\n", "not a constant");
	expect_failure("f: t.nop\n.size f, f-.\n", "negative");
}

/* Fills expected with count bytes of a text section that holds a no-op, padding of the toy's no-op, and a no-op at the end. */
static void
padded_text(
	unsigned char *expected,
	size_t count)
{
	/* The padding is the toy's filler 0xCC, between a zero byte at each end. */
	memset(expected, 0xcc, count);
	expected[0] = 0;
	expected[count - 1] = 0;
}

/* Checks dir align x86 vs p2. */
static void
test_dir_align_x86_vs_p2(void)
{
	unsigned char expected[32];
	const struct zc_obj_section *text;
	struct run result;

	/* On x86_64 .align counts bytes; the padding in code is the target's no-op (0xCC for the toy). */
	padded_text(expected, 5);
	run_toy(&result, "t.nop\n.align 4\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 5);
	text = run_section(&result, ".text");
	CHECK_U64(text->align, 4);
	run_free(&result);

	/* .p2align counts powers of two on every target, .balign bytes. */
	padded_text(expected, 9);
	run_toy(&result, "t.nop\n.p2align 3\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 9);
	CHECK_U64(run_section(&result, ".text")->align, 8);
	run_free(&result);
	padded_text(expected, 17);
	run_toy(&result, "t.nop\n.balign 16\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 17);
	CHECK_U64(run_section(&result, ".text")->align, 16);
	run_free(&result);

	/* On arm64 and riscv64 .align counts powers of two. */
	run_cpu(&result, &zc_target_arm64, "//", "t.nop\n.align 4\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 17);
	CHECK_U64(run_section(&result, ".text")->align, 16);
	run_free(&result);
	padded_text(expected, 9);
	run_cpu(&result, &zc_target_riscv64, "#", "t.nop\n.align 3\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 9);
	run_free(&result);

	/* The data section is padded with zeros, and an aligned offset needs no padding. */
	memset(expected, 0, 4);
	expected[0] = 1;
	run_toy(&result, ".data\n.byte 1\n.balign 4\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", expected, 4);
	run_free(&result);
	memset(expected, 0, 4);
	run_toy(&result, "t.nop\n.balign 1\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", expected, 1);
	run_free(&result);

	/* Alignments that are not powers of two or too large are errors. */
	expect_failure(".balign 3\n", "not a power of two");
	expect_failure(".balign 0\n", "not a power of two");
	expect_failure(".p2align 25\n", "out of range");
	expect_failure(".p2align -1\n", "out of range");
	expect_failure(".align\n", "expected an expression");
	expect_failure(".balign foo\n", "constant");
}

/* Checks dir align fill max. */
static void
test_dir_align_fill_max(void)
{
	static const unsigned char fill_aa[] = { 1, 0xaa, 0xaa, 0xaa };
	static const unsigned char one[] = { 1 };
	static const unsigned char fill_bb[] = { 1, 0xbb, 0xbb, 0xbb };
	static const unsigned char zeros[] = { 1, 0, 0, 0 };
	static const unsigned char nops_90[] = { 0, 0x90, 0x90, 0x90 };
	static const unsigned char nop_one[] = { 0 };
	static const unsigned char code_cc[] = { 0, 0xcc, 0xcc, 0xcc };
	struct run result;

	/* A fill byte is used as given. */
	expect_toy_bytes(".data\n.byte 1\n.balign 4, 0xAA\n", ".data", fill_aa, 4);

	/* A maximum smaller than the padding cancels it, but the section keeps the alignment. */
	run_toy(&result, ".data\n.byte 1\n.balign 8,,2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", one, 1);
	CHECK_U64(run_section(&result, ".data")->align, 8);
	run_free(&result);

	/* A padding equal to the maximum is made. */
	expect_toy_bytes(".data\n.byte 1\n.p2align 2, 0xBB, 3\n", ".data", fill_bb, 4);
	expect_toy_bytes(".data\n.byte 1\n.p2align 2,,3\n", ".data", zeros, 4);

	/* In code the fill is the target's no-op unless a byte is given. */
	expect_toy_bytes("t.nop\n.balign 4,0x90\n", ".text", nops_90, 4);
	expect_toy_bytes("t.nop\n.balign 4\n", ".text", code_cc, 4);
	run_toy(&result, "t.nop\n.p2align 2,,2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", nop_one, 1);
	CHECK_U64(run_section(&result, ".text")->align, 4);
	run_free(&result);

	/* A section with no contents only grows, and cannot hold a non-zero fill. */
	run_toy(&result, ".bss\n.zero 1\n.balign 4\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 4);
	CHECK_U64(run_section(&result, ".bss")->data.length, 0);
	run_free(&result);
	expect_failure(".bss\n.zero 1\n.balign 4, 7\n", "non-zero data");
	expect_failure(".data\n.balign 4,,-1\n", "negative");
}

/* Checks that a section with code is aligned for the instructions of the target without a directive. */
static void
test_dir_align_instructions(void)
{
	static const char source[] =
		"t.nop\n.section .text.a,\"ax\"\nt.nop\n.section words,\"ax\"\n.pushsection pushed,\"ax\"\nt.nop\n.popsection\n.byte 1\n"
		".section more,\"ax\"\n.balign 16\nt.nop\n.data\n.byte 1\n";
	static const struct {
		const struct zc_target *target;
		uint64_t align;
	} rows[] = {
		{ &zc_target_arm64, 4 },
		{ &zc_target_ppc32, 4 },
		{ &zc_target_ppc64, 4 },
		{ &zc_target_riscv64, 2 },
		{ &zc_target_m68k, 2 },
		{ &zc_target_i386, 1 },
		{ &zc_target_x86_64, 1 }
	};
	struct run result;
	size_t index;

	/* .text and any section with an instruction are aligned; one with data alone is not, and a larger alignment stays. */
	for (index = 0;
	     index < sizeof(rows) / sizeof(rows[0]);
	     index++) {
		run_cpu(&result, rows[index].target, "#", source);
		CHECK_I64(result.status, 0);
		CHECK_U64(run_section(&result, ".text")->align, rows[index].align);
		CHECK_U64(run_section(&result, ".text.a")->align, rows[index].align);
		CHECK_U64(run_section(&result, "pushed")->align, rows[index].align);
		CHECK_U64(run_section(&result, "words")->align, 1);
		CHECK_U64(run_section(&result, "more")->align, 16);
		CHECK_U64(run_section(&result, ".data")->align, 1);
		run_free(&result);

		/* .text is aligned even when its code is written as data. */
		run_cpu(&result, rows[index].target, "#", ".long 1\n");
		CHECK_I64(result.status, 0);
		CHECK_U64(run_section(&result, ".text")->align, rows[index].align);
		run_free(&result);
	}

	/* The instructions that arm64 takes as numbers count as well. */
	run_with(&result, as_target_ops_for(ZC_ARCH_ARM64), ".section numbers,\"ax\"\n.inst 0xD503201F\n.section words,\"ax\"\n.xword 1\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, "numbers")->align, 4);
	CHECK_U64(run_section(&result, "words")->align, 1);
	run_free(&result);
}

/* Checks dir data sizes and ranges. */
static void
test_dir_data_sizes_and_ranges(void)
{
	static const unsigned char expected[] = {
		0x01, 0xff, 0x80, 0xff,
		0x34, 0x12, 0xff, 0xff, 0xff, 0xff,
		0x78, 0x56, 0x34, 0x12, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0x07, 0x00,
		0x08, 0x00,
		0x09, 0x00, 0x00, 0x00,
		0x0a, 0x00, 0x00, 0x00,
		0x0b, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const unsigned char zeros_then_five[] = { 0, 5 };
	struct run result;

	/* Each size writes little-endian bytes, signed or unsigned within its range, and the aliases agree. */
	expect_toy_bytes(
		".data\n.byte 1,0xff,-128,255\n.short 0x1234,-1,65535\n.long 0x12345678,-1,4294967295\n"
		".quad 0x1122334455667788,-2\n.2byte 7\n.hword 8\n.4byte 9\n.int 10\n.8byte 11\n",
		".data", expected, sizeof(expected));

	/* Values outside the range are errors, and zeros keep the later offsets right. */
	expect_failure(".data\n.byte 256\n", "does not fit");
	expect_failure(".data\n.byte -129\n", "does not fit");
	expect_failure(".data\n.short 65536\n", "does not fit");
	expect_failure(".data\n.short -32769\n", "does not fit");
	expect_failure(".data\n.long 4294967296\n", "does not fit");
	expect_failure(".data\n.long -2147483649\n", "does not fit");
	run_toy(&result, ".data\n.byte 256\n.byte 5\n");
	CHECK_I64(result.status, -1);
	expect_bytes(&result, ".data", zeros_then_five, 2);
	run_free(&result);

	/* A symbol is a zero value with a relocation of the size's type. */
	run_toy(&result, ".data\n.byte foo\n.short foo\n.long foo\n.quad foo+8\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->data.length, 15);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 4);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 0)->offset, 0);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 1)->offset, 1);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 2)->offset, 3);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 3)->offset, 7);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 0)->type, 110);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 1)->type, 111);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 2)->type, 112);
	CHECK_U64(section_reloc(run_section(&result, ".data"), 3)->type, 113);
	CHECK_I64(section_reloc(run_section(&result, ".data"), 3)->addend, 8);
	expect_symbol(&result, "foo", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_UNDEF, 0, 0);
	run_free(&result);

	/* An empty list writes nothing. */
	run_toy(&result, ".data\n.byte\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->data.length, 0);
	run_free(&result);
	run_toy(&result, ".data\n.quad\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->data.length, 0);
	run_free(&result);
	run_toy(&result, ".data\n.word\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->data.length, 0);
	run_free(&result);
}

/* Checks dir word per target. */
static void
test_dir_word_per_target(void)
{
	static const unsigned char x86_word[] = { 0x34, 0x12, 0x05, 0x00 };
	static const unsigned char word32[] = { 0x78, 0x56, 0x34, 0x12 };
	struct run result;

	/* A word is 16 bits on x86_64 and 32 bits on arm64 and riscv64. */
	expect_toy_bytes(".data\n.word 0x1234,5\n", ".data", x86_word, 4);
	run_cpu(&result, &zc_target_arm64, "//", ".data\n.word 0x12345678\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", word32, 4);
	run_free(&result);
	run_cpu(&result, &zc_target_riscv64, "#", ".data\n.word 0x12345678\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", word32, 4);
	run_free(&result);

	/* The range follows the size: 65536 does not fit a 16-bit word but fits a 32-bit one. */
	expect_failure(".data\n.word 65536\n", "does not fit");
	run_cpu(&result, &zc_target_arm64, "//", ".data\n.word 65536\n");
	CHECK_I64(result.status, 0);
	run_free(&result);
}

/* Checks that the data directives write the byte order of the target. */
static void
test_dir_data_endian(void)
{
	/* The same values in the byte order of a big-endian target, and the size and range rules unchanged. */
	static const unsigned char big[] = {
		0x01,
		0x12, 0x34, 0xff, 0xff,
		0x01, 0x02, 0x03, 0x04, 0xff, 0xff, 0xff, 0xfe,
		0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe,
		0x00, 0x07,
		0x00, 0x00, 0x00, 0x09
	};
	static const unsigned char little[] = {
		0x01,
		0x34, 0x12, 0xff, 0xff,
		0x04, 0x03, 0x02, 0x01, 0xfe, 0xff, 0xff, 0xff,
		0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01, 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
		0x07, 0x00,
		0x09, 0x00, 0x00, 0x00
	};
	static const unsigned char difference[] = {
		0x00, 0x01,
		0x00, 0x00, 0x00, 0x02,
		0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x08
	};
	static const unsigned char difference_little[] = {
		0x01, 0x00,
		0x02, 0x00, 0x00, 0x00,
		0x08, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
	};
	static const char *const source =
		".data\n.byte 1\n.short 0x1234,-1\n.long 0x01020304,-2\n"
		".quad 0x0102030405060708,-2\n.2byte 7\n.int 9\n";
	static const char *const source_difference =
		".data\na:\n.short 1\nb:\n.long b-a\nc:\n.quad c-a+2\n";
	static const struct zc_target *const big_targets[] = { &zc_target_ppc32, &zc_target_ppc64, &zc_target_m68k };
	static const struct zc_target *const little_targets[] = { &zc_target_i386, &zc_target_arm64 };
	struct run result;
	size_t index;

	/* Big-endian targets write the most significant byte first. */
	for (index = 0; index < ZC_COUNTOF(big_targets); index++) {
		run_cpu(&result, big_targets[index], "#", source);
		CHECK_I64(result.status, 0);
		expect_bytes(&result, ".data", big, sizeof(big));
		run_free(&result);
	}

	/* Little-endian targets still write the least significant byte first. */
	for (index = 0; index < ZC_COUNTOF(little_targets); index++) {
		run_cpu(&result, little_targets[index], "#", source);
		CHECK_I64(result.status, 0);
		expect_bytes(&result, ".data", little, sizeof(little));
		run_free(&result);
	}

	/* The range checks follow the size, whatever the byte order. */
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.byte 256\n");
	CHECK_I64(result.status, -1);
	CHECK_I64(run_said(&result, "does not fit"), 1);
	run_free(&result);
	run_cpu(&result, &zc_target_m68k, "#", ".data\n.long 4294967296\n");
	CHECK_I64(result.status, -1);
	run_free(&result);

	/* The difference of two labels of one section is a constant written when the assembly ends, in the byte order of the target; it needs no relocation. */
	run_cpu(&result, &zc_target_ppc32, "#", source_difference);
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", difference, sizeof(difference));
	CHECK_U64(run_section(&result, ".data")->relocs.count, 0);
	run_free(&result);
	run_cpu(&result, &zc_target_i386, "#", source_difference);
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", difference_little, sizeof(difference_little));
	CHECK_U64(run_section(&result, ".data")->relocs.count, 0);
	run_free(&result);

	/* A data value with a symbol is left zero for the relocation, in either byte order. */
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.long foo\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 1);
	CHECK_U64(run_section(&result, ".data")->data.length, 4);
	run_free(&result);
}

/* Checks that .word is two bytes on every target of the tools that has a 16-bit word. */
static void
test_dir_word_two_bytes(void)
{
	static const unsigned char big_word[] = { 0x12, 0x34, 0x00, 0x05 };
	static const unsigned char little_word[] = { 0x34, 0x12, 0x05, 0x00 };
	static const struct zc_target *const big_targets[] = { &zc_target_ppc32, &zc_target_ppc64, &zc_target_m68k };
	struct run result;
	size_t index;

	for (index = 0; index < ZC_COUNTOF(big_targets); index++) {
		run_cpu(&result, big_targets[index], "#", ".data\n.word 0x1234,5\n");
		CHECK_I64(result.status, 0);
		expect_bytes(&result, ".data", big_word, sizeof(big_word));
		run_free(&result);

		run_cpu(&result, big_targets[index], "#", ".data\n.word 65536\n");
		CHECK_I64(result.status, -1);
		CHECK_I64(run_said(&result, "does not fit"), 1);
		run_free(&result);
	}
	run_cpu(&result, &zc_target_i386, "#", ".data\n.word 0x1234,5\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", little_word, sizeof(little_word));
	run_free(&result);
	run_cpu(&result, &zc_target_i386, "#", ".data\n.word 65536\n");
	CHECK_I64(result.status, -1);
	run_free(&result);
}

/* Returns the number of the symbol called name, or ZC_OBJ_NONE. */
static uint32_t
run_symbol_index(
	struct run *result,
	const char *name)
{
	return zc_obj_find_symbol(&result->obj, name);
}

/* Checks the group section a COMDAT .section makes, in both byte orders. */
static void
test_dir_section_group(void)
{
	/* The sections: 0 null, 1 .text, 2 .data, 3 .bss, 4 the group, 5 .text.f, 6 .text.g. */
	static const unsigned char group_little[] = {
		0x01, 0x00, 0x00, 0x00,
		0x05, 0x00, 0x00, 0x00,
		0x06, 0x00, 0x00, 0x00
	};
	static const unsigned char group_big[] = {
		0x00, 0x00, 0x00, 0x01,
		0x00, 0x00, 0x00, 0x05,
		0x00, 0x00, 0x00, 0x06
	};
	static const unsigned char group_plain[] = {
		0x00, 0x00, 0x00, 0x00,
		0x05, 0x00, 0x00, 0x00
	};
	static const char *const source =
		".section .text.f,\"axG\",@progbits,sig,comdat\n"
		".globl sig\n.hidden sig\n.type sig, @function\nsig:\nt.nop\n"
		".section .text.g,\"axG\",@progbits,sig,comdat\n"
		"t.nop\n"
		".text\nt.nop\n";
	struct run result;
	const struct zc_obj_section *group;
	const struct zc_obj_section *member;
	uint32_t sig_index;
	uint32_t index;
	unsigned sections_of_group;
	unsigned section_symbols;

	/* Two sections of one group on a little-endian target: one group section, with the COMDAT flag word and both members. */
	run_cpu(&result, &zc_target_i386, "#", source);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 7);
	group = zc_obj_section_at(&result.obj, 4);
	CHECK_STR(group->name, ".group");
	CHECK_U64(group->type, ZC_SHT_GROUP);
	CHECK_U64(group->flags, 0);
	CHECK_U64(group->align, 4);
	CHECK_U64(group->entry_size, 4);
	CHECK_U64(group->size, 12);
	CHECK_U64(group->data.length, 12);
	CHECK_MEM(group->data.data, group_little, 12);
	CHECK_U64(group->group, ZC_OBJ_NONE);

	/* Its signature is the symbol sig, which keeps its own binding, visibility and place. */
	sig_index = run_symbol_index(&result, "sig");
	CHECK(sig_index != ZC_OBJ_NONE);
	CHECK_U64(group->info, sig_index);
	expect_symbol(&result, "sig", ZC_STB_GLOBAL, ZC_STT_FUNC, ZC_STV_HIDDEN, 5, 0, 0);

	/* Each member names the group and carries the group flag; the text section outside the group does not. */
	member = zc_obj_section_at(&result.obj, 5);
	CHECK_STR(member->name, ".text.f");
	CHECK_U64(member->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP);
	CHECK_U64(member->group, 4);
	member = zc_obj_section_at(&result.obj, 6);
	CHECK_STR(member->name, ".text.g");
	CHECK_U64(member->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP);
	CHECK_U64(member->group, 4);
	member = zc_obj_section_at(&result.obj, 1);
	CHECK_U64(member->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	CHECK_U64(member->group, ZC_OBJ_NONE);

	/* The group has no section symbol: the others have one each. */
	sections_of_group = 0;
	section_symbols = 0;
	for (index = 1; index < result.obj.symbols.count; index++) {
		if (zc_obj_symbol_at(&result.obj, index)->type == ZC_STT_SECTION)
			section_symbols++;
		if (zc_obj_symbol_at(&result.obj, index)->section == 4)
			sections_of_group++;
	}
	CHECK_U64(section_symbols, 5);
	CHECK_U64(sections_of_group, 0);
	run_free(&result);

	/* On a big-endian target the words are big-endian. */
	run_cpu(&result, &zc_target_ppc32, "#", source);
	CHECK_I64(result.status, 0);
	group = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(group->type, ZC_SHT_GROUP);
	CHECK_U64(group->size, 12);
	CHECK_MEM(group->data.data, group_big, 12);
	run_free(&result);

	/* A group without the word comdat has no flag; naming the same section in it again adds no member. */
	run_cpu(&result, &zc_target_i386, "#",
		".section .text.f,\"axG\",@progbits,plain\n"
		".section .text.f,\"axG\",@progbits,plain\n"
		"t.nop\n");
	CHECK_I64(result.status, 0);
	group = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(group->type, ZC_SHT_GROUP);
	CHECK_U64(group->size, 8);
	CHECK_MEM(group->data.data, group_plain, 8);
	/* The signature is only the group's name: it is a local symbol of the group's section. */
	expect_symbol(&result, "plain", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 4, 0, 0);
	CHECK_U64(group->info, run_symbol_index(&result, "plain"));
	run_free(&result);

	/* Two groups make two group sections, each with its own signature and members; a group section comes right before the first section of it. */
	run_cpu(&result, &zc_target_i386, "#",
		".section .a,\"axG\",@progbits,ga,comdat\nga:\nt.nop\n"
		".section .b,\"axG\",@progbits,gb,comdat\ngb:\nt.nop\n"
		".section .c,\"axG\",@progbits,ga,comdat\nt.nop\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 9);
	CHECK_U64(zc_obj_section_at(&result.obj, 5)->group, 4);
	CHECK_U64(zc_obj_section_at(&result.obj, 7)->group, 6);
	CHECK_U64(zc_obj_section_at(&result.obj, 8)->group, 4);
	CHECK_U64(zc_obj_section_at(&result.obj, 4)->type, ZC_SHT_GROUP);
	CHECK_U64(zc_obj_section_at(&result.obj, 6)->type, ZC_SHT_GROUP);
	CHECK_U64(zc_obj_section_at(&result.obj, 4)->info, run_symbol_index(&result, "ga"));
	CHECK_U64(zc_obj_section_at(&result.obj, 6)->info, run_symbol_index(&result, "gb"));
	CHECK_U64(zc_obj_section_at(&result.obj, 4)->size, 12);
	CHECK_U64(zc_obj_section_at(&result.obj, 6)->size, 8);
	run_free(&result);
}

/* Checks the other forms and the mistakes of the group flag. */
static void
test_dir_section_group_forms(void)
{
	struct run result;
	const struct zc_obj_section *group;

	/* A merging section names its entry size before the group. */
	run_cpu(&result, &zc_target_i386, "#", ".section .rodata.s,\"aMSG\",@progbits,1,sg,comdat\n.byte 0\n");
	CHECK_I64(result.status, 0);
	expect_section(&result, ".rodata.s", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_MERGE | ZC_SHF_STRINGS | ZC_SHF_GROUP, 1);
	group = zc_obj_section_at(&result.obj, 4);
	CHECK_U64(group->type, ZC_SHT_GROUP);
	CHECK_U64(group->size, 8);
	run_free(&result);

	/* .pushsection takes the same form. */
	run_cpu(&result, &zc_target_i386, "#", ".pushsection .text.p,\"axG\",@progbits,pg,comdat\n.popsection\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(zc_obj_section_at(&result.obj, 5)->group, 4);
	run_free(&result);

	/* A quoted group name is a name too. */
	run_cpu(&result, &zc_target_i386, "#", ".section .text.q,\"axG\",@progbits,\"qg\",comdat\n");
	CHECK_I64(result.status, 0);
	CHECK(run_symbol(&result, "qg") != NULL);
	run_free(&result);

	/* The mistakes. */
	expect_failure(".section .x,\"axG\",@progbits\n", "needs the name of a group");
	expect_failure(".section .x,\"axG\",@progbits,g,other\n", "unknown group option");
	expect_failure(".section .x,\"axG\",@progbits,g,comdat\n.section .x,\"aG\",@progbits,g,comdat\n", "section flags changed");
	expect_failure(".section .x,\"axG\",@progbits,.Lg,comdat\n.long .Lg\n", "undefined local label");
	expect_failure(".section .x,\"aMG\",@progbits\n", "needs an entry size");
}

/* Checks that sections of one name in different groups, and in none, are different sections. */
static void
test_dir_section_group_names(void)
{
	static const unsigned char in_ga[] = { 1, 4 };
	static const unsigned char in_gb[] = { 2, 6 };
	static const unsigned char alone[] = { 3, 5 };
	struct run result;
	const struct zc_obj_section *section;

	/* The sections: 4 the group ga, 5 its .x, 6 the group gb, 7 its .x, 8 the .x of no group, which a name without flags means. */
	run_cpu(&result, &zc_target_i386, "#",
		".section .x,\"axG\",@progbits,ga,comdat\n.byte 1\n"
		".section .x,\"axG\",@progbits,gb,comdat\n.byte 2\n"
		".section .x,\"ax\",@progbits\n.byte 3\n"
		".section .x,\"axG\",@progbits,ga,comdat\n.byte 4\n"
		".section .x\n.byte 5\n"
		".pushsection .x,\"axG\",@progbits,gb,comdat\n.byte 6\n.popsection\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.sections.count, 9);
	if (result.status != 0 || result.obj.sections.count != 9) {
		run_free(&result);
		return;
	}

	/* Each has its own bytes and its own group. */
	section = zc_obj_section_at(&result.obj, 5);
	CHECK_STR(section->name, ".x");
	CHECK_U64(section->group, 4);
	CHECK_U64(section->data.length, sizeof(in_ga));
	CHECK_MEM(section->data.data, in_ga, sizeof(in_ga));
	section = zc_obj_section_at(&result.obj, 7);
	CHECK_STR(section->name, ".x");
	CHECK_U64(section->group, 6);
	CHECK_U64(section->data.length, sizeof(in_gb));
	CHECK_MEM(section->data.data, in_gb, sizeof(in_gb));
	section = zc_obj_section_at(&result.obj, 8);
	CHECK_STR(section->name, ".x");
	CHECK_U64(section->group, ZC_OBJ_NONE);
	CHECK_U64(section->data.length, sizeof(alone));
	CHECK_MEM(section->data.data, alone, sizeof(alone));

	/* Each signature is a local symbol of its own group. */
	expect_symbol(&result, "ga", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 4, 0, 0);
	expect_symbol(&result, "gb", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 6, 0, 0);
	run_free(&result);
}

/* Checks what becomes of a signature that the text also names elsewhere. */
static void
test_dir_section_group_signatures(void)
{
	struct run result;

	/* One that the text uses is a symbol of another file. */
	run_cpu(&result, &zc_target_i386, "#", ".section .x,\"axG\",@progbits,g,comdat\n.long g\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "g", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_UNDEF, 0, 0);
	run_free(&result);

	/* So is one that is declared weak. */
	run_cpu(&result, &zc_target_i386, "#", ".section .x,\"axG\",@progbits,g,comdat\n.weak g\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "g", ZC_STB_WEAK, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_UNDEF, 0, 0);
	run_free(&result);

	/* One that the text defines keeps its place, a temporary name too. */
	run_cpu(&result, &zc_target_i386, "#", ".section .x,\"axG\",@progbits,.Lg,comdat\n.byte 1\n.Lg:\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, ".Lg", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 5, 1, 0);
	run_free(&result);

	/* A temporary name that nothing defines is the group's name like any other. */
	run_cpu(&result, &zc_target_i386, "#", ".section .x,\"axG\",@progbits,.Lg,comdat\n.byte 1\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, ".Lg", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 4, 0, 0);
	run_free(&result);
}

/* Checks dir strings. */
static void
test_dir_strings(void)
{
	static const unsigned char expected[] = {
		'a', 'b', 'c',
		'h', 'i', 0,
		'x', 0, 'y', 0,
		0,
		'a', '\n', 'A', 'A'
	};

	/* .ascii writes the bytes, .asciz and .string add a zero after each string. */
	expect_toy_bytes(
		".data\n.ascii \"ab\",\"c\"\n.asciz \"hi\"\n.string \"x\",\"y\"\n.asciz \"\"\n.ascii \"a\\n\\x41\\101\"\n",
		".data", expected, sizeof(expected));

	/* Faulty forms. */
	expect_failure(".data\n.ascii 5\n", "expected a quoted string");
	expect_failure(".data\n.ascii\n", "expected a quoted string");
	expect_failure(".data\n.ascii \"a\" \"b\"\n", "junk");
	expect_failure(".data\n.ascii \"a\\q\"\n", "unknown escape");
}

/* Checks dir space. */
static void
test_dir_space(void)
{
	static const unsigned char expected[] = { 0, 0, 0, 0xab, 0xab, 7 };
	struct run result;

	/* The space is zeros unless a fill byte is given, and a count of 0 is nothing. */
	expect_toy_bytes(".data\n.zero 3\n.skip 2,0xAB\n.space 1,7\n.zero 0\n", ".data", expected, sizeof(expected));

	/* In a section with no contents the space only counts. */
	run_toy(&result, ".bss\n.zero 100\n.space 28\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 128);
	CHECK_U64(run_section(&result, ".bss")->data.length, 0);
	run_free(&result);
	run_toy(&result, ".bss\n.zero 0x80000000\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 0x80000000UL);
	run_free(&result);

	/* Faulty forms. */
	expect_failure(".bss\n.skip 4, 1\n", "non-zero data");
	expect_failure(".data\n.zero -1\n", "negative");
	expect_failure(".data\n.zero foo\n", "constant");
	expect_failure(".data\n.zero 0x80000000\n", "too large");
	expect_failure(".data\n.zero\n", "expected an expression");
}

/* Checks dir org. */
static void
test_dir_org(void)
{
	static const unsigned char gap[] = { 1, 0, 0, 0, 2 };
	static const unsigned char filled[] = { 1, 0x7f, 0x7f };
	static const unsigned char same[] = { 1, 2 };
	static const unsigned char code[] = { 0, 0, 0 };
	static const unsigned char code_filled[] = { 0, 0x90, 0x90 };
	static const unsigned char distance[] = { 1, 2, 0, 0, 0, 0, 9 };
	struct run result;

	/* The gap is zeros unless a fill byte is given, and an offset where the location already is changes nothing. */
	expect_toy_bytes(".data\n.byte 1\n.org 4\n.byte 2\n", ".data", gap, sizeof(gap));
	expect_toy_bytes(".data\n.byte 1\n.org 3, 0x7f\n", ".data", filled, sizeof(filled));
	expect_toy_bytes(".data\n.byte 1\n.org 1\n.byte 2\n", ".data", same, sizeof(same));

	/* In code the gap is not no-ops: the toy target's no-op would be 0xCC. */
	expect_toy_bytes(".text\nt.nop\n.org 3\n", ".text", code, sizeof(code));
	expect_toy_bytes(".text\nt.nop\n.org 3, 0x90\n", ".text", code_filled, sizeof(code_filled));

	/* The offset may be worked out from a distance between labels. */
	expect_toy_bytes(".data\na: .byte 1\n.byte 2\nb: .org 8-(b-a)\n.byte 9\n", ".data", distance, sizeof(distance));

	/* In a section with no contents the offset only counts. */
	run_toy(&result, ".bss\n.org 100\n.zero 4\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 104);
	CHECK_U64(run_section(&result, ".bss")->data.length, 0);
	run_free(&result);

	/* Faulty forms. */
	expect_failure(".data\n.byte 1,2,3\n.org 2\n", "cannot move backwards");
	expect_failure(".bss\n.zero 8\n.org 4\n", "cannot move backwards");
	expect_failure(".data\n.org -1\n", "cannot move backwards");
	expect_failure(".data\n.org foo\n", "constant");
	expect_failure(".data\n.org 0x40000001\n", "too far");
	expect_failure(".data\n.org\n", "expected an expression");
}

/* Checks dir fill. */
static void
test_dir_fill(void)
{
	static const unsigned char plain[] = { 0, 0, 0 };
	static const unsigned char bytes[] = { 0xab, 0xab, 0xab };
	static const unsigned char two[] = { 0x34, 0x12, 0x34, 0x12 };
	static const unsigned char four[] = { 0x04, 0x03, 0x02, 0x01 };
	static const unsigned char eight[] = { 0x04, 0x03, 0x02, 0x01, 0, 0, 0, 0 };
	static const unsigned char eight_high[] = { 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
	static const unsigned char eight_minus[] = { 0xfe, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff };
	static const unsigned char three[] = { 0x44, 0x33, 0x22 };
	static const unsigned char five[] = { 0x55, 0x44, 0x33, 0x22, 0x11 };
	static const unsigned char six[] = { 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
	static const unsigned char seven[] = { 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11 };
	static const unsigned char three_big[] = { 0x22, 0x33, 0x44 };
	static const unsigned char five_big[] = { 0x11, 0x22, 0x33, 0x44, 0x55 };
	static const unsigned char six_big[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
	static const unsigned char seven_big[] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77 };
	static const unsigned char eight_minus_big[] = { 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xfe };
	static const unsigned char two_big[] = { 0x12, 0x34 };
	static const unsigned char eight_big[] = { 0, 0, 0, 0, 0x01, 0x02, 0x03, 0x04 };
	static const unsigned char distance[] = { 1, 7, 7, 7, 7 };
	static const unsigned char start[] = { 0, 0xee, 0xee, 0xee, 0xee };
	static const unsigned char many[4097] = { 0 };
	struct run result;
	const struct zc_obj_section *section;

	/* The count alone writes zero bytes; the size and the value follow. */
	expect_toy_bytes(".data\n.fill 3\n", ".data", plain, sizeof(plain));
	expect_toy_bytes(".data\n.fill 3, 1, 0xab\n", ".data", bytes, sizeof(bytes));
	expect_toy_bytes(".data\n.fill 2, 2, 0x1234\n", ".data", two, sizeof(two));
	expect_toy_bytes(".data\n.fill 1, 4, 0x01020304\n", ".data", four, sizeof(four));
	expect_toy_bytes(".data\n.fill 0, 4, 1\n.fill 1, 4, 0x01020304\n", ".data", four, sizeof(four));

	/* A unit of eight bytes holds the whole 64-bit value, so a negative one fills it with ones. */
	expect_toy_bytes(".data\n.fill 1, 8, 0x01020304\n", ".data", eight, sizeof(eight));
	expect_toy_bytes(".data\n.fill 1, 8, 0x1122334455667788\n", ".data", eight_high, sizeof(eight_high));
	expect_toy_bytes(".data\n.fill 1, 8, -2\n", ".data", eight_minus, sizeof(eight_minus));

	/* The sizes that are not a power of two hold the low bytes of the value. */
	expect_toy_bytes(".data\n.fill 1, 3, 0x11223344\n", ".data", three, sizeof(three));
	expect_toy_bytes(".data\n.fill 1, 5, 0x1122334455\n", ".data", five, sizeof(five));
	expect_toy_bytes(".data\n.fill 1, 6, 0x112233445566\n", ".data", six, sizeof(six));
	expect_toy_bytes(".data\n.fill 1, 7, 0x11223344556677\n", ".data", seven, sizeof(seven));

	/* The unit has the byte order of the target. */
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 2, 0x1234\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", two_big, sizeof(two_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 8, 0x01020304\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", eight_big, sizeof(eight_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 8, -2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", eight_minus_big, sizeof(eight_minus_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 3, 0x11223344\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", three_big, sizeof(three_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 5, 0x1122334455\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", five_big, sizeof(five_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 6, 0x112233445566\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", six_big, sizeof(six_big));
	run_free(&result);
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.fill 1, 7, 0x11223344556677\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", seven_big, sizeof(seven_big));
	run_free(&result);

	/* The count may be a distance between labels, as in padding to a fixed size. */
	expect_toy_bytes(".data\na: .byte 1\nb: .fill 5-(b-a), 1, 7\n", ".data", distance, sizeof(distance));
	expect_toy_bytes(".text\n_start: t.nop\n.fill 5-(.-_start), 1, 0xee\n", ".text", start, sizeof(start));

	/* A count larger than the buffer it is written through is written whole. */
	run_toy(&result, ".data\n.fill 4097\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", many, 4097);
	run_free(&result);
	run_toy(&result, ".data\n.fill 1025, 4, 0\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	CHECK(section != NULL);
	if (section != NULL)
		CHECK_U64(section->data.length, 4100);
	run_free(&result);

	run_toy(&result, ".data\n.fill 2000, 3, 0x010203\n");
	CHECK_I64(result.status, 0);
	section = run_section(&result, ".data");
	CHECK(section != NULL);
	if (section != NULL) {
		CHECK_U64(section->data.length, 6000);
		CHECK_U64(section->data.data[0], 3);
		CHECK_U64(section->data.data[5999], 1);
		CHECK_U64(section->data.data[4096], 2);
	}
	run_free(&result);

	/* In a section with no contents the units only count, and only zero fits. */
	run_toy(&result, ".bss\n.fill 10, 4\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 40);
	CHECK_U64(run_section(&result, ".bss")->data.length, 0);
	run_free(&result);
	expect_failure(".bss\n.fill 2, 1, 5\n", "non-zero data");

	/* Faulty forms. */
	expect_failure(".data\n.fill -1\n", "negative");
	expect_failure(".data\n.fill 1, 0\n", "from 1 to 8");
	expect_failure(".data\n.fill 1, 9\n", "from 1 to 8");
	expect_failure(".data\n.fill foo\n", "constant");
	expect_failure(".data\n.fill 1, 1, foo\n", "constant");
	expect_failure(".data\n.fill 0x40000001\n", "too large");
	expect_failure(".data\n.fill 0x20000000, 4\n", "too large");
	expect_failure(".data\n.fill\n", "expected an expression");
}

/* Checks dir comm lcomm. */
static void
test_dir_comm_lcomm(void)
{
	static const unsigned char one_nop[] = { 0 };
	static const unsigned char two_longs[] = { 1, 0, 0, 0, 2, 0, 0, 0 };
	struct run result;

	/* A common symbol is global, with its alignment as the value; a local one takes room in .bss. */
	run_toy(&result, ".comm c, 8, 4\n.comm d, 16\n.bss\n.zero 3\n.lcomm l, 12, 8\n.lcomm m, 1\n.text\nt.nop\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "c", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, ZC_OBJ_COMMON, 4, 8);
	expect_symbol(&result, "d", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, ZC_OBJ_COMMON, 1, 16);
	expect_symbol(&result, "l", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 3, 8, 12);
	expect_symbol(&result, "m", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 3, 20, 1);
	CHECK_U64(run_section(&result, ".bss")->size, 21);
	CHECK_U64(run_section(&result, ".bss")->align, 8);
	expect_bytes(&result, ".text", one_nop, 1);
	run_free(&result);

	/* .comm after .local is an object of this file alone in .bss, aligned, whose uses go through the section. */
	run_toy(&result,
		".bss\n.zero 3\n.local s\n.comm s, 12, 8\n.local h\n.hidden h\n.comm h, 1\n.type y, @object\n.local y\n.comm y, 4, 4\n"
		".comm g, 8, 8\n.data\n.long s+4\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "s", ZC_STB_LOCAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, 3, 8, 12);
	expect_symbol(&result, "h", ZC_STB_LOCAL, ZC_STT_OBJECT, ZC_STV_HIDDEN, 3, 20, 1);
	expect_symbol(&result, "y", ZC_STB_LOCAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, 3, 24, 4);
	expect_symbol(&result, "g", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, ZC_OBJ_COMMON, 8, 8);
	CHECK_U64(run_section(&result, ".bss")->size, 28);
	CHECK_U64(run_section(&result, ".bss")->align, 8);
	run_free(&result);

	/* The section in use, and the one before it, stay the same across a local .comm. */
	run_toy(&result, ".data\n.long 1\n.text\n.local s\n.comm s, 8, 8\nt.nop\n.previous\n.long 2\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".text", one_nop, 1);
	expect_bytes(&result, ".data", two_longs, sizeof(two_longs));
	expect_symbol(&result, "s", ZC_STB_LOCAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, 3, 0, 8);
	CHECK_U64(run_section(&result, ".bss")->size, 8);
	run_free(&result);

	/* .local after the definition of a label is fine, and so is .weak after .comm. */
	run_toy(&result, "x: t.nop\n.local x\n.comm w, 4, 4\n.weak w\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "x", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, 1, 0, 0);
	expect_symbol(&result, "w", ZC_STB_WEAK, ZC_STT_OBJECT, ZC_STV_DEFAULT, ZC_OBJ_COMMON, 4, 4);
	run_free(&result);

	/* A temporary name can be a local object, by .local and .comm or by .lcomm. */
	run_toy(&result, ".local .Lt\n.comm .Lt, 4, 4\n.lcomm .Lu, 4, 4\n.data\n.long .Lt, .Lu\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 8);
	run_free(&result);

	/* A name .globl made global again is common. */
	run_toy(&result, ".local s\n.globl s\n.comm s, 8, 8\n");
	CHECK_I64(result.status, 0);
	expect_symbol(&result, "s", ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_STV_DEFAULT, ZC_OBJ_COMMON, 8, 8);
	run_free(&result);

	/* Faulty forms. */
	expect_failure(".comm x, 8, 8\n.local x\n", "already common");
	expect_failure(".local x\n.comm x, 8, 8\n.comm x, 8, 8\n", "already defined");
	expect_failure(".comm .Lx, 8, 8\n", "temporary symbol '.Lx' cannot be common");
	expect_failure(".weak x\n.comm x, 8, 8\n", "already weak");
	expect_failure(".comm x, 8, 3\n", "not a power of two");
	expect_failure(".comm x, -1\n", "negative");
	expect_failure("x: t.nop\n.comm x, 4\n", "already defined");
	expect_failure(".comm x 4\n", "expected ','");
	expect_failure(".lcomm\n", "expected a symbol name");
}

/* Checks dir set equ assign. */
static void
test_dir_set_equ_assign(void)
{
	static const unsigned char expected[] = { 5, 0, 0, 0, 11, 0, 0, 0, 12, 0, 0, 0 };
	static const unsigned char late[] = { 9, 0, 0, 0 };
	static const unsigned char negative[] = { 0xfd };
	static const unsigned char reset[] = { 5, 6, 6, 7 };
	static const unsigned char counted[] = { 0, 1, 2 };
	struct run result;

	/* A symbol set to a constant has that value, however it is set. */
	run_toy(&result, ".set K, 5\n.equ M, K*2+1\nN = M + 1\n.data\n.long K, M, N\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", expected, sizeof(expected));
	expect_symbol(&result, "K", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_ABS, 5, 0);
	expect_symbol(&result, "M", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_ABS, 11, 0);
	expect_symbol(&result, "N", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_ABS, 12, 0);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 0);
	run_free(&result);

	/* A use before the .set is resolved at the end. */
	run_toy(&result, ".data\n.long late\n.set late, 9\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", late, 4);
	CHECK_U64(run_section(&result, ".data")->relocs.count, 0);
	run_free(&result);
	expect_toy_bytes(".set K, -3\n.data\n.byte K\n", ".data", negative, 1);

	/* A symbol set again has the new value from there on; the uses before keep the old one. */
	expect_toy_bytes(".set K, 5\n.data\n.byte K\n.set K, 6\n.byte K\n", ".data", reset, 2);
	expect_toy_bytes("K = 1\n.equ K, K + 1\nK = K * 3\n.data\n.byte K\n", ".data", reset + 2, 1);
	expect_toy_bytes(".set I, 0\n.data\n.byte I\n.set I, I + 1\n.byte I\n.set I, I + 1\n.byte I\n", ".data", counted, 3);
	run_toy(&result, ".set K, x\n.set K, 7\n.data\n.byte K\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", reset + 3, 1);
	expect_symbol(&result, "K", ZC_STB_LOCAL, ZC_STT_NOTYPE, ZC_STV_DEFAULT, ZC_OBJ_ABS, 7, 0);
	run_free(&result);

	/* A symbol cannot be set after it is defined, or set again where a use waits for the end. */
	expect_failure("a: t.nop\n.set a, 1\n", "already defined");
	expect_failure("a: t.nop\na = 1\n", "already defined");
	expect_failure(".data\n.long K\n.set K, 5\n.set K, 6\n", "cannot be set again");
	expect_failure(".set K, x\n.data\n.long K\n.set K, 6\n", "cannot be set again");
	expect_failure(".set K, x\n.set K, K + 1\n", "cannot be set again");

	/* Faulty forms. */
	expect_failure(".set x\n", "expected ','");
	expect_failure(".set 5, 1\n", "expected a symbol name");
	expect_failure("x =\n", "expected an expression");
	expect_failure("x = 1 2\n", "junk");
}

/* Checks dir file symbol. */
static void
test_dir_file_symbol(void)
{
	const struct zc_obj_symbol *symbol;
	struct run result;

	/* The file symbol is the first symbol: local, absolute, of type FILE. */
	run_toy(&result, ".file \"x.c\"\nt.nop\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.symbols.count, 5);
	symbol = zc_obj_symbol_at(&result.obj, 1);
	CHECK_STR(symbol->name, "x.c");
	CHECK_U64(symbol->type, ZC_STT_FILE);
	CHECK_U64(symbol->binding, ZC_STB_LOCAL);
	CHECK_U64(symbol->section, ZC_OBJ_ABS);
	symbol = zc_obj_symbol_at(&result.obj, 2);
	CHECK_U64(symbol->type, ZC_STT_SECTION);
	run_free(&result);

	/* The debug-table form with a number is dropped. */
	run_toy(&result, ".file 1 \"foo.c\"\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.obj.symbols.count, 4);
	run_free(&result);

	/* A file directive needs a name. */
	expect_failure(".file\n", "expected a file name");
	expect_failure(".file foo\n", "expected a file name");
}

/* Checks dir ignored. */
static void
test_dir_ignored(void)
{
	static const unsigned char one_nop[] = { 0 };
	struct run result;

	/* These directives are accepted with any arguments and have no effect. */
	run_toy(&result,
		".ident \"GCC: (x) 1\"\n.loc 1 2 3 is_stmt 0\n.cfi_startproc\n.cfi_def_cfa_offset 16\n"
		".cfi_escape 0x10, 0x06\n.cfi_endproc\n.addrsig\n.addrsig_sym foo\nt.nop\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 0);
	expect_bytes(&result, ".text", one_nop, 1);
	CHECK(run_symbol(&result, "foo") == NULL);
	run_free(&result);
}

/* Checks dir unknown error. */
static void
test_dir_unknown_error(void)
{
	struct run result;
	int said;

	/* An unknown directive is one error, and assembly goes on after it. */
	run_toy(&result, ".frobnicate 1, \"x\"\nt.nop\n");
	CHECK_I64(result.status, -1);
	CHECK_U64(result.diag.error_count, 1);
	said = run_said(&result, "unknown directive '.frobnicate'");
	CHECK_I64(said, 1);
	CHECK_U64(run_section(&result, ".text")->data.length, 1);
	run_free(&result);
}

/* Checks dir bss nonzero error. */
static void
test_dir_bss_nonzero_error(void)
{
	struct run result;

	/* Only zeros go into a section with no contents. */
	expect_failure(".bss\n.byte 1\n", "non-zero data");
	expect_failure(".bss\n.ascii \"a\"\n", "non-zero data");
	expect_failure(".bss\nt.abs32 foo\n", "NOBITS");
	run_toy(&result, ".bss\n.byte 0\n.asciz \"\"\n.byte 0,0\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(run_section(&result, ".bss")->size, 4);
	CHECK_U64(run_section(&result, ".bss")->data.length, 0);
	run_free(&result);
}

/* Checks dir target hook. */
static void
test_dir_target_hook(void)
{
	static const unsigned char expected[] = { 1, 0, 1, 9 };

	/* The target's directives are tried first, and the core's follow for the rest. */
	expect_toy_bytes(".toyflag\n.toyflag 0\n.toyflag\n.byte 9\n", ".text", expected, 4);
}

/* Runs an assembly in a child process and tells whether it was killed by an abort: 1 or 0. */
static int
assembly_aborts(
	const char *source)
{
	struct run result;
	int wait_status;
	pid_t child;
	pid_t waited;

	/* Flushes the output so that the child does not repeat it. */
	fflush(stdout);
	child = fork();
	if (child == 0) {
		/* The child assembles, with its error output thrown away, and ends normally if nothing aborts. */
		check_child_no_core();
		freopen("/dev/null", "w", stderr);
		run_toy(&result, source);
		run_free(&result);
		_exit(0);
	}

	/* Waits for the child and looks at how it ended. */
	waited = waitpid(child, &wait_status, 0);
	CHECK(waited == child);
	if (WIFSIGNALED(wait_status) && WTERMSIG(wait_status) == SIGABRT)
		return 1;

	/* It ended in some other way. */
	return 0;
}

/* Checks dir target state. */
static void
test_dir_target_state(void)
{
	static const unsigned char expected[] = { 2, 4, 1, 6 };
	int aborted;

	/* The state is kept across statements and per slot; the toy writes the running total. */
	expect_toy_bytes(".toystate 2\n.toystate 2\n.toystate 1, 3\n.toystate 5, 3\n", ".text", expected, 4);

	/* A slot outside the table is a bug of the target and stops the program. */
	aborted = assembly_aborts(".toystate 1, 7\n");
	CHECK_I64(aborted, 0);
	aborted = assembly_aborts(".toystate 1, 8\n");
	CHECK_I64(aborted, 1);
}

/* Checks dir section default lookup order. */
static void
test_dir_section_default_lookup_order(void)
{
	struct run result;

	/* An exact row is found before a prefix row: the GNU stack note is not a note section. */
	run_toy(&result,
		".section .note.GNU-stack\n.section .note.x\n.section .text.hot\n.section .init_array.5\n"
		".section .data.rel\n.section .rodata.str1.1\n.section .comment\n.section .bss.z\n.section .note\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 0);
	expect_section(&result, ".note.GNU-stack", ZC_SHT_PROGBITS, 0, 0);
	expect_section(&result, ".note.x", ZC_SHT_NOTE, ZC_SHF_ALLOC, 0);
	expect_section(&result, ".text.hot", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 0);
	expect_section(&result, ".init_array.5", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".data.rel", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".rodata.str1.1", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 0);
	expect_section(&result, ".comment", ZC_SHT_PROGBITS, ZC_SHF_MERGE | ZC_SHF_STRINGS, 1);
	expect_section(&result, ".bss.z", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 0);
	expect_section(&result, ".note", ZC_SHT_NOTE, ZC_SHF_ALLOC, 0);
	run_free(&result);

	/* A prefix matches the name itself or the name and a '.', not any longer name. */
	run_toy(&result, ".section .textual\n.section .noted\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 2);
	expect_section(&result, ".textual", ZC_SHT_PROGBITS, 0, 0);
	expect_section(&result, ".noted", ZC_SHT_PROGBITS, 0, 0);
	run_free(&result);
}

/* Checks dir tls sections. */
static void
test_dir_tls_sections(void)
{
	struct run result;

	/* The thread-local sections have their flags by default, and .type gives STT_TLS. */
	run_toy(&result,
		".section .tdata\n.long 1\n.section .tbss,\"awT\",@nobits\n.zero 8\n"
		".section .tbss.x\n.type tv, @tls_object\ntv: .zero 4\n.size tv, 4\n");
	CHECK_I64(result.status, 0);
	expect_section(&result, ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 0);
	expect_section(&result, ".tbss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 0);
	expect_section(&result, ".tbss.x", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 0);
	CHECK_U64(run_section(&result, ".tbss")->size, 8);
	expect_symbol(&result, "tv", ZC_STB_LOCAL, ZC_STT_TLS, ZC_STV_DEFAULT, 6, 0, 4);
	run_free(&result);
}

/* Tells whether a source line uses the directive: ".name" at the start of a statement, followed by a blank, the end or a comma. */
static int
source_uses(
	const char *source,
	const char *name)
{
	char pattern[32];
	const char *found;
	size_t length;
	char before;
	char after;

	/* Looks for every occurrence of the directive's spelling. */
	sprintf(pattern, ".%s", name);
	length = strlen(pattern);
	found = strstr(source, pattern);
	while (found != NULL) {
		before = '\n';
		if (found != source)
			before = found[-1];
		after = found[length];
		if (before == '\n' || before == ' ' || before == '\t') {
			if (after == '\0' || after == '\n' || after == ' ' || after == '\t')
				return 1;
		}
		found = strstr(found + 1, pattern);
	}

	/* No statement of the source starts with the directive. */
	return 0;
}

/* Checks .err, .error, .warning and .print. */
static void
test_dir_messages(void)
{
	struct run result;
	int said;

	/* The messages, the fixed texts and the operand that is not a string. */
	expect_failure(".err\n", ".err encountered");
	expect_failure(".err junk\n", ".err encountered");
	expect_failure(".error \"stop here\"\n", "stop here");
	expect_failure(".error \"a\\tb\"\n", "a\tb");
	expect_failure(".error\n", ".error directive invoked in source file");
	expect_failure(".error 1\n", "must be a quoted string");
	expect_failure(".print 1\n", "expected a quoted string after .print");
	expect_failure(".error \"x\" junk\n", "junk at the end");

	/* A skipped branch does nothing. */
	run_toy(&result, ".if 0\n.err\n.error \"never\"\n.warning \"never\"\n.print \"never\"\n.endif\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 0);
	run_free(&result);

	/* A warning does not fail the assembly, with its text or with the fixed one. */
	run_toy(&result, ".warning \"w\"\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 1);
	said = run_said(&result, "w");
	CHECK_I64(said, 1);
	run_free(&result);
	run_toy(&result, ".warning\n");
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.warning_count, 1);
	said = run_said(&result, ".warning directive invoked in source file");
	CHECK_I64(said, 1);
	run_free(&result);

	/* Text after the string gives only the statement's own error. */
	run_toy(&result, ".warning \"w\" junk\n");
	CHECK_U64(result.diag.warning_count, 0);
	run_free(&result);
}

/* Checks dir every directive used. */
static void
test_dir_every_directive_used(void)
{
	static const char *const sources[] = {
		".text", ".data", ".bss", ".rodata",
		".section .x,\"a\"", ".pushsection .y,\"a\"\n.popsection", ".data\n.text\n.previous",
		".globl a", ".global a", ".local a", ".weak a",
		".hidden a", ".protected a", ".internal a",
		"a: t.nop\n.type a, @function", "a: t.nop\n.size a, 1",
		".align 2", ".p2align 2", ".balign 4",
		".byte 1", ".short 1", ".2byte 1", ".hword 1", ".long 1", ".4byte 1", ".int 1", ".quad 1", ".8byte 1", ".word 1",
		".float 1", ".single 1", ".double 1",
		".zero 1", ".skip 1", ".space 1", ".org 0", ".fill 1",
		".ascii \"a\"", ".asciz \"a\"", ".string \"a\"",
		".comm c, 4", ".lcomm l, 4",
		".set s, 1", ".equ s, 1", "s = 1",
		".file \"f\"", ".ident \"x\"", ".loc 1 1", ".addrsig", ".addrsig_sym x", ".cfi_startproc", ".cfi_endproc",
		".warning \"w\"", ".if 0\n.print \"p\"\n.endif", ".if 0\n.err\n.endif", ".if 0\n.error\n.endif"
	};
	static const char *const names[] = {
		"text", "data", "bss", "rodata", "section", "pushsection", "popsection", "previous",
		"globl", "global", "local", "weak", "hidden", "protected", "internal", "type", "size",
		"align", "p2align", "balign", "byte", "short", "2byte", "hword", "long", "4byte", "int", "quad", "8byte", "word", "float", "single", "double",
		"zero", "skip", "space", "org", "fill", "ascii", "asciz", "string", "comm", "lcomm", "set", "equ", "file",
		"ident", "loc", "addrsig", "addrsig_sym", "cfi_startproc", "err", "error", "warning", "print"
	};
	struct run result;
	size_t index;
	size_t other;
	int used;

	/* Every line of the list assembles by itself. */
	for (index = 0;
	     index < ZC_COUNTOF(sources);
	     index++) {
		run_toy(&result, sources[index]);
		CHECK_I64(result.status, 0);
		if (result.status != 0)
			printf("directive source failed: %s\n", sources[index]);
		run_free(&result);
	}

	/* Every core directive name, and the "cfi_" family, is the start of a statement of some line. */
	for (index = 0;
	     index < ZC_COUNTOF(names);
	     index++) {
		used = 0;
		for (other = 0;
		     other < ZC_COUNTOF(sources);
		     other++) {
			if (source_uses(sources[other], names[index]))
				used = 1;
		}
		CHECK_I64(used, 1);
		if (!used)
			printf("directive not used: %s\n", names[index]);
	}
	CHECK_U64(ZC_COUNTOF(names), 55);
}

/* Checks the floating-point data directives. */
static void
test_dir_float(void)
{
	/*
	 * IEEE 754 binary32 and binary64, least significant byte first: 1.5 is
	 * 0x3fc00000 and 0x3ff8000000000000, 0.1 rounds to 0x3dcccccd and
	 * 0x3fb999999999999a, 2.0 is 0x40000000, and 16777217 (2^24 + 1) ties to
	 * the even 0x4b800000.
	 */
	static const unsigned char values[] = {
		0x00, 0x00, 0xc0, 0x3f, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0x3f,
		0xcd, 0xcc, 0xcc, 0x3d, 0x9a, 0x99, 0x99, 0x99, 0x99, 0x99, 0xb9, 0x3f,
		0x00, 0x00, 0x00, 0x40,
		0x00, 0x00, 0x80, 0x4b
	};
	/* 1, .5, 5., 1e10 (0x501502f9), 1E-3 (0x3a83126f), +1.5, -1.5, 010 (ten), -0.0, inf, -Infinity, 0x1.8p1 (three). */
	static const unsigned char forms[] = {
		0x00, 0x00, 0x80, 0x3f, 0x00, 0x00, 0x00, 0x3f, 0x00, 0x00, 0xa0, 0x40,
		0xf9, 0x02, 0x15, 0x50, 0x6f, 0x12, 0x83, 0x3a,
		0x00, 0x00, 0xc0, 0x3f, 0x00, 0x00, 0xc0, 0xbf, 0x00, 0x00, 0x20, 0x41,
		0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x80, 0x7f, 0x00, 0x00, 0x80, 0xff,
		0x00, 0x00, 0x40, 0x40
	};
	/* A NaN has every bit set below the sign, which follows the text: nan, -nan in binary32 and binary64. */
	static const unsigned char not_numbers[] = {
		0xff, 0xff, 0xff, 0x7f, 0xff, 0xff, 0xff, 0xff,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x7f,
		0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff
	};
	/* -1.5 as binary64 is 0xbff8000000000000. */
	static const unsigned char negative_double[] = { 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xf8, 0xbf };
	/* The same 1.5 and 0.1 with the most significant byte first. */
	static const unsigned char big[] = {
		0x3f, 0xc0, 0x00, 0x00,
		0x3f, 0xb9, 0x99, 0x99, 0x99, 0x99, 0x99, 0x9a
	};
	/* A label before the directive, numeric labels and blanks before the colon. */
	static const unsigned char labelled[] = {
		0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40
	};
	static const char *const refused[] = {
		".float 1.5f", ".float 1+1", ".float (1.5)", ".float foo", ".float 1 .5", ".float --1", ".float 0x1.8p",
		".float 1.5e", ".float 1e39", ".double 1e400", ".float 1,", ".float ,1"
	};
	struct run result;
	char source[64];
	size_t index;

	expect_toy_bytes(".data\n.float 1.5\n.double 1.5\n.single 0.1\n.double 0.1\n.float 2.0\n.float 16777217\n", ".data", values, sizeof(values));
	expect_toy_bytes(".data\n.float 1, .5 ,5.,1e10,\t1E-3 , +1.5,-1.5,010,-0.0,inf,-Infinity,0x1.8p1\n", ".data", forms, sizeof(forms));
	expect_toy_bytes(".data\n.float NaN, -nan\n.double +NAN, -nan\n", ".data", not_numbers, sizeof(not_numbers));
	expect_toy_bytes(".data\n.double -1.5\n", ".data", negative_double, sizeof(negative_double));
	expect_toy_bytes(".data\na:\n.float 2.0\nb : .float 2.0\n1: .float 2.0\n.float\n", ".data", labelled, sizeof(labelled));

	/* A big-endian target takes the bytes reversed. */
	run_cpu(&result, &zc_target_ppc32, "#", ".data\n.float 1.5\n.double 0.1\n");
	CHECK_I64(result.status, 0);
	expect_bytes(&result, ".data", big, sizeof(big));
	run_free(&result);

	/* Text that is no constant, and a value past the format, are refused. */
	for (index = 0;
	     index < ZC_COUNTOF(refused);
	     index++) {
		sprintf(source, ".data\n%s\n", refused[index]);
		run_toy(&result, source);
		CHECK_I64(result.status, -1);
		if (result.status != -1)
			printf("accepted: %s\n", refused[index]);
		run_free(&result);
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
	test_dir_default_sections_order();
	test_dir_section_flags_types();
	test_dir_section_redefine_error();
	test_dir_section_retain();
	test_dir_push_pop_previous();
	test_dir_binding_visibility();
	test_dir_type_size();
	test_dir_align_x86_vs_p2();
	test_dir_align_fill_max();
	test_dir_align_instructions();
	test_dir_data_sizes_and_ranges();
	test_dir_word_per_target();
	test_dir_data_endian();
	test_dir_float();
	test_dir_word_two_bytes();
	test_dir_section_group();
	test_dir_section_group_forms();
	test_dir_section_group_names();
	test_dir_section_group_signatures();
	test_dir_strings();
	test_dir_space();
	test_dir_org();
	test_dir_fill();
	test_dir_comm_lcomm();
	test_dir_set_equ_assign();
	test_dir_file_symbol();
	test_dir_ignored();
	test_dir_unknown_error();
	test_dir_bss_nonzero_error();
	test_dir_target_hook();
	test_dir_target_state();
	test_dir_section_default_lookup_order();
	test_dir_tls_sections();
	test_dir_messages();
	test_dir_every_directive_used();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_dir");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
