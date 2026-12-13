/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of how the 32-bit and the 64-bit PowerPC parts are connected to
 * the tools.
 *
 * The tables the switches return for the two CPUs are checked field by field
 * against the register conventions and the relocation numbers of the ABIs.  A
 * static link of an object with relocations that need neither the TOC nor
 * the global offset table is checked byte by byte, with the expected bytes
 * worked out by hand from the relocation formulas (S + A, S + A - P) and the
 * static base of the target (0x40400000 for the 32-bit CPU, 0x100400000 for
 * the 64-bit one, the text at the next page).  The tools as programs are
 * driven too: the assembler with the PowerPC targets and the linker with the
 * elf32ppc and elf64ppc emulations.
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
#include "ppc/ppc.h"

/* A 64-bit number from its two halves (C90 has no 64-bit constants). */
#define Q(high, low)	((((uint64_t)(high)) << 32) | (uint64_t)(low))

/* The most bytes of an output file or a diagnostic these tests keep. */
#define FILE_MAX 0x4000U

/* The file offset of .text in the output. */
#define TEXT_OFFSET 0x1000U

/* The size of the .text of the 32-bit and of the 64-bit test object. */
#define TEXT_SIZE_32 36U
#define TEXT_SIZE_64 40U

/* The address of the first byte of .text in a static link: the target's base and one page. */
#define TEXT_ADDRESS_32 0x40401000UL
#define TEXT_ADDRESS_64 Q(1, 0x00401000UL)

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
	sprintf(path, "%s/zcc-ppclink-%lu-%s", directory, (unsigned long)getpid(), tag);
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

/* Checks that the hooks of a code generator table are the ones of the CPU. */
static void
check_same_hooks(
	const struct cg_target_ops *ops,
	int is_64)
{
	/* The shared hooks, whichever CPU and register table. */
	CHECK(ops->operand_info == ppc_operand_info);
	CHECK(ops->successors == ppc_successors);
	CHECK(ops->emit_body == ppc_emit_body);
	CHECK(ops->register_name == ppc_register_name);

	/* The hooks of the CPU. */
	if (is_64) {
		CHECK(ops->lower_function == p64_lower_function);
		CHECK(ops->spill_code == p64_spill_code);
		CHECK(ops->finish_frame == p64_finish_frame);
	} else {
		CHECK(ops->lower_function == p32_lower_function);
		CHECK(ops->spill_code == p32_spill_code);
		CHECK(ops->finish_frame == p32_finish_frame);
	}
}

/* Checks one register class: the name, the spill size, the list of registers in order, the scratch pair and the saved set. */
static void
check_class(
	const struct cg_reg_class *one,
	const char *name,
	unsigned spill_size,
	const cg_reg *allocatable,
	unsigned allocatable_count,
	cg_reg scratch_first,
	cg_reg scratch_second,
	uint64_t callee_saved)
{
	unsigned index;

	CHECK_STR(one->name, name);
	CHECK_U64(one->spill_size, spill_size);

	/* The allocatable registers in the order given, ended by the terminator. */
	for (index = 0; index < allocatable_count; index++)
		CHECK_U64(one->allocatable[index], allocatable[index]);
	CHECK_U64(one->allocatable[allocatable_count], CG_REG_NONE);

	/* The two spill scratch registers. */
	CHECK_U64(one->scratch[0], scratch_first);
	CHECK_U64(one->scratch[1], scratch_second);
	CHECK_U64(one->scratch[2], CG_REG_NONE);

	/* The registers a callee must save. */
	CHECK_U64(one->callee_saved, callee_saved);
}

/* The register numbers of the hand-written lists below: r1..r31 are 1..31, f0..f31 are 32..63. */
static const cg_reg expected_gpr[25] = {
	3, 4, 5, 6, 7, 8, 9, 10,
	14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30
};
static const cg_reg expected_gpr_pic[24] = {
	3, 4, 5, 6, 7, 8, 9, 10,
	14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29
};
static const cg_reg expected_fpr_32[30] = {
	33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44,
	46, 47, 48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63
};
static const cg_reg expected_fpr_64[30] = {
	33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47, 48,
	49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62
};

/* Checks what the switches of the assembler, the code generator and the linker return for the PowerPC CPUs. */
static void
test_tables(void)
{
	const struct as_target_ops *as_ops;
	const struct cg_target_ops *cg_ops;
	const struct lk_target_ops *lk_ops;
	struct zc_diag diag;
	struct ir_module module;
	FILE *stream;

	/* The assembler's tables are the encoder's over the two targets, with the hash as the comment character. */
	as_ops = as_target_ops_for(ZC_ARCH_PPC32);
	CHECK(as_ops == &p32_as_target_ops);
	CHECK(as_ops->target == &zc_target_ppc32);
	CHECK_STR(as_ops->comment_chars, "#");
	CHECK(as_ops->instruction == p32_as_instruction);
	CHECK(as_ops->apply_fixup == ppc_as_apply_fixup);
	CHECK(as_ops->modifier == ppc_as_modifier);
	CHECK(as_ops->directive == ppc_as_directive);
	CHECK(as_ops->data_reloc == p32_as_data_reloc);
	CHECK(as_ops->fill_code == ppc_as_fill_code);
	as_ops = as_target_ops_for(ZC_ARCH_PPC64);
	CHECK(as_ops == &p64_as_target_ops);
	CHECK(as_ops->target == &zc_target_ppc64);
	CHECK_STR(as_ops->comment_chars, "#");
	CHECK(as_ops->instruction == p64_as_instruction);
	CHECK(as_ops->apply_fixup == ppc_as_apply_fixup);
	CHECK(as_ops->modifier == ppc_as_modifier);
	CHECK(as_ops->directive == ppc_as_directive);
	CHECK(as_ops->data_reloc == p64_as_data_reloc);
	CHECK(as_ops->fill_code == ppc_as_fill_code);

	/* The 32-bit code generator: general registers r3 to r10 and r14 to r30, floating registers f1 to f12 and f14 to f31. */
	cg_ops = cg_target_ops_for(ZC_ARCH_PPC32);
	CHECK(cg_ops == &p32_cg_target_ops);
	CHECK(cg_ops->target == &zc_target_ppc32);
	check_same_hooks(cg_ops, 0);
	CHECK_U64(cg_ops->class_count, 2);
	check_class(&cg_ops->classes[PPC_CLASS_GPR], "gpr", 4, expected_gpr, 25, 11, 12, 0xFFFFC000UL);
	check_class(&cg_ops->classes[PPC_CLASS_FPR], "fpr", 8, expected_fpr_32, 30, 32, 45, Q(0xFFFFC000UL, 0));

	/* The table for position-independent code keeps r30 out of the allocation. */
	CHECK(p32_cg_target_ops_pic.target == &zc_target_ppc32);
	check_same_hooks(&p32_cg_target_ops_pic, 0);
	CHECK_U64(p32_cg_target_ops_pic.class_count, 2);
	check_class(&p32_cg_target_ops_pic.classes[PPC_CLASS_GPR], "gpr", 4, expected_gpr_pic, 24, 11, 12, 0xFFFFC000UL);
	check_class(&p32_cg_target_ops_pic.classes[PPC_CLASS_FPR], "fpr", 8, expected_fpr_32, 30, 32, 45, Q(0xFFFFC000UL, 0));

	/* The 64-bit code generator: the same general registers with a doubleword to spill, floating registers f1 to f30, scratch f0 and f31. */
	cg_ops = cg_target_ops_for(ZC_ARCH_PPC64);
	CHECK(cg_ops == &p64_cg_target_ops);
	CHECK(cg_ops->target == &zc_target_ppc64);
	check_same_hooks(cg_ops, 1);
	CHECK_U64(cg_ops->class_count, 2);
	check_class(&cg_ops->classes[PPC_CLASS_GPR], "gpr", 8, expected_gpr, 25, 11, 12, 0xFFFFC000UL);
	check_class(&cg_ops->classes[PPC_CLASS_FPR], "fpr", 8, expected_fpr_64, 30, 32, 63, Q(0xFFFFC000UL, 0));

	/* The module picks the variant by its pic flag: the 32-bit CPU has one, the 64-bit CPU and the others have none. */
	stream = tmpfile();
	CHECK(stream != NULL);
	zc_diag_init(&diag, "test_ppc_link", stream);
	ir_module_init(&module, &zc_target_ppc32, &diag);
	module.pic = 0;
	CHECK(cg_target_ops_for_module(&module) == &p32_cg_target_ops);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &p32_cg_target_ops_pic);
	ir_module_free(&module);
	ir_module_init(&module, &zc_target_ppc64, &diag);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &p64_cg_target_ops);
	ir_module_free(&module);
	ir_module_init(&module, &zc_target_x86_64, &diag);
	module.pic = 1;
	CHECK(cg_target_ops_for_module(&module) == &x64_cg_target_ops);
	ir_module_free(&module);
	fclose(stream);

	/* The 32-bit linker's table has the dynamic relocation numbers of the ABI: RELATIVE 22, GLOB_DAT 20, JMP_SLOT 21, ADDR32 1, TPREL32 73, DTPMOD32 68, DTPREL32 78. */
	lk_ops = lk_target_ops_for(ZC_ARCH_PPC32);
	CHECK(lk_ops == &p32_lk_target_ops);
	CHECK(lk_ops->target == &zc_target_ppc32);
	CHECK(lk_ops->scan != NULL);
	CHECK(lk_ops->apply != NULL);
	CHECK(lk_ops->write_plt_entry != NULL);
	CHECK_U64(lk_ops->plt_entry_size, 16);
	CHECK_U64(lk_ops->dyn_relative, 22);
	CHECK_U64(lk_ops->dyn_glob_dat, 20);
	CHECK_U64(lk_ops->dyn_jump_slot, 21);
	CHECK_U64(lk_ops->dyn_abs64, 1);
	CHECK_U64(lk_ops->dyn_tpoff64, 73);
	CHECK_U64(lk_ops->dyn_dtpmod64, 68);
	CHECK_U64(lk_ops->dyn_dtpoff64, 78);
	CHECK_I64(lk_ops->tls_dtv_bias, 0x8000);
	CHECK_U64(lk_ops->text_fill, 0);

	/* The 64-bit linker's table: the same numbers, with ADDR64 38 for the absolute address. */
	lk_ops = lk_target_ops_for(ZC_ARCH_PPC64);
	CHECK(lk_ops == &p64_lk_target_ops);
	CHECK(lk_ops->target == &zc_target_ppc64);
	CHECK(lk_ops->scan != NULL);
	CHECK(lk_ops->apply != NULL);
	CHECK(lk_ops->write_plt_entry != NULL);
	CHECK_U64(lk_ops->plt_entry_size, 24);
	CHECK_U64(lk_ops->dyn_relative, 22);
	CHECK_U64(lk_ops->dyn_glob_dat, 20);
	CHECK_U64(lk_ops->dyn_jump_slot, 21);
	CHECK_U64(lk_ops->dyn_abs64, 38);
	CHECK_U64(lk_ops->dyn_tpoff64, 73);
	CHECK_U64(lk_ops->dyn_dtpmod64, 68);
	CHECK_U64(lk_ops->dyn_dtpoff64, 78);
	CHECK_I64(lk_ops->tls_dtv_bias, 0x8000);
	CHECK_U64(lk_ops->text_fill, 0);
}

/* The symbols of a test object. */
struct test_symbols {
	uint32_t text_index;
	uint32_t start;		/* the first byte of .text */
	uint32_t abs32;		/* absolute 0x12345678 */
	uint32_t high;		/* absolute 0x12348000 */
	uint32_t far_symbol;	/* absolute, a little above the text */
	uint32_t abs16;		/* absolute 0x1234 */
	uint32_t distant;	/* absolute 0x10000000, out of the reach of a branch from the text */
	uint32_t big;		/* absolute 0x12345678ffffabcd */
};

/*
 * Makes the test object for a target: .text of text_size bytes of 0xaa, the symbols _start (the first byte of
 * .text) and the absolute ones, and no relocation yet.
 */
static struct zc_obj *
make_object(
	const struct zc_target *target,
	unsigned text_size,
	uint64_t far_address,
	struct test_symbols *symbols)
{
	struct zc_obj *object;
	struct zc_obj_section *text;
	unsigned position;

	/* The section, filled so that an unwritten byte shows. */
	object = zc_xmalloc(sizeof(*object));
	zc_obj_init(object, target);
	symbols->text_index = zc_obj_add_section(object, ".text", ZC_SHT_PROGBITS, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR, 16, 0);
	text = zc_obj_section_at(object, symbols->text_index);
	text->size = text_size;
	for (position = 0; position < text_size; position++)
		zc_buf_putc(&text->data, 0xaa);

	/* The symbols the relocations name. */
	symbols->start = zc_obj_add_symbol(object, "_start", ZC_STB_GLOBAL, ZC_STT_FUNC, symbols->text_index, 0, 4);
	symbols->abs32 = zc_obj_add_symbol(object, "abs32", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12345678UL, 0);
	symbols->high = zc_obj_add_symbol(object, "high", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x12348000UL, 0);
	symbols->far_symbol = zc_obj_add_symbol(object, "far_away", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, far_address, 0);
	symbols->abs16 = zc_obj_add_symbol(object, "abs16", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x1234, 0);
	symbols->distant = zc_obj_add_symbol(object, "distant", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, 0x10000000UL, 0);
	symbols->big = zc_obj_add_symbol(object, "big", ZC_STB_GLOBAL, ZC_STT_NOTYPE, ZC_OBJ_ABS, Q(0x12345678UL, 0xffffabcdUL), 0);
	return object;
}

/* Links one in-memory object into a file of the given kind: lk_link's status. */
static int
link_object(
	const struct zc_target *target,
	struct zc_obj *object,
	enum lk_output_kind kind,
	const char *output,
	struct zc_diag *diag)
{
	struct lk_options options;
	struct lk_input input;

	/* The real relocation part of the target is used: no override. */
	lk_options_init(&options, target);
	options.kind = kind;
	options.output = output;
	memset(&input, 0, sizeof(input));
	input.object = object;
	input.name = "in-memory.o";
	return lk_link(&options, &input, 1, diag);
}

/* Reads a big-endian number of size bytes. */
static uint64_t
read_be(
	const unsigned char *bytes,
	unsigned size)
{
	uint64_t value;
	unsigned index;

	value = 0;
	for (index = 0; index < size; index++)
		value = (value << 8) | bytes[index];
	return value;
}

/* Links the 32-bit object with every relocation that needs no table and checks the header and the bytes of .text. */
static void
test_static_link_32(void)
{
	/*
	 * Worked by hand (S symbol, A addend, P the place; .text at 0x40401000; the bytes around a field are 0xaa):
	 *    0  R_PPC_ADDR32        abs32 + 0x10  = 0x12345678 + 0x10                  = 0x12345688
	 *    4  R_PPC_REL32         _start + 8    = 0x40401000 + 8 - 0x40401004        = 4
	 *   10  R_PPC_ADDR16_LO     abs32         = #lo(0x12345678)                    = 0x5678 (the half of the word at 8)
	 *   14  R_PPC_ADDR16_HA     high          = #ha(0x12348000) = (0x12348000 + 0x8000) >> 16 = 0x1235
	 *   18  R_PPC_ADDR16_HI     abs32         = #hi(0x12345678)                    = 0x1234
	 *   20  R_PPC_REL24         _start        = 0x40401000 - 0x40401014 = -20; the word aaaaaaaa keeps the bits
	 *                           outside 0x03fffffc (a8000002) and takes -20 & 0x03fffffc = 0x03ffffec: a8000002 | 03ffffec = abffffee
	 *   24  R_PPC_REL14         _start        = 0x40401000 - 0x40401018 = -24 (ffe8 in the field); the word keeps aaaa0002: aaaaffea
	 *   28  R_PPC_PLTREL24      far_away      = 0x40500000 - 0x4040101c = 0xfefe4 (a static link has no PLT); a8000002 | 000fefe4 = a80fefe6
	 *   32  R_PPC_NONE          _start        = nothing written
	 */
	static const unsigned char expected[TEXT_SIZE_32] = {
		0x12, 0x34, 0x56, 0x88, 0x00, 0x00, 0x00, 0x04, 0xaa, 0xaa, 0x56, 0x78, 0xaa, 0xaa, 0x12, 0x35,
		0xaa, 0xaa, 0x12, 0x34, 0xab, 0xff, 0xff, 0xee, 0xaa, 0xaa, 0xff, 0xea, 0xa8, 0x0f, 0xef, 0xe6,
		0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_symbols symbols;
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	unsigned char bytes[FILE_MAX];
	size_t length;
	int status;

	/* The relocations at the offsets the table above lists. */
	object = make_object(&zc_target_ppc32, TEXT_SIZE_32, 0x40500000UL, &symbols);
	zc_obj_add_reloc(object, symbols.text_index, 0, ZC_R_PPC_ADDR32, symbols.abs32, 0x10);
	zc_obj_add_reloc(object, symbols.text_index, 4, ZC_R_PPC_REL32, symbols.start, 8);
	zc_obj_add_reloc(object, symbols.text_index, 10, ZC_R_PPC_ADDR16_LO, symbols.abs32, 0);
	zc_obj_add_reloc(object, symbols.text_index, 14, ZC_R_PPC_ADDR16_HA, symbols.high, 0);
	zc_obj_add_reloc(object, symbols.text_index, 18, ZC_R_PPC_ADDR16_HI, symbols.abs32, 0);
	zc_obj_add_reloc(object, symbols.text_index, 20, ZC_R_PPC_REL24, symbols.start, 0);
	zc_obj_add_reloc(object, symbols.text_index, 24, ZC_R_PPC_REL14, symbols.start, 0);
	zc_obj_add_reloc(object, symbols.text_index, 28, ZC_R_PPC_PLTREL24, symbols.far_symbol, 0);
	zc_obj_add_reloc(object, symbols.text_index, 32, ZC_R_PPC_NONE, symbols.start, 0);

	/* The link of a static executable. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ppc_link", log);
	file_path(output, sizeof(output), "static32.out");
	status = link_object(&zc_target_ppc32, object, LK_OUTPUT_EXEC, output, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	/* The output is a 32-bit big-endian executable of the PowerPC machine whose text is as worked out. */
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + TEXT_SIZE_32);
	if (length > TEXT_OFFSET + TEXT_SIZE_32) {
		CHECK_U64(bytes[4], 1);
		CHECK_U64(bytes[5], 2);
		CHECK_U64(read_be(bytes + 16, 2), 2);
		CHECK_U64(read_be(bytes + 18, 2), 20);
		CHECK_U64(read_be(bytes + 24, 4), TEXT_ADDRESS_32);
		CHECK_MEM(bytes + TEXT_OFFSET, expected, TEXT_SIZE_32);
	}
	remove(output);
	zc_obj_free(object);
	free(object);
	fclose(log);
}

/* Links the 64-bit object with every relocation that needs neither the TOC nor the table and checks the header and the bytes of .text. */
static void
test_static_link_64(void)
{
	/*
	 * Worked by hand (S symbol, A addend, P the place; .text at 0x100401000; the bytes around a field are 0xaa):
	 *    0  R_PPC64_ADDR64       abs32 + 0x10  = 0x12345688 in eight bytes
	 *    8  R_PPC64_REL64        _start        = 0x100401000 - 0x100401008 = -8
	 *   18  R_PPC64_ADDR16_LO    abs32         = #lo(0x12345678) = 0x5678 (the half of the word at 16)
	 *   22  R_PPC64_ADDR16_HA    high          = #ha(0x12348000) = 0x1235
	 *   24  R_PPC64_REL24        _start        = 0x100401000 - 0x100401018 = -24; a8000002 | (-24 & 0x03fffffc = 03ffffe8) = abffffea
	 *   30  R_PPC64_ADDR16_HIGHER   big        = bits 32..47 of 0x12345678ffffabcd = 0x5678
	 *   34  R_PPC64_ADDR16_HIGHERA  big        = bits 32..47 of 0x12345678ffffabcd + 0x8000 = 0x12345679_00002bcd, 0x5679
	 *   36  R_PPC64_NONE         _start        = nothing written
	 */
	static const unsigned char expected[TEXT_SIZE_64] = {
		0x00, 0x00, 0x00, 0x00, 0x12, 0x34, 0x56, 0x88, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xf8,
		0xaa, 0xaa, 0x56, 0x78, 0xaa, 0xaa, 0x12, 0x35, 0xab, 0xff, 0xff, 0xea, 0xaa, 0xaa, 0x56, 0x78,
		0xaa, 0xaa, 0x56, 0x79, 0xaa, 0xaa, 0xaa, 0xaa
	};
	struct test_symbols symbols;
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	unsigned char bytes[FILE_MAX];
	size_t length;
	int status;

	/* The relocations at the offsets the table above lists. */
	object = make_object(&zc_target_ppc64, TEXT_SIZE_64, Q(1, 0x00500000UL), &symbols);
	zc_obj_add_reloc(object, symbols.text_index, 0, ZC_R_PPC64_ADDR64, symbols.abs32, 0x10);
	zc_obj_add_reloc(object, symbols.text_index, 8, ZC_R_PPC64_REL64, symbols.start, 0);
	zc_obj_add_reloc(object, symbols.text_index, 18, ZC_R_PPC64_ADDR16_LO, symbols.abs32, 0);
	zc_obj_add_reloc(object, symbols.text_index, 22, ZC_R_PPC64_ADDR16_HA, symbols.high, 0);
	zc_obj_add_reloc(object, symbols.text_index, 24, ZC_R_PPC64_REL24, symbols.start, 0);
	zc_obj_add_reloc(object, symbols.text_index, 30, ZC_R_PPC64_ADDR16_HIGHER, symbols.big, 0);
	zc_obj_add_reloc(object, symbols.text_index, 34, ZC_R_PPC64_ADDR16_HIGHERA, symbols.big, 0);
	zc_obj_add_reloc(object, symbols.text_index, 36, ZC_R_PPC64_NONE, symbols.start, 0);

	/* The link of a static executable. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ppc_link", log);
	file_path(output, sizeof(output), "static64.out");
	status = link_object(&zc_target_ppc64, object, LK_OUTPUT_EXEC, output, &diag);
	CHECK_I64(status, 0);
	CHECK_U64(diag.error_count, 0);

	/* The output is a 64-bit big-endian ELF V2 executable of the PowerPC 64 machine whose text is as worked out. */
	length = read_file(output, bytes);
	CHECK(length > TEXT_OFFSET + TEXT_SIZE_64);
	if (length > TEXT_OFFSET + TEXT_SIZE_64) {
		CHECK_U64(bytes[4], 2);
		CHECK_U64(bytes[5], 2);
		CHECK_U64(read_be(bytes + 16, 2), 2);
		CHECK_U64(read_be(bytes + 18, 2), 21);
		CHECK_U64(read_be(bytes + 24, 8), TEXT_ADDRESS_64);
		CHECK_U64(read_be(bytes + 48, 4), 2);
		CHECK_MEM(bytes + TEXT_OFFSET, expected, TEXT_SIZE_64);
	}
	remove(output);
	zc_obj_free(object);
	free(object);
	fclose(log);
}

/* Links an object with one relocation that must be refused and checks that the link fails with the message. */
static void
check_refused(
	const struct zc_target *target,
	enum lk_output_kind kind,
	uint32_t type,
	int use_distant,
	uint64_t offset,
	int64_t addend,
	const char *message)
{
	struct test_symbols symbols;
	struct zc_obj *object;
	struct zc_diag diag;
	FILE *log;
	char output[256];
	char text[1024];
	uint32_t symbol;
	unsigned char bytes[FILE_MAX];
	int status;

	/* One relocation of the type against the symbol the case names: _start, or the one far from every branch. */
	object = make_object(target, TEXT_SIZE_32, 0x40500000UL, &symbols);
	symbol = symbols.start;
	if (use_distant == 1)
		symbol = symbols.distant;
	if (use_distant == 2)
		symbol = symbols.abs16;
	zc_obj_add_reloc(object, symbols.text_index, offset, type, symbol, addend);

	/* The link fails with the diagnostic and leaves no output. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "test_ppc_link", log);
	file_path(output, sizeof(output), "refused.out");
	status = link_object(target, object, kind, output, &diag);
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

/* Checks the relocations the linker's PowerPC parts refuse for now. */
static void
test_refused(void)
{
	/* A signed 16-bit field cannot hold 0x1234 + 0xedcc = 0x10000. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_ADDR16, 2, 0, 0xedcc, "does not fit the field");

	/* A branch to an address 0x30401000 below the place is out of the reach of 32 MiB, in both CPUs. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_REL24, 1, 0, 0, "out of range");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_REL24, 1, 0, 0, "out of range");

	/* The types that need the global offset table or the TOC are not made yet. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_GOT16, 0, 0, 0, "global offset table");
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_GOT16_HA, 0, 0, 0, "global offset table");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_TOC16_HA, 0, 0, 0, "TOC or global offset table");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_TOC16_LO_DS, 0, 0, 0, "TOC or global offset table");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_GOT16_HA, 0, 0, 0, "TOC or global offset table");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_TOC, 0, 0, 0, "TOC or global offset table");

	/* The thread-local types need a rewrite of the instructions. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_TPREL16_LO, 0, 0, 0, "thread-local");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_TPREL16_LO, 0, 0, 0, "thread-local");

	/* A type only a dynamic linker writes. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_RELATIVE, 0, 0, 0, "dynamic linker");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_RELATIVE, 0, 0, 0, "dynamic linker");

	/* A 32-bit field at the last two bytes of the section reaches past its end, and so does a 64-bit field at the last four. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_EXEC, ZC_R_PPC_ADDR32, 0, TEXT_SIZE_32 - 2U, 0, "extends past the end");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_ADDR32, 2, TEXT_SIZE_32 - 2U, 0, "extends past the end");
	check_refused(&zc_target_ppc64, LK_OUTPUT_EXEC, ZC_R_PPC64_ADDR64, 2, TEXT_SIZE_32 - 4U, 0, "extends past the end");

	/* The outputs that need dynamic relocations are not made yet, even for a relocation that needs nothing. */
	check_refused(&zc_target_ppc32, LK_OUTPUT_PIE, ZC_R_PPC_REL32, 0, 0, 0, "dynamic ppc32 output");
	check_refused(&zc_target_ppc32, LK_OUTPUT_SHARED, ZC_R_PPC_REL32, 0, 0, 0, "dynamic ppc32 output");
	check_refused(&zc_target_ppc64, LK_OUTPUT_PIE, ZC_R_PPC64_REL32, 0, 0, 0, "dynamic ppc64 output");
	check_refused(&zc_target_ppc64, LK_OUTPUT_SHARED, ZC_R_PPC64_REL32, 0, 0, 0, "dynamic ppc64 output");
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

/*
 * Assembles and links one small program for a CPU with the tools as programs and checks the bytes.
 *
 * target_name is the name for --target, emulation the name for -m, other_emulation one of another CPU, source the
 * assembly text and expected the bytes the text must hold after the link (length bytes).
 */
static void
check_program(
	const char *target_name,
	const char *emulation,
	const char *other_emulation,
	const char *source,
	const unsigned char *expected,
	unsigned length)
{
	char assembly[256];
	char object[256];
	char output[256];
	char arguments[1024];
	unsigned char bytes[FILE_MAX];
	int status;

	/* The files of the program. */
	file_path(assembly, sizeof(assembly), "prog.s");
	file_path(object, sizeof(object), "prog.o");
	file_path(output, sizeof(output), "prog.out");
	status = zc_file_write(assembly, source, strlen(source), 0644);
	CHECK_I64(status, 0);

	/* The assembler makes an object of the CPU named by --target. */
	sprintf(arguments, "--target=%s '%s' -o '%s'", target_name, assembly, object);
	CHECK_I64(run_tool("as", arguments), 0);

	/* The linker chooses the CPU by the emulation, in both spellings of the option. */
	sprintf(arguments, "-m %s -static -o '%s' '%s'", emulation, output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + length);
	CHECK_MEM(bytes + TEXT_OFFSET, expected, length);
	remove(output);
	sprintf(arguments, "-m%s -static -o '%s' '%s'", emulation, output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + length);
	remove(output);

	/* The target may be named instead. */
	sprintf(arguments, "--target=%s -static -o '%s' '%s'", target_name, output, object);
	CHECK_I64(run_tool("ld", arguments), 0);
	CHECK(read_file(output, bytes) > TEXT_OFFSET + length);
	remove(output);

	/* An emulation of another CPU refuses the object, and an unknown emulation is refused. */
	sprintf(arguments, "-m %s -static -o '%s' '%s'", other_emulation, output, object);
	CHECK(run_tool("ld", arguments) != 0);
	sprintf(arguments, "-m %sx -static -o '%s' '%s'", emulation, output, object);
	CHECK(run_tool("ld", arguments) != 0);
	CHECK_U64(read_file(output, bytes), 0);
	remove(assembly);
	remove(object);
}

/* Assembles and links a small program for each CPU with the tools as programs. */
static void
test_programs(void)
{
	/*
	 * li %r3, 1 is addi r3, 0, 1 = 0x38600001; bl _start at 4 is 0x48000001 with the field (0x40401000 - 0x40401004
	 * = -4, & 0x03fffffc = 0x03fffffc) = 0x4bfffffd; blr at 8 is 0x4e800020; .long _start at 12 is 0x40401000.
	 */
	static const unsigned char expected_32[16] = {
		0x38, 0x60, 0x00, 0x01, 0x4b, 0xff, 0xff, 0xfd, 0x4e, 0x80, 0x00, 0x20, 0x40, 0x40, 0x10, 0x00
	};
	static const char source_32[] = "\t.text\n\t.globl _start\n_start:\n\tli %r3, 1\n\tbl _start\n\tblr\n\t.long _start\n";

	/* The same words for the 64-bit CPU (the target of bl is the same distance), then .quad _start at 12 is 0x0000000100401000. */
	static const unsigned char expected_64[20] = {
		0x38, 0x60, 0x00, 0x01, 0x4b, 0xff, 0xff, 0xfd, 0x4e, 0x80, 0x00, 0x20,
		0x00, 0x00, 0x00, 0x01, 0x00, 0x40, 0x10, 0x00
	};
	static const char source_64[] = "\t.text\n\t.globl _start\n_start:\n\tli %r3, 1\n\tbl _start\n\tblr\n\t.quad _start\n";

	check_program("ppc32", "elf32ppc", "elf64ppc", source_32, expected_32, sizeof(expected_32));
	check_program("ppc64", "elf64ppc", "elf32ppc", source_64, expected_64, sizeof(expected_64));
}

int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_tables();
	test_static_link_32();
	test_static_link_64();
	test_refused();
	test_programs();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_ppc_link");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
