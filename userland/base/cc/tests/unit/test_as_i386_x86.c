/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The i386 assembler in its 16-bit and 32-bit modes against the bytes of another assembler.
 *
 * Each case of tests/unit/i386_x86_cases.txt (made into i386_x86_vectors.h by
 * tests/gen-i386-x86-vectors.sh from what clang writes) is a source in one
 * mode or more.  The test assembles the source with the tool's own
 * assembler for i386 and compares the bytes of .text and the relocations,
 * which hold the symbol, the type and the addend (the field of a relocation
 * is zero in the object the assembler builds, and the vector has zeroed it
 * too).  The cases cover the instructions of the encoder's table written in
 * the modes .code16, .code16gcc and .code32: the operand-size and
 * address-size prefixes, the order of the prefixes, the segment overrides,
 * the 16-bit and the 32-bit addresses, the sizes of the displacements and
 * the relocations of 16 bits.
 *
 * The rest of the tests give the assembler what it must refuse, and what it
 * must take without writing a byte: sources that name the 64-bit mode, the
 * Intel syntax, a 16-bit address of registers that do not exist, a
 * displacement or an address that does not fit 16 bits.
 */

#include <stdio.h>
#include <stdint.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/i386_x86_vectors.h"

/* The longest source the tests assemble. */
#define SOURCE_SIZE	8192

/* The size of the line the diagnostics of a failed check are formatted into. */
#define MESSAGE_SIZE	1024

/* The line a failed check names. */
static char check_message[MESSAGE_SIZE];

/*
 * One relocation type of the vectors: its name and number.
 */
struct reloc_name {
	const char *name;
	uint32_t number;
};

/* The relocation types the vectors name. */
static const struct reloc_name reloc_names[] = {
	{ "R_386_32", ZC_R_386_32 },
	{ "R_386_PC32", ZC_R_386_PC32 },
	{ "R_386_PLT32", ZC_R_386_PLT32 },
	{ "R_386_GOTOFF", ZC_R_386_GOTOFF },
	{ "R_386_GOTPC", ZC_R_386_GOTPC },
	{ "R_386_GOT32", ZC_R_386_GOT32 },
	{ "R_386_TLS_IE", ZC_R_386_TLS_IE },
	{ "R_386_TLS_LE", ZC_R_386_TLS_LE },
	{ "R_386_TLS_GOTIE", ZC_R_386_TLS_GOTIE },
	{ "R_386_TLS_LDO_32", ZC_R_386_TLS_LDO_32 },
	{ "R_386_16", ZC_R_386_16 },
	{ "R_386_PC16", ZC_R_386_PC16 },
	{ "R_386_8", ZC_R_386_8 },
	{ "R_386_PC8", ZC_R_386_PC8 },
	{ NULL, 0 }
};

/*
 * Returns the number of a relocation type by its name, 0 when the name is unknown.
 */
static uint32_t
reloc_number(
	const char *name)
{
	const struct reloc_name *entry;
	int different;

	/* Looks the name up. */
	for (entry = reloc_names;
	     entry->name != NULL;
	     entry++) {
		different = strcmp(entry->name, name);
		if (different == 0)
			return entry->number;
	}

	/* The name is not one the vectors use. */
	return 0;
}

/*
 * Writes the lines of a vector into text, one to a line: 0, or -1 when they do not fit.
 */
static int
join_lines(
	const char *const *lines,
	char *text,
	size_t size)
{
	size_t used;
	size_t length;
	unsigned index;

	/* Copies each line and its newline. */
	used = 0;
	for (index = 0;
	     lines[index] != NULL;
	     index++) {
		length = strlen(lines[index]);
		if (used + length + 2 > size)
			return -1;
		memcpy(text + used, lines[index], length);
		text[used + length] = '\n';
		used += length + 1;
	}
	text[used] = '\0';

	/* Succeeded: the text is whole. */
	return 0;
}

/*
 * Assembles a text for i386 into obj, with the messages written to a file nobody reads: the status of the assembler.
 */
static int
assemble_i386(
	const char *text,
	struct zc_obj *obj,
	unsigned long *error_count)
{
	struct zc_diag diag;
	FILE *quiet;
	int status;

	/* The messages are not wanted. */
	quiet = fopen("/dev/null", "w");
	CHECK(quiet != NULL);
	if (quiet == NULL)
		return -1;

	/* Assembles the text. */
	zc_diag_init(&diag, "test_as_i386_x86", quiet);
	zc_obj_init(obj, &zc_target_i386);
	status = as_assemble("case.s", text, strlen(text), &zc_target_i386, obj, &diag);
	*error_count = diag.error_count;
	fclose(quiet);

	/* Reports what the assembler said. */
	return status;
}

/*
 * Checks one vector: the bytes of .text and each relocation.
 */
static void
check_vector(
	const struct i386_x86_vector *vector)
{
	char text[SOURCE_SIZE];
	struct zc_obj obj;
	const struct zc_obj_section *section;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	const char *symbol_name;
	unsigned long errors;
	uint32_t index;
	unsigned reloc_index;
	unsigned position;
	int status;

	/* Assembles the source of the vector. */
	status = join_lines(vector->lines, text, sizeof(text));
	CHECK(status == 0);
	if (status != 0)
		return;
	status = assemble_i386(text, &obj, &errors);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%s] the assembler refused the source", vector->name);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The object has the .text section, and the bytes of the vector are its contents. */
	index = zc_obj_find_section(&obj, ".text");
	check_count++;
	if (index == ZC_OBJ_NONE) {
		sprintf(check_message, "[%s] no .text section", vector->name);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	section = zc_obj_section_at(&obj, index);
	check_count++;
	if (section->data.length != vector->length) {
		sprintf(check_message, "[%s] .text is %lu bytes, expected %u", vector->name, (unsigned long)section->data.length, vector->length);
		check_fail(__FILE__, __LINE__, check_message);
	} else {
		check_count++;
		for (position = 0;
		     position < vector->length;
		     position++) {
			if (((const unsigned char *)section->data.data)[position] != vector->bytes[position]) {
				sprintf(check_message, "[%s] byte %u is %02x, expected %02x", vector->name, position,
					(unsigned)((const unsigned char *)section->data.data)[position], (unsigned)vector->bytes[position]);
				check_fail(__FILE__, __LINE__, check_message);
				break;
			}
		}
	}

	/* The relocations are those of the vector: the offset, the type, the symbol and the addend. */
	check_count++;
	if (section->relocs.count != vector->reloc_count) {
		sprintf(check_message, "[%s] %lu relocations, expected %u", vector->name, (unsigned long)section->relocs.count, vector->reloc_count);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}
	for (reloc_index = 0;
	     reloc_index < vector->reloc_count;
	     reloc_index++) {
		reloc = zc_vec_at(&section->relocs, reloc_index);
		symbol = zc_obj_symbol_at(&obj, reloc->symbol);
		symbol_name = symbol->name;
		if (symbol->type == ZC_STT_SECTION)
			symbol_name = zc_obj_section_at(&obj, symbol->section)->name;
		check_count++;
		if (reloc->offset != vector->relocs[reloc_index].offset
		    || reloc->type != reloc_number(vector->relocs[reloc_index].type)
		    || reloc->addend != vector->relocs[reloc_index].addend
		    || strcmp(symbol_name, vector->relocs[reloc_index].symbol) != 0) {
			sprintf(check_message, "[%s] relocation %u is type %u at %lu against '%s' addend %ld, expected %s at %u against '%s' addend %ld",
				vector->name, reloc_index, (unsigned)reloc->type, (unsigned long)reloc->offset, symbol_name, (long)reloc->addend,
				vector->relocs[reloc_index].type, vector->relocs[reloc_index].offset, vector->relocs[reloc_index].symbol,
				vector->relocs[reloc_index].addend);
			check_fail(__FILE__, __LINE__, check_message);
		}
	}

	zc_obj_free(&obj);
}

/*
 * Checks every vector of the generated header.
 */
static void
test_vectors(void)
{
	unsigned index;

	/* There are vectors. */
	CHECK(i386_x86_vectors[0].name != NULL);

	/* Checks them one by one. */
	for (index = 0;
	     i386_x86_vectors[index].name != NULL;
	     index++)
		check_vector(&i386_x86_vectors[index]);
}

/*
 * Assembles a text that must be refused, and checks that the assembler says so with at least one error.
 */
static void
check_refused(
	const char *text)
{
	struct zc_obj obj;
	unsigned long errors;
	int status;

	/* The assembly fails and reports. */
	status = assemble_i386(text, &obj, &errors);
	check_count++;
	if (status != -1 || errors == 0) {
		sprintf(check_message, "[%.300s] was accepted", text);
		check_fail(__FILE__, __LINE__, check_message);
	}
	zc_obj_free(&obj);
}

/*
 * Assembles a text and checks that .text holds exactly the bytes.
 */
static void
check_bytes(
	const char *text,
	const unsigned char *expected,
	size_t length)
{
	struct zc_obj obj;
	const struct zc_obj_section *section;
	unsigned long errors;
	uint32_t index;
	int status;

	/* The assembly succeeds. */
	status = assemble_i386(text, &obj, &errors);
	check_count++;
	if (status != 0) {
		sprintf(check_message, "[%.300s] was refused", text);
		check_fail(__FILE__, __LINE__, check_message);
		zc_obj_free(&obj);
		return;
	}

	/* The bytes are the expected ones; a source that writes no byte may leave no .text. */
	index = zc_obj_find_section(&obj, ".text");
	if (index == ZC_OBJ_NONE) {
		CHECK_U64(length, 0);
	} else {
		section = zc_obj_section_at(&obj, index);
		CHECK_U64(section->data.length, length);
		if (section->data.length == length && length != 0)
			CHECK_MEM(section->data.data, expected, length);
	}
	zc_obj_free(&obj);
}

/*
 * Checks what the assembler refuses in the 16-bit and 32-bit modes.
 *
 * A 16-bit address is built of bx or bp with si or di, the scale is 1, and a displacement or an absolute address
 * fits 16 bits (-32768 to 65535); the 64-bit mode and the Intel syntax are not read; a prefix word is written once;
 * a branch through the procedure linkage table is a 32-bit relocation.
 */
static void
test_refused(void)
{
	static const char *const texts[] = {
		/* A 16-bit address of registers that are not an address. */
		"movw (%ax), %cx", "movw (%si,%bx), %cx", "movw (%bx,%bp), %cx", "movw (%si,%di), %cx", "movw (%sp), %cx",
		"movw (%bx,%si,2), %cx", "movw (,%si), %cx", "movw (,%si,2), %cx", "movw (%bx,%sp), %cx", "movw (%cx), %cx",

		/* A 16-bit register and a 32-bit one in one address. */
		"movw (%eax,%si), %cx", "movw (%bx,%esi), %cx", "movw (%esi,%bx,1), %cx",

		/* A displacement or an absolute address of more than 16 bits. */
		".code16\nmovw 0x10000(%bx), %cx", ".code16\nmovw -32769(%bx), %cx", ".code16\nmovw 0x10000, %cx", ".code16\nmovw -32769, %cx",
		".code16\nmovw %cx, 0x12345", "movw 0x10000(%bx), %cx", "movw 70000(%si), %cx",

		/* A 64-bit field that holds a symbol in 64-bit code, and the Intel syntax. */
		".code64\nmovabsq $ext, %rax", ".intel_syntax\nnop", ".intel_syntax noprefix\nnop", ".att_syntax noprefix\nnop", ".att_syntax bogus\nnop",

		/* A prefix word twice, or a lock prefix alone with a repeat. */
		"rep rep nop", "repne rep nop", "lock lock addl $1, (%eax)", "rep lock", "lock rep",

		/* A relocation through the table of procedures in 16-bit code, which has no 16-bit form. */
		".code16\ncall ext@PLT", ".code16\njmp ext@PLT", ".code16\nmovw ext@GOT(%bx), %cx", ".code16\nmovw $ext@GOTOFF, %cx",

		/* A control register that does not exist, and a segment register that does not. */
		"movl %cr1, %eax", "movl %cr5, %eax", "movl %cr, %eax", "movl %crx, %eax", "movw %hs, %cx",

		/* A segment override of no memory operand. */
		"movl %es:%eax, %ecx", "movl %es:, %ecx",

		/* A jump on the count register of the other mode, and a loop that does not reach its label or goes through the table of procedures. */
		".code16\njecxz 1f\n1: nop", ".code32\njcxz 1f\n1: nop", ".code16\nloop 1f\n.fill 200,1,0x90\n1: nop",
		".code32\nloope 1f\n.fill 200,1,0x90\n1: nop", ".code16\nloop ext@PLT", ".code32\njecxz ext@PLT",

		/* A move to the code segment register. */
		"movw %ax, %cs", "movl %eax, %cs", "movw (%bx), %cs", ".code16\nmovw %ax, %cs", ".code16\nmovw (%bx), %cs",

		/* A size prefix word of the size of the mode, twice, against the registers of the address or the size of the instruction, or alone after lock. */
		".code16\ndata16 nop", ".code16\naddr16 nop", "data32 nop", "addr32 nop", ".code16\ndata32 data16 nop",
		".code16\naddr32 movw (%bx), %cx", "addr16 movl (%eax), %ecx", "data16 movl %eax, %ecx", "lock data32"
	};
	unsigned index;

	/* Every text is refused, in each mode. */
	for (index = 0;
	     index < ZC_COUNTOF(texts);
	     index++) {
		check_refused(texts[index]);
	}
}

/*
 * Checks what the assembler takes without a byte, and the one-word statements.
 *
 * The AT&T syntax is the only one, so the directive that says so (with or without the word prefix) writes
 * nothing; a repeat prefix alone is its byte (F3 for rep, repe and repz, F2 for repne and repnz).
 */
static void
test_directives(void)
{
	static const unsigned char repeat[] = { 0xf3, 0xf3, 0xf3, 0xf2, 0xf2 };
	static const unsigned char switched[] = { 0x66, 0xb8, 0x01, 0x00, 0x00, 0x00, 0xb8, 0x01, 0x00, 0x00, 0x00 };

	/* The syntax directive writes no byte. */
	check_bytes(".att_syntax\n", NULL, 0);
	check_bytes(".att_syntax prefix\n", NULL, 0);
	check_bytes(".code16\n.code16gcc\n.code32\n", NULL, 0);

	/* A repeat prefix alone is its byte, in every mode. */
	check_bytes("rep\nrepe\nrepz\nrepne\nrepnz\n", repeat, sizeof(repeat));
	check_bytes(".code16\nrep\nrepe\nrepz\nrepne\nrepnz\n", repeat, sizeof(repeat));

	/* A mode is kept over a change of section. */
	check_bytes(".code16\n.section .other,\"ax\"\n.text\nmovl $1, %eax\n.code32\n.section .other,\"ax\"\n.text\nmovl $1, %eax\n", switched, sizeof(switched));
}

/*
 * Checks that the mnemonics, the prefix words and the registers are read in any case.
 */
static void
test_upper_case(void)
{
	static const unsigned char mov[] = { 0x89, 0xc3 };		/* MOV r/m32,r32 = 89 /r: reg=eax, rm=ebx */
	static const unsigned char rep_movsb[] = { 0xf3, 0xa4 };
	static const unsigned char lock_add[] = { 0xf0, 0x83, 0x03, 0x01 };	/* ADD r/m32,imm8 = 83 /0 ib, rm=ebx */
	static const unsigned char gs_load[] = { 0x65, 0xa1, 0x00, 0x00, 0x00, 0x00 };
	static const unsigned char cr_move[] = { 0x0f, 0x20, 0xc0 };
	static const unsigned char st_add[] = { 0xd8, 0xc1 };		/* FADD ST,ST(1) = D8 C0+i */
	static const unsigned char segment_move[] = { 0x66, 0x8c, 0xd8 };	/* MOV r/m16,Sreg = 8C /r: reg=ds(3), rm=ax */

	check_bytes("MOVL %EAX, %EBX", mov, sizeof(mov));
	check_bytes("REP; MOVSB", rep_movsb, sizeof(rep_movsb));
	check_bytes("MOVL %GS:0, %EAX", gs_load, sizeof(gs_load));
	check_bytes("MOVL %CR0, %EAX", cr_move, sizeof(cr_move));
	check_bytes("FADD %ST(1), %ST", st_add, sizeof(st_add));
	check_bytes("MOVW %DS, %AX", segment_move, sizeof(segment_move));

	/* LLVM refuses an upper case mnemonic after a repeat or lock prefix, so these are compared with GNU as alone. */
	check_bytes("REP MOVSB", rep_movsb, sizeof(rep_movsb));
	check_bytes("LOCK ADDL $1, (%EBX)", lock_add, sizeof(lock_add));

	/* A register of 64-bit code stays refused in any case. */
	check_refused("MOVL %RAX, %EBX");
}

/*
 * Checks the size prefix words: data16 and data32 set the size of the operands, addr16 and addr32 the size of the
 * address, and alone they are their bytes.  The bytes are those GNU as writes.
 */
static void
test_size_prefixes(void)
{
	static const unsigned char code16[] = {
		0x67, 0x0f, 0x01, 0x15, 0x34, 0x12, 0x00, 0x00, 0x67, 0x66, 0x0f, 0x01, 0x15, 0x34, 0x12, 0x00,
		0x00, 0x66, 0xea, 0x00, 0x00, 0x01, 0x00, 0x08, 0x00, 0x67, 0xa4, 0x67, 0x90, 0x67, 0xe2, 0x00
	};
	static const unsigned char code32[] = { 0x67, 0x0f, 0x01, 0x16, 0x34, 0x12, 0x66, 0xc3, 0x67, 0xa1, 0x34, 0x12 };
	static const unsigned char alone[] = { 0x66, 0x67, 0xf3, 0x66 };

	/* In 16-bit code the words make the address and the operands 32 bits. */
	check_bytes(".code16\naddr32 lgdt 0x1234\ndata32 addr32 lgdt 0x1234\ndata32 ljmp $8, $0x10000\naddr32 movsb\naddr32 nop\naddr32 loop 1f\n1:\n", code16, sizeof(code16));

	/* In 32-bit code they make them 16 bits. */
	check_bytes("addr16 lgdt 0x1234\ndata16 ret\naddr16 movl 0x1234, %eax\n", code32, sizeof(code32));

	/* Alone, the words are their bytes in the order written. */
	check_bytes(".code16\ndata32 addr32\nrep data32\n", alone, sizeof(alone));
}

/*
 * Checks unsized mnemonics (mov, add, in, out, popcnt, bsf, bsr, crc32) and
 * ltr, fnsave, frstor, rdrand, movzx, movsx, plus negative guard cases.
 */
static void
test_unsized_and_extra(void)
{
	static const unsigned char b_mov[] = { 0x89, 0xc3 };
	static const unsigned char b_add[] = { 0x83, 0xc0, 0x01 };
	static const unsigned char b_in[] = { 0xec };
	static const unsigned char b_out[] = { 0xee };
	static const unsigned char b_popcnt[] = { 0xf3, 0x0f, 0xb8, 0xd8 };
	static const unsigned char b_ltr_reg[] = { 0x0f, 0x00, 0xd8 };
	static const unsigned char b_ltr_mem[] = { 0x0f, 0x00, 0x18 };
	static const unsigned char b_fnsave[] = { 0xdd, 0x30 };
	static const unsigned char b_frstor[] = { 0xdd, 0x20 };
	static const unsigned char b_rdrand16[] = { 0x66, 0x0f, 0xc7, 0xf0 };
	static const unsigned char b_rdrand32[] = { 0x0f, 0xc7, 0xf0 };
	static const unsigned char b_bsf[] = { 0x0f, 0xbc, 0xd8 };
	static const unsigned char b_bsr[] = { 0x0f, 0xbd, 0xd8 };
	static const unsigned char b_crc32b[] = { 0xf2, 0x0f, 0x38, 0xf0, 0xd8 };
	static const unsigned char b_crc32w[] = { 0x66, 0xf2, 0x0f, 0x38, 0xf1, 0xd8 };
	static const unsigned char b_crc32l[] = { 0xf2, 0x0f, 0x38, 0xf1, 0xd8 };
	static const unsigned char b_movzx[] = { 0x0f, 0xb6, 0xd8 };
	static const unsigned char b_movsx[] = { 0x0f, 0xbf, 0xd8 };

	check_bytes("mov %eax, %ebx", b_mov, sizeof(b_mov));
	check_bytes("add $1, %eax", b_add, sizeof(b_add));
	check_bytes("in (%dx), %al", b_in, sizeof(b_in));
	check_bytes("out %al, (%dx)", b_out, sizeof(b_out));
	check_bytes("popcnt %eax, %ebx", b_popcnt, sizeof(b_popcnt));
	check_bytes("ltr %ax", b_ltr_reg, sizeof(b_ltr_reg));
	check_bytes("ltr (%eax)", b_ltr_mem, sizeof(b_ltr_mem));
	check_bytes("fnsave (%eax)", b_fnsave, sizeof(b_fnsave));
	check_bytes("frstor (%eax)", b_frstor, sizeof(b_frstor));
	check_bytes("rdrand %ax", b_rdrand16, sizeof(b_rdrand16));
	check_bytes("rdrand %eax", b_rdrand32, sizeof(b_rdrand32));
	check_bytes("bsf %eax, %ebx", b_bsf, sizeof(b_bsf));
	check_bytes("bsr %eax, %ebx", b_bsr, sizeof(b_bsr));
	check_bytes("crc32 %al, %ebx", b_crc32b, sizeof(b_crc32b));
	check_bytes("crc32 %ax, %ebx", b_crc32w, sizeof(b_crc32w));
	check_bytes("crc32 %eax, %ebx", b_crc32l, sizeof(b_crc32l));
	check_bytes("movzx %al, %ebx", b_movzx, sizeof(b_movzx));
	check_bytes("movsx %ax, %ebx", b_movsx, sizeof(b_movsx));

	/* Guard 1: ambiguous unsized memory-immediate stays refused. */
	check_refused("mov $1, (%eax)");
	check_refused("add $1, (%eax)");

	/* Guard 2: invalid operand sizes/kinds for new instructions stay refused. */
	check_refused("ltr %al");
	check_refused("rdrand %al");
	check_refused("fnsave %eax");
	check_refused("frstor %eax");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_vectors();
	test_refused();
	test_directives();
	test_size_prefixes();
	test_upper_case();
	test_unsized_and_extra();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_i386_x86");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
