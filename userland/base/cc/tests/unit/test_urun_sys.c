/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The m68k test runtime's start, system calls and thread pointer entry (tests/urun/sys-m68k.s) assembled and read back with the
 * independent decoder.
 *
 * The file is assembled as it stands (it is written for our assembler without the preprocessor), written as an ELF
 * object and read back.  The code section is decoded one instruction at a time by the decoder written from the
 * programmer's reference manual (tests/m68kdec.c) and compared with the instruction list worked out by hand from the
 * source; the branch target is checked against the offset the decoder found.  The system call numbers and the
 * register convention are the Linux m68k ones, and this test is where they are held against their source:
 *
 * Values referenced: Linux man-pages 6.20 syscall(2) (m68k: the instruction trap #0, the number in d0, the return
 * value in d0, the arguments in d1 d2 d3 d4 d5 a0) and arch/m68k/kernel/syscalls/syscall.tbl of the Linux kernel
 * (exit 1, write 4, exit_group 247).
 *
 * The sizes follow from the instruction set: a register or (An) move is 2 bytes, a move with a displacement is 4,
 * a lea with a displacement or an index is 4, jsr to an absolute long address is 6, bra.s, moveq, trap, rts and
 * illegal are 2, movem with a mask is 4, and move.l with a 32-bit immediate is 6.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/m68kdec.h"

/* The Linux m68k system call numbers the runtime uses (syscall.tbl), and the register of the number. */
#define LINUX_M68K_SYS_WRITE 4
#define LINUX_M68K_SYS_EXIT_GROUP 247

/* The relocation of a 32-bit absolute address (R_68K_32). */
#define R_68K_32 1U

/* The most instructions of the section the test lists. */
#define ROW_MAX 64

/* The longest text the test keeps of one instruction. */
#define TEXT_MAX 128

/*
 * One instruction of a listed function, as the source says it.
 *
 * A branch row names the mnemonic only, and says which row the branch goes to.  A row with a relocation symbol is an
 * instruction whose 32-bit field is left for the linker; the relocation is two bytes after the start of the
 * instruction.  A row whose text holds %d is filled with the number given in number.
 */
struct sys_row {
	const char *text;
	int branch_row;
	const char *reloc_symbol;
	int number;
};

/* One function of the section: its name, its size in bytes worked out by hand, and its instructions. */
struct sys_function {
	const char *name;
	unsigned size;
	const struct sys_row *rows;
	size_t row_count;
};

/*
 * The process entry: argc, argv and envp are read off the stack into d2, a3 and a4 (a2 holds the stack pointer),
 * pushed as the three arguments of main, main is called, the arguments are popped, and the result is pushed as the
 * argument of __urun_exit.  The branch goes back to its own row.  Sizes: 2 2 4 4 2 2 2 6 4 2 6 2 is 38.
 */
static const struct sys_row rows_start[] = {
	{ "movea.l\t%sp, %a2", -1, NULL, 0 },
	{ "move.l\t(%a2), %d2", -1, NULL, 0 },
	{ "lea\t4(%a2), %a3", -1, NULL, 0 },
	{ "lea\t(4,%a3,%d2.l*4), %a4", -1, NULL, 0 },
	{ "move.l\t%a4, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%a3, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%d2, -(%sp)", -1, NULL, 0 },
	{ "jsr\t0", -1, "main", 0 },
	{ "lea\t12(%sp), %sp", -1, NULL, 0 },
	{ "move.l\t%d0, -(%sp)", -1, NULL, 0 },
	{ "jsr\t0", -1, "__urun_exit", 0 },
	{ "bra.s", 11, NULL, 0 }
};

/*
 * write: d2 and d3 are saved (the callee keeps them), the three C arguments (descriptor, buffer, count) are at 12, 16
 * and 20 from the stack pointer (4 for the return address and 8 for the two saved registers) and go to d1, d2 and d3,
 * the number goes to d0, the trap is made and the registers are restored.  Sizes: 4 4 4 4 2 2 4 2 is 26.
 */
static const struct sys_row rows_write[] = {
	{ "movem.l\t%d2-%d3, -(%sp)", -1, NULL, 0 },
	{ "move.l\t12(%sp), %d1", -1, NULL, 0 },
	{ "move.l\t16(%sp), %d2", -1, NULL, 0 },
	{ "move.l\t20(%sp), %d3", -1, NULL, 0 },
	{ "moveq\t#%d, %d0", -1, NULL, LINUX_M68K_SYS_WRITE },
	{ "trap\t#0", -1, NULL, 0 },
	{ "movem.l\t(%sp)+, %d2-%d3", -1, NULL, 0 },
	{ "rts", -1, NULL, 0 }
};

/*
 * exit_group: the status (the argument at 4 from the stack pointer) goes to d1, the number goes to d0 (247 does not
 * fit moveq's 8-bit signed field, which stops at 127, so a 32-bit immediate is used), the trap is made, and illegal
 * stops a return.  Sizes: 4 6 2 2 is 14.
 */
static const struct sys_row rows_exit[] = {
	{ "move.l\t4(%sp), %d1", -1, NULL, 0 },
	{ "move.l\t#%d, %d0", -1, NULL, LINUX_M68K_SYS_EXIT_GROUP },
	{ "trap\t#0", -1, NULL, 0 },
	{ "illegal", -1, NULL, 0 }
};

/*
 * __m68k_read_tp: the start of the program's headers is pushed as the argument of __urun_tls_pointer (a long immediate
 * that the linker fills), the C function is called, the argument is popped (addq takes the 4 as an immediate of 1 to 8),
 * and the result, which a C function returns in d0, is copied to a0 so that both registers hold the thread pointer.
 * Sizes: 6 6 2 2 2 is 18.
 */
static const struct sys_row rows_read_tp[] = {
	{ "move.l\t#0, -(%sp)", -1, "__ehdr_start", 0 },
	{ "jsr\t0", -1, "__urun_tls_pointer", 0 },
	{ "addq.l\t#4, %sp", -1, NULL, 0 },
	{ "movea.l\t%d0, %a0", -1, NULL, 0 },
	{ "rts", -1, NULL, 0 }
};

/* The functions of the file, in the order the source defines them; none is padded: each starts at an even offset. */
static const struct sys_function functions_sys[] = {
	{ "_start", 38, rows_start, ZC_COUNTOF(rows_start) },
	{ "__urun_write", 26, rows_write, ZC_COUNTOF(rows_write) },
	{ "__urun_exit", 14, rows_exit, ZC_COUNTOF(rows_exit) },
	{ "__m68k_read_tp", 18, rows_read_tp, ZC_COUNTOF(rows_read_tp) }
};

/* The symbols the file uses and does not define. */
static const char *const undefined_sys[] = { "main", "__ehdr_start", "__urun_tls_pointer" };

static int assemble_sys(struct zc_obj *obj);
static void check_symbols(const struct zc_obj *obj, const size_t *function_start);
static void check_relocations(const struct zc_obj *obj, const size_t *row_start);
static void expand_text(char *out, size_t size, const struct sys_row *row);

/*
 * Assembles the runtime's start file for m68k and reads the object back into obj.
 *
 * Returns 0, or -1 after a diagnostic.  The assembler must have said nothing: no error and no warning.
 */
static int
assemble_sys(
	struct zc_obj *obj)
{
	struct zc_diag diag;
	struct zc_buf source;
	struct zc_buf image;
	struct zc_obj built;
	char *directory;
	char *path;
	int status;
	int error;

	/* Reads the source file, which sits in the urun directory beside the tests' directory. */
	directory = zc_path_dirname(__FILE__);
	path = zc_path_join(directory, "../urun/sys-m68k.s");
	free(directory);
	zc_buf_init(&source);
	error = zc_file_read(path, &source);
	CHECK_I64(error, 0);
	free(path);
	if (error != 0) {
		zc_buf_free(&source);
		return -1;
	}

	/* Assembles the text for m68k. */
	zc_diag_init(&diag, "test_urun_sys", stderr);
	zc_obj_init(&built, &zc_target_m68k);
	status = as_assemble("sys-m68k.s", (const char *)source.data, source.length, &zc_target_m68k, &built, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&source);

	/* Writes the ELF image of the object. */
	zc_buf_init(&image);
	if (status == 0) {
		status = zc_elf_write_rel(&built, &image, &diag);
		CHECK_I64(status, 0);
	}
	zc_obj_free(&built);
	if (status != 0) {
		zc_buf_free(&image);
		return -1;
	}

	/* The assembler must have said nothing: no error and no warning. */
	CHECK_U64(diag.error_count, 0);
	CHECK_U64(diag.warning_count, 0);

	/* Reads the image back as an object. */
	zc_obj_init(obj, NULL);
	status = zc_elf_read(image.data, image.length, "sys-m68k.o", &zc_target_m68k, obj, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in obj. */
	return 0;
}

/* Writes the text a row expects into out: the row's text, with the number put in place of %d. */
static void
expand_text(
	char *out,
	size_t size,
	const struct sys_row *row)
{
	size_t length;

	/* A row with a number has one %d in the text; a % in a register name is doubled by the caller's text. */
	if (strstr(row->text, "#%d") != NULL) {
		snprintf(out, size, "%.*s%d%s", (int)(strstr(row->text, "#%d") - row->text) + 1, row->text, row->number, strstr(row->text, "#%d") + 3);
		return;
	}

	/* Any other row is its text as it is. */
	length = strlen(row->text);
	CHECK(length < size);
	memcpy(out, row->text, length + 1);
}

/* Checks the global function symbols and the undefined ones. */
static void
check_symbols(
	const struct zc_obj *obj,
	const size_t *function_start)
{
	const struct zc_obj_symbol *symbol;
	size_t function_index;
	size_t index;
	uint32_t symbol_index;

	/* Each function is a global function symbol at its first row, with the size worked out by hand. */
	for (function_index = 0; function_index < ZC_COUNTOF(functions_sys); function_index++) {
		symbol_index = zc_obj_find_symbol(obj, functions_sys[function_index].name);
		CHECK(symbol_index != ZC_OBJ_NONE);
		if (symbol_index == ZC_OBJ_NONE)
			continue;
		symbol = zc_obj_symbol_at(obj, symbol_index);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->type, ZC_STT_FUNC);
		CHECK_U64(symbol->value, function_start[function_index]);
		CHECK_U64(symbol->size, functions_sys[function_index].size);
	}

	/* Each symbol the code uses and does not define is a global undefined one. */
	for (index = 0; index < ZC_COUNTOF(undefined_sys); index++) {
		symbol_index = zc_obj_find_symbol(obj, undefined_sys[index]);
		CHECK(symbol_index != ZC_OBJ_NONE);
		if (symbol_index == ZC_OBJ_NONE)
			continue;
		symbol = zc_obj_symbol_at(obj, symbol_index);
		CHECK_U64(symbol->binding, ZC_STB_GLOBAL);
		CHECK_U64(symbol->section, ZC_OBJ_UNDEF);
	}
}

/*
 * Checks the relocations: one R_68K_32 with addend 0 per jsr and per long immediate that names a symbol, at the field
 * two bytes into the instruction, naming the symbol the source calls or pushes; nothing else is relocated.  row_start
 * holds the offset of each row of the section.
 */
static void
check_relocations(
	const struct zc_obj *obj,
	const size_t *row_start)
{
	const struct zc_obj_section *code;
	const struct zc_obj_reloc *reloc;
	const struct zc_obj_symbol *symbol;
	const struct sys_function *function;
	const struct sys_row *row;
	uint32_t code_index;
	size_t function_index;
	size_t row_index;
	size_t global_row;
	size_t wanted;
	size_t found;
	size_t index;

	/* Counts the rows that name a relocation. */
	wanted = 0;
	for (function_index = 0; function_index < ZC_COUNTOF(functions_sys); function_index++) {
		function = &functions_sys[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			if (function->rows[row_index].reloc_symbol != NULL)
				wanted++;
		}
	}
	CHECK_U64(wanted, 4);

	/* The relocations are the section's and are exactly as many as the rows say. */
	code_index = zc_obj_find_section(obj, ".text");
	CHECK(code_index != ZC_OBJ_NONE);
	if (code_index == ZC_OBJ_NONE)
		return;
	code = zc_obj_section_at(obj, code_index);
	CHECK_U64(code->relocs.count, wanted);

	/* Each row with a relocation has one at its field, of the right type, addend and symbol. */
	global_row = 0;
	for (function_index = 0; function_index < ZC_COUNTOF(functions_sys); function_index++) {
		function = &functions_sys[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->reloc_symbol != NULL) {
				found = 0;
				for (index = 0; index < code->relocs.count; index++) {
					reloc = (const struct zc_obj_reloc *)zc_vec_at(&code->relocs, index);
					if (reloc->offset != row_start[global_row] + 2)
						continue;
					found++;
					CHECK_U64(reloc->type, R_68K_32);
					CHECK_I64(reloc->addend, 0);
					symbol = zc_obj_symbol_at(obj, reloc->symbol);
					CHECK_STR(symbol->name, row->reloc_symbol);
				}
				CHECK_U64(found, 1);
			}
			global_row++;
		}
	}
}

/*
 * Checks the whole file: every row against the decoder, the branch, the sizes, the symbols, the relocations, and the
 * system call numbers against Linux's.
 */
static void
check_sys_file(void)
{
	const struct sys_function *function;
	const struct sys_row *row;
	const struct zc_obj_section *code;
	struct zc_obj obj;
	uint32_t code_index;
	size_t row_start[ROW_MAX];
	size_t function_start[ROW_MAX];
	size_t offset;
	size_t function_index;
	size_t row_index;
	size_t global_row;
	size_t target_row;
	size_t trap_count;
	unsigned inst_length;
	char actual[TEXT_MAX];
	char expected[TEXT_MAX];
	char mnemonic[TEXT_MAX];
	long displacement;
	int status;
	int count;

	/* Assembles the file and reads the object back. */
	status = assemble_sys(&obj);
	if (status != 0)
		return;

	/* The code is in an allocated, executable section. */
	code_index = zc_obj_find_section(&obj, ".text");
	CHECK(code_index != ZC_OBJ_NONE);
	if (code_index == ZC_OBJ_NONE)
		return;
	code = zc_obj_section_at(&obj, code_index);
	CHECK_U64(code->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);

	/* Decodes the listed rows one after another, function by function, and compares each with its source text. */
	offset = 0;
	global_row = 0;
	trap_count = 0;
	for (function_index = 0; function_index < ZC_COUNTOF(functions_sys); function_index++) {
		function = &functions_sys[function_index];
		function_start[function_index] = offset;
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			CHECK(global_row < ROW_MAX);
			if (global_row >= ROW_MAX)
				return;
			row_start[global_row] = offset;

			/* Decodes the instruction at this offset; an instruction past the end of the section is a failure. */
			status = -1;
			inst_length = 0;
			if (offset < code->data.length)
				status = m68kdec_decode(code->data.data + offset, code->data.length - offset, actual, sizeof(actual), &inst_length);
			CHECK_I64(status, 0);
			if (status != 0)
				return;

			/* A branch row names the mnemonic only (the target is checked below); any other row is the whole text. */
			if (row->branch_row >= 0) {
				count = sscanf(actual, "%127[^\t]\t.%ld", mnemonic, &displacement);
				CHECK_I64(count, 2);
				CHECK_STR(mnemonic, row->text);
			} else {
				expand_text(expected, sizeof(expected), row);
				CHECK_STR(actual, expected);
			}
			if (strcmp(actual, "trap\t#0") == 0)
				trap_count++;

			offset += inst_length;
			global_row++;
		}

		/* The function is as long as worked out from the instruction set. */
		CHECK_U64(offset - function_start[function_index], function->size);
	}

	/* The rows cover the whole section, nothing is left over. */
	CHECK_U64(offset, code->data.length);

	/* There are two system calls: write and exit_group. */
	CHECK_U64(trap_count, 2);

	/* A branch goes to the start of its target row: the decoder's target is counted from the start of the branch. */
	global_row = 0;
	for (function_index = 0; function_index < ZC_COUNTOF(functions_sys); function_index++) {
		function = &functions_sys[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->branch_row >= 0) {
				target_row = (global_row - row_index) + (size_t)row->branch_row;
				status = m68kdec_decode(code->data.data + row_start[global_row], code->data.length - row_start[global_row], actual, sizeof(actual), &inst_length);
				CHECK_I64(status, 0);
				count = sscanf(actual, "%127[^\t]\t.%ld", mnemonic, &displacement);
				CHECK_I64(count, 2);
				CHECK_I64((long)row_start[global_row] + displacement, (long)row_start[target_row]);
			}
			global_row++;
		}
	}

	/* The symbols and the relocations. */
	check_symbols(&obj, function_start);
	check_relocations(&obj, row_start);
	zc_obj_free(&obj);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the one check of the file. */
	check_sys_file();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_urun_sys");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
