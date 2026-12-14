/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Round-trip tests of the m68k encoder and the independent decoder.
 *
 * The encoder is written from the instruction pages of the programmer's reference manual and the decoder from its
 * operation code map, by different hands, so a disagreement between them is a mistake in one of the two.  The tests
 * are of two kinds.
 *
 * The random test builds instructions from a table of forms (the operand classes of each instruction, worked out
 * here from the manual's tables of addressing categories) with a generator of a fixed seed.  Each instruction is
 * written as canonical text by the encoder's formatter, assembled to bytes through the assembler core, decoded back
 * to text by the decoder, and assembled again.  The decoder must read exactly the bytes the encoder wrote, give the
 * same text, and the second assembly must give the same bytes.
 *
 * The bytes test goes the other way: random byte strings that the decoder reads are assembled again.  The encoder
 * writes one encoding of an instruction, and the decoder also reads others that mean the same (a full extension
 * word where a brief one would do, a base displacement written with more bits than it needs); those must come back
 * as the same text, and as the encoder's own encoding.  What the encoder does not write at all is counted by
 * the reason and listed in the output, never silently skipped.
 *
 * The messages of refused texts are kept in a scratch file.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "tests/m68kdec.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "as/as.h"
#include "m68k/m68k.h"

/* The longest text of one instruction. */
#define TEXT_SIZE		256

/* The most bytes of one instruction. */
#define BYTES_SIZE		64

/* How many instructions the random test builds, at least. */
#define ROUNDTRIP_CASES		200000UL

/* How many random byte strings the bytes test decodes. */
#define BYTES_CASES		2000000UL

/* The most failures the tests print in full; the later ones are only counted. */
#define REPORT_LIMIT		40UL

/* The most forms the table of forms holds. */
#define FORM_LIMIT		2048U

/*
 * The addressing modes of an effective address, one bit each, to make the categories of the manual.
 */
#define EA_DREG		(1U << 0)
#define EA_AREG		(1U << 1)
#define EA_IND		(1U << 2)
#define EA_POSTINC	(1U << 3)
#define EA_PREDEC	(1U << 4)
#define EA_DISP		(1U << 5)
#define EA_INDEX	(1U << 6)
#define EA_ABS_W	(1U << 7)
#define EA_ABS_L	(1U << 8)
#define EA_PC_DISP	(1U << 9)
#define EA_PC_INDEX	(1U << 10)
#define EA_IMM		(1U << 11)

/*
 * The addressing categories of [M68KPRM] Section 2 (Table 2-4 and the instruction pages): data is every mode
 * except the address register, memory is every mode that names a place in memory, control is the modes that
 * name an address without reading or changing it, and alterable is every mode that can be written.
 */
#define EA_ALL		(EA_DREG | EA_AREG | EA_IND | EA_POSTINC | EA_PREDEC | EA_DISP | EA_INDEX | EA_ABS_W | EA_ABS_L | EA_PC_DISP | EA_PC_INDEX | EA_IMM)
#define EA_DATA		(EA_ALL & ~EA_AREG)
#define EA_MEMORY	(EA_ALL & ~(EA_DREG | EA_AREG | EA_IMM))
#define EA_CONTROL	(EA_IND | EA_DISP | EA_INDEX | EA_ABS_W | EA_ABS_L | EA_PC_DISP | EA_PC_INDEX)
#define EA_ALTERABLE	(EA_DREG | EA_AREG | EA_IND | EA_POSTINC | EA_PREDEC | EA_DISP | EA_INDEX | EA_ABS_W | EA_ABS_L)
#define EA_DATA_ALT	(EA_ALTERABLE & ~EA_AREG)
#define EA_MEMORY_ALT	(EA_DATA_ALT & ~EA_DREG)
#define EA_CONTROL_ALT	(EA_CONTROL & ~(EA_PC_DISP | EA_PC_INDEX))

/*
 * What one operand of a form is.
 */
enum rt_kind {
	RK_NONE,
	RK_DREG,		/* a data register */
	RK_AREG,		/* an address register */
	RK_EA,			/* an effective address of the form's mask, an immediate of the form's size */
	RK_IMM,			/* an immediate of the form's size */
	RK_IMM_WORD,		/* an immediate that fits a word (the displacement of link.w) */
	RK_IMM_LONG,		/* an immediate that fits a long word (the displacement of link.l) */
	RK_QUICK,		/* 1 to 8 */
	RK_MOVEQ,		/* -128 to 127 */
	RK_TRAP,		/* 0 to 15 */
	RK_TARGET,		/* a branch target at a distance the form's size reaches */
	RK_PAIR,		/* two different data registers dr:dq or dh:dl */
	RK_LIST,		/* a register list of movem */
	RK_FREG,		/* a floating-point register */
	RK_FPAIR,		/* two floating-point registers fpc:fps */
	RK_FPCR,		/* the control register fpcr */
	RK_FPSR,		/* the control register fpsr */
	RK_FPIAR,		/* the control register fpiar */
	RK_FLIST,		/* a floating-point register list of fmovem */
	RK_FCLIST,		/* two or three control registers */
	RK_FOFFSET		/* the offset of fmovecr, 0 to 127 */
};

/*
 * One form of instruction: the mnemonic, the size suffix, and what its operands are.
 */
struct rt_form {
	const char *mnemonic;
	enum m68k_size size;
	enum rt_kind kind[3];
	unsigned mask[3];		/* RK_EA: the modes that may appear */
};

/*
 * The generator's state: a xorshift number that is never zero.  It is seeded at the start of each test.
 */
static uint32_t rt_state;

/*
 * The forms of the instructions the encoder documents, filled once by build_forms.
 */
static struct rt_form rt_forms[FORM_LIMIT];

/* How many forms the table holds. */
static unsigned rt_form_count;

/*
 * The assembler core's target and operation table for the tests: the m68k target's description under another
 * name and the hooks of the encoder.  They are filled once and live to the end of the program.
 */
static struct zc_target rt_target;
static struct as_target_ops rt_ops;

/*
 * Where the assembler's messages go: a scratch file nobody reads.
 */
static FILE *rt_diagnostic_stream;

/*
 * The names of the integer conditions: the suffix of Bcc and Scc.  Condition 0 and 1 (t and f) are the
 * branches bra and bsr and the set instructions st and sf.
 *
 * Values referenced: [M68KPRM] 3.6 Table 3-19.
 */
static const char *const rt_condition_name[16] = {
	"t", "f", "hi", "ls", "cc", "cs", "ne", "eq",
	"vc", "vs", "pl", "mi", "ge", "lt", "gt", "le"
};

/*
 * The instructions the decoder reads that the encoder never writes, with the names the bytes test counts them under.
 */
#define REFUSAL_KINDS		6U
static const char *const rt_refusal_name[REFUSAL_KINDS] = {
	"rotate", "bit operation", "dbcc", "extended immediate", "64-bit multiply or divide with one register twice",
	"base displacement beyond 16 bits with no index register"
};

/* How many decoded instructions the assembler refused for each reason of the table above. */
static unsigned long rt_refusal_count[REFUSAL_KINDS];

/* The counts of the bytes test: strings drawn, instructions decoded, encodings equal to the encoder's, and encodings that mean the same with other bytes. */
static unsigned long rt_drawn;
static unsigned long rt_decoded;
static unsigned long rt_same_bytes;
static unsigned long rt_other_bytes;

/* How many instructions came back with the base displacement of (N,%an) spelled N(%an), by the encoder's choice of the shorter mode. */
static unsigned long rt_respelled;

/* The counts the tests keep: the instructions built, and the three kinds of failure. */
static unsigned long rt_cases;
static unsigned long rt_mismatches;
static unsigned long rt_refused;

/* Forward declarations of the static functions. */
static void make_roundtrip_ops(void);
static int assemble_one(const char *text, unsigned char *bytes, size_t capacity, unsigned *length);
static uint32_t rt_next(void);
static uint32_t rt_below(uint32_t limit);
static int64_t rt_range(int64_t minimum, int64_t maximum);
static struct m68k_asm_operand rt_expression(enum m68k_operand_kind kind, int64_t value);
static struct m68k_asm_operand rt_register(enum m68k_operand_kind kind, unsigned number);
static struct m68k_asm_operand rt_displacement(enum m68k_operand_kind kind, unsigned base);
static struct m68k_asm_operand rt_index(enum m68k_operand_kind kind, unsigned base);
static int64_t rt_immediate_value(unsigned bytes);
static struct m68k_asm_operand rt_effective_address(unsigned mask, enum m68k_size size);
static struct m68k_asm_operand rt_list(unsigned shift, unsigned width);
static struct m68k_asm_operand rt_control_list(void);
static struct m68k_asm_operand rt_operand(const struct rt_form *form, unsigned index);
static unsigned size_bytes(enum m68k_size size);
static void add_form(const char *mnemonic, enum m68k_size size, enum rt_kind kind0, unsigned mask0, enum rt_kind kind1, unsigned mask1);
static void add_cas_forms(void);
static void add_integer_forms(void);
static unsigned float_source_mask(enum m68k_size size);
static unsigned float_destination_mask(enum m68k_size size);
static void add_float_forms(void);
static void build_forms(void);
static void report_roundtrip(const char *what, const char *text, const unsigned char *bytes, unsigned length, const char *other);
static void run_roundtrip_case(const struct rt_form *form);
static void test_roundtrip_random(void);
static int mnemonic_starts(const char *text, const char *prefix);
static int has_extended_immediate(const char *text);
static const char *find_base_comma(const char *open, const char *close);
static int has_index_operand(const char *text);
static void spell_base_displacements(const char *text, char *out, size_t size);
static int has_equal_pair(const char *text);
static int has_wide_base(const char *text);
static int explain_refusal(const char *text);
static void report_bytes(const char *what, const char *text, const unsigned char *bytes, unsigned length, const char *other);
static void check_decoded_bytes(const unsigned char *bytes, const char *text, unsigned length);
static void test_roundtrip_bytes(void);
static void test_roundtrip_vectors(void);
static void feed_decoder(const unsigned char *bytes, unsigned length);
static void test_roundtrip_full_words(void);
static void test_roundtrip_cas_words(void);
static void test_roundtrip_cas2(void);
static void test_roundtrip_extended_immediates(void);
static void print_refusals(void);

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_roundtrip_random();
	test_roundtrip_vectors();
	test_roundtrip_bytes();
	test_roundtrip_full_words();
	test_roundtrip_cas_words();
	test_roundtrip_cas2();
	test_roundtrip_extended_immediates();
	print_refusals();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_m68k_roundtrip");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}

/*
 * Fills the target and the operation table the assembler core is given, and opens the scratch file.
 */
static void
make_roundtrip_ops(void)
{
	/* The target is the m68k target's description under another name. */
	memcpy(&rt_target, &zc_target_m68k, sizeof(rt_target));
	rt_target.name = "m68k-roundtrip";

	/* The operation table is the six hooks of the encoder. */
	rt_ops.target = &rt_target;
	rt_ops.comment_chars = "|";
	rt_ops.instruction = m68k_as_instruction;
	rt_ops.apply_fixup = m68k_as_apply_fixup;
	rt_ops.modifier = m68k_as_modifier;
	rt_ops.directive = m68k_as_directive;
	rt_ops.data_reloc = m68k_as_data_reloc;
	rt_ops.fill_code = m68k_as_fill_code;

	/* The messages of refused texts go to a scratch file. */
	rt_diagnostic_stream = tmpfile();
	if (rt_diagnostic_stream == NULL) {
		fprintf(stderr, "cannot open a scratch file\n");
		exit(2);
	}
}

/*
 * Assembles one statement and returns its bytes: 0, or -1 when the assembler refused it, left a relocation, or gave more bytes than capacity.
 */
static int
assemble_one(
	const char *text,
	unsigned char *bytes,
	size_t capacity,
	unsigned *length)
{
	struct zc_obj obj;
	struct zc_diag diag;
	const struct zc_obj_section *section;
	uint32_t index;
	int status;

	/* Starts a fresh diagnostic sink and an empty object for the text. */
	zc_diag_init(&diag, "test_m68k_roundtrip", rt_diagnostic_stream);
	zc_obj_init(&obj, &rt_target);

	/* Assembles the text. */
	status = as_assemble_ops("test.s", text, strlen(text), &rt_target, &rt_ops, &obj, &diag);
	if (status != 0 || diag.error_count != 0) {
		zc_obj_free(&obj);
		return -1;
	}

	/* The instruction is in .text and leaves nothing to relocate. */
	index = zc_obj_find_section(&obj, ".text");
	section = zc_obj_section_at(&obj, index);
	if (section->relocs.count != 0 || section->data.length > capacity) {
		zc_obj_free(&obj);
		return -1;
	}

	/* Copies the bytes out before the object goes. */
	memcpy(bytes, section->data.data, section->data.length);
	*length = (unsigned)section->data.length;
	zc_obj_free(&obj);

	/* Succeeded: the bytes are the encoding. */
	return 0;
}

/*
 * Returns the next number of the generator (a xorshift step; the state is never zero).
 */
static uint32_t
rt_next(void)
{
	uint32_t value;

	/* One xorshift step. */
	value = rt_state;
	value ^= value << 13;
	value ^= value >> 17;
	value ^= value << 5;
	rt_state = value;

	/* The new state is the number. */
	return value;
}

/*
 * Returns a number from 0 to limit - 1.
 */
static uint32_t
rt_below(
	uint32_t limit)
{
	/* The high bits are the better ones. */
	return (rt_next() >> 8) % limit;
}

/*
 * Returns a number from minimum to maximum, both included, with the ends and the values next to zero over-represented.
 */
static int64_t
rt_range(
	int64_t minimum,
	int64_t maximum)
{
	uint64_t span;
	uint64_t draw;
	uint32_t pick;

	/* One draw in eight is an end of the range, one in eight is next to zero when zero is inside. */
	pick = rt_below(8);
	if (pick == 0)
		return minimum;
	if (pick == 1)
		return maximum;
	if (pick == 2 && minimum <= 0 && maximum >= 0)
		return 0;
	if (pick == 3 && minimum <= -1 && maximum >= 1)
		return (int64_t)rt_below(3) - 1;

	/* Otherwise a uniform value; the span is at most 2^32 here. */
	span = (uint64_t)(maximum - minimum) + 1U;
	draw = ((uint64_t)rt_next() << 8) ^ (uint64_t)rt_next();
	return minimum + (int64_t)(draw % span);
}

/*
 * Returns an operand of a kind that holds a constant: an immediate, an absolute address or a target.
 */
static struct m68k_asm_operand
rt_expression(
	enum m68k_operand_kind kind,
	int64_t value)
{
	struct m68k_asm_operand operand;

	/* A constant expression. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = kind;
	operand.expr.is_constant = 1;
	operand.expr.value = value;

	/* The operand. */
	return operand;
}

/*
 * Returns a register operand of the kind (data, address or floating point) with the hardware number.
 */
static struct m68k_asm_operand
rt_register(
	enum m68k_operand_kind kind,
	unsigned number)
{
	struct m68k_asm_operand operand;

	/* Only the number matters. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = kind;
	operand.number = number;

	/* The operand. */
	return operand;
}

/*
 * Returns a base-register or PC operand with a 16-bit displacement: (An) with kind M68K_OPD_DISP or M68K_OPD_PC_DISP.
 */
static struct m68k_asm_operand
rt_displacement(
	enum m68k_operand_kind kind,
	unsigned base)
{
	struct m68k_asm_operand operand;

	/* The base register and a displacement of 16 bits. */
	operand = rt_expression(kind, rt_range(-32768, 32767));
	operand.number = base;

	/* The operand. */
	return operand;
}

/*
 * Returns an indexed operand, (d,An,Xn.size*scale) or (d,PC,Xn.size*scale).
 *
 * The displacement is one the brief form holds in two draws of five, one a base displacement of 16 bits in
 * two draws of five, and one of 32 bits in the last; the encoder chooses the extension word.
 */
static struct m68k_asm_operand
rt_index(
	enum m68k_operand_kind kind,
	unsigned base)
{
	struct m68k_asm_operand operand;
	int64_t value;
	uint32_t pick;
	uint32_t size_pick;

	/* The width of the displacement. */
	pick = rt_below(5);
	if (pick < 2) {
		value = rt_range(-128, 127);
	} else if (pick < 4) {
		value = rt_range(-32768, 32767);
	} else {
		value = rt_range(-2147483647 - 1, 2147483647);
	}

	/* The base register, the index register (d0 to d7, then a0 to a7), its size and its scale. */
	operand = rt_expression(kind, value);
	operand.number = base;
	operand.index_reg = rt_below(16);
	size_pick = rt_below(2);
	if (size_pick == 0)
		operand.index_size = 2;
	else
		operand.index_size = 4;
	operand.scale = 1U << rt_below(4);

	/* The operand. */
	return operand;
}

/*
 * Returns a value for an immediate of the given width in bytes: as a signed number or as an unsigned one.
 */
static int64_t
rt_immediate_value(
	unsigned bytes)
{
	/* A byte, a word and a long word. */
	if (bytes == 1)
		return rt_range(-128, 255);
	if (bytes == 2)
		return rt_range(-32768, 65535);

	/* The immediate of a double precision value is any 64 bits. */
	if (bytes == 8)
		return (int64_t)(((uint64_t)rt_next() << 32) ^ (uint64_t)rt_next());

	/* The immediate of a long word. */
	return rt_range(-2147483647 - 1, 4294967295L);
}

/*
 * Returns the bytes an operation of a size works on.
 */
static unsigned
size_bytes(
	enum m68k_size size)
{
	/* A byte, a word, and a long word or a single. */
	if (size == M68K_SIZE_B)
		return 1;
	if (size == M68K_SIZE_W)
		return 2;
	if (size == M68K_SIZE_D)
		return 8;
	if (size == M68K_SIZE_X)
		return 12;
	return 4;
}

/*
 * Returns an effective-address operand of one of the modes in mask.
 */
static struct m68k_asm_operand
rt_effective_address(
	unsigned mask,
	enum m68k_size size)
{
	struct m68k_asm_operand operand;
	unsigned modes[12];
	unsigned count;
	unsigned bit;
	unsigned pick;

	/* Lists the modes of the mask. */
	count = 0;
	for (bit = 0;
	     bit < 12;
	     bit++) {
		if ((mask & (1U << bit)) != 0) {
			modes[count] = 1U << bit;
			count++;
		}
	}
	CHECK(count != 0);

	/* Chooses one of them. */
	pick = modes[rt_below(count)];

	/* Builds an operand of the mode with random fields. */
	switch (pick) {
	case EA_DREG:
		return rt_register(M68K_OPD_DREG, rt_below(8));

	case EA_AREG:
		return rt_register(M68K_OPD_AREG, rt_below(8));

	case EA_IND:
		return rt_register(M68K_OPD_IND, rt_below(8));

	case EA_POSTINC:
		return rt_register(M68K_OPD_POSTINC, rt_below(8));

	case EA_PREDEC:
		return rt_register(M68K_OPD_PREDEC, rt_below(8));

	case EA_DISP:
		return rt_displacement(M68K_OPD_DISP, rt_below(8));

	case EA_INDEX:
		return rt_index(M68K_OPD_INDEX, rt_below(8));

	case EA_ABS_W:
		return rt_expression(M68K_OPD_ABS_W, rt_range(-32768, 32767));

	case EA_ABS_L:
		return rt_expression(M68K_OPD_ABS_L, rt_range(-2147483647 - 1, 2147483647));

	case EA_PC_DISP:
		return rt_displacement(M68K_OPD_PC_DISP, 0);

	case EA_PC_INDEX:
		return rt_index(M68K_OPD_PC_INDEX, 0);

	default:
		break;
	}

	/* The last mode is the immediate, of the size of the operation. */
	operand = rt_expression(M68K_OPD_IMM, rt_immediate_value(size_bytes(size)));

	/* The operand. */
	return operand;
}

/*
 * Returns a register list of the bits shift to shift + width - 1 of the list word, never empty.
 *
 * A third of the lists are a run, a third are sparse and a third are dense, so that the ranges of the text
 * (d0-d3) and the single registers are both met.
 */
static struct m68k_asm_operand
rt_list(
	unsigned shift,
	unsigned width)
{
	struct m68k_asm_operand operand;
	uint32_t mask;
	uint32_t limit;
	uint32_t low;
	uint32_t high;
	uint32_t pick;

	/* The bits that may be set. */
	limit = (1UL << width) - 1UL;

	/* The three shapes. */
	pick = rt_below(3);
	if (pick == 0) {
		low = rt_below(width);
		high = low + rt_below(width - low);
		mask = ((1UL << (high + 1U)) - 1UL) & ~((1UL << low) - 1UL);
	} else if (pick == 1) {
		mask = rt_next() & rt_next() & rt_next();
	} else {
		mask = rt_next() | rt_next();
	}
	mask &= limit;
	if (mask == 0)
		mask = 1UL << rt_below(width);

	/* The list operand. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_REGLIST;
	operand.reglist = mask << shift;
	return operand;
}

/*
 * Returns a list of two or three of the control registers fpcr, fpsr and fpiar (the bits 24 to 26).
 */
static struct m68k_asm_operand
rt_control_list(void)
{
	static const uint32_t choices[4] = { 3UL, 5UL, 6UL, 7UL };
	struct m68k_asm_operand operand;

	/* One of the four sets of at least two registers. */
	memset(&operand, 0, sizeof(operand));
	operand.kind = M68K_OPD_REGLIST;
	operand.reglist = choices[rt_below(4)] << M68K_REGLIST_CTRL_SHIFT;
	return operand;
}

/*
 * Builds one operand of a form.
 */
static struct m68k_asm_operand
rt_operand(
	const struct rt_form *form,
	unsigned index)
{
	struct m68k_asm_operand operand;
	unsigned first;
	unsigned second;
	int64_t distance;

	/* Each kind has its generator. */
	switch (form->kind[index]) {
	case RK_DREG:
		return rt_register(M68K_OPD_DREG, rt_below(8));

	case RK_AREG:
		return rt_register(M68K_OPD_AREG, rt_below(8));

	case RK_EA:
		return rt_effective_address(form->mask[index], form->size);

	case RK_IMM:
		return rt_expression(M68K_OPD_IMM, rt_immediate_value(size_bytes(form->size)));

	case RK_IMM_WORD:
		return rt_expression(M68K_OPD_IMM, rt_range(-32768, 32767));

	case RK_IMM_LONG:
		return rt_expression(M68K_OPD_IMM, rt_range(-2147483647 - 1, 2147483647));

	case RK_QUICK:
		return rt_expression(M68K_OPD_IMM, rt_range(1, 8));

	case RK_MOVEQ:
		return rt_expression(M68K_OPD_IMM, rt_range(-128, 127));

	case RK_TRAP:
		return rt_expression(M68K_OPD_IMM, rt_range(0, 15));

	case RK_PAIR:
		first = rt_below(8);
		second = (first + 1U + rt_below(7)) % 8U;
		operand = rt_register(M68K_OPD_DPAIR, first);
		operand.index_reg = second;
		return operand;

	case RK_LIST:
		return rt_list(M68K_REGLIST_DATA_SHIFT, 16);

	case RK_FREG:
		return rt_register(M68K_OPD_FREG, rt_below(8));

	case RK_FPAIR:
		first = rt_below(8);
		second = rt_below(8);
		operand = rt_register(M68K_OPD_FPAIR, first);
		operand.index_reg = second;
		return operand;

	case RK_FPCR:
		return rt_register(M68K_OPD_FPCR, 0);

	case RK_FPSR:
		return rt_register(M68K_OPD_FPSR, 0);

	case RK_FPIAR:
		return rt_register(M68K_OPD_FPIAR, 0);

	case RK_FLIST:
		return rt_list(M68K_REGLIST_FLOAT_SHIFT, 8);

	case RK_FCLIST:
		return rt_control_list();

	case RK_FOFFSET:
		return rt_expression(M68K_OPD_IMM, rt_range(0, 127));

	case RK_TARGET:
		/* A short branch reaches a displacement of -128 to 127 except 0 and -1; the distance is that and 2. */
		if (form->size == M68K_SIZE_S) {
			distance = rt_range(-126, 129);
			if (distance == 2 || distance == 1)
				distance = 4;
		} else if (form->size == M68K_SIZE_W) {
			distance = rt_range(-32766, 32769);
			if (distance == 2 && strcmp(form->mnemonic, "fbf") == 0)
				distance = 6;
		} else {
			distance = rt_range(-2147483647 - 1 + 2, 2147483647);
		}
		return rt_expression(M68K_OPD_TARGET, distance);

	default:
		break;
	}

	/* A kind this part of the file does not make. */
	zc_internal_error(__FILE__, __LINE__, "unknown operand kind");
	memset(&operand, 0, sizeof(operand));
	return operand;
}

/*
 * Adds one form to the table.
 */
static void
add_form(
	const char *mnemonic,
	enum m68k_size size,
	enum rt_kind kind0,
	unsigned mask0,
	enum rt_kind kind1,
	unsigned mask1)
{
	struct rt_form *form;

	/* The table has room for every form this file writes. */
	CHECK(rt_form_count < FORM_LIMIT);

	/* Stores the form. */
	form = &rt_forms[rt_form_count];
	rt_form_count++;
	form->mnemonic = mnemonic;
	form->size = size;
	form->kind[0] = kind0;
	form->kind[1] = kind1;
	form->kind[2] = RK_NONE;
	form->mask[0] = mask0;
	form->mask[1] = mask1;
	form->mask[2] = 0;
}

/*
 * Adds the forms of the compare and swap: three operands, the compare register, the update register (both data
 * registers, possibly the same one) and a memory alterable address.
 *
 * Values referenced: [M68KPRM] CAS (Dc, Du, <ea>; the effective address is in the memory alterable category,
 * Section 2 Table 2-4).
 */
static void
add_cas_forms(void)
{
	static const enum m68k_size sizes[3] = { M68K_SIZE_B, M68K_SIZE_W, M68K_SIZE_L };
	unsigned width;

	/* One form for each size; add_form takes two operands, so the third is set on the form it stored. */
	for (width = 0;
	     width < 3;
	     width++) {
		add_form("cas", sizes[width], RK_DREG, 0, RK_DREG, 0);
		rt_forms[rt_form_count - 1].kind[2] = RK_EA;
		rt_forms[rt_form_count - 1].mask[2] = EA_MEMORY_ALT;
	}
}

/*
 * Adds the forms of the integer instructions.
 *
 * Values referenced: [M68KPRM] Section 4, the "Instruction Format" and "Operand Syntax" of each instruction (the
 * addressing categories of each operand) and Table 2-4.
 */
static void
add_integer_forms(void)
{
	static const enum m68k_size sizes[3] = { M68K_SIZE_B, M68K_SIZE_W, M68K_SIZE_L };
	static const char *const logical[4] = { "and", "or", "add", "sub" };
	static const char *const immediate[6] = { "addi", "subi", "andi", "ori", "eori", "cmpi" };
	static const char *const unary[5] = { "clr", "neg", "negx", "not", "tst" };
	static const char *const shifts[4] = { "asl", "asr", "lsl", "lsr" };
	unsigned index;
	unsigned width;
	unsigned count;
	unsigned source_mask;

	/* move: any source (an address register only for words and longs) to a data alterable destination. */
	for (width = 0;
	     width < 3;
	     width++) {
		source_mask = EA_ALL;
		if (width == 0)
			source_mask = EA_DATA;
		add_form("move", sizes[width], RK_EA, source_mask, RK_EA, EA_DATA_ALT);
	}

	/* movea takes a word or a long word from any source into an address register. */
	add_form("movea", M68K_SIZE_W, RK_EA, EA_ALL, RK_AREG, 0);
	add_form("movea", M68K_SIZE_L, RK_EA, EA_ALL, RK_AREG, 0);
	add_form("moveq", M68K_SIZE_NONE, RK_MOVEQ, 0, RK_DREG, 0);

	/* lea and pea name a control address. */
	add_form("lea", M68K_SIZE_NONE, RK_EA, EA_CONTROL, RK_AREG, 0);
	add_form("pea", M68K_SIZE_NONE, RK_EA, EA_CONTROL, RK_NONE, 0);

	/* The one-operand instructions of a size: the destination is data alterable, tst reads any data. */
	for (index = 0;
	     index < 5;
	     index++) {
		for (width = 0;
		     width < 3;
		     width++) {
			if (index == 4) {
				source_mask = EA_ALL;
				if (width == 0)
					source_mask = EA_DATA;
				add_form(unary[index], sizes[width], RK_EA, source_mask, RK_NONE, 0);
			} else {
				add_form(unary[index], sizes[width], RK_EA, EA_DATA_ALT, RK_NONE, 0);
			}
		}
	}

	/* add, sub, and, or: a source into a data register, or a data register into memory. */
	for (index = 0;
	     index < 4;
	     index++) {
		for (width = 0;
		     width < 3;
		     width++) {
			source_mask = EA_DATA;
			if (index >= 2 && width != 0)
				source_mask = EA_ALL;
			add_form(logical[index], sizes[width], RK_EA, source_mask, RK_DREG, 0);
			add_form(logical[index], sizes[width], RK_DREG, 0, RK_EA, EA_MEMORY_ALT);
		}
	}

	/* eor and cmp. */
	for (width = 0;
	     width < 3;
	     width++) {
		add_form("eor", sizes[width], RK_DREG, 0, RK_EA, EA_DATA_ALT);
		source_mask = EA_ALL;
		if (width == 0)
			source_mask = EA_DATA;
		add_form("cmp", sizes[width], RK_EA, source_mask, RK_DREG, 0);
	}

	/* The address forms of add, sub and cmp, for words and long words. */
	for (index = 1;
	     index < 3;
	     index++) {
		add_form("adda", sizes[index], RK_EA, EA_ALL, RK_AREG, 0);
		add_form("suba", sizes[index], RK_EA, EA_ALL, RK_AREG, 0);
		add_form("cmpa", sizes[index], RK_EA, EA_ALL, RK_AREG, 0);
	}

	/* The immediate instructions. */
	for (index = 0;
	     index < 6;
	     index++) {
		for (width = 0;
		     width < 3;
		     width++)
			add_form(immediate[index], sizes[width], RK_IMM, 0, RK_EA, EA_DATA_ALT);
	}

	/* cmpi also reads a destination relative to the program counter, which no other immediate instruction may. */
	for (width = 0;
	     width < 3;
	     width++)
		add_form("cmpi", sizes[width], RK_IMM, 0, RK_EA, EA_PC_DISP | EA_PC_INDEX);

	/* The quick forms take 1 to 8 and any alterable destination, an address register only for words and longs. */
	for (width = 0;
	     width < 3;
	     width++) {
		source_mask = EA_ALTERABLE;
		if (width == 0)
			source_mask = EA_DATA_ALT;
		add_form("addq", sizes[width], RK_QUICK, 0, RK_EA, source_mask);
		add_form("subq", sizes[width], RK_QUICK, 0, RK_EA, source_mask);
	}

	/* addx and subx work between data registers or between predecrement operands. */
	for (width = 0;
	     width < 3;
	     width++) {
		add_form("addx", sizes[width], RK_DREG, 0, RK_DREG, 0);
		add_form("addx", sizes[width], RK_EA, EA_PREDEC, RK_EA, EA_PREDEC);
		add_form("subx", sizes[width], RK_DREG, 0, RK_DREG, 0);
		add_form("subx", sizes[width], RK_EA, EA_PREDEC, RK_EA, EA_PREDEC);
	}

	/* The word multiplications and divisions. */
	add_form("muls", M68K_SIZE_W, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("mulu", M68K_SIZE_W, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("divs", M68K_SIZE_W, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("divu", M68K_SIZE_W, RK_EA, EA_DATA, RK_DREG, 0);

	/* The long forms: a 32-bit result, a 64-bit result or a 64-bit dividend, and the divide that keeps the remainder. */
	add_form("muls", M68K_SIZE_L, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("mulu", M68K_SIZE_L, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("muls", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);
	add_form("mulu", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);
	add_form("divs", M68K_SIZE_L, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("divu", M68K_SIZE_L, RK_EA, EA_DATA, RK_DREG, 0);
	add_form("divs", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);
	add_form("divu", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);
	add_form("divsl", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);
	add_form("divul", M68K_SIZE_L, RK_EA, EA_DATA, RK_PAIR, 0);

	/* The shifts: a count of 1 to 8 or a data register, or one bit of a word in memory. */
	for (index = 0;
	     index < 4;
	     index++) {
		for (width = 0;
		     width < 3;
		     width++) {
			add_form(shifts[index], sizes[width], RK_QUICK, 0, RK_DREG, 0);
			add_form(shifts[index], sizes[width], RK_DREG, 0, RK_DREG, 0);
		}
		add_form(shifts[index], M68K_SIZE_W, RK_EA, EA_MEMORY_ALT, RK_NONE, 0);
	}

	/* The extensions, swap, and the condition sets. */
	add_form("ext", M68K_SIZE_W, RK_DREG, 0, RK_NONE, 0);
	add_form("ext", M68K_SIZE_L, RK_DREG, 0, RK_NONE, 0);
	add_form("extb", M68K_SIZE_L, RK_DREG, 0, RK_NONE, 0);
	add_form("swap", M68K_SIZE_NONE, RK_DREG, 0, RK_NONE, 0);
	for (count = 0;
	     count < 16;
	     count++) {
		static char names[16][8];

		sprintf(names[count], "s%s", rt_condition_name[count]);
		add_form(names[count], M68K_SIZE_NONE, RK_EA, EA_DATA_ALT, RK_NONE, 0);
	}

	/* The branches: bra and bsr (conditions 0 and 1) and the conditional ones. */
	for (count = 0;
	     count < 16;
	     count++) {
		static char names[16][8];

		if (count == 0)
			sprintf(names[count], "bra");
		else if (count == 1)
			sprintf(names[count], "bsr");
		else
			sprintf(names[count], "b%s", rt_condition_name[count]);
		add_form(names[count], M68K_SIZE_S, RK_TARGET, 0, RK_NONE, 0);
		add_form(names[count], M68K_SIZE_W, RK_TARGET, 0, RK_NONE, 0);
		add_form(names[count], M68K_SIZE_L, RK_TARGET, 0, RK_NONE, 0);
	}

	/* The jumps, link, unlk, trap, movem, and the instructions with no operand. */
	add_form("jsr", M68K_SIZE_NONE, RK_EA, EA_CONTROL, RK_NONE, 0);
	add_form("jmp", M68K_SIZE_NONE, RK_EA, EA_CONTROL, RK_NONE, 0);
	add_form("link", M68K_SIZE_W, RK_AREG, 0, RK_IMM_WORD, 0);
	add_form("link", M68K_SIZE_L, RK_AREG, 0, RK_IMM_LONG, 0);
	add_form("unlk", M68K_SIZE_NONE, RK_AREG, 0, RK_NONE, 0);
	add_form("trap", M68K_SIZE_NONE, RK_TRAP, 0, RK_NONE, 0);
	add_form("movem", M68K_SIZE_W, RK_LIST, 0, RK_EA, EA_CONTROL_ALT | EA_PREDEC);
	add_form("movem", M68K_SIZE_L, RK_LIST, 0, RK_EA, EA_CONTROL_ALT | EA_PREDEC);
	add_form("movem", M68K_SIZE_W, RK_EA, EA_CONTROL | EA_POSTINC, RK_LIST, 0);
	add_form("movem", M68K_SIZE_L, RK_EA, EA_CONTROL | EA_POSTINC, RK_LIST, 0);
	add_form("nop", M68K_SIZE_NONE, RK_NONE, 0, RK_NONE, 0);
	add_form("rts", M68K_SIZE_NONE, RK_NONE, 0, RK_NONE, 0);
	add_form("illegal", M68K_SIZE_NONE, RK_NONE, 0, RK_NONE, 0);
}

/*
 * Returns the modes a floating-point source may be in for a data format.
 *
 * Values referenced: [M68KPRM] FADD and the other arithmetic pages (the source is any data mode), FMOVE: a data
 * register holds only the byte, word, long and single formats, and an extended value is never an immediate here
 * (it takes 96 bits, which the assembler's expressions do not hold).
 */
static unsigned
float_source_mask(
	enum m68k_size size)
{
	unsigned mask;

	/* Any data mode, less what the format cannot be in. */
	mask = EA_DATA;
	if (size == M68K_SIZE_D || size == M68K_SIZE_X)
		mask &= ~EA_DREG;
	if (size == M68K_SIZE_X)
		mask &= ~EA_IMM;
	return mask;
}

/*
 * Returns the modes a floating-point destination in memory may be in for a data format.
 */
static unsigned
float_destination_mask(
	enum m68k_size size)
{
	unsigned mask;

	/* Any data alterable mode, less a data register for the double and extended formats. */
	mask = EA_DATA_ALT;
	if (size == M68K_SIZE_D || size == M68K_SIZE_X)
		mask &= ~EA_DREG;
	return mask;
}

/*
 * Adds the forms of the floating-point instructions.
 *
 * Values referenced: [M68KPRM] Section 4 FADD, FMOVE, FMOVEM, FMOVECR, FSINCOS, FTST, FBcc, FScc and FNOP (the
 * addressing categories), Section 3 Table 3-23 and the opmode table of FADD (the arithmetic names).
 */
static void
add_float_forms(void)
{
	static const enum m68k_size sizes[6] = { M68K_SIZE_B, M68K_SIZE_W, M68K_SIZE_L, M68K_SIZE_S, M68K_SIZE_D, M68K_SIZE_X };
	static const char *const arithmetic[51] = {
		"fint", "fsinh", "fintrz", "fsqrt", "flognp1", "fetoxm1", "ftanh", "fatan", "fasin", "fatanh", "fsin", "ftan",
		"fetox", "ftwotox", "ftentox", "flogn", "flog10", "flog2", "fabs", "fcosh", "fneg", "facos", "fcos", "fgetexp",
		"fgetman", "fdiv", "fmod", "fadd", "fmul", "fsgldiv", "frem", "fscale", "fsglmul", "fsub", "fcmp",
		"fsmove", "fdmove", "fssqrt", "fdsqrt", "fsabs", "fdabs", "fsneg", "fdneg", "fsdiv", "fddiv", "fsadd", "fdadd",
		"fsmul", "fdmul", "fssub", "fdsub"
	};
	static const char *const fp_condition_name[32] = {
		"f", "eq", "ogt", "oge", "olt", "ole", "ogl", "or",
		"un", "ueq", "ugt", "uge", "ult", "ule", "ne", "t",
		"sf", "seq", "gt", "ge", "lt", "le", "gl", "gle",
		"ngle", "ngl", "nle", "nlt", "nge", "ngt", "sne", "st"
	};
	static char branch_names[32][8];
	static char set_names[32][8];
	unsigned index;
	unsigned width;

	/* The arithmetic: a register into a register, or a memory operand of any format into a register. */
	for (index = 0;
	     index < 51;
	     index++) {
		add_form(arithmetic[index], M68K_SIZE_X, RK_FREG, 0, RK_FREG, 0);
		for (width = 0;
		     width < 6;
		     width++)
			add_form(arithmetic[index], sizes[width], RK_EA, float_source_mask(sizes[width]), RK_FREG, 0);
	}

	/* fmove between registers, from a source into a register, and from a register into a destination. */
	add_form("fmove", M68K_SIZE_X, RK_FREG, 0, RK_FREG, 0);
	for (width = 0;
	     width < 6;
	     width++) {
		add_form("fmove", sizes[width], RK_EA, float_source_mask(sizes[width]), RK_FREG, 0);
		add_form("fmove", sizes[width], RK_FREG, 0, RK_EA, float_destination_mask(sizes[width]));
	}

	/* The control registers move by long words; the address register is allowed for fpiar only. */
	add_form("fmove", M68K_SIZE_L, RK_EA, EA_DATA, RK_FPCR, 0);
	add_form("fmove", M68K_SIZE_L, RK_EA, EA_DATA, RK_FPSR, 0);
	add_form("fmove", M68K_SIZE_L, RK_EA, EA_ALL, RK_FPIAR, 0);
	add_form("fmove", M68K_SIZE_L, RK_FPCR, 0, RK_EA, EA_DATA_ALT);
	add_form("fmove", M68K_SIZE_L, RK_FPSR, 0, RK_EA, EA_DATA_ALT);
	add_form("fmove", M68K_SIZE_L, RK_FPIAR, 0, RK_EA, EA_ALTERABLE);

	/* fmovem of floating-point registers (a list or a data register) and of control registers. */
	add_form("fmovem", M68K_SIZE_X, RK_FLIST, 0, RK_EA, EA_CONTROL_ALT | EA_PREDEC);
	add_form("fmovem", M68K_SIZE_X, RK_EA, EA_CONTROL | EA_POSTINC, RK_FLIST, 0);
	add_form("fmovem", M68K_SIZE_X, RK_DREG, 0, RK_EA, EA_CONTROL_ALT | EA_PREDEC);
	add_form("fmovem", M68K_SIZE_X, RK_EA, EA_CONTROL | EA_POSTINC, RK_DREG, 0);
	add_form("fmovem", M68K_SIZE_L, RK_FCLIST, 0, RK_EA, EA_MEMORY_ALT & ~EA_POSTINC);
	add_form("fmovem", M68K_SIZE_L, RK_EA, EA_MEMORY & ~EA_PREDEC, RK_FCLIST, 0);

	/* The constant ROM, the sine and cosine, and the test. */
	add_form("fmovecr", M68K_SIZE_X, RK_FOFFSET, 0, RK_FREG, 0);
	add_form("fsincos", M68K_SIZE_X, RK_FREG, 0, RK_FPAIR, 0);
	for (width = 0;
	     width < 6;
	     width++) {
		add_form("fsincos", sizes[width], RK_EA, float_source_mask(sizes[width]), RK_FPAIR, 0);
		add_form("ftst", sizes[width], RK_EA, float_source_mask(sizes[width]), RK_NONE, 0);
	}
	add_form("ftst", M68K_SIZE_X, RK_FREG, 0, RK_NONE, 0);

	/* The branches and the sets of the 32 conditions, and the no-operation. */
	for (index = 0;
	     index < 32;
	     index++) {
		sprintf(branch_names[index], "fb%s", fp_condition_name[index]);
		sprintf(set_names[index], "fs%s", fp_condition_name[index]);
		add_form(branch_names[index], M68K_SIZE_W, RK_TARGET, 0, RK_NONE, 0);
		add_form(branch_names[index], M68K_SIZE_L, RK_TARGET, 0, RK_NONE, 0);
		add_form(set_names[index], M68K_SIZE_NONE, RK_EA, EA_DATA_ALT, RK_NONE, 0);
	}
	add_form("fnop", M68K_SIZE_NONE, RK_NONE, 0, RK_NONE, 0);
}

/*
 * Builds the table of forms.
 */
static void
build_forms(void)
{
	/* The forms of the integer instructions, then those of the floating-point ones. */
	rt_form_count = 0;
	add_integer_forms();
	add_cas_forms();
	add_float_forms();
}

/*
 * Prints one round-trip failure in full, until the limit; the failures after that are only counted.
 */
static void
report_roundtrip(
	const char *what,
	const char *text,
	const unsigned char *bytes,
	unsigned length,
	const char *other)
{
	unsigned index;

	/* Past the limit the failure is counted and not printed. */
	if (rt_mismatches + rt_refused > REPORT_LIMIT)
		return;

	/* The kind of failure, the text, the bytes and what came back. */
	fprintf(stderr, "roundtrip: %s: [%s] bytes", what, text);
	for (index = 0;
	     index < length;
	     index++)
		fprintf(stderr, " %02X", (unsigned)bytes[index]);
	fprintf(stderr, " other [%s]\n", other);
}

/*
 * Builds one instruction of a form with random operands, and sends it round: text, bytes, text again, bytes again.
 */
static void
run_roundtrip_case(
	const struct rt_form *form)
{
	struct m68k_asm_inst inst;
	struct m68k_encoded encoded;
	const char *message;
	char text[TEXT_SIZE];
	char decoded[TEXT_SIZE];
	unsigned char bytes[BYTES_SIZE];
	unsigned char again[BYTES_SIZE];
	unsigned length;
	unsigned again_length;
	unsigned decoded_length;
	unsigned index;
	int status;

	/* Builds the instruction with random operands of the form's kinds. */
	rt_cases++;
	memset(&inst, 0, sizeof(inst));
	inst.mnemonic = form->mnemonic;
	inst.size = form->size;
	for (index = 0;
	     index < 3 && form->kind[index] != RK_NONE;
	     index++) {
		inst.op[index] = rt_operand(form, index);
		inst.operand_count = index + 1;
	}

	/* Writes its canonical text. */
	status = m68k_format_inst(&inst, text, sizeof(text));
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the formatter refused", form->mnemonic, NULL, 0, "");
		return;
	}

	/* Assembles the text; a refusal of a form the encoder documents is a failure of its own. */
	length = 0;
	status = assemble_one(text, bytes, sizeof(bytes), &length);
	if (status != 0) {
		rt_refused++;
		report_roundtrip("the assembler refused", text, NULL, 0, "");
		return;
	}

	/* The encoder given the operands directly writes the bytes the text gave through the parser. */
	status = m68k_encode(&inst, &encoded, &message);
	if (status != 0 || encoded.fixup_count != 0 || encoded.word_count * 2U != length) {
		rt_mismatches++;
		report_roundtrip("the operands and the text are encoded differently", text, bytes, length, "");
		return;
	}
	for (index = 0;
	     index < encoded.word_count;
	     index++) {
		if (encoded.words[index] != (unsigned)((bytes[index * 2] << 8) | bytes[index * 2 + 1])) {
			rt_mismatches++;
			report_roundtrip("the operands and the text are encoded differently", text, bytes, length, "");
			return;
		}
	}

	/* The decoder reads the bytes back as one instruction of exactly that length. */
	decoded_length = 0;
	decoded[0] = '\0';
	status = m68kdec_decode(bytes, length, decoded, sizeof(decoded), &decoded_length);
	if (status != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder refused", text, bytes, length, "");
		return;
	}
	if (decoded_length != length) {
		rt_mismatches++;
		report_roundtrip("the decoder used another length", text, bytes, length, decoded);
		return;
	}

	/* Its text is the text that was assembled. */
	if (strcmp(decoded, text) != 0) {
		rt_mismatches++;
		report_roundtrip("the decoder wrote another text", text, bytes, length, decoded);
		return;
	}

	/* Assembling the decoder's text gives the same bytes again. */
	again_length = 0;
	status = assemble_one(decoded, again, sizeof(again), &again_length);
	if (status != 0 || again_length != length || memcmp(again, bytes, length) != 0) {
		rt_mismatches++;
		report_roundtrip("the second assembly differs", decoded, again, again_length, text);
		return;
	}
}

/*
 * Checks that the instructions of every form survive a round trip.
 *
 * Instructions with random operands are built from the table of forms with a generator of a fixed seed, written
 * as canonical text, assembled, decoded, and assembled again.  The decoder's text must be the text that was
 * assembled and the second assembly must give the same bytes.
 */
static void
test_roundtrip_random(void)
{
	unsigned long case_index;

	/* Seeds the generator, builds the forms, and sets up the assembler. */
	rt_state = 0x2545F491UL;
	rt_cases = 0;
	rt_mismatches = 0;
	rt_refused = 0;
	make_roundtrip_ops();
	build_forms();
	CHECK(rt_form_count >= 100);

	/* Runs each form in turn until enough instructions have been built. */
	for (case_index = 0;
	     case_index < ROUNDTRIP_CASES + rt_form_count;
	     case_index++)
		run_roundtrip_case(&rt_forms[case_index % rt_form_count]);

	/* Every instruction must come back; the count is printed so that a run that built too few is seen. */
	printf("test_roundtrip_random: %lu instructions of %u forms, %lu mismatches, %lu refused by the assembler\n",
		rt_cases, rt_form_count, rt_mismatches, rt_refused);
	CHECK(rt_cases >= ROUNDTRIP_CASES);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Tells whether a text starts with a mnemonic: the prefix, then a dot or a tab.
 */
static int
mnemonic_starts(
	const char *text,
	const char *prefix)
{
	size_t length;

	/* The prefix must be there and the mnemonic must end after it. */
	length = strlen(prefix);
	if (strncmp(text, prefix, length) != 0)
		return 0;
	if (text[length] == '.' || text[length] == '\t' || text[length] == '\0')
		return 1;
	return 0;
}

/*
 * Tells whether a text holds an immediate of an extended precision value: # and 0x and 24 hex digits.
 */
static int
has_extended_immediate(
	const char *text)
{
	const char *found;
	unsigned digits;

	/* An immediate written as bits. */
	found = strstr(text, "#0x");
	if (found == NULL)
		return 0;

	/* Counts its hex digits. */
	found += 3;
	digits = 0;
	while ((*found >= '0' && *found <= '9') || (*found >= 'a' && *found <= 'f')) {
		digits++;
		found++;
	}
	if (digits == 24)
		return 1;
	return 0;
}

/*
 * Tells whether a text has an operand of the indexed or full forms: a number, a comma and a register inside parentheses.
 */
static int
has_index_operand(
	const char *text)
{
	const char *open;
	const char *comma;
	const char *close;

	/* Looks at each parenthesis in turn. */
	open = strchr(text, '(');
	while (open != NULL) {
		close = strchr(open, ')');
		comma = strchr(open, ',');
		if (close == NULL)
			return 0;
		if (comma != NULL && comma < close && ((open[1] >= '0' && open[1] <= '9') || open[1] == '-'))
			return 1;
		open = strchr(open + 1, '(');
	}
	return 0;
}

/*
 * Finds the comma of a parenthesized number and one register, (N,%an) or (N,%pc): the comma, or NULL when the
 * parentheses from open to close hold anything else (an index register, a second comma, or no number).
 */
static const char *
find_base_comma(
	const char *open,
	const char *close)
{
	const char *comma;

	/* The number comes first. */
	if (!((open[1] >= '0' && open[1] <= '9') || open[1] == '-'))
		return NULL;

	/* One comma, and only one. */
	comma = strchr(open, ',');
	if (comma == NULL || comma > close)
		return NULL;
	if (strchr(comma + 1, ',') != NULL && strchr(comma + 1, ',') < close)
		return NULL;

	/* A register follows it. */
	if (comma[1] != '%')
		return NULL;
	return comma;
}

/*
 * Writes a text with each (N,%an) and (N,%pc), the base displacement with no index register, spelled N(%an) and N(%pc).
 *
 * The decoder writes the full extension word with the index register suppressed as (N,%an), and the 16-bit
 * displacement mode as N(%an); the encoder takes both spellings for the shorter mode.
 */
static void
spell_base_displacements(
	const char *text,
	char *out,
	size_t size)
{
	const char *scan;
	const char *open;
	const char *close;
	const char *comma;
	size_t used;
	size_t length;

	/* Copies the text, rewriting each parenthesis that holds a number and one register. */
	used = 0;
	scan = text;
	open = strchr(scan, '(');
	while (open != NULL) {
		close = strchr(open, ')');
		if (close == NULL)
			break;
		comma = find_base_comma(open, close);
		if (comma != NULL) {
			/* The text up to the parenthesis. */
			length = (size_t)(open - scan);
			CHECK(used + length + 1 < size);
			memcpy(out + used, scan, length);
			used += length;

			/* The number, then the register in parentheses. */
			length = (size_t)(comma - (open + 1));
			CHECK(used + length + 1 < size);
			memcpy(out + used, open + 1, length);
			used += length;
			length = (size_t)(close - comma);
			CHECK(used + length + 1 < size);
			out[used] = '(';
			used++;
			memcpy(out + used, comma + 1, length - 1);
			used += length - 1;
			out[used] = ')';
			used++;
			scan = close + 1;
		}
		open = strchr(close, '(');
	}

	/* The rest of the text. */
	length = strlen(scan);
	CHECK(used + length + 1 < size);
	memcpy(out + used, scan, length);
	used += length;
	out[used] = '\0';
}

/*
 * Tells whether a text is a 64-bit multiply or divide that names one data register twice: %dN:%dN.
 */
static int
has_equal_pair(
	const char *text)
{
	const char *colon;

	/* The pair is written between two data registers and a colon. */
	colon = strchr(text, ':');
	if (colon == NULL || colon < text + 3)
		return 0;
	if (colon[-3] != '%' || colon[-2] != 'd' || colon[1] != '%' || colon[2] != 'd')
		return 0;
	if (colon[-1] == colon[3])
		return 1;
	return 0;
}

/*
 * Tells whether a text has a base displacement with no index register that does not fit 16 bits.
 */
static int
has_wide_base(
	const char *text)
{
	const char *open;
	const char *close;
	const char *comma;
	long value;

	/* Looks at each parenthesis that holds a number and one register. */
	open = strchr(text, '(');
	while (open != NULL) {
		close = strchr(open, ')');
		if (close == NULL)
			return 0;
		comma = find_base_comma(open, close);
		if (comma != NULL) {
			value = strtol(open + 1, NULL, 10);
			if (value < -32768L || value > 32767L)
				return 1;
		}
		open = strchr(close, '(');
	}
	return 0;
}

/*
 * Explains why the assembler may refuse the text of a decoded instruction: the index of the reason in the table
 * above, or -1 when no reason is known.
 *
 * The encoder writes the instructions of a compiler and a hand-written assembly program of the m68k; the decoder
 * reads every instruction of the manual's map that it can name.  The ones the encoder leaves out are the rotates,
 * the bit operations and the decrement-and-branch loops (the encoder has no form for them), and the immediate of
 * an extended precision value, which takes 96 bits.
 */
static int
explain_refusal(
	const char *text)
{
	static const char *const rotates[4] = { "rol", "ror", "roxl", "roxr" };
	static const char *const bits[4] = { "btst", "bchg", "bclr", "bset" };
	unsigned index;

	/* The rotates. */
	for (index = 0;
	     index < 4;
	     index++) {
		if (mnemonic_starts(text, rotates[index]))
			return 0;
	}

	/* The bit operations. */
	for (index = 0;
	     index < 4;
	     index++) {
		if (mnemonic_starts(text, bits[index]))
			return 1;
	}

	/* The decrement and branch: db and a condition. */
	if (text[0] == 'd' && text[1] == 'b')
		return 2;

	/* An extended immediate. */
	if (has_extended_immediate(text))
		return 3;

	/* The pair of registers of a 64-bit form that names one register twice (the manual leaves its meaning open). */
	if (has_equal_pair(text))
		return 4;

	/* A base displacement that does not fit the 16 bits of the mode with no index register. */
	if (has_wide_base(text))
		return 5;

	/* No reason is known. */
	return -1;
}

/*
 * Prints one failure of the bytes test in full, until the limit.
 */
static void
report_bytes(
	const char *what,
	const char *text,
	const unsigned char *bytes,
	unsigned length,
	const char *other)
{
	unsigned index;

	/* Past the limit the failure is counted and not printed. */
	if (rt_mismatches + rt_refused > REPORT_LIMIT)
		return;

	/* The kind of failure, the text, the bytes and what came back. */
	fprintf(stderr, "roundtrip bytes: %s: [%s] bytes", what, text);
	for (index = 0;
	     index < length;
	     index++)
		fprintf(stderr, " %02X", (unsigned)bytes[index]);
	fprintf(stderr, " other [%s]\n", other);
}

/*
 * Sends one instruction the decoder read back through the encoder: its text assembles, to the bytes it came from
 * or to others that decode to the same text, and what it assembles to is stable.
 */
static void
check_decoded_bytes(
	const unsigned char *bytes,
	const char *text,
	unsigned length)
{
	unsigned char again[BYTES_SIZE];
	unsigned char check_bytes[BYTES_SIZE];
	char decoded[TEXT_SIZE];
	char spelled[TEXT_SIZE];
	unsigned again_length;
	unsigned check_length;
	unsigned decoded_length;
	int reason;
	int status;

	/* Assembles the text; a refusal needs a known reason. */
	rt_decoded++;
	again_length = 0;
	status = assemble_one(text, again, sizeof(again), &again_length);
	if (status != 0) {
		reason = explain_refusal(text);
		if (reason >= 0) {
			rt_refusal_count[reason]++;
			return;
		}
		rt_refused++;
		report_bytes("the assembler refused", text, bytes, length, "");
		return;
	}

	/* The encoder's bytes decode to one instruction of their own length. */
	decoded_length = 0;
	decoded[0] = '\0';
	status = m68kdec_decode(again, again_length, decoded, sizeof(decoded), &decoded_length);
	if (status != 0 || decoded_length != again_length) {
		rt_mismatches++;
		report_bytes("the decoder cannot read the encoder's bytes", text, again, again_length, "");
		return;
	}

	/* Its text is the text, or the text with the base displacements spelled the shorter way. */
	if (strcmp(decoded, text) != 0) {
		spell_base_displacements(text, spelled, sizeof(spelled));
		if (strcmp(decoded, spelled) != 0) {
			rt_mismatches++;
			report_bytes("the encoder's bytes read as another text", text, again, again_length, decoded);
			return;
		}
		rt_respelled++;
	}

	/* What the encoder wrote assembles to itself: its own text is stable. */
	check_length = 0;
	status = assemble_one(decoded, check_bytes, sizeof(check_bytes), &check_length);
	if (status != 0 || check_length != again_length || memcmp(check_bytes, again, again_length) != 0) {
		rt_mismatches++;
		report_bytes("the encoder's text does not assemble to its bytes", decoded, again, again_length, text);
		return;
	}

	/* The same bytes are the common case. */
	if (again_length == length && memcmp(again, bytes, length) == 0) {
		rt_same_bytes++;
		return;
	}

	/* Other bytes must be an indexed or full operand written another way, and nothing else. */
	rt_other_bytes++;
	if (!has_index_operand(text)) {
		rt_mismatches++;
		report_bytes("other bytes for an instruction with no indexed operand", text, bytes, length, decoded);
		return;
	}
}

/*
 * Checks the instructions the decoder reads in random byte strings against the encoder.
 *
 * Every instruction the decoder reads comes back as the same text when it is assembled and decoded again.  Its
 * bytes are the encoder's own, or another encoding of an indexed or full operand (a full extension word where a
 * brief one would do, a base displacement of 16 or 32 bits where 0 would do); any other difference is a failure.
 * The instructions the encoder has no form for are counted by reason.
 */
static void
test_roundtrip_bytes(void)
{
	unsigned char bytes[32];
	char text[TEXT_SIZE];
	unsigned length;
	unsigned index;
	unsigned kind;
	int status;

	/* Seeds the generator and starts the counts. */
	rt_state = 0x6C078965UL;
	rt_mismatches = 0;
	rt_refused = 0;
	rt_drawn = 0;
	rt_decoded = 0;
	rt_same_bytes = 0;
	rt_other_bytes = 0;
	rt_respelled = 0;
	for (kind = 0;
	     kind < REFUSAL_KINDS;
	     kind++)
		rt_refusal_count[kind] = 0;

	/* Draws byte strings until enough instructions have been decoded. */
	while (rt_decoded < ROUNDTRIP_CASES && rt_drawn < BYTES_CASES) {
		for (index = 0;
		     index < sizeof(bytes);
		     index++)
			bytes[index] = (unsigned char)(rt_next() >> 11);
		rt_drawn++;

		/* Only the instructions the decoder reads are of interest. */
		status = m68kdec_decode(bytes, sizeof(bytes), text, sizeof(text), &length);
		if (status != 0)
			continue;
		check_decoded_bytes(bytes, text, length);
	}

	/* Prints what was seen, by kind. */
	printf("test_roundtrip_bytes: %lu strings drawn, %lu instructions decoded, %lu with the encoder's bytes, %lu with other bytes (%lu of them spelled (N,%%an) by the decoder and N(%%an) by the encoder), %lu mismatches, %lu refused without a reason\n",
		rt_drawn, rt_decoded, rt_same_bytes, rt_other_bytes, rt_respelled, rt_mismatches, rt_refused);
	CHECK(rt_decoded >= ROUNDTRIP_CASES);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * One instruction the encoder and the decoder must agree on, with the bytes worked out by hand.
 */
struct rt_vector {
	const char *text;		/* the canonical text, written by the encoder and by the decoder */
	const char *bytes;		/* the bytes as hex, separated by spaces */
	const char *derivation;		/* how the bytes follow from the manual */
};

/*
 * The floating-point instructions whose text the two sides could write differently: the offset of fmovecr, the
 * immediates of the single and double formats, and the no-operation.
 *
 * Values referenced: [M68KPRM] FMOVECR (F200 | 0, then 010 111 ddd and the 7-bit offset), FMOVE (010 fmt ddd 0000000,
 * fmt 001 single and 101 double), FADD (000 sss ddd 0100010), FNOP (F280 0000), Section 3 Table 3-22 (the
 * immediate follows the command word).
 */
static const struct rt_vector rt_vectors[] = {
	{ "fmovecr.x\t#0, %fp0", "F2 00 5C 00", "010 111 000 0000000" },
	{ "fmovecr.x\t#11, %fp3", "F2 00 5D 8B", "010 111 011 0001011: destination fp3 is 011 in bits 9-7, offset 11" },
	{ "fmovecr.x\t#63, %fp7", "F2 00 5F BF", "010 111 111 0111111: the last offset the table names" },
	{ "fmovecr.x\t#127, %fp1", "F2 00 5C FF", "010 111 001 1111111: the offset is decimal in the text and 7 bits in the word" },
	{ "fnop", "F2 80 00 00", "the branch word F280 with a zero condition and a zero displacement word" },
	{ "fmove.s\t#0x3f800000, %fp0", "F2 3C 44 00 3F 80 00 00", "F200 | 111 100, command 010 001 000 0000000, then the single 1.0" },
	{ "fmove.d\t#0x3ff0000000000000, %fp1", "F2 3C 54 80 3F F0 00 00 00 00 00 00", "command 010 101 001 0000000, then the double 1.0" },
	{ "fadd.x\t%fp1, %fp0", "F2 00 04 22", "command 000 001 000 0100010: source fp1, destination fp0" },
	{ "cas.b\t%d2, %d3, (%a0)", "0A D0 00 C2", "0000 1 01 0 11 010 000; register word Du=3 (3 << 6 = 00C0) | Dc=2" },
	{ "cas.w\t%d1, %d6, 8(%a1)", "0C E9 01 81 00 08", "0000 1 10 0 11 101 001; Du=6 (6 << 6 = 0180) | Dc=1; displacement word 0008" },
	{ "cas.l\t%d7, %d0, (0,%a2,%d3.l*4)", "0E F2 00 07 3C 00", "0000 1 11 0 11 110 010; Du=0 | Dc=7; index word D/A 0, register 011, long, scale 10, displacement 0 is 3C00" },
	{ "cas.l\t%d4, %d5, (%a0)", "0E D0 01 44", "0000 1 11 0 11 010 000; Du=5 (0140) | Dc=4" },
	{ "cas.w\t%d0, %d0, 4096:w", "0C F8 00 00 10 00", "0000 1 10 0 11 111 000: absolute short; Du=0 | Dc=0; the address word 1000" },
	{ "cas.l\t%d3, %d2, 65536", "0E F9 00 83 00 01 00 00", "0000 1 11 0 11 111 001: absolute long; Du=2 (0080) | Dc=3; the address 00010000" },
	{ "cas.b\t%d5, %d7, -(%sp)", "0A E7 01 C5", "0000 1 01 0 11 100 111: pre-decrement of a7; Du=7 (01C0) | Dc=5" },
	{ "cas.b\t%d6, %d1, (%a3)+", "0A DB 00 46", "0000 1 01 0 11 011 011: post-increment of a3; Du=1 (0040) | Dc=6" }
};

/*
 * Parses hex bytes separated by spaces into out and returns the count.
 */
static unsigned
parse_hex(
	const char *text,
	unsigned char *out)
{
	unsigned count;
	unsigned value;
	unsigned digits;

	/* Reads digit pairs, a space ending a byte. */
	count = 0;
	value = 0;
	digits = 0;
	for (;
	     *text != '\0';
	     text++) {
		if (*text == ' ') {
			continue;
		}
		if (*text >= '0' && *text <= '9')
			value = value * 16U + (unsigned)(*text - '0');
		else
			value = value * 16U + (unsigned)(*text - 'A' + 10);
		digits++;
		if (digits == 2) {
			out[count] = (unsigned char)value;
			count++;
			value = 0;
			digits = 0;
		}
	}
	return count;
}

/*
 * Checks the vectors in both directions: the bytes decode to the text, and the text assembles to the bytes.
 *
 * The no-operation also has a second text with the same bytes, a branch of the condition "never" to the next
 * instruction, which the decoder reads as the no-operation.
 */
static void
test_roundtrip_vectors(void)
{
	unsigned char expected[BYTES_SIZE];
	unsigned char bytes[BYTES_SIZE];
	char text[TEXT_SIZE];
	unsigned expected_length;
	unsigned length;
	unsigned inst_length;
	size_t index;
	int status;

	/* Takes each vector in turn. */
	make_roundtrip_ops();
	for (index = 0;
	     index < sizeof(rt_vectors) / sizeof(rt_vectors[0]);
	     index++) {
		expected_length = parse_hex(rt_vectors[index].bytes, expected);

		/* The decoder reads the bytes as the text. */
		inst_length = 0;
		status = m68kdec_decode(expected, expected_length, text, sizeof(text), &inst_length);
		CHECK_I64(status, 0);
		CHECK_STR(text, rt_vectors[index].text);
		CHECK_U64(inst_length, expected_length);

		/* The encoder writes the bytes from the text. */
		length = 0;
		status = assemble_one(rt_vectors[index].text, bytes, sizeof(bytes), &length);
		CHECK_I64(status, 0);
		CHECK_U64(length, expected_length);
		CHECK_MEM(bytes, expected, expected_length);
	}

	/* The branch of the condition never to the next instruction is the no-operation's bytes. */
	length = 0;
	status = assemble_one("fbf.w\t.+2", bytes, sizeof(bytes), &length);
	CHECK_I64(status, 0);
	CHECK_U64(length, 4);
	CHECK_MEM(bytes, "\xF2\x80\x00\x00", 4);

	/* A byte immediate is the low byte of a word whose high byte is zero: the encoder writes 00FF for -1. */
	length = 0;
	status = assemble_one("move.b\t#-1, %d1", bytes, sizeof(bytes), &length);
	CHECK_I64(status, 0);
	CHECK_U64(length, 4);
	CHECK_MEM(bytes, "\x12\x3C\x00\xFF", 4);

	/* The decoder reads that word, and refuses the sign-extended word (FFFF) some assemblers write. */
	inst_length = 0;
	status = m68kdec_decode(bytes, 4, text, sizeof(text), &inst_length);
	CHECK_I64(status, 0);
	CHECK_STR(text, "move.b\t#-1, %d1");
	status = m68kdec_decode((const unsigned char *)"\x12\x3C\xFF\xFF", 4, text, sizeof(text), &inst_length);
	CHECK_I64(status, -1);
}

/*
 * Decodes the bytes of one instruction the tests built, and sends it through the encoder when the decoder reads it.
 */
static void
feed_decoder(
	const unsigned char *bytes,
	unsigned length)
{
	char text[TEXT_SIZE];
	unsigned inst_length;
	int status;

	/* Only an instruction the decoder reads is checked. */
	status = m68kdec_decode(bytes, length, text, sizeof(text), &inst_length);
	if (status != 0)
		return;
	check_decoded_bytes(bytes, text, inst_length);
}

/*
 * Checks every shape of the full extension word, which the encoder writes only when the brief one will not do.
 *
 * The decoder reads the full format of the 68020 with a base register or the PC, with the index register
 * suppressed or not, and with a null, 16-bit or 32-bit base displacement.  The encoder writes one encoding of
 * each value (the brief word when the displacement fits it, a 16-bit or 32-bit base displacement otherwise, and
 * the 16-bit displacement mode when there is no index register), so most of these come back as other bytes with
 * the same text.
 *
 * Values referenced: [M68KPRM] Section 2 Figure 2-8 and Table 2-1 (the full extension word: D/A, register, W/L,
 * scale, bit 8 set, BS, IS, BD size 01 null, 10 word, 11 long, I/IS 000 for no memory indirection).
 */
static void
test_roundtrip_full_words(void)
{
	static const unsigned first_words[5] = { 0x2000U, 0x41C0U, 0x4840U, 0x4A40U, 0x4EC0U };
	unsigned char bytes[16];
	unsigned long case_index;
	unsigned long before_decoded;
	unsigned long before_other;
	unsigned long before_respelled;
	unsigned first;
	unsigned extension;
	unsigned mode;
	unsigned suppressed;
	unsigned size_code;
	unsigned length;
	int64_t value;

	/* Draws the shapes with a generator of a fixed seed. */
	rt_state = 0x1B873593UL;
	rt_mismatches = 0;
	rt_refused = 0;
	before_decoded = rt_decoded;
	before_other = rt_other_bytes;
	before_respelled = rt_respelled;
	for (case_index = 0;
	     case_index < 60000UL;
	     case_index++) {
		/* The instruction, and the base register or the PC. */
		first = first_words[rt_below(5)];
		if (rt_below(4) == 0)
			mode = 0x3BU;
		else
			mode = 0x30U | rt_below(8);

		/* The index register is suppressed in one case of three, then all of its fields are zero. */
		suppressed = 0;
		if (rt_below(3) == 0)
			suppressed = 1;
		size_code = 1U + rt_below(3);
		extension = 0x0100U | (size_code << 4);
		if (suppressed != 0) {
			extension |= 0x0040U;
		} else {
			extension |= rt_below(16) << 12;
			extension |= rt_below(2) << 11;
			extension |= rt_below(4) << 9;
		}

		/* The bytes: the operation word, the extension word and the base displacement, big endian. */
		bytes[0] = (unsigned char)((first | mode) >> 8);
		bytes[1] = (unsigned char)((first | mode) & 0xFFU);
		bytes[2] = (unsigned char)(extension >> 8);
		bytes[3] = (unsigned char)(extension & 0xFFU);
		length = 4;
		if (size_code == 2) {
			value = rt_range(-32768, 32767);
			bytes[4] = (unsigned char)(((uint64_t)value >> 8) & 0xFFU);
			bytes[5] = (unsigned char)((uint64_t)value & 0xFFU);
			length = 6;
		} else if (size_code == 3) {
			value = rt_range(-2147483647 - 1, 2147483647);
			bytes[4] = (unsigned char)(((uint64_t)value >> 24) & 0xFFU);
			bytes[5] = (unsigned char)(((uint64_t)value >> 16) & 0xFFU);
			bytes[6] = (unsigned char)(((uint64_t)value >> 8) & 0xFFU);
			bytes[7] = (unsigned char)((uint64_t)value & 0xFFU);
			length = 8;
		}

		/* The decoder reads it, and the encoder takes its text. */
		feed_decoder(bytes, length);
	}

	/* The shapes must have been read, and many of them written another way. */
	printf("test_roundtrip_full_words: %lu instructions decoded, %lu with other bytes, %lu spelled differently\n",
		rt_decoded - before_decoded, rt_other_bytes - before_other, rt_respelled - before_respelled);
	CHECK(rt_decoded - before_decoded > 50000UL);
	CHECK(rt_other_bytes - before_other > 10000UL);
	CHECK(rt_respelled - before_respelled > 1000UL);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Checks every first word and register word of the compare and swap with each memory alterable address.
 *
 * The random test draws these from the generator; this one takes all of them: the three sizes, every mode and
 * register of the effective address field (the decoder reads the memory alterable ones and refuses the others),
 * and every pair of the compare and update registers.  What the decoder reads must assemble to the same bytes.
 * The words after the register word are fixed: 1000 then zeros, which is a short address, a brief index word, a
 * displacement, or the high half of a long address, whichever the mode wants.
 *
 * Values referenced: [M68KPRM] CAS (0000 1 ss 0 11 mode register, ss 01 byte, 10 word, 11 long; the register word
 * 0000 000 Du 000 Dc), Section 2 Table 2-4.
 */
static void
test_roundtrip_cas_words(void)
{
	unsigned char bytes[12];
	unsigned long before;
	unsigned size_code;
	unsigned field;
	unsigned registers;
	unsigned first;
	unsigned extension;

	/* Every size, effective address field and register word. */
	rt_mismatches = 0;
	rt_refused = 0;
	before = rt_decoded;
	for (size_code = 1;
	     size_code < 4;
	     size_code++) {
		for (field = 0;
		     field < 64;
		     field++) {
			for (registers = 0;
			     registers < 64;
			     registers++) {
				first = 0x08C0U | (size_code << 9) | field;
				extension = ((registers >> 3) << 6) | (registers & 7U);
				bytes[0] = (unsigned char)(first >> 8);
				bytes[1] = (unsigned char)(first & 0xFFU);
				bytes[2] = (unsigned char)(extension >> 8);
				bytes[3] = (unsigned char)(extension & 0xFFU);
				memset(&bytes[4], 0, sizeof(bytes) - 4);
				bytes[4] = 0x10;
				feed_decoder(bytes, sizeof(bytes));
			}
		}
	}

	/* The memory alterable fields are 42 (the modes 2 to 6 of 8 registers each, and the two absolute ones): 3 sizes x 64 register pairs x 42. */
	printf("test_roundtrip_cas_words: %lu compare and swap instructions decoded\n", rt_decoded - before);
	CHECK_U64(rt_decoded - before, 3UL * 64UL * 42UL);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Checks that the double compare and swap is outside the subset on both sides.
 *
 * The assembler has no cas2, and the decoder reads its operation word (the effective address field 111 100, an
 * immediate) as no instruction, with or without the two register words that follow.  The register words here
 * (Rn1 = d0 with Du1 = 1 and Dc1 = 0, then Du2 = 1 and Dc2 = 1) have the same fixed bits as those of cas, so that
 * only the effective address field keeps the decoder from reading them as a cas with an immediate.
 *
 * Values referenced: [M68KPRM] CAS2 (0000 1 ss 0 11 111 100, ss 10 word and 11 long, then two register words
 * Rn1 Du1 Dc1 and Rn2 Du2 Dc2).
 */
static void
test_roundtrip_cas2(void)
{
	static const char *const texts[3] = {
		"cas2.w\t%d0:%d1, %d2:%d3, (%a0):(%a1)", "cas2.l\t%d0:%d1, %d2:%d3, (%d4):(%d5)", "cas2\t%d0:%d1, %d2:%d3, (%a0):(%a1)"
	};
	static const unsigned char word_bytes[6] = { 0x0C, 0xFC, 0x00, 0x40, 0x00, 0x41 };
	static const unsigned char long_bytes[6] = { 0x0E, 0xFC, 0x00, 0x40, 0x00, 0x41 };
	unsigned char bytes[BYTES_SIZE];
	char text[TEXT_SIZE];
	unsigned length;
	unsigned count;
	unsigned index;
	int status;

	/* The assembler refuses each spelling. */
	make_roundtrip_ops();
	for (index = 0;
	     index < 3;
	     index++) {
		length = 0;
		status = assemble_one(texts[index], bytes, sizeof(bytes), &length);
		CHECK_I64(status, -1);
	}

	/* The decoder refuses the words, whole or cut short. */
	count = 0;
	status = m68kdec_decode(word_bytes, sizeof(word_bytes), text, sizeof(text), &count);
	CHECK_I64(status, -1);
	status = m68kdec_decode(long_bytes, sizeof(long_bytes), text, sizeof(text), &count);
	CHECK_I64(status, -1);
	status = m68kdec_decode(word_bytes, 2, text, sizeof(text), &count);
	CHECK_I64(status, -1);
	status = m68kdec_decode(long_bytes, 2, text, sizeof(text), &count);
	CHECK_I64(status, -1);
}

/*
 * Checks the immediates of the extended precision format, which the decoder reads and the encoder refuses.
 *
 * An extended value takes 96 bits, and the assembler's expressions hold 64, so the encoder has no way to write
 * one; the decoder writes it as 24 hex digits of bits.
 *
 * Values referenced: [M68KPRM] FMOVE and FADD (the command word 010 fmt ddd opmode, fmt 010 extended) and
 * Section 3 (the immediate follows the command word, 12 bytes for an extended value).
 */
static void
test_roundtrip_extended_immediates(void)
{
	unsigned char bytes[20];
	unsigned long before;
	unsigned operation;
	unsigned destination;
	unsigned command;
	unsigned index;

	/* Every operation code and destination, with random bits for the value. */
	rt_state = 0x27D4EB2FUL;
	rt_mismatches = 0;
	rt_refused = 0;
	before = rt_refusal_count[3];
	for (operation = 0;
	     operation < 128;
	     operation++) {
		for (destination = 0;
		     destination < 8;
		     destination++) {
			command = 0x4800U | (destination << 7) | operation;
			bytes[0] = 0xF2;
			bytes[1] = 0x3C;
			bytes[2] = (unsigned char)(command >> 8);
			bytes[3] = (unsigned char)(command & 0xFFU);
			for (index = 4;
			     index < 16;
			     index++)
				bytes[index] = (unsigned char)(rt_next() >> 11);
			feed_decoder(bytes, 16);
		}
	}

	/* Many of the operation codes are instructions, and the encoder refuses all of them for the same reason. */
	printf("test_roundtrip_extended_immediates: %lu extended immediates decoded and refused by the encoder\n", rt_refusal_count[3] - before);
	CHECK(rt_refusal_count[3] - before > 300UL);
	CHECK_U64(rt_mismatches, 0);
	CHECK_U64(rt_refused, 0);
}

/*
 * Prints how many instructions the decoder read that the encoder refused, by reason, over all the tests.
 */
static void
print_refusals(void)
{
	unsigned kind;

	/* One line for each reason, so that a reason that was never met is seen. */
	for (kind = 0;
	     kind < REFUSAL_KINDS;
	     kind++)
		printf("test_m68k_roundtrip: %lu decoded instructions refused by the encoder, which has no form for the %s\n",
			rt_refusal_count[kind], rt_refusal_name[kind]);
}
