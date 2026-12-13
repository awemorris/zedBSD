/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of how the m68k parts are connected to the tools.
 *
 * The tables the three switches return for the m68k CPU are checked field by
 * field against the register convention of the GNU m68k ABI and the
 * numbering of the registers.  A static link of an object of every
 * relocation type that needs no table is checked byte by byte, with the
 * expected bytes worked out by hand from the relocation formulas (S + A,
 * S + A - P) and the static base of the target (0x40400000, the text at the
 * next page, so the first symbol of .text is at 0x40401000); the fields are
 * big endian.  The tools as programs are driven too: the assembler with the
 * m68k target and the linker with the m68kelf emulation.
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
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "ld/ld.h"
#include "x86_64/x64.h"
#include "m68k/m68k.h"

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x4000U

/* The size of the .text of the test object. */
#define TEXT_SIZE 24U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS 0x40401000UL

/* The file offset of .text in the output. */
#define TEXT_OFFSET 0x1000U

/* The name a test file gets: a directory the host allows, the process and the tag. */
static void
file_path(
	char *path,
	size_t size,
	const char *tag)
{
	const char *directory;

	/* The temporary directory of the test run. */
	directory = getenv("TMPDIR");
	if (directory == NULL || directory[0] == '\0')
		directory = "/tmp";
	CHECK(strlen(directory) + strlen(tag) + 40U < size);
	sprintf(path, "%s/zcc-m68klink-%lu-%s", directory, (unsigned long)getpid(), tag);
}

/* Reads a whole file into bytes (FILE_MAX at most); returns its length, or 0. */
static size_t
read_file(
	const char *path,
	unsigned char *bytes)
{
	FILE *file;
	size_t length;

	/* The file, or nothing when it is not there. */
	file = fopen(path, "rb");
	if (file == NULL)
		return 0;
	length = fread(bytes, 1, FILE_MAX, file);
	fclose(file);
	return length;
}

/* Reads what a diagnostic file holds into text. */
static void
diag_text(
	FILE *log,
	char *text,
	size_t size)
{
	size_t length;

	/* From the start to the end. */
	fflush(log);
	rewind(log);
	length = fread(text, 1, size - 1U, log);
	text[length] = '\0';
}

/* Checks the lists of registers of one class, in order, with the terminators. */
static void
check_class(
	const struct cg_reg_class *class_info,
	const char *name,
	const cg_reg *allocatable,
	unsigned allocatable_count,
	cg_reg scratch_first,
	cg_reg scratch_second,
	uint64_t callee_saved)
{
	unsigned index;

	/* A spilled value is one word in both classes. */
	CHECK_STR(class_info->name, name);
	CHECK_U64(class_info->spill_size, 4);

	/* The allocatable registers in the order given, ended by the terminator. */
	for (index = 0; index < allocatable_count; index++)
		CHECK_U64(class_info->allocatable[index], allocatable[index]);
	CHECK_U64(class_info->allocatable[allocatable_count], CG_REG_NONE);

	/* The two spill scratch registers, ended by the terminator. */
	CHECK_U64(class_info->scratch[0], scratch_first);
	CHECK_U64(class_info->scratch[1], scratch_second);
	CHECK_U64(class_info->scratch[2], CG_REG_NONE);

	/* The registers a callee must save. */
	CHECK_U64(class_info->callee_saved, callee_saved);
}

/* Checks what the switches of the assembler, the code generator and the linker return for m68k. */
static void
test_tables(void)
{
	static const cg_reg data[6] = { M68K_D0, M68K_D1, M68K_D2, M68K_D3, M68K_D4, M68K_D5 };
	static const cg_reg address[4] = { M68K_A0, M68K_A1, M68K_A2, M68K_A3 };
	const struct as_target_ops *as_ops;
	const struct cg_target_ops *cg_ops;
	const struct lk_target_ops *lk_ops;
	struct zc_diag diag;
	struct ir_module module;
	FILE *stream;

	/* The numbering the masks below are worked out from: d0 is 1, a0 is 9. */
	CHECK_U64(M68K_D0, 1);
	CHECK_U64(M68K_D2, 3);
	CHECK_U64(M68K_D7, 8);
	CHECK_U64(M68K_A0, 9);
	CHECK_U64(M68K_A2, 11);
	CHECK_U64(M68K_A5, 14);
	CHECK_U64(M68K_CLASS_DATA, 0);
	CHECK_U64(M68K_CLASS_ADDR, 1);

	/* The assembler's table is the encoder's, over the m68k target, with the bar as the comment character. */
	as_ops = as_target_ops_for(ZC_ARCH_M68K);
	CHECK(as_ops == &m68k_as_target_ops);
	CHECK(as_ops->target == &zc_target_m68k);
	CHECK_STR(as_ops->comment_chars, "|");
	CHECK(as_ops->instruction == m68k_as_instruction);
	CHECK(as_ops->apply_fixup == m68k_as_apply_fixup);
	CHECK(as_ops->modifier == m68k_as_modifier);
	CHECK(as_ops->directive == m68k_as_directive);
	CHECK(as_ops->data_reloc == m68k_as_data_reloc);
	CHECK(as_ops->fill_code == m68k_as_fill_code);

	/* The code generator's table has the functions of the code generator and two classes. */
	cg_ops = cg_target_ops_for(ZC_ARCH_M68K);
	CHECK(cg_ops == &m68k_cg_target_ops);
	CHECK(cg_ops->target == &zc_target_m68k);
	CHECK(cg_ops->lower_function == m68k_lower_function);
	CHECK(cg_ops->operand_info == m68k_operand_info);
	CHECK(cg_ops->successors == m68k_successors);
	CHECK(cg_ops->spill_code == m68k_spill_code);
	CHECK(cg_ops->finish_frame == m68k_finish_frame);
	CHECK(cg_ops->emit_body == m68k_emit_body);
	CHECK(cg_ops->register_name == m68k_register_name);
	CHECK_U64(cg_ops->class_count, 2);

	/* The data registers: d0 to d5 to allocate, d6 and d7 to reload spills, d2 to d7 (bits 3 to 8) saved by the callee. */
	check_class(&cg_ops->classes[M68K_CLASS_DATA], "data", data, 6, M68K_D6, M68K_D7, 0x1f8U);

	/* The address registers: a0 to a3 to allocate, a4 and a5 to reload spills, a2 to a5 (bits 11 to 14) saved by the callee. */
	check_class(&cg_ops->classes[M68K_CLASS_ADDR], "addr", address, 4, M68K_A4, M68K_A5, 0x7800U);

	/* The module's pic flag does not pick another table: m68k has one variant. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test_m68k_link", stream);
	ir_module_init(&module, &zc_target_m68k, &diag);
	module.pic = 0;
	CHECK(cg_target_ops_for_module(&module) == &m68k_cg_target_ops);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &m68k_cg_target_ops);
	ir_module_free(&module);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &x64_cg_target_ops);
	ir_module_free(&module);
	fclose(stream);

	/* The linker's table has no entry in the procedure linkage table and no dynamic relocation number. */
	lk_ops = lk_target_ops_for(ZC_ARCH_M68K);
	CHECK(lk_ops == &m68k_lk_target_ops);
	CHECK(lk_ops->target == &zc_target_m68k);
	CHECK(lk_ops->scan != NULL);
	CHECK(lk_ops->apply != NULL);
	CHECK(lk_ops->write_plt_entry != NULL);
	CHECK_U64(lk_ops->plt_entry_size, 0);
	CHECK_U64(lk_ops->dyn_relative, 0);
	CHECK_U64(lk_ops->dyn_glob_dat, 0);
	CHECK_U64(lk_ops->dyn_jump_slot, 0);
	CHECK_U64(lk_ops->dyn_abs64, 0);
	CHECK_U64(lk_ops->dyn_tpoff64, 0);
	CHECK_U64(lk_ops->dyn_dtpmod64, 0);
	CHECK_U64(lk_ops->dyn_dtpoff64, 0);
	CHECK_I64(lk_ops->tls_dtv_bias, 0);
	CHECK_U64(lk_ops->text_fill, 0);
}

/*
 * Makes the test object: .text of TEXT_SIZE bytes of 0xaa, the symbols _start (the first byte of .text) and
 * four absolute ones, and no relocation yet.
 */
static struct zc_obj *
make_object(
	uint32_t *text_index,
	uint32_t *start,
	uint32_t *abs32,
	uint32_t *far_symbol,
	uint32_t *abs16,
	uint32_t *abs8)
{
	struct zc_obj *object;
	struct zc_obj_section *text;
	uint64_t position;

	/* The section, filled so that an unwritten byte shows. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, &zc_target_m68k);
	*text_index = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	text = zc_obj_section_at(object, *text_index);
	text->size = TEXT_SIZE;
	for (position = 0; position < TEXT_SIZE; position++)
		zc_buf_putc(&text->data, 0xaa);

	/* The symbols the relocations name. */
	*start = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, *text_index, 0, 4);
	*abs32 = zc_obj_add_symbol(object, "abs32", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12345678UL, 0);
	*far_symbol = zc_obj_add_symbol(object, "far_away", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x500000UL, 0);
	*abs16 = zc_obj_add_symbol(object, "abs16", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);
	*abs8 = zc_obj_add_symbol(object, "abs8", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x7f, 0);
	return object;
}

/* Links one in-memory object for m68k into a file of the given kind: lk_link's status. */
static int
link_object(
	struct zc_obj *object,
	enum lk_output_kind kind,
	const char *output,
	struct zc_diag *diag)
{
	struct lk_options options;
	struct lk_input input;

	/* The real relocation part of the target is used: no override. */
	lk_options_init(&options, &zc_target_m68k);
	options.kind = kind;
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	return lk_link(&options, &input, 1, diag);
}

/* Links an object with every relocation that needs no table and checks the bytes of .text. */
static void
test_static_link(void)
{
	/*
	 * Worked by hand (S symbol, A addend, P the place; .text at 0x40401000; every field big endian):
	 *   0  R_68K_32    abs32 + 0x10      = 0x12345678 + 0x10                  = 0x12345688
	 *   4  R_68K_PC32  _start - 4        = 0x40401000 - 4 - 0x40401004        = -8
	 *   8  R_68K_PC32  far_away - 4      = 0x500000 - 4 - 0x40401008          = -0x3ff0100c = 0xc00feff4
	 *  12  R_68K_16    abs16 + 1         = 0x1234 + 1                         = 0x1235
	 *  14  R_68K_8     abs8 + 0x80       = 0x7f + 0x80                        = 0xff
	 *  15  R_68K_PC8   _start            = 0x40401000 - 0x4040100f            = -15
	 *  16  R_68K_PC16  _start            = 0x40401000 - 0x40401010            = -16
	 *  18  R_68K_NONE  _start            = nothing written
	 *  20  R_68K_32    abs32             = 0x12345678, the last four bytes of the section
	 */
	static const unsigned char expected[TEXT_SIZE] = {
		0x12, 0x34, 0x56, 0x88, 0xff, 0xff, 0xff, 0xf8, 0xc0, 0x0f, 0xef, 0xf4, 0x12, 0x35, 0xff, 0xf1,
		0xff, 0xf0, 0xaa, 0xaa, 0x12, 0x34, 0x56, 0x78
	};
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	unsigned char bytes[FILE_MAX];
	uint32_t text_index;
	uint32_t start;
	uint32_t abs32;
	uint32_t far_symbol;
	uint32_t abs16;
	uint32_t abs8;
	size_t length;
	int status;

	/* The relocations at the offsets the table above lists. */
	object = make_object(&text_index, &start, &abs32, &far_symbol, &abs16, &abs8);
	zc_obj_add_reloc(object, text_index, 0, ZC_R_68K_32, abs32, 0x10);
	zc_obj_add_reloc(object, text_index, 4, ZC_R_68K_PC32, start, -4);
	zc_obj_add_reloc(object, text_index, 8, ZC_R_68K_PC32, far_symbol, -4);
	zc_obj_add_reloc(object, text_index, 12, ZC_R_68K_16, abs16, 1);
	zc_obj_add_reloc(object, text_index, 14, ZC_R_68K_8, abs8, 0x80);
	zc_obj_add_reloc(object, text_index, 15, ZC_R_68K_PC8, start, 0);
	zc_obj_add_reloc(object, text_index, 16, ZC_R_68K_PC16, start, 0);
	zc_obj_add_reloc(object, text_index, 18, ZC_R_68K_NONE, start, 0);
	zc_obj_add_reloc(object, text_index, 20, ZC_R_68K_32, abs32, 0);

	/* The link of a static executable. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_m68k_link", log);
	file_path(output, sizeof(output), "static.out");
	status = link_object(object, LK_OUTPUT_EXEC, output, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	/* The output is a 32-bit big-endian executable of the m68k machine (type 2, machine 4) whose text is as worked out. */
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + TEXT_SIZE);
	if (length > TEXT_OFFSET + TEXT_SIZE) {
		CHECK_U64(bytes[4], 1);
		CHECK_U64(bytes[5], 2);
		CHECK_U64((bytes[16] << 8) | bytes[17], 2);
		CHECK_U64((bytes[18] << 8) | bytes[19], 4);
		CHECK_U64(((unsigned long)bytes[24] << 24) | (bytes[25] << 16) | (bytes[26] << 8) | bytes[27], TEXT_ADDRESS);
		CHECK_MEM(bytes + TEXT_OFFSET, expected, TEXT_SIZE);
	}
	remove(output);
	zc_obj_free(object);
	free(object);
	fclose(log);
}

/* Links an object with one relocation that must be refused and checks that the link fails with the message. */
static void
check_refused(
	enum lk_output_kind kind,
	uint32_t type,
	uint32_t symbol_kind,
	uint64_t offset,
	int64_t addend,
	const char *message)
{
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[1024];
	uint32_t text_index;
	uint32_t start;
	uint32_t abs32;
	uint32_t far_symbol;
	uint32_t abs16;
	uint32_t abs8;
	uint32_t symbol;
	unsigned char bytes[FILE_MAX];
	int status;

	/* One relocation of the type against the symbol the case names. */
	object = make_object(&text_index, &start, &abs32, &far_symbol, &abs16, &abs8);
	symbol = start;
	if (symbol_kind == 1)
		symbol = abs16;
	if (symbol_kind == 2)
		symbol = abs8;
	zc_obj_add_reloc(object, text_index, offset, type, symbol, addend);

	/* The link fails with the diagnostic and leaves no output. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_m68k_link", log);
	file_path(output, sizeof(output), "refused.out");
	status = link_object(object, kind, output, &diag);
	CHECK_I64(status, -1);
	CHECK(diag.error_count > 0);
	diag_text(log, text, sizeof(text));
	CHECK(strstr(text, message) != NULL);
	if (strstr(text, message) == NULL)
		printf("expected \"%s\" in: %s\n", message, text);
	CHECK_U64(read_file(output, bytes), 0);
	remove(output);
	zc_obj_free(object);
	free(object);
	fclose(log);
}

/* Checks the relocations the linker's m68k part refuses. */
static void
test_refused(void)
{
	/* A 16-bit field cannot hold 0x1234 + 0xedcc = 0x10000. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_16, 1, 0, 0xedcc, "does not fit the field");

	/* An 8-bit field cannot hold 0x7f + 0x81 = 0x100, nor a PC-relative one the distance to an address 1 GiB away. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_8, 2, 0, 0x81, "does not fit the field");
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_PC8, 1, 0, 0, "does not fit the field");
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_PC16, 1, 0, 0, "does not fit the field");

	/* The types of the global offset table, the procedure linkage table, the dynamic linker and thread-local storage are not handled. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_GOT32, 0, 0, 0, "not handled");
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_PLT32, 0, 0, 0, "not handled");
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_RELATIVE, 0, 0, 0, "not handled");
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_TLS_LE32, 0, 0, 0, "not handled");

	/* A 32-bit field at the last two bytes of the section reaches past its end. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_68K_32, 0, TEXT_SIZE - 2U, 0, "extends past the end");

	/* The outputs that need dynamic relocations are not made, even for a relocation that needs nothing. */
	check_refused(LK_OUTPUT_PIE, ZC_R_68K_PC32, 0, 0, -4, "dynamic m68k output");
	check_refused(LK_OUTPUT_SHARED, ZC_R_68K_PC32, 0, 0, -4, "dynamic m68k output");
}

/* Runs a command of a host program of the tools: the exit status, or -1 when it cannot be run. */
static int
run_tool(
	const char *tool,
	const char *arguments)
{
	const char *binary;
	char command[1024];
	int status;

	/* The directory of the host programs comes from the test runner. */
	binary = getenv("ZCC_HOST_BIN");
	CHECK(binary != NULL);
	if (binary == NULL)
		return -1;
	CHECK(strlen(binary) + strlen(tool) + strlen(arguments) + 32U < sizeof(command));
	sprintf(command, "'%s/%s' %s > /dev/null 2>&1", binary, tool, arguments);
	status = system(command);
	if (status == -1)
		return -1;
	return (status >> 8) & 0xff;
}

/* Assembles and links a small program with the tools as programs and checks the bytes. */
static void
test_programs(void)
{
	/*
	 * moveq #1, %d0 is 7001; bsr.l _start at 2 is 61ff and a displacement of
	 * 0x40401000 - (0x40401002 + 2) = -4, ff ff ff fc; rts at 8 is 4e75; .long _start at 10 is 0x40401000.
	 */
	static const unsigned char expected[14] = {
		0x70, 0x01, 0x61, 0xff, 0xff, 0xff, 0xff, 0xfc, 0x4e, 0x75, 0x40, 0x40, 0x10, 0x00
	};
	static const char source[] = "\t.text\n\t.globl _start\n_start:\n\tmoveq #1, %d0 | one\n\tbsr.l _start\n\trts\n\t.long _start\n";
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[1024];
	unsigned char bytes[FILE_MAX];
	size_t length;
	int status;

	/* The files of the program. */
	file_path(assembly, sizeof(assembly), "prog.s");
	file_path(object, sizeof(object), "prog.o");
	file_path(output, sizeof(output), "prog.out");
	status = zc_file_write(assembly, source, strlen(source), 0644);
	CHECK_I64(status, 0);

	/* The assembler makes an m68k object named by --target. */
	sprintf(arguments, "--target=m68k '%s' -o '%s'", assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);

	/* The linker chooses m68k by the m68kelf emulation, in both spellings of the option. */
	sprintf(arguments, "-m m68kelf -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + sizeof(expected));
	if (length > TEXT_OFFSET + sizeof(expected)) {
		CHECK_U64(bytes[4], 1);
		CHECK_U64(bytes[5], 2);
		CHECK_U64((bytes[18] << 8) | bytes[19], 4);
		CHECK_MEM(bytes + TEXT_OFFSET, expected, sizeof(expected));
	}
	remove(output);
	sprintf(arguments, "-mm68kelf -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + sizeof(expected));
	remove(output);

	/* The BFD name of the format is accepted too. */
	sprintf(arguments, "-m elf32-m68k -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + sizeof(expected));
	remove(output);

	/* The target may be named instead. */
	sprintf(arguments, "--target=m68k -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + sizeof(expected));
	remove(output);

	/* An emulation of another CPU refuses the m68k object, and an unknown emulation is refused. */
	sprintf(arguments, "-m elf_x86_64 -static -o '%s' '%s'", output, object);
	CHECK(run_tool("ld", arguments) != 0);
	sprintf(arguments, "-m m68kelfx -static -o '%s' '%s'", output, object);
	CHECK(run_tool("ld", arguments) != 0);
	CHECK_U64(read_file(output, bytes), 0);
	remove(assembly);
	remove(object);
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_tables();
	test_static_link();
	test_refused();
	test_programs();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_link");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
