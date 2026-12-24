/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Tests of the layout a linker script makes: the addresses and load addresses
 * of the output sections, the program headers, the file offsets, the values of
 * the symbols, the global offset table, the ASSERTs and the errors.
 *
 * The expected values are worked out by hand from the "Linker Scripts" chapter
 * of the GNU ld manual and the ELF program header rules.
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
	STAGE_LAYOUT,
	STAGE_IMAGE
};

/* The most input files one test links. */
#define OBJECT_MAX	4

/* The flags of the sections the tests make. */
#define CODE		(ZC_SHF_ALLOC | ZC_SHF_EXECINSTR)
#define DATA		(ZC_SHF_ALLOC | ZC_SHF_WRITE)
#define READONLY	ZC_SHF_ALLOC

/* The kernel half of the address space, which the x86_64 and arm64 scripts put the image in. */
#define AMD_HIGH	UINT64_C(0xffffffff80000000)
#define ARM_HIGH	UINT64_C(0xffff000000000000)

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
static char map_path[256];
static const char *const default_names[OBJECT_MAX] = { "a.o", "b.o", "c.o", "d.o" };

static void write_script(const char *text);
static const char *kernel_script(void);
static void start(struct fixture *fixture, const struct zc_target *target, const char *script);
static void stop(struct fixture *fixture);
static int run(struct fixture *fixture, struct zc_obj **objects, size_t count, enum stage last);
static int finish(struct fixture *fixture, enum stage last);
static void diag_text(struct fixture *fixture, char *text, size_t size);
static int said(struct fixture *fixture, const char *needle);
static struct zc_obj *new_object(const struct zc_target *target);
static void free_objects(struct zc_obj **objects, size_t count);
static uint32_t add_section(struct zc_obj *object, const char *name, uint32_t type, uint64_t flags, uint64_t align, uint64_t size);
static uint32_t add_global(struct zc_obj *object, const char *name, uint32_t section, uint64_t offset);
static uint32_t add_reference(struct zc_obj *object, const char *name, unsigned binding);
static const struct lk_statement *section_statement(const struct fixture *fixture, const char *name);
static const struct lk_output_section *output_named(const struct fixture *fixture, const char *name);
static void check_section(const struct fixture *fixture, const char *name, uint64_t address, uint64_t size, uint64_t offset, uint64_t load);
static void check_segment(const struct fixture *fixture, size_t index, uint32_t flags, uint64_t offset, uint64_t vaddr, uint64_t paddr, uint64_t file_size, uint64_t memory_size, uint64_t align);
static uint64_t value_of(const struct fixture *fixture, const char *name);
static const char *mark_of(const struct fixture *fixture, const char *name);
static void refuse(const char *script, struct zc_obj *object, const char *message);
static void accept(struct fixture *fixture, const char *script, struct zc_obj **objects, size_t count);
static void test_kernel_x86_64(void);
static void test_kernel_got(void);
static void test_kernel_arm64(void);
static void test_later_names(void);
static void test_settling(void);
static void test_marks(void);
static void test_empty_and_same_name(void);
static void test_load_distance(void);
static void test_alignment(void);
static void test_segments(void);
static void test_headers(void);
static void test_segment_errors(void);
static void test_location_errors(void);
static void test_overlaps(void);
static void test_segment_overlaps(void);
static void test_segment_marks(void);
static void test_settling_loads(void);
static void test_widths(void);
static void test_notes(void);
static void test_limits(void);
static void test_assertions(void);
static void test_expressions(void);
static void test_symbol_errors(void);
static void test_nobits_in_code(void);
static void test_entry(void);
static void test_whole_link(void);
static void test_orphan_overflow(void);
static void test_link_stops(void);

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
	sprintf(script_path, "%s/zcc-ldplace-%lu.ld", directory, (unsigned long)getpid());
	sprintf(output_path, "%s/zcc-ldplace-%lu.elf", directory, (unsigned long)getpid());
	sprintf(map_path, "%s/zcc-ldplace-%lu.map", directory, (unsigned long)getpid());

	/* Each group of cases. */
	test_kernel_x86_64();
	test_kernel_got();
	test_kernel_arm64();
	test_later_names();
	test_settling();
	test_marks();
	test_empty_and_same_name();
	test_load_distance();
	test_alignment();
	test_segments();
	test_headers();
	test_segment_errors();
	test_location_errors();
	test_overlaps();
	test_segment_overlaps();
	test_segment_marks();
	test_settling_loads();
	test_widths();
	test_notes();
	test_limits();
	test_assertions();
	test_expressions();
	test_symbol_errors();
	test_nobits_in_code();
	test_entry();
	test_whole_link();
	test_orphan_overflow();
	test_link_stops();

	/* The summary line the runner reads. */
	status = check_report("test_ld_script_place");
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

/* Begins a static link for target with a script, and no entry symbol. */
static void
start(
	struct fixture *fixture,
	const struct zc_target *target,
	const char *script)
{
	/* The diagnostics go to a temporary file so a test can read what was said. */
	fixture->log = tmpfile();
	CHECK(fixture->log != NULL);
	zc_diag_init(&fixture->diag, "ld", fixture->log);

	/* The options of a static link, written out so the test does not depend on the part of the linker that parses them. */
	memset(&fixture->options, 0, sizeof(fixture->options));
	fixture->options.target = target;
	fixture->options.kind = LK_OUTPUT_EXEC;
	fixture->options.output = output_path;
	fixture->options.stack_size = 0x100000U;
	write_script(script);
	fixture->options.script_file = script_path;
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

/* Links in-memory objects (named a.o, b.o, ...) up to last: 0, or -1 when a stage fails or reports. */
static int
run(
	struct fixture *fixture,
	struct zc_obj **objects,
	size_t count,
	enum stage last)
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

	/* The names, the sections, the relocations and the table. */
	status = lk_resolve_archives(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_finish(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_assign_sections(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_scan_relocations(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_symbols_check_undefined(&fixture->ctx);
	if (status != 0)
		return -1;
	lk_got_prepare(&fixture->ctx);
	if (fixture->diag.error_count != 0)
		return -1;

	/* The layout. */
	status = lk_layout(&fixture->ctx);
	if (status != 0 || fixture->diag.error_count != 0)
		return -1;
	if (last == STAGE_LAYOUT)
		return 0;

	/* The image, relocated, and the slots of the table. */
	status = lk_image_prepare(&fixture->ctx);
	if (status != 0)
		return -1;
	status = lk_apply_relocations(&fixture->ctx);
	if (status != 0)
		return -1;
	lk_got_fill_static(&fixture->ctx);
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

/* Adds a section of size bytes to an object; contents that are in the file are 1, 2, 3, ... */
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
	uint64_t position;

	/* The section itself. */
	index = zc_obj_add_section(object, name, type, flags, align, 0);
	section = zc_obj_section_at(object, index);
	section->size = size;
	if (type == ZC_SHT_NOBITS)
		return index;

	/* The contents of a PROGBITS section. */
	for (position = 0; position < size; position++)
		zc_buf_putc(&section->data, (int)((1U + position) & 0xffU));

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

/* Returns the script's statement of the output section named name, or NULL. */
static const struct lk_statement *
section_statement(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_statement *statement;
	size_t index;
	int status;

	/* The orphans are among the statements. */
	for (index = 0; index < fixture->ctx.script->statements.count; index++) {
		statement = *(struct lk_statement **)zc_vec_at(&fixture->ctx.script->statements, index);
		if (statement->kind != LK_STATEMENT_OUTPUT && statement->kind != LK_STATEMENT_ORPHAN)
			continue;
		status = strcmp(statement->output->name, name);
		if (status == 0)
			return statement;
	}

	/* No section has the name. */
	return NULL;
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

	/* No section has the name. */
	return NULL;
}

/* Checks an output section's address, size, file offset and load address. */
static void
check_section(
	const struct fixture *fixture,
	const char *name,
	uint64_t address,
	uint64_t size,
	uint64_t offset,
	uint64_t load)
{
	const struct lk_output_section *output;
	const struct lk_statement *statement;

	/* The section and its statement. */
	output = output_named(fixture, name);
	statement = section_statement(fixture, name);
	CHECK(output != NULL && statement != NULL);
	if (output == NULL || statement == NULL)
		return;
	CHECK_U64(output->address, address);
	CHECK_U64(output->size, size);
	CHECK_U64(output->offset, offset);
	CHECK_U64(statement->output->load_address, load);
}

/* Checks every field of a program header. */
static void
check_segment(
	const struct fixture *fixture,
	size_t index,
	uint32_t flags,
	uint64_t offset,
	uint64_t vaddr,
	uint64_t paddr,
	uint64_t file_size,
	uint64_t memory_size,
	uint64_t align)
{
	const struct lk_segment *segment;

	/* A loadable segment. */
	CHECK(index < fixture->ctx.segments.count);
	if (index >= fixture->ctx.segments.count)
		return;
	segment = zc_vec_at(&fixture->ctx.segments, index);
	CHECK_U64(segment->type, ZC_PT_LOAD);
	CHECK_U64(segment->flags, flags);
	CHECK_U64(segment->offset, offset);
	CHECK_U64(segment->vaddr, vaddr);
	CHECK_U64(segment->paddr, paddr);
	CHECK_U64(segment->file_size, file_size);
	CHECK_U64(segment->memory_size, memory_size);
	CHECK_U64(segment->align, align);
}

/* Returns the address of a symbol. */
static uint64_t
value_of(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_symbol *symbol;

	/* The name is made by the script or an input. */
	symbol = lk_symbol_lookup(&fixture->ctx, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return 0;
	return symbol->address;
}

/* Returns the name of the section a symbol is relative to, "abs" for none. */
static const char *
mark_of(
	const struct fixture *fixture,
	const char *name)
{
	const struct lk_symbol *symbol;

	/* The script's symbols keep the section their value lies in. */
	symbol = lk_symbol_lookup(&fixture->ctx, name);
	CHECK(symbol != NULL);
	if (symbol == NULL)
		return "";
	if (symbol->synthetic_section == NULL)
		return "abs";
	return symbol->synthetic_section->name;
}

/* Links one object with a script, expecting a message. */
static void
refuse(
	const char *script,
	struct zc_obj *object,
	const char *message)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	int status;

	/* The link fails and says why. */
	objects[0] = object;
	start(&fixture, &zc_target_x86_64, script);
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, message), 1);
	stop(&fixture);
}

/* Links x86_64 objects with a script up to the layout, expecting success. */
static void
accept(
	struct fixture *fixture,
	const char *script,
	struct zc_obj **objects,
	size_t count)
{
	int status;

	/* The link succeeds; the caller looks and ends it. */
	start(fixture, &zc_target_x86_64, script);
	status = run(fixture, objects, count, STAGE_LAYOUT);
	CHECK_I64(status, 0);
}

/* The x86_64 kernel's script in small, in parts: three segments at a high address, loaded low. */
static const char kernel_head[] =
	"ENTRY(go)\n"
	"PHDRS { text PT_LOAD FLAGS(5); rodata PT_LOAD FLAGS(4); data PT_LOAD FLAGS(6); }\n"
	"SECTIONS {\n"
	"\t. = 0xffffffff80200000;\n"
	"\t__kernel_virt_start = .;\n"
	"\t__kernel_phys_start = 0x00200000;\n";
static const char kernel_code[] =
	"\t.text : AT(__kernel_phys_start) { KEEP(*(.text.entry)) *(.text*) . = ALIGN(4096); } :text\n"
	"\t.rodata : AT(__kernel_phys_start + (ADDR(.rodata) - __kernel_virt_start)) { *(.rodata*) . = ALIGN(4096); } :rodata\n"
	"\t.data : AT(__kernel_phys_start + (ADDR(.data) - __kernel_virt_start)) { *(.data*) *(.got*) } :data\n"
	"\t__kernel_image_end = .;\n";
static const char kernel_tail[] =
	"\t.bss (NOLOAD) : AT(__kernel_phys_start + (ADDR(.bss) - __kernel_virt_start)) { . = ALIGN(16); *(.vfs_bss*) *(.bss*) . = ALIGN(4096); } :data\n"
	"\t__kernel_virt_end = .;\n"
	"\t__kernel_phys_end = __kernel_phys_start + (__kernel_virt_end - __kernel_virt_start);\n"
	"\tASSERT(SIZEOF_HEADERS <= 512, \"headers\")\n"
	"}\n";

/* Joins the parts of the kernel's script. */
static const char *
kernel_script(
	void)
{
	static char script[2048];

	/* The parts in their order. */
	strcpy(script, kernel_head);
	strcat(script, kernel_code);
	strcat(script, kernel_tail);

	/* Succeeded: the whole script. */
	return script;
}

/* Makes the sections of the small x86_64 kernel. */
static struct zc_obj *
kernel_object(
	void)
{
	struct zc_obj *object;
	uint32_t text;

	/* The sections the script names. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".text.entry", ZC_SHT_PROGBITS, CODE, 16, 0x10);
	text = add_section(object, ".text", ZC_SHT_PROGBITS, CODE, 16, 0x23);
	add_global(object, "go", text, 0);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, READONLY, 1, 5);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".vfs_bss", ZC_SHT_PROGBITS, DATA, 16, 0x20);
	memset(zc_obj_section_at(object, object->sections.count - 1U)->data.data, 0, 0x20);
	add_section(object, ".bss", ZC_SHT_NOBITS, DATA, 32, 0x100);

	/* Succeeded: the object. */
	return object;
}

/* The addresses, load addresses, segments, offsets and symbols of the kernel. */
static void
test_kernel_x86_64(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	int status;

	/* The layout, then the image. */
	objects[0] = kernel_object();
	start(&fixture, &zc_target_x86_64, kernel_script());
	status = run(&fixture, objects, 1, STAGE_IMAGE);
	CHECK_I64(status, 0);
	if (status == 0) {
		check_section(&fixture, ".text", AMD_HIGH + 0x200000, 0x1000, 0x1000, 0x200000);
		check_section(&fixture, ".rodata", AMD_HIGH + 0x201000, 0x1000, 0x2000, 0x201000);
		check_section(&fixture, ".data", AMD_HIGH + 0x202000, 8, 0x3000, 0x202000);
		check_section(&fixture, ".bss", AMD_HIGH + 0x202020, 0xfe0, 0x3008, 0x202020);
		CHECK_U64(output_named(&fixture, ".bss")->type, ZC_SHT_NOBITS);
		CHECK_U64(output_named(&fixture, ".bss")->align, 32);
		CHECK_U64(fixture.ctx.segments.count, 3);
		CHECK_U64(fixture.ctx.header_size, 0xe8);
		check_segment(&fixture, 0, ZC_PF_R | ZC_PF_X, 0x1000, AMD_HIGH + 0x200000, 0x200000, 0x1000, 0x1000, 0x1000);
		check_segment(&fixture, 1, ZC_PF_R, 0x2000, AMD_HIGH + 0x201000, 0x201000, 0x1000, 0x1000, 0x1000);
		check_segment(&fixture, 2, ZC_PF_R | ZC_PF_W, 0x3000, AMD_HIGH + 0x202000, 0x202000, 8, 0x1000, 0x1000);
		CHECK_U64(value_of(&fixture, "__kernel_virt_start"), AMD_HIGH + 0x200000);
		CHECK_STR(mark_of(&fixture, "__kernel_virt_start"), "abs");
		CHECK_U64(value_of(&fixture, "__kernel_image_end"), AMD_HIGH + 0x202008);
		CHECK_STR(mark_of(&fixture, "__kernel_image_end"), ".data");
		CHECK_U64(value_of(&fixture, "__kernel_phys_end"), 0x203000);
		CHECK_U64(value_of(&fixture, "go"), AMD_HIGH + 0x200010);
		CHECK_U64(fixture.ctx.entry, AMD_HIGH + 0x200010);
		CHECK_U64(fixture.ctx.image.data[0x1000 + 0x33], 0xcc);
		CHECK_U64(fixture.ctx.image.data[0x1000 + 0xfff], 0xcc);
		CHECK_U64(fixture.ctx.image.data[0x3000], 1);
	}
	stop(&fixture);
	free_objects(objects, 1);
}

/* GOT loads of a weak undefined name and of a script's symbol keep slots in .data; a local definition becomes lea. */
static void
test_kernel_got(
	void)
{
	static const unsigned char move[7] = { 0x48, 0x8b, 0x05, 0, 0, 0, 0 };
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	uint32_t code;
	uint32_t data;
	uint32_t names[3];
	size_t index;
	size_t byte;
	unsigned char *image;
	int status;

	/* Three loads through the table: of an undefined weak name, of the script's symbol and of the object's own data. */
	objects[0] = kernel_object();
	code = zc_obj_add_section(objects[0], ".text.got", ZC_SHT_PROGBITS, CODE, 1, 0);
	section = zc_obj_section_at(objects[0], code);
	for (index = 0; index < 3; index++) {
		for (byte = 0; byte < sizeof(move); byte++)
			zc_buf_putc(&section->data, move[byte]);
	}
	section->size = 21;
	data = add_section(objects[0], ".data.d", ZC_SHT_PROGBITS, DATA, 8, 8);
	names[0] = add_reference(objects[0], "w", ZC_STB_WEAK);
	names[1] = add_reference(objects[0], "__kernel_phys_start", ZC_STB_GLOBAL);
	names[2] = add_global(objects[0], "d", data, 0);
	for (index = 0; index < 3; index++)
		zc_obj_add_reloc(objects[0], code, index * 7U + 3U, ZC_R_X86_64_REX_GOTPCRELX, names[index], -4);
	start(&fixture, &zc_target_x86_64, kernel_script());
	status = run(&fixture, objects, 1, STAGE_IMAGE);
	CHECK_I64(status, 0);
	if (status == 0) {
		/* .data holds its 8 bytes, the 8 of .data.d, then the two slots. */
		check_section(&fixture, ".data", AMD_HIGH + 0x202000, 0x20, 0x3000, 0x202000);
		CHECK_U64(value_of(&fixture, "__kernel_image_end"), AMD_HIGH + 0x202020);
		image = fixture.ctx.image.data + 0x3010;
		CHECK_U64(zc_get_le(image, 8), 0);
		CHECK_U64(zc_get_le(image + 8, 8), 0x200000);
		image = fixture.ctx.image.data + 0x1000 + 0x33 + 14;
		CHECK_U64(image[0], 0x48);
		CHECK_U64(image[1], 0x8d);
		CHECK_U64(image[2], 0x05);
	}
	stop(&fixture);
	free_objects(objects, 1);
}

/* The arm64 shape without PHDRS: a segment at each change, orphans after their kind, the slots of the table. */
static void
test_kernel_arm64(
	void)
{
	static const char script[] =
		"SECTIONS {\n"
		"\t. = 0xffff000000080000;\n"
		"\t.text : AT(0x80000) ALIGN(4096) { *(.text) }\n"
		"\t.rodata : AT(ADDR(.rodata) - 0xffff000000000000) ALIGN(4096) { *(.rodata) }\n"
		"\t.data : AT(ADDR(.data) - 0xffff000000000000) ALIGN(4096) { *(.data) }\n"
		"\tx = .;\n"
		"\t.bss (NOLOAD) : AT(ADDR(.bss) - 0xffff000000000000) ALIGN(4096) { *(.bss) }\n"
		"}\n";
	static const unsigned char load[16] = {
		0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x40, 0xf9,
		0x00, 0x00, 0x00, 0x90, 0x00, 0x00, 0x40, 0xf9
	};
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	uint32_t code;
	uint32_t rodata;
	uint32_t data;
	uint32_t slots;
	uint32_t names[2];
	size_t index;
	int status;

	/* Once with the table needed, once without it. */
	for (slots = 0; slots < 2; slots++) {
		objects[0] = new_object(&zc_target_arm64);
		code = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, CODE, 4, 0);
		section = zc_obj_section_at(objects[0], code);
		for (index = 0; index < sizeof(load); index++)
			zc_buf_putc(&section->data, load[index]);
		section->size = sizeof(load);
		rodata = add_section(objects[0], ".rodata", ZC_SHT_PROGBITS, READONLY, 1, 5);
		data = add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
		add_section(objects[0], ".vfs_bss", ZC_SHT_PROGBITS, DATA, 16, 0x20);
		add_section(objects[0], ".kernel_heap", ZC_SHT_PROGBITS, DATA, 4096, 0x40);
		add_section(objects[0], ".bss", ZC_SHT_NOBITS, DATA, 4, 0x10);
		names[0] = add_global(objects[0], "d", data, 0);
		names[1] = add_global(objects[0], "r", rodata, 0);
		if (slots == 0) {
			for (index = 0; index < 2; index++) {
				zc_obj_add_reloc(objects[0], code, index * 8U, ZC_R_AARCH64_ADR_GOT_PAGE, names[index], 0);
				zc_obj_add_reloc(objects[0], code, index * 8U + 4U, ZC_R_AARCH64_LD64_GOT_LO12_NC, names[index], 0);
			}
		}
		start(&fixture, &zc_target_arm64, script);
		status = run(&fixture, objects, 1, STAGE_IMAGE);
		CHECK_I64(status, 0);
		if (status == 0 && slots == 0) {
			check_section(&fixture, ".text", ARM_HIGH + 0x80000, 0x10, 0x1000, 0x80000);
			check_section(&fixture, ".rodata", ARM_HIGH + 0x81000, 5, 0x2000, 0x81000);
			check_section(&fixture, ".got", ARM_HIGH + 0x81008, 0x10, 0x2008, 0x81008);
			check_section(&fixture, ".data", ARM_HIGH + 0x82000, 8, 0x3000, 0x82000);
			check_section(&fixture, ".vfs_bss", ARM_HIGH + 0x82010, 0x20, 0x3010, 0x82010);
			check_section(&fixture, ".kernel_heap", ARM_HIGH + 0x83000, 0x40, 0x4000, 0x83000);
			check_section(&fixture, ".bss", ARM_HIGH + 0x84000, 0x10, 0x5000, 0x84000);
			CHECK_U64(fixture.ctx.segments.count, 5);
			check_segment(&fixture, 0, ZC_PF_R | ZC_PF_X, 0x1000, ARM_HIGH + 0x80000, 0x80000, 0x10, 0x10, 0x1000);
			check_segment(&fixture, 1, ZC_PF_R, 0x2000, ARM_HIGH + 0x81000, 0x81000, 5, 5, 0x1000);
			check_segment(&fixture, 2, ZC_PF_R | ZC_PF_W, 0x2008, ARM_HIGH + 0x81008, 0x81008, 0x10, 0x10, 0x1000);
			check_segment(&fixture, 3, ZC_PF_R | ZC_PF_W, 0x3000, ARM_HIGH + 0x82000, 0x82000, 0x1040, 0x1040, 0x1000);
			check_segment(&fixture, 4, ZC_PF_R | ZC_PF_W, 0x5000, ARM_HIGH + 0x84000, 0x84000, 0, 0x10, 0x1000);
			CHECK_U64(value_of(&fixture, "x"), ARM_HIGH + 0x82008);
			CHECK_U64(zc_get_le(fixture.ctx.image.data + 0x2008, 8), ARM_HIGH + 0x82000);
			CHECK_U64(zc_get_le(fixture.ctx.image.data + 0x2010, 8), ARM_HIGH + 0x81000);
		}

		/* Without the loads the .got orphan is empty, and takes no segment and no section header. */
		if (status == 0 && slots == 1) {
			CHECK_U64(output_named(&fixture, ".got")->size, 0);
			CHECK_U64(fixture.ctx.segments.count, 4);
			status = lk_write_output(&fixture.ctx);
			CHECK_I64(status, 0);
			CHECK_U64(output_named(&fixture, ".got")->header_index, 0);
			CHECK(output_named(&fixture, ".data")->header_index != 0);
		}
		stop(&fixture);
		free_objects(objects, 1);
	}
}

/* An expression may name a section described later: the walks repeat until it settles. */
static void
test_later_names(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];

	/* .b follows .a, which reads its size and address. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(objects[0], ".d2", ZC_SHT_PROGBITS, DATA, 4, 5);
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.data) x = SIZEOF(.b) + ADDR(.b); } .b : { *(.d2) } }", objects, 1);
	check_section(&fixture, ".b", 0x1008, 5, output_named(&fixture, ".b")->offset, 0x1008);
	CHECK_U64(value_of(&fixture, "x"), 0x100d);
	CHECK_STR(mark_of(&fixture, "x"), ".b");
	stop(&fixture);
	free_objects(objects, 1);

	/* The first walk's alignment of 0 is not an error once the size is known. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(objects[0], ".d2", ZC_SHT_PROGBITS, DATA, 4, 8);
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.data) . = ALIGN(SIZEOF(.b)); } .b : { *(.d2) } }", objects, 1);
	CHECK_U64(output_named(&fixture, ".a")->size, 8);
	stop(&fixture);
	free_objects(objects, 1);
}

/* Values that depend on each other settle, or are refused when they never do. */
static void
test_settling(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];

	/* A chain of later names, a name that reads itself once, and a compound assignment. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	accept(&fixture, "SECTIONS { x = y; y = z; z = 5; a = 1; a = a + 1; b = 1; b += 1; ASSERT(b == 2, \"m\") }", objects, 1);
	CHECK_U64(value_of(&fixture, "x"), 5);
	CHECK_U64(value_of(&fixture, "a"), 2);
	CHECK_U64(value_of(&fixture, "b"), 2);
	stop(&fixture);

	/* A section that grows with its own size, and a symbol that grows with itself. */
	refuse("SECTIONS { .a : { . += SIZEOF(.a) + 1; } }", objects[0], "error: the layout of the linker script does not settle");
	refuse("SECTIONS { x = x + 1; }", objects[0], "error: the layout of the linker script does not settle");
	free_objects(objects, 1);
}

/* A symbol is in the section its value lies in, the end included; a number is absolute. */
static void
test_marks(
	void)
{
	static const char script[] =
		"SECTIONS {\n"
		"\ts = .;\n"
		"\t.bss 0x5000 (NOLOAD) : { __bss_start = . + 0x10; *(.bss) }\n"
		"\tabs = 0x1234;\n"
		"\t.a 0x1000 : { *(.data) }\n"
		"\tfar = ADDR(.a) + 0x100;\n"
		"\tend = .;\n"
		"}\n";
	struct fixture fixture;
	struct zc_obj *objects[1];

	/* The values do not follow the rank rules of the layout without a script. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(objects[0], ".bss", ZC_SHT_NOBITS, DATA, 4, 0x20);
	accept(&fixture, script, objects, 1);
	CHECK_U64(value_of(&fixture, "s"), 0);
	CHECK_STR(mark_of(&fixture, "s"), "abs");
	CHECK_U64(value_of(&fixture, "__bss_start"), 0x5010);
	CHECK_STR(mark_of(&fixture, "__bss_start"), ".bss");
	CHECK_U64(value_of(&fixture, "abs"), 0x1234);
	CHECK_STR(mark_of(&fixture, "abs"), "abs");
	CHECK_U64(value_of(&fixture, "far"), 0x1100);
	CHECK_STR(mark_of(&fixture, "far"), "abs");
	CHECK_U64(value_of(&fixture, "end"), 0x1008);
	CHECK_STR(mark_of(&fixture, "end"), ".a");
	stop(&fixture);
	free_objects(objects, 1);
}

/* An orphan of a described name joins it; a section without members may still take memory. */
static void
test_empty_and_same_name(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *empty[1];

	/* .rodata goes after what .rodata holds, the assignment included. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".rodata.x", ZC_SHT_PROGBITS, READONLY, 1, 5);
	add_section(objects[0], ".rodata", ZC_SHT_PROGBITS, READONLY, 4, 3);
	accept(&fixture, "SECTIONS { .rodata 0x2000 : { *(.rodata.x) e = .; } }", objects, 1);
	CHECK_U64(value_of(&fixture, "e"), 0x2005);
	CHECK_U64(output_named(&fixture, ".rodata")->size, 0xb);
	stop(&fixture);
	free_objects(objects, 1);

	/* A reserved area is zero-filled memory; a section of nothing makes no segment. */
	empty[0] = new_object(&zc_target_x86_64);
	accept(&fixture, "SECTIONS { .stack 0x9000 (NOLOAD) : { . += 0x1000; } .e : { x = .; } }", empty, 1);
	CHECK_U64(output_named(&fixture, ".stack")->type, ZC_SHT_NOBITS);
	CHECK_U64(output_named(&fixture, ".stack")->size, 0x1000);
	CHECK_U64(fixture.ctx.segments.count, 1);
	check_segment(&fixture, 0, ZC_PF_R | ZC_PF_W, 0x1000, 0x9000, 0x9000, 0, 0x1000, 0x1000);
	CHECK_U64(output_named(&fixture, ".e")->size, 0);
	CHECK_U64(value_of(&fixture, "x"), 0xa000);
	CHECK_STR(mark_of(&fixture, "x"), "abs");
	stop(&fixture);
	free_objects(empty, 1);
}

/* A section without memory does not change the distance between address and load address. */
static void
test_load_distance(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];

	/* .z is loaded elsewhere but holds nothing, so .r2 keeps the distance 0. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".r1", ZC_SHT_PROGBITS, READONLY, 4, 3);
	add_section(objects[0], ".r2", ZC_SHT_PROGBITS, READONLY, 64, 3);
	accept(&fixture, "SECTIONS { .r1 0x20000 : { *(.r1) } .z : AT(0x90000) { } .r2 : { *(.r2) } }", objects, 1);
	check_section(&fixture, ".r2", 0x20040, 3, output_named(&fixture, ".r1")->offset + 0x40, 0x20040);
	CHECK_U64(fixture.ctx.segments.count, 1);
	stop(&fixture);

	/* AT() is evaluated once the section has its address, which the location counter then holds. */
	accept(&fixture, "SECTIONS { .r1 0x20000 : AT(. + 0x4000) { *(.r1) } }", objects, 1);
	CHECK_U64(output_named(&fixture, ".r1")->address, 0x20000);
	CHECK_U64(section_statement(&fixture, ".r1")->output->load_address, 0x24000);
	stop(&fixture);
	free_objects(objects, 1);
}

/* SUBALIGN replaces the members' alignments; a written address must agree with the section's alignment. */
static void
test_alignment(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_input_section *member;
	const struct lk_output_section *output;

	/* Both at 16, the second one though it asks for 64. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".r1", ZC_SHT_PROGBITS, READONLY, 4, 3);
	add_section(objects[0], ".r2", ZC_SHT_PROGBITS, READONLY, 64, 3);
	accept(&fixture, "SECTIONS { .r 0x20000 : SUBALIGN(16) { *(.r1) *(.r2) } }", objects, 1);
	output = output_named(&fixture, ".r");
	CHECK_U64(output->size, 0x13);
	CHECK_U64(output->align, 0x10);
	member = *(struct lk_input_section **)zc_vec_at(&output->members, 1);
	CHECK_U64(member->offset, 0x10);
	stop(&fixture);

	/* The address is not rounded for the script. */
	refuse("SECTIONS { .r2 0x20004 : { *(.r2) } }", objects[0], "the address 0x20004 of the output section `.r2' is not a multiple of its alignment 0x40");
	refuse("SECTIONS { .r : ALIGN(3) { *(.r1) } }", objects[0], "the alignment 0x3 is not a power of two");
	refuse("SECTIONS { .r : SUBALIGN(1 << 31) { *(.r1) } }", objects[0], "the alignment 0x80000000 is too large");
	free_objects(objects, 1);
}

/* Without PHDRS: zero-filled memory followed by contents stays in one segment; a lower address starts another. */
static void
test_segments(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	const struct lk_output_section *output;
	int status;

	/* The file holds the zeros between. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".d", ZC_SHT_PROGBITS, DATA, 1, 1);
	add_section(objects[0], ".b", ZC_SHT_NOBITS, DATA, 1, 0x10);
	add_section(objects[0], ".e", ZC_SHT_PROGBITS, DATA, 1, 1);
	start(&fixture, &zc_target_x86_64, "SECTIONS { .d 0x40000 : { *(.d) } .b : { *(.b) } .e : { *(.e) } }");
	status = run(&fixture, objects, 1, STAGE_IMAGE);
	CHECK_I64(status, 0);
	if (status == 0) {
		CHECK_U64(fixture.ctx.segments.count, 1);
		check_segment(&fixture, 0, ZC_PF_R | ZC_PF_W, 0x1000, 0x40000, 0x40000, 0x12, 0x12, 0x1000);
		output = output_named(&fixture, ".e");
		CHECK_U64(output->offset, 0x1011);
		CHECK_U64(fixture.ctx.image.data[0x1001], 0);
		CHECK_U64(fixture.ctx.image.data[0x1010], 0);
		CHECK_U64(fixture.ctx.image.data[0x1011], 1);
	}
	stop(&fixture);
	free_objects(objects, 1);

	/* A section below the one before. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".r1", ZC_SHT_PROGBITS, READONLY, 4, 3);
	add_section(objects[0], ".r2", ZC_SHT_PROGBITS, READONLY, 4, 3);
	accept(&fixture, "SECTIONS { .r1 0x20000 : { *(.r1) } .r2 0x10000 : { *(.r2) } }", objects, 1);
	CHECK_U64(fixture.ctx.segments.count, 2);
	check_segment(&fixture, 0, ZC_PF_R, 0x1000, 0x20000, 0x20000, 3, 3, 0x1000);
	check_segment(&fixture, 1, ZC_PF_R, 0x2000, 0x10000, 0x10000, 3, 3, 0x1000);
	stop(&fixture);

	/* A section with AT() starts another one, though its distance is the same. */
	accept(&fixture, "SECTIONS { .r1 0x20000 : { *(.r1) } .r2 : AT(ADDR(.r2)) { *(.r2) } }", objects, 1);
	CHECK_U64(fixture.ctx.segments.count, 2);
	stop(&fixture);
	free_objects(objects, 1);
}

/* SIZEOF_HEADERS is the room of the file header and of the program headers made. */
static void
test_headers(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];

	/* One segment: 64 + 56. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".text", ZC_SHT_PROGBITS, CODE, 4, 1);
	accept(&fixture, "SECTIONS { .t SIZEOF_HEADERS : { *(.text) } }", objects, 1);
	check_section(&fixture, ".t", 0x78, 1, 0x78, 0x78);
	CHECK_U64(fixture.ctx.header_size, 0x78);
	stop(&fixture);

	/* Three listed segments: 64 + 3 * 56, the empty ones all 0 but their alignment. */
	accept(&fixture, "PHDRS { a PT_LOAD; b PT_LOAD; c PT_LOAD; } SECTIONS { h = SIZEOF_HEADERS; .t 0x1000 : { *(.text) } :a }", objects, 1);
	CHECK_U64(value_of(&fixture, "h"), 0xe8);
	CHECK_U64(fixture.ctx.segments.count, 3);
	check_segment(&fixture, 1, 0, 0, 0, 0, 0, 0, 0x1000);
	check_segment(&fixture, 2, 0, 0, 0, 0, 0, 0, 0x1000);
	stop(&fixture);
	free_objects(objects, 1);
}

/* What a listed segment cannot hold. */
static void
test_segment_errors(
	void)
{
	struct zc_obj *object;
	struct zc_obj *objects[1];

	/* Four sections of code and data. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".a", ZC_SHT_PROGBITS, DATA, 4, 8);
	add_section(object, ".b", ZC_SHT_PROGBITS, DATA, 4, 8);
	add_section(object, ".c", ZC_SHT_PROGBITS, DATA, 4, 8);
	objects[0] = object;
	refuse("PHDRS { t PT_LOAD; } SECTIONS { .a 0x1000 : { *(.a) } .b : { *(.b) } :t }", object,
	       "the output section `.a' is in no segment");
	refuse("PHDRS { t PT_LOAD; d PT_LOAD; } SECTIONS { .a 0x1000 : { *(.a) } :t .b 0x100000 : { *(.b) } :d .c 0x2000 : { *(.c) } :t }", object,
	       "the output section `.c' uses the segment `t' again after another segment");
	refuse("PHDRS { t PT_LOAD; } SECTIONS { .a 0x1000 : { *(.a) } :t .b 0x2000 : AT(0x90000) { *(.b) } }", object,
	       "the output section `.b' changes the distance between address and load address in the segment `t'");
	refuse("PHDRS { t PT_LOAD; } SECTIONS { .a 0x2000 : { *(.a) } :t .b 0x1000 : { *(.b) } }", object,
	       "the output section `.b' is not in address order in the segment `t'");
	free_objects(objects, 1);
}

/* The location counter inside a section only moves on, to a place in that section. */
static void
test_location_errors(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;

	/* One section of data and one after it. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".d2", ZC_SHT_PROGBITS, DATA, 4, 8);
	objects[0] = object;
	refuse("SECTIONS { .a : { *(.data) . = 0x1000; } }", object, "an absolute value is assigned to the location counter in `.a'");
	refuse("SECTIONS { .a : { *(.data) . = ADDR(.b); } .b : { *(.d2) } }", object, "an absolute value is assigned to the location counter in `.a'");
	refuse("SECTIONS { .a : { *(.data) . = . - 1; } }", object, "the location counter moves backwards in `.a'");

	/* Outside a section it goes anywhere. */
	accept(&fixture, "SECTIONS { . = 0x1000; . = 0x800; .a : { *(.data) } }", objects, 1);
	CHECK_U64(output_named(&fixture, ".a")->address, 0x800);
	stop(&fixture);
	free_objects(objects, 1);
}

/* Sections that share addresses, or bytes of the load, are refused; zero-filled memory has no load. */
static void
test_overlaps(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;

	/* Two sections of data and one of zeros. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".d2", ZC_SHT_PROGBITS, DATA, 4, 8);
	add_section(object, ".bss", ZC_SHT_NOBITS, DATA, 4, 8);
	objects[0] = object;
	refuse("SECTIONS { .a 0x1000 : { *(.data) } .b 0x1004 : AT(0x5000) { *(.d2) } .c 0x3000 : { *(.bss) } }", object,
	       "error: the sections `.a' and `.b' overlap in address");
	refuse("SECTIONS { .a 0x1000 : AT(0x5000) { *(.data) } .b 0x2000 : AT(0x5004) { *(.d2) } }", object,
	       "error: the sections `.a' and `.b' overlap in load address");
	accept(&fixture, "SECTIONS { .a 0x1000 : AT(0x5000) { *(.data) *(.d2) } .b 0x2000 (NOLOAD) : AT(0x5004) { *(.bss) } }", objects, 1);
	stop(&fixture);

	/* The two that overlap lie above the first one. */
	refuse("SECTIONS { .a 0x1000 : { *(.data) } .b 0x2000 : { *(.d2) } .c 0x2004 : AT(0x5000) { *(.bss) } }", object,
	       "error: the sections `.b' and `.c' overlap in address");
	free_objects(objects, 1);
}

/* No segment covers another, whose gaps the loader fills with zeros; a section ending where another starts does not cover it. */
static void
test_segment_overlaps(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;

	/* Code, two sections of data and one of zeros. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".text", ZC_SHT_PROGBITS, CODE, 8, 8);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".d2", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".bss", ZC_SHT_NOBITS, DATA, 8, 8);
	objects[0] = object;

	/* The segment of the data lies under the code and over it, so it covers the code. */
	refuse("PHDRS { t PT_LOAD; d PT_LOAD; } SECTIONS { .text 0x200000 : { *(.text) } :t\n"
	       ".data 0x100000 : { *(.data) } :d .d2 0x300000 : { *(.d2) *(.bss) } :d }", object,
	       "the segments of the sections `.text' and `.data' overlap in address");

	/* Without PHDRS, a lower section starts a segment that runs on past the code. */
	refuse("SECTIONS { .text 0x800000 : { *(.text) } .lo 0x600000 : { *(.data) } .hi 0xa00000 : { *(.d2) } .b : { *(.bss) } }",
	       object, "the segments of the sections `.text' and `.lo' overlap in address");

	/* Apart in memory, but the file bytes of one segment are loaded over the other's. */
	refuse("SECTIONS { .text 0x800000 : AT(0x100000) { *(.text) } .lo 0x400000 : AT(0x0c0000) { *(.data) }\n"
	       ".b 0x500000 : { *(.bss) } .r 0x600000 : { *(.d2) } }", object,
	       "the segments of the sections `.text' and `.lo' overlap in load address");

	/* Zeros load nothing, so their segment may be loaded anywhere. */
	accept(&fixture, "SECTIONS { .text 0x800000 : AT(0x100000) { *(.text) } .b 0x400000 : AT(0x100000) { *(.bss) } }", objects, 1);
	stop(&fixture);

	/* A section that ends where the one before it starts touches it, in memory and in the load. */
	accept(&fixture, "SECTIONS { .a 0x2000 : { *(.data) } .b 0x1ff8 : { *(.d2) } /DISCARD/ : { *(.text) *(.bss) } }", objects, 1);
	stop(&fixture);
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.text) } .b 0x1008 : { *(.data) } }", objects, 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* The permissions FLAGS() gives, the :segment an empty section passes on, the alignment of a segment and where . points after an empty section. */
static void
test_segment_marks(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;
	const struct lk_statement *statement;

	/* Writable data, two pieces of it. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".d2", ZC_SHT_PROGBITS, DATA, 8, 8);
	objects[0] = object;

	/* FLAGS() replaces what the sections ask. */
	accept(&fixture, "PHDRS { d PT_LOAD FLAGS(4); } SECTIONS { .a 0x1000 : { *(.data) *(.d2) } :d }", objects, 1);
	CHECK_U64(((const struct lk_segment *)zc_vec_at(&fixture.ctx.segments, 0))->flags, ZC_PF_R);
	stop(&fixture);

	/* An empty section's :segment holds for the sections after it. */
	accept(&fixture, "PHDRS { a PT_LOAD; d PT_LOAD; } SECTIONS { .x 0x1000 : { *(.data) } :a .e : { } :d .y : { *(.d2) } }",
	       objects, 1);
	statement = section_statement(&fixture, ".y");
	CHECK_U64(statement->output->segment_index, 1);
	stop(&fixture);

	/* The segment is aligned to its most aligned section, past a page by ALIGN(), after the 120 bytes of headers. */
	accept(&fixture, "SECTIONS { .a 0x10000 : ALIGN(0x2000) { *(.data) *(.d2) } }", objects, 1);
	check_segment(&fixture, 0, ZC_PF_R | ZC_PF_W, 0x2000, 0x10000, 0x10000, 16, 16, 0x2000);
	stop(&fixture);

	/* . after an empty section belongs to it, and an empty section gives no mark. */
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.data) *(.d2) } .e : { } s = .; }", objects, 1);
	CHECK_U64(strcmp(mark_of(&fixture, "s"), "abs"), 0);
	stop(&fixture);
	free_objects(objects, 1);
}

/* Values that change only through load addresses, member offsets or alignments still settle. */
static void
test_settling_loads(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;
	const struct lk_statement *statement;
	uint32_t section;

	/* Code and data of 8 bytes, the second named y. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".text", ZC_SHT_PROGBITS, CODE, 8, 8);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	section = add_section(object, ".d2", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_global(object, "y", section, 0);
	add_section(object, ".rodata", ZC_SHT_PROGBITS, READONLY, 8, 8);
	add_section(object, ".bss", ZC_SHT_NOBITS, DATA, 8, 8);
	objects[0] = object;

	/* Each load address follows the next one's, so the last passes down one section a walk. */
	accept(&fixture,
	       "SECTIONS { . = 0x200000; .text : AT(LOADADDR(.data) + 0x1000) { *(.text) }\n"
	       ".data : AT(LOADADDR(.r) + 0x1000) { *(.data) *(.d2) } .r : AT(LOADADDR(.bss) + 0x1000) { *(.rodata) }\n"
	       ".bss : AT(0x700000) { *(.bss) } }", objects, 1);
	statement = section_statement(&fixture, ".text");
	CHECK_U64(statement->output->load_address, 0x703000);
	stop(&fixture);

	/* The offset of y in .a grows once n is known, though .a keeps its size. */
	accept(&fixture,
	       "SECTIONS { .b s + 0x2000 : { *(.data) } s = y - ADDR(.a);\n"
	       ".a 0x1000 : { . += n; *(.d2) . += 0x100 - n; } /DISCARD/ : { *(.text) *(.rodata) *(.bss) } }\n"
	       "n = 8;", objects, 1);
	CHECK_U64(value_of(&fixture, "s"), 8);
	statement = section_statement(&fixture, ".b");
	CHECK_U64(statement->output->section->address, 0x2008);
	stop(&fixture);

	/* The alignment of .a grows once n is known, though nothing moves. */
	accept(&fixture,
	       "SECTIONS { .b 0x2000 + s * 0x100 : { *(.data) } s = ALIGNOF(.a) - 8;\n"
	       ".a 0x1000 : ALIGN(n + 8) { *(.d2) } /DISCARD/ : { *(.text) *(.rodata) *(.bss) } }\n"
	       "n = 8;", objects, 1);
	CHECK_U64(value_of(&fixture, "s"), 8);
	statement = section_statement(&fixture, ".b");
	CHECK_U64(statement->output->section->address, 0x2800);
	stop(&fixture);
	free_objects(objects, 1);
}

/* An ELF32 output refuses a value its 32 bits would cut, and takes a negative one. */
static void
test_widths(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char expected[512];
	int status;

	/* Data of 16 bytes. */
	objects[0] = new_object(&zc_target_i386);
	add_section(objects[0], ".d16", ZC_SHT_PROGBITS, DATA, 8, 16);

	/* A name past 4 GiB, named with its line. */
	start(&fixture, &zc_target_i386, "SECTIONS { . = 0x1000; .d : { *(.d16) } }\nbig = 0x100000010;");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	sprintf(expected, "%s:2: error: the value 0x100000010 assigned to `big' does not fit in 32 bits", script_path);
	CHECK_I64(said(&fixture, expected), 1);
	stop(&fixture);

	/* The location counter past it. */
	start(&fixture, &zc_target_i386, "SECTIONS { . = 0x1000; .d : { *(.d16) } big = . + 0xffffffff; }");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "the value 0x10000100f assigned to `big' does not fit in 32 bits"), 1);
	stop(&fixture);
	start(&fixture, &zc_target_i386, "SECTIONS { . = 0x100001000; . = 0x1000; .d : { *(.d16) } }");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "the value 0x100001000 assigned to `.' does not fit in 32 bits"), 1);
	stop(&fixture);

	/* A negative value, and a value only on the way to the last one. */
	start(&fixture, &zc_target_i386, "neg = 0 - 8; big = 0x100000000; big = 8; SECTIONS { . = 0x1000; .d : { *(.d16) } }");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, 0);
	CHECK_U64(value_of(&fixture, "neg"), UINT64_C(0xfffffffffffffff8));
	CHECK_U64(value_of(&fixture, "big"), 8);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A note section is not kept, so only /DISCARD/ may take one. */
static void
test_notes(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;

	/* Data and a note. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".note.pvh", ZC_SHT_NOTE, READONLY, 4, 16);
	objects[0] = object;
	refuse("SECTIONS { .a 0x1000 : { *(.data) } .notes : { n0 = .; KEEP(*(.note.pvh)) n1 = .; } }", object,
	       "a.o(.note.pvh): a note section is not kept; the script may only discard it");

	/* The first description that takes it decides; one that no description takes is left out. */
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.data) } /DISCARD/ : { *(.note*) } .n : { *(.note*) } }", objects, 1);
	stop(&fixture);
	accept(&fixture, "SECTIONS { .a 0x1000 : { *(.data) } }", objects, 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* The output fits the address space and what a 32-bit displacement reaches. */
static void
test_limits(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;
	int status;

	/* Data of 8 bytes and of 16. */
	object = new_object(&zc_target_x86_64);
	add_section(object, ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_section(object, ".d16", ZC_SHT_PROGBITS, DATA, 8, 16);
	objects[0] = object;
	refuse("SECTIONS { .t 0 : ALIGN(1 << 62) { *(.data) } }", object, "the alignment 0x4000000000000000 is too large");
	refuse("SECTIONS { .t 0xfffffffffffffff8 : { *(.d16) } }", object, "the output section `.t' does not fit in the address space");
	refuse("SECTIONS { .a : { *(.data) . += 0x80000000; } }", object, "the output section `.a' is too large: 0x80000008 bytes");
	refuse("SECTIONS { .a 0x1000 : { *(.data) } .b 0x90001000 : { *(.d16) } }", object, "the output is too large: it spans 0x90000010 bytes");

	/* The two share a segment whose first file offset is 0x1000, so the file ends 0x1000 past the span of 0x7fffff10. */
	refuse("SECTIONS { .a 0x10000000 : { *(.data) } .b 0x8fffff00 : { *(.d16) } }", object, "the output file is too large: 0x80000f10 bytes");

	/* A load address whose end runs past the last one. */
	refuse("SECTIONS { .a 0x1000 : AT(0xfffffffffffffff0) { *(.d16) } }", object,
	       "the output section `.a' does not fit in the address space");

	/* Sections at falling addresses still span from the lowest to the highest end. */
	refuse("SECTIONS { .a 0x90001000 : { *(.data) } .b 0x1000 : { *(.d16) } }", object,
	       "the output is too large: it spans 0x90000008 bytes");

	/* An x86_64 script may place data above 2 GiB; its relocations are checked one by one. */
	accept(&fixture, "SECTIONS { .a 0x80000000 : { *(.data) *(.d16) } }", objects, 1);
	stop(&fixture);
	free_objects(objects, 1);

	/* A 32-bit output holds no address above 4 GiB. */
	objects[0] = new_object(&zc_target_i386);
	add_section(objects[0], ".d16", ZC_SHT_PROGBITS, DATA, 8, 16);
	start(&fixture, &zc_target_i386, "SECTIONS { .a 0xfffffff8 : { *(.d16) } }");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "the output reaches address 0x100000008, above the 4 GiB of a 32-bit output"), 1);
	stop(&fixture);

	/* Nor a load address above it. */
	start(&fixture, &zc_target_i386, "SECTIONS { .a 0x1000 : AT(0xfffffff8) { *(.d16) } }");
	status = run(&fixture, objects, 1, STAGE_LAYOUT);
	CHECK_I64(status, -1);
	CHECK_I64(said(&fixture, "the output reaches address 0x100000008, above the 4 GiB of a 32-bit output"), 1);
	stop(&fixture);
	free_objects(objects, 1);
}

/* ASSERTs see the settled values, and each one that fails is said with its line. */
static void
test_assertions(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char expected[512];

	/* One that holds, on a name assigned later. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	accept(&fixture, "ASSERT(y == 5, \"m\")\ny = 5;\nSECTIONS { }", objects, 1);
	stop(&fixture);

	/* Two that fail are both said. */
	start(&fixture, &zc_target_x86_64, "SECTIONS {\n}\nASSERT(0, \"m\")\nASSERT(1 == 2, \"n\")\n");
	CHECK_I64(run(&fixture, objects, 1, STAGE_LAYOUT), -1);
	sprintf(expected, "%s:3: error: ASSERT failed: m", script_path);
	CHECK_I64(said(&fixture, expected), 1);
	sprintf(expected, "%s:4: error: ASSERT failed: n", script_path);
	CHECK_I64(said(&fixture, expected), 1);
	stop(&fixture);

	/* A name assigned twice has, at an ASSERT between, the value of that place. */
	accept(&fixture, "x = 1;\nASSERT(x == 1, \"m\")\nx += 1;\nSECTIONS { }", objects, 1);
	CHECK_U64(value_of(&fixture, "x"), 2);
	stop(&fixture);
	refuse("x = 1;\nASSERT(x == 2, \"x is 2 here\")\nx += 1;\nSECTIONS { }", objects[0], "ASSERT failed: x is 2 here");
	free_objects(objects, 1);
}

/* The operators are unsigned, and only the side that decides is evaluated. */
static void
test_expressions(
	void)
{
	static const char script[] =
		"SECTIONS {\n"
		"\ta = 1 ? 2 : (1 / 0);\n"
		"\tb = 0 && (1 / 0);\n"
		"\tc = 1 << 64;\n"
		"\td = -1 / 2;\n"
		"\te = -1 > 0;\n"
		"\tf = MAX(3, -1);\n"
		"\tg = ALIGN(5, 8);\n"
		"\th = ~0 >> 63;\n"
		"\ti = MIN(3, -1);\n"
		"\tj = 7 % 4 + 6 * 7 - 40;\n"
		"\tk = (12 & 10) | (1 ^ 3);\n"
		"\tl = 1 >= 2 || 3 != 3 || !0;\n"
		"\tm = ABSOLUTE(.) + LOADADDR(.a) + ALIGNOF(.a) + SIZEOF(.no);\n"
		"\t.a 0x3000 : AT(0x7000) { *(.data) }\n"
		"}\n";
	static const char *const names[] = { "a", "b", "c", "d", "e", "f", "g", "h", "i", "j", "k", "l", "m" };
	static const uint64_t values[] = {
		2, 0, 0, UINT64_C(0x7fffffffffffffff), 1, UINT64_C(0xffffffffffffffff), 8, 1, 3, 5, 10, 1, 0x7008
	};
	struct fixture fixture;
	struct zc_obj *objects[1];
	size_t index;

	/* m reads a section described later: AT(), its alignment, and the size of one that is not there. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	accept(&fixture, script, objects, 1);
	for (index = 0; index < ZC_COUNTOF(names); index++)
		CHECK_U64(value_of(&fixture, names[index]), values[index]);
	stop(&fixture);
	refuse("SECTIONS { x = 1 / 0; }", objects[0], "division by zero");
	refuse("SECTIONS { x = 5 % 0; }", objects[0], "division by zero");
	refuse("SECTIONS { x = ALIGN(1, 3); }", objects[0], "the alignment 0x3 is not a power of two");
	refuse("SECTIONS { x = ALIGN(1, 0); }", objects[0], "the alignment 0x0 is not a power of two");
	refuse("SECTIONS { x = ALIGN(-2, 4); }", objects[0], "the alignment 0x4 is too large");
	free_objects(objects, 1);
}

/* Names that have no value, sections that are not there, and the ends of an orphan. */
static void
test_symbol_errors(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj *object;
	uint32_t section;

	/* A weak reference to an undefined name, a symbol in a section the script drops, and an orphan "set". */
	object = new_object(&zc_target_x86_64);
	section = add_section(object, ".gone", ZC_SHT_PROGBITS, DATA, 4, 4);
	add_global(object, "gone", section, 0);
	add_reference(object, "weak", ZC_STB_WEAK);
	add_section(object, "set", ZC_SHT_PROGBITS, DATA, 1, 6);
	objects[0] = object;
	refuse("SECTIONS { x = nope; }", object, "the symbol `nope' in the linker script is not defined");
	refuse("SECTIONS { x = weak; }", object, "the symbol `weak' in the linker script is not defined");
	refuse("SECTIONS { x = gone; /DISCARD/ : { *(.gone) } }", object, "the symbol `gone' in the linker script is not defined");
	refuse("SECTIONS { x = ADDR(.no); }", object, "the output section `.no' does not exist");
	refuse("SECTIONS { x = __start_nothere; }", object, "the symbol `__start_nothere' in the linker script is not defined");
	accept(&fixture, "SECTIONS { x = SIZEOF(.no); n = __stop_set - __start_set; }", objects, 1);
	CHECK_U64(value_of(&fixture, "x"), 0);
	CHECK_U64(value_of(&fixture, "n"), 6);
	stop(&fixture);
	free_objects(objects, 1);
}

/* Zero-filled memory placed among code reads as zeros; the gaps keep the fill. */
static void
test_nobits_in_code(
	void)
{
	static const unsigned char expected[16] = {
		0xc3, 0xcc, 0xcc, 0xcc, 0x00, 0x00, 0x00, 0x00,
		0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc, 0xcc
	};
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	uint32_t code;
	const struct lk_output_section *output;
	int status;

	/* One byte of code, then 4 of zeros, then up to 16. */
	objects[0] = new_object(&zc_target_x86_64);
	code = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, CODE, 1, 0);
	section = zc_obj_section_at(objects[0], code);
	zc_buf_putc(&section->data, 0xc3);
	section->size = 1;
	add_section(objects[0], ".bss", ZC_SHT_NOBITS, DATA, 4, 4);
	start(&fixture, &zc_target_x86_64, "SECTIONS { .text 0x1000 : { *(.text) *(.bss) . = ALIGN(16); } }");
	status = run(&fixture, objects, 1, STAGE_IMAGE);
	CHECK_I64(status, 0);
	if (status == 0) {
		output = output_named(&fixture, ".text");
		CHECK_U64(output->size, 16);
		CHECK(memcmp(fixture.ctx.image.data + output->offset, expected, sizeof(expected)) == 0);
	}
	stop(&fixture);
	free_objects(objects, 1);
}

/* ENTRY() names the symbol the output starts at. */
static void
test_entry(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	uint32_t code;

	/* At offset 4 of the code. */
	objects[0] = new_object(&zc_target_x86_64);
	code = add_section(objects[0], ".text", ZC_SHT_PROGBITS, CODE, 4, 8);
	add_global(objects[0], "go", code, 4);
	accept(&fixture, "ENTRY(go) SECTIONS { .text 0x1000 : { *(.text) } }", objects, 1);
	CHECK_U64(fixture.ctx.entry, 0x1004);
	CHECK_U64(fixture.ctx.base, 0);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A link to the file: the load addresses, no header for an empty section, an absolute symbol, and the map. */
static void
test_whole_link(
	void)
{
	static unsigned char bytes[65536];
	static char map[65536];
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_elf_ehdr ehdr;
	struct zc_elf_phdr phdr;
	struct zc_elf_shdr shdr;
	struct zc_elf_shdr names;
	struct zc_elf_shdr symbols;
	struct zc_elf_shdr strings;
	struct zc_elf_sym symbol;
	struct lk_input inputs[1];
	const char *name;
	uint32_t data;
	size_t length;
	size_t index;
	unsigned long data_headers;
	unsigned long empty_headers;
	unsigned long absolute;
	FILE *file;
	int status;
	int same;

	/* Data loaded at 0x9000, an empty section and an absolute symbol. */
	objects[0] = new_object(&zc_target_x86_64);
	data = add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 8, 8);
	add_global(objects[0], "d", data, 0);
	start(&fixture, &zc_target_x86_64, "SECTIONS { x = 0x1234; .data 0x1000 : AT(0x9000) { *(.data) } .none : { } }");
	fixture.options.map_file = map_path;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = objects[0];
	inputs[0].name = "a.o";
	status = lk_link(&fixture.options, inputs, 1, &fixture.diag);
	CHECK_I64(status, 0);
	stop(&fixture);
	free_objects(objects, 1);
	if (status != 0)
		return;

	/* The whole file and map. */
	file = fopen(output_path, "rb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(bytes, 1, sizeof(bytes), file);
	fclose(file);
	CHECK(length > 64U);
	zc_elf_get_ehdr(bytes, &ehdr);
	CHECK_U64(ehdr.phnum, 1);
	zc_elf_get_phdr(bytes + ehdr.phoff, &phdr);
	CHECK_U64(phdr.vaddr, 0x1000);
	CHECK_U64(phdr.paddr, 0x9000);

	/* The section headers and the symbols. */
	zc_elf_get_shdr(bytes + ehdr.shoff + (uint64_t)ehdr.shstrndx * ehdr.shentsize, &names);
	data_headers = 0;
	empty_headers = 0;
	memset(&symbols, 0, sizeof(symbols));
	for (index = 0; index < ehdr.shnum; index++) {
		zc_elf_get_shdr(bytes + ehdr.shoff + index * ehdr.shentsize, &shdr);
		name = (const char *)bytes + names.offset + shdr.name;
		same = strcmp(name, ".data");
		if (same == 0)
			data_headers++;
		same = strcmp(name, ".none");
		if (same == 0)
			empty_headers++;
		if (shdr.type == ZC_SHT_SYMTAB)
			symbols = shdr;
	}
	CHECK_U64(data_headers, 1);
	CHECK_U64(empty_headers, 0);
	CHECK(symbols.size != 0);
	if (symbols.size == 0)
		return;
	zc_elf_get_shdr(bytes + ehdr.shoff + (uint64_t)symbols.link * ehdr.shentsize, &strings);
	absolute = 0;
	for (index = 0; index < symbols.size / symbols.entsize; index++) {
		zc_elf_get_sym(bytes + symbols.offset + index * symbols.entsize, &symbol);
		name = (const char *)bytes + strings.offset + symbol.name;
		same = strcmp(name, "x");
		if (same == 0 && symbol.shndx == ZC_SHN_ABS && symbol.value == 0x1234)
			absolute++;
	}
	CHECK_U64(absolute, 1);

	/* The map names the section and its member. */
	file = fopen(map_path, "rb");
	CHECK(file != NULL);
	if (file == NULL)
		return;
	length = fread(map, 1, sizeof(map) - 1U, file);
	map[length] = '\0';
	fclose(file);
	CHECK(strstr(map, ".data 0x0000000000001000 0x8\n") != NULL);
	CHECK(strstr(map, "  a.o(.data) 0x0000000000001000 0x8\n") != NULL);
}

/* An orphan has no line: an error about it names the script alone. */
static void
test_orphan_overflow(
	void)
{
	struct fixture fixture;
	struct zc_obj *objects[1];
	char expected[512];
	char text[2048];

	/* The orphan would end past the last address. */
	objects[0] = new_object(&zc_target_x86_64);
	add_section(objects[0], ".data", ZC_SHT_PROGBITS, DATA, 4, 16);
	start(&fixture, &zc_target_x86_64, "SECTIONS { . = 0xfffffffffffffff8; ASSERT(1, \"m\") }");
	CHECK_I64(run(&fixture, objects, 1, STAGE_LAYOUT), -1);
	sprintf(expected, "%s: error: the output section `.data' does not fit in the address space", script_path);
	CHECK_I64(said(&fixture, expected), 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(strstr(text, ":0:") == NULL);
	stop(&fixture);
	free_objects(objects, 1);
}

/* A table the script puts in a NOLOAD section stops the link before the layout, and no file is written. */
static void
test_link_stops(
	void)
{
	static const unsigned char move[7] = { 0x48, 0x8b, 0x05, 0, 0, 0, 0 };
	struct fixture fixture;
	struct zc_obj *objects[1];
	struct zc_obj_section *section;
	struct lk_input inputs[1];
	uint32_t code;
	uint32_t name;
	size_t index;
	char text[2048];
	FILE *file;
	char none[300];

	/* A load through the table of an undefined weak name, which keeps a slot. */
	objects[0] = new_object(&zc_target_x86_64);
	code = zc_obj_add_section(objects[0], ".text", ZC_SHT_PROGBITS, CODE, 1, 0);
	section = zc_obj_section_at(objects[0], code);
	for (index = 0; index < sizeof(move); index++)
		zc_buf_putc(&section->data, move[index]);
	section->size = sizeof(move);
	name = add_reference(objects[0], "w", ZC_STB_WEAK);
	zc_obj_add_reloc(objects[0], code, 3, ZC_R_X86_64_REX_GOTPCRELX, name, -4);
	start(&fixture, &zc_target_x86_64, "SECTIONS { .text 0x1000 : { *(.text) } .g (NOLOAD) : { *(.got) } }\nASSERT(0, \"m\")\n");
	sprintf(none, "%s.none", output_path);
	fixture.options.output = none;
	memset(inputs, 0, sizeof(inputs));
	inputs[0].object = objects[0];
	inputs[0].name = "a.o";
	CHECK_I64(lk_link(&fixture.options, inputs, 1, &fixture.diag), -1);
	CHECK_I64(said(&fixture, "the linker script puts the global offset table in a NOLOAD section"), 1);
	diag_text(&fixture, text, sizeof(text));
	CHECK(strstr(text, "ASSERT failed") == NULL);
	file = fopen(none, "rb");
	CHECK(file == NULL);
	if (file != NULL)
		fclose(file);
	stop(&fixture);
	free_objects(objects, 1);
}
