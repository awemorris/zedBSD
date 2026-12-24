/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree's i386 .S files through the preprocessor and the assembler, checked with the independent decoder.
 *
 * Each file is preprocessed as the tree's build does it (-I include
 * -DHAL_ARCH_I386 -DKERN_USER_ABI_ILP32, in the assembler mode), assembled,
 * written as an ELF object and read back.  Each code section is then decoded
 * one instruction at a time by the decoder written from the instruction set
 * reference (tests/i386dec.c) and compared with the instruction list copied
 * by hand from the source; branch targets are checked against the offsets the
 * decoder found, not against the assembler's own labels.  The symbol table,
 * the group of the one COMDAT section and the relocations are read by the
 * independent ELF dump (tests/elfdump.c).  The encodings are not known to the
 * test: only the decoder's reading of the bytes and the lengths it found.
 *
 * The relocations of an i386 object are REL: the addend is the value left in
 * the field.  A call to a symbol leaves -4 in its field (the field is the
 * last four bytes of the instruction), which the decoder reads as a branch
 * to the byte after the opcode, ".+1"; the field of the global offset table
 * relocation holds the distance from the start of the instruction to the
 * field, 2.
 *
 * The rest of the tests exercise the assembler's i386 hooks directly: the
 * relocations of data directives and instruction operands with a modifier,
 * the .code32, .code16 and .code16gcc directives, and the padding of a code section.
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
#include "tests/i386dec.h"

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
#define ROW_MAX 128

/* The longest text the tests keep of one instruction. */
#define TEXT_MAX 128

/* The byte the assembler pads a code section with: the one-byte no-operation of the instruction set reference. */
#define NOP_BYTE 0x90

/*
 * One instruction of a listed function, as the source says it.
 *
 * A branch row names only the mnemonic, and says which row the branch goes
 * to: its displacement is checked against the offsets the decoder found.  A
 * row with a relocation symbol is an instruction whose 32-bit field is left
 * for the linker; the relocation sits reloc_field bytes after the start of
 * the instruction, and the row's text shows the value the assembler left in
 * the field.
 */
struct tree_row {
	const char *text;		/* the decoder's text of the instruction, or the mnemonic of a branch */
	int branch_row;			/* row the branch goes to (of the same function, or of the one the function names), or -1 */
	const char *reloc_symbol;	/* the symbol the relocation on this instruction names, or NULL */
	const char *reloc_type;		/* the relocation's name and number as the ELF dump prints them */
	unsigned reloc_field;		/* bytes from the start of the instruction to the relocated field */
};

/*
 * One function of a section: its name, its visibility, and its instructions.
 *
 * The function starts at its first instruction (after any padding the source
 * asks for with .balign) and ends after its last instruction.
 */
struct tree_function {
	const char *name;
	unsigned visibility;
	unsigned align;			/* the alignment the source asks for before the function, 0 for none */
	int branch_function;		/* the function of the section a branch row goes to, or -1 for this one */
	const struct tree_row *rows;
	size_t row_count;
};

/*
 * One code section of an object: its name and flags as the ELF dump prints
 * them, its alignment, and its functions in the order the source defines them.
 */
struct tree_section {
	const char *name;
	const char *flags;
	unsigned align;
	const struct tree_function *functions;
	size_t function_count;
};

/*
 * What an object is expected to hold: the file it comes from, its code
 * sections, the symbols it uses and does not define, and the signature of its
 * COMDAT group (NULL when it has none).
 */
struct tree_file {
	const char *path;
	const struct tree_section *sections;
	size_t section_count;
	const char *const *undefined;
	size_t undefined_count;
	const char *group_signature;
};

/*
 * The start of the program of the C runtime start file crt0: the frame
 * pointer is cleared, argc, argv and envp are read off the stack, the library
 * is initialized and main is called twice over the same arguments, then exit.
 * The label 1 is the row of the jump, and "jmp 1b" goes back to it.
 */
static const struct tree_row rows_start_crt0[] = {
	{ "xorl %ebp, %ebp", -1, NULL, NULL, 0 },
	{ "movl %esp, %ebx", -1, NULL, NULL, 0 },
	{ "movl (%ebx), %eax", -1, NULL, NULL, 0 },
	{ "leal 4(%ebx), %ecx", -1, NULL, NULL, 0 },
	{ "leal 8(%ebx,%eax,4), %edx", -1, NULL, NULL, 0 },
	{ "pushl %edx", -1, NULL, NULL, 0 },
	{ "pushl %ecx", -1, NULL, NULL, 0 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "__libc_init", "R_386_PC32(2)", 1 },
	{ "addl $12, %esp", -1, NULL, NULL, 0 },
	{ "movl (%ebx), %eax", -1, NULL, NULL, 0 },
	{ "leal 4(%ebx), %ecx", -1, NULL, NULL, 0 },
	{ "leal 8(%ebx,%eax,4), %edx", -1, NULL, NULL, 0 },
	{ "pushl %edx", -1, NULL, NULL, 0 },
	{ "pushl %ecx", -1, NULL, NULL, 0 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "main", "R_386_PC32(2)", 1 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "exit", "R_386_PC32(2)", 1 },
	{ "jmp", 19, NULL, NULL, 0 }
};

/*
 * The start of the program of crt1, which reaches the library through the
 * global offset table: the base of the table is made with a call to the
 * COMDAT thunk and an add of the table's address, and the two calls into the
 * library go through the procedure linkage table.  The source brackets the
 * function with unwind directives that produce no code.
 */
static const struct tree_row rows_start_crt1[] = {
	{ "xorl %ebp, %ebp", -1, NULL, NULL, 0 },
	{ "movl %esp, %esi", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "__x86.get_pc_thunk.bx", "R_386_PC32(2)", 1 },
	{ "addl $2, %ebx", -1, "_GLOBAL_OFFSET_TABLE_", "R_386_GOTPC(10)", 2 },
	{ "movl (%esi), %eax", -1, NULL, NULL, 0 },
	{ "leal 4(%esi), %ecx", -1, NULL, NULL, 0 },
	{ "leal 8(%esi,%eax,4), %edx", -1, NULL, NULL, 0 },
	{ "pushl %edx", -1, NULL, NULL, 0 },
	{ "pushl %ecx", -1, NULL, NULL, 0 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "__libc_init", "R_386_PLT32(4)", 1 },
	{ "addl $12, %esp", -1, NULL, NULL, 0 },
	{ "movl (%esi), %eax", -1, NULL, NULL, 0 },
	{ "leal 4(%esi), %ecx", -1, NULL, NULL, 0 },
	{ "leal 8(%esi,%eax,4), %edx", -1, NULL, NULL, 0 },
	{ "pushl %edx", -1, NULL, NULL, 0 },
	{ "pushl %ecx", -1, NULL, NULL, 0 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "main", "R_386_PC32(2)", 1 },
	{ "addl $12, %esp", -1, NULL, NULL, 0 },
	{ "pushl %eax", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "exit", "R_386_PLT32(4)", 1 },
	{ "jmp", 22, NULL, NULL, 0 }
};

/*
 * The thunk crt1 shares through its COMDAT group: it loads its own return
 * address, the address of the instruction after the call, into ebx.
 */
static const struct tree_row rows_pc_thunk[] = {
	{ "movl (%esp), %ebx", -1, NULL, NULL, 0 },
	{ "ret", -1, NULL, NULL, 0 }
};

/*
 * The system call with six arguments: the four registers the kernel
 * expects preserved are saved, the system call number and arguments are
 * loaded from the stack (the return address and the four saved registers
 * come first, 20 bytes), the interrupt gate 0xc2 is entered and the registers
 * are restored.
 */
static const struct tree_row rows_syscall6[] = {
	{ "pushl %ebp", -1, NULL, NULL, 0 },
	{ "pushl %edi", -1, NULL, NULL, 0 },
	{ "pushl %esi", -1, NULL, NULL, 0 },
	{ "pushl %ebx", -1, NULL, NULL, 0 },
	{ "movl 20(%esp), %eax", -1, NULL, NULL, 0 },
	{ "movl 24(%esp), %ebx", -1, NULL, NULL, 0 },
	{ "movl 28(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "movl 32(%esp), %edx", -1, NULL, NULL, 0 },
	{ "movl 36(%esp), %esi", -1, NULL, NULL, 0 },
	{ "movl 40(%esp), %edi", -1, NULL, NULL, 0 },
	{ "movl 44(%esp), %ebp", -1, NULL, NULL, 0 },
	{ "int $194", -1, NULL, NULL, 0 },
	{ "popl %ebx", -1, NULL, NULL, 0 },
	{ "popl %esi", -1, NULL, NULL, 0 },
	{ "popl %edi", -1, NULL, NULL, 0 },
	{ "popl %ebp", -1, NULL, NULL, 0 },
	{ "ret", -1, NULL, NULL, 0 }
};

/*
 * The child-starting routine: four callee-saved registers are saved and the
 * arguments are kept in esi, edi and ebp, the vfork system call is made, the
 * child (eax zero) switches stacks and calls the entry routine, the parent
 * (the label 1, the row of popl %edi) restores the registers.
 */
static const struct tree_row rows_vfork_spawn[] = {
	{ "pushl %ebp", -1, NULL, NULL, 0 },
	{ "pushl %ebx", -1, NULL, NULL, 0 },
	{ "pushl %esi", -1, NULL, NULL, 0 },
	{ "pushl %edi", -1, NULL, NULL, 0 },
	{ "movl 20(%esp), %esi", -1, NULL, NULL, 0 },
	{ "movl 24(%esp), %edi", -1, NULL, NULL, 0 },
	{ "movl 28(%esp), %ebp", -1, NULL, NULL, 0 },
	{ "movl $169, %eax", -1, NULL, NULL, 0 },
	{ "int $194", -1, NULL, NULL, 0 },
	{ "testl %eax, %eax", -1, NULL, NULL, 0 },
	{ "jne", 21, NULL, NULL, 0 },
	{ "movl %ebp, %esp", -1, NULL, NULL, 0 },
	{ "andl $-16, %esp", -1, NULL, NULL, 0 },
	{ "xorl %ebp, %ebp", -1, NULL, NULL, 0 },
	{ "subl $12, %esp", -1, NULL, NULL, 0 },
	{ "pushl %edi", -1, NULL, NULL, 0 },
	{ "call *%esi", -1, NULL, NULL, 0 },
	{ "movl $1, %eax", -1, NULL, NULL, 0 },
	{ "movl $127, %ebx", -1, NULL, NULL, 0 },
	{ "int $194", -1, NULL, NULL, 0 },
	{ "ud2", -1, NULL, NULL, 0 },
	{ "popl %edi", -1, NULL, NULL, 0 },
	{ "popl %esi", -1, NULL, NULL, 0 },
	{ "popl %ebx", -1, NULL, NULL, 0 },
	{ "popl %ebp", -1, NULL, NULL, 0 },
	{ "ret", -1, NULL, NULL, 0 }
};

/*
 * The signal return stub: the two words the kernel left on the stack (offsets
 * 12 and 8 from the stack pointer, from the HAL's header) go into ebx and ecx,
 * and system call 80 is made through the interrupt gate 0xc2.
 */
static const struct tree_row rows_signal_restorer[] = {
	{ "movl 12(%esp), %ebx", -1, NULL, NULL, 0 },
	{ "movl 8(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "movl $80, %eax", -1, NULL, NULL, 0 },
	{ "int $194", -1, NULL, NULL, 0 },
	{ "ud2", -1, NULL, NULL, 0 }
};

/*
 * The runtime linker's start: the stack pointer is kept in esi across the
 * call into the linker, which takes it as its one argument, and the program is
 * entered at the address the linker returns.
 */
static const struct tree_row rows_rtld_start[] = {
	{ "xorl %ebp, %ebp", -1, NULL, NULL, 0 },
	{ "movl %esp, %esi", -1, NULL, NULL, 0 },
	{ "pushl %esi", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "rtld_main", "R_386_PC32(2)", 1 },
	{ "addl $4, %esp", -1, NULL, NULL, 0 },
	{ "movl %esi, %esp", -1, NULL, NULL, 0 },
	{ "jmp *%eax", -1, NULL, NULL, 0 }
};

/*
 * The first entry of the setjmp file: it loads the buffer into ecx and a
 * zero mask flag into edx, then jumps into the second entry, at its row 2
 * (the label .Lsave_registers).
 */
static const struct tree_row rows_setjmp[] = {
	{ "movl 4(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "xorl %edx, %edx", -1, NULL, NULL, 0 },
	{ "jmp", 2, NULL, NULL, 0 }
};

/*
 * The second entry of the setjmp file: the callee-saved registers, the stack
 * pointer after the return and the return address go into the buffer, and the
 * C routine that records the mask flag is called with the stack kept 16-byte
 * aligned at the call.
 */
static const struct tree_row rows_sigsetjmp[] = {
	{ "movl 4(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "movl 8(%esp), %edx", -1, NULL, NULL, 0 },
	{ "movl %ebx, (%ecx)", -1, NULL, NULL, 0 },
	{ "movl %esi, 4(%ecx)", -1, NULL, NULL, 0 },
	{ "movl %edi, 8(%ecx)", -1, NULL, NULL, 0 },
	{ "movl %ebp, 12(%ecx)", -1, NULL, NULL, 0 },
	{ "leal 4(%esp), %eax", -1, NULL, NULL, 0 },
	{ "movl %eax, 16(%ecx)", -1, NULL, NULL, 0 },
	{ "movl (%esp), %eax", -1, NULL, NULL, 0 },
	{ "movl %eax, 20(%ecx)", -1, NULL, NULL, 0 },
	{ "subl $4, %esp", -1, NULL, NULL, 0 },
	{ "pushl %edx", -1, NULL, NULL, 0 },
	{ "pushl %ecx", -1, NULL, NULL, 0 },
	{ "call .+1", -1, "__zed_sigsetjmp_save", "R_386_PC32(2)", 1 },
	{ "addl $12, %esp", -1, NULL, NULL, 0 },
	{ "ret", -1, NULL, NULL, 0 }
};

/*
 * The restore routine of the setjmp file: the registers come back from the
 * buffer, the stack pointer is the recorded one, and the jump goes to the
 * recorded return address with the value in eax.
 */
static const struct tree_row rows_jmp_restore[] = {
	{ "movl 4(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "movl 8(%esp), %eax", -1, NULL, NULL, 0 },
	{ "movl (%ecx), %ebx", -1, NULL, NULL, 0 },
	{ "movl 4(%ecx), %esi", -1, NULL, NULL, 0 },
	{ "movl 8(%ecx), %edi", -1, NULL, NULL, 0 },
	{ "movl 12(%ecx), %ebp", -1, NULL, NULL, 0 },
	{ "movl 16(%ecx), %esp", -1, NULL, NULL, 0 },
	{ "jmp *20(%ecx)", -1, NULL, NULL, 0 }
};

/*
 * The resume routine of the setjmp file for the older buffer: the frame
 * pointer and the stack pointer come back from the buffer, and the jump goes
 * to the recorded resume address.
 */
static const struct tree_row rows_compat_jmp_restore[] = {
	{ "movl 4(%esp), %ecx", -1, NULL, NULL, 0 },
	{ "movl (%ecx), %ebp", -1, NULL, NULL, 0 },
	{ "movl 8(%ecx), %esp", -1, NULL, NULL, 0 },
	{ "jmp *4(%ecx)", -1, NULL, NULL, 0 }
};

/* The functions of crt0, in the order the source defines them; only the child-starting routine is hidden. */
static const struct tree_function functions_crt0[] = {
	{ "_start", ZC_STV_DEFAULT, 0, -1, rows_start_crt0, ZC_COUNTOF(rows_start_crt0) },
	{ "__syscall6", ZC_STV_DEFAULT, 0, -1, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, 0, -1, rows_vfork_spawn, ZC_COUNTOF(rows_vfork_spawn) },
	{ "__signal_restorer", ZC_STV_DEFAULT, 0, -1, rows_signal_restorer, ZC_COUNTOF(rows_signal_restorer) }
};

/* The function of crt1's ordinary code section: the entry only. */
static const struct tree_function functions_crt1_text[] = {
	{ "_start", ZC_STV_DEFAULT, 0, -1, rows_start_crt1, ZC_COUNTOF(rows_start_crt1) }
};

/* The function of crt1's COMDAT section: the thunk, hidden. */
static const struct tree_function functions_crt1_thunk[] = {
	{ "__x86.get_pc_thunk.bx", ZC_STV_HIDDEN, 0, -1, rows_pc_thunk, ZC_COUNTOF(rows_pc_thunk) }
};

/* The functions of the system call file; __vfork_spawn is declared hidden there. */
static const struct tree_function functions_syscall[] = {
	{ "__syscall6", ZC_STV_DEFAULT, 0, -1, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, 0, -1, rows_vfork_spawn, ZC_COUNTOF(rows_vfork_spawn) },
	{ "__signal_restorer", ZC_STV_DEFAULT, 0, -1, rows_signal_restorer, ZC_COUNTOF(rows_signal_restorer) }
};

/* The functions of the runtime linker's entry file: its start, and its own system call routine (the same instructions as __syscall6). */
static const struct tree_function functions_entry[] = {
	{ "_rtld_start", ZC_STV_DEFAULT, 0, -1, rows_rtld_start, ZC_COUNTOF(rows_rtld_start) },
	{ "rtld_syscall6", ZC_STV_DEFAULT, 0, -1, rows_syscall6, ZC_COUNTOF(rows_syscall6) }
};

/* The functions of the setjmp file, each started on a 16-byte boundary; the first jumps into the second, and the two restore routines are hidden. */
static const struct tree_function functions_setjmp[] = {
	{ "__zed_setjmp_v2", ZC_STV_DEFAULT, 16, 1, rows_setjmp, ZC_COUNTOF(rows_setjmp) },
	{ "__zed_sigsetjmp_v2", ZC_STV_DEFAULT, 16, -1, rows_sigsetjmp, ZC_COUNTOF(rows_sigsetjmp) },
	{ "__zed_jmp_restore", ZC_STV_HIDDEN, 16, -1, rows_jmp_restore, ZC_COUNTOF(rows_jmp_restore) },
	{ "__zed_compat_jmp_restore", ZC_STV_HIDDEN, 16, -1, rows_compat_jmp_restore, ZC_COUNTOF(rows_compat_jmp_restore) }
};

/* The code sections of each object: the ordinary one (a 16-byte one for the setjmp file) and crt1's COMDAT section. */
static const struct tree_section sections_crt0[] = {
	{ ".text", "AX", 1, functions_crt0, ZC_COUNTOF(functions_crt0) }
};
static const struct tree_section sections_crt1[] = {
	{ ".text", "AX", 1, functions_crt1_text, ZC_COUNTOF(functions_crt1_text) },
	{ ".text.__x86.get_pc_thunk.bx", "AXG", 1, functions_crt1_thunk, ZC_COUNTOF(functions_crt1_thunk) }
};
static const struct tree_section sections_syscall[] = {
	{ ".text", "AX", 1, functions_syscall, ZC_COUNTOF(functions_syscall) }
};
static const struct tree_section sections_entry[] = {
	{ ".text", "AX", 1, functions_entry, ZC_COUNTOF(functions_entry) }
};
static const struct tree_section sections_setjmp[] = {
	{ ".text", "AX", 16, functions_setjmp, ZC_COUNTOF(functions_setjmp) }
};

/* The symbols each object uses and does not define. */
static const char *const undefined_crt0[] = { "__libc_init", "main", "exit" };
static const char *const undefined_crt1[] = { "_GLOBAL_OFFSET_TABLE_", "__libc_init", "main", "exit" };
static const char *const undefined_syscall[] = { "" };
static const char *const undefined_entry[] = { "rtld_main" };
static const char *const undefined_setjmp[] = { "__zed_sigsetjmp_save" };

/* The objects the tests check: what each .S file must assemble to. */
static const struct tree_file file_crt0 = {
	"src/libc/crt/crt0-i386.S",
	sections_crt0, ZC_COUNTOF(sections_crt0),
	undefined_crt0, ZC_COUNTOF(undefined_crt0),
	NULL
};
static const struct tree_file file_crt1 = {
	"src/libc/crt/crt1-i386.S",
	sections_crt1, ZC_COUNTOF(sections_crt1),
	undefined_crt1, ZC_COUNTOF(undefined_crt1),
	"__x86.get_pc_thunk.bx"
};
static const struct tree_file file_syscall = {
	"src/libc/syscall-i386.S",
	sections_syscall, ZC_COUNTOF(sections_syscall),
	undefined_syscall, 0,
	NULL
};
static const struct tree_file file_entry = {
	"src/rtld/entry-i386.S",
	sections_entry, ZC_COUNTOF(sections_entry),
	undefined_entry, ZC_COUNTOF(undefined_entry),
	NULL
};
static const struct tree_file file_setjmp = {
	"src/libc/setjmp-i386.S",
	sections_setjmp, ZC_COUNTOF(sections_setjmp),
	undefined_setjmp, ZC_COUNTOF(undefined_setjmp),
	NULL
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
	strcpy(work_directory + length, "/zcc-test-as-i386-tree-XXXXXX");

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
 * Assembles source text for i386, writes the object under the working directory as name, and reads it back into obj.
 * Returns 0, or -1 after a diagnostic.  The assembler must have said nothing: no error and no warning.
 */
static int
assemble_text(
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

	/* Assembles the text for i386. */
	zc_diag_init(&diag, "test_as_i386_tree", stderr);
	zc_obj_init(&built, &zc_target_i386);
	status = as_assemble(source_name, text, length, &zc_target_i386, &built, &diag);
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
	status = zc_elf_read(image.data, image.length, name, &zc_target_i386, obj, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in the file and in obj. */
	return 0;
}

/*
 * Assembles source text for i386 that must be refused, and returns how many errors the assembler reported.
 *
 * The assembler's messages go to a null stream: the tests look at the count only.
 */
static unsigned
assemble_refused(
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
	zc_diag_init(&diag, "test_as_i386_tree", quiet);
	zc_obj_init(&built, &zc_target_i386);
	status = as_assemble("refused.s", text, strlen(text), &zc_target_i386, &built, &diag);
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
	const char *relative,
	const char *name,
	struct zc_obj *obj)
{
	struct pp_options options;
	struct pp_define defines[2];
	struct pp_state *pp;
	struct zc_diag diag;
	struct zc_buf text;
	char *directory;
	char *root;
	char *path;
	char *include_directory;
	const char **entry;
	int status;

	/* The tree's root is five directories above this test's directory. */
	directory = zc_path_dirname(__FILE__);
	root = zc_path_join(directory, "../../../../..");
	path = zc_path_join(root, relative);
	include_directory = zc_path_join(root, "include");
	free(directory);

	/* The preprocessor is set up as the build's flags say: the tree's include directory, the two macros, no host headers. */
	zc_diag_init(&diag, "test_as_i386_tree", stderr);
	pp_options_init(&options, &zc_target_i386);
	options.assembler = 1;
	options.no_standard_includes = 1;
	entry = zc_vec_push(&options.include_dirs);
	*entry = include_directory;
	defines[0].undefine = 0;
	defines[0].text = "HAL_ARCH_I386";
	defines[1].undefine = 0;
	defines[1].text = "KERN_USER_ABI_ILP32";
	*(struct pp_define *)zc_vec_push(&options.defines) = defines[0];
	*(struct pp_define *)zc_vec_push(&options.defines) = defines[1];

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

	/* Assembles the text for i386, writes the object and reads it back. */
	status = assemble_text(relative, (const char *)text.data, text.length, name, obj);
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
 * Checks one code section: the rows against the decoder, the padding, the branches, the section and symbol
 * lines of the dump, and the relocations of the rows.
 *
 * The code is decoded instruction by instruction and compared with the listed rows; the symbol values and sizes
 * follow from the offsets the decoder found, and a relocation sits where the row says, in the field after
 * the opcode bytes.  Returns the number of relocations the rows list.
 */
static size_t
check_section(
	const struct zc_obj *obj,
	const struct zc_buf *dump,
	const struct tree_section *section)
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
	size_t padding;
	unsigned inst_length;
	char actual[TEXT_MAX];
	char mnemonic[TEXT_MAX];
	char expected[512];
	char *tab;
	long displacement;
	int status;
	int count;
	const char *visibility;
	char reloc_section_name[TEXT_MAX];

	/* The code is in a section that is allocated and executable. */
	reloc_count = 0;
	code_index = zc_obj_find_section(obj, section->name);
	CHECK(code_index != ZC_OBJ_NONE);
	if (code_index == ZC_OBJ_NONE)
		return 0;
	code = zc_obj_section_at(obj, code_index);
	if (strcmp(section->flags, "AXG") == 0)
		CHECK_U64(code->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR | ZC_SHF_GROUP);
	else
		CHECK_U64(code->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);

	/* The dump numbers the section. */
	section_number = dump_section_index(dump, section->name);
	CHECK(section_number != 0);

	/* Decodes the listed rows one after another, function by function, and compares each with its source text. */
	offset = 0;
	global_row = 0;
	for (function_index = 0; function_index < section->function_count; function_index++) {
		function = &section->functions[function_index];
		function_first[function_index] = global_row;

		/* The source's .balign pads with the one-byte no-operation up to the boundary. */
		if (function->align != 0) {
			padding = (function->align - offset % function->align) % function->align;
			while (padding > 0) {
				CHECK(offset < code->data.length);
				if (offset < code->data.length)
					CHECK_U64(code->data.data[offset], NOP_BYTE);
				offset++;
				padding--;
			}
		}

		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			CHECK(global_row < ROW_MAX);
			if (global_row >= ROW_MAX)
				break;
			starts[global_row] = offset;

			/* Decodes the instruction at this offset; an instruction past the end of the section is a failure. */
			status = -1;
			inst_length = 0;
			if (offset < code->data.length)
				status = i386dec_decode(code->data.data + offset, code->data.length - offset, actual, sizeof(actual), &inst_length);
			CHECK_I64(status, 0);
			if (status != 0)
				return reloc_count;

			/* The decoder separates the mnemonic from the operands with a tab; the rows use a space. */
			tab = strchr(actual, '\t');
			if (tab != NULL)
				*tab = ' ';

			/* A branch row names the mnemonic only (the target is checked below); any other row is the whole text. */
			if (row->branch_row >= 0) {
				count = sscanf(actual, "%127s .%ld", mnemonic, &displacement);
				CHECK_I64(count, 2);
				CHECK_STR(mnemonic, row->text);
			} else {
				CHECK_STR(actual, row->text);
			}
			if (row->reloc_symbol != NULL)
				reloc_count++;

			offset += inst_length;
			global_row++;
		}
		function_end[function_index] = offset;
	}
	row_total = global_row;

	/* The rows cover the whole section, nothing is left over. */
	CHECK_U64(offset, code->data.length);
	CHECK_U64(code->size, offset);

	/* A branch goes to the start of its target row: the decoder's target is counted from the start of the branch. */
	global_row = 0;
	for (function_index = 0; function_index < section->function_count; function_index++) {
		function = &section->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->branch_row >= 0 && global_row < row_total) {
				if (function->branch_function >= 0)
					target_row = function_first[function->branch_function] + (size_t)row->branch_row;
				else
					target_row = function_first[function_index] + (size_t)row->branch_row;
				status = i386dec_decode(code->data.data + starts[global_row], code->data.length - starts[global_row], actual, sizeof(actual), &inst_length);
				CHECK_I64(status, 0);
				count = sscanf(actual, "%127s .%ld", mnemonic, &displacement);
				CHECK_I64(count, 2);
				CHECK_I64((long)starts[global_row] + displacement, (long)starts[target_row]);
			}
			global_row++;
		}
	}

	/* The dump's line of the code section: its size is as long as the rows say, and its alignment is the source's. */
	sprintf(expected, "%s type=PROGBITS flags=%s addr=0x0 size=0x%lx align=%u ",
		section->name, section->flags, (unsigned long)offset, section->align);
	CHECK_U64(count_lines(dump, "section ", expected, NULL), 1);

	/* Each function is a global function symbol from its first row to its last, with its visibility. */
	for (function_index = 0; function_index < section->function_count; function_index++) {
		function = &section->functions[function_index];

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

	/* The relocations are in the section named for this one; they sit reloc_field bytes into the instruction, and the symbol and type are the row's. */
	strcpy(reloc_section_name, ".rel");
	strcat(reloc_section_name, section->name);
	global_row = 0;
	for (function_index = 0; function_index < section->function_count; function_index++) {
		function = &section->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->reloc_symbol != NULL) {
				sprintf(expected, "reloc %s offset=0x%lx type=%s symbol=\"%s\"",
					reloc_section_name,
					(unsigned long)(starts[global_row] + row->reloc_field),
					row->reloc_type,
					row->reloc_symbol);
				CHECK(dump_has(dump, expected));
			}
			global_row++;
		}
	}

	/* Reports how many relocations the rows list. */
	return reloc_count;
}

/*
 * Checks one object against its expected sections, functions, symbols, group and relocations.
 */
static void
check_file(
	const struct tree_file *file,
	const char *object_name)
{
	struct zc_obj obj;
	struct zc_buf dump;
	struct zc_buf group_dump;
	size_t section_index;
	size_t function_total;
	size_t reloc_total;
	size_t row_index;
	unsigned member_number;
	unsigned signature_number;
	unsigned group_dump_status;
	int status;
	int dump_status;
	char expected[512];

	/* Preprocesses, assembles and reads the object back. */
	work_setup();
	status = assemble_tree_file(file->path, object_name, &obj);
	if (status != 0)
		return;

	/* Reads the object with the independent dump. */
	dump_status = run_dump(object_name, NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The object is an ELF 32-bit little-endian relocatable file for the Intel 80386 (machine number 3). */
	CHECK(dump_has(&dump, "header class=32 data=lsb version=1 type=REL machine=3 "));

	/* Each code section is checked in turn. */
	function_total = 0;
	reloc_total = 0;
	for (section_index = 0; section_index < file->section_count; section_index++) {
		reloc_total += check_section(&obj, &dump, &file->sections[section_index]);
		function_total += file->sections[section_index].function_count;
	}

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

	/* Those are the only relocations: the labels 1b, 1f and .Lsave_registers were resolved inside the object. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), reloc_total);

	/*
	 * A COMDAT group: one group section whose info is the signature's symbol and whose words are the COMDAT
	 * flag and the number of the member section.  An object without one has no group section.
	 */
	if (file->group_signature == NULL) {
		CHECK_U64(count_lines(&dump, "section ", "type=GROUP", NULL), 0);
	} else {
		CHECK_U64(count_lines(&dump, "section ", "type=GROUP", NULL), 1);
		signature_number = dump_symbol_index(&dump, file->group_signature);
		CHECK(signature_number != 0);
		member_number = dump_section_index(&dump, file->sections[file->section_count - 1].name);
		CHECK(member_number != 0);
		sprintf(expected, ".group type=GROUP flags=0 addr=0x0 size=0x8 align=4 link=%u info=%u entsize=4",
			dump_section_index(&dump, ".symtab"), signature_number);
		CHECK_U64(count_lines(&dump, "section ", expected, NULL), 1);
		group_dump_status = (unsigned)run_dump(object_name, ".group", &group_dump);
		CHECK_U64(group_dump_status, 0);
		sprintf(expected, "hex .group 0000: 01 00 00 00 %02x 00 00 00", member_number);
		CHECK(dump_has(&group_dump, expected));
		zc_buf_free(&group_dump);
	}

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Checks the relocations of the data directives, whose type depends on the directive's size, on whether the
 * value is relative to the place, and on a modifier.
 *
 * The offsets follow from the sizes: .long 4 bytes at 0 and 4, .short 2 at 8, .byte 1 at 10, the symbol's
 * distance from the place as a .long at 11, a .short at 15 and a .byte at 17, and the two offsets from the
 * table at 18 and 22.  The
 * addend of a REL relocation is the value left in the field: the constant of the expression (a 4-byte
 * little-endian 8 for the +8), and zero for the PC-relative one (the symbol less the place is the
 * relocation's own formula).
 */
static void
test_data_relocations(void)
{
	static const char source[] =
		"\t.data\n"
		"\t.long ext\n"
		"\t.long ext+8\n"
		"\t.short ext\n"
		"\t.byte ext\n"
		"\t.long ext-.\n"
		"\t.short ext-.\n"
		"\t.byte ext-.\n"
		"\t.long ext@GOTOFF\n"
		"\t.long ext@GOTOFF+8\n";
	static const unsigned char expected_bytes[] = {
		0x00, 0x00, 0x00, 0x00,
		0x08, 0x00, 0x00, 0x00,
		0x00, 0x00,
		0x00,
		0x00, 0x00, 0x00, 0x00,
		0x00, 0x00,
		0x00,
		0x00, 0x00, 0x00, 0x00,
		0x08, 0x00, 0x00, 0x00
	};
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *data;
	uint32_t data_index;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("data.s", source, strlen(source), "data.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("data.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The bytes in the section are the values the REL relocations take as their addends. */
	data_index = zc_obj_find_section(&obj, ".data");
	CHECK(data_index != ZC_OBJ_NONE);
	if (data_index != ZC_OBJ_NONE) {
		data = zc_obj_section_at(&obj, data_index);
		CHECK_U64(data->data.length, sizeof(expected_bytes));
		if (data->data.length == sizeof(expected_bytes))
			CHECK_MEM(data->data.data, expected_bytes, sizeof(expected_bytes));
	}

	/* Each directive has the relocation of its size: 32, 32, 16, 8, PC32, PC16, PC8, GOTOFF, GOTOFF. */
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x0 type=R_386_32(1) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x4 type=R_386_32(1) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x8 type=R_386_16(20) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0xa type=R_386_8(22) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0xb type=R_386_PC32(2) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0xf type=R_386_PC16(21) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x11 type=R_386_PC8(23) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x12 type=R_386_GOTOFF(9) symbol=\"ext\""));
	CHECK(dump_has(&dump, "reloc .rel.data offset=0x16 type=R_386_GOTOFF(9) symbol=\"ext\""));

	/* Those nine are all the relocations. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 9);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Checks the data values that have no relocation, and the unknown modifiers and directives: the assembler
 * refuses each, and says so.
 *
 * An 8-byte value has no relocation on this target, nor has a 2-byte offset from the table, nor one relative
 * to the place, nor a value through the procedure linkage table; a modifier the target does not have is unknown, and
 * the 64-bit mode and the Intel syntax are not read.
 */
static void
test_refused_forms(void)
{
	/* An 8-byte value is not an i386 relocation. */
	CHECK(assemble_refused("\t.data\n\t.quad ext\n") >= 1);

	/* A 2-byte offset from the global offset table is not one either. */
	CHECK(assemble_refused("\t.data\n\t.short ext@GOTOFF\n") >= 1);

	/* A data value through the procedure linkage table has no relocation. */
	CHECK(assemble_refused("\t.data\n\t.long ext@PLT\n") >= 1);

	/* An offset from the table is not relative to the place. */
	CHECK(assemble_refused("\t.data\n\t.long ext@GOTOFF-.\n") >= 1);

	/* A modifier the target does not know. */
	CHECK(assemble_refused("\t.data\n\t.long ext@bogus\n") >= 1);

	/* 64-bit code has no 64-bit field that holds a symbol, and the Intel syntax is not supported. */
	CHECK(assemble_refused("\t.code64\n\tmovabsq $ext, %rax\n") >= 1);
	CHECK(assemble_refused("\t.intel_syntax noprefix\n\tnop\n") >= 1);

	/* A 64-bit register is not an i386 operand. */
	CHECK(assemble_refused("\t.text\n\tmovl %rax, %eax\n") >= 1);
}

/*
 * Checks the relocation of an instruction operand with a modifier.
 *
 * The offsets and bytes are from the instruction set reference: movl r/m32,r32 is 8B /r and lea is 8D /r, with
 * the ModRM byte 83 for a 32-bit displacement and ebx as the base (mod 10, reg eax 000, rm ebx 011), so each
 * is 6 bytes with the field at 2; call rel32 is E8 and jmp rel32 is E9, 5 bytes with the field at 1, which
 * the assembler fills with -4 for a symbol; add r/m32,imm32 is 81 /0 with ModRM C3 (mod 11, reg 000, rm ebx),
 * 6 bytes with the field at 2, which the assembler fills with the distance from the start of the instruction
 * to the field, 2; mov imm32,r32 is B8+r, 5 bytes with the field at 1 (the absolute address of the symbol,
 * left as 0).
 */
static void
test_operand_relocations(void)
{
	static const char source[] =
		"\t.code32\n"
		"\t.text\n"
		"\tmovl sym@GOT(%ebx), %eax\n"
		"\tleal sym@GOTOFF(%ebx), %eax\n"
		"\tcall sym@PLT\n"
		"\tcall sym\n"
		"\tjmp sym\n"
		"\taddl $_GLOBAL_OFFSET_TABLE_, %ebx\n"
		"\tmovl $sym, %eax\n";
	static const unsigned char expected_bytes[] = {
		0x8b, 0x83, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x83, 0x00, 0x00, 0x00, 0x00,
		0xe8, 0xfc, 0xff, 0xff, 0xff,
		0xe8, 0xfc, 0xff, 0xff, 0xff,
		0xe9, 0xfc, 0xff, 0xff, 0xff,
		0x81, 0xc3, 0x02, 0x00, 0x00, 0x00,
		0xb8, 0x00, 0x00, 0x00, 0x00
	};
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *text;
	uint32_t text_index;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("operands.s", source, strlen(source), "operands.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("operands.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The bytes are those of the instruction set reference. */
	text_index = zc_obj_find_section(&obj, ".text");
	CHECK(text_index != ZC_OBJ_NONE);
	if (text_index != ZC_OBJ_NONE) {
		text = zc_obj_section_at(&obj, text_index);
		CHECK_U64(text->data.length, sizeof(expected_bytes));
		if (text->data.length == sizeof(expected_bytes))
			CHECK_MEM(text->data.data, expected_bytes, sizeof(expected_bytes));
	}

	/* The relocations of the seven instructions: the global offset table slot, the offset from the table, the procedure linkage table, the PC-relative ones, the table's own address, and an absolute address. */
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x2 type=R_386_GOT32(3) symbol=\"sym\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x8 type=R_386_GOTOFF(9) symbol=\"sym\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0xd type=R_386_PLT32(4) symbol=\"sym\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x12 type=R_386_PC32(2) symbol=\"sym\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x17 type=R_386_PC32(2) symbol=\"sym\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x1d type=R_386_GOTPC(10) symbol=\"_GLOBAL_OFFSET_TABLE_\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x22 type=R_386_32(1) symbol=\"sym\""));

	/* Those seven are all the relocations. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 7);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/* Checks that @GOT of a label of the object names the label, as the linker makes one slot per symbol, and that @GOTOFF goes through the section. */
static void
test_local_got_relocations(void)
{
	static const char source[] =
		"\t.data\n"
		"\t.long 1\n"
		".Lx:\t.long 2\n"
		"loc:\t.long 3\n"
		"\t.text\n"
		"\tmovl .Lx@GOT(%ebx), %eax\n"
		"\tmovl loc@GOT(%ebx), %eax\n"
		"\tcall *.Lx@GOT(%ebx)\n"
		"\tleal .Lx@GOTOFF(%ebx), %eax\n";
	static const unsigned char expected_bytes[] = {
		0x8b, 0x83, 0x00, 0x00, 0x00, 0x00,
		0x8b, 0x83, 0x00, 0x00, 0x00, 0x00,
		0xff, 0x93, 0x00, 0x00, 0x00, 0x00,
		0x8d, 0x83, 0x04, 0x00, 0x00, 0x00
	};
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *text;
	uint32_t text_index;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("localgot.s", source, strlen(source), "localgot.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("localgot.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The addend is in the field: none for the slots, and the offset of the label for the distance from the table. */
	text_index = zc_obj_find_section(&obj, ".text");
	CHECK(text_index != ZC_OBJ_NONE);
	if (text_index != ZC_OBJ_NONE) {
		text = zc_obj_section_at(&obj, text_index);
		CHECK_U64(text->data.length, sizeof(expected_bytes));
		if (text->data.length == sizeof(expected_bytes))
			CHECK_MEM(text->data.data, expected_bytes, sizeof(expected_bytes));
	}

	/* The slots are those of the labels. */
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x2 type=R_386_GOT32(3) symbol=\".Lx\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x8 type=R_386_GOT32(3) symbol=\"loc\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0xe type=R_386_GOT32(3) symbol=\".Lx\""));
	CHECK(dump_has(&dump, "reloc .rel.text offset=0x14 type=R_386_GOTOFF(9) symbol=\".data\""));

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Checks the padding of sections: a code section is padded with the no-operation byte (90 in the instruction set
 * reference), a data section with zero bytes, and the alignment of the section is the largest asked.
 *
 * ret is C3 at 0, then .balign 4 pads to 4 with three no-operations; the 4-byte word follows, then .p2align 3 pads
 * to 8 with three more.  The data is 1 at 0, then three zero bytes to 4, then 2.
 */
static void
test_padding(void)
{
	static const char source[] =
		"\t.code32\n"
		"\t.text\n"
		"\tret\n"
		"\t.balign 4\n"
		"\t.long 0x11223344\n"
		"\tret\n"
		"\t.p2align 3\n"
		"\t.data\n"
		"\t.byte 1\n"
		"\t.balign 4\n"
		"\t.byte 2\n";
	static const unsigned char expected_text[] = {
		0xc3, 0x90, 0x90, 0x90,
		0x44, 0x33, 0x22, 0x11,
		0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
	};
	static const unsigned char expected_data[] = {
		0x01, 0x00, 0x00, 0x00,
		0x02
	};
	struct zc_obj obj;
	struct zc_buf dump;
	const struct zc_obj_section *section;
	uint32_t index;
	int status;
	int dump_status;

	/* Assembles the source; the object needs no relocation. */
	work_setup();
	status = assemble_text("padding.s", source, strlen(source), "padding.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("padding.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The code section is padded with no-operations. */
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

	/* The sections are as aligned as the directives asked: 8 for the code, 4 for the data. */
	CHECK_U64(count_lines(&dump, "section ", ".text type=PROGBITS flags=AX addr=0x0 size=0x10 align=8 ", NULL), 1);
	CHECK_U64(count_lines(&dump, "section ", ".data type=PROGBITS flags=WA addr=0x0 size=0x5 align=4 ", NULL), 1);
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 0);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Checks the .code32 directive: it is accepted and changes nothing, so a source with it assembles to the same
 * bytes as one without, and it may come more than once.
 */
static void
test_code32_directive(void)
{
	static const char with_directive[] =
		"\t.code32\n"
		"\t.text\n"
		"\t.code32\n"
		"\txorl %ebp, %ebp\n"
		"\tret\n";
	static const char without_directive[] =
		"\t.text\n"
		"\txorl %ebp, %ebp\n"
		"\tret\n";
	static const unsigned char expected_bytes[] = {
		0x31, 0xed,
		0xc3
	};
	struct zc_obj first;
	struct zc_obj second;
	const struct zc_obj_section *section;
	uint32_t index;
	int status;

	/* Assembles both sources. */
	work_setup();
	status = assemble_text("code32.s", with_directive, strlen(with_directive), "code32.o", &first);
	if (status != 0)
		return;
	status = assemble_text("nocode32.s", without_directive, strlen(without_directive), "nocode32.o", &second);
	if (status != 0) {
		zc_obj_free(&first);
		return;
	}

	/* Both give xorl %ebp,%ebp (31 /r, ModRM ED: mod 11, reg ebp 101, rm ebp 101) and ret (C3). */
	index = zc_obj_find_section(&first, ".text");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		section = zc_obj_section_at(&first, index);
		CHECK_U64(section->data.length, sizeof(expected_bytes));
		if (section->data.length == sizeof(expected_bytes))
			CHECK_MEM(section->data.data, expected_bytes, sizeof(expected_bytes));
	}
	index = zc_obj_find_section(&second, ".text");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		section = zc_obj_section_at(&second, index);
		CHECK_U64(section->data.length, sizeof(expected_bytes));
		if (section->data.length == sizeof(expected_bytes))
			CHECK_MEM(section->data.data, expected_bytes, sizeof(expected_bytes));
	}

	zc_obj_free(&first);
	zc_obj_free(&second);
}

/*
 * Checks the .code16 and .code16gcc directives: the mode they set is the one the instructions that follow are
 * written in, until .code32 sets it back.
 *
 * The bytes are from the instruction set reference: movl $1,%eax is B8+r id, and in 16-bit code it takes the
 * operand-size prefix 66; ret is C3, and for the compiler's 16-bit code (.code16gcc) the bare ret is a 32-bit
 * return, 66 C3.
 */
static void
test_code16_directive(void)
{
	static const char source[] =
		"\t.code16\n"
		"\t.text\n"
		"\tmovl $1, %eax\n"
		"\t.code32\n"
		"\tmovl $1, %eax\n"
		"\t.code16gcc\n"
		"\tret\n"
		"\t.code16\n"
		"\tret\n"
		"\t.code32\n"
		"\tret\n";
	static const unsigned char expected_bytes[] = {
		0x66, 0xb8, 0x01, 0x00, 0x00, 0x00,
		0xb8, 0x01, 0x00, 0x00, 0x00,
		0x66, 0xc3,
		0xc3,
		0xc3
	};
	struct zc_obj obj;
	const struct zc_obj_section *section;
	uint32_t index;
	int status;

	/* Assembles the source. */
	work_setup();
	status = assemble_text("code16.s", source, strlen(source), "code16.o", &obj);
	if (status != 0)
		return;

	/* The bytes are as the reference gives them. */
	index = zc_obj_find_section(&obj, ".text");
	CHECK(index != ZC_OBJ_NONE);
	if (index != ZC_OBJ_NONE) {
		section = zc_obj_section_at(&obj, index);
		CHECK_U64(section->data.length, sizeof(expected_bytes));
		if (section->data.length == sizeof(expected_bytes))
			CHECK_MEM(section->data.data, expected_bytes, sizeof(expected_bytes));
	}

	zc_obj_free(&obj);
}

/* Checks crt0 i386. */
static void
test_crt0_i386(void)
{
	check_file(&file_crt0, "crt0.o");
}

/* Checks crt1 i386. */
static void
test_crt1_i386(void)
{
	check_file(&file_crt1, "crt1.o");
}

/* Checks syscall i386. */
static void
test_syscall_i386(void)
{
	check_file(&file_syscall, "syscall.o");
}

/* Checks entry i386. */
static void
test_entry_i386(void)
{
	check_file(&file_entry, "entry.o");
}

/* Checks setjmp i386. */
static void
test_setjmp_i386(void)
{
	check_file(&file_setjmp, "setjmp.o");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_crt0_i386();
	test_crt1_i386();
	test_syscall_i386();
	test_entry_i386();
	test_setjmp_i386();
	test_data_relocations();
	test_refused_forms();
	test_operand_relocations();
	test_local_got_relocations();
	test_padding();
	test_code32_directive();
	test_code16_directive();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_i386_tree");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
