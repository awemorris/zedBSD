/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Reading a module into its structure.
 *
 * The header is checked, then each section is read through a reader that
 * holds only that section's bytes, so that no section can take from the next
 * and each must use exactly what it declares.  Every count is compared with
 * what the bytes can hold before an array is allocated for it.
 *
 * Fallible functions return 0, EINVAL (the message is in the error) or
 * ENOMEM.
 */

#include "wasm/module.h"
#include "wasm/reader.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

/* The length of the header: the magic and the version. */
#define MODULE_HEADER_SIZE	8U

/* The first byte of a table that has an initializer expression. */
#define MODULE_TABLE_WITH_START	0x40U

/* The first byte of a function type. */
#define MODULE_FUNCTION_TYPE	0x60U

/* The numbers of the sections. */
enum module_section {
	MODULE_SECTION_CUSTOM = 0,
	MODULE_SECTION_TYPE = 1,
	MODULE_SECTION_IMPORT = 2,
	MODULE_SECTION_FUNCTION = 3,
	MODULE_SECTION_TABLE = 4,
	MODULE_SECTION_MEMORY = 5,
	MODULE_SECTION_GLOBAL = 6,
	MODULE_SECTION_EXPORT = 7,
	MODULE_SECTION_START = 8,
	MODULE_SECTION_ELEMENT = 9,
	MODULE_SECTION_CODE = 10,
	MODULE_SECTION_DATA = 11,
	MODULE_SECTION_DATA_COUNT = 12,
	MODULE_SECTION_TAG = 13
};

/* What reading a module needs besides the module itself. */
struct module_parse {
	struct wasm_module *module;
	struct wasm_error *error;
	uint32_t custom_capacity;
	uint32_t declared_data;		/* what the data count section says */
	int has_code;
	int has_data;
};

/* One export name being compared with the others. */
struct module_name {
	const uint8_t *bytes;
	uint32_t length;
	uint32_t offset;
};

/* Where each section stands in the order of a module, by its number; the custom ones go anywhere. */
static const uint8_t module_ranks[] = {0U, 1U, 2U, 3U, 4U, 5U, 7U, 8U, 9U, 10U, 12U, 13U, 11U, 6U};

static int module_begin(struct wasm_reader *reader, const uint8_t *bytes, size_t size, struct wasm_error *error);
static int module_read_header(struct wasm_reader *reader);
static int module_read_sections(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_section(struct module_parse *parse, uint8_t id, struct wasm_reader *reader);
static int module_read_count(struct wasm_reader *reader, uint32_t most, const char *what, uint32_t *count);
static int module_read_types(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_value_types(struct module_parse *parse, struct wasm_reader *reader, uint32_t most, const char *what, uint32_t *used, uint32_t *count);
static int module_read_imports(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_import(struct module_parse *parse, struct wasm_reader *reader, uint32_t index);
static int module_read_functions(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_type_index(struct module_parse *parse, struct wasm_reader *reader, uint32_t *type);
static int module_read_tables(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_table_type(struct wasm_reader *reader, struct wasm_table_type *table);
static int module_read_limits(struct wasm_reader *reader, struct wasm_limits *limits);
static int module_read_memory(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_memory_type(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_globals(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_global_type(struct wasm_reader *reader, struct wasm_global *global);
static int module_read_tags(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_tag_type(struct module_parse *parse, struct wasm_reader *reader, struct wasm_tag *tag);
static int module_read_exports(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_export(struct module_parse *parse, struct wasm_reader *reader, struct wasm_export *export);
static int module_check_names(struct module_parse *parse, struct wasm_reader *reader);
static int module_compare_names(const void *left, const void *right);
static int module_read_start(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_elements(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_element(struct wasm_reader *reader, struct wasm_elements *element);
static int module_read_element_type(struct wasm_reader *reader, struct wasm_elements *element);
static int module_read_data_count(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_code(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_data(struct module_parse *parse, struct wasm_reader *reader);
static int module_read_data_segment(struct wasm_reader *reader, struct wasm_data *data);
static int module_read_custom(struct module_parse *parse, struct wasm_reader *reader);
static int module_skip_expression(struct wasm_reader *reader, struct wasm_span *span);
static int module_skip_instruction(struct wasm_reader *reader, uint8_t opcode, uint32_t start);

/*
 * Reads a module from its bytes.
 *
 * The module takes a copy of the bytes, so the caller may change or free its
 * own.  On failure nothing is returned and *module is not touched.
 */
int
wasm_module_read(
	const uint8_t *bytes,
	size_t size,
	struct wasm_module **module,
	struct wasm_error *error)
{
	struct wasm_reader reader;
	uint8_t *copy;
	int status;

	/* A module too large or without the header is refused before it is copied. */
	status = module_begin(&reader, bytes, size, error);
	if (status != 0)
		return status;

	/* The copy, which the header check has shown to be at least eight bytes. */
	copy = malloc(size);
	if (copy == NULL)
		return ENOMEM;
	memcpy(copy, bytes, size);

	/* The module takes the copy. */
	status = wasm_module_read_own(copy, size, module, error);
	if (status != 0) {
		free(copy);
		return status;
	}

	/* Succeeded: the caller owns the module. */
	return 0;
}

/*
 * Reads a module from an allocation of the caller's, which the module takes
 * on success; on failure the bytes stay the caller's and *module is not
 * touched.
 */
int
wasm_module_read_own(
	uint8_t *bytes,
	size_t size,
	struct wasm_module **module,
	struct wasm_error *error)
{
	struct wasm_reader reader;
	struct module_parse parse;
	struct wasm_module *result;
	int status;

	/* A module too large or without the header is refused before anything is allocated. */
	status = module_begin(&reader, bytes, size, error);
	if (status != 0)
		return status;

	/* Allocates the module, whose bytes these are. */
	result = calloc(1U, sizeof(*result));
	if (result == NULL)
		return ENOMEM;
	result->bytes = bytes;
	result->size = (uint32_t)size;
	result->start = WASM_NONE;

	/* Reads the sections. */
	memset(&parse, 0, sizeof(parse));
	parse.module = result;
	parse.error = error;
	status = module_read_sections(&parse, &reader);
	if (status != 0) {
		/* The bytes stay the caller's. */
		result->bytes = NULL;
		wasm_module_free(result);
		return status;
	}

	*module = result;

	/* Succeeded: the module owns the bytes. */
	return 0;
}

/*
 * Frees a module and everything it holds.
 *
 * NULL is allowed.
 */
void
wasm_module_free(
	struct wasm_module *module)
{
	/* There may be nothing to free. */
	if (module == NULL)
		return;

	/* Frees the arrays, then the bytes and the module. */
	free(module->value_types);
	free(module->types);
	free(module->imports);
	free(module->functions);
	free(module->tables);
	free(module->globals);
	free(module->tags);
	free(module->exports);
	free(module->elements);
	free(module->data);
	free(module->customs);
	free(module->bytes);
	free(module);
}

/* Starts a reader over the bytes of a module, refusing one too large or without the header: 0, or EINVAL. */
static int
module_begin(
	struct wasm_reader *reader,
	const uint8_t *bytes,
	size_t size,
	struct wasm_error *error)
{
	int status;

	/* A reader at the start, with no error yet. */
	memset(error, 0, sizeof(*error));
	memset(reader, 0, sizeof(*reader));
	reader->bytes = bytes;
	reader->error = error;

	/* Refuses a module larger than what this implementation takes. */
	if (size > WASM_MAX_MODULE) {
		status = wasm_reader_fail(reader, 0U, "module is larger than %u bytes", (unsigned)WASM_MAX_MODULE);
		return status;
	}

	/* Checks the magic and the version. */
	reader->end = (uint32_t)size;
	status = module_read_header(reader);
	if (status != 0)
		return status;

	/* Succeeded: the reader is after the header. */
	return 0;
}

/* Checks the magic and the version, leaving the reader at the first section. */
static int
module_read_header(
	struct wasm_reader *reader)
{
	static const uint8_t magic[] = {0x00U, 0x61U, 0x73U, 0x6dU};
	static const uint8_t version[] = {0x01U, 0x00U, 0x00U, 0x00U};
	const uint8_t *bytes;
	int differs;

	/* The magic needs four bytes. */
	if (reader->end < sizeof(magic))
		return wasm_reader_fail(reader, 0U, "expected 4 bytes, fell off end");

	/* Compares the magic. */
	bytes = reader->bytes;
	differs = memcmp(bytes, magic, sizeof(magic));
	if (differs != 0)
		return wasm_reader_fail(reader, 0U, "expected magic word 00 61 73 6d, found %02x %02x %02x %02x",
					(unsigned)bytes[0], (unsigned)bytes[1], (unsigned)bytes[2], (unsigned)bytes[3]);

	/* The version needs four more. */
	if (reader->end < MODULE_HEADER_SIZE)
		return wasm_reader_fail(reader, 4U, "expected 4 bytes, fell off end");

	/* Compares the version. */
	differs = memcmp(bytes + 4U, version, sizeof(version));
	if (differs != 0)
		return wasm_reader_fail(reader, 4U, "expected version 01 00 00 00, found %02x %02x %02x %02x",
					(unsigned)bytes[4], (unsigned)bytes[5], (unsigned)bytes[6], (unsigned)bytes[7]);

	reader->at = MODULE_HEADER_SIZE;

	/* Succeeded: the header is that of version 1. */
	return 0;
}

/* Reads the sections in turn, then checks what only the whole module shows. */
static int
module_read_sections(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_reader section;
	struct wasm_module *module;
	uint32_t start;
	uint32_t length;
	uint32_t defined;
	uint8_t id;
	uint8_t rank;
	uint8_t last_rank;
	int status;

	/* Reads each section through a reader that holds only its bytes. */
	module = parse->module;
	last_rank = 0U;
	while (reader->at < reader->end) {
		start = reader->at;
		status = wasm_read_byte(reader, &id);
		if (status != 0)
			return status;

		/* Only the numbers the format has are taken. */
		if (id >= sizeof(module_ranks))
			return wasm_reader_fail(reader, start, "unknown section code %u", (unsigned)id);

		/* A section has its place in the order and is there at most once; the custom ones go anywhere. */
		if (id != MODULE_SECTION_CUSTOM) {
			rank = module_ranks[id];
			if (rank <= last_rank)
				return wasm_reader_fail(reader, start, "section (code %u) is out of order or repeated", (unsigned)id);

			last_rank = rank;
		}

		/* Reads the section's size. */
		status = wasm_read_u32(reader, &length, "section size");
		if (status != 0)
			return status;

		if (length > reader->end - reader->at)
			return wasm_reader_fail(reader, start, "section (code %u) runs past the end of the module", (unsigned)id);

		/* Reads the section's bytes through a reader that ends where the section does. */
		section = *reader;
		section.end = reader->at + length;
		status = module_read_section(parse, id, &section);
		if (status != 0)
			return status;

		/* A section uses exactly the bytes it declares. */
		if (section.at != section.end)
			return wasm_reader_fail(&section, section.at, "section (code %u) size does not match its contents", (unsigned)id);

		reader->at = section.end;
	}

	/* Functions without a code section have no bodies. */
	defined = module->function_count - module->imported_functions;
	if (parse->has_code == 0 && defined != 0U)
		return wasm_reader_fail(reader, reader->at, "%u functions are declared but there is no code section", (unsigned)defined);

	/* A data count without a data section must say that there is none. */
	if (module->has_data_count != 0U && parse->has_data == 0 && parse->declared_data != 0U)
		return wasm_reader_fail(reader, reader->at, "data count section gives %u but there is no data section", (unsigned)parse->declared_data);

	/* Succeeded: every section is read. */
	return 0;
}

/* Reads one section by its number. */
static int
module_read_section(
	struct module_parse *parse,
	uint8_t id,
	struct wasm_reader *reader)
{
	int status;

	/* Reads the section with the function for its kind. */
	switch (id) {
	case MODULE_SECTION_TYPE:
		status = module_read_types(parse, reader);
		break;
	case MODULE_SECTION_IMPORT:
		status = module_read_imports(parse, reader);
		break;
	case MODULE_SECTION_FUNCTION:
		status = module_read_functions(parse, reader);
		break;
	case MODULE_SECTION_TABLE:
		status = module_read_tables(parse, reader);
		break;
	case MODULE_SECTION_MEMORY:
		status = module_read_memory(parse, reader);
		break;
	case MODULE_SECTION_GLOBAL:
		status = module_read_globals(parse, reader);
		break;
	case MODULE_SECTION_TAG:
		status = module_read_tags(parse, reader);
		break;
	case MODULE_SECTION_EXPORT:
		status = module_read_exports(parse, reader);
		break;
	case MODULE_SECTION_START:
		status = module_read_start(parse, reader);
		break;
	case MODULE_SECTION_ELEMENT:
		status = module_read_elements(parse, reader);
		break;
	case MODULE_SECTION_DATA_COUNT:
		status = module_read_data_count(parse, reader);
		break;
	case MODULE_SECTION_CODE:
		status = module_read_code(parse, reader);
		break;
	case MODULE_SECTION_DATA:
		status = module_read_data(parse, reader);
		break;
	default:
		status = module_read_custom(parse, reader);
		break;
	}

	/* Reports what went wrong in the section. */
	if (status != 0)
		return status;

	/* Succeeded: the section is read. */
	return 0;
}

/* Reads a count and refuses one past most or past the bytes left (each item takes at least one). */
static int
module_read_count(
	struct wasm_reader *reader,
	uint32_t most,
	const char *what,
	uint32_t *count)
{
	uint32_t start;
	uint32_t value;
	int status;

	/* Reads the number. */
	start = reader->at;
	status = wasm_read_u32(reader, &value, what);
	if (status != 0)
		return status;

	/* Refuses a count over the limit. */
	if (value > most)
		return wasm_reader_fail(reader, start, "too many %s: %u", what, (unsigned)value);

	/* Refuses a count the bytes cannot hold, before anything is allocated for it. */
	if (value > reader->end - reader->at)
		return wasm_reader_fail(reader, start, "%s count %u is more than the section holds", what, (unsigned)value);

	*count = value;

	/* Succeeded: the count can be trusted for an allocation. */
	return 0;
}

/* Reads the type section: the function types. */
static int
module_read_types(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_signature *signature;
	uint32_t count;
	uint32_t index;
	uint32_t used;
	uint32_t start;
	uint8_t form;
	int status;

	/* Reads how many types there are. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_TYPES, "types", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Allocates the types. */
	module->types = calloc(count, sizeof(*module->types));
	if (module->types == NULL)
		return ENOMEM;

	/* Allocates their values' types: at most one for each byte left in the section. */
	module->value_types = malloc(reader->end - reader->at);
	if (module->value_types == NULL)
		return ENOMEM;

	/* Reads each type: its form, its parameters and its results. */
	used = 0U;
	for (index = 0U; index < count; index++) {
		start = reader->at;
		status = wasm_read_byte(reader, &form);
		if (status != 0)
			return status;

		if (form != MODULE_FUNCTION_TYPE)
			return wasm_reader_fail(reader, start, "expected a function type (0x60), found 0x%02x", (unsigned)form);

		signature = &module->types[index];
		signature->first = used;
		status = module_read_value_types(parse, reader, WASM_MAX_PARAMETERS, "parameters", &used, &signature->parameters);
		if (status != 0)
			return status;

		status = module_read_value_types(parse, reader, WASM_MAX_RESULTS, "results", &used, &signature->results);
		if (status != 0)
			return status;
	}

	module->type_count = count;

	/* Succeeded: the types are read. */
	return 0;
}

/* Reads a list of value types onto the module's value_types, from *used on. */
static int
module_read_value_types(
	struct module_parse *parse,
	struct wasm_reader *reader,
	uint32_t most,
	const char *what,
	uint32_t *used,
	uint32_t *count)
{
	uint32_t length;
	uint32_t index;
	int status;

	/* Reads how many there are. */
	status = module_read_count(reader, most, what, &length);
	if (status != 0)
		return status;

	/* Reads each type. */
	for (index = 0U; index < length; index++) {
		status = wasm_read_type(reader, &parse->module->value_types[*used]);
		if (status != 0)
			return status;

		(*used)++;
	}

	*count = length;

	/* Succeeded: the list is read. */
	return 0;
}

/* Reads the import section. */
static int
module_read_imports(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many imports there are. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_IMPORTS, "imports", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Allocates the imports. */
	module->imports = calloc(count, sizeof(*module->imports));
	if (module->imports == NULL)
		return ENOMEM;

	/* Allocates room for each import in the list of functions. */
	module->functions = calloc(count, sizeof(*module->functions));
	if (module->functions == NULL)
		return ENOMEM;

	/* Allocates the same room in the list of tables. */
	module->tables = calloc(count, sizeof(*module->tables));
	if (module->tables == NULL)
		return ENOMEM;

	/* Allocates the same room in the list of globals. */
	module->globals = calloc(count, sizeof(*module->globals));
	if (module->globals == NULL)
		return ENOMEM;

	/* Allocates the same room in the list of tags. */
	module->tags = calloc(count, sizeof(*module->tags));
	if (module->tags == NULL)
		return ENOMEM;

	/* Reads each import. */
	for (index = 0U; index < count; index++) {
		status = module_read_import(parse, reader, index);
		if (status != 0)
			return status;
	}

	/* What the lists hold so far is what is imported. */
	module->import_count = count;
	module->imported_functions = module->function_count;
	module->imported_tables = module->table_count;
	module->imported_globals = module->global_count;
	module->imported_tags = module->tag_count;

	/* Succeeded: the imports are read. */
	return 0;
}

/* Reads one import and adds what it brings in to its list. */
static int
module_read_import(
	struct module_parse *parse,
	struct wasm_reader *reader,
	uint32_t index)
{
	struct wasm_module *module;
	struct wasm_import *import;
	struct wasm_function *function;
	struct wasm_global *global;
	struct wasm_tag *tag;
	uint32_t start;
	uint8_t kind;
	int status;

	/* Reads the name of the module that is imported from. */
	module = parse->module;
	import = &module->imports[index];
	status = wasm_read_name(reader, &import->module);
	if (status != 0)
		return status;

	/* Reads the name of the thing. */
	status = wasm_read_name(reader, &import->name);
	if (status != 0)
		return status;

	/* Reads the kind of what is imported. */
	start = reader->at;
	status = wasm_read_byte(reader, &kind);
	if (status != 0)
		return status;

	/* Reads the description by its kind and takes the next number of that list. */
	switch (kind) {
	case WASM_KIND_FUNCTION:
		function = &module->functions[module->function_count];
		status = module_read_type_index(parse, reader, &function->type);
		if (status != 0)
			return status;

		function->import = index;
		import->index = module->function_count;
		module->function_count++;
		break;
	case WASM_KIND_TABLE:
		if (module->table_count >= WASM_MAX_TABLES)
			return wasm_reader_fail(reader, start, "too many tables");

		status = module_read_table_type(reader, &module->tables[module->table_count]);
		if (status != 0)
			return status;

		import->index = module->table_count;
		module->table_count++;
		break;
	case WASM_KIND_MEMORY:
		status = module_read_memory_type(parse, reader);
		if (status != 0)
			return status;

		module->memory_imported = 1U;
		import->index = 0U;
		break;
	case WASM_KIND_GLOBAL:
		global = &module->globals[module->global_count];
		status = module_read_global_type(reader, global);
		if (status != 0)
			return status;

		global->import = index;
		import->index = module->global_count;
		module->global_count++;
		break;
	case WASM_KIND_TAG:
		tag = &module->tags[module->tag_count];
		status = module_read_tag_type(parse, reader, tag);
		if (status != 0)
			return status;

		tag->import = index;
		import->index = module->tag_count;
		module->tag_count++;
		break;
	default:
		return wasm_reader_fail(reader, start, "unknown import kind 0x%02x", (unsigned)kind);
	}

	import->kind = (enum wasm_kind)kind;

	/* Succeeded: the import is read. */
	return 0;
}

/* Reads the function section: the types of the functions the module defines. */
static int
module_read_functions(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_function *functions;
	struct wasm_function *function;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many functions are defined. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_FUNCTIONS - module->function_count, "functions", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Makes the list long enough for the imported and the defined ones. */
	functions = realloc(module->functions, (size_t)(module->function_count + count) * sizeof(*functions));
	if (functions == NULL)
		return ENOMEM;

	module->functions = functions;

	/* Reads each function's type. */
	for (index = 0U; index < count; index++) {
		function = &functions[module->function_count];
		memset(function, 0, sizeof(*function));
		status = module_read_type_index(parse, reader, &function->type);
		if (status != 0)
			return status;

		function->import = WASM_NONE;
		module->function_count++;
	}

	/* Succeeded: the functions are declared. */
	return 0;
}

/* Reads the number of a function type, which must be one of the module's. */
static int
module_read_type_index(
	struct module_parse *parse,
	struct wasm_reader *reader,
	uint32_t *type)
{
	uint32_t start;
	uint32_t value;
	int status;

	/* Reads the number. */
	start = reader->at;
	status = wasm_read_u32(reader, &value, "type index");
	if (status != 0)
		return status;

	if (value >= parse->module->type_count)
		return wasm_reader_fail(reader, start, "unknown type %u", (unsigned)value);

	*type = value;

	/* Succeeded: the type exists. */
	return 0;
}

/* Reads the table section. */
static int
module_read_tables(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_table_type *tables;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many tables are defined. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_TABLES - module->table_count, "tables", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Makes the list long enough for the imported and the defined ones. */
	tables = realloc(module->tables, (size_t)(module->table_count + count) * sizeof(*tables));
	if (tables == NULL)
		return ENOMEM;

	module->tables = tables;

	/* Reads each table's type. */
	for (index = 0U; index < count; index++) {
		status = module_read_table_type(reader, &tables[module->table_count]);
		if (status != 0)
			return status;

		module->table_count++;
	}

	/* Succeeded: the tables are declared. */
	return 0;
}

/* Reads a table's type: a reference type and its limits. */
static int
module_read_table_type(
	struct wasm_reader *reader,
	struct wasm_table_type *table)
{
	uint32_t start;
	uint8_t element;
	int is_reference;
	int status;

	/* Reads the type of the items. */
	start = reader->at;
	status = wasm_read_byte(reader, &element);
	if (status != 0)
		return status;

	if (element == MODULE_TABLE_WITH_START)
		return wasm_reader_fail(reader, start, "a table with an initializer is not supported");

	is_reference = wasm_type_is_reference(element);
	if (is_reference == 0)
		return wasm_reader_fail(reader, start, "expected a reference type, found 0x%02x", (unsigned)element);

	table->element = element;

	/* Reads the limits, of which the least size is bounded. */
	start = reader->at;
	status = module_read_limits(reader, &table->limits);
	if (status != 0)
		return status;

	if (table->limits.minimum > WASM_MAX_TABLE_ITEMS) {
		return wasm_reader_fail(reader, start, "initial table size (%u elements) is larger than implementation limit (10000000 elements)",
					(unsigned)table->limits.minimum);
	}

	/* Succeeded: the table type is read. */
	return 0;
}

/* Reads limits: a flag byte, the least size and, when the flag says so, the most. */
static int
module_read_limits(
	struct wasm_reader *reader,
	struct wasm_limits *limits)
{
	uint32_t start;
	uint8_t flags;
	int status;

	/* Reads the flags; 0 and 1 are the only ones without shared or 64-bit memory. */
	start = reader->at;
	status = wasm_read_byte(reader, &flags);
	if (status != 0)
		return status;

	if (flags > 1U)
		return wasm_reader_fail(reader, start, "unsupported limits flags 0x%02x", (unsigned)flags);

	/* Reads the least size. */
	status = wasm_read_u32(reader, &limits->minimum, "minimum size");
	if (status != 0)
		return status;

	limits->maximum = WASM_NONE;
	if (flags == 0U)
		return 0;

	/* Reads the most size. */
	status = wasm_read_u32(reader, &limits->maximum, "maximum size");
	if (status != 0)
		return status;

	/* The number that stands for no maximum is taken as the one below it, so that a maximum stays. */
	if (limits->maximum == WASM_NONE)
		limits->maximum = WASM_NONE - 1U;

	/* The most must not be below the least. */
	if (limits->minimum > limits->maximum)
		return wasm_reader_fail(reader, start, "minimum size %u is above the maximum %u",
					(unsigned)limits->minimum, (unsigned)limits->maximum);

	/* Succeeded: the limits are read. */
	return 0;
}

/* Reads the memory section: at most one memory in the whole module. */
static int
module_read_memory(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	uint32_t start;
	uint32_t count;
	int status;

	/* Reads how many memories are defined. */
	start = reader->at;
	status = wasm_read_u32(reader, &count, "memory count");
	if (status != 0)
		return status;

	if (count > 1U)
		return wasm_reader_fail(reader, start, "at most one memory is allowed");

	if (count == 0U)
		return 0;

	/* Reads the one memory, which an imported one already excludes. */
	status = module_read_memory_type(parse, reader);
	if (status != 0)
		return status;

	/* Succeeded: the memory is declared. */
	return 0;
}

/* Reads a memory's limits, in pages, and records the module's one memory. */
static int
module_read_memory_type(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_limits limits;
	uint32_t start;
	int status;

	/* Refuses a second memory. */
	module = parse->module;
	start = reader->at;
	if (module->has_memory != 0U)
		return wasm_reader_fail(reader, start, "at most one memory is allowed");

	/* Reads the limits. */
	status = module_read_limits(reader, &limits);
	if (status != 0)
		return status;

	if (limits.minimum > WASM_MAX_PAGES) {
		return wasm_reader_fail(reader, start, "initial memory size (%u pages) is larger than implementation limit (65536 pages)",
					(unsigned)limits.minimum);
	}

	if (limits.maximum != WASM_NONE && limits.maximum > WASM_MAX_PAGES)
		return wasm_reader_fail(reader, start, "memory maximum of %u pages is larger than 65536 pages", (unsigned)limits.maximum);

	module->memory = limits;
	module->has_memory = 1U;

	/* Succeeded: the memory is recorded. */
	return 0;
}

/* Reads the global section. */
static int
module_read_globals(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_global *globals;
	struct wasm_global *global;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many globals are defined. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_GLOBALS - module->global_count, "globals", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Makes the list long enough for the imported and the defined ones. */
	globals = realloc(module->globals, (size_t)(module->global_count + count) * sizeof(*globals));
	if (globals == NULL)
		return ENOMEM;

	module->globals = globals;

	/* Reads each global: its type, then its first value's expression. */
	for (index = 0U; index < count; index++) {
		global = &globals[module->global_count];
		memset(global, 0, sizeof(*global));
		status = module_read_global_type(reader, global);
		if (status != 0)
			return status;

		global->import = WASM_NONE;
		status = module_skip_expression(reader, &global->start);
		if (status != 0)
			return status;

		module->global_count++;
	}

	/* Succeeded: the globals are declared. */
	return 0;
}

/* Reads a global's type: a value type and whether it changes. */
static int
module_read_global_type(
	struct wasm_reader *reader,
	struct wasm_global *global)
{
	uint32_t start;
	int status;

	/* Reads the value type. */
	status = wasm_read_type(reader, &global->type);
	if (status != 0)
		return status;

	/* Reads the mark of mutability. */
	start = reader->at;
	status = wasm_read_byte(reader, &global->changes);
	if (status != 0)
		return status;

	if (global->changes > 1U)
		return wasm_reader_fail(reader, start, "invalid global mutability 0x%02x", (unsigned)global->changes);

	/* Succeeded: the type is read. */
	return 0;
}

/* Reads the tag section: the tags the module defines. */
static int
module_read_tags(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_tag *tags;
	struct wasm_tag *tag;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many tags are defined. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_TAGS - module->tag_count, "tags", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Makes the list long enough for the imported and the defined ones. */
	tags = realloc(module->tags, (size_t)(module->tag_count + count) * sizeof(*tags));
	if (tags == NULL)
		return ENOMEM;

	module->tags = tags;

	/* Reads each tag's type. */
	for (index = 0U; index < count; index++) {
		tag = &tags[module->tag_count];
		memset(tag, 0, sizeof(*tag));
		status = module_read_tag_type(parse, reader, tag);
		if (status != 0)
			return status;

		tag->import = WASM_NONE;
		module->tag_count++;
	}

	/* Succeeded: the tags are declared. */
	return 0;
}

/* Reads a tag's type: the attribute of an exception (0), then the number of a function type with no results. */
static int
module_read_tag_type(
	struct module_parse *parse,
	struct wasm_reader *reader,
	struct wasm_tag *tag)
{
	uint32_t start;
	uint8_t attribute;
	int status;

	/* The only attribute the format has is an exception's. */
	start = reader->at;
	status = wasm_read_byte(reader, &attribute);
	if (status != 0)
		return status;

	if (attribute != 0U)
		return wasm_reader_fail(reader, start, "exception attribute %u not supported", (unsigned)attribute);

	/* The type, which must be one of the module's. */
	start = reader->at;
	status = module_read_type_index(parse, reader, &tag->type);
	if (status != 0)
		return status;

	/* A tag carries parameters, and gives nothing back. */
	if (parse->module->types[tag->type].results != 0U)
		return wasm_reader_fail(reader, start, "tag signature %u has non-void return", (unsigned)tag->type);

	/* Succeeded: the type is read. */
	return 0;
}

/* Reads the export section and checks that its names differ. */
static int
module_read_exports(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many exports there are. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_EXPORTS, "exports", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Allocates the exports. */
	module->exports = calloc(count, sizeof(*module->exports));
	if (module->exports == NULL)
		return ENOMEM;

	/* Reads each export. */
	for (index = 0U; index < count; index++) {
		status = module_read_export(parse, reader, &module->exports[index]);
		if (status != 0)
			return status;

		module->export_count++;
	}

	/* Refuses two exports of one name. */
	status = module_check_names(parse, reader);
	if (status != 0)
		return status;

	/* Succeeded: the exports are read. */
	return 0;
}

/* Reads one export: its name, its kind and the number of what it names, which must exist. */
static int
module_read_export(
	struct module_parse *parse,
	struct wasm_reader *reader,
	struct wasm_export *export)
{
	struct wasm_module *module;
	uint32_t start;
	uint32_t bound;
	uint8_t kind;
	int status;

	/* Reads the name. */
	module = parse->module;
	status = wasm_read_name(reader, &export->name);
	if (status != 0)
		return status;

	/* Reads the kind. */
	start = reader->at;
	status = wasm_read_byte(reader, &kind);
	if (status != 0)
		return status;

	/* Finds how many of that kind there are, the imported ones among them. */
	switch (kind) {
	case WASM_KIND_FUNCTION:
		bound = module->function_count;
		break;
	case WASM_KIND_TABLE:
		bound = module->table_count;
		break;
	case WASM_KIND_MEMORY:
		bound = module->has_memory;
		break;
	case WASM_KIND_GLOBAL:
		bound = module->global_count;
		break;
	case WASM_KIND_TAG:
		bound = module->tag_count;
		break;
	default:
		return wasm_reader_fail(reader, start, "unknown export kind 0x%02x", (unsigned)kind);
	}

	/* Reads the number. */
	start = reader->at;
	status = wasm_read_u32(reader, &export->index, "export index");
	if (status != 0)
		return status;

	if (export->index >= bound)
		return wasm_reader_fail(reader, start, "export of unknown index %u", (unsigned)export->index);

	export->kind = (enum wasm_kind)kind;

	/* Succeeded: the export is read. */
	return 0;
}

/* Refuses a repeated export name, by sorting the names so that equal ones stand together. */
static int
module_check_names(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct module_name *names;
	uint32_t index;
	uint32_t offset;
	int order;

	/* One name cannot repeat. */
	module = parse->module;
	if (module->export_count < 2U)
		return 0;

	/* Allocates the list to sort. */
	names = calloc(module->export_count, sizeof(*names));
	if (names == NULL)
		return ENOMEM;

	/* Sorts the names by their lengths and bytes. */
	for (index = 0U; index < module->export_count; index++) {
		names[index].bytes = module->bytes + module->exports[index].name.offset;
		names[index].length = module->exports[index].name.length;
		names[index].offset = module->exports[index].name.offset;
	}

	qsort(names, module->export_count, sizeof(*names), module_compare_names);

	/* Looks for two equal neighbours; the one later in the module is reported. */
	for (index = 1U; index < module->export_count; index++) {
		order = module_compare_names(&names[index - 1U], &names[index]);
		if (order != 0)
			continue;

		offset = names[index].offset;
		if (names[index - 1U].offset > offset)
			offset = names[index - 1U].offset;
		free(names);
		return wasm_reader_fail(reader, offset, "duplicate export name");
	}

	free(names);

	/* Succeeded: every name is different. */
	return 0;
}

/* Orders two names by length, then by bytes (for qsort). */
static int
module_compare_names(
	const void *left,
	const void *right)
{
	const struct module_name *first;
	const struct module_name *second;
	int order;

	/* A shorter name comes first. */
	first = left;
	second = right;
	if (first->length < second->length)
		return -1;
	if (first->length > second->length)
		return 1;

	/* Names of one length are compared byte for byte. */
	order = memcmp(first->bytes, second->bytes, first->length);

	/* Succeeded: the order of the two. */
	return order;
}

/* Reads the start section: a function that takes and gives nothing. */
static int
module_read_start(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_signature *signature;
	uint32_t start;
	uint32_t index;
	int status;

	/* Reads the function's number. */
	module = parse->module;
	start = reader->at;
	status = wasm_read_u32(reader, &index, "start function");
	if (status != 0)
		return status;

	if (index >= module->function_count)
		return wasm_reader_fail(reader, start, "start function %u does not exist", (unsigned)index);

	/* The start function has no parameters and no results. */
	signature = &module->types[module->functions[index].type];
	if (signature->parameters != 0U || signature->results != 0U)
		return wasm_reader_fail(reader, start, "start function must take and give nothing");

	module->start = index;

	/* Succeeded: the start function is recorded. */
	return 0;
}

/* Reads the element section. */
static int
module_read_elements(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	uint32_t count;
	uint32_t index;
	int status;

	/* Reads how many segments there are. */
	module = parse->module;
	status = module_read_count(reader, WASM_MAX_SEGMENTS, "element segments", &count);
	if (status != 0)
		return status;

	if (count == 0U)
		return 0;

	/* Allocates the segments. */
	module->elements = calloc(count, sizeof(*module->elements));
	if (module->elements == NULL)
		return ENOMEM;

	/* Reads each segment. */
	for (index = 0U; index < count; index++) {
		status = module_read_element(reader, &module->elements[index]);
		if (status != 0)
			return status;
	}

	module->element_count = count;

	/* Succeeded: the segments are read. */
	return 0;
}

/*
 * Reads one element segment in one of its eight forms.  Bit 0 of the flags
 * says passive or (with bit 1) declared, bit 1 alone says that a table's
 * number is given, and bit 2 that the items are expressions.
 */
static int
module_read_element(
	struct wasm_reader *reader,
	struct wasm_elements *element)
{
	struct wasm_span item;
	uint32_t start;
	uint32_t flags;
	uint32_t index;
	uint32_t function;
	uint32_t first;
	int status;

	/* Reads the flags. */
	start = reader->at;
	status = wasm_read_u32(reader, &flags, "element segment flags");
	if (status != 0)
		return status;

	if (flags > 7U)
		return wasm_reader_fail(reader, start, "invalid element segment flags %u", (unsigned)flags);

	/* Takes the mode from the flags. */
	element->mode = WASM_SEGMENT_ACTIVE;
	if ((flags & 3U) == 1U)
		element->mode = WASM_SEGMENT_PASSIVE;
	else if ((flags & 3U) == 3U)
		element->mode = WASM_SEGMENT_DECLARED;

	/* Reads the table of an active segment, when one is given. */
	if ((flags & 3U) == 2U) {
		status = wasm_read_u32(reader, &element->table, "table index");
		if (status != 0)
			return status;
	}

	/* Reads where an active segment goes. */
	if (element->mode == WASM_SEGMENT_ACTIVE) {
		status = module_skip_expression(reader, &element->place);
		if (status != 0)
			return status;
	}

	/* Reads the type of the items; forms 0 and 4 give none and hold functions. */
	element->type = WASM_TYPE_FUNCREF;
	element->expressions = (uint8_t)((flags >> 2) & 1U);
	if ((flags & 3U) != 0U) {
		status = module_read_element_type(reader, element);
		if (status != 0)
			return status;
	}

	/* Reads how many items there are. */
	status = module_read_count(reader, WASM_MAX_TABLE_ITEMS, "items", &element->count);
	if (status != 0)
		return status;

	/* Passes over the items, keeping where they are. */
	first = reader->at;
	for (index = 0U; index < element->count; index++) {
		if (element->expressions != 0U) {
			status = module_skip_expression(reader, &item);
		} else {
			status = wasm_read_u32(reader, &function, "function index");
		}

		if (status != 0)
			return status;
	}

	element->items.offset = first;
	element->items.length = reader->at - first;

	/* Succeeded: the segment is read. */
	return 0;
}

/* Reads the type of an element segment's items: a reference type, or the element kind of functions. */
static int
module_read_element_type(
	struct wasm_reader *reader,
	struct wasm_elements *element)
{
	uint32_t start;
	uint8_t kind;
	int is_reference;
	int status;

	/* Expressions give a reference type. */
	start = reader->at;
	if (element->expressions != 0U) {
		status = wasm_read_type(reader, &element->type);
		if (status != 0)
			return status;

		is_reference = wasm_type_is_reference(element->type);
		if (is_reference == 0)
			return wasm_reader_fail(reader, start, "expected a reference type, found 0x%02x", (unsigned)element->type);

		return 0;
	}

	/* Function numbers are preceded by the element kind, of which 0 (functions) is the only one. */
	status = wasm_read_byte(reader, &kind);
	if (status != 0)
		return status;

	if (kind != 0U)
		return wasm_reader_fail(reader, start, "unknown element kind 0x%02x", (unsigned)kind);

	/* Succeeded: the items are functions. */
	return 0;
}

/* Reads the data count section, which the data section must agree with. */
static int
module_read_data_count(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	uint32_t start;
	int status;

	/* Reads the count. */
	start = reader->at;
	status = wasm_read_u32(reader, &parse->declared_data, "data count");
	if (status != 0)
		return status;

	if (parse->declared_data > WASM_MAX_SEGMENTS)
		return wasm_reader_fail(reader, start, "too many data segments: %u", (unsigned)parse->declared_data);

	parse->module->has_data_count = 1U;

	/* Succeeded: the count is recorded. */
	return 0;
}

/* Reads the code section: one body for each function the module defines. */
static int
module_read_code(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_function *function;
	uint32_t count;
	uint32_t index;
	uint32_t start;
	uint32_t length;
	int status;

	/* Reads how many bodies there are. */
	module = parse->module;
	start = reader->at;
	status = module_read_count(reader, WASM_MAX_FUNCTIONS, "function bodies", &count);
	if (status != 0)
		return status;

	/* There is one for each function the module defines. */
	if (count != module->function_count - module->imported_functions)
		return wasm_reader_fail(reader, start, "function and code section have inconsistent lengths");

	/* Names each body without looking into it. */
	for (index = 0U; index < count; index++) {
		start = reader->at;
		status = wasm_read_u32(reader, &length, "function body size");
		if (status != 0)
			return status;

		if (length > WASM_MAX_BODY)
			return wasm_reader_fail(reader, start, "function body is too large: %u bytes", (unsigned)length);

		function = &module->functions[module->imported_functions + index];
		status = wasm_read_span(reader, length, &function->body);
		if (status != 0)
			return status;
	}

	parse->has_code = 1;

	/* Succeeded: the bodies are named. */
	return 0;
}

/* Reads the data section. */
static int
module_read_data(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	uint32_t count;
	uint32_t index;
	uint32_t start;
	int status;

	/* Reads how many segments there are. */
	module = parse->module;
	start = reader->at;
	status = module_read_count(reader, WASM_MAX_SEGMENTS, "data segments", &count);
	if (status != 0)
		return status;

	/* The data count section, when there is one, gave the same number. */
	if (module->has_data_count != 0U && count != parse->declared_data)
		return wasm_reader_fail(reader, start, "data count and data section have inconsistent lengths");

	parse->has_data = 1;
	if (count == 0U)
		return 0;

	/* Allocates the segments. */
	module->data = calloc(count, sizeof(*module->data));
	if (module->data == NULL)
		return ENOMEM;

	/* Reads each segment. */
	for (index = 0U; index < count; index++) {
		status = module_read_data_segment(reader, &module->data[index]);
		if (status != 0)
			return status;
	}

	module->data_count = count;

	/* Succeeded: the segments are read. */
	return 0;
}

/* Reads one data segment: flags 0 and 2 go into the memory, flag 1 waits to be used. */
static int
module_read_data_segment(
	struct wasm_reader *reader,
	struct wasm_data *data)
{
	uint32_t start;
	uint32_t flags;
	uint32_t memory;
	uint32_t length;
	int status;

	/* Reads the flags. */
	start = reader->at;
	status = wasm_read_u32(reader, &flags, "data segment flags");
	if (status != 0)
		return status;

	if (flags > 2U)
		return wasm_reader_fail(reader, start, "invalid data segment flags %u", (unsigned)flags);

	/* Flag 2 names the memory, of which there is only memory 0. */
	if (flags == 2U) {
		start = reader->at;
		status = wasm_read_u32(reader, &memory, "memory index");
		if (status != 0)
			return status;

		if (memory != 0U)
			return wasm_reader_fail(reader, start, "unknown memory %u", (unsigned)memory);
	}

	/* Reads where an active segment goes. */
	data->mode = WASM_SEGMENT_PASSIVE;
	if (flags != 1U) {
		data->mode = WASM_SEGMENT_ACTIVE;
		status = module_skip_expression(reader, &data->place);
		if (status != 0)
			return status;
	}

	/* Reads the number of bytes. */
	status = wasm_read_u32(reader, &length, "data segment size");
	if (status != 0)
		return status;

	/* Takes the bytes. */
	status = wasm_read_span(reader, length, &data->bytes);
	if (status != 0)
		return status;

	/* Succeeded: the segment is read. */
	return 0;
}

/* Reads a custom section: its name is checked, the rest is kept as it is. */
static int
module_read_custom(
	struct module_parse *parse,
	struct wasm_reader *reader)
{
	struct wasm_module *module;
	struct wasm_custom *customs;
	struct wasm_custom custom;
	uint32_t capacity;
	int status;

	/* Reads the name. */
	module = parse->module;
	status = wasm_read_name(reader, &custom.name);
	if (status != 0)
		return status;

	/* The bytes that follow are the section's own. */
	custom.bytes.offset = reader->at;
	custom.bytes.length = reader->end - reader->at;
	reader->at = reader->end;

	/* Makes room for one more. */
	if (module->custom_count == parse->custom_capacity) {
		capacity = 4U;
		if (parse->custom_capacity != 0U)
			capacity = parse->custom_capacity * 2U;
		customs = realloc(module->customs, (size_t)capacity * sizeof(*customs));
		if (customs == NULL)
			return ENOMEM;

		module->customs = customs;
		parse->custom_capacity = capacity;
	}

	module->customs[module->custom_count] = custom;
	module->custom_count++;

	/* Succeeded: the section is recorded. */
	return 0;
}

/*
 * Passes over a constant expression up to and including its end, and names
 * its place.  Only the instructions a constant expression may hold are taken;
 * their types are checked by the validator.
 */
static int
module_skip_expression(
	struct wasm_reader *reader,
	struct wasm_span *span)
{
	uint32_t first;
	uint32_t start;
	uint8_t opcode;
	int status;

	/* Takes one instruction at a time until the end of the expression. */
	first = reader->at;
	for (;;) {
		start = reader->at;
		status = wasm_read_byte(reader, &opcode);
		if (status != 0)
			return status;

		if (opcode == 0x0bU)
			break;

		status = module_skip_instruction(reader, opcode, start);
		if (status != 0)
			return status;
	}

	span->offset = first;
	span->length = reader->at - first;

	/* Succeeded: the expression ends with its end. */
	return 0;
}

/* Passes over what follows one instruction of a constant expression, which starts at start. */
static int
module_skip_instruction(
	struct wasm_reader *reader,
	uint8_t opcode,
	uint32_t start)
{
	struct wasm_span immediate;
	uint32_t index;
	uint8_t type;
	int32_t small;
	int64_t large;
	int is_reference;
	int status;

	/* Passes over the instruction's immediate, when it has one. */
	switch (opcode) {
	case 0x41U:
		status = wasm_read_s32(reader, &small);
		break;
	case 0x42U:
		status = wasm_read_s64(reader, &large);
		break;
	case 0x43U:
		status = wasm_read_span(reader, 4U, &immediate);
		break;
	case 0x44U:
		status = wasm_read_span(reader, 8U, &immediate);
		break;
	case 0xd0U:
		status = wasm_read_type(reader, &type);
		if (status != 0)
			break;
		is_reference = wasm_type_is_reference(type);
		if (is_reference == 0)
			status = wasm_reader_fail(reader, start, "ref.null of a type that is not a reference");
		break;
	case 0x23U:
	case 0xd2U:
		status = wasm_read_u32(reader, &index, "index");
		break;
	case 0x6aU:
	case 0x6bU:
	case 0x6cU:
	case 0x7cU:
	case 0x7dU:
	case 0x7eU:
		status = 0;
		break;
	default:
		return wasm_reader_fail(reader, start, "opcode 0x%02x is not allowed in a constant expression", (unsigned)opcode);
	}

	/* Reports what was wrong with the immediate. */
	if (status != 0)
		return status;

	/* Succeeded: the instruction is passed. */
	return 0;
}
