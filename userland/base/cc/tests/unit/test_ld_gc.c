/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of --gc-sections: which input sections stay in the output and which
 * are removed, what --print-gc-sections writes, and that nothing of a removed
 * section is checked or reported.
 *
 * The expected results are worked out by hand from the roots and the
 * references of each case.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ld/ld.h"
#include "ld/ld_script.h"

/* The most input files one test links. */
#define OBJECT_MAX	4

/* The flags of the sections the tests make. */
#define CODE		(ZC_SHF_ALLOC | ZC_SHF_EXECINSTR)
#define DATA		(ZC_SHF_ALLOC | ZC_SHF_WRITE)
#define READONLY	ZC_SHF_ALLOC

/* SHF_GNU_RETAIN, as the gABI extension numbers it. */
#define RETAIN		UINT64_C(0x200000)

/* One link: its options, its diagnostics and its state. */
struct fixture {
	struct lk_ctx ctx;
	struct lk_options options;
	struct zc_diag diag;
	FILE *log;
	int started;
};

static char script_path[256];
static char output_path[256];
static char shared_path[256];
static char print_path[256];
static char version_path[256];
static const char *const default_names[OBJECT_MAX] = { "a.o", "b.o", "c.o", "d.o" };

static void start(struct fixture *fixture, enum lk_output_kind kind, const char *script);
static void stop(struct fixture *fixture);
static int run(struct fixture *fixture, struct zc_obj **objects, size_t count);
static int link_all(struct fixture *fixture, struct zc_obj **objects, size_t count, const char *library);
static void diag_text(struct fixture *fixture, char *text, size_t size);
static int said(struct fixture *fixture, const char *needle);
static struct zc_obj *new_object(void);
static void free_objects(struct zc_obj **objects, size_t count);
static uint32_t add_section(struct zc_obj *object, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t size);
static uint32_t add_code(struct zc_obj *object, const char *section_name, const char *symbol_name);
static uint32_t add_global(struct zc_obj *object, const char *name, uint32_t section, uint64_t offset);
static uint32_t add_reference(struct zc_obj *object, const char *name);
static void add_call(struct zc_obj *object, uint32_t section, uint64_t offset, const char *name);
static void add_address(struct zc_obj *object, uint32_t section, uint64_t offset, const char *name);
static uint32_t add_group(struct zc_obj *object, const char *signature, uint32_t flags);
static void join_group(struct zc_obj *object, uint32_t section, uint32_t group);
static int removed(const struct fixture *fixture, size_t file, uint32_t section);
static int has_output(const struct fixture *fixture, const char *name);
static uint64_t output_members(const struct fixture *fixture, const char *name);
static void test_unused_code(void);
static void test_roots(void);
static void test_references(void);
static void test_retain_same_name(void);
static void test_groups(void);
static void test_bounds(void);
static void test_exports(void);
static void test_shared_wants(void);
static void test_version_local(void);
static void test_link_order(void);
static void test_old_tables(void);
static void test_script(void);
static void test_script_checks(void);
static void print_link(struct fixture *fixture, struct zc_obj **objects, size_t count, const char *library, char *printed, size_t size);
static void link_printing(struct zc_obj **objects, int print, char *printed, size_t size);
static void test_output(void);
static void test_hidden_from_library(void);
static void test_progbits_arrays(void);

int
main(
	void)
{
	const char *directory;
	int status;

	/* The files of the tests go into its temporary directory. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = ".";
	sprintf(script_path, "%s/zcc-ldgc-%lu.ld", directory, (unsigned long)getpid());
	sprintf(output_path, "%s/zcc-ldgc-%lu.elf", directory, (unsigned long)getpid());
	sprintf(shared_path, "%s/zcc-ldgc-%lu.so", directory, (unsigned long)getpid());
	sprintf(print_path, "%s/zcc-ldgc-%lu.txt", directory, (unsigned long)getpid());
	sprintf(version_path, "%s/zcc-ldgc-%lu.ver", directory, (unsigned long)getpid());

	/* Each group of cases. */
	test_unused_code();
	test_roots();
	test_references();
	test_retain_same_name();
	test_groups();
	test_bounds();
	test_exports();
	test_shared_wants();
	test_version_local();
	test_link_order();
	test_old_tables();
	test_script();
	test_script_checks();
	test_output();
	test_hidden_from_library();
	test_progbits_arrays();

	/* The summary line the runner reads. */
	status = check_report("test_ld_gc");
	return status;
}

/* Begins an x86_64 link of one kind with --gc-sections, laid out by script when one is given. */
static void
start(
	struct fixture *fixture,
	enum lk_output_kind kind,
	const char *script)
{
	FILE *file;

	/* The diagnostics go to a temporary file so a test can read what was said. */
	fixture->log = tmpfile();
	CHECK(fixture->log != NULL);
	zc_diag_init(&fixture->diag, "ld", fixture->log);
	lk_options_init(&fixture->options, &zc_target_x86_64);
	fixture->options.kind = kind;
	fixture->options.output = output_path;
	fixture->options.gc_sections = 1;
	fixture->started = 0;

	/* The script, when there is one. */
	if (script == NULL)
		return;
	file = fopen(script_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fputs(script, file);
	fclose(file);
	fixture->options.script_file = script_path;
}

/* Frees the link and its options. */
static void
stop(
	struct fixture *fixture)
{
	/* The link first, if it was begun. */
	if (fixture->started != 0)
		lk_ctx_free(&fixture->ctx);
	lk_options_free(&fixture->options);
	fclose(fixture->log);
}

/* Links in-memory objects (named a.o, b.o, ...) through the check of the undefined names: 0, or -1 when a stage fails. */
static int
run(
	struct fixture *fixture,
	struct zc_obj **objects,
	size_t count)
{
	struct lk_input inputs[OBJECT_MAX];
	size_t index;
	int status;

	/* One input for each object. */
	CHECK(count <= OBJECT_MAX);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = default_names[index];
	}

	/* The stages of lk_link up to the scan. */
	status = lk_ctx_init(&fixture->ctx, &fixture->options, &fixture->diag);
	fixture->started = 1;
	if (status != 0)
		return -1;
	status = lk_load_inputs(&fixture->ctx, inputs, count);
	if (status != 0)
		return -1;
	status = lk_resolve_archives(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_finish(&fixture->ctx);
	if (status != 0)
		return -1;
	lk_symbols_settle_needed(&fixture->ctx);
	status = lk_export_lists_load(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_assign_sections(&fixture->ctx);
	if (status != 0 || fixture->diag.error_count != 0)
		return -1;
	status = lk_scan_relocations(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_check_undefined(&fixture->ctx);
	if (status != 0 || fixture->diag.error_count != 0)
		return -1;

	/* Succeeded. */
	return 0;
}

/* Links in-memory objects, and the shared object at library when one is given, to a file: 0 or -1. */
static int
link_all(
	struct fixture *fixture,
	struct zc_obj **objects,
	size_t count,
	const char *library)
{
	struct lk_input inputs[OBJECT_MAX + 1];
	size_t index;
	size_t all;
	int status;

	/* The objects, then the shared object. */
	CHECK(count <= OBJECT_MAX);
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = default_names[index];
	}
	all = count;
	if (library != NULL) {
		inputs[all].path = library;
		all++;
	}
	status = lk_link(&fixture->options, inputs, all, &fixture->diag);
	return status;
}

/* Reads what the link has said. */
static void
diag_text(
	struct fixture *fixture,
	char *text,
	size_t size)
{
	size_t length;

	/* Rewinds to read, then goes back to the end so later messages are appended. */
	fflush(fixture->log);
	rewind(fixture->log);
	length = fread(text, 1, size - 1U, fixture->log);
	text[length] = '\0';
	fseek(fixture->log, 0, SEEK_END);
}

/* Tells whether the link said needle: 1 or 0, printing what it said when it did not. */
static int
said(
	struct fixture *fixture,
	const char *needle)
{
	char text[2048];
	const char *found;

	/* The whole log. */
	diag_text(fixture, text, sizeof(text));
	found = strstr(text, needle);
	if (found != NULL)
		return 1;
	printf("said: %s\n", text);

	/* Not there. */
	return 0;
}

/* Makes an empty x86_64 object. */
static struct zc_obj *
new_object(
	void)
{
	struct zc_obj *object;

	/* The object. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_x86_64);

	/* Succeeded: the object. */
	return object;
}

/* Releases the objects of a test. */
static void
free_objects(
	struct zc_obj **objects,
	size_t count)
{
	size_t index;

	/* The contents of each, then the object. */
	for (index = 0; index < count; index++) {
		zc_obj_free(objects[index]);
		free(objects[index]);
	}
}

/* Adds a section of size bytes to an object; contents that are in the file are zeros. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t size)
{
	struct zc_obj_section *section;
	uint32_t index;

	/* The section itself. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type != ZC_SHT_NOBITS)
		zc_buf_zero(&section->data, (size_t)size);

	/* Succeeded: the section's index. */
	return index;
}

/* Adds a 32-byte code section holding the global function symbol_name. */
static uint32_t
add_code(
	struct zc_obj *object,
	const char *section_name,
	const char *symbol_name)
{
	uint32_t index;

	/* The code and its name. */
	index = add_section(object, section_name, ZC_SHT_PROGBITS, CODE, 16, 32);
	add_global(object, symbol_name, index, 0);

	/* Succeeded: the section's index. */
	return index;
}

/* Adds a defined global symbol. */
static uint32_t
add_global(
	struct zc_obj *object,
	const char *name,
	uint32_t section,
	uint64_t offset)
{
	uint32_t index;

	/* Four bytes of a definition. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_OBJECT, section, offset, 4);
	return index;
}

/* Returns the object's symbol of a name, adding an undefined one when it has none. */
static uint32_t
add_reference(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* The object's own definition, or an undefined symbol. */
	index = zc_obj_find_symbol(object, name);
	if (index == ZC_OBJ_NONE)
		index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	return index;
}

/* Adds a call to name at offset of a code section. */
static void
add_call(
	struct zc_obj *object,
	uint32_t section,
	uint64_t offset,
	const char *name)
{
	uint32_t symbol;

	/* The field of a call instruction. */
	symbol = add_reference(object, name);
	zc_obj_add_reloc(object, section, offset, ZC_R_X86_64_PLT32, symbol, -4);
}

/* Adds the address of name at offset of a data section. */
static void
add_address(
	struct zc_obj *object,
	uint32_t section,
	uint64_t offset,
	const char *name)
{
	uint32_t symbol;

	/* A pointer. */
	symbol = add_reference(object, name);
	zc_obj_add_reloc(object, section, offset, ZC_R_X86_64_64, symbol, 0);
}

/* Adds a section group whose signature is a symbol of the name, and returns its section. */
static uint32_t
add_group(
	struct zc_obj *object,
	const char *signature,
	uint32_t flags)
{
	struct zc_obj_section *section;
	uint32_t index;

	/* The flags word, and the signature. */
	index = zc_obj_add_section(object, ".group", ZC_SHT_GROUP, 0, 4, 4);
	section = zc_obj_section_at(object, index);
	zc_buf_put_le(&section->data, flags, 4);
	section->size = 4;
	section->info = add_reference(object, signature);

	/* Succeeded: the group. */
	return index;
}

/* Makes a section a member of a group. */
static void
join_group(
	struct zc_obj *object,
	uint32_t section,
	uint32_t group)
{
	struct zc_obj_section *member;

	/* The member names its group. */
	member = zc_obj_section_at(object, section);
	member->group = group;
}

/* Tells whether a section of an input file (1 is a.o) is out of the output: 1 or 0. */
static int
removed(
	const struct fixture *fixture,
	size_t file,
	uint32_t section)
{
	const struct lk_file *input;

	/* The file's record of the section. */
	input = *(struct lk_file **)zc_vec_at(&fixture->ctx.files, file);
	return input->sections[section].discarded != 0;
}

/* Tells whether the output has a section of a name: 1 or 0. */
static int
has_output(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_output_section *output;
	size_t index;
	int status;

	/* Looks through the output sections. */
	for (index = 0; index < fixture->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&fixture->ctx.outputs, index);
		status = strcmp(output->name, name);
		if (status == 0)
			return 1;
	}

	/* None has it. */
	return 0;
}

/* Returns the number of input sections in the output section of a name, or UINT64_MAX when there is none. */
static uint64_t
output_members(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_output_section *output;
	size_t index;
	int status;

	/* Looks through the output sections. */
	for (index = 0; index < fixture->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&fixture->ctx.outputs, index);
		status = strcmp(output->name, name);
		if (status == 0)
			return output->members.count;
	}

	/* None has it. */
	return UINT64_MAX;
}

/* A function nothing calls goes, with its reference to a name nothing defines; without the option that name is an error. */
static void
test_unused_code(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t unused;
	uint32_t first;
	uint32_t second;

	/* _start, a function that calls a missing name, and two functions that only call each other. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	unused = add_code(objects[0], ".text.unused", "unused");
	add_call(objects[0], unused, 1, "missing");
	first = add_code(objects[0], ".text.first", "first");
	second = add_code(objects[0], ".text.second", "second");
	add_call(objects[0], first, 1, "second");
	add_call(objects[0], second, 1, "first");

	/* With the option they are all gone, and the link holds. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, entry), 0);
	CHECK_I64(removed(&fixture, 1, unused), 1);
	CHECK_I64(removed(&fixture, 1, first), 1);
	CHECK_I64(removed(&fixture, 1, second), 1);
	stop(&fixture);

	/* Without it the missing name is an error. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	fixture.options.gc_sections = 0;
	CHECK_I64(run(&fixture, objects, 1), -1);
	CHECK_I64(said(&fixture, "error: a.o: undefined reference to `missing'"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* The sections that stay by themselves, by their type, name or flags, and by -u and -e. */
static void
test_roots(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	const char **slot;
	uint32_t entry;
	uint32_t init_array;
	uint32_t constructor;
	uint32_t init;
	uint32_t fini;
	uint32_t preinit_array;
	uint32_t fini_array;
	uint32_t retained;
	uint32_t asked;
	uint32_t main_entry;
	uint32_t plain;
	uint32_t common;

	/* A constructor table and its function, .init, .fini, a retained section, one -u asks for, a second entry, and data nothing uses. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	constructor = add_code(objects[0], ".text.constructor", "constructor");
	init_array = add_section(objects[0], ".init_array", ZC_SHT_INIT_ARRAY, DATA, 8, 8);
	add_address(objects[0], init_array, 0, "constructor");
	init = add_section(objects[0], ".init", ZC_SHT_PROGBITS, CODE, 4, 4);
	fini = add_section(objects[0], ".fini", ZC_SHT_PROGBITS, CODE, 4, 4);
	preinit_array = add_section(objects[0], ".preinit_array", ZC_SHT_PREINIT_ARRAY, DATA, 8, 8);
	fini_array = add_section(objects[0], ".fini_array", ZC_SHT_FINI_ARRAY, DATA, 8, 8);
	retained = add_section(objects[0], ".data.retained", ZC_SHT_PROGBITS, DATA | RETAIN, 4, 4);
	asked = add_code(objects[0], ".text.asked", "asked");
	main_entry = add_code(objects[0], ".text.begin", "begin");
	plain = add_section(objects[0], ".data.plain", ZC_SHT_PROGBITS, DATA, 4, 4);
	common = add_reference(objects[0], "shared_tentative");
	zc_obj_symbol_at(objects[0], common)->section = ZC_OBJ_COMMON;
	zc_obj_symbol_at(objects[0], common)->size = 4;
	zc_obj_symbol_at(objects[0], common)->value = 4;

	/* -u asked. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	slot = zc_vec_push(&fixture.options.undefined_names);
	*slot = "asked";
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, entry), 0);
	CHECK_I64(removed(&fixture, 1, constructor), 0);
	CHECK_I64(removed(&fixture, 1, init_array), 0);
	CHECK_I64(removed(&fixture, 1, init), 0);
	CHECK_I64(removed(&fixture, 1, fini), 0);
	CHECK_I64(removed(&fixture, 1, preinit_array), 0);
	CHECK_I64(removed(&fixture, 1, fini_array), 0);
	CHECK_I64(removed(&fixture, 1, retained), 0);
	CHECK_I64(removed(&fixture, 1, asked), 0);
	CHECK_I64(removed(&fixture, 1, main_entry), 1);
	CHECK_I64(removed(&fixture, 1, plain), 1);
	CHECK_I64(removed(&fixture, 0, 1), 0);
	stop(&fixture);

	/* -e begin keeps that function, and _start is then only a function. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	fixture.options.entry = "begin";
	fixture.options.entry_given = 1;
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, main_entry), 0);
	CHECK_I64(removed(&fixture, 1, entry), 1);
	CHECK_I64(removed(&fixture, 1, asked), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* What the kept sections refer to stays, through chains and local names; debugging information keeps nothing. */
static void
test_references(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[2];
	uint32_t entry;
	uint32_t called;
	uint32_t table;
	uint32_t pointed;
	uint32_t local_data;
	uint32_t local;
	uint32_t debug;
	uint32_t described;
	uint32_t note;
	uint32_t noted;

	/* _start calls a function of b.o, which holds a table of a pointer to another and a local name. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	add_call(objects[0], entry, 1, "called");
	objects[1] = new_object();
	called = add_code(objects[1], ".text.called", "called");
	table = add_section(objects[1], ".data.table", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_global(objects[1], "table", table, 0);
	add_address(objects[1], called, 8, "table");
	pointed = add_code(objects[1], ".text.pointed", "pointed");
	add_address(objects[1], table, 0, "pointed");
	local_data = add_section(objects[1], ".data.local", ZC_SHT_PROGBITS, DATA, 4, 4);
	local = zc_obj_add_symbol(objects[1], "l", ZC_STB_LOCAL, ZC_STT_OBJECT, local_data, 0, 4);
	zc_obj_add_reloc(objects[1], called, 16, ZC_R_X86_64_PC32, local, -4);

	/* Debugging information and a note that name a function nothing else uses. */
	described = add_code(objects[1], ".text.described", "described");
	debug = add_section(objects[1], ".debug_info", ZC_SHT_PROGBITS, 0, 1, 8);
	add_address(objects[1], debug, 0, "described");
	note = add_section(objects[1], ".note.x", ZC_SHT_NOTE, ZC_SHF_ALLOC, 4, 8);
	noted = add_code(objects[1], ".text.noted", "noted");
	add_address(objects[1], note, 0, "noted");

	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 2), 0);
	CHECK_I64(removed(&fixture, 2, called), 0);
	CHECK_I64(removed(&fixture, 2, table), 0);
	CHECK_I64(removed(&fixture, 2, pointed), 0);
	CHECK_I64(removed(&fixture, 2, local_data), 0);
	CHECK_I64(removed(&fixture, 2, described), 1);
	CHECK_I64(removed(&fixture, 2, noted), 1);
	stop(&fixture);
	free_objects(objects, 2);
}

/* Two sections of one name, one retained and one not: only the retained one stays by itself; a __start_ reference and KEEP hold both. */
static void
test_retain_same_name(
	void)
{
	static const char script[] =
		"ENTRY(_start)\n"
		"SECTIONS {\n"
		" .text 0x1000 : { *(.text.*) }\n"
		" vec : { KEEP(*(vec)) }\n"
		"}\n";
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t retained;
	uint32_t plain;

	/* _start and the two sections vec, which nothing refers to. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	retained = add_section(objects[0], "vec", ZC_SHT_PROGBITS, DATA | RETAIN, 4, 4);
	plain = add_section(objects[0], "vec", ZC_SHT_PROGBITS, DATA, 4, 4);

	/* The flag keeps its own section, not the other of the name. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, retained), 0);
	CHECK_I64(removed(&fixture, 1, plain), 1);
	CHECK_U64(output_members(&fixture, "vec"), 1);
	stop(&fixture);

	/* KEEP holds every section of the name. */
	start(&fixture, LK_OUTPUT_EXEC, script);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, retained), 0);
	CHECK_I64(removed(&fixture, 1, plain), 0);
	CHECK_U64(output_members(&fixture, "vec"), 2);
	stop(&fixture);

	/* A reference to the start of the name holds both, which become one output section. */
	add_address(objects[0], entry, 8, "__start_vec");
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, retained), 0);
	CHECK_I64(removed(&fixture, 1, plain), 0);
	CHECK_U64(output_members(&fixture, "vec"), 2);
	stop(&fixture);
	free_objects(objects, 1);
}

/* One member of a group brings the others, but not the debugging information in it. */
static void
test_groups(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t group;
	uint32_t used;
	uint32_t partner;
	uint32_t debug;
	uint32_t debugged;
	uint32_t idle_group;
	uint32_t idle;

	/* A group of two sections of which one is called, with debugging information naming a third function, and a group nothing uses. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	add_call(objects[0], entry, 1, "used");
	group = add_group(objects[0], "used", 0);
	used = add_code(objects[0], ".text.used", "used");
	partner = add_section(objects[0], ".data.partner", ZC_SHT_PROGBITS, DATA, 4, 4);
	debug = add_section(objects[0], ".debug_info", ZC_SHT_PROGBITS, 0, 1, 8);
	debugged = add_code(objects[0], ".text.debugged", "debugged");
	add_address(objects[0], debug, 0, "debugged");
	join_group(objects[0], used, group);
	join_group(objects[0], partner, group);
	join_group(objects[0], debug, group);
	idle_group = add_group(objects[0], "idle", 0);
	idle = add_code(objects[0], ".text.idle", "idle");
	join_group(objects[0], idle, idle_group);

	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, used), 0);
	CHECK_I64(removed(&fixture, 1, partner), 0);
	CHECK_I64(removed(&fixture, 1, debugged), 1);
	CHECK_I64(removed(&fixture, 1, idle), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A reference to __start_X or __stop_X keeps every section X, and only then. */
static void
test_bounds(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[2];
	uint32_t entry;
	uint32_t first;
	uint32_t second;
	uint32_t stopped;
	uint32_t idle;
	uint32_t unused;

	/* Sections of three names in two objects; _start refers to the start of one and the end of another, and only unused code to the third. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	add_address(objects[0], entry, 0, "__start_started");
	add_address(objects[0], entry, 8, "__stop_stopped");
	first = add_section(objects[0], "started", ZC_SHT_PROGBITS, READONLY, 4, 4);
	stopped = add_section(objects[0], "stopped", ZC_SHT_PROGBITS, READONLY, 4, 4);
	idle = add_section(objects[0], "idle", ZC_SHT_PROGBITS, READONLY, 4, 4);
	unused = add_code(objects[0], ".text.unused", "unused");
	add_address(objects[0], unused, 0, "__start_idle");
	objects[1] = new_object();
	second = add_section(objects[1], "started", ZC_SHT_PROGBITS, READONLY, 4, 4);

	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 2), 0);
	CHECK_I64(removed(&fixture, 1, first), 0);
	CHECK_I64(removed(&fixture, 2, second), 0);
	CHECK_I64(removed(&fixture, 1, stopped), 0);
	CHECK_I64(removed(&fixture, 1, idle), 1);
	CHECK_I64(removed(&fixture, 1, unused), 1);
	stop(&fixture);

	/* The same, written out: the section that only unused code names is gone, and the file is made. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(link_all(&fixture, objects, 2, NULL), 0);
	stop(&fixture);
	free_objects(objects, 2);
}

/* What the output exports stays: every visible definition of a shared object, and an executable's under -E or in its export list. */
static void
test_exports(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t visible;
	uint32_t protected_one;
	uint32_t hidden;
	uint32_t symbol;

	/* A hidden _start, and a default, a protected and a hidden function. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	zc_obj_symbol_at(objects[0], zc_obj_find_symbol(objects[0], "_start"))->visibility = ZC_STV_HIDDEN;
	visible = add_code(objects[0], ".text.visible", "visible");
	protected_one = add_code(objects[0], ".text.protected_one", "protected_one");
	symbol = zc_obj_find_symbol(objects[0], "protected_one");
	zc_obj_symbol_at(objects[0], symbol)->visibility = ZC_STV_PROTECTED;
	hidden = add_code(objects[0], ".text.hidden", "hidden");
	symbol = zc_obj_find_symbol(objects[0], "hidden");
	zc_obj_symbol_at(objects[0], symbol)->visibility = ZC_STV_HIDDEN;

	/* A shared object: the visible ones, and no _start without -e. */
	start(&fixture, LK_OUTPUT_SHARED, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, visible), 0);
	CHECK_I64(removed(&fixture, 1, protected_one), 0);
	CHECK_I64(removed(&fixture, 1, hidden), 1);
	CHECK_I64(removed(&fixture, 1, entry), 1);
	stop(&fixture);

	/* With -e it has an entry, and keeps it. */
	start(&fixture, LK_OUTPUT_SHARED, NULL);
	fixture.options.entry_given = 1;
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, entry), 0);
	stop(&fixture);

	/* A position-independent executable exports nothing by itself. */
	start(&fixture, LK_OUTPUT_PIE, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, entry), 0);
	CHECK_I64(removed(&fixture, 1, visible), 1);
	CHECK_I64(removed(&fixture, 1, protected_one), 1);
	stop(&fixture);

	/* -E exports them. */
	start(&fixture, LK_OUTPUT_PIE, NULL);
	fixture.options.export_dynamic = 1;
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, visible), 0);
	CHECK_I64(removed(&fixture, 1, protected_one), 0);
	CHECK_I64(removed(&fixture, 1, hidden), 1);
	stop(&fixture);

	/* A static executable has no dynamic table, so -E keeps nothing more. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	fixture.options.export_dynamic = 1;
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, visible), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* With a script: KEEP holds what its own description takes, the expressions hold what they name, and a removed orphan makes no section. */
static void
test_script(
	void)
{
	static const char script[] =
		"ENTRY(_start)\n"
		"SECTIONS {\n"
		" .text 0x1000 : { *(.text.*) }\n"
		" .first : { *(.taken) *(.loose) }\n"
		" .kept : { KEEP(*(.taken)) KEEP(*(.kept)) }\n"
		" .tables : { __start_tables = .; *(tables) }\n"
		" /DISCARD/ : { KEEP(*(.thrown)) *(.init_array) }\n"
		"}\n"
		"ASSERT(asserted != 0, \"m\")\n"
		"alias = assigned;\n";
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t taken;
	uint32_t kept;
	uint32_t thrown;
	uint32_t asserted;
	uint32_t assigned;
	uint32_t orphan;
	uint32_t common;
	uint32_t used;
	uint32_t loose;
	uint32_t tables;
	uint32_t dropped;
	uint32_t dropped_array;

	/* One section for each way of being held, ones plain descriptions take, and an orphan nothing uses. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	taken = add_section(objects[0], ".taken", ZC_SHT_PROGBITS, DATA, 4, 4);
	kept = add_section(objects[0], ".kept", ZC_SHT_PROGBITS, DATA, 4, 4);
	thrown = add_section(objects[0], ".thrown", ZC_SHT_PROGBITS, DATA, 4, 4);
	asserted = add_section(objects[0], ".rodata.asserted", ZC_SHT_PROGBITS, READONLY, 4, 4);
	add_global(objects[0], "asserted", asserted, 0);
	assigned = add_section(objects[0], ".rodata.assigned", ZC_SHT_PROGBITS, READONLY, 4, 4);
	add_global(objects[0], "assigned", assigned, 0);
	orphan = add_section(objects[0], ".gone", ZC_SHT_PROGBITS, DATA, 4, 4);
	used = add_section(objects[0], ".data.tentative_user", ZC_SHT_PROGBITS, DATA, 8, 8);
	loose = add_section(objects[0], ".loose", ZC_SHT_PROGBITS, DATA, 4, 4);
	tables = add_section(objects[0], "tables", ZC_SHT_PROGBITS, DATA, 4, 4);
	add_address(objects[0], entry, 8, "__start_tables");
	dropped = add_code(objects[0], ".text.dropped", "dropped");
	dropped_array = add_section(objects[0], ".init_array", ZC_SHT_INIT_ARRAY, DATA, 8, 8);
	add_address(objects[0], dropped_array, 0, "dropped");
	common = add_reference(objects[0], "tentative");
	zc_obj_symbol_at(objects[0], common)->section = ZC_OBJ_COMMON;
	zc_obj_symbol_at(objects[0], common)->size = 4;
	zc_obj_symbol_at(objects[0], common)->value = 4;

	start(&fixture, LK_OUTPUT_EXEC, script);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, entry), 0);
	CHECK_I64(removed(&fixture, 1, taken), 0);
	CHECK_I64(removed(&fixture, 1, loose), 1);
	CHECK_I64(removed(&fixture, 1, kept), 0);
	CHECK_I64(removed(&fixture, 1, tables), 1);
	CHECK_I64(removed(&fixture, 1, dropped_array), 1);
	CHECK_I64(removed(&fixture, 1, dropped), 1);
	CHECK_I64(removed(&fixture, 1, thrown), 1);
	CHECK_I64(removed(&fixture, 1, asserted), 0);
	CHECK_I64(removed(&fixture, 1, assigned), 0);
	CHECK_I64(removed(&fixture, 1, orphan), 1);
	CHECK_I64(removed(&fixture, 1, used), 1);
	CHECK_I64(removed(&fixture, 0, 1), 0);
	CHECK_I64(has_output(&fixture, ".gone"), 0);
	CHECK_I64(has_output(&fixture, ".kept"), 1);
	CHECK_U64(output_members(&fixture, ".first"), 1);
	CHECK_U64(output_members(&fixture, ".kept"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A removed section is not checked: thread-local data, zero-filled memory that is not writable and too great an alignment are errors only when used. */
static void
test_script_checks(
	void)
{
	static const char *const messages[] = {
		"error: a.o(.tdata.x): a thread-local section cannot be placed by a linker script",
		"error: a.o(.bss.x): a zero-filled section that is not writable is not supported",
		"error: a.o(.data.x): alignment 0x2000 is larger than the page size 0x1000"
	};
	static const char *const names[] = { ".tdata.x", ".bss.x", ".data.x" };
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t wrong;
	size_t index;
	int status;

	/* Each kind, unused and then used. */
	for (index = 0; index < 3; index++) {
		objects[0] = new_object();
		entry = add_code(objects[0], ".text._start", "_start");
		if (index == 0)
			wrong = add_section(objects[0], names[index], ZC_SHT_PROGBITS, DATA | ZC_SHF_TLS, 4, 4);
		else if (index == 1)
			wrong = add_section(objects[0], names[index], ZC_SHT_NOBITS, READONLY, 4, 4);
		else
			wrong = add_section(objects[0], names[index], ZC_SHT_PROGBITS, DATA, 0x2000, 4);
		add_global(objects[0], "x", wrong, 0);

		/* Unused, it goes and the link holds. */
		start(&fixture, LK_OUTPUT_EXEC, "ENTRY(_start) SECTIONS { .text 0x1000 : { *(.text.*) } }");
		status = run(&fixture, objects, 1);
		CHECK_I64(status, 0);
		if (status == 0)
			CHECK_I64(removed(&fixture, 1, wrong), 1);
		stop(&fixture);

		/* Used, it is refused. */
		add_address(objects[0], entry, 8, "x");
		start(&fixture, LK_OUTPUT_EXEC, "ENTRY(_start) SECTIONS { .text 0x1000 : { *(.text.*) } }");
		CHECK_I64(run(&fixture, objects, 1), -1);
		CHECK_I64(said(&fixture, messages[index]), 1);
		stop(&fixture);
		free_objects(objects, 1);
	}

	/* Discarded by the script, thread-local data is no error, with or without the option. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	wrong = add_section(objects[0], ".tdata.x", ZC_SHT_PROGBITS, DATA | ZC_SHF_TLS, 4, 4);
	start(&fixture, LK_OUTPUT_EXEC, "ENTRY(_start) SECTIONS { .text 0x1000 : { *(.text.*) } /DISCARD/ : { *(.tdata.*) } }");
	CHECK_I64(run(&fixture, objects, 1), 0);
	stop(&fixture);
	start(&fixture, LK_OUTPUT_EXEC, "ENTRY(_start) SECTIONS { .text 0x1000 : { *(.text.*) } /DISCARD/ : { *(.tdata.*) } }");
	fixture.options.gc_sections = 0;
	CHECK_I64(run(&fixture, objects, 1), 0);
	stop(&fixture);
	free_objects(objects, 1);
}

/* An executable keeps a function that only a shared object calls. */
static void
test_shared_wants(
	void)
{
	static char printed[4096];
	struct fixture fixture;
	struct zc_obj *library[1];
	struct zc_obj *objects[1];
	const char *found;
	uint32_t caller;

	/* The shared object calls wanted, which it does not define. */
	library[0] = new_object();
	caller = add_code(library[0], ".text.g", "g");
	add_call(library[0], caller, 1, "wanted");
	start(&fixture, LK_OUTPUT_SHARED, NULL);
	fixture.options.output = shared_path;
	CHECK_I64(link_all(&fixture, library, 1, NULL), 0);
	stop(&fixture);
	free_objects(library, 1);

	/* Of the two functions nothing in the executable calls, only the one the shared object does not want goes. */
	objects[0] = new_object();
	add_code(objects[0], ".text._start", "_start");
	add_code(objects[0], ".text.wanted", "wanted");
	add_code(objects[0], ".text.unused", "unused");
	start(&fixture, LK_OUTPUT_PIE, NULL);
	fixture.options.print_gc_sections = 1;
	print_link(&fixture, objects, 1, shared_path, printed, sizeof(printed));
	stop(&fixture);
	found = strstr(printed, "(.text.unused)");
	CHECK(found != NULL);
	found = strstr(printed, "(.text.wanted)");
	CHECK(found == NULL);
	free_objects(objects, 1);
}

/* A shared object does not keep what its version script makes local. */
static void
test_version_local(
	void)
{
	static char printed[4096];
	struct fixture fixture;
	struct zc_obj *objects[1];
	const char *found;
	FILE *file;

	/* Two public functions, one of which the script keeps in. */
	file = fopen(version_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fputs("{ global: api; local: *; };\n", file);
	fclose(file);
	objects[0] = new_object();
	add_code(objects[0], ".text.api", "api");
	add_code(objects[0], ".text.internal", "internal");
	start(&fixture, LK_OUTPUT_SHARED, NULL);
	fixture.options.version_script = version_path;
	fixture.options.print_gc_sections = 1;
	print_link(&fixture, objects, 1, NULL, printed, sizeof(printed));
	stop(&fixture);
	found = strstr(printed, "(.text.internal)");
	CHECK(found != NULL);
	found = strstr(printed, "(.text.api)");
	CHECK(found == NULL);
	free_objects(objects, 1);
}

/* A table in link order stays with the section it describes, so the layout refuses it rather than lose it. */
static void
test_link_order(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t entry;
	uint32_t called;
	uint32_t dead;
	uint32_t dead_table;
	uint32_t first;
	uint32_t second;

	/* _start calls f; nothing reaches dead, and its table goes with it. */
	objects[0] = new_object();
	entry = add_code(objects[0], ".text._start", "_start");
	called = add_code(objects[0], ".text.f", "f");
	add_call(objects[0], entry, 1, "f");
	dead = add_code(objects[0], ".text.dead", "dead");
	dead_table = add_section(objects[0], "__table.dead", ZC_SHT_PROGBITS, DATA | ZC_SHF_LINK_ORDER, 8, 8);
	zc_obj_section_at(objects[0], dead_table)->link = dead;
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, dead), 1);
	CHECK_I64(removed(&fixture, 1, dead_table), 1);
	stop(&fixture);

	/* The two tables of f are kept with it, and refused as without the option. */
	first = add_section(objects[0], "__table.one", ZC_SHT_PROGBITS, DATA | ZC_SHF_LINK_ORDER, 8, 8);
	zc_obj_section_at(objects[0], first)->link = called;
	second = add_section(objects[0], "__table.two", ZC_SHT_PROGBITS, DATA | ZC_SHF_LINK_ORDER, 8, 8);
	zc_obj_section_at(objects[0], second)->link = called;
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), -1);
	CHECK_I64(said(&fixture, "error: a.o(__table.one): the section flags are not supported"), 1);
	CHECK_I64(said(&fixture, "error: a.o(__table.two): the section flags are not supported"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* The old constructor and destructor tables stay, so the link says it does not take them. */
static void
test_old_tables(
	void)
{
	static const char *const names[] = { ".ctors", ".dtors", ".ctors.100", ".dtors.100" };
	struct fixture fixture;
	struct zc_obj *objects[1];
	char message[256];
	size_t index;

	/* Each table on its own, with nothing referring to it. */
	for (index = 0; index < ZC_COUNTOF(names); index++) {
		objects[0] = new_object();
		add_code(objects[0], ".text._start", "_start");
		add_section(objects[0], names[index], ZC_SHT_PROGBITS, DATA, 8, 8);
		sprintf(message, "error: a.o(%s): constructor and destructor tables are not supported", names[index]);
		start(&fixture, LK_OUTPUT_EXEC, NULL);
		CHECK_I64(run(&fixture, objects, 1), -1);
		CHECK_I64(said(&fixture, message), 1);
		stop(&fixture);
		free_objects(objects, 1);
	}
}

/* Links the objects (and the shared object at library) to the output, and gives what was written to stderr. */
static void
print_link(
	struct fixture *fixture,
	struct zc_obj **objects,
	size_t count,
	const char *library,
	char *printed,
	size_t size)
{
	FILE *file;
	size_t length;
	int saved;
	int status;

	/* stderr goes to a file for the while. */
	printed[0] = '\0';
	fflush(stderr);
	saved = dup(2);
	CHECK(saved >= 0);
	file = fopen(print_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	dup2(fileno(file), 2);
	status = link_all(fixture, objects, count, library);
	fflush(stderr);
	dup2(saved, 2);
	close(saved);
	fclose(file);
	CHECK_I64(status, 0);

	/* What it wrote. */
	file = fopen(print_path, "rb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(printed, 1, size - 1U, file);
	printed[length] = '\0';
	fclose(file);
}

/* Links the object to the output, with or without --print-gc-sections, and gives what was written to stderr. */
static void
link_printing(
	struct zc_obj **objects,
	int print,
	char *printed,
	size_t size)
{
	struct fixture fixture;

	/* One link of its own. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	fixture.options.print_gc_sections = print;
	print_link(&fixture, objects, 1, NULL, printed, size);
	stop(&fixture);
}

/* The written file holds nothing of a removed section, and --print-gc-sections names each one on stderr. */
static void
test_output(
	void)
{
	static unsigned char bytes[65536];
	static char printed[4096];
	struct zc_obj *objects[1];
	struct zc_elf_ehdr ehdr;
	struct zc_elf_shdr shdr;
	struct zc_elf_shdr strings;
	struct zc_elf_sym symbol;
	const char *name;
	FILE *file;
	size_t length;
	size_t index;
	size_t symbol_index;
	unsigned long kept_names;
	unsigned long removed_names;
	int same;

	/* A function that stays and one that goes. */
	objects[0] = new_object();
	add_code(objects[0], ".text._start", "_start");
	add_code(objects[0], ".text.unused", "unused");

	/* Without --print-gc-sections nothing is written; with it, the removed section is. */
	link_printing(objects, 0, printed, sizeof(printed));
	CHECK_STR(printed, "");
	link_printing(objects, 1, printed, sizeof(printed));
	CHECK_STR(printed, "removing unused section a.o:(.text.unused)\n");
	free_objects(objects, 1);

	/* The symbol table has the function that stayed and not the one that went. */
	file = fopen(output_path, "rb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(bytes, 1, sizeof(bytes), file);
	fclose(file);
	CHECK(length > 64U);
	zc_elf_get_ehdr(bytes, &ehdr);
	kept_names = 0;
	removed_names = 0;
	for (index = 0; index < ehdr.shnum; index++) {
		zc_elf_get_shdr(bytes + ehdr.shoff + index * ehdr.shentsize, &shdr);
		if (shdr.type != ZC_SHT_SYMTAB)
			continue;
		zc_elf_get_shdr(bytes + ehdr.shoff + (uint64_t)shdr.link * ehdr.shentsize, &strings);
		for (symbol_index = 0; symbol_index < shdr.size / shdr.entsize; symbol_index++) {
			zc_elf_get_sym(bytes + shdr.offset + symbol_index * shdr.entsize, &symbol);
			name = (const char *)bytes + strings.offset + symbol.name;
			same = strcmp(name, "_start");
			if (same == 0)
				kept_names++;
			same = strcmp(name, "unused");
			if (same == 0)
				removed_names++;
		}
	}
	CHECK_U64(kept_names, 1);
	CHECK_U64(removed_names, 0);
}

/* A reference to a hidden name that only a shared object has, in a function nothing calls, is no error once the function is gone. */
static void
test_hidden_from_library(
	void)
{
	struct fixture fixture;
	struct zc_obj *library[1];
	struct zc_obj *objects[1];
	uint32_t unused;
	uint32_t symbol;
	int round;
	enum lk_output_kind kind;

	/* The shared object that has f. */
	library[0] = new_object();
	add_code(library[0], ".text.f", "f");
	start(&fixture, LK_OUTPUT_SHARED, NULL);
	fixture.options.output = shared_path;
	CHECK_I64(link_all(&fixture, library, 1, NULL), 0);
	stop(&fixture);
	free_objects(library, 1);

	/* The object whose unused function calls f as a hidden name. */
	objects[0] = new_object();
	add_code(objects[0], ".text._start", "_start");
	unused = add_code(objects[0], ".text.unused", "unused");
	zc_obj_symbol_at(objects[0], zc_obj_find_symbol(objects[0], "unused"))->visibility = ZC_STV_HIDDEN;
	symbol = add_reference(objects[0], "f");
	zc_obj_symbol_at(objects[0], symbol)->visibility = ZC_STV_HIDDEN;
	zc_obj_add_reloc(objects[0], unused, 1, ZC_R_X86_64_PLT32, symbol, -4);

	/* Both a position-independent executable and a shared object link with the option, and not without it. */
	for (round = 0; round < 2; round++) {
		kind = LK_OUTPUT_PIE;
		if (round == 1)
			kind = LK_OUTPUT_SHARED;
		start(&fixture, kind, NULL);
		CHECK_I64(link_all(&fixture, objects, 1, shared_path), 0);
		stop(&fixture);
		start(&fixture, kind, NULL);
		fixture.options.gc_sections = 0;
		CHECK_I64(link_all(&fixture, objects, 1, shared_path), -1);
		stop(&fixture);
	}
	free_objects(objects, 1);
}

/* PROGBITS .init_array / .init_array.N / .fini_array / .preinit_array are classified as arrays and kept by --gc-sections. */
static void
test_progbits_arrays(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct lk_file *file;
	uint32_t s_init;
	uint32_t s_init_101;
	uint32_t s_init_200;
	uint32_t s_fini;
	uint32_t s_preinit;
	uint32_t s_ctor1;
	uint32_t s_ctor2;
	uint32_t s_dtor;
	uint32_t s_pre;
	uint32_t s_prefix_guard;
	uint32_t s_nobits_guard;
	uint32_t s_unused_data;
	uint64_t off_101;
	uint64_t off_200;
	uint64_t off_plain;

	/* Builds an object with PROGBITS array sections and three negative guard sections. */
	objects[0] = new_object();
	add_code(objects[0], ".text._start", "_start");
	s_ctor1 = add_code(objects[0], ".text.ctor1", "ctor1");
	s_ctor2 = add_code(objects[0], ".text.ctor2", "ctor2");
	s_dtor = add_code(objects[0], ".text.dtor", "dtor");
	s_pre = add_code(objects[0], ".text.pre", "pre");

	s_init = add_section(objects[0], ".init_array", ZC_SHT_PROGBITS, DATA, 8, 8);
	s_init_200 = add_section(objects[0], ".init_array.200", ZC_SHT_PROGBITS, DATA, 8, 8);
	s_init_101 = add_section(objects[0], ".init_array.101", ZC_SHT_PROGBITS, DATA, 8, 8);
	s_fini = add_section(objects[0], ".fini_array", ZC_SHT_PROGBITS, DATA, 8, 8);
	s_preinit = add_section(objects[0], ".preinit_array", ZC_SHT_PROGBITS, DATA, 8, 8);

	add_address(objects[0], s_init_101, 0, "ctor1");
	add_address(objects[0], s_init_200, 0, "ctor2");
	add_address(objects[0], s_fini, 0, "dtor");
	add_address(objects[0], s_preinit, 0, "pre");

	/* Negative guards: wrong suffix, NOBITS type, and ordinary unreferenced .data. */
	s_prefix_guard = add_section(objects[0], ".init_array_custom", ZC_SHT_PROGBITS, DATA, 8, 8);
	s_nobits_guard = add_section(objects[0], ".init_array", ZC_SHT_NOBITS, DATA, 8, 8);
	s_unused_data = add_section(objects[0], ".data.unused", ZC_SHT_PROGBITS, DATA, 8, 8);

	/* Under --gc-sections: array sections and their targets stay, priority-ordered; guards are removed. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_I64(removed(&fixture, 1, s_init), 0);
	CHECK_I64(removed(&fixture, 1, s_init_101), 0);
	CHECK_I64(removed(&fixture, 1, s_init_200), 0);
	CHECK_I64(removed(&fixture, 1, s_fini), 0);
	CHECK_I64(removed(&fixture, 1, s_preinit), 0);
	CHECK_I64(removed(&fixture, 1, s_ctor1), 0);
	CHECK_I64(removed(&fixture, 1, s_ctor2), 0);
	CHECK_I64(removed(&fixture, 1, s_dtor), 0);
	CHECK_I64(removed(&fixture, 1, s_pre), 0);
	CHECK_I64(has_output(&fixture, ".init_array"), 1);
	CHECK_I64(has_output(&fixture, ".fini_array"), 1);
	CHECK_I64(has_output(&fixture, ".preinit_array"), 1);
	CHECK_U64(output_members(&fixture, ".init_array"), 3);

	/* Verifies priority sorting: .init_array.101 < .init_array.200 < .init_array. */
	file = *(struct lk_file **)zc_vec_at(&fixture.ctx.files, 1);
	off_101 = file->sections[s_init_101].offset;
	off_200 = file->sections[s_init_200].offset;
	off_plain = file->sections[s_init].offset;
	CHECK(off_101 < off_200);
	CHECK(off_200 < off_plain);

	/* Negative guards must be removed by --gc-sections. */
	CHECK_I64(removed(&fixture, 1, s_prefix_guard), 1);
	CHECK_I64(removed(&fixture, 1, s_nobits_guard), 1);
	CHECK_I64(removed(&fixture, 1, s_unused_data), 1);
	stop(&fixture);

	/* Without --gc-sections: guard sections do not land in .init_array. */
	start(&fixture, LK_OUTPUT_EXEC, NULL);
	fixture.options.gc_sections = 0;
	CHECK_I64(run(&fixture, objects, 1), 0);
	CHECK_U64(output_members(&fixture, ".init_array"), 3);
	CHECK_I64(has_output(&fixture, ".data"), 1);
	CHECK_I64(has_output(&fixture, ".bss"), 1);
	stop(&fixture);

	free_objects(objects, 1);
}
