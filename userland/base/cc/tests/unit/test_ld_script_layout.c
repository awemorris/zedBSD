/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of how a linker script lays the input sections out, up to the sizing
 * of the global offset table: which output section takes each input section,
 * where the orphans go, the symbols the script gives, and the refusals.
 *
 * The expected orders are worked out by hand from the rules of the "Linker
 * Scripts" and "Orphan Sections" chapters of the GNU ld manual.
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

/* How far a run goes. */
enum stage {
	STAGE_ASSIGN,
	STAGE_GOT
};

/* The most input files one test links. */
#define OBJECT_MAX	8

/* One link: its options, its diagnostics and its state. */
struct fixture {
	struct lk_ctx ctx;
	struct lk_options options;
	struct zc_diag diag;
	FILE *log;
	int started;
};

static char script_path[256];
static const char *const default_names[OBJECT_MAX] = { "a.o", "b.o", "c.o", "d.o", "e.o", "f.o", "g.o", "h.o" };

static void write_script(const char *text);
static void start(struct fixture *fixture, const char *script);
static void stop(struct fixture *fixture);
static int run(struct fixture *fixture, struct zc_obj **objects, const char *const *names, size_t count, enum stage last);
static int finish(struct fixture *fixture, enum stage last);
static void diag_text(struct fixture *fixture, char *text, size_t size);
static int said(struct fixture *fixture, const char *needle);
static struct zc_obj *new_object(const struct zc_target *target);
static struct zc_obj *comdat_object(const char *signature);
static void free_objects(struct zc_obj **objects, size_t count);
static uint32_t add_section(struct zc_obj *object, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t size, unsigned seed);
static uint32_t add_code(struct zc_obj *object, const char *name);
static uint32_t add_data(struct zc_obj *object, const char *name);
static uint32_t add_readonly(struct zc_obj *object, const char *name);
static uint32_t add_bss(struct zc_obj *object, const char *name);
static uint32_t add_zeros(struct zc_obj *object, const char *name, uint64_t size);
static uint32_t add_global(struct zc_obj *object, const char *name, uint32_t type, uint32_t section, uint64_t offset);
static uint32_t add_reference(struct zc_obj *object, const char *name, unsigned binding);
static uint32_t add_common(struct zc_obj *object, const char *name, uint64_t align, uint64_t size);
static void refer(struct zc_obj *object, uint32_t section, uint64_t offset, uint32_t type, uint32_t symbol);
static void outputs_text(const struct fixture *fixture, char *text);
static void statements_text(const struct fixture *fixture, char *text);
static void members_text(const struct fixture *fixture, const char *name, char *text);
static void check_table_gone(const struct fixture *fixture);
static const struct lk_output_section *output_named(const struct fixture *fixture, const char *name);
static void check_output(const struct fixture *fixture, const char *name, uint32_t type, uint64_t flags, enum lk_section_rank rank, size_t members);
static void check_orders(const char *script, struct zc_obj *object, const char *statements);
static void test_matching(void);
static void test_pattern_order(void);
static void test_first_match(void);
static void test_file_patterns(void);
static void test_linker_file(void);
static void test_orphans(void);
static void test_orphans_of_one_name(void);
static void test_orphan_kinds(void);
static void test_output_flags(void);
static void test_group(void);
static void test_orphan_got(void);
static void test_same_name(void);
static void test_empty_sections(void);
static void test_noload(void);
static void test_assignments(void);
static void test_provide(void);
static void test_archive(void);
static void test_entry(void);
static void test_got_size(void);
static void test_got_unneeded(void);
static void test_got_named(void);
static void test_got_absolute(void);
static void test_got_refused(void);
static void test_bounds(void);
static void test_refused_sections(void);
static void test_refused_links(void);
static void test_linker_names(void);

int
main(
	void)
{
	const char *directory;
	int status;

	/* The script file of each link is written into the test's temporary directory. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = ".";
	sprintf(script_path, "%s/zcc-ldlayout-%lu.ld", directory, (unsigned long)getpid());

	/* Each group of cases. */
	test_matching();
	test_pattern_order();
	test_first_match();
	test_file_patterns();
	test_linker_file();
	test_orphans();
	test_orphans_of_one_name();
	test_orphan_kinds();
	test_output_flags();
	test_group();
	test_orphan_got();
	test_same_name();
	test_empty_sections();
	test_noload();
	test_assignments();
	test_provide();
	test_archive();
	test_entry();
	test_got_size();
	test_got_unneeded();
	test_got_named();
	test_got_absolute();
	test_got_refused();
	test_bounds();
	test_refused_sections();
	test_refused_links();
	test_linker_names();

	/* The summary line the runner reads. */
	status = check_report("test_ld_script_layout");
	return status;
}

/* Writes the script of the next link. */
static void
write_script(
	const char *text)
{
	FILE *file;

	/* The file is written again for each link. */
	file = fopen(script_path, "wb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	fputs(text, file);
	fclose(file);
}

/* Begins a static x86_64 link with a script (none when script is NULL), and no entry symbol. */
static void
start(
	struct fixture *fixture,
	const char *script)
{
	/* The diagnostics go to a temporary file so a test can read what was said. */
	fixture->log = tmpfile();
	CHECK(fixture->log != NULL);
	zc_diag_init(&fixture->diag, "ld", fixture->log);

	/* The options of a static link, written out so the test does not depend on the part of the linker that parses them. */
	memset(&fixture->options, 0, sizeof(fixture->options));
	fixture->options.target = &zc_target_x86_64;
	fixture->options.kind = LK_OUTPUT_EXEC;
	fixture->options.output = "/dev/null";
	fixture->options.stack_size = 0x100000U;
	if (script != NULL) {
		write_script(script);
		fixture->options.script_file = script_path;
	}
	fixture->started = 0;
}

/* Ends a link; the objects lent to it are the test's own. */
static void
stop(
	struct fixture *fixture)
{
	/* The link first, if it was begun. */
	if (fixture->started != 0)
		lk_ctx_free(&fixture->ctx);
	fclose(fixture->log);
}

/* Links in-memory objects (named a.o, b.o, ... unless names is given) up to last: 0, or -1 when a stage fails or reports. */
static int
run(
	struct fixture *fixture,
	struct zc_obj **objects,
	const char *const *names,
	size_t count,
	enum stage last)
{
	struct lk_input inputs[OBJECT_MAX];
	size_t index;
	int status;

	/* One input for each object. */
	CHECK(count <= OBJECT_MAX);
	if (names == NULL)
		names = default_names;
	memset(inputs, 0, sizeof(inputs));
	for (index = 0; index < count; index++) {
		inputs[index].object = objects[index];
		inputs[index].name = names[index];
	}

	/* Starts the link and reads the inputs. */
	status = lk_ctx_init(&fixture->ctx, &fixture->options, &fixture->diag);
	fixture->started = 1;
	if (status != 0)
		return -1;
	status = lk_load_inputs(&fixture->ctx, inputs, count);
	if (status != 0)
		return -1;

	/* The later stages. */
	status = finish(fixture, last);
	return status;
}

/* Runs the stages after the inputs were read. */
static int
finish(
	struct fixture *fixture,
	enum stage last)
{
	int status;

	/* The names, then the sections. */
	status = lk_resolve_archives(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_finish(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_assign_sections(&fixture->ctx);
	if (status != 0)
		return -1;
	if (last == STAGE_ASSIGN)
		return 0;

	/* The relocations, the names still undefined, and the size of the global offset table. */
	status = lk_scan_relocations(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_check_undefined(&fixture->ctx);
	if (status != 0)
		return -1;
	lk_got_prepare(&fixture->ctx);
	if (fixture->diag.error_count != 0)
		return -1;

	/* Succeeded. */
	return 0;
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

/* Makes an empty object for a target. */
static struct zc_obj *
new_object(
	const struct zc_target *target)
{
	struct zc_obj *object;

	/* The object. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);

	/* Succeeded: the object. */
	return object;
}

/* Makes an object with a COMDAT group of one code section ".text.f" whose signature is the global function signature. */
static struct zc_obj *
comdat_object(
	const char *signature)
{
	struct zc_obj *object;
	struct zc_obj_section *group;
	uint32_t member_index;
	uint32_t group_index;
	uint32_t symbol_index;

	/* The member section, flagged as a group member, with the signature symbol in it. */
	object = new_object(&zc_target_x86_64);
	member_index = add_section(object, ".text.f", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP, 16, 1, 0xc3);
	symbol_index = zc_obj_add_symbol(object, signature, ZC_STB_GLOBAL, ZC_STT_FUNC, member_index, 0, 1);

	/* The group: the COMDAT flag word, then the member's section number; info names the signature symbol. */
	group_index = zc_obj_add_section(object, ".group", ZC_SHT_GROUP, 0, 4, 4);
	group = zc_obj_section_at(object, group_index);
	zc_buf_put_le(&group->data, ZC_GRP_COMDAT, 4);
	zc_buf_put_le(&group->data, member_index, 4);
	group->size = group->data.length;
	group->info = symbol_index;
	zc_obj_section_at(object, member_index)->group = group_index;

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

/* Adds a section of size bytes (contents from seed) to an object. */
static uint32_t
add_section(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint64_t flags,
	uint64_t align,
	uint64_t size,
	unsigned seed)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* The section itself. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type == ZC_SHT_NOBITS)
		return index;

	/* The contents of a PROGBITS section. */
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, (int)((seed + position) & 0xffU));

	/* Succeeded: the section's index. */
	return index;
}

/* Adds 16 bytes of code. */
static uint32_t
add_code(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* Read and executed. */
	index = add_section(object, name, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 4, 16, 1);
	return index;
}

/* Adds 8 bytes of data. */
static uint32_t
add_data(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* Read and written. */
	index = add_section(object, name, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 8, 2);
	return index;
}

/* Adds 8 bytes of read-only data. */
static uint32_t
add_readonly(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* Read only. */
	index = add_section(object, name, ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 4, 8, 3);
	return index;
}

/* Adds 8 zero-filled bytes. */
static uint32_t
add_bss(
	struct zc_obj *object,
	const char *name)
{
	uint32_t index;

	/* No contents in the file. */
	index = add_section(object, name, ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 8, 0);
	return index;
}

/* Adds a section of zero bytes that are in the file. */
static uint32_t
add_zeros(
	struct zc_obj *object,
	const char *name,
	uint64_t size)
{
	struct zc_obj_section *section;
	uint32_t index;
	uint64_t position;

	/* Written data that happens to be zero. */
	index = zc_obj_add_section(object, name, ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, 4, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, 0);

	/* Succeeded: the section's index. */
	return index;
}

/* Adds a defined global symbol. */
static uint32_t
add_global(
	struct zc_obj *object,
	const char *name,
	uint32_t type,
	uint32_t section,
	uint64_t offset)
{
	uint32_t index;

	/* Four bytes of a definition. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, type, section, offset, 4);
	return index;
}

/* Adds a reference to a name the object does not define. */
static uint32_t
add_reference(
	struct zc_obj *object,
	const char *name,
	unsigned binding)
{
	uint32_t index;

	/* An undefined symbol is in no section. */
	index = zc_obj_add_symbol(object, name, binding, ZC_STT_NOTYPE, ZC_OBJ_UNDEF, 0, 0);
	return index;
}

/* Adds a common symbol; its value is its alignment. */
static uint32_t
add_common(
	struct zc_obj *object,
	const char *name,
	uint64_t align,
	uint64_t size)
{
	uint32_t index;

	/* A tentative definition. */
	index = zc_obj_add_symbol(object, name, ZC_STB_GLOBAL, ZC_STT_OBJECT, ZC_OBJ_COMMON, align, size);
	return index;
}

/* Adds a relocation of a section against a symbol. */
static void
refer(
	struct zc_obj *object,
	uint32_t section,
	uint64_t offset,
	uint32_t type,
	uint32_t symbol)
{
	int64_t addend;

	/* The addend of a PC-relative field is its distance from the next instruction. */
	addend = 0;
	if (type == ZC_R_X86_64_PC32 || type == ZC_R_X86_64_REX_GOTPCRELX)
		addend = -4;
	zc_obj_add_reloc(object, section, offset, type, symbol, addend);
}

/* Writes the names of the output sections, in order, separated by commas. */
static void
outputs_text(
	const struct fixture *fixture,
	char *text)
{
	const struct lk_output_section *output;
	size_t index;

	/* The order in which they were made. */
	text[0] = '\0';
	for (index = 0; index < fixture->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&fixture->ctx.outputs, index);
		if (index != 0)
			strcat(text, ",");
		strcat(text, output->name);
	}
}

/* Writes the statements of the script, in order: a section's or a symbol's name, or ASSERT. */
static void
statements_text(
	const struct fixture *fixture,
	char *text)
{
	const struct lk_statement *statement;
	size_t index;

	/* The orphans are among them. */
	text[0] = '\0';
	for (index = 0; index < fixture->ctx.script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&fixture->ctx.script->statements, index);
		if (index != 0)
			strcat(text, ",");
		if (statement->kind == LK_STATEMENT_ASSIGN)
			strcat(text, statement->name);
		else if (statement->kind == LK_STATEMENT_ASSERT)
			strcat(text, "ASSERT");
		else
			strcat(text, statement->output->name);
	}
}

/* Writes the members of an output section as "file(section)", in order; "?" when there is no such section. */
static void
members_text(
	const struct fixture *fixture,
	const char *name,
	char *text)
{
	const struct lk_output_section *output;
	const struct lk_input_section *input;
	size_t index;

	/* The members in their order. */
	text[0] = '\0';
	output = output_named(fixture, name);
	if (output == NULL) {
		strcpy(text, "?");
		return;
	}
	for (index = 0; index < output->members.count; index++) {
		input = *(struct lk_input_section **)zc_vec_at(&output->members, index);
		if (index != 0)
			strcat(text, ",");
		strcat(text, input->file->name);
		strcat(text, "(");
		strcat(text, input->section->name);
		strcat(text, ")");
	}
}

/* Checks that no input description holds the linker's table section. */
static void
check_table_gone(
	const struct fixture *fixture)
{
	const struct lk_statement *section;
	const struct lk_statement *statement;
	const struct lk_input_section *input;
	size_t index;
	size_t other;
	size_t member;
	unsigned long held;

	/* Every member of every input description of every output section. */
	held = 0;
	for (index = 0; index < fixture->ctx.script->statements.count; index++) {
		section = *(struct lk_statement **)zc_vec_at(&fixture->ctx.script->statements, index);
		if (section->kind != LK_STATEMENT_OUTPUT && section->kind != LK_STATEMENT_ORPHAN)
			continue;
		for (other = 0; other < section->output->statements.count; other++) {
			statement = *(struct lk_statement **)zc_vec_at(&section->output->statements, other);
			if (statement->kind != LK_STATEMENT_INPUT)
				continue;
			for (member = 0; member < statement->members.count; member++) {
				input = *(struct lk_input_section **)zc_vec_at(&statement->members, member);
				if (input == fixture->ctx.script_got)
					held++;
			}
		}
	}
	CHECK_U64(held, 0);
}

/* Returns the output section of a name, or NULL. */
static const struct lk_output_section *
output_named(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_output_section *output;
	size_t index;
	int status;

	/* The names are unique. */
	for (index = 0; index < fixture->ctx.outputs.count; index++) {
		output = *(struct lk_output_section **)zc_vec_at(&fixture->ctx.outputs, index);
		status = strcmp(output->name, name);
		if (status == 0)
			return output;
	}

	/* None. */
	return NULL;
}

/* Checks the description of an output section. */
static void
check_output(
	const struct fixture *fixture,
	const char *name,
	uint32_t type,
	uint64_t flags,
	enum lk_section_rank rank,
	size_t members)
{
	const struct lk_output_section *output;

	/* The section must be there. */
	output = output_named(fixture, name);
	CHECK(output != NULL);
	if (output == NULL)
		return;
	CHECK_U64(output->type, type);
	CHECK_U64(output->flags, flags);
	CHECK_U64(output->rank, rank);
	CHECK_U64(output->members.count, members);
}

/* Links one object with a script and checks the order of the statements after the orphans were placed. */
static void
check_orders(
	const char *script,
	struct zc_obj *object,
	const char *statements)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[1024];
	int status;

	/* One link up to the sections. */
	start(&fixture, script);
	objects[0] = object;
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	if (status == 0) {
		statements_text(&fixture, text);
		CHECK_STR(text, statements);
	}
	stop(&fixture);
}

/* The descriptions take their sections in the order of the inputs; the rest go to orphans; unallocated sections and /DISCARD/ go. */
static void
test_matching(
	void)
{
	static const char script[] =
		"SECTIONS {\n"
		"  .text : { *(.text.entry) *(.text*) }\n"
		"  .data : { *(.data*) *(.got*) }\n"
		"  .bss (NOLOAD) : { *(.bss*) *(COMMON) }\n"
		"  /DISCARD/ : { *(.junk) }\n"
		"}\n";
	struct fixture fixture;
	struct zc_obj *objects[2];
	const struct lk_input_section *input;
	const struct lk_symbol *symbol;
	const struct lk_file *file;
	char text[1024];
	uint32_t text_index;
	int status;

	/* Two objects with every kind of section, a common symbol and a use of the table's name. */
	objects[0] = new_object(&zc_target_x86_64);
	text_index = add_code(objects[0], ".text");
	add_code(objects[0], ".text.entry");
	add_readonly(objects[0], ".rodata");
	add_data(objects[0], ".data");
	add_bss(objects[0], ".bss");
	add_readonly(objects[0], ".junk");
	add_section(objects[0], ".comment", ZC_SHT_PROGBITS, 0, 1, 4, 1);
	add_global(objects[0], "_start", ZC_STT_NOTYPE, text_index, 0);
	objects[1] = new_object(&zc_target_x86_64);
	add_code(objects[1], ".text");
	add_data(objects[1], ".data");
	add_common(objects[1], "c", 4, 4);
	add_reference(objects[1], "_GLOBAL_OFFSET_TABLE_", ZC_STB_GLOBAL);

	/* The sections and their members. */
	start(&fixture, script);
	fixture.options.entry = "_start";
	status = run(&fixture, objects, NULL, 2, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	outputs_text(&fixture, text);
	CHECK_STR(text, ".text,.rodata,.data,.bss");
	members_text(&fixture, ".text", text);
	CHECK_STR(text, "a.o(.text.entry),a.o(.text),b.o(.text)");
	members_text(&fixture, ".rodata", text);
	CHECK_STR(text, "a.o(.rodata)");
	members_text(&fixture, ".data", text);
	CHECK_STR(text, "a.o(.data),b.o(.data),<common>(.got)");
	members_text(&fixture, ".bss", text);
	CHECK_STR(text, "a.o(.bss),<common>(.bss)");
	check_output(&fixture, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_TEXT, 3);
	check_output(&fixture, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_RODATA, 1);
	check_output(&fixture, ".data", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_DATA, 3);
	check_output(&fixture, ".bss", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_BSS, 2);
	CHECK_U64(output_named(&fixture, ".text")->align, 4);

	/* The discarded sections have no output. */
	file = *(struct lk_file **)zc_vec_at(&fixture.ctx.files, 1);
	input = &file->sections[6];
	CHECK_STR(input->section->name, ".junk");
	CHECK_I64(input->discarded, 1);
	CHECK(input->output == NULL);
	input = &file->sections[7];
	CHECK_STR(input->section->name, ".comment");
	CHECK_I64(input->discarded, 1);
	CHECK(input->output == NULL);

	/* The table's name is the start of the linker's table section. */
	symbol = lk_symbol_lookup(&fixture.ctx, "_GLOBAL_OFFSET_TABLE_");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->state, LK_SYM_DEFINED);
		CHECK(symbol->section == fixture.ctx.script_got);
		CHECK_U64(symbol->visibility, ZC_STV_HIDDEN);
	}
	stop(&fixture);
	free_objects(objects, 2);
}

/* Within one description the members are in the order of the inputs, whatever the order of the patterns. */
static void
test_pattern_order(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* .a comes first in the input, .b first in the pattern. */
	objects[0] = new_object(&zc_target_x86_64);
	add_data(objects[0], ".a");
	add_data(objects[0], ".b");
	start(&fixture, "SECTIONS { .x : { *(.b .a) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".x", text);
	CHECK_STR(text, "a.o(.a),a.o(.b)");
	stop(&fixture);
	free_objects(objects, 1);
}

/* The first description that matches takes the section. */
static void
test_first_match(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* .t* matches both, but .t.a is already gone. */
	objects[0] = new_object(&zc_target_x86_64);
	add_data(objects[0], ".t.b");
	add_data(objects[0], ".t.a");
	start(&fixture, "SECTIONS { .x : { *(.t.a) } .y : { *(.t*) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".x", text);
	CHECK_STR(text, "a.o(.t.a)");
	members_text(&fixture, ".y", text);
	CHECK_STR(text, "a.o(.t.b)");
	stop(&fixture);
	free_objects(objects, 1);
}

/* File patterns match the whole name or a member's name, and EXCLUDE_FILE leaves files out. */
static void
test_file_patterns(
	void)
{
	static const char *const names[] = { "libq.a(m.o)", "n.o", "libq.a(n.o)", "p.o" };
	struct fixture fixture;
	struct zc_obj *objects[4];
	char text[512];
	size_t index;
	int status;

	/* One section .d in each. */
	for (index = 0; index < 4; index++) {
		objects[index] = new_object(&zc_target_x86_64);
		add_data(objects[index], ".d");
	}
	start(&fixture, "SECTIONS { .x : { m.o(.d) } .y : { *(EXCLUDE_FILE(*n.o) .d) } .z : { *(.d) } }\n");
	status = run(&fixture, objects, names, 4, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".x", text);
	CHECK_STR(text, "libq.a(m.o)(.d)");
	members_text(&fixture, ".y", text);
	CHECK_STR(text, "p.o(.d)");
	members_text(&fixture, ".z", text);
	CHECK_STR(text, "n.o(.d),libq.a(n.o)(.d)");
	stop(&fixture);

	/* A quoted whole name; a pattern of the archive's name alone matches no member. */
	start(&fixture, "SECTIONS { .x : { \"libq.a(m.o)\"(.d) } .y : { *q.a(.d) } .z : { *(.d) } }\n");
	status = run(&fixture, objects, names, 4, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".x", text);
	CHECK_STR(text, "libq.a(m.o)(.d)");
	members_text(&fixture, ".y", text);
	CHECK_STR(text, "");
	members_text(&fixture, ".z", text);
	CHECK_STR(text, "n.o(.d),libq.a(n.o)(.d),p.o(.d)");
	stop(&fixture);
	free_objects(objects, 4);
}

/* The linker's own COMMON block answers only to the file pattern "*", which EXCLUDE_FILE cannot narrow. */
static void
test_linker_file(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* A common symbol and nothing else. */
	objects[0] = new_object(&zc_target_x86_64);
	add_common(objects[0], "c", 4, 4);
	start(&fixture, "SECTIONS { .x : { a.o(COMMON) <common>(COMMON) } .y : { *(EXCLUDE_FILE(*) COMMON) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".x", text);
	CHECK_STR(text, "");
	members_text(&fixture, ".y", text);
	CHECK_STR(text, "<common>(.bss)");
	stop(&fixture);
	free_objects(objects, 1);
}

/* Orphans are put after the last section of their kind, past the symbols that end it. */
static void
test_orphans(
	void)
{
	struct zc_obj *object;
	struct zc_obj *objects[1];

	/* The .got orphan is in every link and is placed too, so each order below names it. */
	object = new_object(&zc_target_x86_64);
	add_code(object, ".text");
	add_data(object, ".data");
	add_bss(object, ".bss");
	add_code(object, ".tx");
	add_readonly(object, ".rodata");
	add_readonly(object, ".foo");
	add_data(object, ".rw");
	add_bss(object, ".nb");
	check_orders("SECTIONS { .text : { *(.text) } x = .; .data : { *(.data) } y = .; .bss : { *(.bss) } }\n",
		object, ".text,x,.tx,.rodata,.foo,.got,.data,y,.rw,.bss,.nb");
	objects[0] = object;
	free_objects(objects, 1);

	/* A read-only orphan goes after the ASSERT when nothing follows. */
	object = new_object(&zc_target_x86_64);
	add_code(object, ".text");
	add_readonly(object, ".rodata");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } x = .; ASSERT(1, \"m\") }\n", object, ".text,x,ASSERT,.rodata");
	objects[0] = object;
	free_objects(objects, 1);

	/* It stays before a move of the location counter, and /DISCARD/ is not a section to stop at. */
	object = new_object(&zc_target_x86_64);
	add_code(object, ".text");
	add_data(object, ".data");
	add_readonly(object, ".rodata");
	check_orders("SECTIONS { .text : { *(.text) } . = 0x9000; .data : { *(.data) *(.got) } }\n", object, ".text,.rodata,.,.data");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } x = .; /DISCARD/ : { *(.junk) } }\n", object, ".text,x,/DISCARD/,.rodata,.data");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } /DISCARD/ : { *(.junk) } .data : { *(.data) } }\n", object, ".text,/DISCARD/,.rodata,.data");
	objects[0] = object;
	free_objects(objects, 1);

	/* Without any section of a kind to follow, the orphans go after everything, never before the first address. */
	object = new_object(&zc_target_x86_64);
	add_code(object, ".text");
	add_data(object, ".data");
	check_orders("SECTIONS { . = 0x1000; x = .; }\n", object, ".,x,.text,.got,.data");
	objects[0] = object;
	free_objects(objects, 1);
}

/* Two orphan input sections of one name join one output section. */
static void
test_orphans_of_one_name(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[2];
	char text[256];
	int status;

	/* Each of the two objects has its own .tx. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_code(objects[0], ".tx");
	objects[1] = new_object(&zc_target_x86_64);
	add_code(objects[1], ".tx");
	start(&fixture, "SECTIONS { .text : { *(.text) } }\n");
	status = run(&fixture, objects, NULL, 2, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	statements_text(&fixture, text);
	CHECK_STR(text, ".text,.tx,.got");
	members_text(&fixture, ".tx", text);
	CHECK_STR(text, "a.o(.tx),b.o(.tx)");
	stop(&fixture);
	free_objects(objects, 2);
}

/* An orphan follows the nearest kind the script has, and a section without members is of no kind. */
static void
test_orphan_kinds(
	void)
{
	struct zc_obj *objects[1];

	/* Code with no code to follow goes after the read-only data. */
	objects[0] = new_object(&zc_target_x86_64);
	add_readonly(objects[0], ".rodata");
	add_data(objects[0], ".data");
	add_code(objects[0], ".tx");
	check_orders("SECTIONS { .rodata : { *(.rodata) } .data : { *(.data) *(.got) } }\n", objects[0], ".rodata,.tx,.data");
	free_objects(objects, 1);

	/* Writable data with none to follow goes after a table by name, else after the code. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_bss(objects[0], ".bss");
	add_data(objects[0], ".rw");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } .bss : { *(.bss) } }\n", objects[0], ".text,.rw,.bss");
	check_orders("SECTIONS { .text : { *(.text) } .got : { *(.got) } .bss : { *(.bss) } }\n", objects[0], ".text,.got,.rw,.bss");
	free_objects(objects, 1);

	/* The read-only data is followed before the code is. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_readonly(objects[0], ".rodata");
	add_bss(objects[0], ".bss");
	add_data(objects[0], ".rw");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } .rodata : { *(.rodata) } .bss : { *(.bss) } }\n", objects[0], ".text,.rodata,.rw,.bss");
	free_objects(objects, 1);

	/* Zero-filled data goes after the writable data, else after whatever the script has, down to the code. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_data(objects[0], ".data");
	add_bss(objects[0], ".nb");
	check_orders("SECTIONS { .data : { *(.data) *(.got) } .text : { *(.text) } }\n", objects[0], ".data,.nb,.text");
	free_objects(objects, 1);
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_bss(objects[0], ".nb");
	check_orders("SECTIONS { .text : { *(.text) *(.got) } . = 0x9000; }\n", objects[0], ".text,.nb,.");
	free_objects(objects, 1);

	/* A section of the script without members does not draw the orphans to it. */
	objects[0] = new_object(&zc_target_x86_64);
	add_data(objects[0], ".data");
	add_data(objects[0], ".rw");
	add_code(objects[0], ".text");
	check_orders("SECTIONS { .data : { *(.data) } .text : { *(.text) *(.got) } .e : { . += 8; } }\n", objects[0], ".data,.rw,.text,.e");
	free_objects(objects, 1);
}

/* The output's flags say only how its memory is used. */
static void
test_output_flags(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	int status;

	/* A string section, which may be merged, and an ordinary one. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".rodata.str1.1", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_MERGE | ZC_SHF_STRINGS, 1, 4, 1);
	add_readonly(objects[0], ".rodata");
	start(&fixture, "SECTIONS { .rodata : { *(.rodata*) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	check_output(&fixture, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_RODATA, 2);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A COMDAT group's second copy is not placed, and the group flag stays with the input. */
static void
test_group(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[2];
	char text[256];
	int status;

	/* Two objects with the same group. */
	objects[0] = comdat_object("f");
	objects[1] = comdat_object("f");
	start(&fixture, "SECTIONS { .text : { *(.text*) } }\n");
	status = run(&fixture, objects, NULL, 2, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".text", text);
	CHECK_STR(text, "a.o(.text.f)");
	check_output(&fixture, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, LK_RANK_TEXT, 1);
	stop(&fixture);
	free_objects(objects, 2);
}

/* The global offset table's orphan goes after the read-only data, or after the data when the script has PHDRS. */
static void
test_orphan_got(
	void)
{
	static const char plain[] = "SECTIONS { .text : { *(.text) } .rodata : { *(.rodata) } .data : { *(.data) } }\n";
	static const char with_phdrs[] =
		"PHDRS { text PT_LOAD; data PT_LOAD; }\n"
		"SECTIONS { .text : { *(.text) } :text .rodata : { *(.rodata) } .data : { *(.data) } :data }\n";
	static const char *const scripts[] = { plain, with_phdrs };
	static const char *const orders[] = { ".text,.rodata,.got,.data", ".text,.rodata,.data,.got" };
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t text_index;
	uint32_t data_symbol;
	char text[256];
	size_t index;
	int status;

	/* x86_64: the order of the statements alone. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_readonly(objects[0], ".rodata");
	add_data(objects[0], ".data");
	check_orders(plain, objects[0], orders[0]);
	check_orders(with_phdrs, objects[0], orders[1]);
	free_objects(objects, 1);

	/* arm64: a page and offset pair reaches a slot, so the table stays and has one slot. */
	for (index = 0; index < 2; index++) {
		objects[0] = new_object(&zc_target_arm64);
		text_index = add_code(objects[0], ".text");
		add_readonly(objects[0], ".rodata");
		add_data(objects[0], ".data");
		data_symbol = add_reference(objects[0], "w", ZC_STB_WEAK);
		zc_obj_add_reloc(objects[0], text_index, 0, ZC_R_AARCH64_ADR_GOT_PAGE, data_symbol, 0);
		zc_obj_add_reloc(objects[0], text_index, 4, ZC_R_AARCH64_LD64_GOT_LO12_NC, data_symbol, 0);
		start(&fixture, scripts[index]);
		fixture.options.target = &zc_target_arm64;
		status = run(&fixture, objects, NULL, 1, STAGE_GOT);
		CHECK_I64(status, 0);
		outputs_text(&fixture, text);
		CHECK_STR(text, orders[index]);
		CHECK_U64(fixture.ctx.script_got->section->size, 8);
		stop(&fixture);
		free_objects(objects, 1);
	}
}

/* An orphan whose name a script section has joins that section after its statements. */
static void
test_same_name(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_statement *statement;
	const struct lk_statement *inner;
	char text[256];
	int status;

	/* .rodata stays outside the pattern of .rodata : { *(.rodata.x) ... }. */
	objects[0] = new_object(&zc_target_x86_64);
	add_readonly(objects[0], ".rodata.x");
	add_readonly(objects[0], ".rodata");
	start(&fixture, "SECTIONS { .rodata : { *(.rodata.x) e = .; } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	statements_text(&fixture, text);
	CHECK_STR(text, ".rodata,.got");
	outputs_text(&fixture, text);
	CHECK_STR(text, ".rodata,.got");
	members_text(&fixture, ".rodata", text);
	CHECK_STR(text, "a.o(.rodata.x),a.o(.rodata)");
	statement = *(struct lk_statement **)zc_vec_at(&fixture.ctx.script->statements, 0);
	CHECK_U64(statement->output->statements.count, 3);
	inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, 1);
	CHECK_I64(inner->kind, LK_STATEMENT_ASSIGN);
	inner = *(struct lk_statement **)zc_vec_at(&statement->output->statements, 2);
	CHECK_I64(inner->kind, LK_STATEMENT_INPUT);
	stop(&fixture);

	/* The COMMON block is .bss and joins the script's .bss. */
	free_objects(objects, 1);
	objects[0] = new_object(&zc_target_x86_64);
	add_bss(objects[0], ".bss.x");
	add_common(objects[0], "c", 4, 4);
	start(&fixture, "SECTIONS { .bss (NOLOAD) : { *(.bss.x) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	members_text(&fixture, ".bss", text);
	CHECK_STR(text, "a.o(.bss.x),<common>(.bss)");
	stop(&fixture);
	free_objects(objects, 1);
}

/* A script section without members is made, writable, and NOBITS only with NOLOAD. */
static void
test_empty_sections(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* Only code in the inputs. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	start(&fixture, "SECTIONS { .e : { x = .; } .s (NOLOAD) : { . += 16; } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	outputs_text(&fixture, text);
	CHECK_STR(text, ".e,.s,.text,.got");
	check_output(&fixture, ".e", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_DATA, 0);
	check_output(&fixture, ".s", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_BSS, 0);
	CHECK_U64(output_named(&fixture, ".e")->align, 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A NOLOAD section refuses bytes and relocations, and takes zeros. */
static void
test_noload(
	void)
{
	static const char script[] = "SECTIONS { .d (NOLOAD) : { *(.d) } }\n";
	static const char orphan_script[] = "SECTIONS { .d (NOLOAD) : { *(.d.x) } }\n";
	static const char refused[] = "a.o(.d): contents in the NOLOAD section `.d' would be lost";
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t index;
	uint32_t symbol;
	int status;

	/* Bytes that are not zero. */
	objects[0] = new_object(&zc_target_x86_64);
	add_data(objects[0], ".d");
	start(&fixture, script);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, refused), 1);
	stop(&fixture);

	/* The same as an orphan of the section's name. */
	start(&fixture, orphan_script);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, refused), 1);
	stop(&fixture);
	free_objects(objects, 1);

	/* Zeros are taken. */
	objects[0] = new_object(&zc_target_x86_64);
	add_zeros(objects[0], ".d", 8);
	start(&fixture, script);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	check_output(&fixture, ".d", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_BSS, 1);
	stop(&fixture);
	free_objects(objects, 1);

	/* Zeros that a relocation would change are not. */
	objects[0] = new_object(&zc_target_x86_64);
	index = add_zeros(objects[0], ".d", 8);
	symbol = add_reference(objects[0], "w", ZC_STB_WEAK);
	refer(objects[0], index, 0, ZC_R_X86_64_PC32, symbol);
	start(&fixture, script);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, refused), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A plain assignment wins over the inputs' definitions and their common symbols. */
static void
test_assignments(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_symbol *symbol;
	const struct lk_input_section *common;
	uint32_t index;
	int status;

	/* A definition and a common symbol of the names the script assigns. */
	objects[0] = new_object(&zc_target_x86_64);
	index = add_data(objects[0], ".data");
	add_global(objects[0], "v", ZC_STT_OBJECT, index, 0);
	add_common(objects[0], "c", 4, 4);
	start(&fixture, "v = 1;\nSECTIONS { c = 1; .data : { *(.data) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "v");
	CHECK(symbol != NULL);
	if (symbol != NULL) {
		CHECK_I64(symbol->state, LK_SYM_SYNTHETIC);
		CHECK_I64(symbol->script_defined, 1);
		CHECK(symbol->section == NULL);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->type, ZC_STT_NOTYPE);
		CHECK_U64(symbol->visibility, ZC_STV_DEFAULT);
	}
	symbol = lk_symbol_lookup(&fixture.ctx, "c");
	CHECK(symbol != NULL);
	if (symbol != NULL)
		CHECK_I64(symbol->state, LK_SYM_SYNTHETIC);

	/* No space was taken for c, so the block is empty and left out. */
	common = &fixture.ctx.script_got->file->sections[1];
	CHECK_U64(common->section->size, 0);
	CHECK_I64(common->discarded, 1);
	CHECK(common->output == NULL);
	CHECK(output_named(&fixture, ".bss") == NULL);
	stop(&fixture);
	free_objects(objects, 1);
}

/* PROVIDE gives a name only when it is wanted and nothing defines it; HIDDEN hides. */
static void
test_provide(
	void)
{
	static const char script[] =
		"PROVIDE(a1 = 1);\n"
		"PROVIDE(b1 = 1);\n"
		"PROVIDE(c1 = 1);\n"
		"PROVIDE(d1 = 1);\n"
		"PROVIDE(e1 = 1);\n"
		"e1 = 2;\n"
		"PROVIDE(f1 = 1);\n"
		"PROVIDE(f1 = 2);\n"
		"used = d1;\n"
		"HIDDEN(h = 1);\n"
		"PROVIDE_HIDDEN(p = 1);\n"
		"SECTIONS { .text : { *(.text) } }\n";
	static const char *const provided[] = { "a1", "b1", "c1", "d1", "e1", "f1", "f1", "p" };
	static const int lost[] = { 1, 0, 1, 0, 1, 0, 1, 0 };
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_statement *statement;
	const struct lk_symbol *symbol;
	uint32_t index;
	size_t position;
	size_t count;
	int status;

	/* b1, e1, f1 and p are wanted by the object, which defines c1. */
	objects[0] = new_object(&zc_target_x86_64);
	index = add_code(objects[0], ".text");
	add_global(objects[0], "c1", ZC_STT_NOTYPE, index, 0);
	add_reference(objects[0], "b1", ZC_STB_GLOBAL);
	add_reference(objects[0], "e1", ZC_STB_GLOBAL);
	add_reference(objects[0], "f1", ZC_STB_WEAK);
	add_reference(objects[0], "p", ZC_STB_GLOBAL);
	start(&fixture, script);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);

	/* The PROVIDEs in the order written, and which of them lost. */
	count = 0;
	for (position = 0; position < fixture.ctx.script->statements.count; position++) {
		statement = *(struct lk_statement **)zc_vec_at(&fixture.ctx.script->statements, position);
		if (statement->kind != LK_STATEMENT_ASSIGN || statement->provide == 0)
			continue;
		CHECK(count < ZC_COUNTOF(provided));
		if (count < ZC_COUNTOF(provided)) {
			CHECK_STR(statement->name, provided[count]);
			CHECK_I64(statement->inactive, lost[count]);
		}
		count++;
	}
	CHECK_U64(count, ZC_COUNTOF(provided));

	/* A PROVIDE nothing wants makes no name; the ones that won are the script's. */
	CHECK(lk_symbol_lookup(&fixture.ctx, "a1") == NULL);
	symbol = lk_symbol_lookup(&fixture.ctx, "c1");
	CHECK(symbol != NULL && symbol->state == LK_SYM_DEFINED);
	symbol = lk_symbol_lookup(&fixture.ctx, "d1");
	CHECK(symbol != NULL && symbol->script_defined != 0);
	symbol = lk_symbol_lookup(&fixture.ctx, "f1");
	CHECK(symbol != NULL && symbol->state == LK_SYM_SYNTHETIC);

	/* HIDDEN and PROVIDE_HIDDEN keep the names inside. */
	symbol = lk_symbol_lookup(&fixture.ctx, "h");
	CHECK(symbol != NULL && symbol->visibility == ZC_STV_HIDDEN);
	symbol = lk_symbol_lookup(&fixture.ctx, "p");
	CHECK(symbol != NULL && symbol->visibility == ZC_STV_HIDDEN);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A name an expression uses and the script does not assign is looked for in the archives. */
static void
test_archive(
	void)
{
	static const char *const defines[] = { "far", "other" };
	struct fixture fixture;
	struct zc_obj *object;
	struct zc_obj *member;
	const struct lk_symbol *symbol;
	struct lk_input inputs[2];
	struct zc_buf archive;
	struct zc_buf image;
	struct zc_diag diag;
	FILE *file;
	char header[80];
	char path[64];
	uint32_t index;
	size_t round;
	size_t written;
	int status;

	/* First an archive whose member defines far, then one whose member does not. */
	for (round = 0; round < 2; round++) {
		member = new_object(&zc_target_x86_64);
		index = add_data(member, ".data");
		add_global(member, defines[round], ZC_STT_OBJECT, index, 0);
		zc_buf_init(&image);
		zc_diag_init(&diag, "ld", stderr);
		status = zc_elf_write_rel(member, &image, &diag);
		CHECK_I64(status, 0);
		free_objects(&member, 1);

		/* The archive: the magic, one header of 60 bytes, the member. */
		zc_buf_init(&archive);
		zc_buf_append(&archive, "!<arch>\n", 8);
		sprintf(header, "%-16s%-12s%-6s%-6s%-8s%-10lu`\n", "m.o/", "0", "0", "0", "100644", (unsigned long)image.length);
		zc_buf_append(&archive, header, 60);
		zc_buf_append(&archive, image.data, image.length);
		if ((image.length & 1U) != 0)
			zc_buf_putc(&archive, '\n');

		/* A temporary file that is read by its descriptor and goes away when closed. */
		file = tmpfile();
		CHECK(file != NULL);
		written = fwrite(archive.data, 1, archive.length, file);
		CHECK_U64(written, archive.length);
		fflush(file);
		sprintf(path, "/proc/self/fd/%d", fileno(file));
		zc_buf_free(&archive);
		zc_buf_free(&image);

		/* The object refers to nothing; only the script names far. */
		object = new_object(&zc_target_x86_64);
		add_code(object, ".text");
		start(&fixture, "end = far + 1;\nSECTIONS { .text : { *(.text) } }\n");
		status = lk_ctx_init(&fixture.ctx, &fixture.options, &fixture.diag);
		fixture.started = 1;
		CHECK_I64(status, 0);
		memset(inputs, 0, sizeof(inputs));
		inputs[0].object = object;
		inputs[0].name = "a.o";
		inputs[1].path = path;
		status = lk_load_inputs(&fixture.ctx, inputs, 2);
		CHECK_I64(status, 0);
		status = finish(&fixture, STAGE_ASSIGN);
		CHECK_I64(status, 0);
		symbol = lk_symbol_lookup(&fixture.ctx, "far");
		CHECK(symbol != NULL);
		if (symbol != NULL && round == 0)
			CHECK_I64(symbol->state, LK_SYM_DEFINED);
		if (symbol != NULL && round == 1)
			CHECK_I64(symbol->state, LK_SYM_UNDEFINED);
		stop(&fixture);
		free_objects(&object, 1);
		fclose(file);
	}
}

/* The entry is the -e name, else the script's ENTRY, else the default. */
static void
test_entry(
	void)
{
	static const char with_entry[] = "ENTRY(go)\nSECTIONS { .text : { *(.text) } }\n";
	static const char without_entry[] = "SECTIONS { .text : { *(.text) } }\n";
	struct fixture fixture;
	struct zc_obj *objects[1];
	const char *name;
	uint32_t index;
	int status;

	/* Both names are defined. */
	objects[0] = new_object(&zc_target_x86_64);
	index = add_code(objects[0], ".text");
	add_global(objects[0], "go", ZC_STT_NOTYPE, index, 0);
	add_global(objects[0], "_start", ZC_STT_NOTYPE, index, 4);

	/* ENTRY over the default. */
	start(&fixture, with_entry);
	fixture.options.entry = "_start";
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	name = lk_entry_name(&fixture.ctx);
	CHECK_STR(name, "go");

	/* -e over ENTRY. */
	fixture.options.entry_given = 1;
	name = lk_entry_name(&fixture.ctx);
	CHECK_STR(name, "_start");
	stop(&fixture);

	/* Without ENTRY the default stands, and may be none. */
	start(&fixture, without_entry);
	fixture.options.entry = "_start";
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	name = lk_entry_name(&fixture.ctx);
	CHECK_STR(name, "_start");
	stop(&fixture);
	start(&fixture, without_entry);
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	name = lk_entry_name(&fixture.ctx);
	CHECK(name == NULL);
	stop(&fixture);
	free_objects(objects, 1);

	/* The script's entry must be defined. */
	objects[0] = new_object(&zc_target_x86_64);
	index = add_code(objects[0], ".text");
	add_global(objects[0], "_start", ZC_STT_NOTYPE, index, 4);
	start(&fixture, with_entry);
	fixture.options.entry = "_start";
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "entry symbol `go' not defined"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* The table takes one slot for each name that cannot be reached directly: the script's and the weak undefined one. */
static void
test_got_size(
	void)
{
	static const unsigned char code[] = {
		0x48, 0x8b, 0x05, 0, 0, 0, 0,
		0x48, 0x8b, 0x05, 0, 0, 0, 0,
		0x48, 0x8b, 0x05, 0, 0, 0, 0
	};
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	struct lk_output_section *output;
	uint32_t text_index;
	uint32_t data_index;
	uint32_t symbol;
	uint64_t address;
	int status;

	/* Three loads: of an object's own name, of the script's and of a weak one. */
	objects[0] = new_object(&zc_target_x86_64);
	text_index = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(objects[0], text_index);
	zc_buf_append(&section->data, code, sizeof(code));
	section->size = sizeof(code);
	data_index = add_data(objects[0], ".data");
	symbol = add_global(objects[0], "var", ZC_STT_OBJECT, data_index, 0);
	refer(objects[0], text_index, 3, ZC_R_X86_64_REX_GOTPCRELX, symbol);
	symbol = add_reference(objects[0], "s", ZC_STB_GLOBAL);
	refer(objects[0], text_index, 10, ZC_R_X86_64_REX_GOTPCRELX, symbol);
	symbol = add_reference(objects[0], "w", ZC_STB_WEAK);
	refer(objects[0], text_index, 17, ZC_R_X86_64_REX_GOTPCRELX, symbol);
	start(&fixture, "s = 0x200000;\nSECTIONS { .text : { *(.text) } .data : { *(.data*) *(.got*) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.got.count, 2);
	CHECK_U64(fixture.ctx.script_got->section->size, 0x10);
	CHECK_U64(fixture.ctx.script_got->section->align, 8);
	output = fixture.ctx.script_got->output;
	CHECK(output != NULL);
	if (output != NULL) {
		CHECK_STR(output->name, ".data");
		CHECK_U64(output->align, 8);

		/* The addresses of the slots are where the script puts the section. */
		output->address = 0x5000;
		fixture.ctx.script_got->offset = 0x20;
		address = lk_got_address(&fixture.ctx);
		CHECK_U64(address, 0x5020);
		address = lk_got_slot_address(&fixture.ctx, 1);
		CHECK_U64(address, 0x5028);
	}
	stop(&fixture);
	free_objects(objects, 1);
}

/* A link that needs no slot takes the table out of its section. */
static void
test_got_unneeded(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* Code and data with no relocation. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_readonly(objects[0], ".rodata");
	add_data(objects[0], ".data");
	add_bss(objects[0], ".bss");
	start(&fixture, "SECTIONS { .text : { *(.text) } .data : { *(.data*) *(.got*) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	CHECK(fixture.ctx.script_got->output == NULL);
	members_text(&fixture, ".data", text);
	CHECK_STR(text, "a.o(.data)");
	CHECK_U64(output_named(&fixture, ".data")->align, 4);
	stop(&fixture);

	/* As an orphan its section is left without members, as it was described. */
	start(&fixture, "SECTIONS { .text : { *(.text) } .rodata : { *(.rodata) } .data : { *(.data) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	check_output(&fixture, ".got", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_GOT, 0);
	CHECK_U64(output_named(&fixture, ".got")->align, 1);
	check_table_gone(&fixture);
	stop(&fixture);

	/* A read-only section that had it is read-only again. */
	start(&fixture, "SECTIONS { .text : { *(.text) } .rodata : { *(.rodata) *(.got) } .data : { *(.data) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	check_output(&fixture, ".rodata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, LK_RANK_RODATA, 1);
	check_table_gone(&fixture);
	stop(&fixture);

	/* A zero-filled one is zero-filled again. */
	start(&fixture, "SECTIONS { .text : { *(.text) } .b : { *(.bss) *(.got) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	check_output(&fixture, ".b", ZC_SHT_NOBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE, LK_RANK_BSS, 1);
	check_table_gone(&fixture);
	stop(&fixture);
	free_objects(objects, 1);
}

/* Naming the table keeps it, even without a slot. */
static void
test_got_named(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char text[256];
	int status;

	/* Only the name of the table's start. */
	objects[0] = new_object(&zc_target_x86_64);
	add_code(objects[0], ".text");
	add_data(objects[0], ".data");
	add_reference(objects[0], "_GLOBAL_OFFSET_TABLE_", ZC_STB_GLOBAL);
	start(&fixture, "SECTIONS { .text : { *(.text) } .data : { *(.data*) *(.got*) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	CHECK(fixture.ctx.script_got->output != NULL);
	CHECK_U64(fixture.ctx.script_got->section->size, 0);
	CHECK_U64(fixture.ctx.script_got->section->align, 8);
	members_text(&fixture, ".data", text);
	CHECK_STR(text, "a.o(.data),<common>(.got)");
	CHECK_U64(output_named(&fixture, ".data")->align, 8);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A load of an absolute value keeps its slot, as the script may put the code out of reach of it. */
static void
test_got_absolute(
	void)
{
	static const unsigned char code[] = { 0x48, 0x8b, 0x05, 0, 0, 0, 0 };
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	uint32_t text_index;
	uint32_t symbol;
	int status;

	/* One load of an absolute symbol of the object. */
	objects[0] = new_object(&zc_target_x86_64);
	text_index = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(objects[0], text_index);
	zc_buf_append(&section->data, code, sizeof(code));
	section->size = sizeof(code);
	symbol = add_global(objects[0], "absolute", ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x200000);
	refer(objects[0], text_index, 3, ZC_R_X86_64_REX_GOTPCRELX, symbol);
	start(&fixture, "SECTIONS { .text : { *(.text) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, 0);
	CHECK_U64(fixture.ctx.got.count, 1);
	CHECK_U64(fixture.ctx.script_got->section->size, 8);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A table that is needed cannot be discarded or zero-filled, and no procedure linkage table can be made. */
static void
test_got_refused(
	void)
{
	static const char *const scripts[] = {
		"SECTIONS { .text : { *(.text) } /DISCARD/ : { *(.got*) } }\n",
		"SECTIONS { .text : { *(.text) } .g (NOLOAD) : { *(.got) } }\n"
	};
	static const char *const messages[] = {
		"the linker script discards the global offset table, which the output needs",
		"the linker script puts the global offset table in a NOLOAD section"
	};
	static const unsigned char code[] = { 0x48, 0x8b, 0x05, 0, 0, 0, 0 };
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	struct lk_plt_entry *entry;
	uint32_t text_index;
	uint32_t symbol;
	size_t index;
	int status;

	/* A load of a weak undefined name, which needs a slot. */
	objects[0] = new_object(&zc_target_x86_64);
	text_index = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	section = zc_obj_section_at(objects[0], text_index);
	zc_buf_append(&section->data, code, sizeof(code));
	section->size = sizeof(code);
	symbol = add_reference(objects[0], "w", ZC_STB_WEAK);
	refer(objects[0], text_index, 3, ZC_R_X86_64_REX_GOTPCRELX, symbol);
	for (index = 0; index < 2; index++) {
		start(&fixture, scripts[index]);
		status = run(&fixture, objects, NULL, 1, STAGE_GOT);
		CHECK_I64(status, -1);
		CHECK_I64(said(&fixture, messages[index]), 1);
		stop(&fixture);
	}

	/* A procedure linkage table entry, as an indirect function would take. */
	start(&fixture, "SECTIONS { .text : { *(.text) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
	CHECK_I64(status, 0);
	entry = zc_vec_push(&fixture.ctx.plt);
	entry->symbol = NULL;
	lk_got_prepare(&fixture.ctx);
	CHECK_I64(said(&fixture, "the linker script is used for an output that needs a procedure linkage table"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* "__start_X" and "__stop_X" stay only when an output section is named X. */
static void
test_bounds(
	void)
{
	static const char renamed[] = "SECTIONS { .rodata : { *(set) } }\n";
	static const char kept[] = "SECTIONS { .text : { *(.text) } }\n";
	static const char assigned[] = "__start_zz = 1;\nSECTIONS { .rodata : { *(set) } }\n";
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_symbol *symbol;
	uint32_t text_index;
	uint32_t first;
	uint32_t second;
	unsigned binding;
	size_t round;
	int status;

	/* Strong references first, then weak ones. */
	for (round = 0; round < 2; round++) {
		binding = ZC_STB_GLOBAL;
		if (round == 1)
			binding = ZC_STB_WEAK;
		objects[0] = new_object(&zc_target_x86_64);
		text_index = add_code(objects[0], ".text");
		add_readonly(objects[0], "set");
		first = add_reference(objects[0], "__start_set", binding);
		second = add_reference(objects[0], "__stop_set", binding);
		refer(objects[0], text_index, 0, ZC_R_X86_64_PC32, first);
		refer(objects[0], text_index, 8, ZC_R_X86_64_PC32, second);

		/* The input section "set" went into .rodata. */
		start(&fixture, renamed);
		status = run(&fixture, objects, NULL, 1, STAGE_GOT);
		symbol = lk_symbol_lookup(&fixture.ctx, "__start_set");
		CHECK(symbol != NULL);
		if (symbol != NULL) {
			CHECK_I64(symbol->state, LK_SYM_UNDEFINED);
			CHECK_U64(symbol->binding, binding);
		}
		if (round == 0) {
			CHECK_I64(status, -1);
			CHECK_I64(said(&fixture, "undefined reference to `__start_set'"), 1);
			CHECK_I64(said(&fixture, "undefined reference to `__stop_set'"), 1);
		} else {
			CHECK_I64(status, 0);
		}
		stop(&fixture);

		/* "set" is an orphan and keeps its name. */
		start(&fixture, kept);
		status = run(&fixture, objects, NULL, 1, STAGE_GOT);
		CHECK_I64(status, 0);
		symbol = lk_symbol_lookup(&fixture.ctx, "__stop_set");
		CHECK(symbol != NULL && symbol->state == LK_SYM_SYNTHETIC);
		stop(&fixture);

		/* A name the script assigns is the script's, whatever sections there are. */
		start(&fixture, assigned);
		status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
		CHECK_I64(status, 0);
		symbol = lk_symbol_lookup(&fixture.ctx, "__start_zz");
		CHECK(symbol != NULL && symbol->state == LK_SYM_SYNTHETIC);
		stop(&fixture);
		free_objects(objects, 1);
	}
}

/* Thread-local data, the tables of start-up functions and alignments beyond a page are refused. */
static void
test_refused_sections(
	void)
{
	static const char script[] = "SECTIONS { .x : { *(*) } }\n";
	static const char *const messages[] = {
		"a.o(.tdata): a thread-local section cannot be placed by a linker script",
		"a.o(.init_array): a table of start-up or termination functions cannot be placed by a linker script",
		"a.o(.big): alignment 0x2000 is larger than the page size 0x1000",
		"<common>(.bss): alignment 0x2000 is larger than the page size 0x1000",
		"a.o(.ro): a zero-filled section that is not writable is not supported"
	};
	struct fixture fixture;
	struct zc_obj *objects[1];
	size_t index;
	int status;

	/* One refused section in each object. */
	for (index = 0; index < 5; index++) {
		objects[0] = new_object(&zc_target_x86_64);
		if (index == 0)
			add_section(objects[0], ".tdata", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_WRITE | ZC_SHF_TLS, 4, 4, 1);
		if (index == 1)
			add_section(objects[0], ".init_array", ZC_SHT_INIT_ARRAY, ZC_SHF_ALLOC | ZC_SHF_WRITE, 8, 8, 1);
		if (index == 2)
			add_section(objects[0], ".big", ZC_SHT_PROGBITS, ZC_SHF_ALLOC, 0x2000, 4, 1);
		if (index == 3)
			add_common(objects[0], "c", 0x2000, 4);
		if (index == 4)
			add_section(objects[0], ".ro", ZC_SHT_NOBITS, ZC_SHF_ALLOC, 4, 4, 1);
		start(&fixture, script);
		status = run(&fixture, objects, NULL, 1, STAGE_ASSIGN);
		CHECK_I64(status, -1);
		CHECK_I64(said(&fixture, messages[index]), 1);
		stop(&fixture);
		free_objects(objects, 1);
	}
}

/* A script makes static executables only, and must be readable. */
static void
test_refused_links(
	void)
{
	static const enum lk_output_kind kinds[] = { LK_OUTPUT_PIE, LK_OUTPUT_SHARED, LK_OUTPUT_RELOCATABLE };
	struct fixture fixture;
	char prefix[300];
	size_t index;
	int status;

	/* The other kinds of output. */
	for (index = 0; index < 3; index++) {
		start(&fixture, "SECTIONS { }\n");
		fixture.options.kind = kinds[index];
		status = lk_ctx_init(&fixture.ctx, &fixture.options, &fixture.diag);
		fixture.started = 1;
		CHECK_I64(status, -1);
		CHECK_I64(said(&fixture, "a linker script makes a static executable only"), 1);
		stop(&fixture);
	}

	/* A file that is not there. */
	start(&fixture, NULL);
	fixture.options.script_file = "/nonexistent-zcc-directory/none.ld";
	status = lk_ctx_init(&fixture.ctx, &fixture.options, &fixture.diag);
	fixture.started = 1;
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "cannot read"), 1);
	stop(&fixture);

	/* A syntax error names its line. */
	start(&fixture, "SECTIONS {\n .a : { *(.b) \n");
	status = lk_ctx_init(&fixture.ctx, &fixture.options, &fixture.diag);
	fixture.started = 1;
	CHECK_I64(status, -1);
	sprintf(prefix, "%s:", script_path);
	CHECK_I64(said(&fixture, prefix), 1);
	stop(&fixture);
}

/* The linker makes none of its end and table names when the script gives the layout. */
static void
test_linker_names(
	void)
{
	static const char *const names[] = { "_end", "__bss_start", "__init_array_start" };
	struct fixture fixture;
	struct zc_obj *objects[1];
	char message[128];
	uint32_t text_index;
	uint32_t symbol;
	size_t index;
	int status;

	/* Each referred to and not assigned. */
	objects[0] = new_object(&zc_target_x86_64);
	text_index = add_code(objects[0], ".text");
	for (index = 0; index < 3; index++) {
		symbol = add_reference(objects[0], names[index], ZC_STB_GLOBAL);
		refer(objects[0], text_index, index * 4, ZC_R_X86_64_PC32, symbol);
	}
	start(&fixture, "SECTIONS { .text : { *(.text) } }\n");
	status = run(&fixture, objects, NULL, 1, STAGE_GOT);
	CHECK_I64(status, -1);
	for (index = 0; index < 3; index++) {
		sprintf(message, "undefined reference to `%s'", names[index]);
		CHECK_I64(said(&fixture, message), 1);
	}
	stop(&fixture);
	free_objects(objects, 1);
}
