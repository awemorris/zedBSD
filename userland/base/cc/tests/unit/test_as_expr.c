/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of assembler expressions.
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

/* Evaluates an expression the way .quad does and reports it: 1 when it assembled, with the value in *value. */
static int
quad_of(
	const char *expression,
	int64_t *value)
{
	const struct zc_obj_section *data;
	struct run result;
	char text[512];
	int assembled;

	/* Assembles the expression as the only data of the .data section. */
	sprintf(text, ".data\n.quad %s\n", expression);
	run_toy(&result, text);

	/* A failed assembly has no value. */
	assembled = 0;
	*value = 0;
	if (result.status == 0) {
		data = run_section(&result, ".data");
		if (data != NULL && data->data.length == 8) {
			*value = (int64_t)zc_get_le(data->data.data, 8);
			assembled = 1;
		}
	}

	run_free(&result);

	/* Succeeded when the section held the eight bytes of the value. */
	return assembled;
}

/* Checks that assembling text fails with a message containing needle. */
static void
expect_failure(
	const char *text,
	const char *needle)
{
	struct run result;
	int said;

	run_toy(&result, text);
	CHECK_I64(result.status, -1);
	said = run_said(&result, needle);
	CHECK_I64(said, 1);
	run_free(&result);
}

/* Checks that a relocation is of the given type and addend against the named symbol. */
static void
expect_reloc(
	struct run *result,
	const char *section_name,
	size_t index,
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
	CHECK_U64(reloc->type, type);
	CHECK_I64(reloc->addend, addend);
	symbol = zc_obj_symbol_at(&result->obj, reloc->symbol);
	CHECK_STR(symbol->name, symbol_name);
}

/* One expression and the value it has, computed by hand. */
struct expression_case {
	const char *expression;
	int64_t value;
};

/* Checks expr precedence. */
static void
test_expr_precedence(void)
{
	static const struct expression_case cases[] = {
		{ "1+2*3", 7 },
		{ "(1+2)*3", 9 },
		{ "1<<2+1", 5 },
		{ "1+2<<1", 5 },
		{ "1<<3*2", 16 },
		{ "8>>1+1", 5 },
		{ "5-1<<2", 1 },
		{ "-~0", 1 },
		{ "7&3|8", 11 },
		{ "1|2^3&1", 0 },
		{ "6^3&5", 5 },
		{ "3|1+1", 4 },
		{ "1+1|3", 4 },
		{ "3+4&6", 7 },
		{ "10-2^3", 9 },
		{ "1|2==3", -1 },
		{ "10-4-3", 3 },
		{ "100/7%5", 4 },
		{ "-7/2", -3 },
		{ "-7%3", -1 },
		{ "7%-3", 1 },
		{ "7/-2", -3 },
		{ "-1>>63", 1 },
		{ "-1>>60", 15 },
		{ "-1>>0", -1 },
		{ "8>>1>>1", 2 },
		{ "5>>1", 2 },
		{ "1<<0", 1 },
		{ "!0", 1 },
		{ "!5", 0 },
		{ "!!7", 1 },
		{ "+3", 3 },
		{ "~5", -6 },
		{ "0xff&~0xf", 240 },
		{ "2*3*4", 24 },
		{ "(((1)))", 1 },
		{ "1 + 2 * (3 - 1)", 5 },
		{ "4--1", 5 },
		{ "2*-3", -6 },
		{ "3^5", 6 },
		{ "6&3", 2 },
		{ "1|2|4", 7 },
		{ "1!2", -3 },
		{ "1 ! 2", -3 },
		{ "0!0", -1 },
		{ "5!~0", 5 },
		{ "3!1+1", 0 },
		{ "2*3!1", -2 },
		{ "6&3!-1", 2 },
		{ "1!2==-3", -1 }
	};
	int64_t value;
	size_t index;
	int assembled;

	/* Each expression has the value that the precedence of the GNU assembler and LLVM gives it. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		assembled = quad_of(cases[index].expression, &value);
		CHECK_I64(assembled, 1);
		CHECK_I64(value, cases[index].value);
	}

	/* The extremes wrap around in 64-bit two's complement. */
	assembled = quad_of("1<<63", &value);
	CHECK_I64(assembled, 1);
	CHECK_U64(value, (uint64_t)1 << 63);
	assembled = quad_of("0x7fffffffffffffff+1", &value);
	CHECK_I64(assembled, 1);
	CHECK_U64(value, (uint64_t)1 << 63);
	assembled = quad_of("-9223372036854775808/-1", &value);
	CHECK_I64(assembled, 1);
	CHECK_U64(value, (uint64_t)1 << 63);
	assembled = quad_of("0xffffffffffffffff", &value);
	CHECK_I64(assembled, 1);
	CHECK_I64(value, -1);

	/* A right shift is logical: zero bits come in even into a negative value. */
	assembled = quad_of("-16>>2", &value);
	CHECK_I64(assembled, 1);
	CHECK_U64(value, ((uint64_t)0 - 16) >> 2);
	assembled = quad_of("0x8000000000000000>>63", &value);
	CHECK_I64(assembled, 1);
	CHECK_I64(value, 1);
}

/* Checks the comparison and logical operators. */
static void
test_expr_compare_logical(void)
{
	static const struct expression_case cases[] = {
		/* A comparison that holds is all ones, and one that does not is 0. */
		{ "1==1", -1 },
		{ "1==2", 0 },
		{ "1!=2", -1 },
		{ "2!=2", 0 },
		{ "1<>2", -1 },
		{ "2<>2", 0 },
		{ "2<=2", -1 },
		{ "3<=2", 0 },
		{ "3>=3", -1 },
		{ "2>=3", 0 },
		{ "1<2", -1 },
		{ "2<1", 0 },
		{ "5>3", -1 },
		{ "3>5", 0 },
		/* Comparisons are signed. */
		{ "-1<0", -1 },
		{ "-1>0", 0 },
		{ "-2<=-1", -1 },
		{ "0>=-1", -1 },
		{ "-1==-1", -1 },
		/* && and || give 1 or 0 and look only at whether a side is zero. */
		{ "1&&1", 1 },
		{ "1&&0", 0 },
		{ "0&&1", 0 },
		{ "2&&3", 1 },
		{ "0||0", 0 },
		{ "0||5", 1 },
		{ "7||0", 1 },
		{ "-1||0", 1 },
		/* They are weaker than the comparisons, and the comparisons are weaker than | ^ & << >> + - * / %. */
		{ "1==1&&2<3", 1 },
		{ "0||1&&0", 0 },
		{ "1||0&&0", 1 },
		{ "1|2==3", -1 },
		{ "1==1|0", -1 },
		{ "6&3==2", -1 },
		{ "1<<1==2", -1 },
		{ "1+1==2", -1 },
		{ "2*3>=6", -1 },
		{ "1+1<1", 0 },
		/* Parentheses and unary operators. */
		{ "(1<2)+1", 0 },
		{ "!(1==2)", 1 },
		{ "!0&&1", 1 },
		{ "(1==1)==(2==2)", -1 }
	};
	int64_t value;
	size_t index;
	int assembled;

	/* Each expression has the value worked out by hand. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		assembled = quad_of(cases[index].expression, &value);
		CHECK_I64(assembled, 1);
		CHECK_I64(value, cases[index].value);
	}

	/* A symbol takes part only in a sum or a difference. */
	expect_failure("t.abs32 foo==1\n", "too complex");
	expect_failure("t.abs32 foo&&1\n", "too complex");
	expect_failure("t.abs32 1||foo\n", "too complex");

	/* An operator without its right side is refused. */
	expect_failure("t.abs32 1==\n", "expected an expression");
	expect_failure("t.abs32 1&&\n", "expected an expression");
}

/* Checks expr symbol plus const. */
static void
test_expr_symbol_plus_const(void)
{
	static const struct {
		const char *source;
		int64_t addend;
	} cases[] = {
		{ "t.abs32 foo\n", 0 },
		{ "t.abs32 foo+4\n", 4 },
		{ "t.abs32 4+foo\n", 4 },
		{ "t.abs32 foo-4+8\n", 4 },
		{ "t.abs32 (foo+1)+2\n", 3 },
		{ "t.abs32 foo-1\n", -1 },
		{ "t.abs32 1+2+foo+3*2\n", 9 }
	};
	struct run result;
	size_t index;

	/* One external symbol plus a constant is one relocation with the constant as addend. */
	for (index = 0;
	     index < ZC_COUNTOF(cases);
	     index++) {
		run_toy(&result, cases[index].source);
		CHECK_I64(result.status, 0);
		expect_reloc(&result, ".text", 0, 101, "foo", cases[index].addend);
		run_free(&result);
	}
}

/* Checks expr difference same section. */
static void
test_expr_difference_same_section(void)
{
	static const unsigned char expected[] = {
		1, 0, 0, 0, 0, 0, 0, 0,
		4, 0, 0, 0,
		0xff, 0xff, 0xff, 0xff,
		1
	};
	const struct zc_obj_section *data;
	struct run result;

	/* The difference of two labels of one section is the distance between them, with no relocation. */
	run_toy(&result, ".text\na: t.nop\nb: t.nop\n.data\n.quad b-a\n.long b-a+3\n.long a-b\n.byte b-a\n");
	CHECK_I64(result.status, 0);
	data = run_section(&result, ".data");
	CHECK(data != NULL);
	CHECK_U64(data->data.length, sizeof(expected));
	CHECK_MEM(data->data.data, expected, sizeof(expected));
	CHECK_U64(data->relocs.count, 0);
	run_free(&result);
}

/* Assembles source and checks the two bytes the last .toyconst of it wrote at the end of .data: what the core made of the expression, then its low byte. */
static void
expect_toyconst(
	const char *source,
	unsigned char kind,
	unsigned char value)
{
	const struct zc_obj_section *data;
	struct run result;

	run_toy(&result, source);
	CHECK_I64(result.status, 0);
	data = run_section(&result, ".data");
	CHECK(data != NULL);
	if (data != NULL && data->data.length >= 2) {
		CHECK_U64(data->data.data[data->data.length - 2], kind);
		CHECK_U64(data->data.data[data->data.length - 1], value);
	}
	run_free(&result);
}

/* Checks expr layout constant. */
static void
test_expr_layout_constant(void)
{
	const struct zc_obj_section *data;
	struct run result;

	/* The distance between two labels already placed in one section is a constant when the expression is read; it is marked as depending on the layout. */
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst b-a\n", 2, 1);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst (b-a)\n", 2, 1);
	expect_toyconst(".data\na: .byte 1\n.byte 2\nb:\n.toyconst b-a+5\n", 2, 7);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst b+4-a\n", 2, 5);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst b-a-4\n", 2, 0xfd);

	/* Whatever is made of such a constant is one, through every operator and the unary ones. */
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst 10-(b-a)\n", 2, 9);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst -(b-a)\n", 2, 0xff);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst ~(b-a)\n", 2, 0xfe);
	expect_toyconst(".data\na: .byte 1\n.byte 2\nb:\n.toyconst (b-a)*3\n", 2, 6);
	expect_toyconst(".data\na: .byte 1\n.byte 2\nb:\n.toyconst (b-a)<<2\n", 2, 8);
	expect_toyconst(".data\na: .byte 1\nb:\n.toyconst +(b-a)\n", 2, 1);

	/* A label of a global or weak symbol does not matter: the distance of two labels of one section is the same whoever sees them. */
	expect_toyconst(".data\n.globl a\n.weak b\na: .byte 1\nb:\n.toyconst b-a\n", 2, 1);

	/* A name set to such a distance is one too. */
	expect_toyconst(".data\na: .byte 1\nb:\n.set d, b-a\n.toyconst d\n", 2, 1);
	expect_toyconst(".data\na: .byte 1\nb:\nd = b-a\n.toyconst d+1\n", 2, 2);

	/* A plain constant is not marked, nor is a label minus itself. */
	expect_toyconst(".data\n.toyconst 5\n", 1, 5);
	expect_toyconst(".data\na: .byte 1\n.toyconst a-a\n", 1, 0);
	expect_toyconst(".data\n.set k, 3\n.toyconst k+1\n", 1, 4);

	/* A difference that cannot be known yet stays a difference of symbols: a label not placed yet, an undefined name, labels of two sections, a name set to a label. */
	expect_toyconst(".data\na: .byte 1\n.toyconst f-a\nf:\n", 0, 0);
	expect_toyconst(".data\na: .byte 1\n.toyconst ext-a\n", 0, 0);
	expect_toyconst(".text\nb: t.nop\n.data\na: .byte 1\n.toyconst b-a\n", 0, 0);
	expect_toyconst(".data\na: .byte 1\n.set e, a\nb:\n.toyconst b-e\n", 0, 0);

	/* The distance reaches the data directives and the space directives, which could not use it before. */
	run_toy(&result, ".data\na: .byte 1\n.byte 2\nb:\n.long b-a\n.byte 9-(b-a)\n");
	CHECK_I64(result.status, 0);
	data = run_section(&result, ".data");
	CHECK(data != NULL);
	if (data != NULL) {
		CHECK_U64(data->data.length, 7);
		CHECK_U64(data->data.data[2], 2);
		CHECK_U64(data->data.data[6], 7);
		CHECK_U64(data->relocs.count, 0);
	}
	run_free(&result);
	run_toy(&result, ".data\na: .byte 1\nb: .byte 2\nc:\n.space 6-(c-a)-1, 0x55\n.byte 3\n");
	CHECK_I64(result.status, 0);
	data = run_section(&result, ".data");
	CHECK(data != NULL);
	if (data != NULL) {
		CHECK_U64(data->data.length, 6);
		CHECK_U64(data->data.data[2], 0x55);
		CHECK_U64(data->data.data[5], 3);
	}
	run_free(&result);

	/* A distance that goes forward is still not a constant for a directive that needs one at once. */
	expect_failure(".data\na: .byte 1\n.space f-a\nf:\n", "constant");
	expect_failure(".data\na: .byte 1\n.fill f-a\nf:\n", "constant");
}

/* Checks expr difference cross section error. */
static void
test_expr_difference_cross_section_error(void)
{
	struct run result;

	/* The second label is in another section than the place, so no relocation can stand for it. */
	expect_failure(".text\na: t.nop\n.data\nb: .byte 0\n.text\nt.abs32 a-b\n", "different sections");
	expect_failure(".text\na: t.nop\n.data\nb: .byte 0\n.data\n.long b-a\n", "different sections");

	/* The second label in the place's own section makes a PC-relative relocation to the first. */
	run_toy(&result, ".text\na: t.nop\n.data\nb: .byte 0\n.long a-b\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".data", 0, 114, "", 1);
	run_free(&result);
}

/* Checks expr too complex. */
static void
test_expr_too_complex(void)
{
	static const char *const sources[] = {
		"t.abs32 foo*2\n",
		"t.abs32 foo+bar\n",
		"t.abs32 -foo\n",
		"t.abs32 foo/2\n",
		"t.abs32 2-foo\n",
		"t.abs32 ~foo\n",
		"t.abs32 foo&1\n",
		"t.abs32 !foo\n",
		"t.abs32 foo!1\n",
		"t.abs32 foo<<1\n",
		"t.abs32 (foo)*2\n",
		"t.abs32 foo-bar-baz\n",
		"t.abs32 foo-bar+baz\n"
	};
	char deep[400];
	size_t index;

	/* Everything but a constant, a symbol plus a constant and a difference of two symbols is refused. */
	for (index = 0;
	     index < ZC_COUNTOF(sources);
	     index++)
		expect_failure(sources[index], "too complex");

	/* Malformed expressions are errors too. */
	expect_failure("t.abs32 (1+2\n", "missing ')'");
	expect_failure("t.abs32 +\n", "expected an expression");
	expect_failure("t.abs32 1+\n", "expected an expression");
	expect_failure("t.abs32\n", "expected an expression");
	expect_failure("t.abs32 )\n", "expected an expression");

	/* A long run of unary operators does not exhaust the stack. */
	strcpy(deep, "t.abs32 ");
	for (index = 0;
	     index < 300;
	     index++)
		strcat(deep, "-");
	strcat(deep, "1\n");
	expect_failure(deep, "nested too deeply");
}

/* Checks expr dot. */
static void
test_expr_dot(void)
{
	static const unsigned char expected[] = { 0, 0, 2, 0, 0, 0, 10, 0, 0, 0 };
	const struct zc_obj_section *data;
	struct run result;
	int64_t value;
	int assembled;

	/* "." is the offset the statement starts at, so its distance from a label is a constant. */
	run_toy(&result, ".data\na: .byte 0,0\n.long .-a\n.long .-a+4\n");
	CHECK_I64(result.status, 0);
	data = run_section(&result, ".data");
	CHECK(data != NULL);
	CHECK_U64(data->data.length, 10);
	CHECK_MEM(data->data.data + 2, expected + 2, 8);
	run_free(&result);

	/* "." stands for the current place even in a section of its own. */
	run_toy(&result, ".data\n.long 0\n.long .\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".data", 0, 112, "", 4);
	run_free(&result);

	/* A difference with "." gives a value too. */
	assembled = quad_of(".-.", &value);
	CHECK_I64(assembled, 1);
	CHECK_I64(value, 0);
}

/* Checks expr modifier. */
static void
test_expr_modifier(void)
{
	struct run result;

	/* A name after '@' goes to the target; the modifier lets "+ constant" follow. */
	run_toy(&result, "t.abs32 foo@TOY+4\nt.abs32 foo@TOY-1\n");
	CHECK_I64(result.status, 0);
	expect_reloc(&result, ".text", 0, 101, "foo", 4);
	expect_reloc(&result, ".text", 1, 101, "foo", -1);
	run_free(&result);

	/* The toy target has no relocation for a data value with a modifier, which shows the modifier reached it. */
	expect_failure(".data\n.long foo@TOY\n", "no relocation for this data size");

	/* An unknown modifier, a missing one, and any operator but plus or minus on a modified value. */
	expect_failure("t.abs32 foo@BAR\n", "unknown modifier");
	expect_failure("t.abs32 foo@\n", "expected a modifier name");
	expect_failure("t.abs32 foo@TOY*2\n", "too complex");
	expect_failure("t.abs32 2*foo@TOY\n", "too complex");
	expect_failure("t.abs32 foo@TOY-bar\n", "too complex");
}

/* Checks expr divide by zero. */
static void
test_expr_divide_by_zero(void)
{
	/* Division and remainder by zero are errors, whatever the dividend. */
	expect_failure(".data\n.quad 1/0\n", "division by zero");
	expect_failure(".data\n.quad 5%0\n", "division by zero");
	expect_failure(".data\n.quad 1/(2-2)\n", "division by zero");

	/* A shift count outside 0 to 63 is an error. */
	expect_failure(".data\n.quad 1<<64\n", "shift count");
	expect_failure(".data\n.quad 1>>-1\n", "shift count");
	expect_failure(".data\n.quad 1<<-1\n", "shift count");
}

/*
 * Builds a .quad directive in the data section into text: count opening
 * parentheses, each followed by prefix, then 1 and the closing parentheses.
 */
static void
nested_expression(
	struct zc_buf *text,
	unsigned long count,
	const char *prefix)
{
	unsigned long index;

	zc_buf_puts(text, ".data\n.quad ");
	for (index = 0; index < count; index++) {
		zc_buf_putc(text, '(');
		zc_buf_puts(text, prefix);
	}

	zc_buf_putc(text, '1');
	for (index = 0; index < count; index++)
		zc_buf_putc(text, ')');

	zc_buf_puts(text, "\n");
	zc_buf_putc(text, 0);
}

/* Checks that parentheses, and operators with them, nest to 256 levels and that deeper input is an error, not a crash. */
static void
test_expr_nesting_limit(void)
{
	static const unsigned long depths[] = { 256, 257, 100000 };
	struct zc_buf text;
	struct run result;
	unsigned which;
	int said;

	for (which = 0; which < ZC_COUNTOF(depths); which++) {
		zc_buf_init(&text);
		nested_expression(&text, depths[which], "");
		run_toy(&result, (const char *)text.data);
		zc_buf_free(&text);
		said = run_said(&result, "nested too deeply");
		if (depths[which] <= 256) {
			CHECK_I64(result.status, 0);
			CHECK_I64(said, 0);
		} else {
			CHECK_I64(result.status, -1);
			CHECK_I64(said, 1);
		}

		run_free(&result);
	}

	/* An operator before each parenthesis opens a level as well, so the product of the two limits is not a way past it. */
	zc_buf_init(&text);
	nested_expression(&text, 256, "---------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------");
	run_toy(&result, (const char *)text.data);
	zc_buf_free(&text);
	CHECK_I64(result.status, -1);
	said = run_said(&result, "nested too deeply");
	CHECK_I64(said, 1);
	run_free(&result);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_expr_precedence();
	test_expr_compare_logical();
	test_expr_symbol_plus_const();
	test_expr_difference_same_section();
	test_expr_layout_constant();
	test_expr_difference_cross_section_error();
	test_expr_too_complex();
	test_expr_dot();
	test_expr_modifier();
	test_expr_divide_by_zero();
	test_expr_nesting_limit();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
