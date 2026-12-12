/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the random program generator.
 *
 * The generator's source is compiled into this program with its main
 * renamed, so the tests call it directly and look at the expression nodes
 * it made as well as at the text.  No host compiler is asked whether the
 * text is valid C; the shape of the text and of the nodes is checked
 * here, and the front end of the tools is the first reader of the
 * programs.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_num.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"

#define main gen_expr_main
#include "tests/gen-expr.c"
#undef main

/* How many seeds of each size the shape tests look at. */
#define SEEDS_PER_SIZE 40

static void generate(uint64_t seed, int size, struct gx_gen *gen);
static const char *program_body(const struct gx_gen *gen);
static const char *find_matching_close(const char *open);
static int starts_with_word(const char *text, const char *word);
static int line_declares(const char *line);

/*
 * Generates the program of a seed and a size into the generator.
 */
static void
generate(
	uint64_t seed,
	int size,
	struct gx_gen *gen)
{
	/* Runs the generator, which fills gen and must be freed with gx_free. */
	gx_generate(gen, seed, size);
}

/*
 * Reports where the generated part of a program starts: after the helper
 * functions, at the first struct definition.
 */
static const char *
program_body(
	const struct gx_gen *gen)
{
	const char *text;
	const char *body;

	/* Finds the first struct definition, which follows the helpers. */
	text = (const char *)gen->text.data;
	body = strstr(text, "struct S0 {");
	CHECK(body != NULL);
	if (body == NULL)
		return text;

	/* Reports the position. */
	return body;
}

/*
 * Reports the closing parenthesis that matches the opening one at open,
 * or NULL when the text ends first.
 */
static const char *
find_matching_close(
	const char *open)
{
	const char *position;
	int depth;

	/* Counts nesting from the opening parenthesis to the one that brings it back to zero. */
	depth = 0;
	for (position = open; *position != '\0'; position++) {
		if (*position == '(')
			depth++;
		if (*position == ')') {
			depth--;
			if (depth == 0)
				return position;
		}
	}

	/* Reports that the text ended inside the parenthesis. */
	return NULL;
}

/*
 * Reports whether the text starts with the word.
 */
static int
starts_with_word(
	const char *text,
	const char *word)
{
	int different;

	/* Compares the first characters of the text with the word. */
	different = strncmp(text, word, strlen(word));
	if (different == 0)
		return 1;

	/* Reports a different start. */
	return 0;
}

/*
 * Reports whether a line of a generated program is a declaration: it
 * starts with "static ", or with a tab and a type word.
 */
static int
line_declares(
	const char *line)
{
	static const char *const starts[] = {
		"static ", "\tint ", "\tunsigned ", "\tlong ", "\tshort ", "\tsigned ", "\tstruct "
	};
	unsigned int i;
	int result;

	/* Compares the line's start with each declaration start. */
	for (i = 0; i < ZC_COUNTOF(starts); i++) {
		result = starts_with_word(line, starts[i]);
		if (result)
			return 1;
	}

	/* Reports a line that starts like a statement. */
	return 0;
}

/* Checks gen expr deterministic. */
static void
test_gen_expr_deterministic(void)
{
	struct gx_gen first;
	struct gx_gen second;
	uint64_t seed;
	int size;
	size_t common;

	/* The same seed and size give the same bytes, for a range of seeds and sizes. */
	for (size = 1; size <= 5; size++) {
		for (seed = 1; seed <= 12; seed++) {
			generate(seed, size, &first);
			generate(seed, size, &second);
			CHECK_U64(first.text.length, second.text.length);
			common = first.text.length;
			if (second.text.length < common)
				common = second.text.length;
			CHECK_MEM(first.text.data, second.text.data, common);
			CHECK(first.text.length > 1000);
			gx_free(&first);
			gx_free(&second);
		}
	}

	/* Different seeds give different programs. */
	generate(1, 3, &first);
	generate(2, 3, &second);
	CHECK(first.text.length != second.text.length || memcmp(first.text.data, second.text.data, first.text.length) != 0);
	gx_free(&first);
	gx_free(&second);

	/* Seed 0, which would never move the generator, is taken as seed 1. */
	generate(0, 3, &first);
	generate(1, 3, &second);
	CHECK_U64(first.text.length, second.text.length);
	common = first.text.length;
	if (second.text.length < common)
		common = second.text.length;
	CHECK_MEM(first.text.data, second.text.data, common);
	gx_free(&first);
	gx_free(&second);

	/*
	 * The first word of xorshift64* from state 1: the shifts give 0x2000001,
	 * and 0x2000001 * 0x2545f4914f6cdd1d is (0x2545f4914f6cdd1d << 25) +
	 * 0x2545f4914f6cdd1d, which is 0x47e4ce4b896cdd1d modulo 2^64.
	 */
	generate(1, 3, &first);
	first.state = 1;
	CHECK_U64(gx_next(&first), ((uint64_t)0x47e4ce4bUL << 32) | 0x896cdd1dUL);
	gx_free(&first);
}

/* Checks gen expr balanced. */
static void
test_gen_expr_balanced(void)
{
	struct gx_gen gen;
	const char *text;
	const char *position;
	int size;
	uint64_t seed;
	long parentheses;
	long braces;
	int never_negative;
	int printf_count;
	const char *found;

	/* Walks the text of each program counting parentheses and braces. */
	for (size = 1; size <= 6; size++) {
		for (seed = 1; seed <= SEEDS_PER_SIZE; seed++) {
			generate(seed * 7 + (uint64_t)size, size, &gen);
			text = (const char *)gen.text.data;
			parentheses = 0;
			braces = 0;
			never_negative = 1;
			for (position = text; *position != '\0'; position++) {
				if (*position == '(')
					parentheses++;
				if (*position == ')')
					parentheses--;
				if (*position == '{')
					braces++;
				if (*position == '}')
					braces--;
				if (parentheses < 0 || braces < 0)
					never_negative = 0;
			}
			CHECK_I64(parentheses, 0);
			CHECK_I64(braces, 0);
			CHECK(never_negative);

			/* Requires no header include, and exactly one printf call, the checksum's. */
			CHECK(strstr(text, "#include") == NULL);
			printf_count = 0;
			found = strstr(text, "printf(\"");
			while (found != NULL) {
				printf_count++;
				found = strstr(found + 1, "printf(\"");
			}
			CHECK_I64(printf_count, 1);
			CHECK(strstr(text, "\tprintf(\"%lu\\n\", checksum);\n\treturn 0;\n}\n") != NULL);
			gx_free(&gen);
		}
	}

	/* Over many seeds the program has four to twelve functions with up to ten parameters, and every kind of statement. */
	{
		int seen_ten;
		int seen_struct_param;
		int seen_struct_result;
		int seen_switch;
		int seen_goto;
		int seen_while;
		int seen_for;
		int seen_fall;

		seen_ten = 0;
		seen_struct_param = 0;
		seen_struct_result = 0;
		seen_switch = 0;
		seen_goto = 0;
		seen_while = 0;
		seen_for = 0;
		seen_fall = 0;
		for (seed = 1; seed <= 200; seed++) {
			generate(seed, 3, &gen);
			text = (const char *)gen.text.data;
			CHECK(gen.function_count >= 4);
			CHECK(gen.function_count <= 12);
			CHECK(gen.max_params <= 10);
			if (gen.max_params == 10)
				seen_ten = 1;
			if (gen.struct_param_functions > 0)
				seen_struct_param = 1;
			if (gen.struct_result_functions > 0)
				seen_struct_result = 1;
			if (strstr(text, "\tswitch (") != NULL)
				seen_switch = 1;
			if (strstr(text, "goto L") != NULL)
				seen_goto = 1;
			if (strstr(text, "\twhile (") != NULL)
				seen_while = 1;
			if (strstr(text, "\tfor (c") != NULL)
				seen_for = 1;
			if (strstr(text, "case 0:\n") != NULL && strstr(text, "case 1:\n") != NULL)
				seen_fall = 1;
			gx_free(&gen);
		}
		CHECK(seen_ten);
		CHECK(seen_struct_param);
		CHECK(seen_struct_result);
		CHECK(seen_switch);
		CHECK(seen_goto);
		CHECK(seen_while);
		CHECK(seen_for);
		CHECK(seen_fall);
	}
}

/* Checks gen expr declared before use. */
static void
test_gen_expr_declared_before_use(void)
{
	struct gx_gen gen;
	const char *text;
	const char *position;
	const char *start;
	const char *line;
	size_t length;
	size_t i;
	int size;
	uint64_t seed;
	int lettered;
	int digited;
	char token[32];
	const char *first;

	/* Checks the first appearance of every generated name in each program. */
	for (size = 1; size <= 4; size++) {
		for (seed = 1; seed <= SEEDS_PER_SIZE; seed++) {
			generate(seed * 13 + (uint64_t)size, size, &gen);
			text = (const char *)gen.text.data;

			/* Scans the text token by token; a name is letters then digits, such as g3 or f10. */
			position = text;
			while (*position != '\0') {
				if (*position >= '0' && *position <= '9') {
					/* Skips a number with its suffix. */
					while ((*position >= '0' && *position <= '9') || (*position >= 'a' && *position <= 'z') || (*position >= 'A' && *position <= 'Z'))
						position++;
				} else if ((*position >= 'a' && *position <= 'z') || (*position >= 'A' && *position <= 'Z') || *position == '_') {
					/* Takes the whole identifier. */
					start = position;
					while ((*position >= '0' && *position <= '9') || (*position >= 'a' && *position <= 'z') || (*position >= 'A' && *position <= 'Z') || *position == '_')
						position++;
					length = (size_t)(position - start);

					/* Looks at the names made of letters followed by digits only. */
					lettered = 0;
					digited = 0;
					for (i = 0; i < length; i++) {
						if (start[i] >= '0' && start[i] <= '9')
							digited = 1;
						else if (!digited && ((start[i] >= 'a' && start[i] <= 'z') || (start[i] >= 'A' && start[i] <= 'Z')))
							lettered = 1;
						else
							lettered = 0;
					}
					if (lettered && digited && length < sizeof(token)) {
						/* Skips members after a dot, struct tags and labels, which are not declared before use. */
						if ((start > text && start[-1] == '.') || start[0] == 'S' || start[0] == 'L')
							continue;
						memcpy(token, start, length);
						token[length] = '\0';

						/* Finds the first appearance of the name as a whole word. */
						first = text;
						for (;;) {
							first = strstr(first, token);
							if (first == NULL)
								break;
							if ((first == text || !((first[-1] >= '0' && first[-1] <= '9') || (first[-1] >= 'a' && first[-1] <= 'z') || (first[-1] >= 'A' && first[-1] <= 'Z') || first[-1] == '_' || first[-1] == '.')) &&
							    !((first[length] >= '0' && first[length] <= '9') || (first[length] >= 'a' && first[length] <= 'z') || (first[length] >= 'A' && first[length] <= 'Z') || first[length] == '_'))
								break;
							first++;
						}
						CHECK(first != NULL);

						/* Requires the first appearance to be this one's own or an earlier declaration line. */
						if (first != NULL && first == start) {
							line = first;
							while (line > text && line[-1] != '\n')
								line--;
							check_count++;
							if (!line_declares(line))
								check_fail(__FILE__, __LINE__, token);
						}
					}
				} else {
					position++;
				}
			}
			gx_free(&gen);
		}
	}
}

/* Checks gen expr no zero divisor. */
static void
test_gen_expr_no_zero_divisor(void)
{
	struct gx_gen gen;
	struct gx_node **nodes;
	const char *text;
	const char *body;
	const char *position;
	size_t i;
	int size;
	uint64_t seed;
	unsigned long modulus;
	int seen_divide;

	/* Looks at every division node of each program's tree. */
	seen_divide = 0;
	for (size = 1; size <= 5; size++) {
		for (seed = 1; seed <= SEEDS_PER_SIZE; seed++) {
			generate(seed * 31 + (uint64_t)size, size, &gen);
			nodes = (struct gx_node **)gen.nodes.items;
			for (i = 0; i < gen.nodes.count; i++) {
				if (nodes[i]->kind == GX_DIVIDE) {
					seen_divide = 1;
					CHECK(nodes[i]->left != NULL);
					CHECK(nodes[i]->right != NULL);
					CHECK(nodes[i]->op == '/' || nodes[i]->op == '%');
					if (nodes[i]->right != NULL && nodes[i]->right->kind == GX_CONSTANT)
						CHECK(nodes[i]->right->value != 0UL);
				}
			}

			/* Requires the generated part of the text to hold no division operator: every division goes through a guard. */
			text = (const char *)gen.text.data;
			body = program_body(&gen);
			CHECK(strchr(body, '/') == NULL);
			CHECK(strstr(text, "sdiv_guard") != NULL);

			/* Requires every remainder-by-constant (the subscripts and the switch selectors) to divide by a positive number. */
			for (position = strstr(body, "% "); position != NULL; position = strstr(position + 1, "% ")) {
				if (position[2] >= '0' && position[2] <= '9') {
					modulus = strtoul(position + 2, NULL, 10);
					CHECK(modulus >= 1UL);
				}
			}
			gx_free(&gen);
		}
	}
	CHECK(seen_divide);
}

/* Checks gen expr shift counts. */
static void
test_gen_expr_shift_counts(void)
{
	struct gx_gen gen;
	struct gx_node **nodes;
	const char *text;
	const char *position;
	const char *open;
	const char *close;
	size_t i;
	int size;
	uint64_t seed;
	unsigned long node_shifts;
	unsigned long text_shifts;
	unsigned long masks;
	int seen_shift;

	/* Looks at every shift in each program's tree and text. */
	seen_shift = 0;
	for (size = 1; size <= 5; size++) {
		for (seed = 1; seed <= SEEDS_PER_SIZE; seed++) {
			generate(seed * 17 + (uint64_t)size, size, &gen);

			/* Requires every shift node to be masked. */
			node_shifts = 0;
			nodes = (struct gx_node **)gen.nodes.items;
			for (i = 0; i < gen.nodes.count; i++) {
				if (nodes[i]->kind == GX_SHIFT) {
					node_shifts++;
					seen_shift = 1;
					CHECK(nodes[i]->masked == 1);
					CHECK(nodes[i]->op == '<' || nodes[i]->op == '>');
				}
			}

			/* Requires every shift operator of the text to be followed by a masked count: ((unsigned long)(COUNT) & 31UL). */
			text = (const char *)gen.text.data;
			text_shifts = 0;
			for (position = text; *position != '\0'; position++) {
				if ((position[0] == '<' && position[1] == '<') || (position[0] == '>' && position[1] == '>')) {
					text_shifts++;
					open = position + 3;
					CHECK(strncmp(open, "((unsigned long)(", 17) == 0);
					close = find_matching_close(open);
					CHECK(close != NULL);
					if (close != NULL)
						CHECK(strncmp(close - 7, " & 31UL", 7) == 0);
					position++;
				}
			}
			CHECK_U64(text_shifts, node_shifts);

			/* Requires the count of masks in the text to be the count of shifts. */
			masks = 0;
			for (position = strstr(text, " & 31UL)"); position != NULL; position = strstr(position + 1, " & 31UL)"))
				masks++;
			CHECK_U64(masks, node_shifts);
			gx_free(&gen);
		}
	}
	CHECK(seen_shift);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_gen_expr_deterministic();
	test_gen_expr_balanced();
	test_gen_expr_declared_before_use();
	test_gen_expr_no_zero_divisor();
	test_gen_expr_shift_counts();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_gen_expr");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
