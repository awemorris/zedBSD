/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the linker's reader of linker scripts.
 *
 * The tests read texts with lk_script_read and look at the tree it makes, and
 * read the refused texts with the message and the line they are refused with.
 * The expected trees follow the grammar of a linker script: the precedence
 * and associativity of the operators are those of C, and the values of the
 * constant expressions are computed here with C's arithmetic on uint64_t.
 * The linker does not evaluate expressions at this stage, so the tests walk
 * the tree with a small evaluator of their own.  The scripts of the tree are
 * read too; the ones that need a construct the reader does not take are
 * checked in the refusal tests with texts of the same constructs.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_target.h"
#include "ld/ld_script.h"

/* The size of the buffers that hold a diagnostic text. */
#define TEXT_MAX 4096

/*
 * One script of the tree and the target it is read for (NULL: not checked).
 */
struct tree_script {
	const char *path;
	const struct zc_target *target;
};

/* The script file the load test writes, named after the process. */
static char script_path[256];

/* Starts a diagnostic sink in a temporary file. */
static FILE *
open_log(
	struct zc_diag *diag)
{
	FILE *log;

	/* The diagnostics go to a file so a test can read what was said. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(diag, "ld", log);

	/* The file. */
	return log;
}

/* Reads what a sink has collected into text. */
static void
read_log(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
}

/* Reads length bytes of a script named s.ld into the arena: the tree, with the diagnostics in message. */
static struct lk_script *
read_bytes(
	struct zc_arena *arena,
	const char *text,
	size_t length,
	const struct zc_target *target,
	char *message,
	size_t size)
{
	struct lk_script *script;
	struct zc_diag diag;
	FILE *log;

	log = open_log(&diag);
	script = lk_script_read(arena, "s.ld", text, length, target, &diag);
	read_log(log, message, size);
	fclose(log);

	/* The script, or NULL when it was refused. */
	return script;
}

/* Reads a script text that must be accepted, for x86_64. */
static struct lk_script *
read_good(
	struct zc_arena *arena,
	const char *text)
{
	struct lk_script *script;
	char message[TEXT_MAX];

	/* It is accepted without a word. */
	script = read_bytes(arena, text, strlen(text), &zc_target_x86_64, message, sizeof(message));
	CHECK(script != NULL);
	CHECK_STR(message, "");
	if (script == NULL)
		printf("  refused: %s  for: %s\n", message, text);

	return script;
}

/* Checks that a script text is accepted, and releases it. */
static void
accept_script(
	const char *text)
{
	struct lk_script *script;
	struct zc_arena arena;

	/* Reads it, then lets it go. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, text);
	if (script != NULL)
		lk_script_free(script);
	zc_arena_free(&arena);
}

/* Checks that length bytes are refused on a line with a message. */
static void
check_refused_bytes(
	const char *text,
	size_t length,
	const struct zc_target *target,
	unsigned line,
	const char *said,
	const char *file,
	int at)
{
	struct lk_script *script;
	struct zc_arena arena;
	char message[TEXT_MAX];
	char expected[TEXT_MAX];

	/* The diagnostic is one line, with the path and the line of the script. */
	zc_arena_init(&arena, 0);
	script = read_bytes(&arena, text, length, target, message, sizeof(message));
	sprintf(expected, "s.ld:%u: error: %s\n", line, said);
	if (script != NULL || strcmp(message, expected) != 0)
		printf("  at %s:%d, script: %s\n", file, at, text);
	CHECK(script == NULL);
	CHECK_STR(message, expected);
	if (script != NULL)
		lk_script_free(script);
	zc_arena_free(&arena);
}

/* Checks that a text is refused for x86_64 on a line with a message. */
#define REFUSED(text, line, said) \
	check_refused_bytes((text), strlen(text), &zc_target_x86_64, (line), (said), __FILE__, __LINE__)

/* Returns the statement of an index of a list of statements, or NULL when there are not so many. */
static struct lk_statement *
statement_at(
	const struct zc_vec *statements,
	size_t index)
{
	CHECK(index < statements->count);
	if (index >= statements->count)
		return NULL;

	return *(struct lk_statement **)zc_vec_at(statements, index);
}

/* Returns the pattern of an index of an input statement. */
static const struct lk_pattern *
pattern_at(
	const struct lk_statement *statement,
	size_t index)
{
	static const struct lk_pattern none = { "", NULL, 0 };

	CHECK(index < statement->patterns.count);
	if (index >= statement->patterns.count)
		return &none;

	/* The pattern at the index. */
	return zc_vec_at(&statement->patterns, index);
}

/* Returns the name of an index of a list of names, or "" when there are not so many. */
static const char *
name_at(
	const struct zc_vec *names,
	size_t index)
{
	CHECK(index < names->count);
	if (index >= names->count)
		return "";

	return *(const char **)zc_vec_at(names, index);
}

/* The value of a constant expression, with C's arithmetic on uint64_t. */
static uint64_t
value_of(
	const struct lk_expr *expr)
{
	uint64_t a;
	uint64_t b;

	CHECK(expr != NULL);
	if (expr == NULL)
		return 0;

	/* Work the value out by the kind of the node. */
	switch (expr->kind) {
	case LK_EXPR_NUMBER:
		return expr->number;
	case LK_EXPR_UNARY:
		a = value_of(expr->a);
		if (expr->op == LK_OP_NEGATE)
			return (uint64_t)0 - a;
		if (expr->op == LK_OP_COMPLEMENT)
			return ~a;
		if (expr->op == LK_OP_NOT)
			return a == 0;
		return a;
	case LK_EXPR_CONDITIONAL:
		if (value_of(expr->a) != 0)
			return value_of(expr->b);
		return value_of(expr->c);
	case LK_EXPR_BINARY:
		a = value_of(expr->a);
		b = value_of(expr->b);
		switch (expr->op) {
		case LK_OP_LOGICAL_OR:
			return a != 0 || b != 0;
		case LK_OP_LOGICAL_AND:
			return a != 0 && b != 0;
		case LK_OP_OR:
			return a | b;
		case LK_OP_XOR:
			return a ^ b;
		case LK_OP_AND:
			return a & b;
		case LK_OP_EQUAL:
			return a == b;
		case LK_OP_NOT_EQUAL:
			return a != b;
		case LK_OP_LESS:
			return a < b;
		case LK_OP_LESS_EQUAL:
			return a <= b;
		case LK_OP_GREATER:
			return a > b;
		case LK_OP_GREATER_EQUAL:
			return a >= b;
		case LK_OP_SHIFT_LEFT:
			return a << b;
		case LK_OP_SHIFT_RIGHT:
			return a >> b;
		case LK_OP_ADD:
			return a + b;
		case LK_OP_SUBTRACT:
			return a - b;
		case LK_OP_MULTIPLY:
			return a * b;
		case LK_OP_DIVIDE:
			return a / b;
		case LK_OP_REMAINDER:
			return a % b;
		default:
			break;
		}
		break;
	default:
		break;
	}

	/* No other node can be worked out. */
	CHECK(0);
	return 0;
}

/* Checks the value of the expression of "x = TEXT;". */
static void
check_value(
	const char *text,
	uint64_t expected,
	const char *file,
	int at)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct zc_arena arena;
	char whole[512];
	uint64_t actual;

	zc_arena_init(&arena, 0);
	sprintf(whole, "SECTIONS { x = %s; }", text);
	script = read_good(&arena, whole);
	if (script != NULL) {
		statement = statement_at(&script->statements, 0);
		if (statement != NULL) {
			actual = value_of(statement->value);
			if (actual != expected)
				printf("  at %s:%d: %s\n", file, at, text);
			CHECK_U64(actual, expected);
		}
		lk_script_free(script);
	}
	zc_arena_free(&arena);
}

/* Checks the value of an expression. */
#define VALUE(text, expected) check_value((text), (expected), __FILE__, __LINE__)

/* The operators bind and group as in C; each value is worked out by hand. */
static void
test_precedence(void)
{
	/* The case of the specification: the sum is 7, the comparison 1, the "and" 1. */
	VALUE("1+2*3==7&&1", 1);

	/* Tighter before looser: each value is different when the two are swapped. */
	VALUE("2+3*4", 14);
	VALUE("20-6/2", 17);
	VALUE("17%5+1", 3);
	VALUE("1+1<<4", 32);
	VALUE("1<<4+1", 32);
	VALUE("64>>2+1", 8);
	VALUE("1<<2<5", 1);
	VALUE("5<1<<2", 0);
	VALUE("1<2==1", 1);
	VALUE("1==2<3", 1);
	VALUE("3&1==1", 1);
	VALUE("6&3==3", 0);
	VALUE("1^3&2", 3);
	VALUE("4|6^2", 4);
	VALUE("0&&1|1", 0);
	VALUE("1||0&&0", 1);
	VALUE("2&2==2", 0);
	VALUE("2==2<3", 0);
	VALUE("0!=2>1", 1);
	VALUE("1|0&0", 1);
	VALUE("4|4^4", 4);

	/* Chains group to the left. */
	VALUE("10-3-2", 5);
	VALUE("100/5/2", 10);
	VALUE("17%10%4", 3);
	VALUE("1<<2<<3", 32);

	/* The other comparisons, both ways. */
	VALUE("3<=3", 1);
	VALUE("3>=4", 0);
	VALUE("3>2", 1);
	VALUE("3!=3", 0);

	/* Parentheses override. */
	VALUE("(2+3)*4", 20);
	VALUE("10-(3-2)", 9);

	/* The unary operators bind tighter than any binary one. */
	VALUE("-1", 0xffffffffffffffffUL);
	VALUE("~0", 0xffffffffffffffffUL);
	VALUE("!5", 0);
	VALUE("!0", 1);
	VALUE("+3", 3);
	VALUE("-2*3", 0xfffffffffffffffaUL);
	VALUE("~1&3", 2);
	VALUE("- -4", 4);

	/* "?:" is the loosest and groups to the right. */
	VALUE("1?2:3", 2);
	VALUE("0?2:3", 3);
	VALUE("0?1:0?2:3", 3);
	VALUE("1?2:0?3:4", 2);
	VALUE("1?0?5:6:7", 6);
	VALUE("0||1?2:3", 2);
}

/* The numbers: decimal, "0x" and the suffixes K and M, up to the largest of 64 bits. */
static void
test_numbers(void)
{
	VALUE("0", 0);
	VALUE("4096", 4096);
	VALUE("0x10", 16);
	VALUE("0X1f", 31);
	VALUE("0xffffffff80200000", 0xffffffff80200000UL);
	VALUE("4K", 4096);
	VALUE("1k", 1024);
	VALUE("2M", 2097152);
	VALUE("3m", 3145728);
	VALUE("0x2K", 2048);
	VALUE("18446744073709551615", 0xffffffffffffffffUL);
	VALUE("0xffffffffffffffff", 0xffffffffffffffffUL);
	VALUE("18014398509481983K", 0xfffffffffffffc00UL);
	VALUE("0K", 0);

	/* A leading zero, which linkers read as octal or as decimal. */
	REFUSED("x = 010;", 1, "the number `010' starts with 0");
	REFUSED("x = 00;", 1, "the number `00' starts with 0");
	REFUSED("x = 010K;", 1, "the number `010K' starts with 0");
	REFUSED("x = 08;", 1, "the number `08' starts with 0");

	/* One past the largest, and a suffix that goes past it. */
	REFUSED("x = 18446744073709551616;", 1, "the number `18446744073709551616' is too large");
	REFUSED("x = 0x10000000000000000;", 1, "the number `0x10000000000000000' is too large");
	REFUSED("x = 18014398509481984K;", 1, "the number `18014398509481984K' is too large");
	REFUSED("x = 17592186044416M;", 1, "the number `17592186044416M' is too large");

	/* A run that starts with a digit and is no number. */
	REFUSED("x = 12abc;", 1, "expected `number', got `12abc'");
	REFUSED("x = 0x;", 1, "expected `number', got `0x'");
	REFUSED("x = 0xg;", 1, "expected `number', got `0xg'");
}

/* The assignments: every operator, "." and PROVIDE and HIDDEN. */
static void
test_assignments(void)
{
	static const struct {
		const char *text;
		int op;
	} compound[] = {
		{ "a += 5;", LK_OP_ADD },
		{ "a -= 5;", LK_OP_SUBTRACT },
		{ "a *= 5;", LK_OP_MULTIPLY },
		{ "a /= 5;", LK_OP_DIVIDE },
		{ "a <<= 5;", LK_OP_SHIFT_LEFT },
		{ "a >>= 5;", LK_OP_SHIFT_RIGHT },
		{ "a &= 5;", LK_OP_AND },
		{ "a |= 5;", LK_OP_OR }
	};
	struct lk_script *script;
	struct lk_statement *statement;
	struct zc_arena arena;
	char whole[128];
	size_t index;

	/* A plain assignment and one of the location counter. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, "a = 1;\nSECTIONS { . = 0x200000; . += 4096; b = . ; }");
	if (script != NULL) {
		CHECK_U64(script->statements.count, 4);
		statement = statement_at(&script->statements, 0);
		CHECK_U64(statement->kind, LK_STATEMENT_ASSIGN);
		CHECK_STR(statement->name, "a");
		CHECK_U64(statement->line, 1);
		CHECK_U64(statement->value->kind, LK_EXPR_NUMBER);
		CHECK_U64(statement->value->number, 1);
		CHECK_I64(statement->provide, 0);
		CHECK_I64(statement->hidden, 0);
		statement = statement_at(&script->statements, 1);
		CHECK_STR(statement->name, ".");
		CHECK_U64(statement->line, 2);
		statement = statement_at(&script->statements, 2);
		CHECK_STR(statement->name, ".");
		CHECK_U64(statement->value->kind, LK_EXPR_BINARY);
		CHECK_U64(statement->value->op, LK_OP_ADD);
		CHECK_U64(statement->value->a->kind, LK_EXPR_DOT);
		CHECK_U64(statement->value->b->number, 4096);
		statement = statement_at(&script->statements, 3);
		CHECK_U64(statement->value->kind, LK_EXPR_DOT);
		CHECK_U64(script->assigned_names.count, 2);
		CHECK_STR(name_at(&script->assigned_names, 0), "a");
		CHECK_STR(name_at(&script->assigned_names, 1), "b");
		CHECK_U64(script->referenced_names.count, 0);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* "x op= y" stands for "x = x op y", after a plain assignment. */
	for (index = 0; index < sizeof(compound) / sizeof(compound[0]); index++) {
		zc_arena_init(&arena, 0);
		sprintf(whole, "SECTIONS { a = 1; %s }", compound[index].text);
		script = read_good(&arena, whole);
		if (script != NULL) {
			statement = statement_at(&script->statements, 1);
			CHECK_U64(statement->value->kind, LK_EXPR_BINARY);
			CHECK_I64(statement->value->op, compound[index].op);
			CHECK_U64(statement->value->a->kind, LK_EXPR_SYMBOL);
			CHECK_STR(statement->value->a->name, "a");
			CHECK_U64(statement->value->b->number, 5);
			CHECK_STR(name_at(&script->referenced_names, 0), "a");
			lk_script_free(script);
		}
		zc_arena_free(&arena);
	}

	/* A compound assignment needs an earlier plain one in the text; PROVIDE is not one, HIDDEN and another compound one are. */
	REFUSED("SECTIONS { x += 1; }", 1, "the symbol `x' is changed before the linker script assigns it");
	REFUSED("x += 1;\nx = 5;\nSECTIONS { }", 1, "the symbol `x' is changed before the linker script assigns it");
	REFUSED("PROVIDE(x = 1);\nx += 1;\nSECTIONS { }", 2, "the symbol `x' is changed before the linker script assigns it");
	REFUSED("SECTIONS { PROVIDE_HIDDEN(x = 1); x -= 1; }", 1, "the symbol `x' is changed before the linker script assigns it");
	accept_script("HIDDEN(x = 1); x += 1; SECTIONS { }");
	accept_script("x = 1; x += 1; x += 1; SECTIONS { }");
	accept_script("SECTIONS { . += 1; }");
	accept_script("x = 1; SECTIONS { .a : { x += 1; } }");

	/* The three forms of PROVIDE, each with and without its semicolon, and a name in quotes. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, "PROVIDE(p = 1);\nHIDDEN(h = 2)\nSECTIONS { PROVIDE_HIDDEN(ph = p + h); \"q r\" = ph; }");
	if (script != NULL) {
		CHECK_U64(script->statements.count, 4);
		statement = statement_at(&script->statements, 0);
		CHECK_STR(statement->name, "p");
		CHECK_I64(statement->provide, 1);
		CHECK_I64(statement->hidden, 0);
		statement = statement_at(&script->statements, 1);
		CHECK_STR(statement->name, "h");
		CHECK_I64(statement->provide, 0);
		CHECK_I64(statement->hidden, 1);
		statement = statement_at(&script->statements, 2);
		CHECK_STR(statement->name, "ph");
		CHECK_I64(statement->provide, 1);
		CHECK_I64(statement->hidden, 1);
		statement = statement_at(&script->statements, 3);
		CHECK_STR(statement->name, "q r");
		CHECK_U64(script->assigned_names.count, 4);
		CHECK_U64(script->referenced_names.count, 3);
		CHECK_STR(name_at(&script->referenced_names, 0), "p");
		CHECK_STR(name_at(&script->referenced_names, 1), "h");
		CHECK_STR(name_at(&script->referenced_names, 2), "ph");
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* A name is listed once even when it is named often. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, "SECTIONS { a = b + b + c; a = b; }");
	if (script != NULL) {
		CHECK_U64(script->assigned_names.count, 1);
		CHECK_U64(script->referenced_names.count, 2);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	REFUSED("SECTIONS {\n a = 1\n}", 3, "expected `;', got `}'");
	REFUSED("SECTIONS { PROVIDE(. = 1) }", 1, "expected `name', got `.'");

	/* A quoted "." is not the location counter. */
	REFUSED("\".\" = 1;", 1, "expected `name', got `.'");
	REFUSED("SECTIONS { \".\" = 1; }", 1, "expected `name', got `.'");
	REFUSED("SECTIONS { .a : { \".\" = 1; } }", 1, "expected `name', got `.'");
	REFUSED("PROVIDE(\".\" = 1);", 1, "expected `name', got `.'");
	REFUSED("SECTIONS { PROVIDE(a += 1) }", 1, "expected `=', got `+='");
	REFUSED("SECTIONS { PROVIDE a = 1; }", 1, "expected `(', got `a'");
}

/* ASSERT, in the three places it stands in. */
static void
test_assert(void)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct zc_arena arena;

	zc_arena_init(&arena, 0);
	script = read_good(&arena, "SECTIONS {\n\tASSERT(1 < 2, \"first\")\n\t.a : { ASSERT(x, \"inside\"); }\n}\nASSERT(SIZEOF(.a) <= 512,\n       \"too big\");");
	if (script != NULL) {
		CHECK_U64(script->statements.count, 3);
		statement = statement_at(&script->statements, 0);
		CHECK_U64(statement->kind, LK_STATEMENT_ASSERT);
		CHECK_STR(statement->message, "first");
		CHECK_U64(statement->line, 2);
		statement = statement_at(&script->statements, 1);
		CHECK_U64(statement->kind, LK_STATEMENT_OUTPUT);
		statement = statement_at(&statement->output->statements, 0);
		CHECK_U64(statement->kind, LK_STATEMENT_ASSERT);
		CHECK_STR(statement->message, "inside");
		statement = statement_at(&script->statements, 2);
		CHECK_STR(statement->message, "too big");
		CHECK_U64(statement->line, 5);
		CHECK_U64(statement->value->op, LK_OP_LESS_EQUAL);
		CHECK_U64(statement->value->a->kind, LK_EXPR_SIZEOF);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* An ASSERT needs its condition and its message. */
	REFUSED("SECTIONS { ASSERT(1) }", 1, "expected `,', got `)'");
	REFUSED("SECTIONS { ASSERT(1, x) }", 1, "expected `string', got `x'");
}

/* ENTRY, OUTPUT_FORMAT and OUTPUT_ARCH. */
static void
test_entry_and_target(void)
{
	static const struct {
		const struct zc_target *target;
		const char *text;
	} good[] = {
		{ &zc_target_x86_64, "OUTPUT_FORMAT(elf64-x86-64)\nOUTPUT_ARCH(i386:x86-64)\nSECTIONS {}" },
		{ &zc_target_x86_64, "OUTPUT_FORMAT(\"elf64-x86-64\")\nSECTIONS {}" },
		{ &zc_target_arm64, "OUTPUT_FORMAT(\"elf64-littleaarch64\")\nOUTPUT_ARCH(aarch64)\nSECTIONS {}" },
		{ &zc_target_riscv64, "OUTPUT_FORMAT(elf64-littleriscv)\nOUTPUT_ARCH(riscv)\nSECTIONS {}" },
		{ NULL, "OUTPUT_FORMAT(\"elf64-sparc\")\nOUTPUT_ARCH(sparc:v9)\nSECTIONS {}" }
	};
	struct lk_script *script;
	struct zc_arena arena;
	char message[TEXT_MAX];
	size_t index;

	/* The names that belong to the target, and any name when there is no target. */
	for (index = 0; index < sizeof(good) / sizeof(good[0]); index++) {
		zc_arena_init(&arena, 0);
		script = read_bytes(&arena, good[index].text, strlen(good[index].text), good[index].target, message, sizeof(message));
		CHECK(script != NULL);
		CHECK_STR(message, "");
		if (script != NULL)
			lk_script_free(script);
		zc_arena_free(&arena);
	}

	/* The last ENTRY counts, in SECTIONS too, and it may be in quotes. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, "ENTRY(first)\nSECTIONS { ENTRY(\"second\") }");
	if (script != NULL) {
		CHECK_STR(script->entry, "second");
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	zc_arena_init(&arena, 0);
	script = read_good(&arena, "SECTIONS {}");
	if (script != NULL) {
		CHECK(script->entry == NULL);
		CHECK_STR(script->path, "s.ld");
		CHECK_U64(script->has_phdrs, 0);
		CHECK_U64(script->statements.count, 0);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* Another target's name, in either command; a target without names refuses every name. */
	REFUSED("OUTPUT_FORMAT(elf64-littleaarch64)\nSECTIONS {}", 1, "the linker script is for `elf64-littleaarch64', not for x86_64");
	REFUSED("\nOUTPUT_ARCH(aarch64)\nSECTIONS {}", 2, "the linker script is for `aarch64', not for x86_64");
	check_refused_bytes("OUTPUT_FORMAT(elf32-i386)\nSECTIONS {}", strlen("OUTPUT_FORMAT(elf32-i386)\nSECTIONS {}"), &zc_target_i386, 1, "the linker script is for `elf32-i386', not for i386", __FILE__, __LINE__);
	REFUSED("OUTPUT_FORMAT(i386:x86-64)\nSECTIONS {}", 1, "the linker script is for `i386:x86-64', not for x86_64");
	REFUSED("OUTPUT_ARCH(elf64-x86-64)\nSECTIONS {}", 1, "the linker script is for `elf64-x86-64', not for x86_64");
	REFUSED("OUTPUT_FORMAT(a, b)\nSECTIONS {}", 1, "expected `)', got `,'");
}

/* PHDRS and FLAGS. */
static void
test_phdrs(void)
{
	struct lk_script *script;
	struct lk_script_segment *segment;
	struct zc_arena arena;

	zc_arena_init(&arena, 0);
	script = read_good(&arena, "PHDRS {\n\ttext PT_LOAD FLAGS(5);\n\trodata PT_LOAD;\n\tdata PT_LOAD FLAGS(4|2);\n}\nSECTIONS {}");
	if (script != NULL) {
		CHECK_U64(script->has_phdrs, 1);
		CHECK_U64(script->segments.count, 3);
		segment = zc_vec_at(&script->segments, 0);
		CHECK_STR(segment->name, "text");
		CHECK_U64(segment->type, ZC_PT_LOAD);
		CHECK_U64(value_of(segment->flags), 5);
		segment = zc_vec_at(&script->segments, 1);
		CHECK_STR(segment->name, "rodata");
		CHECK(segment->flags == NULL);
		segment = zc_vec_at(&script->segments, 2);
		CHECK_U64(value_of(segment->flags), 6);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* An empty list is still a PHDRS. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, "PHDRS { } SECTIONS {}");
	if (script != NULL) {
		CHECK_U64(script->has_phdrs, 1);
		CHECK_U64(script->segments.count, 0);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* The types and words that are not taken. */
	REFUSED("PHDRS { t PT_TLS FLAGS(4); }", 1, "`PT_TLS' in a linker script is not supported");
	REFUSED("PHDRS {\n s PT_GNU_STACK FLAGS(6); }", 2, "`PT_GNU_STACK' in a linker script is not supported");
	REFUSED("PHDRS { t 6; }", 1, "`6' in a linker script is not supported");
	REFUSED("PHDRS { t PT_LOAD FILEHDR PHDRS; }", 1, "`FILEHDR' in a linker script is not supported");
	REFUSED("PHDRS { t PT_LOAD PHDRS; }", 1, "`PHDRS' in a linker script is not supported");
	REFUSED("PHDRS { t PT_LOAD AT(4096); }", 1, "`AT' in a linker script is not supported");
	REFUSED("PHDRS { t PT_LOAD }", 1, "expected `;', got `}'");
	REFUSED("PHDRS { t ; }", 1, "expected `PT_LOAD', got `;'");
	REFUSED("PHDRS { t PT_LOAD FLAGS 5; }", 1, "expected `(', got `5'");
	REFUSED("PHDRS { t PT_LOAD; ", 1, "expected `}', got `end of file'");
	REFUSED("PHDRS t PT_LOAD;", 1, "expected `{', got `t'");

	/* One PHDRS, and each segment once. */
	REFUSED("PHDRS { }\nPHDRS { }\nSECTIONS {}", 2, "the linker script has more than one PHDRS");
	REFUSED("PHDRS { t PT_LOAD;\n t PT_LOAD; }\nSECTIONS {}", 2, "the segment `t' is listed twice");
}

/* The header of an output section and what follows its brace. */
static void
test_output_header(void)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct lk_script_output *output;
	struct zc_arena arena;
	static const char text[] =
		"PHDRS { text PT_LOAD; data PT_LOAD; }\n"
		"SECTIONS {\n"
		"\t.plain : { }\n"
		"\t.addressed 0x1000 : { }\n"
		"\t.stack 0 (NOLOAD) : { . += 0x100000; } :text\n"
		"\t.zero (NOLOAD) : { }\n"
		"\t.paren (0x2000) : { }\n"
		"\t.paren2 (0x1000 + 8) (NOLOAD) : { }\n"
		"\t.named after (NOLOAD) : { }\n"
		"\t.full : AT(ADDR(.full) - 4) ALIGN(16) SUBALIGN(8) { } :data,\n"
		"\t.both 8 (NOLOAD) : AT(1) { }\n"
		"\t/DISCARD/ : { *(.comment) }\n"
		"}\n";

	zc_arena_init(&arena, 0);
	script = read_good(&arena, text);
	if (script == NULL) {
		zc_arena_free(&arena);
		return;
	}
	CHECK_U64(script->statements.count, 10);

	/* A header with nothing but the name. */
	statement = statement_at(&script->statements, 0);
	output = statement->output;
	CHECK_STR(output->name, ".plain");
	CHECK(output->address == NULL && output->at == NULL && output->align == NULL && output->subalign == NULL);
	CHECK_I64(output->noload, 0);
	CHECK_I64(output->discard, 0);
	CHECK(output->segment == NULL);
	CHECK_U64(statement->line, 3);

	/* An address alone. */
	output = statement_at(&script->statements, 1)->output;
	CHECK_U64(value_of(output->address), 0x1000);
	CHECK_I64(output->noload, 0);

	/* An address, NOLOAD and a segment. */
	output = statement_at(&script->statements, 2)->output;
	CHECK_U64(value_of(output->address), 0);
	CHECK_I64(output->noload, 1);
	CHECK_STR(output->segment, "text");

	/* NOLOAD with no address. */
	output = statement_at(&script->statements, 3)->output;
	CHECK(output->address == NULL);
	CHECK_I64(output->noload, 1);

	/* A parenthesized address is an address, not a type. */
	output = statement_at(&script->statements, 4)->output;
	CHECK_U64(value_of(output->address), 0x2000);
	CHECK_I64(output->noload, 0);

	/* A parenthesized expression followed by NOLOAD. */
	output = statement_at(&script->statements, 5)->output;
	CHECK_U64(value_of(output->address), 0x1008);
	CHECK_I64(output->noload, 1);

	/* A symbol as the address. */
	output = statement_at(&script->statements, 6)->output;
	CHECK_U64(output->address->kind, LK_EXPR_SYMBOL);
	CHECK_STR(output->address->name, "after");
	CHECK_I64(output->noload, 1);

	/* AT, ALIGN, SUBALIGN and a segment. */
	output = statement_at(&script->statements, 7)->output;
	CHECK(output->address == NULL);
	CHECK_U64(output->at->kind, LK_EXPR_BINARY);
	CHECK_U64(output->at->a->kind, LK_EXPR_ADDR);
	CHECK_STR(output->at->a->name, ".full");
	CHECK_U64(value_of(output->align), 16);
	CHECK_U64(value_of(output->subalign), 8);
	CHECK_STR(output->segment, "data");

	/* An address, a type and AT together. */
	output = statement_at(&script->statements, 8)->output;
	CHECK_U64(value_of(output->address), 8);
	CHECK_I64(output->noload, 1);
	CHECK_U64(value_of(output->at), 1);

	/* The discarding section. */
	output = statement_at(&script->statements, 9)->output;
	CHECK_STR(output->name, "/DISCARD/");
	CHECK_I64(output->discard, 1);

	/* Release the script of the headers. */
	lk_script_free(script);
	zc_arena_free(&arena);

	/* What is described twice, and the segment a section names. */
	REFUSED("SECTIONS {\n.a : { }\n.a : { }\n}", 3, "the output section `.a' is described twice");
	REFUSED("PHDRS { t PT_LOAD; }\nSECTIONS {\n.a : { } :u\n}", 3, "the segment `u' is not in PHDRS");
	REFUSED("SECTIONS { .a : { } :t }", 1, "the segment `t' is not in PHDRS");

	/* The constructs that are not taken. */
	REFUSED("SECTIONS { .a : { } >ram }", 1, "`>region' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { } AT>flash }", 1, "`AT>' in a linker script is not supported");
	REFUSED("PHDRS { t PT_LOAD; }\nSECTIONS { .a : { } :t >ram }", 2, "`>region' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { } =0x90909090 }", 1, "`=fill' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { }\n :NONE }", 2, "`:NONE' in a linker script is not supported");

	/* Syntax. */
	REFUSED("SECTIONS { .a : ONLY_IF_RO { } }", 1, "expected `{', got `ONLY_IF_RO'");
	REFUSED("SECTIONS { .a { } }", 1, "expected `:', got `{'");
	REFUSED("SECTIONS { .a (NOLOAD { } }", 1, "expected `)', got `{'");
	REFUSED("SECTIONS { .a : AT 4 { } }", 1, "expected `(', got `4'");
	REFUSED("SECTIONS { .a : { }", 1, "expected `}', got `end of file'");
	REFUSED("SECTIONS { .a : { *(.x) ", 1, "expected `}', got `end of file'");
	REFUSED("SECTIONS { .a : { } :t :u }", 1, "expected `name', got `:'");
}

/* The input section descriptions and KEEP. */
static void
test_input(void)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct lk_script_output *output;
	const struct lk_pattern *pattern;
	struct zc_arena arena;
	static const char text[] =
		"SECTIONS {\n"
		"\t.text : {\n"
		"\t\t__start = .;\n"
		"\t\t*(.text .text.*)\n"
		"\t\tKEEP(*(.text.boot));\n"
		"\t\tKEEP(*/hal/i386/locore.o(.text*))\n"
		"\t\t*(EXCLUDE_FILE (*/hal/i386/locore.o) .bss*)\n"
		"\t\t*(COMMON)\n"
		"\t\t*(.a EXCLUDE_FILE(x.o y.o) .b, EXCLUDE_FILE(z.o) .d)\n"
		"\t\t\"my file.o\"(\".odd name\")\n"
		"\t\t;\n"
		"\t\tPROVIDE(__stop = .);\n"
		"\t\t. = ALIGN(4096);\n"
		"\t}\n"
		"}\n";

	zc_arena_init(&arena, 0);
	script = read_good(&arena, text);
	if (script == NULL) {
		zc_arena_free(&arena);
		return;
	}
	output = statement_at(&script->statements, 0)->output;
	CHECK_U64(output->statements.count, 10);

	/* The assignment before the input sections. */
	statement = statement_at(&output->statements, 0);
	CHECK_U64(statement->kind, LK_STATEMENT_ASSIGN);
	CHECK_STR(statement->name, "__start");

	/* ".text.*" is one word. */
	statement = statement_at(&output->statements, 1);
	CHECK_U64(statement->kind, LK_STATEMENT_INPUT);
	CHECK_STR(statement->file_pattern, "*");
	CHECK_U64(statement->patterns.count, 2);
	CHECK_STR(pattern_at(statement, 0)->section, ".text");
	CHECK_STR(pattern_at(statement, 1)->section, ".text.*");
	CHECK_U64(pattern_at(statement, 1)->excluded_count, 0);
	CHECK_I64(statement->keep, 0);
	CHECK_U64(statement->members.count, 0);
	CHECK_U64(statement->line, 4);

	/* KEEP marks the description, and the file pattern is kept as written. */
	statement = statement_at(&output->statements, 2);
	CHECK_I64(statement->keep, 1);
	CHECK_STR(pattern_at(statement, 0)->section, ".text.boot");

	/* A pattern of a file path with a wildcard. */
	statement = statement_at(&output->statements, 3);
	CHECK_I64(statement->keep, 1);
	CHECK_STR(statement->file_pattern, "*/hal/i386/locore.o");
	CHECK_STR(pattern_at(statement, 0)->section, ".text*");

	/* The excluded files of the pattern right after EXCLUDE_FILE. */
	statement = statement_at(&output->statements, 4);
	CHECK_U64(statement->patterns.count, 1);
	pattern = pattern_at(statement, 0);
	CHECK_STR(pattern->section, ".bss*");
	CHECK_U64(pattern->excluded_count, 1);
	CHECK_STR(pattern->excluded[0], "*/hal/i386/locore.o");
	statement = statement_at(&output->statements, 5);
	CHECK_U64(statement->patterns.count, 1);
	CHECK_STR(pattern_at(statement, 0)->section, "COMMON");
	CHECK_U64(pattern_at(statement, 0)->excluded_count, 0);

	/* Each pattern takes only the EXCLUDE_FILE before it. */
	statement = statement_at(&output->statements, 6);
	CHECK_U64(statement->patterns.count, 3);
	CHECK_U64(pattern_at(statement, 0)->excluded_count, 0);
	CHECK_U64(pattern_at(statement, 1)->excluded_count, 2);
	CHECK_STR(pattern_at(statement, 1)->excluded[0], "x.o");
	CHECK_STR(pattern_at(statement, 1)->excluded[1], "y.o");
	CHECK_U64(pattern_at(statement, 2)->excluded_count, 1);
	CHECK_STR(pattern_at(statement, 2)->excluded[0], "z.o");

	/* Quoted patterns may hold blanks. */
	statement = statement_at(&output->statements, 7);
	CHECK_STR(statement->file_pattern, "my file.o");
	CHECK_STR(pattern_at(statement, 0)->section, ".odd name");

	/* The assignments after them. */
	statement = statement_at(&output->statements, 8);
	CHECK_U64(statement->kind, LK_STATEMENT_ASSIGN);
	CHECK_STR(statement->name, "__stop");
	CHECK_I64(statement->provide, 1);
	statement = statement_at(&output->statements, 9);
	CHECK_STR(statement->name, ".");
	CHECK_U64(statement->value->kind, LK_EXPR_ALIGN);

	/* Release the script of the input sections. */
	lk_script_free(script);
	zc_arena_free(&arena);

	/* What is not taken, in the file and in the section patterns. */
	REFUSED("SECTIONS { .a : { *(SORT(.x)) } }", 1, "`SORT' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { *(SORT_BY_NAME(.x)) } }", 1, "`SORT_BY_NAME' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { SORT_BY_ALIGNMENT(*)(.x) } }", 1, "`SORT_BY_ALIGNMENT' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { KEEP(SORT(*)(.x)) } }", 1, "`SORT' in a linker script is not supported");
	REFUSED("SECTIONS { .a : {\n BYTE(1) } }", 2, "`BYTE' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { SHORT(1) } }", 1, "`SHORT' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { LONG(1) } }", 1, "`LONG' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { QUAD(1) } }", 1, "`QUAD' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { FILL(0x90) } }", 1, "`FILL' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { CREATE_OBJECT_SYMBOLS } }", 1, "`CREATE_OBJECT_SYMBOLS' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { CONSTRUCTORS } }", 1, "`CONSTRUCTORS' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { INCLUDE x.ld } }", 1, "`INCLUDE' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { INPUT_SECTION_FLAGS (SHF_MERGE) *(.x) } }", 1, "`INPUT_SECTION_FLAGS' in a linker script is not supported");

	/* Syntax. */
	REFUSED("SECTIONS { .a : { .b } }", 1, "expected `(', got `}'");
	REFUSED("SECTIONS { .a : { *(.x( } }", 1, "expected `)', got `('");
	REFUSED("SECTIONS { .a : { *(.x ", 1, "expected `)', got `end of file'");
	REFUSED("SECTIONS { .a : { KEEP(ENTRY(x)) } }", 1, "expected `input section', got `ENTRY'");
	REFUSED("SECTIONS { .a : { ENTRY(x) } }", 1, "expected `input section', got `ENTRY'");
	REFUSED("SECTIONS { .a : { EXCLUDE_FILE(x.o) *(.x) } }", 1, "expected `input section', got `EXCLUDE_FILE'");
	REFUSED("SECTIONS { .a : { KEEP(*(.x) *(.y)) } }", 1, "expected `)', got `*'");
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE() .x) } }", 1, "expected `name', got `)'");
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE x.o .x) } }", 1, "expected `(', got `x.o'");

	/* EXCLUDE_FILE takes one pattern, and a description needs one. */
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE(a.o) .b .c) } }", 1, "EXCLUDE_FILE takes one section pattern after it");
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE(a.o)) } }", 1, "expected `name', got `)'");
	REFUSED("SECTIONS { .a : { *(.b EXCLUDE_FILE(a.o)) } }", 1, "expected `name', got `)'");
	REFUSED("SECTIONS { .a : { *() } }", 1, "expected `name', got `)'");
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE(a.o) EXCLUDE_FILE(b.o) .c) } }", 1, "expected `name', got `EXCLUDE_FILE'");

	/* The "archive:member" form of a file pattern. */
	REFUSED("SECTIONS { .a : { libc.a:stdio.o(.text) } }", 1, "`libc.a:stdio.o' in a linker script is not supported");
	REFUSED("SECTIONS { .a : { *(EXCLUDE_FILE(libc.a:x.o) .text) } }", 1, "`libc.a:x.o' in a linker script is not supported");
}

/* The functions of expressions. */
static void
test_functions(void)
{
	struct lk_script *script;
	const struct lk_expr *value;
	struct zc_arena arena;
	static const char text[] =
		"SECTIONS {\n"
		"a = ADDR(.text);\n"
		"b = LOADADDR(\".text\");\n"
		"c = SIZEOF(.data);\n"
		"d = ALIGNOF(.bss);\n"
		"e = SIZEOF_HEADERS;\n"
		"f = ALIGN(16);\n"
		"g = ALIGN(a, 8);\n"
		"h = ABSOLUTE(. - 4);\n"
		"i = MAX(1, b);\n"
		"j = MIN(MAX(2, 3), ALIGN(c));\n"
		"}\n";
	static const enum lk_expr_kind kinds[] = {
		LK_EXPR_ADDR, LK_EXPR_LOADADDR, LK_EXPR_SIZEOF, LK_EXPR_ALIGNOF, LK_EXPR_SIZEOF_HEADERS,
		LK_EXPR_ALIGN, LK_EXPR_ALIGN, LK_EXPR_ABSOLUTE, LK_EXPR_MAX, LK_EXPR_MIN
	};
	size_t index;

	zc_arena_init(&arena, 0);
	script = read_good(&arena, text);
	if (script == NULL) {
		zc_arena_free(&arena);
		return;
	}
	CHECK_U64(script->statements.count, 10);
	for (index = 0; index < 10 && index < script->statements.count; index++) {
		value = statement_at(&script->statements, index)->value;
		CHECK_U64(value->kind, kinds[index]);
	}

	/* The section functions keep the section name. */
	value = statement_at(&script->statements, 0)->value;
	CHECK_STR(value->name, ".text");
	CHECK_STR(statement_at(&script->statements, 1)->value->name, ".text");
	CHECK_STR(statement_at(&script->statements, 2)->value->name, ".data");
	CHECK_STR(statement_at(&script->statements, 3)->value->name, ".bss");

	/* The one-argument ALIGN aligns the location counter. */
	value = statement_at(&script->statements, 5)->value;
	CHECK_U64(value->a->kind, LK_EXPR_DOT);
	CHECK_U64(value->b->number, 16);
	value = statement_at(&script->statements, 6)->value;
	CHECK_U64(value->a->kind, LK_EXPR_SYMBOL);
	CHECK_STR(value->a->name, "a");
	CHECK_U64(value->b->number, 8);

	/* The other functions take expressions. */
	value = statement_at(&script->statements, 7)->value;
	CHECK_U64(value->a->kind, LK_EXPR_BINARY);
	CHECK(value->b == NULL);
	value = statement_at(&script->statements, 9)->value;
	CHECK_U64(value->a->kind, LK_EXPR_MAX);
	CHECK_U64(value->b->kind, LK_EXPR_ALIGN);
	CHECK_U64(value->b->a->kind, LK_EXPR_DOT);

	/* Section names are no symbols. */
	CHECK_U64(script->referenced_names.count, 3);
	CHECK_STR(name_at(&script->referenced_names, 0), "a");
	CHECK_STR(name_at(&script->referenced_names, 1), "b");
	CHECK_STR(name_at(&script->referenced_names, 2), "c");
	lk_script_free(script);
	zc_arena_free(&arena);

	/* The functions that are not taken, and calls written wrong. */
	REFUSED("x = DEFINED(y);", 1, "`DEFINED' in a linker script is not supported");
	REFUSED("x = CONSTANT(MAXPAGESIZE);", 1, "`CONSTANT' in a linker script is not supported");
	REFUSED("SECTIONS { . = DATA_SEGMENT_ALIGN(4096, 4096); }", 1, "`DATA_SEGMENT_ALIGN' in a linker script is not supported");
	REFUSED("SECTIONS { . = DATA_SEGMENT_END(.); }", 1, "`DATA_SEGMENT_END' in a linker script is not supported");
	REFUSED("x = MAX(1);", 1, "expected `,', got `)'");
	REFUSED("x = MIN(1, 2, 3);", 1, "expected `)', got `,'");
	REFUSED("x = ADDR(1);", 1, "expected `name', got `1'");
	REFUSED("x = ADDR .text;", 1, "expected `(', got `.text'");
	REFUSED("x = ;", 1, "expected `expression', got `;'");
	REFUSED("x = (1;", 1, "expected `)', got `;'");
	REFUSED("x = 1 ? 2;", 1, "expected `:', got `;'");
	REFUSED("x = 1 +", 1, "expected `expression', got `end of file'");
}

/* Writes count copies of a text at at, and returns the end of them. */
static char *
repeat(
	char *at,
	const char *text,
	unsigned count)
{
	size_t length;
	unsigned index;

	length = strlen(text);
	for (index = 0; index < count; index++) {
		memcpy(at, text, length);
		at += length;
	}
	*at = '\0';

	/* The end of the text, where the next part goes. */
	return at;
}

/* Reads "x = " then count opening texts, "1", count closing texts, and says whether it is accepted. */
static void
check_nesting(
	const char *open,
	const char *close,
	unsigned count,
	int accepted,
	const char *file,
	int at)
{
	struct lk_script *script;
	struct zc_arena arena;
	char message[TEXT_MAX];
	char *text;
	char *end;
	size_t size;

	/* The text is made as large as needed. */
	size = 64 + (size_t)count * (strlen(open) + strlen(close));
	text = malloc(size);
	CHECK(text != NULL);
	if (text == NULL)
		return;
	strcpy(text, "SECTIONS {}\nx = ");
	end = text + strlen(text);
	end = repeat(end, open, count);
	end = repeat(end, "1", 1);
	end = repeat(end, close, count);
	repeat(end, ";", 1);

	zc_arena_init(&arena, 0);
	script = read_bytes(&arena, text, strlen(text), &zc_target_x86_64, message, sizeof(message));
	if ((script != NULL) != accepted)
		printf("  at %s:%d: %u of \"%s\"\n", file, at, count, open);
	if (accepted != 0) {
		CHECK(script != NULL);
		CHECK_STR(message, "");
	} else {
		CHECK(script == NULL);
		CHECK_STR(message, "s.ld:2: error: the expression is nested too deeply\n");
	}
	if (script != NULL)
		lk_script_free(script);
	zc_arena_free(&arena);
	free(text);
}

/* Checks a shape of nesting at its limit and past it. */
#define NESTING(open, close, count, accepted) check_nesting((open), (close), (count), (accepted), __FILE__, __LINE__)

/* Every way of nesting an expression is bounded; a text that nests very deeply is refused, not crashed on. */
static void
test_nesting(void)
{
	/* Parentheses: the outer expression counts as one level. */
	NESTING("(", ")", LK_SCRIPT_NESTING_MAX - 1U, 1);
	NESTING("(", ")", LK_SCRIPT_NESTING_MAX, 0);
	NESTING("(", ")", 100000U, 0);

	/* Unary operators, and "?:" whose branches nest to the right. */
	NESTING("-", "", LK_SCRIPT_NESTING_MAX - 1U, 1);
	NESTING("-", "", LK_SCRIPT_NESTING_MAX, 0);
	NESTING("-", "", 100000U, 0);
	NESTING("1?1:", "", 100000U, 0);
	NESTING("1?", ":1", 100000U, 0);

	/* A chain of operators makes a tree as high as it is long. */
	NESTING("", "+1", LK_SCRIPT_NESTING_MAX - 1U, 1);
	NESTING("", "+1", LK_SCRIPT_NESTING_MAX, 0);
	NESTING("", "+1", 100000U, 0);

	/* Function arguments nest too. */
	NESTING("ABSOLUTE(", ")", 100000U, 0);
	NESTING("MAX(1,", ")", 100000U, 0);
}

/* Comments, lines, the errors of the text itself and the commands. */
static void
test_text(void)
{
	struct lk_script *script;
	struct lk_statement *statement;
	struct zc_arena arena;
	static const char text[] =
		"/* a comment\n"
		" * over lines\n"
		" */\n"
		"a/* in */= 1 /* and */;/**/\n"
		"SECTIONS { /* x */ }\n";

	zc_arena_init(&arena, 0);
	script = read_good(&arena, text);
	if (script != NULL) {
		statement = statement_at(&script->statements, 0);
		CHECK_U64(statement->line, 4);
		CHECK_STR(statement->name, "a");
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* Lone semicolons and CR LF line ends. */
	zc_arena_init(&arena, 0);
	script = read_good(&arena, ";;\r\nSECTIONS {\r\n;\r\n};\r\n");
	if (script != NULL)
		lk_script_free(script);
	zc_arena_free(&arena);

	/* The line of an error counts the lines of the comments before it. */
	REFUSED("/*\n\n\n*/\nfoo;", 5, "expected `command', got `foo'");

	/* A comment that never ends is reported where it began. */
	REFUSED("SECTIONS {}\n/* never\nmore", 2, "unterminated comment");
	REFUSED("SECTIONS {\n/* never", 2, "unterminated comment");
	REFUSED("x = 1 /", 1, "expected `expression', got `end of file'");
	REFUSED("x = 1 /*/", 1, "unterminated comment");

	/* A string stays on its line. */
	REFUSED("SECTIONS {\n ASSERT(1, \"oops\n\") }", 2, "unterminated string");
	REFUSED("SECTIONS { ASSERT(1, \"oops", 1, "unterminated string");

	/* Bytes that start no token, in the expressions and in the patterns. */
	REFUSED("x = 1 # 2;", 1, "unexpected character 0x23");
	REFUSED("x = @;", 1, "unexpected character 0x40");
	REFUSED("SECTIONS { .a : { *(\001) } }", 1, "unexpected character 0x01");
	check_refused_bytes("x = 1\0;", 7, &zc_target_x86_64, 1, "unexpected character 0x00", __FILE__, __LINE__);
	check_refused_bytes("SECTIONS { x = \"a\0b\"; }", 23, &zc_target_x86_64, 1, "unexpected character 0x00", __FILE__, __LINE__);
	REFUSED("\n\nx = \xc3;", 3, "unexpected character 0xc3");

	/* The commands of the top level. */
	REFUSED("INSERT BEFORE .tdata;", 1, "`INSERT' in a linker script is not supported");
	REFUSED("MEMORY { }", 1, "`MEMORY' in a linker script is not supported");
	REFUSED("SECTIONS { OVERLAY : { } }", 1, "`OVERLAY' in a linker script is not supported");
	REFUSED("INCLUDE other.ld", 1, "`INCLUDE' in a linker script is not supported");
	REFUSED("INPUT(a.o)", 1, "`INPUT' in a linker script is not supported");
	REFUSED("GROUP(a.a)", 1, "`GROUP' in a linker script is not supported");
	REFUSED("REGION_ALIAS(\"a\", b)", 1, "`REGION_ALIAS' in a linker script is not supported");
	REFUSED("VERSION { }", 1, "`VERSION' in a linker script is not supported");
	REFUSED("EXTERN(x)", 1, "`EXTERN' in a linker script is not supported");

	/* SECTIONS must be there, and once. */
	REFUSED("ENTRY(x)", 1, "the linker script has no SECTIONS");
	REFUSED("", 1, "the linker script has no SECTIONS");
	REFUSED("SECTIONS {}\nSECTIONS {}", 2, "the linker script has more than one SECTIONS");

	/* Braces and words out of place. */
	REFUSED("}", 1, "expected `command', got `}'");
	REFUSED("SECTIONS {", 1, "expected `}', got `end of file'");
	REFUSED("SECTIONS { } garbage", 1, "expected `command', got `garbage'");
	REFUSED("SECTIONS { * }", 1, "expected `name', got `*'");
}

/* The file loader: the text of a file, and the report of one that cannot be read. */
static void
test_load(void)
{
	struct lk_script *script;
	struct zc_arena arena;
	struct zc_diag diag;
	char message[TEXT_MAX];
	char expected[TEXT_MAX];
	char missing[300];
	FILE *file;
	FILE *log;

	file = fopen(script_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fputs("ENTRY(go)\nSECTIONS { .text : { *(.text) } }\n", file);
	fclose(file);

	/* A file that reads well carries its path and what it says. */
	zc_arena_init(&arena, 0);
	log = open_log(&diag);
	script = lk_script_load(&arena, script_path, &zc_target_x86_64, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	CHECK(script != NULL);
	CHECK_STR(message, "");
	if (script != NULL) {
		CHECK_STR(script->path, script_path);
		CHECK_STR(script->entry, "go");
		CHECK_U64(script->statements.count, 1);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* An empty file is read and refused like an empty text. */
	file = fopen(script_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fclose(file);
	zc_arena_init(&arena, 0);
	log = open_log(&diag);
	script = lk_script_load(&arena, script_path, &zc_target_x86_64, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	CHECK(script == NULL);
	sprintf(expected, "%s:1: error: the linker script has no SECTIONS\n", script_path);
	CHECK_STR(message, expected);
	zc_arena_free(&arena);

	/* A file that is not there. */
	sprintf(missing, "%s.none", script_path);
	zc_arena_init(&arena, 0);
	log = open_log(&diag);
	script = lk_script_load(&arena, missing, &zc_target_x86_64, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	CHECK(script == NULL);
	sprintf(expected, "ld: error: %s: cannot read: %s\n", missing, strerror(ENOENT));
	CHECK_STR(message, expected);
	zc_arena_free(&arena);
}

/* Counts the statements of a kind in a script, the ones of its output sections left out. */
static size_t
count_statements(
	const struct lk_script *script,
	enum lk_statement_kind kind)
{
	struct lk_statement *statement;
	size_t index;
	size_t count;

	count = 0;
	for (index = 0; index < script->statements.count; index++) {
		statement = statement_at(&script->statements, index);
		if (statement->kind == kind)
			count++;
	}

	/* The number of statements of the kind. */
	return count;
}

/* Reads one of the tree's scripts into the arena: the tree of it, or NULL after a failed check. */
static struct lk_script *
load_tree_script(
	struct zc_arena *arena,
	const char *relative,
	const struct zc_target *target)
{
	struct lk_script *script;
	struct zc_diag diag;
	char path[512];
	char message[TEXT_MAX];
	const char *marker;
	FILE *log;

	/* The tree's place, found from this file's own path. */
	marker = strstr(__FILE__, "/userland/base/cc/tests/unit/");
	CHECK(marker != NULL);
	if (marker == NULL)
		return NULL;
	sprintf(path, "%.*s/%s", (int)(marker - __FILE__), __FILE__, relative);

	log = open_log(&diag);
	script = lk_script_load(arena, path, target, &diag);
	read_log(log, message, sizeof(message));
	fclose(log);
	CHECK(script != NULL);
	CHECK_STR(message, "");

	/* The script, or NULL after the failed check. */
	return script;
}

/* The scripts of the tree are read. */
static void
test_tree_scripts(void)
{
	static const struct tree_script scripts[] = {
		{ "bootloader/mac68k/stage1.ld", NULL },
		{ "bootloader/mac68k/stage2.ld", NULL },
		{ "bootloader/pc98/stage1.ld", NULL },
		{ "bootloader/pc98/stage2.ld", NULL },
		{ "bootloader/pcat/bootzbsd.ld", NULL },
		{ "bootloader/pcat/stage1.ld", NULL },
		{ "bootloader/pcat/stage2.ld", NULL },
		{ "bootloader/sparcv9/stage1.ld", NULL },
		{ "bootloader/sparcv9/stage2.ld", NULL },
		{ "bootloader/uefi/riscv64/loader.ld", &zc_target_riscv64 },
		{ "bootloader/x68k/stage1.ld", NULL },
		{ "bootloader/x68k/stage2.ld", NULL },
		{ "mk/platform-i386/vmunix.ld", NULL },
		{ "mk/platform-mac68k/vmunix.ld", NULL },
		{ "mk/platform-macppc32/vmunix.ld", NULL },
		{ "mk/platform-macppc64/vmunix.ld", NULL },
		{ "mk/platform-pc9801ns/vmunix.ld", NULL },
		{ "mk/platform-pc9821/vmunix.ld", NULL },
		{ "mk/platform-rpi4/vmunix.ld", &zc_target_arm64 },
		{ "mk/platform-rpi5/vmunix.ld", &zc_target_arm64 },
		{ "mk/platform-vf2/vmunix.ld", &zc_target_riscv64 },
		{ "mk/platform-x86_64/vmunix.ld", &zc_target_x86_64 }
	};
	struct lk_script *script;
	struct lk_script_segment *segment;
	struct zc_arena arena;
	size_t index;

	for (index = 0; index < sizeof(scripts) / sizeof(scripts[0]); index++) {
		zc_arena_init(&arena, 0);
		script = load_tree_script(&arena, scripts[index].path, scripts[index].target);
		if (script != NULL)
			lk_script_free(script);
		zc_arena_free(&arena);
	}

	/* The x86_64 kernel: three segments, five output sections and four checks. */
	zc_arena_init(&arena, 0);
	script = load_tree_script(&arena, "mk/platform-x86_64/vmunix.ld", &zc_target_x86_64);
	if (script != NULL) {
		CHECK_STR(script->entry, "amd64_start");
		CHECK_U64(script->segments.count, 3);
		if (script->segments.count == 3) {
			segment = zc_vec_at(&script->segments, 0);
			CHECK_STR(segment->name, "text");
			CHECK_U64(value_of(segment->flags), 5);
			segment = zc_vec_at(&script->segments, 1);
			CHECK_U64(value_of(segment->flags), 4);
			segment = zc_vec_at(&script->segments, 2);
			CHECK_U64(value_of(segment->flags), 6);
		}
		CHECK_U64(count_statements(script, LK_STATEMENT_OUTPUT), 5);
		CHECK_U64(count_statements(script, LK_STATEMENT_ASSERT), 4);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* The arm64 and riscv64 kernels have no PHDRS. */
	zc_arena_init(&arena, 0);
	script = load_tree_script(&arena, "mk/platform-rpi5/vmunix.ld", &zc_target_arm64);
	if (script != NULL) {
		CHECK_STR(script->entry, "_start");
		CHECK_U64(script->has_phdrs, 0);
		CHECK_U64(count_statements(script, LK_STATEMENT_OUTPUT), 5);
		CHECK_U64(count_statements(script, LK_STATEMENT_ASSERT), 3);
		lk_script_free(script);
	}
	zc_arena_free(&arena);

	/* The riscv64 kernel of the VisionFive 2. */
	zc_arena_init(&arena, 0);
	script = load_tree_script(&arena, "mk/platform-vf2/vmunix.ld", &zc_target_riscv64);
	if (script != NULL) {
		CHECK_U64(count_statements(script, LK_STATEMENT_OUTPUT), 5);
		CHECK_U64(count_statements(script, LK_STATEMENT_ASSERT), 2);
		lk_script_free(script);
	}
	zc_arena_free(&arena);
}

int
main(void)
{
	const char *directory;
	int status;

	/* The file of the load test is in the temporary directory and named after the process. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = ".";
	sprintf(script_path, "%s/zcc-ldscript-%lu.ld", directory, (unsigned long)getpid());

	test_precedence();
	test_numbers();
	test_assignments();
	test_assert();
	test_entry_and_target();
	test_phdrs();
	test_output_header();
	test_input();
	test_functions();
	test_nesting();
	test_text();
	test_load();
	test_tree_scripts();

	/* The summary line the runner reads. */
	status = check_report("test_ld_script");
	return status;
}
