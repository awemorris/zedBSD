/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of lines, comments and statements.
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

/* Checks that assembling text with the toy target gives the bytes in the text section. */
static void
expect_text_bytes(
	const struct zc_target *target,
	const char *comment,
	const char *source,
	const unsigned char *expected,
	size_t size)
{
	const struct zc_obj_section *text;
	struct run result;

	run_cpu(&result, target, comment, source);
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	if (text != NULL) {
		CHECK_U64(text->data.length, size);
		if (text->data.length == size && size > 0)
			CHECK_MEM(text->data.data, expected, size);
	}
	run_free(&result);
}

/* Checks that assembling text fails with the message at a place. */
static void
expect_error_at(
	const char *source,
	const char *place)
{
	struct run result;
	int said;

	run_toy(&result, source);
	CHECK_I64(result.status, -1);
	said = run_said(&result, place);
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks line markers. */
static void
test_line_markers(void)
{
	/* Without a marker the lines are counted from 1 in the name given to the assembler. */
	expect_error_at("t.nop\nt.abs8 300\n", "t.s:2: error");

	/* A marker names the line that follows it and the file. */
	expect_error_at("t.nop\n# 100 \"other.s\" 1\nt.abs8 300\n", "other.s:100: error");

	/* The marker's flags are ignored. */
	expect_error_at("# 100 \"other.s\" 1 3\nt.abs8 300\n", "other.s:100: error");

	/* Lines after a marker count on from it. */
	expect_error_at("# 20 \"m.s\"\nt.nop\nt.abs8 300\n", "m.s:21: error");

	/* The "#line" form works the same. */
	expect_error_at("#line 7 \"third.s\"\nt.abs8 300\n", "third.s:7: error");
	expect_error_at("  #  line   9 \"third.s\"\nt.abs8 300\n", "third.s:9: error");

	/* A marker with no file name keeps the file. */
	expect_error_at("# 100 \"f.s\"\nt.nop\n# 50\nt.abs8 300\n", "f.s:50: error");

	/* An escaped quote in the file name is part of the name. */
	expect_error_at("# 3 \"a\\\"b.s\"\nt.abs8 300\n", "a\"b.s:3: error");

	/* A comment that is not a marker does not move the position. */
	expect_error_at("# a comment\n# 5 apples\nt.abs8 300\n", "t.s:3: error");

	/* CR LF line ends count as one line end each. */
	expect_error_at("t.nop\r\nt.abs8 300\r\n", "t.s:2: error");

	/* A marker takes no part in the object. */
	{
		static const unsigned char expected[] = { 0, 0 };
		expect_text_bytes(&zc_target_x86_64, "#", "t.nop\n# 100 \"o.s\"\nt.nop\n", expected, 2);
	}
}

/* Checks comments per target. */
static void
test_comments_per_target(void)
{
	static const unsigned char one_nop[] = { 0 };
	static const unsigned char two_nops[] = { 0, 0 };
	static const unsigned char hash_string[] = { 'a', '#', 'b' };
	static const unsigned char slashes_string[] = { 'a', '/', '/', 'b' };
	static const unsigned char quotients[] = { 4, 3 };
	static const unsigned char colon_string[] = { 'a', ':', '/', 'b' };
	static const unsigned char note_bytes[] = {
		'h', 't', 't', 'p', ':', '/', '/', 'e', '.', 'o', 'r', 'g', '/', 'x', 0, 0
	};
	static const char note_macro[] =
	    ".macro note url, tail\n.ascii \"\\url\"\n\\tail\n.endm\nnote http://e.org/x, t.nop\nt.nop\n";
	static const struct zc_target *const x86_targets[] = { &zc_target_x86_64, &zc_target_i386 };
	static const char *const x86_errors[] = {
		"t.nop // c\n", "t.nop / c\n", ".byte 8 // 2\n"
	};
	const struct zc_obj_section *section;
	const struct zc_target *target;
	struct run result;
	size_t index;
	size_t text;
	int said;

	/* The toy x86_64 target has '#' comments, which run to the end of the line, ';' included. */
	expect_text_bytes(&zc_target_x86_64, "#", "t.nop # note ; t.nop\n", one_nop, 1);
	expect_text_bytes(&zc_target_x86_64, "#", "# whole line\nt.nop\n", one_nop, 1);
	expect_text_bytes(&zc_target_x86_64, "#", "t.nop # a \" quote\n", one_nop, 1);

	/* A comment character inside a string is part of the string. */
	expect_text_bytes(&zc_target_x86_64, "#", ".ascii \"a#b\"\n", hash_string, 3);
	expect_text_bytes(&zc_target_x86_64, "#", ".ascii \"a#b\" # tail\n", hash_string, 3);

	/* riscv64 has '#' comments too. */
	expect_text_bytes(&zc_target_riscv64, "#", "t.nop # c\nt.nop\n", two_nops, 2);

	/* arm64 has "//" comments, and a '#' that begins the line, but a '#' later marks an immediate. */
	expect_text_bytes(&zc_target_arm64, "//", "t.nop // c\n", one_nop, 1);
	expect_text_bytes(&zc_target_arm64, "//", "# whole line\nt.nop\n", one_nop, 1);
	expect_text_bytes(&zc_target_arm64, "//", "  # indented\nt.nop\n", one_nop, 1);
	expect_text_bytes(&zc_target_arm64, "//", ".ascii \"a//b\"\n", slashes_string, 4);
	run_cpu(&result, &zc_target_arm64, "//", "t.nop # x\n");
	CHECK_I64(result.status, -1);
	said = run_said(&result, "junk");
	CHECK_I64(said, 1);
	run_free(&result);

	/* On x86_64 and i386 a '/' is a comment to the end of the line where a statement may begin. */
	for (index = 0;
	     index < sizeof(x86_targets) / sizeof(x86_targets[0]);
	     index++) {
		target = x86_targets[index];
		expect_text_bytes(target, "#", "// c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "\t / a \" quote\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "t.nop; // c ; t.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "a: b.$1 :/ c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "1: // c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "a : / c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "a : b: / c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "a: b: // c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "1: / c\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", "; / x\nt.nop\n", one_nop, 1);
		expect_text_bytes(target, "#", ".byte 0; a: / c\n", one_nop, 1);
		expect_text_bytes(target, "#", "\303\251: / c\nt.nop\n", one_nop, 1);

		/* Anywhere else it is a division, or a character of a string. */
		expect_text_bytes(target, "#", ".byte 8 / 2, 9 /3\n", quotients, 2);
		expect_text_bytes(target, "#", "x = 8 /2; .byte x, 6/2\n", quotients, 2);
		expect_text_bytes(target, "#", "a: .byte 8 /2; .byte 3\n", quotients, 2);
		expect_text_bytes(target, "#", ".ascii \"a//b\"\n", slashes_string, 4);

		/* A ':' after a second word is no label's, so the '/' after it is part of the argument. */
		expect_text_bytes(target, "#", note_macro, note_bytes, sizeof(note_bytes));
		expect_text_bytes(target, "#", ".irp r a:/b\n.ascii \"\\r\"\n.endr\n", colon_string, 4);
		expect_text_bytes(target, "#", ".macro m a, b\n\\b\n.endm\nm \"x\":/y, t.nop\n", one_nop, 1);
		run_cpu(&result, target, "#", ".section .foo:/b\n.byte 1\n");
		CHECK_I64(result.status, 0);
		section = run_section(&result, ".foo:/b");
		CHECK(section != NULL);
		run_free(&result);

		/* After an instruction or an operand it ends the statement badly. */
		for (text = 0;
		     text < sizeof(x86_errors) / sizeof(x86_errors[0]);
		     text++) {
			run_cpu(&result, target, "#", x86_errors[text]);
			CHECK_I64(result.status, -1);
			run_free(&result);
		}
	}
}

/* Checks the C comments, which are blanks on every target. */
static void
test_block_comments(void)
{
	static const struct {
		const struct zc_target *target;
		const char *comment;
	} cpus[] = {
		{ &zc_target_x86_64, "#" }, { &zc_target_i386, "#" }, { &zc_target_arm64, "//" },
		{ &zc_target_riscv64, "#" }, { &zc_target_ppc32, "#" }, { &zc_target_m68k, "|" }
	};
	static const struct {
		const char *text;
		const unsigned char *bytes;
		size_t length;
	} rows[] = {
		/* Around a statement, and around the ';' and the ':' beside it. */
		{ "/* c */ t.nop\n", (const unsigned char *)"\0", 1 },
		{ "/**/t.nop/**/\n/***/t.nop/*/ */\n", (const unsigned char *)"\0\0", 2 },
		{ "t.nop; /* c ; t.nop */ t.nop\n", (const unsigned char *)"\0\0", 2 },
		{ "a:/* c */ t.nop\nb /* c */ : t.nop\n", (const unsigned char *)"\0\0", 2 },
		{ "/* a */ /* b */ t.nop /* c */ /* d */\n", (const unsigned char *)"\0", 1 },

		/* Between the tokens of an expression. */
		{ ".byte 1/**/+2, 6 /* c */ /2\n", (const unsigned char *)"\3\3", 2 },

		/* The other comment characters and the quotes mean nothing inside. */
		{ "/* # // | it's \" */ t.nop\n", (const unsigned char *)"\0", 1 },

		/* Over lines, which count as one: the text after the comment continues the statement before it. */
		{ "t.nop /* a\n b\r\n c */\nt.nop\n", (const unsigned char *)"\0\0", 2 },
		{ ".byte 1 /* a\n b */ , 2\n", (const unsigned char *)"\1\2", 2 },
		{ ".if 0\n/*\n.endif */\nt.nop\n.endif\n.byte 7\n", (const unsigned char *)"\7", 1 },

		/* Not in a string, nor in a comment to the end of the line; a line marker keeps its name. */
		{ ".ascii \"/*\"\n.ascii \"*/\"\n", (const unsigned char *)"/**/", 4 },
		{ "# /* c\nt.nop\n# */\n", (const unsigned char *)"\0", 1 },
		{ "# 7 \"a/*b.c\"\nt.nop\n", (const unsigned char *)"\0", 1 }
	};
	size_t cpu;
	size_t row;

	/* Every text means the same on every target. */
	for (cpu = 0;
	     cpu < sizeof(cpus) / sizeof(cpus[0]);
	     cpu++) {
		for (row = 0;
		     row < sizeof(rows) / sizeof(rows[0]);
		     row++)
			expect_text_bytes(cpus[cpu].target, cpus[cpu].comment, rows[row].text, rows[row].bytes, rows[row].length);
	}

	/* The lines of a comment are counted, a comment separates words, and one that never ends is an error where it begins. */
	expect_error_at("t.nop /* a\n\n*/\nt.bad\n", "t.s:4");
	expect_error_at("t.nop\nt./**/nop\n", "t.s:2");
	expect_error_at("t.nop\nt.nop /* a\nt.nop\n", "t.s:2");
	expect_error_at("t.nop /*", "t.s:1");
	expect_error_at("t.nop /* *", "t.s:1");
}

/* Checks statement separator. */
static void
test_statement_separator(void)
{
	static const unsigned char three_nops[] = { 0, 0, 0 };
	static const unsigned char two_bytes[] = { 1, 2 };
	static const unsigned char one_nop[] = { 0 };
	static const unsigned char semicolon_string[] = { 'a', ';', 'b', 0, 0 };
	static const unsigned char quote_string[] = { 'a', '"', ';', 'b' };

	/* A ';' ends a statement, and a line may hold several. */
	expect_text_bytes(&zc_target_x86_64, "#", "t.nop; t.nop ;t.nop\n", three_nops, 3);
	expect_text_bytes(&zc_target_x86_64, "#", ".byte 1;.byte 2\n", two_bytes, 2);

	/* Empty statements do nothing. */
	expect_text_bytes(&zc_target_x86_64, "#", ";;;\n", NULL, 0);
	expect_text_bytes(&zc_target_x86_64, "#", "t.nop;\n", one_nop, 1);
	expect_text_bytes(&zc_target_x86_64, "#", ";t.nop;;\n", one_nop, 1);

	/* A ';' inside a string is text, even after an escaped quote. */
	expect_text_bytes(&zc_target_x86_64, "#", ".ascii \"a;b\"; t.nop\n", semicolon_string, 4);
	expect_text_bytes(&zc_target_x86_64, "#", ".ascii \"a\\\";b\"\n", quote_string, 4);
}

/* Checks multiple labels. */
static void
test_multiple_labels(void)
{
	const struct zc_obj_symbol *symbol;
	const struct zc_obj_section *text;
	struct run result;
	size_t index;
	static const char *const names[] = { "a", "b", "c", "d", "e", "f" };
	static const uint64_t offsets[] = { 0, 0, 0, 1, 1, 2 };

	/* Several labels in front of one statement all name its place, and labels may stand alone. */
	run_toy(&result, "a: b: c: t.nop\nd:\n e: t.nop; f: t.nop\n");
	CHECK_I64(result.status, 0);
	text = run_section(&result, ".text");
	CHECK(text != NULL);
	CHECK_U64(text->data.length, 3);
	for (index = 0;
	     index < ZC_COUNTOF(names);
	     index++) {
		symbol = run_symbol(&result, names[index]);
		CHECK(symbol != NULL);
		if (symbol == NULL)
			continue;
		CHECK_U64(symbol->section, 1);
		CHECK_U64(symbol->value, offsets[index]);
		CHECK_U64(symbol->binding, ZC_STB_LOCAL);
	}
	run_free(&result);

	/* A label may precede a directive, mix with a numeric label, and carry a '$'. */
	run_toy(&result, "l: .byte 1\n1: x: 2: a$b: t.nop\n");
	CHECK_I64(result.status, 0);
	symbol = run_symbol(&result, "x");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_U64(symbol->value, 1);
	symbol = run_symbol(&result, "a$b");
	CHECK(symbol != NULL);
	run_free(&result);

	/* A label defined twice is an error, as is a '.' label and a numeric label that is not decimal. */
	expect_error_at("a: t.nop\na: t.nop\n", "already defined");
	expect_error_at(".: t.nop\n", "cannot define '.'");
	expect_error_at("0x10: t.nop\n", "decimal number");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_line_markers();
	test_comments_per_target();
	test_block_comments();
	test_statement_separator();
	test_multiple_labels();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_line");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
