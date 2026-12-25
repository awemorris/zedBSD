/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the assembler's text blocks: .macro, .rept, .irp and .irpc,
 * .exitm and .purgem, and of the conditional directives.
 *
 * Every program below puts its result in the bytes of .text with .byte, so
 * that the expected bytes are worked out by hand from the arguments: the
 * test never copies what the assembler wrote.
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
	char buffer[16384];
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

/* Counts the occurrences of the text in the diagnostics of a run. */
static unsigned
run_count(
	struct run *result,
	const char *needle)
{
	char buffer[65536];
	size_t count;
	size_t needle_length;
	const char *found;
	unsigned seen;

	/* Reads back everything written so far. */
	fflush(result->stream);
	rewind(result->stream);
	count = fread(buffer, 1, sizeof(buffer) - 1, result->stream);
	buffer[count] = '\0';
	fseek(result->stream, 0, SEEK_END);

	/* Counts the places the text occurs at. */
	seen = 0;
	needle_length = strlen(needle);
	found = strstr(buffer, needle);
	while (found != NULL) {
		seen++;
		found = strstr(found + needle_length, needle);
	}

	/* Reports how many were found. */
	return seen;
}

/* Checks that a finished run's .text holds exactly the bytes. */
static void
expect_text(
	struct run *result,
	const unsigned char *expected,
	size_t size)
{
	const struct zc_obj_section *section;
	uint32_t index;

	index = zc_obj_find_section(&result->obj, ".text");
	CHECK(index != ZC_OBJ_NONE);
	if (index == ZC_OBJ_NONE)
		return;
	section = zc_obj_section_at(&result->obj, index);
	CHECK_U64(section->data.length, size);
	if (section->data.length == size && size > 0)
		CHECK_MEM(section->data.data, expected, size);
}

/* Assembles text with the toy target and checks the bytes of .text. */
static void
expect_bytes(
	const char *source,
	const unsigned char *expected,
	size_t size)
{
	struct run result;

	run_with(&result, &as_toy_ops, source);
	CHECK_I64(result.status, 0);
	CHECK_U64(result.diag.error_count, 0);
	expect_text(&result, expected, size);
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

	run_with(&result, &as_toy_ops, source);
	CHECK_I64(result.status, -1);
	said = run_said(&result, needle);
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks a macro with a default value, a call that omits it and one that gives it. */
static void
test_macro_default_value(void)
{
	static const unsigned char expected[] = { 1, 7, 2, 3 };

	/* m 1 leaves b at its default 7; m 2, 3 gives b the value 3. */
	expect_bytes(".macro m a, b=7\n"
		     ".byte \\a, \\b\n"
		     ".endm\n"
		     "m 1\n"
		     "m 2, 3\n",
		     expected, sizeof(expected));
}

/* Checks keyword arguments, an empty argument, and arguments separated by blanks. */
static void
test_macro_argument_forms(void)
{
	static const unsigned char keyword[] = { 6, 5 };
	static const unsigned char empty[] = { 1, 7, 3 };
	static const unsigned char blanks[] = { 1, 2, 3 };
	static const unsigned char with_operator[] = { 3, 3 };
	static const unsigned char blank_empty[] = { 1, 7, 3 };
	static const unsigned char blank_first[] = { 6, 9 };
	static const unsigned char blank_irp[] = { 5, 5, 5 };
	static const unsigned char blank_default[] = { 2 };

	/* b=5 and a=6 are given by name, in any order: the bytes are a then b. */
	expect_bytes(".macro m a, b:req\n"
		     ".byte \\a\n"
		     ".byte \\b\n"
		     ".endm\n"
		     "m b=5, a=6\n",
		     keyword, sizeof(keyword));

	/* An empty second argument keeps the default 7. */
	expect_bytes(".macro m a, b=7, c\n"
		     ".byte \\a, \\b, \\c\n"
		     ".endm\n"
		     "m 1,,3\n",
		     empty, sizeof(empty));

	/* Blanks between arguments separate them. */
	expect_bytes(".macro m a, b, c\n"
		     ".byte \\a, \\b, \\c\n"
		     ".endm\n"
		     "m 1 2 3\n",
		     blanks, sizeof(blanks));

	/* A blank before an empty argument is not part of it: the second argument keeps its default. */
	expect_bytes(".macro m a, b=7, c\n"
		     ".byte \\a, \\b, \\c\n"
		     ".endm\n"
		     "m 1, , 3\n",
		     blank_empty, sizeof(blank_empty));

	/* The first argument is left empty, so the parameter keeps its default 6. */
	expect_bytes(".macro m a=6, b\n"
		     ".byte \\a, \\b\n"
		     ".endm\n"
		     "m , 9\n",
		     blank_first, sizeof(blank_first));

	/* An empty value in a list still runs the body: three values, three bytes. */
	expect_bytes(".irp r, 1, , 2\n"
		     ".byte 5\n"
		     ".endr\n",
		     blank_irp, sizeof(blank_irp));

	/* An empty default value, with blanks around it, leaves the other parameter alone. */
	expect_bytes(".macro m a= , b=2\n"
		     ".byte \\b\n"
		     ".endm\n"
		     "m\n",
		     blank_default, sizeof(blank_default));

	/* A blank next to an operator does not: the first argument is "1 + 2", which is 3. */
	expect_bytes(".macro m a, b\n"
		     ".byte \\a, \\b\n"
		     ".endm\n"
		     "m 1 + 2, 3\n",
		     with_operator, sizeof(with_operator));
}

/* Checks a vararg parameter, \() and an argument that keeps its quotes. */
static void
test_macro_vararg_separator_quotes(void)
{
	static const unsigned char vararg[] = { 1, 2, 3 };
	static const unsigned char empty_vararg[] = { 1, 2 };
	static const unsigned char separator[] = { 10 };
	static const unsigned char quoted[] = { 'a', 'b' };
	static const unsigned char inside_quotes[] = { '<', 'a', 'b', '>' };
	static const unsigned char expression[] = { 3 };

	/* The vararg parameter takes "2, 3" whole, so the body is ".byte 2, 3". */
	expect_bytes(".macro v first, rest:vararg\n"
		     ".byte \\first\n"
		     ".byte \\rest\n"
		     ".endm\n"
		     "v 1, 2, 3\n",
		     vararg, sizeof(vararg));

	/* An empty vararg leaves ".byte" with no values, which writes nothing. */
	expect_bytes(".macro db a:vararg\n"
		     ".byte \\a\n"
		     ".endm\n"
		     ".byte 1\n"
		     "db\n"
		     ".byte 2\n",
		     empty_vararg, sizeof(empty_vararg));

	/* \n\() is the text "1" then "0": the byte is ten. */
	expect_bytes(".macro m n\n"
		     ".byte \\n\\()0\n"
		     ".endm\n"
		     "m 1\n",
		     separator, sizeof(separator));

	/* The outer quotes of an argument that is one string are taken off, so the body gets ab. */
	expect_bytes(".macro s x\n"
		     ".ascii \"\\x\"\n"
		     ".endm\n"
		     "s \"ab\"\n",
		     quoted, sizeof(quoted));

	/* The body's own quotes stay around the replaced text. */
	expect_bytes(".macro s x\n"
		     ".ascii \"<\\x>\"\n"
		     ".endm\n"
		     "s \"ab\"\n",
		     inside_quotes, sizeof(inside_quotes));

	/* Quotes make an argument with blanks one argument: "1 + 2" is the expression, which is 3. */
	expect_bytes(".macro s x\n"
		     ".byte \\x\n"
		     ".endm\n"
		     "s \"1 + 2\"\n",
		     expression, sizeof(expression));

	/* A default value that is one string loses its quotes too. */
	expect_bytes(".macro s x=\" 1 + 2 \"\n"
		     ".byte \\x\n"
		     ".endm\n"
		     "s\n",
		     expression, sizeof(expression));

}

/* Checks that \@ counts macro expansions and nothing else. */
static void
test_macro_expansion_number(void)
{
	static const unsigned char expected[] = { 0, 1, 2 };

	/* A .rept in between does not count: the third expansion is number 2. */
	expect_bytes(".macro n\n"
		     ".byte \\@\n"
		     ".endm\n"
		     "n\n"
		     "n\n"
		     ".rept 2\n"
		     ".endr\n"
		     "n\n",
		     expected, sizeof(expected));
}

/* Checks .exitm in a macro, and in a repetition inside it. */
static void
test_macro_exit(void)
{
	static const unsigned char plain[] = { 5 };
	static const unsigned char inside[] = { 1, 2, 9 };
	static const unsigned char top_rept[] = { 1, 9 };
	static const unsigned char in_irp[] = { 1, 8 };

	/* The statement after .exitm is skipped. */
	expect_bytes(".macro e x\n"
		     ".byte \\x\n"
		     ".exitm\n"
		     ".byte 99\n"
		     ".endm\n"
		     "e 5\n",
		     plain, sizeof(plain));

	/* .exitm in a .rept leaves the .rept and not the macro: 1 once, then 2 after the .rept, and 9 after the call. */
	expect_bytes(".macro m\n"
		     ".rept 5\n"
		     ".byte 1\n"
		     ".exitm\n"
		     ".endr\n"
		     ".byte 2\n"
		     ".endm\n"
		     "m\n"
		     ".byte 9\n",
		     inside, sizeof(inside));

	/* A .rept at the top of the source is an expansion too: 1 once, and the rest of the source runs. */
	expect_bytes(".rept 3\n"
		     ".byte 1\n"
		     ".exitm\n"
		     ".endr\n"
		     ".byte 9\n",
		     top_rept, sizeof(top_rept));

	/* The same for .irp, which stops at its first value. */
	expect_bytes(".irp q, 1 2 3\n"
		     ".byte \\q\n"
		     ".exitm\n"
		     ".endr\n"
		     ".byte 8\n",
		     in_irp, sizeof(in_irp));
}

/* Checks macros that define and call macros. */
static void
test_macro_nesting(void)
{
	static const unsigned char defined[] = { 4 };
	static const unsigned char called[] = { 3, 9 };
	static const unsigned char wins[] = { 7 };
	static const unsigned char again[] = { 2 };
	static const unsigned char inner_rept[] = { 1, 1 };

	/* Calling outer defines inner. */
	expect_bytes(".macro outer\n"
		     ".macro inner v\n"
		     ".byte \\v\n"
		     ".endm\n"
		     ".endm\n"
		     "outer\n"
		     "inner 4\n",
		     defined, sizeof(defined));

	/* A macro calls another with its own argument and with a fixed one. */
	expect_bytes(".macro a x\n"
		     ".byte \\x\n"
		     ".endm\n"
		     ".macro b y\n"
		     "a \\y\n"
		     "a 9\n"
		     ".endm\n"
		     "b 3\n",
		     called, sizeof(called));

	/* A macro is looked up before the mnemonics. */
	expect_bytes(".macro t.nop\n"
		     ".byte 7\n"
		     ".endm\n"
		     "t.nop\n",
		     wins, sizeof(wins));

	/* A purged macro can be defined again. */
	expect_bytes(".macro m\n"
		     ".byte 1\n"
		     ".endm\n"
		     ".purgem m\n"
		     ".macro m\n"
		     ".byte 2\n"
		     ".endm\n"
		     "m\n",
		     again, sizeof(again));

	/* A .rept inside a macro is text of the body until the macro is called. */
	expect_bytes(".macro m\n"
		     ".rept 2\n"
		     ".byte 1\n"
		     ".endr\n"
		     ".endm\n"
		     "m\n",
		     inner_rept, sizeof(inner_rept));
}

/* Checks .rept, .irp and .irpc, including nesting. */
static void
test_repeat_blocks(void)
{
	static const unsigned char rept[] = { 7, 7, 7 };
	static const unsigned char irp[] = { 1, 2, 3 };
	static const unsigned char irpc[] = { 4, 5, 6 };
	static const unsigned char nested[] = { 3, 3, 4, 3, 3, 4 };
	static const unsigned char mixed[] = { 7, 8, 7, 8 };
	static const unsigned char empty_list[] = { 9 };
	static const unsigned char irpc_blank[] = { 1, 2 };

	/* The body is run three times. */
	expect_bytes(".rept 3\n.byte 7\n.endr\n", rept, sizeof(rept));

	/* A count of zero runs it never. */
	expect_bytes(".rept 0\n.byte 7\n.endr\n", NULL, 0);

	/* The count is an expression, here 1 + 2. */
	expect_bytes(".rept 1 + 2\n.byte 7\n.endr\n", rept, sizeof(rept));

	/* Each value, with commas or with blanks. */
	expect_bytes(".irp r, 1, 2, 3\n.byte \\r\n.endr\n", irp, sizeof(irp));
	expect_bytes(".irp r, 1 2 3\n.byte \\r\n.endr\n", irp, sizeof(irp));

	/* Each character of the text. */
	expect_bytes(".irpc c, 456\n.byte \\c\n.endr\n", irpc, sizeof(irpc));

	/* Blanks in the text are not characters, as in the GNU assembler. */
	expect_bytes(".irpc c, 1 2\n.byte \\c\n.endr\n", irpc_blank, sizeof(irpc_blank));

	/* An empty list still runs the body once. */
	expect_bytes(".irp r\n.byte 9\n.endr\n", empty_list, sizeof(empty_list));

	/* An inner .endr belongs to the inner block: (3, 3, then 4) twice. */
	expect_bytes(".rept 2\n"
		     ".rept 2\n"
		     ".byte 3\n"
		     ".endr\n"
		     ".byte 4\n"
		     ".endr\n",
		     nested, sizeof(nested));

	/* An .irp inside a .rept runs in every repetition. */
	expect_bytes(".rept 2\n"
		     ".irp q, 7 8\n"
		     ".byte \\q\n"
		     ".endr\n"
		     ".endr\n",
		     mixed, sizeof(mixed));
}

/* Checks the mistakes of the block directives. */
static void
test_block_errors(void)
{
	/* A closing directive with nothing open. */
	expect_failure(".endm\n", "'.endm' without '.macro'");
	expect_failure(".endr\n", "'.endr' without");
	expect_failure(".exitm\n", "'.exitm' outside a macro");

	/* A block that the source does not close. */
	expect_failure(".macro m\n", "'.macro' without '.endm'");
	expect_failure(".rept 2\n.byte 1\n", "'.rept' without '.endr'");
	expect_failure(".irp x, 1\n", "'.irp' without '.endr'");
	expect_failure(".irpc x, 1\n", "'.irpc' without '.endr'");

	/* Nothing may follow the closing directive. */
	expect_failure(".macro m\n.endm x\n", "junk at the end of the statement");

	/* The operands of the opening directive. */
	expect_failure(".macro m a:bogus\n.endm\n", "unknown qualifier");
	expect_failure(".macro m a, a\n.endm\n", "appears twice");
	expect_failure(".macro m a:vararg, b\n.endm\n", "must be the last");
	expect_failure(".macro\n.endm\n", "expected the name of the macro");
	expect_failure(".rept -1\n.endr\n", "negative");
	expect_failure(".rept undefined_symbol\n.endr\n", "must be a constant");
	expect_failure(".rept 2 3\n.endr\n", "junk at the end of the statement");
	expect_failure(".irp\n.endr\n", "expected the name of a parameter");

	/* Defining a name twice, and forgetting one that does not exist. */
	expect_failure(".macro m\n.endm\n.macro m\n.endm\n", "macro 'm' is already defined");

	/* A string that is not closed and ends in a backslash, given to a macro, is not read past the text. */
	expect_bytes(".macro s x\n.endm\ns \"x\\\n", NULL, 0);
	expect_failure(".purgem nothing\n", "no macro 'nothing' to purge");
}

/* Checks the mistakes of a call. */
static void
test_call_errors(void)
{
	/* More arguments than parameters. */
	expect_failure(".macro m a\n.endm\nm 1, 2\n", "too many arguments to macro 'm'");

	/* A required parameter without a value. */
	expect_failure(".macro m a:req\n.endm\nm\n", "needs a value for 'a'");

	/* A name differs by case: "m" is no macro, so it is read as an instruction. */
	expect_failure(".macro M\n.byte 1\n.endm\nm\n", "unknown");

	/* A block that the expansion opens must end in it. */
	expect_failure(".macro m\n.rept 2\n.endm\nm\n.endr\n", "not ended in the same expansion");

	/* A macro that calls itself without end stops at the limit. */
	expect_failure(".macro r\nr\n.endm\nr\n", "nested more than 100 deep");
}

/* Checks that an error in an expansion points at the body and names the macro. */
static void
test_expansion_diagnostics(void)
{
	struct run result;
	int said;

	/* The bad directive is on line 2 of the source; the call is on line 4. */
	run_with(&result,
		 &as_toy_ops,
		 ".macro m\n"
		 ".nosuchdirective\n"
		 ".endm\n"
		 "m\n");
	CHECK_I64(result.status, -1);
	said = run_said(&result, "t.s:2");
	CHECK_I64(said, 1);
	said = run_said(&result, "in the expansion of macro 'm'");
	CHECK_I64(said, 1);
	said = run_said(&result, "t.s:4");
	CHECK_I64(said, 1);
	run_free(&result);

	/* The body of a block whose opening line was wrong is skipped and not assembled. */
	run_with(&result, &as_toy_ops, ".macro m a, a\n.byte 1\n.endm\n");
	CHECK_I64(result.status, -1);
	expect_text(&result, NULL, 0);
	run_free(&result);
}

/* Checks that a recursion stopped at the limit names the macro once. */
static void
test_recursion_note(void)
{
	struct run result;
	unsigned notes;

	/* A hundred expansions are active when the limit is reached, and only the innermost is named. */
	run_with(&result, &as_toy_ops, ".macro r\nr\n.endm\nr\n");
	CHECK_I64(result.status, -1);
	notes = run_count(&result, "in the expansion of macro 'r'");
	CHECK_U64(notes, 1);
	run_free(&result);
}

/* Checks the CPUs that assemble in passes. */
static void
test_passes(void)
{
	struct run result;
	static const unsigned char numbered[] = { 0xB0, 0xFE, 0, 1 };
	int said;

	/*
	 * The branch to itself takes two passes to settle on its short form
	 * 0xB0 0xFE; the numbers of the expansions start again in each pass, so
	 * the final bytes are 0 and 1.
	 */
	run_with(&result,
		 &as_toy_relax_ops,
		 "top:\n"
		 "t.br top\n"
		 ".macro n\n"
		 ".byte \\@\n"
		 ".endm\n"
		 "n\n"
		 "n\n");
	CHECK_I64(result.status, 0);
	expect_text(&result, numbered, sizeof(numbered));
	run_free(&result);

	/* A count that is a distance over a branch the layout may lengthen is refused. */
	run_with(&result,
		 &as_toy_relax_ops,
		 "a:\n"
		 "t.br b\n"
		 "b:\n"
		 ".rept b - a\n"
		 ".byte 5\n"
		 ".endr\n");
	CHECK_I64(result.status, -1);
	said = run_said(&result, "known before the layout");
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks the same distance as a count where the layout is final at once. */
static void
test_label_distance_count(void)
{
	static const unsigned char expected[] = { 0, 5 };

	/* One t.nop between a and b: the distance is 1, so the body runs once. */
	expect_bytes("a:\n"
		     "t.nop\n"
		     "b:\n"
		     ".rept b - a\n"
		     ".byte 5\n"
		     ".endr\n",
		     expected, sizeof(expected));
}

/* Checks the conditional directives: every test, every branch, and nesting. */
static void
test_conditionals(void)
{
	static const unsigned char first[] = { 1 };
	static const unsigned char second[] = { 2 };
	static const unsigned char elseif_taken[] = { 2 };
	static const unsigned char defined[] = { 1, 2 };
	static const unsigned char blanks[] = { 1, 2 };
	static const unsigned char same_text[] = { 1, 3, 4 };
	static const unsigned char same_string[] = { 1, 3 };
	static const unsigned char against_zero[] = { 1, 5, 6, 7 };
	static const unsigned char nested[] = { 2, 3 };
	static const unsigned char skipped[] = { 1 };
	static const unsigned char counted[] = { 2, 1, 0 };
	static const unsigned char exited[] = { 1, 3 };
	static const unsigned char repeated[] = { 1, 1, 1 };
	static const unsigned char blank_argument[] = { 1, 2 };
	static const unsigned char forward[] = { 2 };

	/* .if takes the first branch when the value is not zero, and .else otherwise. */
	expect_bytes(".if 1\n.byte 1\n.else\n.byte 2\n.endif\n", first, sizeof(first));
	expect_bytes(".if 0\n.byte 1\n.else\n.byte 2\n.endif\n", second, sizeof(second));
	expect_bytes(".if 1 - 1\n.byte 1\n.endif\n", NULL, 0);

	/* Only the first true branch is assembled. */
	expect_bytes(".if 0\n.byte 1\n"
		     ".elseif 1\n.byte 2\n"
		     ".elseif 1\n.byte 3\n"
		     ".else\n.byte 4\n"
		     ".endif\n",
		     elseif_taken, sizeof(elseif_taken));

	/* .ifdef, .ifndef and .ifnotdef look at symbols that have a value. */
	expect_bytes("x = 5\n"
		     ".ifdef x\n.byte 1\n.endif\n"
		     ".ifndef y\n.byte 2\n.endif\n"
		     ".ifnotdef x\n.byte 3\n.endif\n",
		     defined, sizeof(defined));

	/* A symbol named before it is defined is not defined yet, and the test does not define it. */
	expect_bytes(".ifdef later\n.byte 1\n.endif\nlater:\n.byte 2\n", forward, sizeof(forward));

	/* .ifb and .ifnb look for operands. */
	expect_bytes(".ifb\n.byte 1\n.endif\n"
		     ".ifnb x\n.byte 2\n.endif\n"
		     ".ifb x\n.byte 3\n.endif\n",
		     blanks, sizeof(blanks));

	/* .ifc compares the bytes between the blanks, and a comma in a string does not divide. */
	expect_bytes(".ifc  ab , ab\n.byte 1\n.endif\n"
		     ".ifc a,b\n.byte 2\n.endif\n"
		     ".ifnc a,b\n.byte 3\n.endif\n"
		     ".ifc \"a,b\",\"a,b\"\n.byte 4\n.endif\n",
		     same_text, sizeof(same_text));

	/* The quotes are part of the text: "a" and a are not the same. */
	expect_bytes(".ifc \"a\",a\n.byte 1\n.endif\n", NULL, 0);

	/* .ifeqs and .ifnes compare two strings. */
	expect_bytes(".ifeqs \"a\",\"a\"\n.byte 1\n.endif\n"
		     ".ifeqs \"a\",\"b\"\n.byte 2\n.endif\n"
		     ".ifnes \"a\",\"b\"\n.byte 3\n.endif\n",
		     same_string, sizeof(same_string));

	/* The tests against zero: ifeq 0 and ifle 0 hold; ifne 0, ifgt 0 and ifge -1 do not; iflt -1 does not but ifge 1 does. */
	expect_bytes(".ifeq 0\n.byte 1\n.endif\n"
		     ".ifne 0\n.byte 2\n.endif\n"
		     ".ifge -1\n.byte 3\n.endif\n"
		     ".ifgt 0\n.byte 4\n.endif\n"
		     ".ifle 0\n.byte 5\n.endif\n"
		     ".iflt -1\n.byte 6\n.endif\n"
		     ".ifge 1\n.byte 7\n.endif\n",
		     against_zero, sizeof(against_zero));

	/* An .if inside a branch that is assembled is tested; the rest of the outer branch goes on after it. */
	expect_bytes(".if 1\n"
		     ".if 0\n.byte 1\n.else\n.byte 2\n.endif\n"
		     ".byte 3\n"
		     ".endif\n",
		     nested, sizeof(nested));

	/* A branch that is not assembled is read only for the conditional directives, so its text may be anything. */
	expect_bytes(".if 0\n"
		     ".nosuchdirective\n"
		     "bogus!!! @@\n"
		     ".macro m\n"
		     ".if undefined_symbol garbage\n"
		     ".else\n"
		     ".endif\n"
		     ".endif\n"
		     ".byte 1\n",
		     skipped, sizeof(skipped));

	/* A macro or a block in a branch that is not assembled is not opened. */
	expect_bytes(".if 0\n.macro m\n.endif\n.byte 2\n", second, sizeof(second));

	/* A macro that calls itself stops where its .if says: the arguments grow 2, 2-1, 2-1-1, and compare as 2 > 0, 1 > 0, 0 > 0. */
	expect_bytes(".macro count v\n"
		     ".byte \\v\n"
		     ".if \\v > 0\n"
		     "count \\v-1\n"
		     ".endif\n"
		     ".endm\n"
		     "count 2\n",
		     counted, sizeof(counted));

	/* .exitm leaves the macro and the conditional it is in without a complaint. */
	expect_bytes(".macro m\n"
		     ".byte 1\n"
		     ".if 1\n"
		     ".exitm\n"
		     ".endif\n"
		     ".byte 2\n"
		     ".endm\n"
		     "m\n"
		     ".byte 3\n",
		     exited, sizeof(exited));

	/* An .if in the body of a .rept is tested in each repetition. */
	expect_bytes(".rept 3\n"
		     ".if 1\n.byte 1\n.else\n.byte 2\n.endif\n"
		     ".endr\n",
		     repeated, sizeof(repeated));

	/* An argument that is missing makes .ifb true, one that is given makes it false. */
	expect_bytes(".macro m a\n"
		     ".ifb \\a\n.byte 1\n.else\n.byte 2\n.endif\n"
		     ".endm\n"
		     "m\n"
		     "m 5\n",
		     blank_argument, sizeof(blank_argument));
}

/* Checks the mistakes of the conditional directives. */
static void
test_conditional_errors(void)
{
	struct run result;
	int said;

	/* A closing or continuing directive with nothing open. */
	expect_failure(".endif\n", "'.endif' without '.if'");
	expect_failure(".else\n", "'.else' without '.if'");
	expect_failure(".elseif 1\n", "'.elseif' without '.if'");

	/* An .if that is not closed. */
	expect_failure(".if 1\n", "'.if' without '.endif'");
	expect_failure(".if 0\n.ifdef x\n", "'.ifdef' without '.endif'");

	/* Branches in the wrong order. */
	expect_failure(".if 1\n.else\n.else\n.endif\n", "'.else' after '.else'");
	expect_failure(".if 1\n.else\n.elseif 1\n.endif\n", "'.elseif' after '.else'");

	/* An expression that is not known now. */
	expect_failure(".if undefined_symbol\n.endif\n", "must be a constant known before the layout");

	/* Text that does not belong. */
	expect_failure(".if 1 x\n.endif\n", "junk at the end of the statement");
	expect_failure(".if 1\n.endif junk\n", "junk at the end of the statement");
	expect_failure(".if 1\n.else junk\n.endif\n", "junk at the end of the statement");
	expect_failure(".ifdef a b\n.endif\n", "junk at the end of the statement");
	expect_failure(".ifdef\n.endif\n", "expected a symbol name");
	expect_failure(".ifc a\n.endif\n", "expected ','");
	expect_failure(".ifeqs a,\"b\"\n.endif\n", "expected a string");
	expect_failure(".ifeqs \"a\" \"b\"\n.endif\n", "expected ','");

	/* A conditional that a macro opens must end in the macro. */
	expect_failure(".macro m\n.if 1\n.endm\nm\n.endif\n", "not ended in the same expansion");

	/* A closing directive in a macro does not close an .if outside it. */
	run_with(&result, &as_toy_ops, ".if 1\n.macro m\n.endif\n.endm\nm\n");
	CHECK_I64(result.status, -1);
	said = run_said(&result, "'.endif' without '.if'");
	CHECK_I64(said, 1);
	said = run_said(&result, "in the expansion of macro 'm'");
	CHECK_I64(said, 1);
	run_free(&result);

	/* A test in error assembles no branch, the .else one included. */
	run_with(&result, &as_toy_ops, ".if undefined_symbol\n.byte 1\n.else\n.byte 2\n.endif\n.byte 3\n");
	CHECK_I64(result.status, -1);
	expect_text(&result, (const unsigned char *)"\3", 1);
	CHECK_U64(result.diag.error_count, 1);
	run_free(&result);
}

/* Checks the conditionals on the CPUs that assemble in passes. */
static void
test_conditional_passes(void)
{
	static const unsigned char settled[] = { 0xB0, 0xFE, 1, 2 };
	static const unsigned char distance[] = { 0, 1 };
	struct run result;
	int said;

	/* A symbol defined in the first pass is still defined in the second, and the bytes are the same in both. */
	run_with(&result,
		 &as_toy_relax_ops,
		 "top:\n"
		 "t.br top\n"
		 ".ifndef x\n"
		 "x = 1\n"
		 ".endif\n"
		 ".ifdef x\n"
		 ".byte 1\n"
		 ".endif\n"
		 ".if x == 1\n"
		 ".byte 2\n"
		 ".endif\n");
	CHECK_I64(result.status, 0);
	expect_text(&result, settled, sizeof(settled));
	run_free(&result);

	/* A distance over a branch the layout may lengthen is refused; one over fixed instructions, and any where the layout is final, is taken. */
	run_with(&result,
		 &as_toy_relax_ops,
		 "a:\nt.br b\nb:\n.if b - a\n.byte 1\n.endif\n");
	CHECK_I64(result.status, -1);
	said = run_said(&result, "known before the layout");
	CHECK_I64(said, 1);
	run_free(&result);
	run_with(&result,
		 &as_toy_relax_ops,
		 "a:\nt.nop\nb:\n.if b - a\n.byte 1\n.endif\n");
	CHECK_I64(result.status, 0);
	expect_text(&result, distance, sizeof(distance));
	run_free(&result);
	expect_bytes("a:\nt.nop\nb:\n.if b - a\n.byte 1\n.endif\n", distance, sizeof(distance));
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_macro_default_value();
	test_macro_argument_forms();
	test_macro_vararg_separator_quotes();
	test_macro_expansion_number();
	test_macro_exit();
	test_macro_nesting();
	test_repeat_blocks();
	test_block_errors();
	test_call_errors();
	test_expansion_diagnostics();
	test_recursion_note();
	test_passes();
	test_label_distance_count();
	test_conditionals();
	test_conditional_errors();
	test_conditional_passes();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_macro");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
