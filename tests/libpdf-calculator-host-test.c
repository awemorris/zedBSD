/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Host test for libpdf's PostScript calculator functions (ISO 32000-1
 * §7.10.5): programs that run, programs refused when they are run or read,
 * and the limits on the stack, the steps and the nesting of braces.
 *
 * Every expected value is worked out by hand from the operators' meaning.
 */

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <pdf.h>

#include "internal.h"

/* The room for a generated program's text. */
#define TEXT_MAX 131072

/* The most values one case takes from the top of the stack. */
#define CASE_OUTPUTS_MAX 5

/*
 * One program to run: its inputs, what the run reports, and the values
 * taken from the top of the stack.
 */
struct run_case {
	const char *text;
	int input_count;
	double inputs[2];
	int error;
	int output_count;
	double outputs[CASE_OUTPUTS_MAX];
};

/* The programs that are read, then run. */
static const struct run_case run_cases[] = {
	{"{dup}", 1, {0.5}, 0, 2, {0.5, 0.5}},
	{"{exch}", 2, {1.0, 2.0}, 0, 2, {2.0, 1.0}},
	{"{pop -3.5 % x }\n.25}", 1, {9.0}, 0, 2, {-3.5, 0.25}},
	{"{true{1}{2}ifelse}", 1, {0.0}, 0, 1, {1.0}},
	{"{false {1} {2} ifelse}", 1, {0.0}, 0, 1, {2.0}},
	{"{false {pop 7} if}", 1, {5.0}, 0, 1, {5.0}},
	{"{true {false {1} {true {3} if} ifelse} {4} ifelse}", 1, {0.0}, 0, 1, {3.0}},
	{"{1 2 3}", 1, {0.0}, 0, 2, {2.0, 3.0}},
	{"{pop}", 1, {0.5}, PDF_EFORMAT, 1, {0.0}},
	{"{pop pop}", 1, {0.5}, PDF_EFORMAT, 1, {0.0}},
	{"{exch}", 1, {0.5}, PDF_EFORMAT, 1, {0.0}},
	{"{true}", 1, {0.5}, PDF_EFORMAT, 1, {0.0}},
	{"{{1} if}", 1, {0.5}, PDF_EFORMAT, 1, {0.0}},
	{"{-4.5 abs 4.5 neg -4.8 ceiling -4.8 floor}", 1, {0.0}, 0, 4, {4.5, -4.5, -4.0, -5.0}},
	{"{-4.8 truncate -47.8 cvi 3 cvr -6.5 round 6.5 round}", 1, {0.0}, 0, 5, {-4.0, -47.0, 3.0, -6.0, 7.0}},
	{"{9 sqrt 30 sin 0 cos 10 ln 100 log}", 1, {0.0}, 0, 5, {3.0, 0.5, 1.0, 2.302585093, 2.0}},
	{"{3 4 add 3 4 sub 3 4 mul 3 2 div 9 0.5 exp}", 1, {0.0}, 0, 5, {7.0, -1.0, 12.0, 1.5, 3.0}},
	{"{0 1 atan -1 0 atan 0 -1 atan}", 1, {0.0}, 0, 3, {0.0, 270.0, 180.0}},
	{"{-5 3 idiv 5 3 mod -5 3 mod 5.0 3 idiv}", 1, {0.0}, 0, 4, {-1.0, 2.0, -2.0, 1.0}},
	{"{7 3 bitshift 142 -3 bitshift -8 -1 bitshift 1 31 bitshift 1 32 bitshift}", 1, {0.0}, 0, 5, {56.0, 17.0, -4.0, -2147483648.0, 0.0}},
	{"{99 1 and 17 5 or 7 3 xor 52 not}", 1, {0.0}, 0, 4, {1.0, 21.0, 4.0, -53.0}},
	{"{true false and {1} {2} ifelse true false or {1} {2} ifelse true true xor {1} {2} ifelse true not {1} {2} ifelse}", 1, {0.0}, 0, 4, {2.0, 1.0, 2.0, 2.0}},
	{"{4 4.0 eq {1} {2} ifelse true 1 eq {1} {2} ifelse 1 2 ne {1} {2} ifelse}", 1, {0.0}, 0, 3, {1.0, 2.0, 1.0}},
	{"{2 1 gt {1} {2} ifelse 1 1 ge {1} {2} ifelse 2 1 lt {1} {2} ifelse 1 1 le {1} {2} ifelse}", 1, {0.0}, 0, 4, {1.0, 1.0, 2.0, 1.0}},
	{"{1 2 3 2 copy}", 1, {0.0}, 0, 5, {1.0, 2.0, 3.0, 2.0, 3.0}},
	{"{1 2 3 0 copy}", 1, {0.0}, 0, 3, {1.0, 2.0, 3.0}},
	{"{1 2 3 0 index}", 1, {0.0}, 0, 4, {1.0, 2.0, 3.0, 3.0}},
	{"{1 2 3 2 index}", 1, {0.0}, 0, 4, {1.0, 2.0, 3.0, 1.0}},
	{"{true 1 index}", 1, {0.0}, 0, 1, {0.0}},
	{"{1 2 3 3 -1 roll}", 1, {0.0}, 0, 3, {2.0, 3.0, 1.0}},
	{"{1 2 3 3 1 roll}", 1, {0.0}, 0, 3, {3.0, 1.0, 2.0}},
	{"{1 2 3 3 -4 roll}", 1, {0.0}, 0, 3, {2.0, 3.0, 1.0}},
	{"{1 2 3 0 5 roll}", 1, {0.0}, 0, 3, {1.0, 2.0, 3.0}},
	{"{1 2 3 2 2000000001 roll}", 1, {0.0}, 0, 3, {1.0, 3.0, 2.0}},
	{"{1 0 div}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 0 idiv}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 0 mod}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{0 0 atan}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{0 log}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{-1 ln}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{-1 sqrt}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{-1 0.5 exp}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{0 -1 exp}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{10 31 exp}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{3000000000 1 idiv}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{true 1 add}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{true 1 and}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{true false gt}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{true abs}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 2 9 copy}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 -1 copy}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 9 index}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 -1 index}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 2 9 1 roll}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}},
	{"{1 2 -1 1 roll}", 1, {0.0}, PDF_EFORMAT, 1, {0.0}}
};

/* The texts that are no program. */
static const char *const refused_texts[] = {
	"{dup",
	"dup}",
	"",
	"{{1}}",
	"{{1} 2 if}",
	"{{1} ifelse}",
	"{{1} {2} if}",
	"{{1} {2} {3} ifelse}",
	"{foo}",
	"{/a}",
	"{(a)}",
	"{1 [}"
};

static int check_run(const char *label, const char *text, const struct run_case *expected);
static int check_read(const char *label, const char *text, int expected);
static int check_counts(void);
static int check_limits(void);
static void build_text(char *text, const char *head, const char *repeated, int repeats, const char *middle, const char *closing, int closings, const char *tail);

/*
 * Runs every case, naming each program that does not behave, and reports
 * PASS only when all of them did.
 */
int
main(void)
{
	size_t index;
	size_t count;
	int failures;

	/* Runs the programs of the table. */
	failures = 0;
	count = sizeof(run_cases) / sizeof(run_cases[0]);
	for (index = 0; index < count; index++)
		failures += check_run(run_cases[index].text, run_cases[index].text, &run_cases[index]);

	/* Reads the texts that must be refused. */
	count = sizeof(refused_texts) / sizeof(refused_texts[0]);
	for (index = 0; index < count; index++)
		failures += check_read(refused_texts[index], refused_texts[index], PDF_EFORMAT);

	/* Checks the refusals of run's counts and the limits. */
	failures += check_counts();
	failures += check_limits();

	/* Reports the whole result. */
	if (failures != 0) {
		printf("libpdf-calculator-host-test: FAIL\n");
		return 1;
	}
	printf("libpdf-calculator-host-test: PASS\n");

	/* Succeeded: every program behaved. */
	return 0;
}

/* Reads and runs one program against its expectation; reports 1 for a miss. */
static int
check_run(
	const char *label,
	const char *text,
	const struct run_case *expected)
{
	struct pdf_calculator *calculator;
	double outputs[CASE_OUTPUTS_MAX];
	double difference;
	int error;
	int index;
	int missed;

	/* Every program of the table is one that reads. */
	error = pdf_calculator_read((const unsigned char *)text, strlen(text), &calculator);
	if (error != 0) {
		printf("FAIL %s: read reported %d\n", label, error);
		return 1;
	}

	/* Runs it and frees it. */
	error = pdf_calculator_run(calculator, expected->inputs, expected->input_count, outputs, expected->output_count);
	pdf_calculator_free(calculator);

	/* Compares what the run reported. */
	if (error != expected->error) {
		printf("FAIL %s: run reported %d, not %d\n", label, error, expected->error);
		return 1;
	}

	/* A refused run has no values to compare. */
	if (error != 0)
		return 0;

	/* Compares the values. */
	missed = 0;
	for (index = 0; index < expected->output_count; index++) {
		difference = fabs(outputs[index] - expected->outputs[index]);
		if (!(difference <= 1e-6)) {
			printf("FAIL %s: output %d is %g, not %g\n", label, index, outputs[index], expected->outputs[index]);
			missed = 1;
		}
	}

	/* Reports whether any value missed. */
	return missed;
}

/* Reads one text and compares what the read reports; reports 1 for a miss. */
static int
check_read(
	const char *label,
	const char *text,
	int expected)
{
	struct pdf_calculator *calculator;
	int error;

	/* Reads the text. */
	error = pdf_calculator_read((const unsigned char *)text, strlen(text), &calculator);

	/* A failed read publishes nothing. */
	if (error != 0 && calculator != NULL) {
		printf("FAIL %s: a failed read left a program\n", label);
		return 1;
	}
	pdf_calculator_free(calculator);

	/* Compares the report. */
	if (error != expected) {
		printf("FAIL %s: read reported %d, not %d\n", label, error, expected);
		return 1;
	}

	/* The text behaved. */
	return 0;
}

/* Checks that run refuses the counts of inputs and outputs that cannot be. */
static int
check_counts(void)
{
	static const double inputs[PDF_CALCULATOR_STACK_MAX + 1];
	struct pdf_calculator *calculator;
	double output;
	int none;
	int many;
	int empty;
	int error;

	/* Reads the shortest program. */
	error = pdf_calculator_read((const unsigned char *)"{}", 2, &calculator);
	if (error != 0) {
		printf("FAIL {}: read reported %d\n", error);
		return 1;
	}

	/* No input, more inputs than the stack, and no output. */
	none = pdf_calculator_run(calculator, inputs, 0, &output, 1);
	many = pdf_calculator_run(calculator, inputs, PDF_CALCULATOR_STACK_MAX + 1, &output, 1);
	empty = pdf_calculator_run(calculator, inputs, 1, &output, 0);
	pdf_calculator_free(calculator);

	/* Each is an argument that cannot be. */
	if (none != EINVAL || many != EINVAL || empty != EINVAL) {
		printf("FAIL {}: the counts reported %d %d %d\n", none, many, empty);
		return 1;
	}

	/* The counts are refused. */
	return 0;
}

/* Checks the limits of the stack, the steps and the nesting with generated texts. */
static int
check_limits(void)
{
	static char text[TEXT_MAX];
	static const struct run_case one = {NULL, 1, {0.0}, 0, 1, {1.0}};
	static const struct run_case overflow = {NULL, 1, {0.0}, PDF_EFORMAT, 1, {0.0}};
	struct pdf_calculator *calculator;
	size_t steps;
	int failures;
	int error;

	/* With the input, 99 numbers fill the stack of 100 and 100 numbers overflow it. */
	failures = 0;
	build_text(text, "{", "1 ", 99, "", "", 0, "}");
	failures += check_run("99 numbers", text, &one);
	build_text(text, "{", "1 ", 100, "", "", 0, "}");
	failures += check_run("100 numbers", text, &overflow);

	/* Copying 60 of the 61 values would pass the stack of 100. */
	build_text(text, "{", "1 ", 60, "60 copy", "", 0, "}");
	failures += check_run("60 copy", text, &overflow);

	/* 8192 pairs are exactly the most steps a program may have. */
	build_text(text, "{", "pop 1 ", 8192, "", "", 0, "}");
	failures += check_run("16384 steps", text, &one);
	error = pdf_calculator_read((const unsigned char *)text, strlen(text), &calculator);
	steps = 0;
	if (error == 0)
		steps = pdf_calculator_steps(calculator);
	pdf_calculator_free(calculator);
	if (steps != 16384) {
		printf("FAIL 16384 steps: the program has %zu\n", steps);
		failures++;
	}

	/* One step more is refused. */
	build_text(text, "{", "pop 1 ", 8192, "1 ", "", 0, "}");
	failures += check_read("16385 steps", text, ENOTSUP);

	/* The outer brace and 31 inner ones are 32 levels; 32 inner ones are one too many. */
	build_text(text, "{", "true { ", 31, "1", " } if", 31, "}");
	failures += check_run("32 levels", text, &one);
	build_text(text, "{", "true { ", 32, "1", " } if", 32, "}");
	failures += check_read("33 levels", text, ENOTSUP);

	/* Reports how many limits missed. */
	return failures;
}

/* Builds head, repeated text, a middle, the closings and a tail into one text. */
static void
build_text(
	char *text,
	const char *head,
	const char *repeated,
	int repeats,
	const char *middle,
	const char *closing,
	int closings,
	const char *tail)
{
	char *end;
	size_t length;
	int index;

	/* Starts with the head. */
	end = text;
	length = strlen(head);
	memcpy(end, head, length);
	end += length;

	/* Appends the repeated part. */
	length = strlen(repeated);
	for (index = 0; index < repeats; index++) {
		memcpy(end, repeated, length);
		end += length;
	}

	/* Appends the middle. */
	length = strlen(middle);
	memcpy(end, middle, length);
	end += length;

	/* Appends the closings. */
	length = strlen(closing);
	for (index = 0; index < closings; index++) {
		memcpy(end, closing, length);
		end += length;
	}

	/* Ends with the tail and the terminating byte. */
	length = strlen(tail);
	memcpy(end, tail, length + 1);
}
