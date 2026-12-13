/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of how the i386 parts are connected to the tools.
 *
 * The tables the three switches return for the i386 CPU are checked field by
 * field against the register convention and the relocation numbers of the
 * psABI.  A static link of an object of every relocation type that needs no
 * table is checked byte by byte, with the expected bytes worked out by hand
 * from the relocation formulas (S + A, S + A - P) and the static base of the
 * target (0x400000, the text at the next page, so the first symbol of .text is
 * at 0x401000).  The tools as programs are driven too: the assembler with the
 * i386 target and the linker with the elf_i386 emulation.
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
#include "i386/i386.h"

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x4000U

/* The size of the .text of the test object. */
#define TEXT_SIZE 24U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS 0x401000UL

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
	sprintf(path, "%s/zcc-i386link-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Checks that every pointer of two code generator tables that must be shared is equal. */
static void
check_same_hooks(
	const struct cg_target_ops *ops)
{
	/* The eight functions of the code generator, whichever register table is used. */
	CHECK(ops->lower_function == i386_lower_function);
	CHECK(ops->operand_info == i386_operand_info);
	CHECK(ops->successors == i386_successors);
	CHECK(ops->spill_code == i386_spill_code);
	CHECK(ops->finish_frame == i386_finish_frame);
	CHECK(ops->emit_body == i386_emit_body);
	CHECK(ops->register_name == i386_register_name);
}

/* Checks the register classes of one code generator table: the lists of registers, in order, and the saved set. */
static void
check_classes(
	const struct cg_target_ops *ops,
	const cg_reg *allocatable,
	unsigned allocatable_count)
{
	const struct cg_reg_class *class_gpr;
	unsigned index;

	/* One class, the general registers, whose spill slot is one word. */
	CHECK_U64(ops->class_count, 1);
	class_gpr = &ops->classes[I386_CLASS_GPR];
	CHECK_STR(class_gpr->name, "gpr");
	CHECK_U64(class_gpr->spill_size, 4);

	/* The allocatable registers in the order given, ended by the terminator. */
	for (index = 0; index < allocatable_count; index++)
		CHECK_U64(class_gpr->allocatable[index], allocatable[index]);
	CHECK_U64(class_gpr->allocatable[allocatable_count], CG_REG_NONE);

	/* The two spill scratch registers are esi and edi. */
	CHECK_U64(class_gpr->scratch[0], I386_ESI);
	CHECK_U64(class_gpr->scratch[1], I386_EDI);
	CHECK_U64(class_gpr->scratch[2], CG_REG_NONE);

	/* ebx, esi and edi are the registers a callee must save (the psABI's table of registers). */
	CHECK_U64(class_gpr->callee_saved, ((uint64_t)1 << I386_EBX) | ((uint64_t)1 << I386_ESI) | ((uint64_t)1 << I386_EDI));
}

/* Checks what the switches of the assembler, the code generator and the linker return for i386. */
static void
test_tables(void)
{
	static const cg_reg plain[4] = { I386_EAX, I386_ECX, I386_EDX, I386_EBX };
	static const cg_reg position_independent[3] = { I386_EAX, I386_ECX, I386_EDX };
	const struct as_target_ops *as_ops;
	const struct cg_target_ops *cg_ops;
	const struct lk_target_ops *lk_ops;
	struct zc_diag diag;
	struct ir_module module;
	FILE *stream;

	/* The assembler's table is the encoder's, over the i386 target, with the hash as the comment character. */
	as_ops = as_target_ops_for(ZC_ARCH_I386);
	CHECK(as_ops == &i386_as_target_ops);
	CHECK(as_ops->target == &zc_target_i386);
	CHECK_STR(as_ops->comment_chars, "#");
	CHECK(as_ops->instruction == i386_as_instruction);
	CHECK(as_ops->apply_fixup == i386_as_apply_fixup);
	CHECK(as_ops->modifier == i386_as_modifier);
	CHECK(as_ops->directive == i386_as_directive);
	CHECK(as_ops->data_reloc == i386_as_data_reloc);
	CHECK(as_ops->fill_code == i386_as_fill_code);

	/* The code generator's table has all four general registers to allocate. */
	cg_ops = cg_target_ops_for(ZC_ARCH_I386);
	CHECK(cg_ops == &i386_cg_target_ops);
	CHECK(cg_ops->target == &zc_target_i386);
	check_same_hooks(cg_ops);
	check_classes(cg_ops, plain, 4);

	/* The table for position-independent code keeps ebx out of the allocation. */
	CHECK(i386_cg_target_ops_pic.target == &zc_target_i386);
	check_same_hooks(&i386_cg_target_ops_pic);
	check_classes(&i386_cg_target_ops_pic, position_independent, 3);

	/* The module picks the variant by its pic flag; the other targets have none. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test_i386_link", stream);
	ir_module_init(&module, &zc_target_i386, &diag);
	module.pic = 0;
	CHECK(cg_target_ops_for_module(&module) == &i386_cg_target_ops);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &i386_cg_target_ops_pic);
	ir_module_free(&module);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &x64_cg_target_ops);
	ir_module_free(&module);
	fclose(stream);

	/* The linker's table has the dynamic relocation numbers of the psABI: RELATIVE 8, GLOB_DAT 6, JMP_SLOT 7, 32 1, TPOFF 14, DTPMOD32 35, DTPOFF32 36. */
	lk_ops = lk_target_ops_for(ZC_ARCH_I386);
	CHECK(lk_ops == &i386_lk_target_ops);
	CHECK(lk_ops->target == &zc_target_i386);
	CHECK(lk_ops->scan != NULL);
	CHECK(lk_ops->apply != NULL);
	CHECK(lk_ops->write_plt_entry != NULL);
	CHECK_U64(lk_ops->plt_entry_size, 16);
	CHECK_U64(lk_ops->dyn_relative, ZC_R_386_RELATIVE);
	CHECK_U64(lk_ops->dyn_glob_dat, ZC_R_386_GLOB_DAT);
	CHECK_U64(lk_ops->dyn_jump_slot, ZC_R_386_JUMP_SLOT);
	CHECK_U64(lk_ops->dyn_abs64, ZC_R_386_32);
	CHECK_U64(lk_ops->dyn_tpoff64, ZC_R_386_TLS_TPOFF);
	CHECK_U64(lk_ops->dyn_dtpmod64, ZC_R_386_TLS_DTPMOD32);
	CHECK_U64(lk_ops->dyn_dtpoff64, ZC_R_386_TLS_DTPOFF32);
	CHECK_I64(lk_ops->tls_dtv_bias, 0);
	CHECK_U64(lk_ops->text_fill, 0xcc);

	/* The numbers themselves, from the psABI's table of relocation types. */
	CHECK_U64(ZC_R_386_RELATIVE, 8);
	CHECK_U64(ZC_R_386_GLOB_DAT, 6);
	CHECK_U64(ZC_R_386_JUMP_SLOT, 7);
	CHECK_U64(ZC_R_386_TLS_TPOFF, 14);
	CHECK_U64(ZC_R_386_TLS_DTPMOD32, 35);
	CHECK_U64(ZC_R_386_TLS_DTPOFF32, 36);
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
	zc_obj_init(object, &zc_target_i386);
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

/* Links one in-memory object for i386 into a file of the given kind: lk_link's status. */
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
	lk_options_init(&options, &zc_target_i386);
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
	 * Worked by hand (S symbol, A addend, P the place; .text at 0x401000):
	 *   0  R_386_32     abs32 + 0x10     = 0x12345678 + 0x10          = 0x12345688
	 *   4  R_386_PC32   _start - 4       = 0x401000 - 4 - 0x401004    = -8
	 *   8  R_386_PLT32  far_away - 4     = 0x500000 - 4 - 0x401008    = 0xfeff4 (a static link has no PLT)
	 *  12  R_386_16     abs16 + 1        = 0x1234 + 1                 = 0x1235
	 *  14  R_386_8      abs8 + 0x80      = 0x7f + 0x80                = 0xff
	 *  15  R_386_PC8    _start           = 0x401000 - 0x40100f        = -15
	 *  16  R_386_PC16   _start           = 0x401000 - 0x401010        = -16
	 *  18  R_386_NONE   _start           = nothing written
	 */
	static const unsigned char expected[TEXT_SIZE] = {
		0x88, 0x56, 0x34, 0x12, 0xf8, 0xff, 0xff, 0xff, 0xf4, 0xef, 0x0f, 0x00, 0x35, 0x12, 0xff, 0xf1,
		0xf0, 0xff, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa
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
	zc_obj_add_reloc(object, text_index, 0, ZC_R_386_32, abs32, 0x10);
	zc_obj_add_reloc(object, text_index, 4, ZC_R_386_PC32, start, -4);
	zc_obj_add_reloc(object, text_index, 8, ZC_R_386_PLT32, far_symbol, -4);
	zc_obj_add_reloc(object, text_index, 12, ZC_R_386_16, abs16, 1);
	zc_obj_add_reloc(object, text_index, 14, ZC_R_386_8, abs8, 0x80);
	zc_obj_add_reloc(object, text_index, 15, ZC_R_386_PC8, start, 0);
	zc_obj_add_reloc(object, text_index, 16, ZC_R_386_PC16, start, 0);
	zc_obj_add_reloc(object, text_index, 18, ZC_R_386_NONE, start, 0);

	/* The link of a static executable. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_i386_link", log);
	file_path(output, sizeof(output), "static.out");
	status = link_object(object, LK_OUTPUT_EXEC, output, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	/* The output is a 32-bit little-endian executable of the i386 machine whose text is as worked out. */
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + TEXT_SIZE);
	if (length > TEXT_OFFSET + TEXT_SIZE) {
		CHECK_U64(bytes[4], 1);
		CHECK_U64(bytes[5], 1);
		CHECK_U64(bytes[16], 2);
		CHECK_U64(bytes[18], 3);
		CHECK_U64(bytes[24] | (bytes[25] << 8) | (bytes[26] << 16) | ((unsigned long)bytes[27] << 24), TEXT_ADDRESS);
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
	zc_diag_init(&diag, "test_i386_link", log);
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

/* Checks the relocations the linker's i386 part refuses for now. */
static void
test_refused(void)
{
	/* A 16-bit field cannot hold 0x1234 + 0xedcc = 0x10000. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_16, 1, 0, 0xedcc, "does not fit the field");

	/* An 8-bit field cannot hold 0x7f + 0x81 = 0x100, nor a PC-relative one the distance to an address 4 MiB away. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_8, 2, 0, 0x81, "does not fit the field");
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_PC8, 1, 0, 0, "does not fit the field");

	/* The types that need the global offset table or a rewrite of the instructions are not made yet. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_GOT32, 0, 0, 0, "global offset table");
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_GOTOFF, 0, 0, 0, "global offset table");
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_GOTPC, 0, 0, 0, "global offset table");
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_TLS_LE, 0, 0, 0, "thread-local");

	/* A type only a dynamic linker writes. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_RELATIVE, 0, 0, 0, "dynamic linker");

	/* A 32-bit field at the last two bytes of the section reaches past its end. */
	check_refused(LK_OUTPUT_EXEC, ZC_R_386_32, 0, TEXT_SIZE - 2U, 0, "extends past the end");

	/* The outputs that need dynamic relocations are not made yet, even for a relocation that needs nothing. */
	check_refused(LK_OUTPUT_PIE, ZC_R_386_PC32, 0, 0, -4, "dynamic i386 output");
	check_refused(LK_OUTPUT_SHARED, ZC_R_386_PC32, 0, 0, -4, "dynamic i386 output");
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
	 * movl $1, %eax is b8 01 00 00 00 (5 bytes); call _start at 5 is e8 and a displacement of
	 * 0x401000 - (0x401005 + 5) = -10, f6 ff ff ff; ret at 10 is c3; .long _start at 11 is 0x00401000.
	 */
	static const unsigned char expected[15] = {
		0xb8, 0x01, 0x00, 0x00, 0x00, 0xe8, 0xf6, 0xff, 0xff, 0xff, 0xc3, 0x00, 0x10, 0x40, 0x00
	};
	static const char source[] = "\t.text\n\t.globl _start\n_start:\n\tmovl $1, %eax\n\tcall _start\n\tret\n\t.long _start\n";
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

	/* The assembler makes an i386 object named by --target. */
	sprintf(arguments, "--target=i386 '%s' -o '%s'", assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);

	/* The linker chooses i386 by the elf_i386 emulation, in both spellings of the option. */
	sprintf(arguments, "-m elf_i386 -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + sizeof(expected));
	if (length > TEXT_OFFSET + sizeof(expected)) {
		CHECK_U64(bytes[4], 1);
		CHECK_U64(bytes[18], 3);
		CHECK_MEM(bytes + TEXT_OFFSET, expected, sizeof(expected));
	}
	remove(output);
	sprintf(arguments, "-melf_i386 -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + sizeof(expected));
	remove(output);

	/* The target may be named instead. */
	sprintf(arguments, "--target=i386 -static -o '%s' '%s'", output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + sizeof(expected));
	remove(output);

	/* An emulation of another CPU refuses the i386 object, and an unknown emulation is refused. */
	sprintf(arguments, "-m elf_x86_64 -static -o '%s' '%s'", output, object);
	CHECK(run_tool("ld", arguments) != 0);
	sprintf(arguments, "-m elf_i386x -static -o '%s' '%s'", output, object);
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
	status = check_report("test_i386_link");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
