/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree's PowerPC .S files through the preprocessor and the assembler, checked with the independent decoder.
 *
 * Each of the eight files (the program start files, the system call file and the runtime linker's entry, for the
 * 32-bit and the 64-bit target) is preprocessed as the tree's build does it (-I include, the HAL and ABI macros of
 * the target, in the assembler mode), assembled, written as an ELF object and read back.  The code section is
 * then decoded one word at a time by the decoder written from the programming environments manuals
 * (tests/ppcdec.c) and compared with the instruction list copied by hand from the source; branch targets are
 * checked against the word offsets the decoder found, not against the assembler's own labels.  The symbol table
 * and the relocations are read by the independent ELF dump (tests/elfdump.c).  The encodings are not known to
 * the test: only the decoder's reading of the words.
 *
 * The relocations of a PowerPC object have explicit addends.  A call to a symbol leaves the whole word zero and a
 * REL24 relocation against the symbol; the halves of the distance from a label to the TOC (64-bit) or to the
 * global offset table (32-bit) are REL16_HA and REL16_LO relocations whose addend is the distance from the label
 * to the field: the field of the second word after the label is 6 bytes after it, the field of the one after
 * that, 10.
 *
 * The rest of the tests exercise the assembler's PowerPC hooks directly: .abiversion, .localentry (the local
 * entry point in the high bits of st_other, read from the symbol table's bytes), the relocations of the
 * data directives and of the half modifiers on a difference of labels, and the padding of a code section.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_elf.h"
#include "lib/zc_obj.h"
#include "lib/zc_target.h"
#include "as/as.h"
#include "tests/unit/as_toy.h"
#include "cpp/pp.h"
#include "tests/ppcdec.h"

/*
 * The tool's source is compiled into this program with its main renamed, so
 * that the test can run it on the object it wrote without a program path.
 */
#define main elfdump_main
#include "tests/elfdump.c"
#undef main

/* The longest path the tests build. */
#define PATH_MAX_TEST 1024

/* The most instructions of one section the tests list. */
#define ROW_MAX 192

/* The longest text the tests keep of one instruction. */
#define TEXT_MAX 128

/* The size of a PowerPC instruction in bytes. */
#define WORD_SIZE 4

/* The word the assembler pads a code section with: tw 31,0,0, big endian. */
#define TRAP_WORD_0 0x7f
#define TRAP_WORD_1 0xe0
#define TRAP_WORD_2 0x00
#define TRAP_WORD_3 0x08

/*
 * One instruction of a listed function, as the source says it.
 *
 * A branch row names the text up to the target and says which row the branch goes to: its displacement is
 * checked against the offsets of the rows.  A row with a relocation symbol is an instruction whose field is left
 * for the linker; the relocation sits reloc_field bytes after the start of the instruction (2 for the half word
 * of an addis or addi, 0 for a branch) and carries reloc_addend.
 */
struct tree_row {
	const char *text;		/* the decoder's text of the instruction, or the text of a branch up to its target */
	int branch_row;			/* row the branch goes to (of the same function), or -1 */
	const char *reloc_symbol;	/* the symbol the relocation on this instruction names, or NULL */
	const char *reloc_type;		/* the relocation's name and number as the ELF dump prints them */
	unsigned reloc_field;		/* bytes from the start of the instruction to the relocated field */
	long reloc_addend;		/* the addend of the relocation */
};

/*
 * One function of the code section: its name, its visibility, and its instructions.
 *
 * The function starts at its first instruction and ends after its last one; the next function follows at once.
 */
struct tree_function {
	const char *name;
	unsigned visibility;
	const struct tree_row *rows;
	size_t row_count;
};

/*
 * What an object is expected to hold: the target and the macros the file is preprocessed with, the file it
 * comes from, the header line the dump must show, the alignment of the code section, its functions in the order
 * the source defines them, and the symbols it uses and does not define.
 */
struct tree_file {
	const struct zc_target *target;
	const char *const *defines;
	size_t define_count;
	int mode64;
	const char *path;
	const char *header;
	unsigned align;
	const struct tree_function *functions;
	size_t function_count;
	const char *const *undefined;
	size_t undefined_count;
};

/*
 * The start of a 64-bit program (crt0 and crt1 hold the same code): the TOC pointer is made from the address of the next instruction and the distance to the TOC,
 * the argument count, vector and environment are kept in r29 to r31, the stack is cleared of a frame chain, the library is initialized and main is called
 * with the same arguments, then exit.  Every call is a bl followed by the nop the linker may rewrite.  Row 0 branches to row 1 (the label 1) and the last row
 * to the trap (the label 2).
 */
static const struct tree_row rows_start64[] = {
	{ "bcl 20, 31, ", 1, NULL, NULL, 0, 0 },
	{ "mflr %r2", -1, NULL, NULL, 0, 0 },
	{ "addis %r2, %r2, 0", -1, ".TOC.", "R_PPC64_REL16_HA(252)", 2, 6 },
	{ "addi %r2, %r2, 0", -1, ".TOC.", "R_PPC64_REL16_LO(250)", 2, 10 },
	{ "mr %r9, %r1", -1, NULL, NULL, 0, 0 },
	{ "ld %r29, 0(%r9)", -1, NULL, NULL, 0, 0 },
	{ "addi %r30, %r9, 8", -1, NULL, NULL, 0, 0 },
	{ "sldi %r31, %r29, 3", -1, NULL, NULL, 0, 0 },
	{ "add %r31, %r30, %r31", -1, NULL, NULL, 0, 0 },
	{ "addi %r31, %r31, 8", -1, NULL, NULL, 0, 0 },
	{ "clrrdi %r1, %r1, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stdu %r0, -32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r30", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r31", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "__libc_init", "R_PPC64_REL24(10)", 0, 0 },
	{ "nop", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r30", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r31", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "main", "R_PPC64_REL24(10)", 0, 0 },
	{ "nop", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "exit", "R_PPC64_REL24(10)", 0, 0 },
	{ "nop", -1, NULL, NULL, 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 },
	{ "b ", 26, NULL, NULL, 0, 0 }
};

/*
 * The 64-bit runtime linker start: the TOC pointer as in the program start, the stack pointer kept in r31 and passed to rtld_main, and the program entered at
 * the address returned, in ctr and in r12 as a global entry expects.
 */
static const struct tree_row rows_rtld_start64[] = {
	{ "bcl 20, 31, ", 1, NULL, NULL, 0, 0 },
	{ "mflr %r2", -1, NULL, NULL, 0, 0 },
	{ "addis %r2, %r2, 0", -1, ".TOC.", "R_PPC64_REL16_HA(252)", 2, 6 },
	{ "addi %r2, %r2, 0", -1, ".TOC.", "R_PPC64_REL16_LO(250)", 2, 10 },
	{ "mr %r31, %r1", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r1", -1, NULL, NULL, 0, 0 },
	{ "clrrdi %r1, %r1, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stdu %r0, -32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "rtld_main", "R_PPC64_REL24(10)", 0, 0 },
	{ "nop", -1, NULL, NULL, 0, 0 },
	{ "mtctr %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r12, %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r1, %r31", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "bctr", -1, NULL, NULL, 0, 0 }
};

/*
 * The system call with six arguments: the number moves to r0 and each argument down one register, the system call is made and its result stays in r3.
 */
static const struct tree_row rows_syscall6[] = {
	{ "mr %r0, %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r4", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r5", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r6", -1, NULL, NULL, 0, 0 },
	{ "mr %r6, %r7", -1, NULL, NULL, 0, 0 },
	{ "mr %r7, %r8", -1, NULL, NULL, 0, 0 },
	{ "mr %r8, %r9", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "blr", -1, NULL, NULL, 0, 0 }
};

/*
 * The child-starting routine of a 64-bit program: a frame keeps r29 to r31 (entry, argument, stack), the vfork system call is made, the child (r3 zero) switches to its
 * own stack and calls the entry at its global entry point, ending with 127 should it return; the parent (the label 1, the row of ld r29) restores the registers.
 */
static const struct tree_row rows_vfork_spawn64[] = {
	{ "mflr %r0", -1, NULL, NULL, 0, 0 },
	{ "std %r0, 16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "stdu %r1, -64(%r1)", -1, NULL, NULL, 0, 0 },
	{ "std %r29, 32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "std %r30, 40(%r1)", -1, NULL, NULL, 0, 0 },
	{ "std %r31, 48(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mr %r29, %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r30, %r4", -1, NULL, NULL, 0, 0 },
	{ "mr %r31, %r5", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 169", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "cmpdi %r3, 0", -1, NULL, NULL, 0, 0 },
	{ "bne ", 24, NULL, NULL, 0, 0 },
	{ "clrrdi %r1, %r31, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stdu %r0, -32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtctr %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r12, %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r30", -1, NULL, NULL, 0, 0 },
	{ "bctrl", -1, NULL, NULL, 0, 0 },
	{ "li %r3, 127", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 1", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 },
	{ "ld %r29, 32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "ld %r30, 40(%r1)", -1, NULL, NULL, 0, 0 },
	{ "ld %r31, 48(%r1)", -1, NULL, NULL, 0, 0 },
	{ "addi %r1, %r1, 64", -1, NULL, NULL, 0, 0 },
	{ "ld %r0, 16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "blr", -1, NULL, NULL, 0, 0 }
};

/*
 * The signal return stub: the token (a word) and the context (a doubleword) the kernel left at offsets 32 and 40 of the stack pointer, from the HAL header,
 * go into r3 and r4, and system call 80 is made.
 */
static const struct tree_row rows_signal_restorer64[] = {
	{ "lwz %r3, 32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "ld %r4, 40(%r1)", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 80", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 }
};

/*
 * The start of a 32-bit static program: argc, argv and envp are read off the stack into r29 to r31, the stack is cleared of a frame chain, the library is initialized
 * and main is called with the same arguments, then exit.  The last row branches to the trap.
 */
static const struct tree_row rows_start32_crt0[] = {
	{ "mr %r9, %r1", -1, NULL, NULL, 0, 0 },
	{ "lwz %r29, 0(%r9)", -1, NULL, NULL, 0, 0 },
	{ "addi %r30, %r9, 4", -1, NULL, NULL, 0, 0 },
	{ "slwi %r31, %r29, 2", -1, NULL, NULL, 0, 0 },
	{ "add %r31, %r30, %r31", -1, NULL, NULL, 0, 0 },
	{ "addi %r31, %r31, 4", -1, NULL, NULL, 0, 0 },
	{ "clrrwi %r1, %r1, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stwu %r0, -16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r30", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r31", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "__libc_init", "R_PPC_REL24(10)", 0, 0 },
	{ "mr %r3, %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r30", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r31", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "main", "R_PPC_REL24(10)", 0, 0 },
	{ "bl .+0", -1, "exit", "R_PPC_REL24(10)", 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 },
	{ "b ", 19, NULL, NULL, 0, 0 }
};

/*
 * The start of a 32-bit dynamic program: the table pointer in r30 is made from the address of the next instruction and the distance to the global offset table, and
 * the three calls into the library name the procedure linkage table.  Row 9 branches to row 10 (the label 1) and the last row to the trap (the label 2).
 */
static const struct tree_row rows_start32_crt1[] = {
	{ "mr %r9, %r1", -1, NULL, NULL, 0, 0 },
	{ "lwz %r27, 0(%r9)", -1, NULL, NULL, 0, 0 },
	{ "addi %r28, %r9, 4", -1, NULL, NULL, 0, 0 },
	{ "slwi %r29, %r27, 2", -1, NULL, NULL, 0, 0 },
	{ "add %r29, %r28, %r29", -1, NULL, NULL, 0, 0 },
	{ "addi %r29, %r29, 4", -1, NULL, NULL, 0, 0 },
	{ "clrrwi %r1, %r1, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stwu %r0, -16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "bcl 20, 31, ", 10, NULL, NULL, 0, 0 },
	{ "mflr %r30", -1, NULL, NULL, 0, 0 },
	{ "addis %r30, %r30, 0", -1, "_GLOBAL_OFFSET_TABLE_", "R_PPC_REL16_HA(252)", 2, 6 },
	{ "addi %r30, %r30, 0", -1, "_GLOBAL_OFFSET_TABLE_", "R_PPC_REL16_LO(250)", 2, 10 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r27", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r28", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r29", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "__libc_init", "R_PPC_PLTREL24(18)", 0, 0 },
	{ "mr %r3, %r27", -1, NULL, NULL, 0, 0 },
	{ "mr %r4, %r28", -1, NULL, NULL, 0, 0 },
	{ "mr %r5, %r29", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "main", "R_PPC_PLTREL24(18)", 0, 0 },
	{ "bl .+0", -1, "exit", "R_PPC_PLTREL24(18)", 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 },
	{ "b ", 24, NULL, NULL, 0, 0 }
};

/*
 * The 32-bit runtime linker start: the stack pointer kept in r31 and passed to rtld_main, and the program entered at the address returned through ctr.
 */
static const struct tree_row rows_rtld_start32[] = {
	{ "mr %r31, %r1", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r1", -1, NULL, NULL, 0, 0 },
	{ "clrrwi %r1, %r1, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stwu %r0, -16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "bl .+0", -1, "rtld_main", "R_PPC_REL24(10)", 0, 0 },
	{ "mtctr %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r1, %r31", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "bctr", -1, NULL, NULL, 0, 0 }
};

/*
 * The child-starting routine of a 32-bit program, as the 64-bit one with a 32-byte frame and word saves.
 */
static const struct tree_row rows_vfork_spawn32[] = {
	{ "stwu %r1, -32(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mflr %r0", -1, NULL, NULL, 0, 0 },
	{ "stw %r0, 36(%r1)", -1, NULL, NULL, 0, 0 },
	{ "stw %r29, 20(%r1)", -1, NULL, NULL, 0, 0 },
	{ "stw %r30, 24(%r1)", -1, NULL, NULL, 0, 0 },
	{ "stw %r31, 28(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mr %r29, %r3", -1, NULL, NULL, 0, 0 },
	{ "mr %r30, %r4", -1, NULL, NULL, 0, 0 },
	{ "mr %r31, %r5", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 169", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "cmpwi %r3, 0", -1, NULL, NULL, 0, 0 },
	{ "bne ", 23, NULL, NULL, 0, 0 },
	{ "clrrwi %r1, %r31, 4", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 0", -1, NULL, NULL, 0, 0 },
	{ "stwu %r0, -16(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtctr %r29", -1, NULL, NULL, 0, 0 },
	{ "mr %r3, %r30", -1, NULL, NULL, 0, 0 },
	{ "bctrl", -1, NULL, NULL, 0, 0 },
	{ "li %r3, 127", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 1", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 },
	{ "lwz %r29, 20(%r1)", -1, NULL, NULL, 0, 0 },
	{ "lwz %r30, 24(%r1)", -1, NULL, NULL, 0, 0 },
	{ "lwz %r31, 28(%r1)", -1, NULL, NULL, 0, 0 },
	{ "lwz %r0, 36(%r1)", -1, NULL, NULL, 0, 0 },
	{ "mtlr %r0", -1, NULL, NULL, 0, 0 },
	{ "addi %r1, %r1, 32", -1, NULL, NULL, 0, 0 },
	{ "blr", -1, NULL, NULL, 0, 0 }
};

/*
 * The signal return stub of a 32-bit program: the token and the context (words at offsets 0 and 8 of the stack pointer, from the HAL header) go into r3 and r4.
 */
static const struct tree_row rows_signal_restorer32[] = {
	{ "lwz %r3, 0(%r1)", -1, NULL, NULL, 0, 0 },
	{ "lwz %r4, 8(%r1)", -1, NULL, NULL, 0, 0 },
	{ "li %r0, 80", -1, NULL, NULL, 0, 0 },
	{ "sc", -1, NULL, NULL, 0, 0 },
	{ "trap", -1, NULL, NULL, 0, 0 }
};
/* The functions of each object, in the order the source defines them; only the child-starting routine is hidden. */
static const struct tree_function functions_crt0_64[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start64, ZC_COUNTOF(rows_start64) },
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, rows_vfork_spawn64, ZC_COUNTOF(rows_vfork_spawn64) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer64, ZC_COUNTOF(rows_signal_restorer64) }
};
static const struct tree_function functions_crt1_64[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start64, ZC_COUNTOF(rows_start64) }
};
static const struct tree_function functions_syscall_64[] = {
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, rows_vfork_spawn64, ZC_COUNTOF(rows_vfork_spawn64) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer64, ZC_COUNTOF(rows_signal_restorer64) }
};
static const struct tree_function functions_entry_64[] = {
	{ "_rtld_start", ZC_STV_DEFAULT, rows_rtld_start64, ZC_COUNTOF(rows_rtld_start64) },
	{ "rtld_syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) }
};
static const struct tree_function functions_crt0_32[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start32_crt0, ZC_COUNTOF(rows_start32_crt0) },
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, rows_vfork_spawn32, ZC_COUNTOF(rows_vfork_spawn32) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer32, ZC_COUNTOF(rows_signal_restorer32) }
};
static const struct tree_function functions_crt1_32[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start32_crt1, ZC_COUNTOF(rows_start32_crt1) }
};
static const struct tree_function functions_syscall_32[] = {
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, rows_vfork_spawn32, ZC_COUNTOF(rows_vfork_spawn32) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer32, ZC_COUNTOF(rows_signal_restorer32) }
};
static const struct tree_function functions_entry_32[] = {
	{ "_rtld_start", ZC_STV_DEFAULT, rows_rtld_start32, ZC_COUNTOF(rows_rtld_start32) },
	{ "rtld_syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) }
};

/* The macros the tree's build defines for the assembler files of each target. */
static const char *const defines_64[] = { "HAL_ARCH_PPC64", "KERN_USER_ABI_PPC64", "KERN_USER_ABI_LP64" };
static const char *const defines_32[] = { "HAL_ARCH_PPC32", "KERN_USER_ABI_PPC32" };

/* The header line the dump shows: a big-endian relocatable file for the PowerPC (machine 20) or the 64-bit PowerPC (machine 21, flags 2: the ELFv2 ABI). */
static const char header_64[] = "header class=64 data=msb version=1 type=REL machine=21 entry=0x0 flags=0x2 ";
static const char header_32[] = "header class=32 data=msb version=1 type=REL machine=20 entry=0x0 flags=0x0 ";

/* The symbols each object uses and does not define. */
static const char *const undefined_crt_64[] = { ".TOC.", "__libc_init", "main", "exit" };
static const char *const undefined_entry_64[] = { ".TOC.", "rtld_main" };
static const char *const undefined_crt0_32[] = { "__libc_init", "main", "exit" };
static const char *const undefined_crt1_32[] = { "_GLOBAL_OFFSET_TABLE_", "__libc_init", "main", "exit" };
static const char *const undefined_entry_32[] = { "rtld_main" };
static const char *const undefined_none[] = { "" };

/*
 * The objects the tests check: what each .S file must assemble to.  The code section of a file that begins
 * with a program entry is aligned to 16 bytes; the system call file asks for 4.
 */
static const struct tree_file file_crt0_64 = {
	&zc_target_ppc64, defines_64, ZC_COUNTOF(defines_64), 1,
	"src/libc/crt/crt0-ppc64.S", header_64, 16,
	functions_crt0_64, ZC_COUNTOF(functions_crt0_64),
	undefined_crt_64, ZC_COUNTOF(undefined_crt_64)
};
static const struct tree_file file_crt1_64 = {
	&zc_target_ppc64, defines_64, ZC_COUNTOF(defines_64), 1,
	"src/libc/crt/crt1-ppc64.S", header_64, 16,
	functions_crt1_64, ZC_COUNTOF(functions_crt1_64),
	undefined_crt_64, ZC_COUNTOF(undefined_crt_64)
};
static const struct tree_file file_syscall_64 = {
	&zc_target_ppc64, defines_64, ZC_COUNTOF(defines_64), 1,
	"src/libc/syscall-ppc64.S", header_64, 4,
	functions_syscall_64, ZC_COUNTOF(functions_syscall_64),
	undefined_none, 0
};
static const struct tree_file file_entry_64 = {
	&zc_target_ppc64, defines_64, ZC_COUNTOF(defines_64), 1,
	"src/rtld/entry-ppc64.S", header_64, 16,
	functions_entry_64, ZC_COUNTOF(functions_entry_64),
	undefined_entry_64, ZC_COUNTOF(undefined_entry_64)
};
static const struct tree_file file_crt0_32 = {
	&zc_target_ppc32, defines_32, ZC_COUNTOF(defines_32), 0,
	"src/libc/crt/crt0-ppc32.S", header_32, 16,
	functions_crt0_32, ZC_COUNTOF(functions_crt0_32),
	undefined_crt0_32, ZC_COUNTOF(undefined_crt0_32)
};
static const struct tree_file file_crt1_32 = {
	&zc_target_ppc32, defines_32, ZC_COUNTOF(defines_32), 0,
	"src/libc/crt/crt1-ppc32.S", header_32, 16,
	functions_crt1_32, ZC_COUNTOF(functions_crt1_32),
	undefined_crt1_32, ZC_COUNTOF(undefined_crt1_32)
};
static const struct tree_file file_syscall_32 = {
	&zc_target_ppc32, defines_32, ZC_COUNTOF(defines_32), 0,
	"src/libc/syscall-ppc32.S", header_32, 4,
	functions_syscall_32, ZC_COUNTOF(functions_syscall_32),
	undefined_none, 0
};
static const struct tree_file file_entry_32 = {
	&zc_target_ppc32, defines_32, ZC_COUNTOF(defines_32), 0,
	"src/rtld/entry-ppc32.S", header_32, 16,
	functions_entry_32, ZC_COUNTOF(functions_entry_32),
	undefined_entry_32, ZC_COUNTOF(undefined_entry_32)
};

/*
 * The directory the tests write the objects and dumps in, a fixed name
 * under the temporary directory, made once by work_setup.
 */
static char work_directory[PATH_MAX_TEST];

/* Makes the working directory, and accepts the one an earlier run left. */
static void
work_setup(void)
{
	const char *temporary;
	size_t length;

	/* The directory is a private one, made afresh in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(work_directory));
	strcpy(work_directory, temporary);
	strcpy(work_directory + length, "/zcc-test-as-ppc-tree-XXXXXX");

	/* Makes it; no other run shares it. */
	CHECK(mkdtemp(work_directory) != NULL);
}

/* Builds the path of a file in the working directory. */
static void
work_path(
	char *out,
	size_t size,
	const char *name)
{
	size_t length;

	/* The directory, a slash and the name must fit. */
	length = strlen(work_directory) + 1 + strlen(name) + 1;
	CHECK(length <= size);
	if (length > size) {
		out[0] = '\0';
		return;
	}

	strcpy(out, work_directory);
	strcat(out, "/");
	strcat(out, name);
}

/*
 * Assembles source text for target, writes the object under the working directory as name, and reads it back into obj.
 * Returns 0, or -1 after a diagnostic.  The assembler must have said nothing: no error and no warning.
 */
static int
assemble_text(
	const struct zc_target *target,
	const char *source_name,
	const char *text,
	size_t length,
	const char *name,
	struct zc_obj *obj)
{
	struct zc_diag diag;
	struct zc_buf image;
	struct zc_obj built;
	char object_path[PATH_MAX_TEST];
	int status;
	int error;

	/* Assembles the text. */
	zc_diag_init(&diag, "test_as_ppc_tree", stderr);
	zc_obj_init(&built, target);
	status = as_assemble(source_name, text, length, target, &built, &diag);
	CHECK_I64(status, 0);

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

	/* Puts the image in a file for the ELF dump, and reads it back as an object. */
	work_path(object_path, sizeof(object_path), name);
	error = zc_file_write(object_path, image.data, image.length, 0644);
	CHECK_I64(error, 0);
	zc_obj_init(obj, NULL);
	status = zc_elf_read(image.data, image.length, name, target, obj, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in the file and in obj. */
	return 0;
}

/*
 * Assembles source text for target that must be refused, and returns how many errors the assembler reported.
 *
 * The assembler's messages go to a null stream: the tests look at the count only.
 */
static unsigned
assemble_refused(
	const struct zc_target *target,
	const char *text)
{
	struct zc_diag diag;
	struct zc_obj built;
	FILE *quiet;
	unsigned count;
	int status;

	/* The messages are not wanted. */
	quiet = fopen("/dev/null", "w");
	CHECK(quiet != NULL);
	if (quiet == NULL)
		return 0;

	/* Assembles the text, which must fail. */
	zc_diag_init(&diag, "test_as_ppc_tree", quiet);
	zc_obj_init(&built, target);
	status = as_assemble("refused.s", text, strlen(text), target, &built, &diag);
	CHECK_I64(status, -1);
	count = diag.error_count;
	zc_obj_free(&built);
	fclose(quiet);

	/* Reports how many errors there were. */
	return count;
}

/*
 * Preprocesses and assembles one file of the tree the way the tree's build does, writes the object under
 * the working directory as name, and reads it back into obj.  Returns 0, or -1 after a diagnostic.
 */
static int
assemble_tree_file(
	const struct tree_file *file,
	const char *name,
	struct zc_obj *obj)
{
	struct pp_options options;
	struct pp_define define;
	struct pp_state *pp;
	struct zc_diag diag;
	struct zc_buf text;
	char *directory;
	char *root;
	char *path;
	char *include_directory;
	const char **entry;
	size_t index;
	int status;

	/* The tree's root is five directories above this test's directory. */
	directory = zc_path_dirname(__FILE__);
	root = zc_path_join(directory, "../../../../..");
	path = zc_path_join(root, file->path);
	include_directory = zc_path_join(root, "include");
	free(directory);

	/* The preprocessor is set up as the build's flags say: the tree's include directory, the macros, no host headers. */
	zc_diag_init(&diag, "test_as_ppc_tree", stderr);
	pp_options_init(&options, file->target);
	options.assembler = 1;
	options.no_standard_includes = 1;
	entry = zc_vec_push(&options.include_dirs);
	*entry = include_directory;
	for (index = 0; index < file->define_count; index++) {
		define.undefine = 0;
		define.text = file->defines[index];
		*(struct pp_define *)zc_vec_push(&options.defines) = define;
	}

	/* Preprocesses the file into one text with its line markers. */
	zc_buf_init(&text);
	pp = pp_open(&options, path, &diag);
	CHECK(pp != NULL);
	status = -1;
	if (pp != NULL) {
		status = pp_write_text(pp, 1, &text);
		pp_close(pp);
	}
	CHECK_I64(status, 0);
	pp_options_free(&options);
	free(include_directory);
	free(path);
	free(root);
	if (status != 0) {
		zc_buf_free(&text);
		return -1;
	}

	/* Assembles the text, writes the object and reads it back. */
	status = assemble_text(file->target, file->path, (const char *)text.data, text.length, name, obj);
	zc_buf_free(&text);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in the file and in obj. */
	return 0;
}
/*
 * Runs the independent ELF dump on an object file of the working directory and reads its output into
 * dump, ending it with a NUL.  Returns the dump's exit status.
 *
 * With a section name the dump is the hex dump of that section alone (the tool's -x option).
 */
static int
run_dump(
	const char *name,
	const char *hex_section,
	struct zc_buf *dump)
{
	char object_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];
	char dump_name[64];
	char *arguments[5];
	int argument_count;
	pid_t child;
	pid_t waited;
	int wait_status;
	int output_fd;
	int status;
	int error;

	/* The dump of the object goes to a file instead of the standard output. */
	strcpy(dump_name, name);
	if (hex_section != NULL)
		strcat(dump_name, ".hex");
	strcat(dump_name, ".dump");
	work_path(object_path, sizeof(object_path), name);
	work_path(output_path, sizeof(output_path), dump_name);
	argument_count = 0;
	arguments[argument_count++] = "elfdump";
	if (hex_section != NULL) {
		arguments[argument_count++] = "-x";
		arguments[argument_count++] = (char *)hex_section;
	}
	arguments[argument_count++] = object_path;
	arguments[argument_count] = NULL;
	fflush(stdout);
	fflush(stderr);

	/* Runs the dump in a child process: the tool keeps its options in global variables and ends the process on a bad file. */
	status = -1;
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		check_child_no_core();
		output_fd = open(output_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
		if (output_fd < 0)
			_exit(125);
		dup2(output_fd, 1);
		close(output_fd);
		status = elfdump_main(argument_count, arguments);
		fflush(stdout);
		_exit(status);
	}
	if (child > 0) {
		waited = waitpid(child, &wait_status, 0);
		CHECK(waited == child);
		if (waited == child && WIFEXITED(wait_status))
			status = WEXITSTATUS(wait_status);
	}

	/* Reads what it wrote, and ends the text so that it can be searched. */
	zc_buf_init(dump);
	error = zc_file_read(output_path, dump);
	CHECK_I64(error, 0);
	zc_buf_putc(dump, 0);
	dump->length--;

	/* Reports the dump's status. */
	return status;
}

/* Counts the lines of the dump that begin with prefix and contain every one of the up to two words given (NULL for none). */
static size_t
count_lines(
	const struct zc_buf *dump,
	const char *prefix,
	const char *word_one,
	const char *word_two)
{
	const char *line;
	const char *end;
	char copy[512];
	size_t length;
	size_t count;
	int different;

	/* Walks the lines of the dump. */
	count = 0;
	line = (const char *)dump->data;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		length = (size_t)(end - line);
		if (length >= sizeof(copy))
			length = sizeof(copy) - 1;
		memcpy(copy, line, length);
		copy[length] = '\0';

		/* A line counts when it starts with the prefix and has the words. */
		different = strncmp(copy, prefix, strlen(prefix));
		if (different == 0 && word_one != NULL && strstr(copy, word_one) == NULL)
			different = 1;
		if (different == 0 && word_two != NULL && strstr(copy, word_two) == NULL)
			different = 1;
		if (different == 0)
			count++;

		if (*end == '\0')
			break;
		line = end + 1;
	}

	/* Reports how many lines matched. */
	return count;
}

/* Tells whether the dump has the text (1) or not (0). */
static int
dump_has(
	const struct zc_buf *dump,
	const char *text)
{
	/* The dump ends in a NUL that run_dump put there. */
	if (strstr((const char *)dump->data, text) != NULL)
		return 1;

	/* The text is not in the dump. */
	return 0;
}

/*
 * Finds the index the dump gives a section, from its line "section N name type=...".
 * Returns 0 when there is no such section (index 0 is the null section, never listed).
 */
static unsigned
dump_section_index(
	const struct zc_buf *dump,
	const char *name)
{
	const char *line;
	const char *end;
	char pattern[128];
	unsigned index;
	size_t length;
	int count;
	char word[128];

	/* Walks the lines, reading the index and the name of each section line. */
	line = (const char *)dump->data;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		length = (size_t)(end - line);
		if (length >= sizeof(pattern))
			length = sizeof(pattern) - 1;
		memcpy(pattern, line, length);
		pattern[length] = '\0';

		index = 0;
		count = sscanf(pattern, "section %u %127s", &index, word);
		if (count == 2 && strcmp(word, name) == 0)
			return index;

		if (*end == '\0')
			break;
		line = end + 1;
	}

	/* No section of that name. */
	return 0;
}

/*
 * Finds the index the dump gives a symbol of the table, from its line "symbol N "name" value=...".
 * Returns 0 when there is no such symbol (index 0 is the null symbol, which has no name).
 */
static unsigned
dump_symbol_index(
	const struct zc_buf *dump,
	const char *name)
{
	const char *line;
	const char *end;
	char pattern[512];
	char quoted[256];
	unsigned index;
	size_t length;
	int count;

	/* Walks the lines, reading the index of each symbol line whose name is the one asked. */
	sprintf(quoted, "\"%s\" ", name);
	line = (const char *)dump->data;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		length = (size_t)(end - line);
		if (length >= sizeof(pattern))
			length = sizeof(pattern) - 1;
		memcpy(pattern, line, length);
		pattern[length] = '\0';

		index = 0;
		count = sscanf(pattern, "symbol %u", &index);
		if (count == 1 && strstr(pattern, quoted) != NULL)
			return index;

		if (*end == '\0')
			break;
		line = end + 1;
	}

	/* No symbol of that name. */
	return 0;
}

/*
 * Reads the byte of a symbol's st_other from the hex dump of the symbol table (the tool's -x .symtab output).
 *
 * The 64-bit symbol table holds 24 bytes a symbol with st_other at byte 5; the dump has 16 bytes a line, as
 * "hex .symtab OFFSET: BB BB ...".  Returns the byte, or -1 when the dump does not reach it.
 */
static int
symbol_other(
	const struct zc_buf *hex,
	unsigned symbol_number)
{
	const char *line;
	const char *end;
	const char *cursor;
	unsigned long wanted;
	unsigned long base;
	unsigned long skip;

	/* The byte is at this offset of the table. */
	wanted = (unsigned long)symbol_number * 24 + 5;
	base = wanted - wanted % 16;
	skip = wanted % 16;

	/* Walks the lines of the dump to the one that starts at the base. */
	line = (const char *)hex->data;
	while (*line != '\0') {
		end = strchr(line, '\n');
		if (end == NULL)
			end = line + strlen(line);
		if (strncmp(line, "hex .symtab ", 12) == 0 && strtoul(line + 12, NULL, 16) == base) {
			/* The bytes follow the colon, two digits each. */
			cursor = strchr(line, ':');
			if (cursor == NULL || cursor > end)
				return -1;
			cursor += 2 + 3 * skip;
			return (int)strtoul(cursor, NULL, 16);
		}
		if (*end == '\0')
			break;
		line = end + 1;
	}

	/* The dump does not reach the symbol. */
	return -1;
}

/*
 * Checks the code section of one object: the rows against the decoder, the branches, the section and symbol
 * lines of the dump, and the relocations of the rows.
 *
 * The code is decoded one word at a time and compared with the listed rows; the symbol values and sizes follow
 * from the offsets of the rows, a branch goes to the row it names, and a relocation sits where the row says.
 * Returns the number of relocations the rows list.
 */
static size_t
check_section(
	const struct tree_file *file,
	const struct zc_obj *obj,
	const struct zc_buf *dump)
{
	const struct zc_obj_section *code;
	const struct tree_function *function;
	const struct tree_row *row;
	uint32_t code_index;
	unsigned section_number;
	size_t starts[ROW_MAX];
	size_t function_first[ROW_MAX];
	size_t function_end[ROW_MAX];
	size_t row_total;
	size_t offset;
	size_t function_index;
	size_t row_index;
	size_t global_row;
	size_t reloc_count;
	size_t target_row;
	uint32_t word;
	char actual[TEXT_MAX];
	char expected[512];
	const char *dot;
	char *tab;
	long displacement;
	int status;
	int count;
	const char *visibility;

	/* The code is in a section that is allocated and executable. */
	reloc_count = 0;
	code_index = zc_obj_find_section(obj, ".text");
	CHECK(code_index != ZC_OBJ_NONE);
	if (code_index == ZC_OBJ_NONE)
		return 0;
	code = zc_obj_section_at(obj, code_index);
	CHECK_U64(code->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);

	/* The dump numbers the section. */
	section_number = dump_section_index(dump, ".text");
	CHECK(section_number != 0);

	/* Decodes the listed rows one after another, function by function, and compares each with its source text. */
	offset = 0;
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		function_first[function_index] = global_row;
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			CHECK(global_row < ROW_MAX);
			if (global_row >= ROW_MAX)
				return reloc_count;
			starts[global_row] = offset;

			/* Decodes the word at this offset; a word past the end of the section is a failure. */
			CHECK(offset + WORD_SIZE <= code->data.length);
			if (offset + WORD_SIZE > code->data.length)
				return reloc_count;
			word = ((uint32_t)code->data.data[offset] << 24) | ((uint32_t)code->data.data[offset + 1] << 16) |
			    ((uint32_t)code->data.data[offset + 2] << 8) | (uint32_t)code->data.data[offset + 3];
			status = ppcdec_decode(word, file->mode64, actual, sizeof(actual));
			CHECK_I64(status, 0);
			if (status != 0)
				return reloc_count;

			/* The decoder separates the mnemonic from the operands with a tab; the rows use a space. */
			tab = strchr(actual, '\t');
			if (tab != NULL)
				*tab = ' ';

			/* A branch row is the text up to the target (checked below); any other row is the whole text. */
			if (row->branch_row >= 0) {
				CHECK(strncmp(actual, row->text, strlen(row->text)) == 0);
			} else {
				CHECK_STR(actual, row->text);
			}
			if (row->reloc_symbol != NULL)
				reloc_count++;

			offset += WORD_SIZE;
			global_row++;
		}
		function_end[function_index] = offset;
	}
	row_total = global_row;

	/* The rows cover the whole section, with no padding between the functions, and nothing is left over. */
	CHECK_U64(offset, code->data.length);
	CHECK_U64(code->size, offset);

	/* A branch goes to the start of its target row: the decoder's target is counted from the start of the branch. */
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->branch_row >= 0 && global_row < row_total) {
				target_row = function_first[function_index] + (size_t)row->branch_row;
				word = ((uint32_t)code->data.data[starts[global_row]] << 24) | ((uint32_t)code->data.data[starts[global_row] + 1] << 16) |
				    ((uint32_t)code->data.data[starts[global_row] + 2] << 8) | (uint32_t)code->data.data[starts[global_row] + 3];
				status = ppcdec_decode(word, file->mode64, actual, sizeof(actual));
				CHECK_I64(status, 0);
				dot = strrchr(actual, '.');
				CHECK(dot != NULL);
				if (dot != NULL) {
					count = sscanf(dot + 1, "%ld", &displacement);
					CHECK_I64(count, 1);
					CHECK_I64((long)starts[global_row] + displacement, (long)starts[target_row]);
				}
			}
			global_row++;
		}
	}

	/* The dump's line of the code section: its size is as long as the rows say, and its alignment is the source's. */
	sprintf(expected, ".text type=PROGBITS flags=AX addr=0x0 size=0x%lx align=%u ", (unsigned long)offset, file->align);
	CHECK_U64(count_lines(dump, "section ", expected, NULL), 1);

	/* Each function is a global function symbol from its first row to its last, with its visibility. */
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];

		/* Its visibility is the one the source declares. */
		visibility = "DEFAULT";
		if (function->visibility == ZC_STV_HIDDEN)
			visibility = "HIDDEN";

		sprintf(expected, "\"%s\" value=0x%lx size=%lu bind=GLOBAL type=FUNC vis=%s shndx=%u",
			function->name,
			(unsigned long)starts[function_first[function_index]],
			(unsigned long)(function_end[function_index] - starts[function_first[function_index]]),
			visibility,
			section_number);
		CHECK_U64(count_lines(dump, "symbol ", expected, NULL), 1);
	}

	/* The relocations sit reloc_field bytes into the instruction, and the symbol, type and addend are the row's. */
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->reloc_symbol != NULL) {
				sprintf(expected, "reloc .rela.text offset=0x%lx type=%s symbol=\"%s\" addend=%ld",
					(unsigned long)(starts[global_row] + row->reloc_field),
					row->reloc_type,
					row->reloc_symbol,
					row->reloc_addend);
				CHECK(dump_has(dump, expected));
			}
			global_row++;
		}
	}

	/* Reports how many relocations the rows list. */
	return reloc_count;
}

/*
 * Checks one object against its expected section, functions, symbols and relocations.
 */
static void
check_file(
	const struct tree_file *file,
	const char *object_name)
{
	struct zc_obj obj;
	struct zc_buf dump;
	size_t function_total;
	size_t reloc_total;
	size_t row_index;
	int status;
	int dump_status;
	char expected[512];

	/* Preprocesses, assembles and reads the object back. */
	work_setup();
	status = assemble_tree_file(file, object_name, &obj);
	if (status != 0)
		return;

	/* The object's flags word is the ABI version the 64-bit source names, and none for the 32-bit one. */
	if (file->mode64)
		CHECK_U64(obj.elf_flags, 2);
	else
		CHECK_U64(obj.elf_flags, 0);

	/* Reads the object with the independent dump. */
	dump_status = run_dump(object_name, NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The object is a big-endian relocatable file of the target's class and machine. */
	CHECK(dump_has(&dump, file->header));

	/* The code section is checked. */
	reloc_total = check_section(file, &obj, &dump);
	function_total = file->function_count;

	/* The object has the one empty stack-note section. */
	CHECK_U64(count_lines(&dump, "section ", ".note.GNU-stack type=PROGBITS flags=0 ", "size=0x0 "), 1);

	/* Each symbol the code uses and does not define is a global undefined symbol. */
	for (row_index = 0; row_index < file->undefined_count; row_index++) {
		sprintf(expected, "\"%s\" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF", file->undefined[row_index]);
		CHECK_U64(count_lines(&dump, "symbol ", expected, NULL), 1);
	}

	/* Nothing else is in the symbol table but the null symbol and the section symbols: no local label, no stray name. */
	CHECK_U64(count_lines(&dump, "symbol ", "type=FUNC", NULL), function_total);
	CHECK_U64(count_lines(&dump, "symbol ", "shndx=UNDEF", "bind=GLOBAL"), file->undefined_count);
	CHECK_U64(count_lines(&dump, "symbol ", NULL, NULL),
		1 + count_lines(&dump, "symbol ", "type=SECTION", NULL) + function_total + file->undefined_count);

	/* Those are the only relocations: the labels 1b, 1f and 2b were resolved inside the object. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), reloc_total);

	/* No file has a COMDAT group. */
	CHECK_U64(count_lines(&dump, "section ", "type=GROUP", NULL), 0);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Assembles a 64-bit source and returns the byte of st_other of the symbol named f that the object carries, read
 * from the bytes of the symbol table by the independent dump; -1 when the source did not assemble or has no f.
 */
static int
source_other(
	const char *source)
{
	struct zc_obj obj;
	struct zc_buf dump;
	struct zc_buf hex;
	const struct zc_obj_symbol *read_back;
	unsigned symbol_number;
	int other;
	int status;
	int dump_status;

	/* Assembles it and dumps the object. */
	work_setup();
	status = assemble_text(&zc_target_ppc64, "other.s", source, strlen(source), "other.o", &obj);
	if (status != 0)
		return -1;
	dump_status = run_dump("other.o", NULL, &dump);
	CHECK_I64(dump_status, 0);
	dump_status = run_dump("other.o", ".symtab", &hex);
	CHECK_I64(dump_status, 0);

	/* Reads the byte from the symbol table. */
	symbol_number = dump_symbol_index(&dump, "f");
	CHECK(symbol_number != 0);
	other = -1;
	if (symbol_number != 0)
		other = symbol_other(&hex, symbol_number);

	/* The object read back from the file carries the byte as well. */
	if (symbol_number != 0 && symbol_number < obj.symbols.count) {
		read_back = zc_obj_symbol_at(&obj, symbol_number);
		CHECK_STR(read_back->name, "f");
		CHECK_I64(read_back->other, other);
	}

	zc_buf_free(&hex);
	zc_buf_free(&dump);
	zc_obj_free(&obj);
	return other;
}

/*
 * Returns the st_other byte of f when its function, two no-operations and a return, has .localentry with the distance.
 *
 * The directive follows the two no-operations, so a "." less f is 8 there.  hidden says whether f is also made
 * hidden, and global whether it is global.
 */
static int
localentry_other(
	const char *distance,
	int hidden,
	int global)
{
	char source[512];

	/* The function f with its directive. */
	sprintf(source, "\t.text\n%s%sf:\n\tnop\n\tnop\n\t.localentry f, %s\n\tblr\n",
		global ? "\t.globl f\n" : "", hidden ? "\t.hidden f\n" : "", distance);
	return source_other(source);
}

/*
 * Checks .localentry: the distance from a function's start to its local entry point goes to bits 5 to 7 of st_other.
 *
 * The coding is 0 for no local entry and 2 to 6 for 4, 8, 16, 32 and 64 bytes, so the byte is the code shifted left
 * by 5: 0x40, 0x60, 0x80, 0xa0 and 0xc0.  The low two bits of st_other are the visibility (hidden is 2) and are kept.
 */
static void
test_localentry(void)
{
	static const char *const refused[] = {
		"12", "2", "1", "128", "-4", "8 junk", "ext", ". - ext", "", "2 3"
	};
	char source[256];
	size_t index;

	/* The distances that have a code, written as numbers. */
	CHECK_I64(localentry_other("0", 0, 1), 0x00);
	CHECK_I64(localentry_other("4", 0, 1), 0x40);
	CHECK_I64(localentry_other("8", 0, 1), 0x60);
	CHECK_I64(localentry_other("16", 0, 1), 0x80);
	CHECK_I64(localentry_other("32", 0, 1), 0xa0);
	CHECK_I64(localentry_other("64", 0, 1), 0xc0);

	/* The distance as the difference of two places of the section, and as an expression. */
	CHECK_I64(localentry_other(". - f", 0, 1), 0x60);
	CHECK_I64(localentry_other("4 * 2", 0, 1), 0x60);

	/* A local symbol and a hidden one keep their own bits. */
	CHECK_I64(localentry_other("8", 0, 0), 0x60);
	CHECK_I64(localentry_other("8", 1, 1), 0x62);

	/* A symbol that has no directive has no bits, and a hidden one only its visibility. */
	CHECK_I64(source_other("\t.text\n\t.globl f\nf:\n\tblr\n"), 0x00);
	CHECK_I64(source_other("\t.text\n\t.globl f\n\t.hidden f\nf:\n\tblr\n"), 0x02);

	/* Two places of different sections have no distance. */
	CHECK(assemble_refused(&zc_target_ppc64, "\t.data\nd:\n\t.text\nf:\n\tnop\n\tnop\n\t.localentry f, . - d\n") >= 1);

	/* The directive may come before the label it names. */
	CHECK_I64(source_other("\t.text\n\t.globl f\n\t.localentry f, 16\nf:\n\tblr\n"), 0x80);

	/* A distance without a code, one that is not a constant, a missing part and trailing text are errors. */
	for (index = 0; index < ZC_COUNTOF(refused); index++) {
		sprintf(source, "\t.text\nf:\n\tnop\n\t.localentry f, %s\n", refused[index]);
		CHECK(assemble_refused(&zc_target_ppc64, source) >= 1);
	}
	CHECK(assemble_refused(&zc_target_ppc64, "\t.text\nf:\n\t.localentry f 8\n") >= 1);
	CHECK(assemble_refused(&zc_target_ppc64, "\t.text\nf:\n\t.localentry\n") >= 1);
	CHECK(assemble_refused(&zc_target_ppc64, "\t.text\nf:\n\t.localentry 8, 8\n") >= 1);

	/* The directive belongs to the 64-bit target. */
	CHECK(assemble_refused(&zc_target_ppc32, "\t.text\nf:\n\tnop\n\t.localentry f, 4\n") >= 1);
}

/*
 * Assembles source text for a target and returns the object's flags word, or -1 when it did not assemble.
 */
static long
source_flags(
	const struct zc_target *target,
	const char *source)
{
	struct zc_obj obj;
	long flags;
	int status;

	/* Assembles it. */
	work_setup();
	status = assemble_text(target, "flags.s", source, strlen(source), "flags.o", &obj);
	if (status != 0)
		return -1;

	/* The flags word of the object. */
	flags = (long)obj.elf_flags;
	zc_obj_free(&obj);
	return flags;
}

/*
 * Checks .abiversion: version 2 is the only one, and it leaves the object's flags word 2 (the ELFv2 ABI).
 *
 * A source without the directive has the same flags, since the target says 2.  Another version, a value that is
 * not a constant, a missing value and trailing text are errors, and the 32-bit target has no such directive.
 * .machine is accepted by both targets and changes nothing.
 */
static void
test_abiversion(void)
{
	static const char abi_source[] = "\t.abiversion 2\n\t.text\n\tnop\n";
	static const char *const refused[] = { "1", "3", "0", "", "sym", "sym + 2", "2 3", "-2" };
	struct zc_obj obj;
	struct zc_buf dump;
	char source[128];
	size_t index;
	int status;
	int dump_status;

	/* The directive with the version, written two ways, and none: the flags word is 2, as the dump shows too. */
	work_setup();
	status = assemble_text(&zc_target_ppc64, "abi.s", abi_source, strlen(abi_source), "abi.o", &obj);
	if (status == 0) {
		dump_status = run_dump("abi.o", NULL, &dump);
		CHECK_I64(dump_status, 0);
		CHECK(dump_has(&dump, "flags=0x2 "));
		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}
	CHECK_I64(source_flags(&zc_target_ppc64, "\t.abiversion 2\n\t.text\n\tnop\n"), 2);
	CHECK_I64(source_flags(&zc_target_ppc64, "\t.abiversion 1 + 1\n\t.text\n\tnop\n"), 2);
	CHECK_I64(source_flags(&zc_target_ppc64, "\t.text\n\tnop\n"), 2);

	/* Another version, a value that is not a constant and the like are errors. */
	for (index = 0; index < ZC_COUNTOF(refused); index++) {
		sprintf(source, "\t.abiversion %s\n\t.text\n\tnop\n", refused[index]);
		CHECK(assemble_refused(&zc_target_ppc64, source) >= 1);
	}

	/* The 32-bit target has no such directive. */
	CHECK(assemble_refused(&zc_target_ppc32, "\t.abiversion 2\n\t.text\n\tnop\n") >= 1);

	/* .machine is accepted by both targets, with a name or a string, and changes nothing. */
	CHECK_I64(source_flags(&zc_target_ppc64, "\t.machine power8\n\t.text\n\tnop\n"), 2);
	CHECK_I64(source_flags(&zc_target_ppc32, "\t.machine \"ppc\"\n\t.text\n\tnop\n"), 0);
	CHECK(assemble_refused(&zc_target_ppc64, "\t.machine\n") >= 1);
}

/*
 * Checks the relocations of the half modifiers on a difference of labels, and of a difference as data.
 *
 * Four instructions and a word are assembled for each target.  The halfword of an instruction sits 2 bytes into it
 * (big endian), and the addend of the relocation is the distance from the label 1 at 0 to that halfword, so 2, 6,
 * 10 and 14; the type is the REL16 family of the half the modifier names (@ha 252, @l 250, @h 251, none 249) in both
 * numberings.  The word "sym - ." at 16 is relative to its own place: REL32 (26) with addend 0.  The words in the
 * section are left as the instructions without the field (addis and addi of r2 and r3, from the instruction
 * formats: opcode 15 or 14 in the top six bits, rD and rA at bits 6 to 10 and 11 to 15), and the zero word.
 */
static void
test_half_relocations(void)
{
	static const char source[] =
		"\t.text\n"
		"1:\taddis %r2, %r2, (sym-1b)@ha\n"
		"\taddi %r2, %r2, (sym-1b)@l\n"
		"\taddis %r3, %r3, (sym-1b)@h\n"
		"\taddi %r3, %r3, sym-1b\n"
		"\t.long sym-.\n";
	static const unsigned char expected_bytes[] = {
		0x3c, 0x42, 0x00, 0x00,
		0x38, 0x42, 0x00, 0x00,
		0x3c, 0x63, 0x00, 0x00,
		0x38, 0x63, 0x00, 0x00,
		0x00, 0x00, 0x00, 0x00
	};
	static const char *const names_32[] = { "R_PPC_REL16_HA(252)", "R_PPC_REL16_LO(250)", "R_PPC_REL16_HI(251)", "R_PPC_REL16(249)", "R_PPC_REL32(26)" };
	static const char *const names_64[] = { "R_PPC64_REL16_HA(252)", "R_PPC64_REL16_LO(250)", "R_PPC64_REL16_HI(251)", "R_PPC64_REL16(249)", "R_PPC64_REL32(26)" };
	static const unsigned offsets[] = { 2, 6, 10, 14, 16 };
	static const long addends[] = { 2, 6, 10, 14, 0 };
	const struct zc_target *target;
	const char *const *names;
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *text;
	uint32_t text_index;
	char expected[256];
	size_t index;
	size_t mode;
	int status;
	int dump_status;

	/* Each target in turn. */
	for (mode = 0; mode < 2; mode++) {
		target = &zc_target_ppc32;
		names = names_32;
		if (mode == 1) {
			target = &zc_target_ppc64;
			names = names_64;
		}

		/* Assembles the source and dumps the object. */
		work_setup();
		status = assemble_text(target, "half.s", source, strlen(source), "half.o", &obj);
		if (status != 0)
			return;
		dump_status = run_dump("half.o", NULL, &dump);
		CHECK_I64(dump_status, 0);

		/* The words are the instructions with an empty field. */
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		if (text_index != ZC_OBJ_NONE) {
			text = zc_obj_section_at(&obj, text_index);
			CHECK_U64(text->data.length, sizeof(expected_bytes));
			if (text->data.length == sizeof(expected_bytes))
				CHECK_MEM(text->data.data, expected_bytes, sizeof(expected_bytes));
		}

		/* Each field has the relocation of its half and the distance from the label as its addend. */
		for (index = 0; index < ZC_COUNTOF(offsets); index++) {
			sprintf(expected, "reloc .rela.text offset=0x%x type=%s symbol=\"sym\" addend=%ld", offsets[index], names[index], addends[index]);
			CHECK(dump_has(&dump, expected));
		}

		/* Those five are all the relocations. */
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 5);

		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}
}

/*
 * Checks that @got of a label of the object names the label, as the linker makes one slot per symbol.
 *
 * The labels are at 4 (.La) and 8 (loc) of .data.  The halfword of an instruction sits 2 bytes into it, and the
 * types are GOT16 (14), its halves @l (15), @h (16) and @ha (17), and the DS forms of ld, GOT16_DS (58) and
 * GOT16_LO_DS (59).  @toc is a distance, so it goes through the section with the offset of the label.
 */
static void
test_local_got_relocations(void)
{
	static const char data[] =
		"\t.data\n"
		"\t.long 1\n"
		".La:\t.long 2\n"
		"loc:\t.long 3\n"
		"\t.text\n"
		"\taddi %r3, %r30, .La@got\n"
		"\taddi %r4, %r30, loc@got\n"
		"\taddis %r3, %r30, .La@got@ha\n"
		"\taddi %r3, %r3, .La@got@l\n"
		"\taddis %r3, %r30, .La@got@h\n";
	static const char data_64[] =
		"\tld %r3, .La@got(%r2)\n"
		"\tld %r3, .La@got@l(%r3)\n"
		"\taddi %r3, %r2, .La@toc\n";
	static const char *const expected_32[] = {
		"offset=0x2 type=R_PPC_GOT16(14) symbol=\".La\" addend=0",
		"offset=0x6 type=R_PPC_GOT16(14) symbol=\"loc\" addend=0",
		"offset=0xa type=R_PPC_GOT16_HA(17) symbol=\".La\" addend=0",
		"offset=0xe type=R_PPC_GOT16_LO(15) symbol=\".La\" addend=0",
		"offset=0x12 type=R_PPC_GOT16_HI(16) symbol=\".La\" addend=0"
	};
	static const char *const expected_64[] = {
		"offset=0x2 type=R_PPC64_GOT16(14) symbol=\".La\" addend=0",
		"offset=0x6 type=R_PPC64_GOT16(14) symbol=\"loc\" addend=0",
		"offset=0xa type=R_PPC64_GOT16_HA(17) symbol=\".La\" addend=0",
		"offset=0xe type=R_PPC64_GOT16_LO(15) symbol=\".La\" addend=0",
		"offset=0x12 type=R_PPC64_GOT16_HI(16) symbol=\".La\" addend=0",
		"offset=0x16 type=R_PPC64_GOT16_DS(58) symbol=\".La\" addend=0",
		"offset=0x1a type=R_PPC64_GOT16_LO_DS(59) symbol=\".La\" addend=0",
		"offset=0x1e type=R_PPC64_TOC16(47) symbol=\".data\" addend=4"
	};
	const struct zc_target *target;
	const char *const *rows;
	struct zc_obj obj;
	struct zc_buf dump;
	char source[sizeof(data) + sizeof(data_64)];
	char expected[256];
	size_t row_count;
	size_t index;
	size_t mode;
	int status;
	int dump_status;

	/* Each target in turn; the 64-bit one has the DS forms and @toc as well. */
	for (mode = 0; mode < 2; mode++) {
		target = &zc_target_ppc32;
		rows = expected_32;
		row_count = ZC_COUNTOF(expected_32);
		strcpy(source, data);
		if (mode == 1) {
			target = &zc_target_ppc64;
			rows = expected_64;
			row_count = ZC_COUNTOF(expected_64);
			strcat(source, data_64);
		}

		/* Assembles the source and dumps the object. */
		work_setup();
		status = assemble_text(target, "localgot.s", source, strlen(source), "localgot.o", &obj);
		if (status != 0)
			return;
		dump_status = run_dump("localgot.o", NULL, &dump);
		CHECK_I64(dump_status, 0);

		/* Each field has the relocation of its row, and there are no others. */
		for (index = 0; index < row_count; index++) {
			sprintf(expected, "reloc .rela.text %s", rows[index]);
			CHECK(dump_has(&dump, expected));
		}
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), row_count);

		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}
}

/*
 * Checks that the halves of a difference of two labels of one section are written as constants, with no relocation.
 *
 * The label 1 is at 0 and the label 2 at 0x9014, after five instructions (20 bytes) and a space of 0x9000, so
 * 2f - 1b is 0x9014: @ha is 1 (the carry of the low half, which is above 0x8000 as a signed half), @l is 0x9014
 * and @h is 0.  The backward difference 1b - 2f is -0x9014: @ha is 0xffff and @l is 0x6fec.  The words are the
 * instruction formats of addis (opcode 15) and addi (opcode 14) with rD and rA at bits 6 to 10 and 11 to 15.
 * Both targets give the same bytes as GNU as, and no relocation.
 */
static void
test_folded_half_differences(void)
{
	static const char source[] =
		"\t.text\n"
		"1:\taddis %r3, %r3, (2f-1b)@ha\n"
		"\taddi %r3, %r3, (2f-1b)@l\n"
		"\taddis %r4, %r4, (1b-2f)@ha\n"
		"\taddi %r4, %r4, (1b-2f)@l\n"
		"\taddis %r5, %r5, (2f-1b)@h\n"
		"\t.space 0x9000\n"
		"2:\tnop\n";
	static const unsigned char expected_bytes[] = {
		0x3c, 0x63, 0x00, 0x01,
		0x38, 0x63, 0x90, 0x14,
		0x3c, 0x84, 0xff, 0xff,
		0x38, 0x84, 0x6f, 0xec,
		0x3c, 0xa5, 0x00, 0x00
	};
	const struct zc_target *target;
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *text;
	uint32_t text_index;
	size_t mode;
	int status;
	int dump_status;

	/* Each target in turn. */
	for (mode = 0; mode < 2; mode++) {
		target = &zc_target_ppc32;
		if (mode == 1)
			target = &zc_target_ppc64;

		/* Assembles the source and dumps the object. */
		work_setup();
		status = assemble_text(target, "fold.s", source, strlen(source), "fold.o", &obj);
		if (status != 0)
			return;
		dump_status = run_dump("fold.o", NULL, &dump);
		CHECK_I64(dump_status, 0);

		/* The instructions hold the halves, and the section is the five instructions, the space and the nop. */
		text_index = zc_obj_find_section(&obj, ".text");
		CHECK(text_index != ZC_OBJ_NONE);
		if (text_index != ZC_OBJ_NONE) {
			text = zc_obj_section_at(&obj, text_index);
			CHECK_U64(text->data.length, 0x9014 + 4);
			if (text->data.length >= sizeof(expected_bytes))
				CHECK_MEM(text->data.data, expected_bytes, sizeof(expected_bytes));
		}

		/* Nothing is left for the linker. */
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 0);

		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}
}

/*
 * Checks the relocations of the data directives, whose type depends on the directive's size, on whether the value
 * is relative to the place, and on a modifier.
 *
 * The 64-bit source: .quad at 0, .long at 8 (with an addend of 8 for "ext+8" at 0xc), .short at 0x10 for the five
 * half forms (none, @l, @h, @ha, @higher, @highera, @highest, @highesta: 0x10 to 0x1e), then the three
 * distances from the place at 0x20 (8 bytes), 0x28 (4) and 0x2c (2).  The 32-bit source has the word, the same
 * halves up to @ha, and the distances of 4 and 2 bytes.  The numbers are those of the relocation tables.
 */
static void
test_data_relocations(void)
{
	static const char source_64[] =
		"\t.data\n"
		"\t.quad ext\n"
		"\t.long ext\n"
		"\t.long ext+8\n"
		"\t.short ext\n"
		"\t.short ext@l\n"
		"\t.short ext@h\n"
		"\t.short ext@ha\n"
		"\t.short ext@higher\n"
		"\t.short ext@highera\n"
		"\t.short ext@highest\n"
		"\t.short ext@highesta\n"
		"\t.quad ext-.\n"
		"\t.long ext-.\n"
		"\t.short ext-.\n";
	static const char source_32[] =
		"\t.data\n"
		"\t.long ext\n"
		"\t.long ext+8\n"
		"\t.short ext\n"
		"\t.short ext@l\n"
		"\t.short ext@h\n"
		"\t.short ext@ha\n"
		"\t.long ext-.\n"
		"\t.short ext-.\n";
	static const char *const lines_64[] = {
		"reloc .rela.data offset=0x0 type=R_PPC64_ADDR64(38) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x8 type=R_PPC64_ADDR32(1) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0xc type=R_PPC64_ADDR32(1) symbol=\"ext\" addend=8",
		"reloc .rela.data offset=0x10 type=R_PPC64_ADDR16(3) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x12 type=R_PPC64_ADDR16_LO(4) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x14 type=R_PPC64_ADDR16_HI(5) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x16 type=R_PPC64_ADDR16_HA(6) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x18 type=R_PPC64_ADDR16_HIGHER(39) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x1a type=R_PPC64_ADDR16_HIGHERA(40) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x1c type=R_PPC64_ADDR16_HIGHEST(41) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x1e type=R_PPC64_ADDR16_HIGHESTA(42) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x20 type=R_PPC64_REL64(44) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x28 type=R_PPC64_REL32(26) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x2c type=R_PPC64_REL16(249) symbol=\"ext\" addend=0"
	};
	static const char *const lines_32[] = {
		"reloc .rela.data offset=0x0 type=R_PPC_ADDR32(1) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x4 type=R_PPC_ADDR32(1) symbol=\"ext\" addend=8",
		"reloc .rela.data offset=0x8 type=R_PPC_ADDR16(3) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0xa type=R_PPC_ADDR16_LO(4) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0xc type=R_PPC_ADDR16_HI(5) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0xe type=R_PPC_ADDR16_HA(6) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x10 type=R_PPC_REL32(26) symbol=\"ext\" addend=0",
		"reloc .rela.data offset=0x14 type=R_PPC_REL16(249) symbol=\"ext\" addend=0"
	};
	struct zc_obj obj;
	struct zc_buf dump;
	size_t index;
	int status;
	int dump_status;

	/* The 64-bit target. */
	work_setup();
	status = assemble_text(&zc_target_ppc64, "data64.s", source_64, strlen(source_64), "data64.o", &obj);
	if (status == 0) {
		dump_status = run_dump("data64.o", NULL, &dump);
		CHECK_I64(dump_status, 0);
		for (index = 0; index < ZC_COUNTOF(lines_64); index++)
			CHECK(dump_has(&dump, lines_64[index]));
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), ZC_COUNTOF(lines_64));
		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}

	/* The 32-bit target. */
	status = assemble_text(&zc_target_ppc32, "data32.s", source_32, strlen(source_32), "data32.o", &obj);
	if (status == 0) {
		dump_status = run_dump("data32.o", NULL, &dump);
		CHECK_I64(dump_status, 0);
		for (index = 0; index < ZC_COUNTOF(lines_32); index++)
			CHECK(dump_has(&dump, lines_32[index]));
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), ZC_COUNTOF(lines_32));
		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}

	/* A doubleword has no relocation in the 32-bit target, nor has a 64-bit-only half or a distance of 8 bytes. */
	CHECK(assemble_refused(&zc_target_ppc32, "\t.data\n\t.quad ext\n") >= 1);
	CHECK(assemble_refused(&zc_target_ppc32, "\t.data\n\t.short ext@higher\n") >= 1);
	CHECK(assemble_refused(&zc_target_ppc32, "\t.data\n\t.quad ext-.\n") >= 1);

	/* A modifier on a distance, and an unknown modifier, are refused in both targets. */
	CHECK(assemble_refused(&zc_target_ppc64, "\t.data\n\t.short ext@l-.\n") >= 1);
	CHECK(assemble_refused(&zc_target_ppc64, "\t.data\n\t.long ext@bogus\n") >= 1);
}

/*
 * Checks the padding of sections: a code section is padded with the trap word of the architecture, a data section
 * with zero bytes, and the alignment of the section is the largest asked.
 *
 * nop (60 00 00 00, ori 0,0,0) is at 0, .balign 16 pads to 16 with three trap words (tw 31,0,0 is 7F E0 00 08),
 * the second no-operation is at 16 and .p2align 3 pads to 24 with one more.  The data is 1 at 0, then three zero
 * bytes to 4, then 2.
 */
static void
test_padding(void)
{
	static const char source[] =
		"\t.text\n"
		"\tnop\n"
		"\t.balign 16\n"
		"\tnop\n"
		"\t.p2align 3\n"
		"\t.data\n"
		"\t.byte 1\n"
		"\t.balign 4\n"
		"\t.byte 2\n";
	static const unsigned char expected_text[] = {
		0x60, 0x00, 0x00, 0x00,
		TRAP_WORD_0, TRAP_WORD_1, TRAP_WORD_2, TRAP_WORD_3,
		TRAP_WORD_0, TRAP_WORD_1, TRAP_WORD_2, TRAP_WORD_3,
		TRAP_WORD_0, TRAP_WORD_1, TRAP_WORD_2, TRAP_WORD_3,
		0x60, 0x00, 0x00, 0x00,
		TRAP_WORD_0, TRAP_WORD_1, TRAP_WORD_2, TRAP_WORD_3
	};
	static const unsigned char expected_data[] = {
		0x01, 0x00, 0x00, 0x00,
		0x02
	};
	const struct zc_target *target;
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *section;
	uint32_t index;
	size_t mode;
	int status;
	int dump_status;

	/* Each target in turn. */
	for (mode = 0; mode < 2; mode++) {
		target = &zc_target_ppc32;
		if (mode == 1)
			target = &zc_target_ppc64;

		/* Assembles the source; the object needs no relocation. */
		work_setup();
		status = assemble_text(target, "padding.s", source, strlen(source), "padding.o", &obj);
		if (status != 0)
			return;
		dump_status = run_dump("padding.o", NULL, &dump);
		CHECK_I64(dump_status, 0);

		/* The code section is padded with trap words. */
		index = zc_obj_find_section(&obj, ".text");
		CHECK(index != ZC_OBJ_NONE);
		if (index != ZC_OBJ_NONE) {
			section = zc_obj_section_at(&obj, index);
			CHECK_U64(section->data.length, sizeof(expected_text));
			if (section->data.length == sizeof(expected_text))
				CHECK_MEM(section->data.data, expected_text, sizeof(expected_text));
		}

		/* The data section is padded with zero bytes. */
		index = zc_obj_find_section(&obj, ".data");
		CHECK(index != ZC_OBJ_NONE);
		if (index != ZC_OBJ_NONE) {
			section = zc_obj_section_at(&obj, index);
			CHECK_U64(section->data.length, sizeof(expected_data));
			if (section->data.length == sizeof(expected_data))
				CHECK_MEM(section->data.data, expected_data, sizeof(expected_data));
		}

		/* The sections are as aligned as the directives asked: 16 for the code, 4 for the data. */
		CHECK_U64(count_lines(&dump, "section ", ".text type=PROGBITS flags=AX addr=0x0 size=0x18 align=16 ", NULL), 1);
		CHECK_U64(count_lines(&dump, "section ", ".data type=PROGBITS flags=WA addr=0x0 size=0x5 align=4 ", NULL), 1);
		CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 0);

		zc_buf_free(&dump);
		zc_obj_free(&obj);
	}
}

/* Checks crt0 of the 64-bit target. */
static void
test_crt0_ppc64(void)
{
	check_file(&file_crt0_64, "crt0-64.o");
}

/* Checks crt1 of the 64-bit target. */
static void
test_crt1_ppc64(void)
{
	check_file(&file_crt1_64, "crt1-64.o");
}

/* Checks the system call file of the 64-bit target. */
static void
test_syscall_ppc64(void)
{
	check_file(&file_syscall_64, "syscall-64.o");
}

/* Checks the runtime linker's entry of the 64-bit target. */
static void
test_entry_ppc64(void)
{
	check_file(&file_entry_64, "entry-64.o");
}

/* Checks crt0 of the 32-bit target. */
static void
test_crt0_ppc32(void)
{
	check_file(&file_crt0_32, "crt0-32.o");
}

/* Checks crt1 of the 32-bit target. */
static void
test_crt1_ppc32(void)
{
	check_file(&file_crt1_32, "crt1-32.o");
}

/* Checks the system call file of the 32-bit target. */
static void
test_syscall_ppc32(void)
{
	check_file(&file_syscall_32, "syscall-32.o");
}

/* Checks the runtime linker's entry of the 32-bit target. */
static void
test_entry_ppc32(void)
{
	check_file(&file_entry_32, "entry-32.o");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_crt0_ppc64();
	test_crt1_ppc64();
	test_syscall_ppc64();
	test_entry_ppc64();
	test_crt0_ppc32();
	test_crt1_ppc32();
	test_syscall_ppc32();
	test_entry_ppc32();
	test_abiversion();
	test_localentry();
	test_half_relocations();
	test_local_got_relocations();
	test_folded_half_differences();
	test_data_relocations();
	test_padding();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_ppc_tree");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
