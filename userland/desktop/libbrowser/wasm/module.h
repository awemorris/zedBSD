/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * A WebAssembly module read from its bytes.
 *
 * wasm_module_read takes a copy of the bytes (wasm_module_read_own takes the
 * bytes themselves) and turns their sections into
 * arrays; names, bodies and constant expressions stay where they are in the
 * copy and are named by their place.  It checks the structure of the module
 * (the sections' order and sizes, the numbers' encoding, the counts and the
 * indices the sections give), not the instructions of the functions and not
 * the types of the constant expressions.
 *
 * Nothing here knows about the heap, a realm or JavaScript, so a module can
 * be read on any thread.
 */

#ifndef KEILAND_BROWSER_WASM_MODULE_H
#define KEILAND_BROWSER_WASM_MODULE_H

#include <stddef.h>
#include <stdint.h>

/* The bytes of one page of memory, and the most pages a memory can name. */
#define WASM_PAGE_SIZE		65536U
#define WASM_MAX_PAGES		65536U

/* The most this implementation takes of each thing a module can hold many of. */
#define WASM_MAX_MODULE		(1024U * 1024U * 1024U)
#define WASM_MAX_TYPES		1000000U
#define WASM_MAX_FUNCTIONS	1000000U
#define WASM_MAX_GLOBALS	1000000U
#define WASM_MAX_IMPORTS	1000000U
#define WASM_MAX_EXPORTS	1000000U
#define WASM_MAX_SEGMENTS	100000U		/* of elements, and of data */
#define WASM_MAX_TAGS		1000000U
#define WASM_MAX_TABLES		100U
#define WASM_MAX_TABLE_ITEMS	10000000U	/* a table's least size, and one segment's items */
#define WASM_MAX_BODY		7654321U
#define WASM_MAX_PARAMETERS	1000U
#define WASM_MAX_RESULTS	1000U

/* The room of the text of an error, and the value of a number there is not. */
#define WASM_ERROR_TEXT		160U
#define WASM_NONE		UINT32_MAX

/* The types of values, by their bytes in a module. */
enum wasm_type {
	WASM_TYPE_NONE = 0,
	WASM_TYPE_I32 = 0x7f,
	WASM_TYPE_I64 = 0x7e,
	WASM_TYPE_F32 = 0x7d,
	WASM_TYPE_F64 = 0x7c,
	WASM_TYPE_FUNCREF = 0x70,
	WASM_TYPE_EXTERNREF = 0x6f,
	WASM_TYPE_EXNREF = 0x69,
	/* Only a tag a script makes has this: the reader does not take it yet. */
	WASM_TYPE_V128 = 0x7b
};

/* The kinds of what is imported and exported, by their bytes. */
enum wasm_kind {
	WASM_KIND_FUNCTION,
	WASM_KIND_TABLE,
	WASM_KIND_MEMORY,
	WASM_KIND_GLOBAL,
	WASM_KIND_TAG
};

/* A run of the module's bytes. */
struct wasm_span {
	uint32_t offset;
	uint32_t length;
};

/* A function type: its parameters, then its results, in the module's value_types from first on. */
struct wasm_signature {
	uint32_t first;
	uint32_t parameters;
	uint32_t results;
};

/* The least and the most size of a table or a memory. */
struct wasm_limits {
	uint32_t minimum;
	uint32_t maximum;		/* WASM_NONE for none */
};

/* A table: the references it holds and how many. */
struct wasm_table_type {
	uint8_t element;
	struct wasm_limits limits;
};

/* A global variable of the module, imported or defined in it. */
struct wasm_global {
	uint8_t type;
	uint8_t changes;
	uint32_t import;		/* the import it is, or WASM_NONE */
	struct wasm_span start;		/* its first value's expression, with its end */
};

/* A tag of the module, imported or defined in it: the function type whose parameters an exception of it carries. */
struct wasm_tag {
	uint32_t type;
	uint32_t import;		/* the import it is, or WASM_NONE */
};

/* A function of the module, imported or defined in it. */
struct wasm_function {
	uint32_t type;
	uint32_t import;		/* the import it is, or WASM_NONE */
	struct wasm_span body;		/* its locals and instructions, with its end */
};

/* One thing the module takes from outside. */
struct wasm_import {
	struct wasm_span module;
	struct wasm_span name;
	enum wasm_kind kind;
	uint32_t index;			/* among the module's functions, tables, memories, globals or tags */
};

/* One thing the module gives to the outside. */
struct wasm_export {
	struct wasm_span name;
	enum wasm_kind kind;
	uint32_t index;
};

/* How a segment is used. */
enum wasm_segment_mode {
	WASM_SEGMENT_ACTIVE,
	WASM_SEGMENT_PASSIVE,
	WASM_SEGMENT_DECLARED
};

/* One element segment: references for a table. */
struct wasm_elements {
	enum wasm_segment_mode mode;
	uint8_t type;			/* the items' type */
	uint8_t expressions;		/* the items are expressions, not functions' numbers */
	uint32_t table;
	uint32_t count;
	struct wasm_span place;		/* the expression of where it goes, for an active one */
	struct wasm_span items;
};

/* One data segment: bytes for a memory. */
struct wasm_data {
	enum wasm_segment_mode mode;
	struct wasm_span place;
	struct wasm_span bytes;
};

/* One custom section: its name and what follows the name. */
struct wasm_custom {
	struct wasm_span name;
	struct wasm_span bytes;
};

/* A module: a copy of its bytes, and what they say.  Imported things come first in each list. */
struct wasm_module {
	uint8_t *bytes;
	uint32_t size;
	uint8_t *value_types;
	struct wasm_signature *types;
	struct wasm_import *imports;
	struct wasm_function *functions;
	struct wasm_table_type *tables;
	struct wasm_global *globals;
	struct wasm_tag *tags;
	struct wasm_export *exports;
	struct wasm_elements *elements;
	struct wasm_data *data;
	struct wasm_custom *customs;
	uint32_t type_count;
	uint32_t import_count;
	uint32_t function_count;
	uint32_t table_count;
	uint32_t global_count;
	uint32_t tag_count;
	uint32_t export_count;
	uint32_t element_count;
	uint32_t data_count;
	uint32_t custom_count;
	uint32_t imported_functions;
	uint32_t imported_tables;
	uint32_t imported_globals;
	uint32_t imported_tags;
	struct wasm_limits memory;
	uint8_t has_memory;
	uint8_t memory_imported;
	uint8_t has_data_count;
	uint32_t start;			/* a function, or WASM_NONE */
};

/* What is wrong with a module, and where. */
struct wasm_error {
	uint32_t offset;
	char text[WASM_ERROR_TEXT];
};

int wasm_module_read(const uint8_t *bytes, size_t size, struct wasm_module **module, struct wasm_error *error);
/* As wasm_module_read, but the module takes bytes, an allocation of the caller's, on success. */
int wasm_module_read_own(uint8_t *bytes, size_t size, struct wasm_module **module, struct wasm_error *error);
void wasm_module_free(struct wasm_module *module);

#endif
