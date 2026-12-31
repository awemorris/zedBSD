/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Checks the module reader (libbrowser/wasm/module.c and reader.c) linked
 * alone: each rule of the sections with a module that keeps it and one that
 * breaks it, the integer encodings, every byte of a full module changed and
 * the module cut at every length, the failure of each allocation, and, when
 * WASM_MODULES names a directory, the .wasm files in it.
 *
 * Every byte sequence below is written by hand from the module format, not
 * taken from a run of the reader.
 */

#include "wasm/module.h"
#include "wasm/reader.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A module being written for a check. */
struct image {
	uint8_t data[65536];
	size_t size;
};

/* The checks that failed, and the allocation that is to fail next (0 for none). */
static int failures;
static long allocation_countdown;

static void check(const char *label, int condition);
static void image_begin(struct image *image);
static void image_section(struct image *image, unsigned id, const uint8_t *content, size_t size);
static void expect_ok(const char *label, const struct image *image, struct wasm_module **module);
static void expect_bad(const char *label, const struct image *image, long offset, const char *text);
static void expect_section_ok(const char *label, unsigned id, const uint8_t *content, size_t size);
static void expect_section_bad(const char *label, unsigned id, const uint8_t *content, size_t size, const char *text);
static void check_header(void);
static void check_order(void);
static void check_section_size(void);
static void check_integers(void);
static void check_types(void);
static void check_imports(void);
static void check_limits(void);
static void check_globals(void);
static void check_exports(void);
static void check_tags(void);
static void check_start(void);
static void check_elements(void);
static void check_data(void);
static void check_code_count(void);
static void check_custom(void);
static void check_counts(void);
static void full_module(struct image *image);
static void check_full(void);
static void read_one(const uint8_t *bytes, size_t size, const char *label);
static void check_damaged(void);
static void check_memory_failure(void);
static void check_directory(void);

void *wasm_test_malloc(size_t size);
void *wasm_test_calloc(size_t count, size_t size);
void *wasm_test_realloc(void *pointer, size_t size);

#define SECTION_OK(label, id, ...) \
	do { \
		static const uint8_t content[] = {__VA_ARGS__}; \
		expect_section_ok(label, id, content, sizeof(content)); \
	} while (0)

#define SECTION_BAD(label, id, text, ...) \
	do { \
		static const uint8_t content[] = {__VA_ARGS__}; \
		expect_section_bad(label, id, content, sizeof(content), text); \
	} while (0)

#define ADD_SECTION(image, id, ...) \
	do { \
		static const uint8_t content[] = {__VA_ARGS__}; \
		image_section(image, id, content, sizeof(content)); \
	} while (0)

int
main(void)
{
	/* Each rule in turn, then the damaged and the generated modules. */
	check_header();
	check_order();
	check_section_size();
	check_integers();
	check_types();
	check_imports();
	check_limits();
	check_globals();
	check_exports();
	check_tags();
	check_start();
	check_elements();
	check_data();
	check_code_count();
	check_custom();
	check_counts();
	check_full();
	check_damaged();
	check_memory_failure();
	check_directory();

	if (failures != 0) {
		printf("browser-wasm-module-host-test: FAIL (%d)\n", failures);
		return 1;
	}

	printf("browser-wasm-module-host-test: PASS\n");
	return 0;
}

/* Counts a check and prints the ones that fail. */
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
}

/* Appends one section with its number and its size. */
static void
image_section(
	struct image *image,
	unsigned id,
	const uint8_t *content,
	size_t size)
{
	size_t left;

	image->data[image->size++] = (uint8_t)id;
	left = size;
	while (left >= 0x80U) {
		image->data[image->size++] = (uint8_t)(left | 0x80U);
		left >>= 7;
	}

	image->data[image->size++] = (uint8_t)left;
	memcpy(image->data + image->size, content, size);
	image->size += size;
}

/* Reads a module that must be accepted; the caller frees it. */
static void
expect_ok(
	const char *label,
	const struct image *image,
	struct wasm_module **module)
{
	struct wasm_error error;
	struct wasm_module *result;
	int status;

	result = NULL;
	status = wasm_module_read(image->data, image->size, &result, &error);
	if (status != 0)
		printf("  %s: %s @%u\n", label, error.text, (unsigned)error.offset);
	check(label, status == 0 && result != NULL);
	if (module != NULL) {
		*module = result;
		return;
	}

	wasm_module_free(result);
}

/* Reads a module that must be refused, at offset (or -1 for any) with text in its message. */
static void
expect_bad(
	const char *label,
	const struct image *image,
	long offset,
	const char *text)
{
	struct wasm_error error;
	struct wasm_module *module;
	int status;
	int good;

	module = NULL;
	status = wasm_module_read(image->data, image->size, &module, &error);
	good = status == EINVAL && module == NULL && error.text[0] != '\0' && error.offset <= image->size;
	if (good && offset >= 0 && error.offset != (uint32_t)offset)
		good = 0;
	if (good && text != NULL && strstr(error.text, text) == NULL)
		good = 0;
	if (!good)
		printf("  %s: status %d, \"%s\" @%u\n", label, status, status == 0 ? "" : error.text, (unsigned)error.offset);
	check(label, good);
	wasm_module_free(module);
}

/* Reads a module of one section that must be accepted. */
static void
expect_section_ok(
	const char *label,
	unsigned id,
	const uint8_t *content,
	size_t size)
{
	static struct image image;

	image_begin(&image);
	image_section(&image, id, content, size);
	expect_ok(label, &image, NULL);
}

/* Reads a module of one section that must be refused. */
static void
expect_section_bad(
	const char *label,
	unsigned id,
	const uint8_t *content,
	size_t size,
	const char *text)
{
	static struct image image;

	image_begin(&image);
	image_section(&image, id, content, size);
	expect_bad(label, &image, -1, text);
}

/* The first eight bytes: the magic and version 1. */
static void
check_header(void)
{
	static struct image image;
	struct wasm_module *module;
	static const uint8_t version_two[] = {0x00, 0x61, 0x73, 0x6d, 0x02, 0x00, 0x00, 0x00};
	static const uint8_t wrong_magic[] = {0x00, 0x61, 0x73, 0x6e, 0x01, 0x00, 0x00, 0x00};
	size_t length;
	char label[64];

	image_begin(&image);
	module = NULL;
	expect_ok("row 1: the empty module", &image, &module);
	if (module != NULL) {
		check("row 1: the empty module has nothing", module->type_count == 0U && module->function_count == 0U &&
		      module->import_count == 0U && module->export_count == 0U && module->start == WASM_NONE &&
		      module->has_memory == 0U);
		wasm_module_free(module);
	}

	image.size = sizeof(version_two);
	memcpy(image.data, version_two, sizeof(version_two));
	expect_bad("row 1: version 2", &image, 4, "expected version 01 00 00 00, found 02 00 00 00");
	memcpy(image.data, wrong_magic, sizeof(wrong_magic));
	expect_bad("row 1: wrong magic", &image, 0, NULL);

	image_begin(&image);
	for (length = 0U; length < 8U; length++) {
		image.size = length;
		snprintf(label, sizeof(label), "row 1: only %u bytes", (unsigned)length);
		expect_bad(label, &image, -1, NULL);
	}
}

/* The order of the sections: each at most once, custom anywhere. */
static void
check_order(void)
{
	static struct image image;
	static const uint8_t none[] = {0x00};
	static const uint8_t custom[] = {0x01, 0x63, 0x09};

	/* Every section in order, with custom sections between them. */
	image_begin(&image);
	image_section(&image, 0U, custom, sizeof(custom));
	image_section(&image, 1U, none, sizeof(none));
	image_section(&image, 0U, custom, sizeof(custom));
	image_section(&image, 2U, none, sizeof(none));
	image_section(&image, 3U, none, sizeof(none));
	image_section(&image, 4U, none, sizeof(none));
	image_section(&image, 5U, none, sizeof(none));
	image_section(&image, 13U, none, sizeof(none));
	image_section(&image, 6U, none, sizeof(none));
	image_section(&image, 7U, none, sizeof(none));
	image_section(&image, 9U, none, sizeof(none));
	image_section(&image, 12U, none, sizeof(none));
	image_section(&image, 10U, none, sizeof(none));
	image_section(&image, 11U, none, sizeof(none));
	image_section(&image, 0U, custom, sizeof(custom));
	expect_ok("row 2: every section in order", &image, NULL);

	image_begin(&image);
	image_section(&image, 2U, none, sizeof(none));
	image_section(&image, 1U, none, sizeof(none));
	expect_bad("row 2: import before type", &image, -1, "order");

	image_begin(&image);
	image_section(&image, 1U, none, sizeof(none));
	image_section(&image, 1U, none, sizeof(none));
	expect_bad("row 2: type twice", &image, -1, "order");

	image_begin(&image);
	image_section(&image, 10U, none, sizeof(none));
	image_section(&image, 12U, none, sizeof(none));
	expect_bad("row 2: data count after code", &image, -1, "order");

	image_begin(&image);
	image_section(&image, 14U, none, sizeof(none));
	expect_bad("row 2: unknown section", &image, -1, "unknown section");

	image_begin(&image);
	image_section(&image, 6U, none, sizeof(none));
	image_section(&image, 13U, none, sizeof(none));
	expect_bad("row 2: tag after global", &image, -1, "order");

	image_begin(&image);
	image_section(&image, 13U, none, sizeof(none));
	image_section(&image, 5U, none, sizeof(none));
	expect_bad("row 2: tag before memory", &image, -1, "order");
}

/* A section uses exactly its declared size. */
static void
check_section_size(void)
{
	static struct image image;
	static const uint8_t extra[] = {0x00, 0x00};
	static const uint8_t short_type[] = {0x01, 0x60, 0x00};

	image_begin(&image);
	image_section(&image, 1U, extra, sizeof(extra));
	expect_bad("row 3: a byte left over", &image, -1, "size");

	image_begin(&image);
	image_section(&image, 1U, short_type, sizeof(short_type));
	expect_bad("row 3: the contents run past the size", &image, -1, NULL);

	image_begin(&image);
	image.data[image.size++] = 0x01;
	image.data[image.size++] = 0x05;
	image.data[image.size++] = 0x00;
	expect_bad("row 3: the size runs past the module", &image, -1, NULL);
}

/* The LEB128 numbers, read directly. */
static void
check_integers(void)
{
	static const struct {
		const char *label;
		int kind;			/* 32 u32, 1 s32, 2 s33, 3 s64 */
		uint8_t bytes[12];
		uint32_t size;
		int good;
		int64_t value;
	} cases[] = {
		{"u32 max", 32, {0xff, 0xff, 0xff, 0xff, 0x0f}, 5U, 1, 0xffffffffLL},
		{"u32 long zero", 32, {0x80, 0x00}, 2U, 1, 0},
		{"u32 too large", 32, {0xff, 0xff, 0xff, 0xff, 0x1f}, 5U, 0, 0},
		{"u32 six bytes", 32, {0x80, 0x80, 0x80, 0x80, 0x80, 0x00}, 6U, 0, 0},
		{"u32 cut", 32, {0x80}, 1U, 0, 0},
		{"s32 minus one", 1, {0x7f}, 1U, 1, -1},
		{"s32 max", 1, {0xff, 0xff, 0xff, 0xff, 0x07}, 5U, 1, 0x7fffffffLL},
		{"s32 min", 1, {0x80, 0x80, 0x80, 0x80, 0x78}, 5U, 1, -0x7fffffffLL - 1},
		{"s32 long minus one", 1, {0xff, 0xff, 0xff, 0xff, 0x7f}, 5U, 1, -1},
		{"s32 bad sign bits", 1, {0xff, 0xff, 0xff, 0xff, 0x4f}, 5U, 0, 0},
		{"s32 positive with sign", 1, {0x80, 0x80, 0x80, 0x80, 0x08}, 5U, 0, 0},
		{"s33 minus 64", 2, {0x40}, 1U, 1, -64},
		{"s33 large", 2, {0xff, 0xff, 0xff, 0xff, 0x0f}, 5U, 1, 0xffffffffLL},
		{"s33 min", 2, {0x80, 0x80, 0x80, 0x80, 0x70}, 5U, 1, -0x100000000LL},
		{"s33 bad sign bits", 2, {0xff, 0xff, 0xff, 0xff, 0x1f}, 5U, 0, 0},
		{"s64 max", 3, {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00}, 10U, 1, 0x7fffffffffffffffLL},
		{"s64 min", 3, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x7f}, 10U, 1, -0x7fffffffffffffffLL - 1},
		{"s64 bad sign bits", 3, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x01}, 10U, 0, 0},
		{"s64 eleven bytes", 3, {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00}, 11U, 0, 0}
	};
	struct wasm_reader reader;
	struct wasm_error error;
	size_t index;
	uint32_t unsigned_value;
	int32_t small_value;
	int64_t value;
	int status;
	int good;
	char label[64];

	for (index = 0U; index < sizeof(cases) / sizeof(cases[0]); index++) {
		reader.bytes = cases[index].bytes;
		reader.at = 0U;
		reader.end = cases[index].size;
		reader.failed = 0;
		reader.error = &error;
		value = 0;
		if (cases[index].kind == 32) {
			unsigned_value = 0U;
			status = wasm_read_u32(&reader, &unsigned_value, "number");
			value = (int64_t)unsigned_value;
		} else if (cases[index].kind == 1) {
			small_value = 0;
			status = wasm_read_s32(&reader, &small_value);
			value = small_value;
		} else if (cases[index].kind == 2) {
			status = wasm_read_s33(&reader, &value);
		} else {
			status = wasm_read_s64(&reader, &value);
		}

		if (cases[index].good != 0)
			good = status == 0 && value == cases[index].value && reader.at == reader.end;
		else
			good = status == EINVAL;
		snprintf(label, sizeof(label), "row 4: %s", cases[index].label);
		check(label, good);
	}
}

/* The function types. */
static void
check_types(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x02, 0x60, 0x02, 0x7f, 0x7e, 0x01, 0x7d, 0x60, 0x02, 0x7c, 0x70, 0x01, 0x6f);
	module = NULL;
	expect_ok("row 5: two function types", &image, &module);
	if (module != NULL) {
		check("row 5: the types are kept", module->type_count == 2U && module->types[0].first == 0U &&
		      module->types[0].parameters == 2U && module->types[0].results == 1U && module->types[1].first == 3U &&
		      module->types[1].parameters == 2U && module->types[1].results == 1U &&
		      module->value_types[0] == WASM_TYPE_I32 && module->value_types[1] == WASM_TYPE_I64 &&
		      module->value_types[2] == WASM_TYPE_F32 && module->value_types[3] == WASM_TYPE_F64 &&
		      module->value_types[4] == WASM_TYPE_FUNCREF && module->value_types[5] == WASM_TYPE_EXTERNREF);
		wasm_module_free(module);
	}

	SECTION_BAD("row 5: not a function type", 1U, NULL, 0x01, 0x5f, 0x00, 0x00);
	SECTION_BAD("row 5: v128 parameter", 1U, NULL, 0x01, 0x60, 0x01, 0x7b, 0x00);
	SECTION_BAD("row 5: unknown result", 1U, NULL, 0x01, 0x60, 0x00, 0x01, 0x40);
}

/* The imports and their names. */
static void
check_imports(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 2U, 0x04,
		    0x03, 'e', 'n', 'v', 0x01, 'f', 0x00, 0x00,
		    0x03, 'e', 'n', 'v', 0x01, 't', 0x01, 0x70, 0x00, 0x01,
		    0x03, 'e', 'n', 'v', 0x01, 'm', 0x02, 0x00, 0x01,
		    0x02, 0xc3, 0xa9, 0x02, 0x00, 'x', 0x03, 0x7e, 0x01);
	module = NULL;
	expect_ok("row 6: one import of each kind", &image, &module);
	if (module != NULL) {
		check("row 6: the imports are kept", module->import_count == 4U && module->imported_functions == 1U &&
		      module->imported_tables == 1U && module->imported_globals == 1U && module->function_count == 1U &&
		      module->table_count == 1U && module->global_count == 1U && module->has_memory == 1U &&
		      module->memory_imported == 1U && module->functions[0].import == 0U && module->tables[0].element ==
		      WASM_TYPE_FUNCREF && module->globals[0].import == 3U && module->globals[0].type == WASM_TYPE_I64 &&
		      module->globals[0].changes == 1U && module->imports[3].kind == WASM_KIND_GLOBAL &&
		      module->imports[3].module.length == 2U && module->imports[3].name.length == 2U);
		wasm_module_free(module);
	}

	SECTION_BAD("row 6: overlong name", 2U, "UTF-8", 0x01, 0x02, 0xc0, 0x80, 0x00, 0x03, 0x7f, 0x00);
	SECTION_BAD("row 6: surrogate name", 2U, "UTF-8", 0x01, 0x03, 0xed, 0xa0, 0x80, 0x00, 0x03, 0x7f, 0x00);
	SECTION_BAD("row 6: name past U+10FFFF", 2U, "UTF-8", 0x01, 0x04, 0xf4, 0x90, 0x80, 0x80, 0x00, 0x03, 0x7f, 0x00);
	SECTION_BAD("row 6: cut name", 2U, "UTF-8", 0x01, 0x02, 0xe2, 0x82, 0x00, 0x03, 0x7f, 0x00);
	SECTION_BAD("row 6: lone continuation", 2U, "UTF-8", 0x01, 0x01, 0x80, 0x00, 0x03, 0x7f, 0x00);
	SECTION_BAD("row 6: unknown kind", 2U, "unknown import kind", 0x01, 0x00, 0x00, 0x05, 0x00);
	SECTION_BAD("row 6: function of an unknown type", 2U, NULL, 0x01, 0x00, 0x00, 0x00, 0x00);
}

/* The limits of tables and memories. */
static void
check_limits(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 4U, 0x02, 0x6f, 0x01, 0x01, 0x02, 0x70, 0x00, 0x00);
	ADD_SECTION(&image, 5U, 0x01, 0x01, 0x01, 0x80, 0x80, 0x04);
	module = NULL;
	expect_ok("row 7: tables and a memory with a maximum", &image, &module);
	if (module != NULL) {
		check("row 7: the limits are kept", module->table_count == 2U && module->tables[0].element ==
		      WASM_TYPE_EXTERNREF && module->tables[0].limits.minimum == 1U && module->tables[0].limits.maximum == 2U &&
		      module->tables[1].limits.maximum == WASM_NONE && module->memory.minimum == 1U &&
		      module->memory.maximum == 65536U && module->has_memory == 1U && module->memory_imported == 0U);
		wasm_module_free(module);
	}

	SECTION_OK("row 7: a memory of 65536 pages", 5U, 0x01, 0x00, 0x80, 0x80, 0x04);
	SECTION_BAD("row 7: a memory past 65536 pages", 5U, "pages", 0x01, 0x00, 0x81, 0x80, 0x04);
	SECTION_BAD("row 7: a maximum past 65536 pages", 5U, "pages", 0x01, 0x01, 0x00, 0x81, 0x80, 0x04);
	SECTION_BAD("row 7: the minimum above the maximum", 5U, "minimum", 0x01, 0x01, 0x02, 0x01);
	SECTION_BAD("row 7: a shared memory", 5U, "flags", 0x01, 0x03, 0x01, 0x02);
	SECTION_BAD("row 7: a 64-bit memory", 5U, "flags", 0x01, 0x04, 0x01);
	SECTION_BAD("row 7: two memories", 5U, "one memory", 0x02, 0x00, 0x01, 0x00, 0x01);
	SECTION_BAD("row 7: a table with an initializer", 4U, "initializer", 0x01, 0x40, 0x00, 0x70, 0x00, 0x00, 0xd0, 0x70, 0x0b);
	SECTION_BAD("row 7: a table of numbers", 4U, NULL, 0x01, 0x7f, 0x00, 0x00);
	SECTION_BAD("row 7: a table minimum above the maximum", 4U, "minimum", 0x01, 0x70, 0x01, 0x02, 0x01);
	SECTION_BAD("row 7: a table of too many items", 4U, "larger than implementation limit", 0x01, 0x70, 0x00, 0x81, 0xad, 0xe2, 0x04);

	image_begin(&image);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x00, 0x02, 0x00, 0x01);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	expect_bad("row 7: an imported and a defined memory", &image, -1, "one memory");
}

/* The globals and their constant expressions. */
static void
check_globals(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 6U, 0x05,
		    0x7f, 0x00, 0x41, 0x01, 0x41, 0x02, 0x6a, 0x0b,
		    0x7e, 0x01, 0x42, 0x7f, 0x42, 0x01, 0x7c, 0x42, 0x02, 0x7e, 0x0b,
		    0x7d, 0x00, 0x43, 0x00, 0x00, 0x80, 0x3f, 0x0b,
		    0x7c, 0x00, 0x44, 0, 0, 0, 0, 0, 0, 0xf0, 0x3f, 0x0b,
		    0x70, 0x00, 0xd0, 0x70, 0x0b);
	module = NULL;
	expect_ok("row 8: globals", &image, &module);
	if (module != NULL) {
		check("row 8: the expressions are named", module->global_count == 5U && module->globals[0].changes == 0U &&
		      module->globals[0].import == WASM_NONE && module->globals[0].start.length == 6U &&
		      module->bytes[module->globals[0].start.offset] == 0x41 && module->globals[2].start.length == 6U &&
		      module->globals[3].start.length == 10U && module->globals[4].start.length == 3U);
		wasm_module_free(module);
	}

	SECTION_OK("row 8: global.get and ref.func", 6U, 0x02, 0x7f, 0x00, 0x23, 0x00, 0x0b, 0x70, 0x00, 0xd2, 0x00, 0x0b);
	SECTION_BAD("row 8: mutability 2", 6U, "mutability", 0x01, 0x7f, 0x02, 0x41, 0x00, 0x0b);
	SECTION_BAD("row 8: local.get in an expression", 6U, "constant", 0x01, 0x7f, 0x00, 0x20, 0x00, 0x0b);
	SECTION_BAD("row 8: no end", 6U, NULL, 0x01, 0x7f, 0x00, 0x41, 0x00);
}

/* The exports: their names are different and their indices exist. */
static void
check_exports(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x01, 'f', 0x00, 0x00);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(&image, 7U, 0x02, 0x01, 'a', 0x00, 0x00, 0x02, 'a', 'b', 0x02, 0x00);
	module = NULL;
	expect_ok("row 9: exports of an import and a memory", &image, &module);
	if (module != NULL) {
		check("row 9: the exports are kept", module->export_count == 2U && module->exports[0].kind == WASM_KIND_FUNCTION &&
		      module->exports[1].name.length == 2U && module->exports[1].kind == WASM_KIND_MEMORY);
		wasm_module_free(module);
	}

	image_begin(&image);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(&image, 7U, 0x03, 0x01, 'x', 0x02, 0x00, 0x01, 'y', 0x02, 0x00, 0x01, 'x', 0x02, 0x00);
	expect_bad("row 9: two exports of one name", &image, -1, "duplicate");

	SECTION_BAD("row 9: a function that is not there", 7U, NULL, 0x01, 0x01, 'a', 0x00, 0x00);
	SECTION_BAD("row 9: a table that is not there", 7U, NULL, 0x01, 0x01, 'a', 0x01, 0x00);
	SECTION_BAD("row 9: a memory that is not there", 7U, NULL, 0x01, 0x01, 'a', 0x02, 0x00);
	SECTION_BAD("row 9: a global that is not there", 7U, NULL, 0x01, 0x01, 'a', 0x03, 0x00);
	SECTION_BAD("row 9: a tag that is not there", 7U, "unknown index", 0x01, 0x01, 'a', 0x04, 0x00);
	SECTION_BAD("row 9: an unknown kind", 7U, "unknown export kind", 0x01, 0x01, 'a', 0x05, 0x00);
}

/* The tags: an attribute of zero and a function type without results, imported first, exported by number. */
static void
check_tags(void)
{
	static struct image image;
	struct wasm_module *module;

	/* A tag imported and one defined, both exported. */
	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x02, 0x60, 0x00, 0x00, 0x60, 0x02, 0x7f, 0x6f, 0x00);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x01, 't', 0x04, 0x00, 0x01);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(&image, 13U, 0x01, 0x00, 0x00);
	ADD_SECTION(&image, 6U, 0x01, 0x7f, 0x00, 0x41, 0x00, 0x0b);
	ADD_SECTION(&image, 7U, 0x02, 0x01, 'a', 0x04, 0x00, 0x01, 'b', 0x04, 0x01);
	module = NULL;
	expect_ok("row 10: a tag imported and a tag defined", &image, &module);
	if (module != NULL) {
		check("row 10: the tags are kept", module->tag_count == 2U && module->imported_tags == 1U &&
		      module->tags[0].import == 0U && module->tags[0].type == 1U && module->tags[1].import == WASM_NONE &&
		      module->tags[1].type == 0U && module->imports[0].kind == WASM_KIND_TAG && module->imports[0].index == 0U &&
		      module->exports[0].kind == WASM_KIND_TAG && module->exports[1].index == 1U);
		wasm_module_free(module);
	}

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 13U, 0x01, 0x00, 0x00);
	ADD_SECTION(&image, 7U, 0x01, 0x01, 'a', 0x04, 0x01);
	expect_bad("row 10: an export past the tags", &image, -1, "unknown index");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 13U, 0x01, 0x01, 0x00);
	expect_bad("row 10: an attribute that is not 0", &image, -1, "exception attribute 1 not supported");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 13U, 0x01, 0x00, 0x09);
	expect_bad("row 10: a tag of an unknown type", &image, -1, "unknown type 9");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x01, 0x7f);
	ADD_SECTION(&image, 13U, 0x01, 0x00, 0x00);
	expect_bad("row 10: a tag of a type with a result", &image, -1, "tag signature 0 has non-void return");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x00, 0x04, 0x01, 0x00);
	expect_bad("row 10: an imported tag with an attribute", &image, -1, "exception attribute 1 not supported");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x01, 0x7f);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x00, 0x04, 0x00, 0x00);
	expect_bad("row 10: an imported tag of a type with a result", &image, -1, "tag signature 0 has non-void return");

	SECTION_BAD("row 10: too many tags", 13U, "too many tags", 0xc1, 0x84, 0x3d);
	SECTION_BAD("row 10: no attribute", 13U, NULL, 0x01);
}

/* The start function: it exists, and takes and gives nothing. */
static void
check_start(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x03, 0x60, 0x00, 0x00, 0x60, 0x01, 0x7f, 0x00, 0x60, 0x00, 0x01, 0x7f);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x01, 'f', 0x00, 0x00);
	ADD_SECTION(&image, 8U, 0x00);
	module = NULL;
	expect_ok("row 10: a start function", &image, &module);
	if (module != NULL) {
		check("row 10: the start is kept", module->start == 0U);
		wasm_module_free(module);
	}

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x01, 0x7f, 0x00);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x01, 'f', 0x00, 0x00);
	ADD_SECTION(&image, 8U, 0x00);
	expect_bad("row 10: a start with a parameter", &image, -1, "start");

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x01, 0x7f);
	ADD_SECTION(&image, 2U, 0x01, 0x00, 0x01, 'f', 0x00, 0x00);
	ADD_SECTION(&image, 8U, 0x00);
	expect_bad("row 10: a start with a result", &image, -1, "start");

	SECTION_BAD("row 10: a start that is not there", 8U, "start", 0x00);
}

/* The eight forms of element segments. */
static void
check_elements(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 9U, 0x08,
		    0x00, 0x41, 0x00, 0x0b, 0x02, 0x00, 0x01,
		    0x01, 0x00, 0x01, 0x00,
		    0x02, 0x00, 0x41, 0x00, 0x0b, 0x00, 0x01, 0x00,
		    0x03, 0x00, 0x01, 0x00,
		    0x04, 0x41, 0x00, 0x0b, 0x01, 0xd2, 0x00, 0x0b,
		    0x05, 0x70, 0x01, 0xd0, 0x70, 0x0b,
		    0x06, 0x00, 0x41, 0x00, 0x0b, 0x6f, 0x01, 0xd0, 0x6f, 0x0b,
		    0x07, 0x6f, 0x02, 0xd0, 0x6f, 0x0b, 0xd0, 0x6f, 0x0b);
	module = NULL;
	expect_ok("row 11: all eight forms", &image, &module);
	if (module != NULL) {
		check("row 11: the modes", module->element_count == 8U && module->elements[0].mode == WASM_SEGMENT_ACTIVE &&
		      module->elements[1].mode == WASM_SEGMENT_PASSIVE && module->elements[2].mode == WASM_SEGMENT_ACTIVE &&
		      module->elements[3].mode == WASM_SEGMENT_DECLARED && module->elements[4].mode == WASM_SEGMENT_ACTIVE &&
		      module->elements[5].mode == WASM_SEGMENT_PASSIVE && module->elements[6].mode == WASM_SEGMENT_ACTIVE &&
		      module->elements[7].mode == WASM_SEGMENT_DECLARED);
		check("row 11: the items", module->elements[0].expressions == 0U && module->elements[0].count == 2U &&
		      module->elements[0].items.length == 2U && module->elements[0].place.length == 3U &&
		      module->elements[0].type == WASM_TYPE_FUNCREF && module->elements[4].expressions == 1U &&
		      module->elements[4].items.length == 3U && module->elements[6].type == WASM_TYPE_EXTERNREF &&
		      module->elements[7].count == 2U && module->elements[7].items.length == 6U);
		wasm_module_free(module);
	}

	SECTION_BAD("row 11: form 8", 9U, "segment", 0x01, 0x08, 0x00);
	SECTION_BAD("row 11: element kind 1", 9U, "element kind", 0x01, 0x01, 0x01, 0x00);
	SECTION_BAD("row 11: a reference type that is a number", 9U, NULL, 0x01, 0x05, 0x7f, 0x00);
	SECTION_BAD("row 11: an expression that is not constant", 9U, "constant", 0x01, 0x05, 0x70, 0x01, 0x20, 0x00, 0x0b);
}

/* The data count and the data segments. */
static void
check_data(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 5U, 0x01, 0x00, 0x01);
	ADD_SECTION(&image, 12U, 0x03);
	ADD_SECTION(&image, 11U, 0x03,
		    0x00, 0x41, 0x00, 0x0b, 0x02, 'h', 'i',
		    0x01, 0x01, 0xff,
		    0x02, 0x00, 0x41, 0x01, 0x0b, 0x00);
	module = NULL;
	expect_ok("row 12: the three forms of data", &image, &module);
	if (module != NULL) {
		check("row 12: the segments", module->data_count == 3U && module->has_data_count == 1U &&
		      module->data[0].mode == WASM_SEGMENT_ACTIVE && module->data[0].bytes.length == 2U &&
		      module->bytes[module->data[0].bytes.offset] == 'h' && module->data[1].mode == WASM_SEGMENT_PASSIVE &&
		      module->data[1].bytes.length == 1U && module->data[2].mode == WASM_SEGMENT_ACTIVE &&
		      module->data[2].bytes.length == 0U && module->data[2].place.length == 3U);
		wasm_module_free(module);
	}

	image_begin(&image);
	ADD_SECTION(&image, 12U, 0x02);
	ADD_SECTION(&image, 11U, 0x01, 0x01, 0x00);
	expect_bad("row 12: a data count that is larger", &image, -1, "data");

	image_begin(&image);
	ADD_SECTION(&image, 12U, 0x01);
	expect_bad("row 12: a data count without data", &image, -1, "data");

	SECTION_BAD("row 12: form 3", 11U, "segment", 0x01, 0x03, 0x00);
	SECTION_BAD("row 12: memory 1", 11U, "memory", 0x01, 0x02, 0x01, 0x41, 0x00, 0x0b, 0x00);
}

/* The function and code sections give the same number of functions. */
static void
check_code_count(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x02, 0x00, 0x00);
	ADD_SECTION(&image, 10U, 0x02, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b);
	module = NULL;
	expect_ok("row 13: two functions", &image, &module);
	if (module != NULL) {
		check("row 13: the bodies", module->function_count == 2U && module->functions[0].body.length == 2U &&
		      module->functions[1].body.length == 2U && module->functions[1].import == WASM_NONE &&
		      module->bytes[module->functions[1].body.offset + 1U] == 0x0b);
		wasm_module_free(module);
	}

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x01, 0x00);
	expect_bad("row 13: functions without code", &image, -1, "code");

	SECTION_BAD("row 13: code without functions", 10U, "code", 0x01, 0x02, 0x00, 0x0b);
	SECTION_OK("row 13: an empty function section and no code", 3U, 0x00);

	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x01, 0x00);
	ADD_SECTION(&image, 10U, 0x02, 0x02, 0x00, 0x0b, 0x02, 0x00, 0x0b);
	expect_bad("row 13: more code than functions", &image, -1, "code");
}

/* The custom sections: only their names are checked. */
static void
check_custom(void)
{
	static struct image image;
	struct wasm_module *module;

	image_begin(&image);
	ADD_SECTION(&image, 0U, 0x04, 'n', 'a', 'm', 'e', 0xff, 0x00, 0x80);
	ADD_SECTION(&image, 0U, 0x04, 'n', 'a', 'm', 'e');
	module = NULL;
	expect_ok("row 14: two custom sections of one name", &image, &module);
	if (module != NULL) {
		check("row 14: the places", module->custom_count == 2U && module->customs[0].name.length == 4U &&
		      module->customs[0].bytes.length == 3U && module->customs[1].bytes.length == 0U);
		wasm_module_free(module);
	}

	image_begin(&image);
	image.data[image.size++] = 0x00;
	image.data[image.size++] = 0x00;
	expect_bad("row 14: a custom section of no bytes", &image, -1, NULL);
	SECTION_BAD("row 14: a custom name that is not UTF-8", 0U, "UTF-8", 0x02, 0xc0, 0x80);
}

/* The limits on counts, and counts that the bytes cannot hold. */
static void
check_counts(void)
{
	static struct image image;

	/* A body larger than the limit, in a module that has its function. */
	image_begin(&image);
	ADD_SECTION(&image, 1U, 0x01, 0x60, 0x00, 0x00);
	ADD_SECTION(&image, 3U, 0x01, 0x00);
	ADD_SECTION(&image, 10U, 0x01, 0xb2, 0x97, 0xd3, 0x03);
	expect_bad("row 15: a body past the limit", &image, -1, "too large");
	SECTION_BAD("row 15: more types than the limit", 1U, "too many", 0xff, 0xff, 0xff, 0xff, 0x0f);
	SECTION_BAD("row 15: more types than the bytes", 1U, "count", 0x05);
	SECTION_BAD("row 15: more functions than the limit", 3U, "too many", 0xc1, 0x84, 0x3d);
	SECTION_BAD("row 15: more parameters than the limit", 1U, "too many", 0x01, 0x60, 0xe9, 0x07, 0x00);
	SECTION_BAD("row 15: more results than the limit", 1U, "too many", 0x01, 0x60, 0x00, 0xe9, 0x07);
	SECTION_BAD("row 15: more imports than the limit", 2U, "too many", 0xc1, 0x84, 0x3d);
	SECTION_BAD("row 15: more tables than the limit", 4U, "too many", 0x65);
	SECTION_BAD("row 15: more globals than the limit", 6U, "too many", 0xc1, 0x84, 0x3d);
	SECTION_BAD("row 15: more exports than the limit", 7U, "too many", 0xc1, 0x84, 0x3d);
	SECTION_BAD("row 15: more segments than the limit", 9U, "too many", 0xa1, 0x8d, 0x06);
	SECTION_BAD("row 15: more data segments than the limit", 11U, "too many", 0xa1, 0x8d, 0x06);
	SECTION_BAD("row 15: more items than the limit", 9U, "too many", 0x01, 0x01, 0x00, 0x81, 0xad, 0xe2, 0x04);
}

/* A module with every section, an import of each but the memory, and the eight element forms. */
static void
full_module(
	struct image *image)
{
	image_begin(image);
	ADD_SECTION(image, 1U, 0x02, 0x60, 0x00, 0x00, 0x60, 0x01, 0x7f, 0x01, 0x7f);
	ADD_SECTION(image, 2U, 0x03,
		    0x03, 'e', 'n', 'v', 0x01, 'f', 0x00, 0x00,
		    0x03, 'e', 'n', 'v', 0x01, 't', 0x01, 0x70, 0x00, 0x01,
		    0x03, 'e', 'n', 'v', 0x01, 'g', 0x03, 0x7f, 0x00);
	ADD_SECTION(image, 3U, 0x01, 0x01);
	ADD_SECTION(image, 4U, 0x01, 0x70, 0x01, 0x02, 0x03);
	ADD_SECTION(image, 5U, 0x01, 0x01, 0x01, 0x02);
	ADD_SECTION(image, 13U, 0x01, 0x00, 0x00);
	ADD_SECTION(image, 6U, 0x01, 0x7f, 0x01, 0x41, 0x05, 0x0b);
	ADD_SECTION(image, 7U, 0x05, 0x01, 'a', 0x00, 0x01, 0x01, 'm', 0x02, 0x00, 0x01, 't', 0x01, 0x00, 0x01, 'g', 0x03, 0x00,
		    0x01, 'e', 0x04, 0x00);
	ADD_SECTION(image, 8U, 0x00);
	ADD_SECTION(image, 9U, 0x08,
		    0x00, 0x41, 0x00, 0x0b, 0x01, 0x00,
		    0x01, 0x00, 0x01, 0x00,
		    0x02, 0x00, 0x41, 0x00, 0x0b, 0x00, 0x01, 0x00,
		    0x03, 0x00, 0x01, 0x00,
		    0x04, 0x41, 0x00, 0x0b, 0x01, 0xd2, 0x00, 0x0b,
		    0x05, 0x70, 0x01, 0xd0, 0x70, 0x0b,
		    0x06, 0x00, 0x41, 0x00, 0x0b, 0x70, 0x01, 0xd2, 0x00, 0x0b,
		    0x07, 0x6f, 0x01, 0xd0, 0x6f, 0x0b);
	ADD_SECTION(image, 12U, 0x02);
	ADD_SECTION(image, 10U, 0x01, 0x04, 0x00, 0x20, 0x00, 0x0b);
	ADD_SECTION(image, 11U, 0x02, 0x00, 0x41, 0x00, 0x0b, 0x02, 'h', 'i', 0x01, 0x01, 0xff);
	ADD_SECTION(image, 0U, 0x04, 'n', 'a', 'm', 'e', 0x01, 0x02);
}

/* The full module reads, and its counts are what was written. */
static void
check_full(void)
{
	static struct image image;
	struct wasm_module *module;

	full_module(&image);
	module = NULL;
	expect_ok("the full module", &image, &module);
	if (module != NULL) {
		check("the full module's counts", module->type_count == 2U && module->import_count == 3U &&
		      module->function_count == 2U && module->imported_functions == 1U && module->table_count == 2U &&
		      module->imported_tables == 1U && module->global_count == 2U && module->imported_globals == 1U &&
		      module->export_count == 5U && module->tag_count == 1U && module->element_count == 8U && module->data_count == 2U &&
		      module->custom_count == 1U && module->start == 0U && module->has_memory == 1U &&
		      module->memory_imported == 0U);
		wasm_module_free(module);
	}
}

/* Reads bytes that may be anything: the answer is 0 or EINVAL with a message and a place. */
static void
read_one(
	const uint8_t *bytes,
	size_t size,
	const char *label)
{
	struct wasm_error error;
	struct wasm_module *module;
	uint8_t *copy;
	int status;
	int good;

	/* An exact-size copy, so that a read past the end is seen. */
	copy = malloc(size == 0U ? 1U : size);
	if (copy == NULL) {
		printf("FAIL %s: no memory\n", label);
		failures++;
		return;
	}

	memcpy(copy, bytes, size);
	module = NULL;
	status = wasm_module_read(copy, size, &module, &error);
	good = 0;
	if (status == 0)
		good = module != NULL;
	else if (status == EINVAL)
		good = module == NULL && error.text[0] != '\0' && error.offset <= size;
	if (!good) {
		printf("FAIL %s: status %d\n", label, status);
		failures++;
	}

	wasm_module_free(module);
	free(copy);
}

/* Every byte of the full module changed, and the module cut at every length. */
static void
check_damaged(void)
{
	static struct image image;
	static uint8_t damaged[65536];
	size_t at;
	int bit;
	int before;
	unsigned long reads;
	char label[64];

	full_module(&image);
	before = failures;
	reads = 0UL;
	for (at = 0U; at < image.size; at++) {
		memcpy(damaged, image.data, image.size);
		snprintf(label, sizeof(label), "damaged byte %u", (unsigned)at);
		damaged[at] = 0x00;
		read_one(damaged, image.size, label);
		damaged[at] = 0xff;
		read_one(damaged, image.size, label);
		damaged[at] = (uint8_t)(image.data[at] + 1U);
		read_one(damaged, image.size, label);
		reads += 3UL;
		for (bit = 0; bit < 8; bit++) {
			damaged[at] = (uint8_t)(image.data[at] ^ (1U << bit));
			read_one(damaged, image.size, label);
			reads++;
		}
	}

	for (at = 0U; at <= image.size; at++) {
		snprintf(label, sizeof(label), "cut at %u", (unsigned)at);
		read_one(image.data, at, label);
		reads++;
	}

	printf("damaged modules read: %lu\n", reads);
	check("damaged and cut modules", failures == before);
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

/* Each allocation of a read fails in turn: ENOMEM, and nothing is kept (the leak check sees it). */
static void
check_memory_failure(void)
{
	static struct image image;
	struct wasm_error error;
	struct wasm_module *module;
	long which;
	int status;
	int good;

	full_module(&image);
	good = 1;
	for (which = 1; which < 1000; which++) {
		module = NULL;
		allocation_countdown = which;
		status = wasm_module_read(image.data, image.size, &module, &error);
		allocation_countdown = 0;
		if (status == 0) {
			wasm_module_free(module);
			break;
		}

		if (status != ENOMEM || module != NULL)
			good = 0;
	}

	printf("allocations of the full module: %ld\n", which - 1);
	check("row 16: ENOMEM at every allocation", good != 0 && which > 1 && which < 1000);
}

/* Reads every .wasm file of the directory WASM_MODULES names. */
static void
check_directory(void)
{
	static uint8_t data[4U * 1024U * 1024U];
	const char *directory;
	DIR *listing;
	struct dirent *entry;
	struct wasm_module *module;
	struct wasm_error error;
	FILE *file;
	char path[4096];
	size_t size;
	size_t length;
	unsigned count;
	int status;

	directory = getenv("WASM_MODULES");
	if (directory == NULL) {
		printf("SKIP generated modules (no WASM_MODULES)\n");
		return;
	}

	listing = opendir(directory);
	if (listing == NULL) {
		check("WASM_MODULES can be opened", 0);
		return;
	}

	count = 0U;
	for (entry = readdir(listing); entry != NULL; entry = readdir(listing)) {
		length = strlen(entry->d_name);
		if (length < 5U || strcmp(entry->d_name + length - 5U, ".wasm") != 0)
			continue;

		snprintf(path, sizeof(path), "%s/%s", directory, entry->d_name);
		file = fopen(path, "rb");
		if (file == NULL) {
			check(path, 0);
			continue;
		}

		size = fread(data, 1U, sizeof(data), file);
		fclose(file);
		module = NULL;
		status = wasm_module_read(data, size, &module, &error);
		if (status != 0)
			printf("  %s: %s @%u\n", path, error.text, (unsigned)error.offset);
		else
			printf("  %s: %u bytes, %u functions, %u exports\n", path, (unsigned)size,
			       (unsigned)module->function_count, (unsigned)module->export_count);
		check(path, status == 0);
		wasm_module_free(module);
		count++;
	}

	closedir(listing);
	check("WASM_MODULES held modules", count > 0U);
}
