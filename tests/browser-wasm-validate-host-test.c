/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the validator (libbrowser/wasm/validate.c and instruction.c, over the
 * module reader) linked alone: each rule with a function or a module that
 * keeps it and one that breaks it, every byte of the good modules changed, the
 * failure of each allocation, and, when WASM_SPEC_CASES names a file of
 * modules taken from the specification's tests, each of them.
 *
 * Every byte sequence below is written by hand from the module format and the
 * validation rules, not taken from a run of the validator.
 */

#include "wasm/module.h"
#include "wasm/validate.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A module being written for a check, and where the first function's body begins in it. */
struct image {
	uint8_t data[65536];
	size_t size;
	size_t body_at;
};

/* What the environment of a function case leaves out. */
#define LEAVE_MEMORY		1U
#define LEAVE_DATA_COUNT	2U

/* The most good modules kept for the damaging run. */
#define KEPT_MAX		256

/* The checks that failed, the allocation that is to fail next (0 for none), and the good modules. */
static int failures;
static long allocation_countdown;
static struct image *kept[KEPT_MAX];
static int kept_count;

static void check(const char *label, int condition);
static void image_begin(struct image *image);
static void image_section(struct image *image, unsigned id, const uint8_t *content, size_t size);
static size_t put_number(uint8_t *at, size_t value);
static void keep(const struct image *image);
static uint8_t type_byte(char letter);
static int digit(char letter);
static int read_and_check(const struct image *image, struct wasm_error *error);
static void expect_module(const char *label, const struct image *image, int good, const char *text);
static void build_case(struct image *image, const char *params, const char *results, const uint8_t *body, size_t size, unsigned leave);
static void expect_function(const char *label, const char *params, const char *results, const uint8_t *body, size_t size, unsigned leave, const char *text);
static void check_opcodes(void);
static void check_values(void);
static void check_blocks(void);
static void check_if(void);
static void check_unreachable(void);
static void check_branches(void);
static void check_calls(void);
static void check_select(void);
static void check_variables(void);
static void check_memory(void);
static void check_data_instructions(void);
static void check_tables(void);
static void check_references(void);
static void check_locals(void);
static void check_ends(void);
static void check_constants(void);
static void check_segments(void);
static void expect_tagged(const char *label, const uint8_t *body, size_t size, const char *text);
static void check_exceptions(void);
static void check_try_table(void);
static void check_tail_calls(void);
static void check_damaged(void);
static void check_memory_failure(void);
static void check_specification(void);

void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);

/* A function case in a module of two tags that must be accepted, and one that must be refused with text. */
#define TAGGED(label, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		expect_tagged(label, body, sizeof(body), NULL); \
	} while (0)

#define UNTAGGED(label, text, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		expect_tagged(label, body, sizeof(body), text); \
	} while (0)

/* A function case that must be accepted, and one that must be refused with text. */
#define VALID(label, params, results, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		expect_function(label, params, results, body, sizeof(body), 0U, NULL); \
	} while (0)

#define INVALID(label, params, results, text, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		expect_function(label, params, results, body, sizeof(body), 0U, text); \
	} while (0)

#define WITHOUT(label, leave, text, ...) \
	do { \
		static const uint8_t body[] = {__VA_ARGS__}; \
		expect_function(label, "", "", body, sizeof(body), leave, text); \
	} while (0)

#define ADD_SECTION(image, id, ...) \
	do { \
		static const uint8_t content[] = {__VA_ARGS__}; \
		image_section(image, id, content, sizeof(content)); \
	} while (0)

int
main(void)
{
	/* Each rule in turn, then the damaged modules and the specification's. */
	check_opcodes();
	check_exceptions();
	check_try_table();
	check_tail_calls();
	check_values();
	check_blocks();
	check_if();
	check_unreachable();
	check_branches();
	check_calls();
	check_select();
	check_variables();
	check_memory();
	check_data_instructions();
	check_tables();
	check_references();
	check_locals();
	check_ends();
	check_constants();
	check_segments();
	check_damaged();
	check_memory_failure();
	check_specification();

	if (failures != 0) {
		printf("browser-wasm-validate-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-wasm-validate-host-test: PASS\n");
	return 0;
}

/* Counts a check and prints it. */
static void
check(
	const char *label,
	int condition)
{
	if (condition == 0) {
		printf("FAIL %s\n", label);
		failures++;
		return;
	}

	printf("ok %s\n", label);
}

/* Starts a module with its magic and its version. */
static void
image_begin(
	struct image *image)
{
	static const uint8_t header[] = {0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00};

	memcpy(image->data, header, sizeof(header));
	image->size = sizeof(header);
	image->body_at = 0U;
}

/* Writes a LEB128 number and returns its length. */
static size_t
put_number(
	uint8_t *at,
	size_t value)
{
	size_t length;

	length = 0U;
	while (value >= 0x80U) {
		at[length++] = (uint8_t)(value | 0x80U);
		value >>= 7;
	}

	at[length++] = (uint8_t)value;
	return length;
}

/* Appends one section with its number and its size. */
static void
image_section(
	struct image *image,
	unsigned id,
	const uint8_t *content,
	size_t size)
{
	image->data[image->size++] = (uint8_t)id;
	image->size += put_number(image->data + image->size, size);
	memcpy(image->data + image->size, content, size);
	image->size += size;
}

/* Keeps a copy of a good module for the damaging run. */
static void
keep(
	const struct image *image)
{
	if (kept_count >= KEPT_MAX)
		return;

	kept[kept_count] = malloc(sizeof(*image));
	if (kept[kept_count] == NULL)
		return;

	memcpy(kept[kept_count], image, sizeof(*image));
	kept_count++;
}

/* Reads a module and checks it; the answer is the reader's or the validator's. */
static int
read_and_check(
	const struct image *image,
	struct wasm_error *error)
{
	struct wasm_module *module;
	int status;

	module = NULL;
	status = wasm_module_read(image->data, image->size, &module, error);
	if (status != 0)
		return status;

	status = wasm_module_check(module, error);
	wasm_module_free(module);
	return status;
}

/* Expects a whole module to pass, or to be refused with text in its message. */
static void
expect_module(
	const char *label,
	const struct image *image,
	int good,
	const char *text)
{
	struct wasm_error error;
	struct wasm_module *module;
	int status;
	int matched;

	/* The reader must accept the module, so that the check below is the validator's. */
	module = NULL;
	status = wasm_module_read(image->data, image->size, &module, &error);
	if (status != 0) {
		printf("  %s: the module is not read: %s @%u\n", label, error.text, (unsigned)error.offset);
		check(label, 0);
		return;
	}

	memset(&error, 0, sizeof(error));
	status = wasm_module_check(module, &error);
	wasm_module_free(module);
	if (good != 0) {
		matched = status == 0;
		if (matched)
			keep(image);
	} else {
		matched = status == EINVAL && error.text[0] != '\0' && error.offset <= image->size &&
			  (text == NULL || strstr(error.text, text) != NULL);
	}

	if (!matched)
		printf("  %s: status %d, \"%s\" @%u\n", label, status, status == 0 ? "" : error.text, (unsigned)error.offset);
	check(label, matched);
}

/* The byte of a value type by its letter. */
static uint8_t
type_byte(
	char letter)
{
	switch (letter) {
	case 'i':
		return 0x7f;
	case 'I':
		return 0x7e;
	case 'f':
		return 0x7d;
	case 'F':
		return 0x7c;
	case 'r':
		return 0x70;
	default:
		return 0x6f;
	}
}

/*
 * A module whose function 0 has the body given.  Around it: type 0 the
 * function's, 1 ()->(), 2 (i32)->(i32,i32), 3 (i32,i32)->(i32), 4 (i32)->(i32);
 * function 1 of type 1, not named by anything; a funcref table 0 and an
 * externref table 1; a memory; global 0 an i32 constant and global 1 a mutable
 * i64; function 0 exported; element segment 0 the functions [0] and segment 1
 * externref, both passive; one data segment with its data count.
 */
static void
build_case(
	struct image *image,
	const char *params,
	const char *results,
	const uint8_t *body,
	size_t size,
	unsigned leave)
{
	static uint8_t content[65536];
	static const uint8_t others[] = {0x60, 0x00, 0x00, 0x60, 0x01, 0x7f, 0x02, 0x7f, 0x7f,
					 0x60, 0x02, 0x7f, 0x7f, 0x01, 0x7f, 0x60, 0x01, 0x7f, 0x01, 0x7f};
	size_t at;
	size_t length;
	size_t index;

	image_begin(image);

	/* The types. */
	at = 0U;
	content[at++] = 0x05;
	content[at++] = 0x60;
	length = strlen(params);
	content[at++] = (uint8_t)length;
	for (index = 0U; index < length; index++)
		content[at++] = type_byte(params[index]);
	length = strlen(results);
	content[at++] = (uint8_t)length;
	for (index = 0U; index < length; index++)
		content[at++] = type_byte(results[index]);
	memcpy(content + at, others, sizeof(others));
	at += sizeof(others);
	image_section(image, 1U, content, at);

	ADD_SECTION(image, 3U, 0x02, 0x00, 0x01);
	ADD_SECTION(image, 4U, 0x02, 0x70, 0x00, 0x01, 0x6f, 0x00, 0x01);
	if ((leave & LEAVE_MEMORY) == 0U)
		ADD_SECTION(image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(image, 6U, 0x02, 0x7f, 0x00, 0x41, 0x00, 0x0b, 0x7e, 0x01, 0x42, 0x00, 0x0b);
	ADD_SECTION(image, 7U, 0x01, 0x01, 'f', 0x00, 0x00);
	ADD_SECTION(image, 9U, 0x02, 0x01, 0x00, 0x01, 0x00, 0x05, 0x6f, 0x01, 0xd0, 0x6f, 0x0b);
	if ((leave & LEAVE_DATA_COUNT) == 0U)
		ADD_SECTION(image, 12U, 0x01);

	/* The two bodies. */
	at = 0U;
	content[at++] = 0x02;
	at += put_number(content + at, size);
	length = at;
	memcpy(content + at, body, size);
	at += size;
	content[at++] = 0x02;
	content[at++] = 0x00;
	content[at++] = 0x0b;
	image->data[image->size++] = 10U;
	image->size += put_number(image->data + image->size, at);
	image->body_at = image->size + length;
	memcpy(image->data + image->size, content, at);
	image->size += at;

	ADD_SECTION(image, 11U, 0x01, 0x01, 0x00);
}

/* One function case: text NULL means it must be accepted. */
static void
expect_function(
	const char *label,
	const char *params,
	const char *results,
	const uint8_t *body,
	size_t size,
	unsigned leave,
	const char *text)
{
	static struct image image;

	build_case(&image, params, results, body, size, leave);
	expect_module(label, &image, text == NULL, text);
}

/* The instructions that are there, and the ones that are not. */
/*
 * Expects a function of no parameters and no results, whose body begins with
 * no declarations of locals, to be accepted (text NULL) or refused with text.
 * The module has the types [] -> [], [i32] -> [] and [] -> [i32] and the tags
 * of the first two.
 */
static void
expect_tagged(
	const char *label,
	const uint8_t *body,
	size_t size,
	const char *text)
{
	static struct image image;
	static uint8_t content[256];
	size_t at;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x03, 0x60, 0x00, 0x00, 0x60, 0x01, 0x7f, 0x00, 0x60, 0x00, 0x01, 0x7f);
	ADD_SECTION(&image, 3U, 0x01, 0x00);
	ADD_SECTION(&image, 13U, 0x02, 0x00, 0x00, 0x00, 0x01);

	/* One body, with no locals. */
	at = 0U;
	content[at++] = 0x01;
	at += put_number(content + at, size + 1U);
	content[at++] = 0x00;
	memcpy(content + at, body, size);
	at += size;
	image_section(&image, 10U, content, at);
	expect_module(label, &image, text == NULL, text);
}

/* try, catch, catch_all, throw, rethrow and delegate: each form that stands and each that is refused. */
static void
check_exceptions(
	void)
{
	/* The forms that stand: tag 0 carries nothing, tag 1 an i32. */
	TAGGED("try alone", 0x06, 0x40, 0x0b, 0x0b);
	TAGGED("try catch", 0x06, 0x40, 0x07, 0x00, 0x0b, 0x0b);
	TAGGED("two catches", 0x06, 0x40, 0x07, 0x00, 0x07, 0x01, 0x1a, 0x0b, 0x0b);
	TAGGED("catch_all", 0x06, 0x40, 0x19, 0x0b, 0x0b);
	TAGGED("catch then catch_all", 0x06, 0x40, 0x07, 0x00, 0x19, 0x0b, 0x0b);
	TAGGED("delegate 0", 0x06, 0x40, 0x18, 0x00, 0x0b);
	TAGGED("delegate past a block", 0x02, 0x40, 0x06, 0x40, 0x18, 0x01, 0x0b, 0x0b);
	TAGGED("delegate to a catch", 0x06, 0x40, 0x19, 0x06, 0x40, 0x18, 0x00, 0x0b, 0x0b);
	TAGGED("rethrow 0", 0x06, 0x40, 0x07, 0x00, 0x09, 0x00, 0x0b, 0x0b);
	TAGGED("rethrow from a block in a catch", 0x06, 0x40, 0x19, 0x02, 0x40, 0x09, 0x01, 0x0b, 0x0b, 0x0b);
	TAGGED("throw with a value", 0x41, 0x01, 0x08, 0x01, 0x0b);
	TAGGED("a try of a value and its catch", 0x06, 0x7f, 0x41, 0x01, 0x07, 0x01, 0x0b, 0x1a, 0x0b);
	TAGGED("a try in unreachable code", 0x00, 0x06, 0x7f, 0x41, 0x01, 0x07, 0x01, 0x0b, 0x1a, 0x0b);

	/* The forms that are refused. */
	UNTAGGED("catch outside", "catch does not match a try", 0x07, 0x00, 0x0b);
	UNTAGGED("catch in a block", "catch does not match a try", 0x02, 0x40, 0x07, 0x00, 0x0b, 0x0b);
	UNTAGGED("catch_all outside", "catch-all does not match a try", 0x19, 0x0b);
	UNTAGGED("catch after catch_all", "catch after catch-all for try", 0x06, 0x40, 0x19, 0x07, 0x00, 0x0b, 0x0b);
	UNTAGGED("catch_all twice", "catch-all already present for try", 0x06, 0x40, 0x19, 0x19, 0x0b, 0x0b);
	UNTAGGED("delegate after a catch", "delegate does not match a try", 0x06, 0x40, 0x07, 0x00, 0x18, 0x00, 0x0b);
	UNTAGGED("delegate after a catch_all", "delegate does not match a try", 0x06, 0x40, 0x19, 0x18, 0x00, 0x0b);
	UNTAGGED("delegate without a try", "delegate does not match a try", 0x02, 0x40, 0x18, 0x00, 0x0b);
	UNTAGGED("delegate too deep", "invalid branch depth: 1", 0x06, 0x40, 0x18, 0x01, 0x0b);
	UNTAGGED("delegate far too deep", "invalid branch depth: 4294967295", 0x06, 0x40, 0x18, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x0b);
	UNTAGGED("rethrow outside", "rethrow not targeting catch or catch-all", 0x09, 0x00, 0x0b);
	UNTAGGED("rethrow in the body", "rethrow not targeting catch or catch-all", 0x06, 0x40, 0x09, 0x00, 0x19, 0x0b, 0x0b);
	UNTAGGED("rethrow of a block in a catch", "rethrow not targeting catch or catch-all",
		 0x06, 0x40, 0x19, 0x02, 0x40, 0x09, 0x00, 0x0b, 0x0b, 0x0b);
	UNTAGGED("rethrow too deep", "unknown label 2", 0x06, 0x40, 0x19, 0x09, 0x02, 0x0b, 0x0b);
	UNTAGGED("an unknown tag caught", "unknown tag 2", 0x06, 0x40, 0x07, 0x02, 0x0b, 0x0b);
	UNTAGGED("an unknown tag thrown", "unknown tag 7", 0x08, 0x07, 0x0b);
	UNTAGGED("else in a try", "else without an if", 0x06, 0x40, 0x05, 0x0b, 0x0b);
	UNTAGGED("throw without its value", "throw[0] expected type i32", 0x08, 0x01, 0x0b);
	UNTAGGED("a value left by a catch", "values are left on the stack", 0x06, 0x40, 0x07, 0x01, 0x0b, 0x0b);
	UNTAGGED("a catch that gives no value", "end[0] expected type i32", 0x06, 0x7f, 0x41, 0x01, 0x07, 0x00, 0x0b, 0x1a, 0x0b);
}

/* try_table and throw_ref: the clauses' labels and types, and the mix with try that is refused. */
static void
check_try_table(
	void)
{
	/* The forms that stand: tag 0 carries nothing, tag 1 an i32; 0x69 is exnref. */
	TAGGED("try_table without a clause", 0x1f, 0x40, 0x00, 0x0b, 0x0b);
	TAGGED("try_table of a value", 0x1f, 0x7f, 0x00, 0x41, 0x01, 0x0b, 0x1a, 0x0b);
	TAGGED("catch to the block around", 0x02, 0x40, 0x1f, 0x40, 0x01, 0x00, 0x00, 0x00, 0x0b, 0x0b, 0x0b);
	TAGGED("catch of a value", 0x02, 0x7f, 0x1f, 0x40, 0x01, 0x00, 0x01, 0x00, 0x0b, 0x41, 0x00, 0x0b, 0x1a, 0x0b);
	TAGGED("catch_ref", 0x02, 0x69, 0x1f, 0x40, 0x01, 0x01, 0x00, 0x00, 0x0b, 0xd0, 0x69, 0x0b, 0x1a, 0x0b);
	TAGGED("catch_all to the function", 0x1f, 0x40, 0x01, 0x02, 0x00, 0x0b, 0x0b);
	TAGGED("catch_all_ref", 0x02, 0x69, 0x1f, 0x40, 0x01, 0x03, 0x00, 0x0b, 0x00, 0x0b, 0x1a, 0x0b);
	TAGGED("catch_all to a loop", 0x03, 0x40, 0x1f, 0x40, 0x01, 0x02, 0x00, 0x0b, 0x0b, 0x0b);
	TAGGED("two clauses", 0x1f, 0x40, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x0b, 0x0b);
	TAGGED("throw_ref of a null", 0xd0, 0x69, 0x0a, 0x0b);
	TAGGED("anything after throw_ref", 0xd0, 0x69, 0x0a, 0x1a, 0x0b);

	/* The clauses that are refused. */
	UNTAGGED("a fifth catch kind", "invalid catch kind 4", 0x1f, 0x40, 0x01, 0x04, 0x00, 0x0b, 0x0b);
	UNTAGGED("too many clauses", "try_table size 5", 0x1f, 0x40, 0x05, 0x0b);
	UNTAGGED("a label past the function", "unknown label 1", 0x1f, 0x40, 0x01, 0x02, 0x01, 0x0b, 0x0b);
	UNTAGGED("a clause of an unknown tag", "unknown tag 2", 0x1f, 0x40, 0x01, 0x00, 0x02, 0x00, 0x0b, 0x0b);
	UNTAGGED("a label without the tag's value", "do not match label 0", 0x1f, 0x40, 0x01, 0x00, 0x01, 0x00, 0x0b, 0x0b);
	UNTAGGED("a label without exnref", "do not match label 0", 0x1f, 0x40, 0x01, 0x01, 0x00, 0x00, 0x0b, 0x0b);
	UNTAGGED("catch_all to a label of a value", "do not match label 0",
		 0x02, 0x7f, 0x1f, 0x40, 0x01, 0x02, 0x00, 0x0b, 0x41, 0x00, 0x0b, 0x1a, 0x0b);
	UNTAGGED("catch_all_ref to a label of i32", "do not match label 0",
		 0x02, 0x7f, 0x1f, 0x40, 0x01, 0x03, 0x00, 0x0b, 0x41, 0x00, 0x0b, 0x1a, 0x0b);
	UNTAGGED("an i32 to a label of exnref", "do not match label 0",
		 0x02, 0x69, 0x1f, 0x40, 0x01, 0x00, 0x01, 0x00, 0x0b, 0xd0, 0x69, 0x0b, 0x1a, 0x0b);

	/* What closes or continues a try does not do so for a try_table. */
	UNTAGGED("else in a try_table", "else without an if", 0x1f, 0x40, 0x00, 0x05, 0x0b, 0x0b);
	UNTAGGED("catch in a try_table", "catch does not match a try", 0x1f, 0x40, 0x00, 0x07, 0x00, 0x0b, 0x0b);
	UNTAGGED("catch_all in a try_table", "catch-all does not match a try", 0x1f, 0x40, 0x00, 0x19, 0x0b, 0x0b);
	UNTAGGED("delegate of a try_table", "delegate does not match a try", 0x1f, 0x40, 0x00, 0x18, 0x00, 0x0b);

	/* The two forms of exception instructions in one function. */
	UNTAGGED("try then try_table", "mix of legacy and new exception handling", 0x06, 0x40, 0x0b, 0x1f, 0x40, 0x00, 0x0b, 0x0b);
	UNTAGGED("try_table then try", "mix of legacy and new exception handling", 0x1f, 0x40, 0x00, 0x0b, 0x06, 0x40, 0x0b, 0x0b);
	UNTAGGED("try_table in a try", "mix of legacy and new exception handling", 0x06, 0x40, 0x1f, 0x40, 0x00, 0x0b, 0x0b, 0x0b);
	UNTAGGED("try then throw_ref", "mix of legacy and new exception handling", 0x06, 0x40, 0x0b, 0xd0, 0x69, 0x0a, 0x0b);

	/* throw_ref takes an exnref. */
	UNTAGGED("throw_ref of nothing", "throw_ref[0] expected type exnref", 0x0a, 0x0b);
	UNTAGGED("throw_ref of an externref", "throw_ref[0] expected type exnref", 0xd0, 0x6f, 0x0a, 0x0b);
}

/* The calls in the place of a return: the callee's results are the function's. */
static void
check_tail_calls(void)
{
	VALID("return_call of the same results", "", "", 0x00, 0x12, 0x01, 0x0b);
	VALID("return_call of itself", "i", "i", 0x00, 0x20, 0x00, 0x12, 0x00, 0x0b);
	VALID("anything after return_call", "", "", 0x00, 0x12, 0x01, 0x1a, 0x0b);
	INVALID("return_call of other results", "", "i", "return_call: tail call type error", 0x00, 0x12, 0x01, 0x0b);
	INVALID("return_call without its argument", "i", "", "return_call", 0x00, 0x12, 0x00, 0x0b);
	INVALID("return_call of an unknown function", "", "", "unknown function", 0x00, 0x12, 0x02, 0x0b);
	VALID("return_call_indirect of the same results", "", "", 0x00, 0x41, 0x00, 0x13, 0x01, 0x00, 0x0b);
	INVALID("return_call_indirect of other results", "", "", "return_call_indirect: tail call type error",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x13, 0x04, 0x00, 0x0b);
	INVALID("return_call_indirect through externref", "", "", "funcref", 0x00, 0x41, 0x00, 0x13, 0x01, 0x01, 0x0b);
	INVALID("return_call_indirect through an unknown table", "", "", "unknown table",
		0x00, 0x41, 0x00, 0x13, 0x01, 0x05, 0x0b);
}

static void
check_opcodes(void)
{
	VALID("row 1: nop", "", "", 0x00, 0x01, 0x01, 0x0b);
	VALID("row 1: try_table (1f)", "", "", 0x00, 0x1f, 0x40, 0x00, 0x0b, 0x0b);
	VALID("row 1: throw_ref (0a)", "", "", 0x00, 0xd0, 0x69, 0x0a, 0x0b);
	VALID("row 1: a local of exnref", "", "", 0x01, 0x01, 0x69, 0x20, 0x00, 0xd1, 0x1a, 0x0b);
	INVALID("row 1: call_ref (14)", "", "", "unknown instruction", 0x00, 0x14, 0x00, 0x0b);
	INVALID("row 1: 1d", "", "", "unknown instruction", 0x00, 0x1d, 0x0b);
	INVALID("row 1: 27", "", "", "unknown instruction", 0x00, 0x27, 0x0b);
	INVALID("row 1: c5", "", "", "unknown instruction", 0x00, 0xc5, 0x0b);
	INVALID("row 1: d3", "", "", "unknown instruction", 0x00, 0xd3, 0x0b);
	INVALID("row 1: fc 12", "", "", "unknown instruction", 0x00, 0xfc, 0x12, 0x0b);
	INVALID("row 1: fc with a large number", "", "", "unknown instruction", 0x00, 0xfc, 0x88, 0x80, 0x04, 0x0b);
	INVALID("row 1: SIMD (fd)", "", "", "unknown instruction", 0x00, 0xfd, 0x00, 0x0b);
	INVALID("row 1: atomics (fe)", "", "", "unknown instruction", 0x00, 0xfe, 0x00, 0x0b);
}

/* The types the instructions take. */
static void
check_values(void)
{
	static struct image image;
	static const uint8_t example[] = {0x00, 0x20, 0x00, 0x45, 0x0b};
	static const uint8_t wrong[] = {0x00, 0x20, 0x00, 0x50, 0x0b};
	struct wasm_error error;
	int status;

	/* The example of the rule: i32.eqz of an i32 parameter, and i64.eqz of it. */
	build_case(&image, "i", "i", example, sizeof(example), 0U);
	expect_module("row 2: i32.eqz of an i32", &image, 1, NULL);
	build_case(&image, "i", "i", wrong, sizeof(wrong), 0U);
	memset(&error, 0, sizeof(error));
	status = read_and_check(&image, &error);
	printf("  i64.eqz: \"%s\" @%u (body at %u)\n", error.text, (unsigned)error.offset, (unsigned)image.body_at);
	check("row 2: i64.eqz of an i32: the message and the place", status == EINVAL &&
	      strcmp(error.text, "Compiling function #0 failed: i64.eqz[0] expected type i64, found local.get of type i32") == 0 &&
	      error.offset == image.body_at + 3U);

	VALID("row 2: i32.add", "ii", "i", 0x00, 0x20, 0x00, 0x20, 0x01, 0x6a, 0x0b);
	INVALID("row 2: i32.add of an i64", "", "i", "i32.add[1] expected type i32, found i64.const of type i64",
		0x00, 0x41, 0x01, 0x42, 0x01, 0x6a, 0x0b);
	INVALID("row 2: i32.add of one value", "", "i", "i32.add[0] expected type i32, found nothing",
		0x00, 0x41, 0x01, 0x6a, 0x0b);
	INVALID("row 2: a value left over", "", "", "end", 0x00, 0x41, 0x00, 0x0b);
	VALID("row 2: reinterpret", "f", "i", 0x00, 0x20, 0x00, 0xbc, 0x0b);
	VALID("row 2: saturating conversion", "F", "I", 0x00, 0x20, 0x00, 0xfc, 0x06, 0x0b);
	VALID("row 2: sign extension", "i", "i", 0x00, 0x20, 0x00, 0xc0, 0x0b);
	INVALID("row 2: f64.add of an f32", "", "F", "f64.add[0]",
		0x00, 0x43, 0, 0, 0, 0, 0x44, 0, 0, 0, 0, 0, 0, 0, 0, 0xa0, 0x0b);
}

/* block and loop, with each form of block type. */
static void
check_blocks(void)
{
	VALID("row 3: a block that gives an i32", "", "i", 0x00, 0x02, 0x7f, 0x41, 0x00, 0x0b, 0x0b);
	VALID("row 3: an empty block", "", "", 0x00, 0x02, 0x40, 0x0b, 0x0b);
	VALID("row 3: a block of type 2", "", "", 0x00, 0x41, 0x07, 0x02, 0x02, 0x41, 0x01, 0x0b, 0x1a, 0x1a, 0x0b);
	VALID("row 3: a loop of type 2", "", "", 0x00, 0x41, 0x07, 0x03, 0x02, 0x41, 0x01, 0x0b, 0x1a, 0x1a, 0x0b);
	INVALID("row 3: a block of an unknown type", "", "", "unknown type", 0x00, 0x02, 0x05, 0x0b, 0x0b);
	INVALID("row 3: a v128 block", "", "", "", 0x00, 0x02, 0x7b, 0x0b, 0x0b);
	INVALID("row 3: a block without its parameter", "", "", "found nothing",
		0x00, 0x02, 0x02, 0x41, 0x01, 0x0b, 0x1a, 0x1a, 0x0b);
}

/* if, else and end. */
static void
check_if(void)
{
	VALID("row 4: if and else", "", "", 0x00, 0x41, 0x00, 0x04, 0x40, 0x05, 0x0b, 0x0b);
	VALID("row 4: if that gives an i32", "", "i", 0x00, 0x41, 0x00, 0x04, 0x7f, 0x41, 0x01, 0x05, 0x41, 0x02, 0x0b, 0x0b);
	VALID("row 4: if without else, same types", "", "", 0x00, 0x41, 0x07, 0x41, 0x00, 0x04, 0x04, 0x0b, 0x1a, 0x0b);
	INVALID("row 4: if without else with a result", "", "i", "else", 0x00, 0x41, 0x00, 0x04, 0x7f, 0x41, 0x01, 0x0b, 0x0b);
	INVALID("row 4: if without else, types differ", "", "", "else",
		0x00, 0x41, 0x07, 0x41, 0x07, 0x41, 0x00, 0x04, 0x03, 0x1a, 0x0b, 0x1a, 0x0b);
	INVALID("row 4: a value left in then", "", "", "end", 0x00, 0x41, 0x00, 0x04, 0x40, 0x41, 0x01, 0x0b, 0x0b);
	INVALID("row 4: an i64 condition", "", "", "if[0]", 0x00, 0x42, 0x00, 0x04, 0x40, 0x0b, 0x0b);
	INVALID("row 4: else without if", "", "", "else", 0x00, 0x05, 0x0b);
	INVALID("row 4: else in a block", "", "", "else", 0x00, 0x02, 0x40, 0x05, 0x0b, 0x0b);
	INVALID("row 4: a value left in a block", "", "", "end", 0x00, 0x02, 0x40, 0x41, 0x00, 0x0b, 0x0b);
}

/* After a branch or unreachable the stack takes any type, but what is there keeps its type. */
static void
check_unreachable(void)
{
	VALID("row 5: unreachable gives anything", "", "i", 0x00, 0x00, 0x0b);
	VALID("row 5: i32.add after unreachable", "", "i", 0x00, 0x00, 0x6a, 0x0b);
	INVALID("row 5: an i64 left for an i32", "", "i", "expected type i32, found i64.const of type i64",
		0x00, 0x00, 0x42, 0x01, 0x0b);
	VALID("row 5: after return", "", "i", 0x00, 0x41, 0x00, 0x0f, 0x6a, 0x0b);
	VALID("row 5: after br", "", "", 0x00, 0x0c, 0x00, 0x6a, 0x1a, 0x0b);
	VALID("row 5: select of anything", "", "", 0x00, 0x00, 0x1b, 0x1a, 0x0b);
	VALID("row 5: select gives anything", "", "i", 0x00, 0x00, 0x1b, 0x0b);
	INVALID("row 5: select of references after unreachable", "", "", "select",
		0x00, 0x00, 0xd0, 0x70, 0xd0, 0x70, 0x41, 0x00, 0x1b, 0x1a, 0x0b);
}

/* br, br_if, br_table and return. */
static void
check_branches(void)
{
	INVALID("row 6: br past the labels", "", "", "label", 0x00, 0x0c, 0x01, 0x0b);
	VALID("row 6: br to a loop takes its parameters", "", "",
	      0x00, 0x41, 0x00, 0x03, 0x02, 0x0c, 0x00, 0x0b, 0x1a, 0x1a, 0x0b);
	INVALID("row 6: br to a block takes its results", "", "i", "found nothing", 0x00, 0x02, 0x7f, 0x0c, 0x00, 0x0b, 0x0b);
	VALID("row 6: br_if keeps the values", "", "i", 0x00, 0x02, 0x7f, 0x41, 0x05, 0x41, 0x00, 0x0d, 0x00, 0x0b, 0x0b);
	INVALID("row 6: br_if with an i64 condition", "", "", "br_if", 0x00, 0x42, 0x00, 0x0d, 0x00, 0x0b);
	INVALID("row 6: br_table arities differ", "", "", "arity",
		0x00, 0x02, 0x7f, 0x02, 0x40, 0x41, 0x00, 0x0e, 0x01, 0x00, 0x01, 0x0b, 0x41, 0x00, 0x0b, 0x1a, 0x0b);
	INVALID("row 6: br_table types differ", "", "", "br_table",
		0x00, 0x02, 0x7f, 0x02, 0x7e, 0x42, 0x00, 0x41, 0x00, 0x0e, 0x01, 0x00, 0x01, 0x0b, 0x1a, 0x41, 0x00, 0x0b, 0x1a,
		0x0b);
	VALID("row 6: br_table", "", "", 0x00, 0x02, 0x40, 0x02, 0x40, 0x41, 0x00, 0x0e, 0x02, 0x00, 0x01, 0x00, 0x0b, 0x0b, 0x0b);
	INVALID("row 6: br_table past the labels", "", "", "label", 0x00, 0x41, 0x00, 0x0e, 0x01, 0x01, 0x00, 0x0b);
	INVALID("row 6: br_table default past the labels", "", "", "label", 0x00, 0x41, 0x00, 0x0e, 0x00, 0x01, 0x0b);
	VALID("row 6: br_table after unreachable", "", "",
	      0x00, 0x02, 0x7f, 0x02, 0x7d, 0x00, 0x0e, 0x01, 0x00, 0x01, 0x0b, 0x1a, 0x41, 0x00, 0x0b, 0x1a, 0x0b);
	INVALID("row 6: return without the result", "", "i", "return", 0x00, 0x0f, 0x0b);
}

/* call and call_indirect. */
static void
check_calls(void)
{
	VALID("row 7: call", "", "", 0x00, 0x10, 0x01, 0x0b);
	INVALID("row 7: call of an unknown function", "", "", "unknown function", 0x00, 0x10, 0x02, 0x0b);
	INVALID("row 7: an argument of the wrong type", "i", "", "call", 0x00, 0x42, 0x00, 0x10, 0x00, 0x0b);
	VALID("row 7: call_indirect", "", "", 0x00, 0x41, 0x00, 0x11, 0x01, 0x00, 0x0b);
	INVALID("row 7: call_indirect through externref", "", "", "funcref", 0x00, 0x41, 0x00, 0x11, 0x01, 0x01, 0x0b);
	INVALID("row 7: call_indirect of an unknown type", "", "", "unknown type", 0x00, 0x41, 0x00, 0x11, 0x09, 0x00, 0x0b);
	INVALID("row 7: call_indirect through an unknown table", "", "", "unknown table",
		0x00, 0x41, 0x00, 0x11, 0x01, 0x05, 0x0b);
}

/* drop and select. */
static void
check_select(void)
{
	VALID("row 8: drop", "", "", 0x00, 0x41, 0x00, 0x1a, 0x0b);
	INVALID("row 8: drop of nothing", "", "", "found nothing", 0x00, 0x1a, 0x0b);
	VALID("row 8: select", "", "", 0x00, 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1b, 0x1a, 0x0b);
	INVALID("row 8: select of two types", "", "", "select", 0x00, 0x41, 0x01, 0x42, 0x02, 0x41, 0x00, 0x1b, 0x1a, 0x0b);
	INVALID("row 8: select of references", "", "", "select",
		0x00, 0xd0, 0x70, 0xd0, 0x70, 0x41, 0x00, 0x1b, 0x1a, 0x0b);
	VALID("row 8: typed select of externref", "", "",
	      0x00, 0xd0, 0x6f, 0xd0, 0x6f, 0x41, 0x00, 0x1c, 0x01, 0x6f, 0x1a, 0x0b);
	INVALID("row 8: typed select of two types", "", "", "arity",
		0x00, 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1c, 0x02, 0x7f, 0x7f, 0x1a, 0x0b);
	INVALID("row 8: typed select of no type", "", "", "arity",
		0x00, 0x41, 0x01, 0x41, 0x02, 0x41, 0x00, 0x1c, 0x00, 0x1a, 0x0b);
}

/* local and global instructions. */
static void
check_variables(void)
{
	INVALID("row 9: an unknown local", "", "", "unknown local", 0x00, 0x20, 0x00, 0x1a, 0x0b);
	VALID("row 9: a local", "", "", 0x01, 0x01, 0x7e, 0x20, 0x00, 0x1a, 0x0b);
	VALID("row 9: local.set and local.tee", "", "",
	      0x01, 0x01, 0x7f, 0x41, 0x00, 0x21, 0x00, 0x20, 0x00, 0x22, 0x00, 0x1a, 0x0b);
	INVALID("row 9: local.set of the wrong type", "", "", "local.set", 0x01, 0x01, 0x7f, 0x42, 0x00, 0x21, 0x00, 0x0b);
	VALID("row 9: global.get", "", "", 0x00, 0x23, 0x00, 0x1a, 0x0b);
	INVALID("row 9: an unknown global", "", "", "unknown global", 0x00, 0x23, 0x02, 0x1a, 0x0b);
	INVALID("row 9: global.set of a constant", "", "", "immutable", 0x00, 0x41, 0x00, 0x24, 0x00, 0x0b);
	VALID("row 9: global.set", "", "", 0x00, 0x42, 0x00, 0x24, 0x01, 0x0b);
	INVALID("row 9: global.set of the wrong type", "", "", "global.set", 0x00, 0x41, 0x00, 0x24, 0x01, 0x0b);
}

/* The memory instructions, their alignment and the memory they need. */
static void
check_memory(void)
{
	VALID("row 10: i32.load", "", "", 0x00, 0x41, 0x00, 0x28, 0x02, 0x00, 0x1a, 0x0b);
	INVALID("row 10: alignment past the width", "", "", "alignment", 0x00, 0x41, 0x00, 0x28, 0x03, 0x00, 0x1a, 0x0b);
	INVALID("row 10: alignment 1 of a byte", "", "", "alignment", 0x00, 0x41, 0x00, 0x2d, 0x01, 0x00, 0x1a, 0x0b);
	INVALID("row 10: alignment with a memory number", "", "", "alignment", 0x00, 0x41, 0x00, 0x28, 0x42, 0x00, 0x1a, 0x0b);
	VALID("row 10: i64.load at 8", "", "", 0x00, 0x41, 0x00, 0x29, 0x03, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x1a, 0x0b);
	INVALID("row 10: an offset past u32", "", "", "too large",
		0x00, 0x41, 0x00, 0x28, 0x02, 0xff, 0xff, 0xff, 0xff, 0x1f, 0x1a, 0x0b);
	VALID("row 10: i64.store", "", "", 0x00, 0x41, 0x00, 0x42, 0x00, 0x37, 0x03, 0x00, 0x0b);
	VALID("row 10: memory.size and memory.grow", "", "",
	      0x00, 0x3f, 0x00, 0x1a, 0x41, 0x01, 0x40, 0x00, 0x1a, 0x0b);
	INVALID("row 10: memory.size of memory 1", "", "", "memory", 0x00, 0x3f, 0x01, 0x1a, 0x0b);
	VALID("row 10: memory.copy and memory.fill", "", "",
	      0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0a, 0x00, 0x00,
	      0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0b, 0x00, 0x0b);
	WITHOUT("row 10: a load without a memory", LEAVE_MEMORY, "unknown memory",
		0x00, 0x41, 0x00, 0x28, 0x02, 0x00, 0x1a, 0x0b);
	WITHOUT("row 10: memory.size without a memory", LEAVE_MEMORY, "unknown memory", 0x00, 0x3f, 0x00, 0x1a, 0x0b);
	WITHOUT("row 10: memory.copy without a memory", LEAVE_MEMORY, "unknown memory",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0a, 0x00, 0x00, 0x0b);
}

/* memory.init and data.drop, which need the data count. */
static void
check_data_instructions(void)
{
	VALID("row 11: memory.init", "", "", 0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x08, 0x00, 0x00, 0x0b);
	INVALID("row 11: memory.init of an unknown segment", "", "", "unknown data",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x08, 0x01, 0x00, 0x0b);
	VALID("row 11: data.drop", "", "", 0x00, 0xfc, 0x09, 0x00, 0x0b);
	INVALID("row 11: data.drop of an unknown segment", "", "", "unknown data", 0x00, 0xfc, 0x09, 0x05, 0x0b);
	WITHOUT("row 11: memory.init without a data count", LEAVE_DATA_COUNT, "data count",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x08, 0x00, 0x00, 0x0b);
	WITHOUT("row 11: data.drop without a data count", LEAVE_DATA_COUNT, "data count", 0x00, 0xfc, 0x09, 0x00, 0x0b);
}

/* The table instructions and elem.drop. */
static void
check_tables(void)
{
	VALID("row 12: table.get", "", "", 0x00, 0x41, 0x00, 0x25, 0x00, 0x1a, 0x0b);
	INVALID("row 12: table.get of an unknown table", "", "", "unknown table", 0x00, 0x41, 0x00, 0x25, 0x02, 0x1a, 0x0b);
	VALID("row 12: table.set", "", "", 0x00, 0x41, 0x00, 0xd0, 0x70, 0x26, 0x00, 0x0b);
	INVALID("row 12: table.set of the wrong type", "", "", "table.set", 0x00, 0x41, 0x00, 0xd0, 0x6f, 0x26, 0x00, 0x0b);
	VALID("row 12: table.size, table.grow and table.fill", "", "",
	      0x00, 0xfc, 0x10, 0x01, 0x1a, 0xd0, 0x6f, 0x41, 0x00, 0xfc, 0x0f, 0x01, 0x1a,
	      0x41, 0x00, 0xd0, 0x70, 0x41, 0x00, 0xfc, 0x11, 0x00, 0x0b);
	INVALID("row 12: table.grow of the wrong type", "", "", "table.grow",
		0x00, 0xd0, 0x6f, 0x41, 0x00, 0xfc, 0x0f, 0x00, 0x1a, 0x0b);
	VALID("row 12: table.copy", "", "", 0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0e, 0x00, 0x00, 0x0b);
	INVALID("row 12: table.copy between types", "", "", "type",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0e, 0x00, 0x01, 0x0b);
	VALID("row 12: table.init and elem.drop", "", "",
	      0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0c, 0x00, 0x00, 0xfc, 0x0d, 0x00, 0x0b);
	INVALID("row 12: table.init of the wrong type", "", "", "type",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0c, 0x01, 0x00, 0x0b);
	INVALID("row 12: table.init of an unknown segment", "", "", "unknown element",
		0x00, 0x41, 0x00, 0x41, 0x00, 0x41, 0x00, 0xfc, 0x0c, 0x05, 0x00, 0x0b);
	INVALID("row 12: elem.drop of an unknown segment", "", "", "unknown element", 0x00, 0xfc, 0x0d, 0x09, 0x0b);
}

/* ref.null, ref.is_null and ref.func. */
static void
check_references(void)
{
	static struct image image;

	VALID("row 13: ref.func of an exported function", "", "", 0x00, 0xd2, 0x00, 0x1a, 0x0b);
	INVALID("row 13: ref.func of a function nothing names", "", "", "undeclared", 0x00, 0xd2, 0x01, 0x1a, 0x0b);
	INVALID("row 13: ref.func of an unknown function", "", "", "unknown function", 0x00, 0xd2, 0x05, 0x1a, 0x0b);
	VALID("row 13: ref.is_null", "", "", 0x00, 0xd0, 0x70, 0xd1, 0x1a, 0x0b);
	INVALID("row 13: ref.is_null of a number", "", "", "reference", 0x00, 0x41, 0x00, 0xd1, 0x1a, 0x0b);
	INVALID("row 13: ref.null of a number", "", "", "", 0x00, 0xd0, 0x7f, 0x1a, 0x0b);

	/* Declared by an element segment only, and by a global's first value only. */
	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x02, 0x00, 0x00);
	ADD_SECTION(&image, 9U, 0x01, 0x03, 0x00, 0x01, 0x01);
	ADD_SECTION(&image, 10U, 0x02, 0x05, 0x00, 0xd2, 0x01, 0x1a, 0x0b, 0x02, 0x00, 0x0b);
	expect_module("row 13: declared by a declared element segment", &image, 1, NULL);
	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x02, 0x00, 0x00);
	ADD_SECTION(&image, 6U, 0x01, 0x70, 0x00, 0xd2, 0x01, 0x0b);
	ADD_SECTION(&image, 10U, 0x02, 0x05, 0x00, 0xd2, 0x01, 0x1a, 0x0b, 0x02, 0x00, 0x0b);
	expect_module("row 13: declared by a global", &image, 1, NULL);
	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x02, 0x00, 0x00);
	ADD_SECTION(&image, 8U, 0x01);
	ADD_SECTION(&image, 10U, 0x02, 0x05, 0x00, 0xd2, 0x01, 0x1a, 0x0b, 0x02, 0x00, 0x0b);
	expect_module("row 13: the start function declares nothing", &image, 0, "undeclared");
}

/* The declarations of locals. */
static void
check_locals(void)
{
	VALID("row 14: 50000 locals", "", "", 0x01, 0xd0, 0x86, 0x03, 0x7f, 0x0b);
	INVALID("row 14: 50001 locals", "", "", "locals", 0x01, 0xd1, 0x86, 0x03, 0x7f, 0x0b);
	INVALID("row 14: the parameters count", "i", "", "locals", 0x01, 0xd0, 0x86, 0x03, 0x7f, 0x0b);
	INVALID("row 14: two groups that overflow", "", "", "locals",
		0x02, 0xff, 0xff, 0xff, 0xff, 0x0f, 0x7f, 0x02, 0x7f, 0x0b);
	INVALID("row 14: a local of an unknown type", "", "", "type", 0x01, 0x01, 0x40, 0x0b);
}

/* A body ends exactly with its last end. */
static void
check_ends(void)
{
	INVALID("row 15: bytes after the end", "", "", "after", 0x00, 0x0b, 0x0b);
	INVALID("row 15: no end", "", "", "end", 0x00, 0x41, 0x00, 0x1a);
	INVALID("row 15: one end missing", "", "", "end", 0x00, 0x02, 0x40, 0x0b);
	INVALID("row 15: an empty body", "", "", "", 0x00);
}

/* The constant expressions of globals and segments. */
static void
check_constants(void)
{
	static struct image image;

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7e, 0x00, 0x41, 0x00, 0x0b);
	expect_module("row 16: an i64 global given an i32", &image, 0, "expected type i64");

	image_begin(&image);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x00, 0x03, 0x7f, 0x00);
	ADD_SECTION(&image, 6U, 0x02, 0x7f, 0x00, 0x23, 0x00, 0x0b, 0x7f, 0x00, 0x23, 0x01, 0x41, 0x01, 0x6a, 0x0b);
	expect_module("row 16: global.get of an imported and of an earlier global", &image, 1, NULL);

	image_begin(&image);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x00, 0x03, 0x7f, 0x01);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x23, 0x00, 0x0b);
	expect_module("row 16: global.get of a mutable global", &image, 0, "constant");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x23, 0x00, 0x0b);
	expect_module("row 16: global.get of itself", &image, 0, "unknown global");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x02, 0x7f, 0x00, 0x23, 0x01, 0x0b, 0x7f, 0x00, 0x41, 0x00, 0x0b);
	expect_module("row 16: global.get of a later global", &image, 0, "unknown global");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x02, 0x7f, 0x01, 0x41, 0x00, 0x0b, 0x7f, 0x00, 0x23, 0x00, 0x0b);
	expect_module("row 16: global.get of an earlier mutable global", &image, 0, "constant");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x41, 0x01, 0x41, 0x02, 0x6a, 0x41, 0x03, 0x6c, 0x0b);
	expect_module("row 16: extended constant arithmetic", &image, 1, NULL);

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x41, 0x01, 0x42, 0x02, 0x6a, 0x0b);
	expect_module("row 16: i32.add of an i64", &image, 0, "i32.add");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x41, 0x01, 0x41, 0x02, 0x0b);
	expect_module("row 16: two values", &image, 0, "end");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x0b);
	expect_module("row 16: no value", &image, 0, "found nothing");

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x01, 0x70, 0x00, 0xd2, 0x00, 0x0b);
	expect_module("row 16: ref.func of an unknown function", &image, 0, "unknown function");

	image_begin(&image);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(&image, 11U, 0x01, 0x00, 0x42, 0x00, 0x0b, 0x00);
	expect_module("row 16: an i64 data offset", &image, 0, "expected type i32");

	image_begin(&image);
	ADD_SECTION(&image, 4U, 0x01, 0x70, 0x00, 0x01);
	ADD_SECTION(&image, 9U, 0x01, 0x00, 0x42, 0x00, 0x0b, 0x00);
	expect_module("row 16: an i64 element offset", &image, 0, "expected type i32");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x01, 0x00);
	ADD_SECTION(&image, 9U, 0x01, 0x05, 0x6f, 0x01, 0xd2, 0x00, 0x0b);
	ADD_SECTION(&image, 10U, 0x01, 0x02, 0x00, 0x0b);
	expect_module("row 16: an externref item that is a function", &image, 0, "expected type externref");

	image_begin(&image);
	ADD_SECTION(&image, 9U, 0x01, 0x05, 0x70, 0x01, 0xd0, 0x6f, 0x0b);
	expect_module("row 16: a funcref item that is externref", &image, 0, "expected type funcref");

	image_begin(&image);
	ADD_SECTION(&image, 9U, 0x01, 0x01, 0x00, 0x01, 0x00);
	expect_module("row 16: an unknown function item", &image, 0, "unknown function");
}

/* Active segments need a table or a memory of their type. */
static void
check_segments(void)
{
	static struct image image;

	image_begin(&image);
	ADD_SECTION(&image, 9U, 0x01, 0x00, 0x41, 0x00, 0x0b, 0x00);
	expect_module("row 17: an active element segment without a table", &image, 0, "unknown table");

	image_begin(&image);
	ADD_SECTION(&image, 4U, 0x01, 0x70, 0x00, 0x01);
	ADD_SECTION(&image, 9U, 0x01, 0x02, 0x01, 0x41, 0x00, 0x0b, 0x00, 0x00);
	expect_module("row 17: an element segment into table 1 of 1", &image, 0, "unknown table");

	image_begin(&image);
	ADD_SECTION(&image, 11U, 0x01, 0x00, 0x41, 0x00, 0x0b, 0x00);
	expect_module("row 17: active data without a memory", &image, 0, "unknown memory");

	image_begin(&image);
	ADD_SECTION(&image, 4U, 0x01, 0x70, 0x00, 0x01);
	ADD_SECTION(&image, 9U, 0x01, 0x06, 0x00, 0x41, 0x00, 0x0b, 0x6f, 0x00);
	expect_module("row 17: externref into a funcref table", &image, 0, "type");

	image_begin(&image);
	ADD_SECTION(&image, 4U, 0x01, 0x6f, 0x00, 0x01);
	ADD_SECTION(&image, 9U, 0x01, 0x00, 0x41, 0x00, 0x0b, 0x00);
	expect_module("row 17: functions into an externref table", &image, 0, "type");
}

/* Every byte of each good module changed: the answer is 0 or EINVAL. */
static void
check_damaged(void)
{
	static struct image damaged;
	struct wasm_error error;
	const struct image *image;
	unsigned long reads;
	size_t at;
	int which;
	int bit;
	int variant;
	int status;
	int bad;
	uint8_t value;

	reads = 0UL;
	bad = 0;
	for (which = 0; which < kept_count; which++) {
		image = kept[which];
		for (at = 8U; at < image->size; at++) {
			for (variant = 0; variant < 11; variant++) {
				memcpy(&damaged, image, sizeof(damaged));
				value = image->data[at];
				if (variant == 0) {
					value = 0x00;
				} else if (variant == 1) {
					value = 0xff;
				} else if (variant == 2) {
					value = (uint8_t)(value + 1U);
				} else {
					bit = variant - 3;
					value = (uint8_t)(value ^ (1U << bit));
				}

				damaged.data[at] = value;
				memset(&error, 0, sizeof(error));
				status = read_and_check(&damaged, &error);
				reads++;
				if (status != 0 && (status != EINVAL || error.text[0] == '\0' || error.offset > damaged.size))
					bad++;
			}
		}
	}

	printf("damaged modules checked: %lu from %d good ones\n", reads, kept_count);
	check("damaged modules", bad == 0 && reads > 0UL);
}

/* The test's allocator: fails the allocation the countdown reaches. */
void *
wasm_test_malloc(
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return malloc(size);
}

/* The test's calloc, as wasm_test_malloc. */
void *
wasm_test_calloc(
	size_t count,
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return calloc(count, size);
}

/* The test's realloc, as wasm_test_malloc. */
void *
wasm_test_realloc(
	void *pointer,
	size_t size)
{
	if (allocation_countdown > 0 && --allocation_countdown == 0)
		return NULL;

	return realloc(pointer, size);
}

/* Each allocation of a check fails in turn: ENOMEM, and nothing is kept (the leak check sees it). */
static void
check_memory_failure(void)
{
	static struct image image;
	static uint8_t body[256];
	struct wasm_error error;
	struct wasm_module *module;
	size_t at;
	int index;
	long which;
	int status;
	int good;

	/* A body with enough values and blocks to make both stacks grow. */
	at = 0U;
	body[at++] = 0x01;
	body[at++] = 0x02;
	body[at++] = 0x7f;
	for (index = 0; index < 40; index++) {
		body[at++] = 0x02;
		body[at++] = 0x40;
	}

	for (index = 0; index < 40; index++) {
		body[at++] = 0x41;
		body[at++] = 0x00;
	}

	for (index = 0; index < 40; index++)
		body[at++] = 0x1a;
	for (index = 0; index < 41; index++)
		body[at++] = 0x0b;
	build_case(&image, "ii", "", body, at, 0U);
	module = NULL;
	status = wasm_module_read(image.data, image.size, &module, &error);
	if (status != 0) {
		check("row 18: the module for the failures is read", 0);
		return;
	}

	good = 1;
	for (which = 1; which < 1000; which++) {
		allocation_countdown = which;
		status = wasm_module_check(module, &error);
		allocation_countdown = 0;
		if (status == 0)
			break;

		if (status != ENOMEM)
			good = 0;
	}

	wasm_module_free(module);
	printf("allocations of the check: %ld\n", which - 1);
	check("row 18: ENOMEM at every allocation", good != 0 && which > 1 && which < 1000);
}

/* The value of a hexadecimal digit. */
static int
digit(
	char letter)
{
	if (letter >= '0' && letter <= '9')
		return letter - '0';

	return letter - 'a' + 10;
}

/*
 * The proposals past what is validated here that the specification's valid
 * modules use, by the message that refuses them.
 */
static const struct {
	const char *text;
	const char *reason;
} newer[] = {
	{"unknown value type 0x6e", "garbage collection (anyref)"},
	{"unknown value type 0x63", "typed function references"},
	{"unknown value type 0x64", "typed function references"},
	{"expected a reference type, found 0x63", "typed function references"},
	{"a table with an initializer", "typed function references"},
	{"expected a function type (0x60), found 0x4e", "garbage collection (rec)"},
	{"expected a function type (0x60), found 0x5e", "garbage collection (array)"},
	{"expected a function type (0x60), found 0x5f", "garbage collection (struct)"},
	{"unknown import kind 0x04", "exception handling"},
	{"unknown section code 13", "exception handling"},
	{"unknown instruction 0x14", "typed function references (call_ref)"},
	{"unknown instruction 0x15", "typed function references (return_call_ref)"},
	{"at most one memory", "multiple memories"},
	{"is larger than implementation limit", "the implementation's limit on a table's size"}
};

/* Prints the line "expectation name hex" of each module of WASM_SPEC_CASES that is judged otherwise. */
static void
check_specification(void)
{
	static char line[4U * 1024U * 1024U];
	static uint8_t bytes[2U * 1024U * 1024U];
	const char *path;
	FILE *file;
	struct wasm_module *module;
	struct wasm_error error;
	char *expectation;
	char *name;
	char *hex;
	size_t size;
	size_t index;
	unsigned long valid;
	unsigned long refused_valid;
	unsigned long bad;
	unsigned long taken_bad;
	unsigned long by_reason[sizeof(newer) / sizeof(newer[0])];
	unsigned long unexplained;
	size_t reason;
	int status;

	path = getenv("WASM_SPEC_CASES");
	if (path == NULL) {
		printf("SKIP spec\n");
		return;
	}

	file = fopen(path, "r");
	if (file == NULL) {
		check("WASM_SPEC_CASES can be opened", 0);
		return;
	}

	valid = 0UL;
	refused_valid = 0UL;
	bad = 0UL;
	taken_bad = 0UL;
	unexplained = 0UL;
	memset(by_reason, 0, sizeof(by_reason));
	while (fgets(line, sizeof(line), file) != NULL) {
		expectation = strtok(line, " \n");
		name = strtok(NULL, " \n");
		hex = strtok(NULL, " \n");
		if (expectation == NULL || name == NULL)
			continue;

		size = 0U;
		if (hex != NULL) {
			size = strlen(hex) / 2U;
			for (index = 0U; index < size; index++)
				bytes[index] = (uint8_t)(digit(hex[index * 2U]) * 16 + digit(hex[index * 2U + 1U]));
		}

		module = NULL;
		memset(&error, 0, sizeof(error));
		status = wasm_module_read(bytes, size, &module, &error);
		if (status == 0) {
			status = wasm_module_check(module, &error);
			wasm_module_free(module);
		}

		if (strcmp(expectation, "valid") == 0) {
			valid++;
			if (status != 0) {
				refused_valid++;
				for (reason = 0U; reason < sizeof(newer) / sizeof(newer[0]); reason++) {
					if (strstr(error.text, newer[reason].text) != NULL)
						break;
				}

				if (reason < sizeof(newer) / sizeof(newer[0])) {
					by_reason[reason]++;
				} else {
					unexplained++;
					printf("SPEC refused-valid %s %s @%u\n", name, error.text, (unsigned)error.offset);
				}
			}
		} else {
			bad++;
			if (status == 0) {
				taken_bad++;
				printf("SPEC accepted-%s %s\n", expectation, name);
			}
		}
	}

	fclose(file);
	for (reason = 0U; reason < sizeof(newer) / sizeof(newer[0]); reason++) {
		if (by_reason[reason] != 0UL)
			printf("spec refused %lu: \"%s\": %s\n", by_reason[reason], newer[reason].text, newer[reason].reason);
	}

	printf("spec: %lu modules expected valid, %lu of them refused; %lu expected bad, %lu of them accepted\n",
	       valid, refused_valid, bad, taken_bad);
	check("every refused valid module has a reason", unexplained == 0UL && valid > 0UL);
	check("no bad module is accepted", taken_bad == 0UL && bad > 0UL);
}
