/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree's x86_64 .S files through the preprocessor and the assembler, checked with the independent decoder.
 *
 * Each file is preprocessed as the tree's build does it (-I include
 * -DHAL_ARCH_X86_64 -DKERN_USER_ABI_LP64, in the assembler mode), assembled,
 * written as an ELF object and read back.  The code section is then decoded
 * one instruction at a time by the decoder written from the instruction set
 * reference (tests/x64dec.c) and compared with the instruction list copied by
 * hand from the source; branch targets are checked against the offsets the
 * decoder found, not against the assembler's own labels.  The symbol table and
 * the relocations are read by the independent ELF dump (tests/elfdump.c).
 * The encodings are not known to the test: only the decoder's reading of the
 * bytes and the lengths it found.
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
#include "tests/x64dec.h"

/*
 * The tool's source is compiled into this program with its main renamed, so
 * that the test can run it on the object it wrote without a program path.
 */
#define main elfdump_main
#include "tests/elfdump.c"
#undef main

/* The longest path the tests build. */
#define PATH_MAX_TEST 1024

/* The most instructions of one object the tests list. */
#define ROW_MAX 128

/* The longest text the tests keep of one instruction. */
#define TEXT_MAX 128

/* The most bytes of elfdump output the tests keep. */
#define DUMP_MAX 65536

/*
 * One instruction of a listed function, as the source says it.
 *
 * A branch row names only the mnemonic, and says which row of the same
 * function the branch goes to: its displacement is checked against the offsets
 * the decoder found.  A row with a relocation symbol is a call or jump to a
 * symbol outside the object, whose rel32 field is left for the linker.
 */
struct crt_row {
	const char *text;
	int branch_row;			/* row of the same function the branch goes to, or -1 */
	const char *reloc_symbol;	/* the symbol the PLT32 relocation on this instruction names, or NULL */
};

/*
 * One function of an object: its name, its visibility, and its instructions.
 *
 * The function starts at its first instruction and ends where the next
 * function starts (the source ends each with a .size directive of its own
 * start).
 */
struct crt_function {
	const char *name;
	unsigned visibility;
	const struct crt_row *rows;
	size_t row_count;
};

/*
 * What an object is expected to hold: the file it comes from, its functions in the
 * order the source defines them, and the symbols it uses and does not define.
 */
struct crt_file {
	const char *path;
	const struct crt_function *functions;
	size_t function_count;
	const char *const *undefined;
	size_t undefined_count;
};

/*
 * The start of the program of the C runtime start file crt0: the frame
 * pointer is cleared, argc, argv and envp are read off the stack, the library
 * is initialized and main is called twice over the same arguments, then exit.
 * The label 1 is the row of pause, and "jmp 1b" goes back to it.
 */
static const struct crt_row rows_start_crt0[] = {
	{ "xorq %rbp, %rbp", -1, NULL },
	{ "movq %rsp, %r12", -1, NULL },
	{ "movq (%r12), %rdi", -1, NULL },
	{ "leaq 8(%r12), %rsi", -1, NULL },
	{ "leaq 16(%r12,%rdi,8), %rdx", -1, NULL },
	{ "call .+0", -1, "__libc_init" },
	{ "movq (%r12), %rdi", -1, NULL },
	{ "leaq 8(%r12), %rsi", -1, NULL },
	{ "leaq 16(%r12,%rdi,8), %rdx", -1, NULL },
	{ "call .+0", -1, "main" },
	{ "movq %rax, %rdi", -1, NULL },
	{ "call .+0", -1, "exit" },
	{ "pause", -1, NULL },
	{ "jmp", 12, NULL }
};

/*
 * The start of the program of crt1, the same instructions, which the source
 * brackets with unwind directives that produce no code.
 */
static const struct crt_row rows_start_crt1[] = {
	{ "xorq %rbp, %rbp", -1, NULL },
	{ "movq %rsp, %r12", -1, NULL },
	{ "movq (%r12), %rdi", -1, NULL },
	{ "leaq 8(%r12), %rsi", -1, NULL },
	{ "leaq 16(%r12,%rdi,8), %rdx", -1, NULL },
	{ "call .+0", -1, "__libc_init" },
	{ "movq (%r12), %rdi", -1, NULL },
	{ "leaq 8(%r12), %rsi", -1, NULL },
	{ "leaq 16(%r12,%rdi,8), %rdx", -1, NULL },
	{ "call .+0", -1, "main" },
	{ "movq %rax, %rdi", -1, NULL },
	{ "call .+0", -1, "exit" },
	{ "pause", -1, NULL },
	{ "jmp", 12, NULL }
};

/*
 * The system call with six arguments: the kernel's argument registers
 * are loaded from the C ones, and the sixth, on the stack, goes into rbp.
 */
static const struct crt_row rows_syscall6[] = {
	{ "pushq %rbx", -1, NULL },
	{ "pushq %rbp", -1, NULL },
	{ "movq %rdi, %rax", -1, NULL },
	{ "movq %rsi, %rbx", -1, NULL },
	{ "movq %rdx, %r10", -1, NULL },
	{ "movq %rcx, %rdx", -1, NULL },
	{ "movq %r8, %rsi", -1, NULL },
	{ "movq %r9, %rdi", -1, NULL },
	{ "movq 24(%rsp), %rbp", -1, NULL },
	{ "syscall", -1, NULL },
	{ "popq %rbp", -1, NULL },
	{ "popq %rbx", -1, NULL },
	{ "ret", -1, NULL }
};

/*
 * The vfork system call: the return address is kept in rdx, an error
 * result (an unsigned value at or above -4095) goes to the error routine, the
 * label 1 being the row that moves rax into rdi.
 */
static const struct crt_row rows_vfork[] = {
	{ "popq %rdx", -1, NULL },
	{ "movq $169, %rax", -1, NULL },
	{ "syscall", -1, NULL },
	{ "pushq %rdx", -1, NULL },
	{ "cmpq $-4095, %rax", -1, NULL },
	{ "jae", 7, NULL },
	{ "ret", -1, NULL },
	{ "movq %rax, %rdi", -1, NULL },
	{ "jmp .+0", -1, "__vfork_error" }
};

/*
 * The child-starting routine: the three callee-saved registers keep the
 * arguments, the child (rax zero) switches stacks and calls the entry routine,
 * the parent (the label 1, the row of popq %r14) restores them.
 */
static const struct crt_row rows_vfork_spawn[] = {
	{ "pushq %r12", -1, NULL },
	{ "pushq %r13", -1, NULL },
	{ "pushq %r14", -1, NULL },
	{ "movq %rdi, %r12", -1, NULL },
	{ "movq %rsi, %r13", -1, NULL },
	{ "movq %rdx, %r14", -1, NULL },
	{ "movq $169, %rax", -1, NULL },
	{ "syscall", -1, NULL },
	{ "testq %rax, %rax", -1, NULL },
	{ "jne", 18, NULL },
	{ "movq %r14, %rsp", -1, NULL },
	{ "andq $-16, %rsp", -1, NULL },
	{ "movq %r13, %rdi", -1, NULL },
	{ "call *%r12", -1, NULL },
	{ "movq $1, %rax", -1, NULL },
	{ "movq $127, %rbx", -1, NULL },
	{ "syscall", -1, NULL },
	{ "ud2", -1, NULL },
	{ "popq %r14", -1, NULL },
	{ "popq %r13", -1, NULL },
	{ "popq %r12", -1, NULL },
	{ "ret", -1, NULL }
};

/*
 * The signal return stub: the two words the kernel left at the top of the
 * stack (offsets 0 and 8 of the header the HAL defines) go into rbx and rcx, and
 * system call 80 is made through the interrupt gate 0xc2.
 */
static const struct crt_row rows_signal_restorer[] = {
	{ "movq (%rsp), %rbx", -1, NULL },
	{ "movq 8(%rsp), %rcx", -1, NULL },
	{ "movq $80, %rax", -1, NULL },
	{ "int $194", -1, NULL },
	{ "ud2", -1, NULL }
};

/*
 * The runtime linker's start: the stack pointer is kept in r12 across the
 * call into the linker, and the program is entered at the address it returns.
 */
static const struct crt_row rows_rtld_start[] = {
	{ "xorq %rbp, %rbp", -1, NULL },
	{ "movq %rsp, %r12", -1, NULL },
	{ "movq %r12, %rdi", -1, NULL },
	{ "call .+0", -1, "rtld_main" },
	{ "movq %r12, %rsp", -1, NULL },
	{ "jmp *%rax", -1, NULL }
};

/*
 * The TLS descriptor resolver: it saves every register but rax, passes rax
 * to the resolver in rdi with the stack kept 16-byte aligned by the 8 bytes
 * that follow eight pushes, and restores them in the opposite order.
 */
static const struct crt_row rows_tlsdesc_resolver[] = {
	{ "pushq %rdi", -1, NULL },
	{ "pushq %rsi", -1, NULL },
	{ "pushq %rdx", -1, NULL },
	{ "pushq %rcx", -1, NULL },
	{ "pushq %r8", -1, NULL },
	{ "pushq %r9", -1, NULL },
	{ "pushq %r10", -1, NULL },
	{ "pushq %r11", -1, NULL },
	{ "subq $8, %rsp", -1, NULL },
	{ "movq %rax, %rdi", -1, NULL },
	{ "call .+0", -1, "d_tlsdesc_resolve" },
	{ "addq $8, %rsp", -1, NULL },
	{ "popq %r11", -1, NULL },
	{ "popq %r10", -1, NULL },
	{ "popq %r9", -1, NULL },
	{ "popq %r8", -1, NULL },
	{ "popq %rcx", -1, NULL },
	{ "popq %rdx", -1, NULL },
	{ "popq %rsi", -1, NULL },
	{ "popq %rdi", -1, NULL },
	{ "ret", -1, NULL }
};

/* The functions of crt0, in the order the source defines them; none is hidden. */
static const struct crt_function functions_crt0[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start_crt0, ZC_COUNTOF(rows_start_crt0) },
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "vfork", ZC_STV_DEFAULT, rows_vfork, ZC_COUNTOF(rows_vfork) },
	{ "__vfork_spawn", ZC_STV_DEFAULT, rows_vfork_spawn, ZC_COUNTOF(rows_vfork_spawn) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer, ZC_COUNTOF(rows_signal_restorer) }
};

/* The functions of crt1: the entry only. */
static const struct crt_function functions_crt1[] = {
	{ "_start", ZC_STV_DEFAULT, rows_start_crt1, ZC_COUNTOF(rows_start_crt1) }
};

/* The functions of the system call file; __vfork_spawn is declared hidden there. */
static const struct crt_function functions_syscall[] = {
	{ "__syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__vfork_spawn", ZC_STV_HIDDEN, rows_vfork_spawn, ZC_COUNTOF(rows_vfork_spawn) },
	{ "vfork", ZC_STV_DEFAULT, rows_vfork, ZC_COUNTOF(rows_vfork) },
	{ "__signal_restorer", ZC_STV_DEFAULT, rows_signal_restorer, ZC_COUNTOF(rows_signal_restorer) }
};

/* The functions of the runtime linker's entry file: its start, and its own system call routine (the same instructions as __syscall6). */
static const struct crt_function functions_entry[] = {
	{ "_rtld_start", ZC_STV_DEFAULT, rows_rtld_start, ZC_COUNTOF(rows_rtld_start) },
	{ "rtld_syscall6", ZC_STV_DEFAULT, rows_syscall6, ZC_COUNTOF(rows_syscall6) }
};

/* The functions of the TLS descriptor file: the resolver, declared hidden. */
static const struct crt_function functions_tlsdesc[] = {
	{ "d_tlsdesc_resolver", ZC_STV_HIDDEN, rows_tlsdesc_resolver, ZC_COUNTOF(rows_tlsdesc_resolver) }
};

/* The symbols each object uses and does not define. */
static const char *const undefined_crt0[] = { "__libc_init", "main", "exit", "__vfork_error" };
static const char *const undefined_crt1[] = { "__libc_init", "main", "exit" };
static const char *const undefined_syscall[] = { "__vfork_error" };
static const char *const undefined_entry[] = { "rtld_main" };
static const char *const undefined_tlsdesc[] = { "d_tlsdesc_resolve" };

/* The objects the tests check: what each .S file must assemble to. */
static const struct crt_file file_crt0 = {
	"src/libc/crt/crt0-x86_64.S",
	functions_crt0, ZC_COUNTOF(functions_crt0),
	undefined_crt0, ZC_COUNTOF(undefined_crt0)
};
static const struct crt_file file_crt1 = {
	"src/libc/crt/crt1-x86_64.S",
	functions_crt1, ZC_COUNTOF(functions_crt1),
	undefined_crt1, ZC_COUNTOF(undefined_crt1)
};
static const struct crt_file file_syscall = {
	"src/libc/syscall-amd64.S",
	functions_syscall, ZC_COUNTOF(functions_syscall),
	undefined_syscall, ZC_COUNTOF(undefined_syscall)
};
static const struct crt_file file_entry = {
	"src/rtld/entry-amd64.S",
	functions_entry, ZC_COUNTOF(functions_entry),
	undefined_entry, ZC_COUNTOF(undefined_entry)
};
static const struct crt_file file_tlsdesc = {
	"src/rtld/tlsdesc-amd64.S",
	functions_tlsdesc, ZC_COUNTOF(functions_tlsdesc),
	undefined_tlsdesc, ZC_COUNTOF(undefined_tlsdesc)
};

/*
 * The names of the 16 general registers at each access size, in the order of
 * their numbers (rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8 to r15), from the
 * instruction set reference's register table.
 */
static const char *const register_names_64[16] = {
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8", "r9", "r10", "r11", "r12", "r13", "r14", "r15"
};
static const char *const register_names_32[16] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
	"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d"
};
static const char *const register_names_16[16] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
	"r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w"
};
static const char *const register_names_8[16] = {
	"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
	"r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b"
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
	int status;

	/* The directory is a fixed name in the temporary directory. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";
	length = strlen(temporary);
	CHECK(length + 40 < sizeof(work_directory));
	strcpy(work_directory, temporary);
	strcpy(work_directory + length, "/zcc-test-as-crt");

	/* Makes it; one left by an earlier run is as good. */
	status = mkdir(work_directory, 0777);
	if (status != 0)
		CHECK(errno == EEXIST);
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
 * Returns the name of a register as the decoder numbers it (X64_RAX is 1),
 * at the access size in bytes; "?" for a size or number the tests do not use.
 */
static const char *
register_name(
	cg_reg reg,
	unsigned size)
{
	unsigned number;

	/* The register's number is its id less that of rax. */
	if (reg < X64_RAX || reg > X64_R15)
		return "?";
	number = reg - X64_RAX;

	/* The table of the access size. */
	if (size == 8)
		return register_names_64[number];
	if (size == 4)
		return register_names_32[number];
	if (size == 2)
		return register_names_16[number];
	if (size == 1)
		return register_names_8[number];

	/* Any other size, an XMM or x87 register, is not in these files. */
	return "?";
}

/*
 * Writes one operand of a decoded instruction as AT&T text: a register
 * "%rax", an immediate "$-16", a memory "disp(%base,%index,scale)" (no
 * displacement when it is zero and a base is there), a branch target ".+N"
 * from the end of the instruction, and "*" before an indirect operand.
 */
static void
format_operand(
	const struct x64_asm_operand *operand,
	char *out)
{
	char piece[64];
	char *cursor;

	cursor = out;
	if (operand->indirect != 0) {
		*cursor = '*';
		cursor++;
		*cursor = '\0';
	}

	/* A register. */
	if (operand->kind == X64_OPD_REG) {
		sprintf(cursor, "%%%s", register_name(operand->reg, operand->size));
		return;
	}

	/* An immediate, written in decimal with its sign. */
	if (operand->kind == X64_OPD_IMM) {
		sprintf(cursor, "$%ld", (long)operand->expr.value);
		return;
	}

	/* A branch target is the displacement from the end of the instruction. */
	if (operand->kind == X64_OPD_TARGET) {
		sprintf(cursor, ".%+ld", (long)operand->expr.value);
		return;
	}

	/* Memory: the displacement unless it is zero beside a base, then the registers. */
	cursor[0] = '\0';
	if (operand->expr.value != 0 || operand->base == CG_REG_NONE) {
		sprintf(piece, "%ld", (long)operand->expr.value);
		strcat(cursor, piece);
	}
	strcat(cursor, "(");
	if (operand->base != CG_REG_NONE) {
		sprintf(piece, "%%%s", register_name(operand->base, 8));
		strcat(cursor, piece);
	}
	if (operand->index != CG_REG_NONE) {
		sprintf(piece, ",%%%s,%u", register_name(operand->index, 8), operand->scale);
		strcat(cursor, piece);
	}
	strcat(cursor, ")");
}

/*
 * Writes a decoded instruction as AT&T text: the mnemonic, a space and the operands separated by ", ".
 */
static void
format_instruction(
	const struct x64dec_inst *inst,
	char *out)
{
	char operand_text[TEXT_MAX];
	unsigned index;

	/* The mnemonic first, with the lock prefix when it was written. */
	out[0] = '\0';
	if (inst->lock != 0)
		strcat(out, "lock ");
	strcat(out, inst->mnemonic);

	/* Then each operand in the order the bytes give them. */
	for (index = 0; index < inst->operand_count; index++) {
		if (index == 0)
			strcat(out, " ");
		else
			strcat(out, ", ");
		format_operand(&inst->op[index], operand_text);
		strcat(out, operand_text);
	}
}

/*
 * Assembles source text for x86_64, writes the object under the working directory as name, and reads it back into obj.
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

	/* Assembles the text for x86_64. */
	zc_diag_init(&diag, "test_as_crt", stderr);
	zc_obj_init(&built, &zc_target_x86_64);
	status = as_assemble(source_name, text, length, &zc_target_x86_64, &built, &diag);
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
	status = zc_elf_read(image.data, image.length, name, &zc_target_x86_64, obj, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in the file and in obj. */
	return 0;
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
	zc_diag_init(&diag, "test_as_crt", stderr);
	pp_options_init(&options, &zc_target_x86_64);
	options.assembler = 1;
	options.no_standard_includes = 1;
	entry = zc_vec_push(&options.include_dirs);
	*entry = include_directory;
	defines[0].undefine = 0;
	defines[0].text = "HAL_ARCH_X86_64";
	defines[1].undefine = 0;
	defines[1].text = "KERN_USER_ABI_LP64";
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

	/* Assembles the text for x86_64, writes the object and reads it back. */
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
 */
static int
run_dump(
	const char *name,
	struct zc_buf *dump)
{
	char object_path[PATH_MAX_TEST];
	char output_path[PATH_MAX_TEST];
	char dump_name[64];
	char *arguments[3];
	pid_t child;
	pid_t waited;
	int wait_status;
	int output_fd;
	int status;
	int error;

	/* The dump of the object goes to a file instead of the standard output. */
	strcpy(dump_name, name);
	strcat(dump_name, ".dump");
	work_path(object_path, sizeof(object_path), name);
	work_path(output_path, sizeof(output_path), dump_name);
	arguments[0] = "elfdump";
	arguments[1] = object_path;
	arguments[2] = NULL;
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
		status = elfdump_main(2, arguments);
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
 * Checks one object against its expected functions and symbols.
 *
 * The code is decoded instruction by instruction and compared with the listed rows; the symbol values and sizes
 * follow from the offsets the decoder found, and the relocations sit at the byte after the opcode of the calls
 * and jumps the rows mark.
 */
static void
check_file(
	const struct crt_file *file,
	const char *object_name)
{
	struct zc_obj obj;
	struct zc_obj_section *text;
	struct zc_buf dump;
	struct x64dec_inst inst;
	uint32_t text_index;
	size_t starts[ROW_MAX];
	size_t function_first[ROW_MAX];
	size_t row_total;
	size_t offset;
	size_t function_index;
	size_t row_index;
	size_t global_row;
	size_t reloc_count;
	size_t target_row;
	const struct crt_function *function;
	const struct crt_row *row;
	char actual[TEXT_MAX];
	char expected[512];
	int status;
	int dump_status;
	int64_t displacement;
	size_t function_end;
	const char *visibility;

	/* Preprocesses, assembles and reads the object back. */
	work_setup();
	status = assemble_tree_file(file->path, object_name, &obj);
	if (status != 0)
		return;

	/* The code is in .text, which is allocated and executable. */
	text_index = zc_obj_find_section(&obj, ".text");
	CHECK(text_index != ZC_OBJ_NONE);
	if (text_index == ZC_OBJ_NONE) {
		zc_obj_free(&obj);
		return;
	}
	text = zc_obj_section_at(&obj, text_index);
	CHECK_U64(text->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);

	/* Decodes the listed rows one after another, function by function, and compares each with its source text. */
	offset = 0;
	global_row = 0;
	reloc_count = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		function_first[function_index] = global_row;
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			CHECK(global_row < ROW_MAX);
			if (global_row >= ROW_MAX)
				break;
			starts[global_row] = offset;

			/* Decodes the instruction at this offset; an instruction past the end of the section is a failure. */
			status = -1;
			if (offset < text->data.length)
				status = x64dec_decode(text->data.data + offset, text->data.length - offset, &inst);
			CHECK_I64(status, 0);
			if (status != 0)
				return;

			/* A branch row names the mnemonic only; any other row is the whole text. */
			format_instruction(&inst, actual);
			if (row->branch_row >= 0) {
				CHECK_STR(inst.mnemonic, row->text);
				CHECK_U64(inst.operand_count, 1);
				CHECK_U64(inst.op[0].kind, X64_OPD_TARGET);
			} else {
				CHECK_STR(actual, row->text);
			}

			/* A relocated call or jump has the zero field the linker will fill. */
			if (row->reloc_symbol != NULL) {
				CHECK_I64(inst.op[0].expr.value, 0);
				reloc_count++;
			}

			offset += inst.length;
			global_row++;
		}
	}
	row_total = global_row;

	/* The rows cover the whole section, nothing is left over. */
	CHECK_U64(offset, text->data.length);
	CHECK_U64(text->size, offset);

	/* A branch goes to the start of its target row: displacement = target start - end of the branch. */
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->branch_row >= 0 && global_row < row_total) {
				target_row = function_first[function_index] + (size_t)row->branch_row;
				status = x64dec_decode(text->data.data + starts[global_row], text->data.length - starts[global_row], &inst);
				CHECK_I64(status, 0);
				displacement = (int64_t)starts[target_row] - (int64_t)(starts[global_row] + inst.length);
				CHECK_I64(inst.op[0].expr.value, displacement);
			}
			global_row++;
		}
	}

	/* Reads the object with the independent dump. */
	dump_status = run_dump(object_name, &dump);
	CHECK_I64(dump_status, 0);

	/* The code section is as long as the rows say, and the object has the one empty stack-note section. */
	sprintf(expected, ".text type=PROGBITS flags=AX addr=0x0 size=0x%lx ", (unsigned long)offset);
	CHECK(dump_has(&dump, expected));
	CHECK_U64(count_lines(&dump, "section ", ".note.GNU-stack type=PROGBITS flags=0 ", "size=0x0 "), 1);

	/* Each function is a global function symbol from its first row to the next function's, with its visibility. */
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		/* It ends where the next function starts, or at the end of the code for the last one. */
		target_row = function_first[function_index] + function->row_count;
		function_end = offset;
		if (target_row < row_total)
			function_end = starts[target_row];

		/* Its visibility is the one the source declares. */
		visibility = "DEFAULT";
		if (function->visibility == ZC_STV_HIDDEN)
			visibility = "HIDDEN";

		sprintf(expected, "\"%s\" value=0x%lx size=%lu bind=GLOBAL type=FUNC vis=%s shndx=%lu",
			function->name,
			(unsigned long)starts[function_first[function_index]],
			(unsigned long)(function_end - starts[function_first[function_index]]),
			visibility,
			(unsigned long)text_index);
		CHECK_U64(count_lines(&dump, "symbol ", expected, NULL), 1);
	}

	/* Each symbol the code uses and does not define is a global undefined symbol. */
	for (row_index = 0; row_index < file->undefined_count; row_index++) {
		sprintf(expected, "\"%s\" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF", file->undefined[row_index]);
		CHECK_U64(count_lines(&dump, "symbol ", expected, NULL), 1);
	}

	/* Nothing else is in the symbol table but the null symbol and the section symbols: no local label, no stray name. */
	CHECK_U64(count_lines(&dump, "symbol ", "type=FUNC", NULL), file->function_count);
	CHECK_U64(count_lines(&dump, "symbol ", "shndx=UNDEF", "bind=GLOBAL"), file->undefined_count);
	CHECK_U64(count_lines(&dump, "symbol ", NULL, NULL),
		1 + count_lines(&dump, "symbol ", "type=SECTION", NULL) + file->function_count + file->undefined_count);

	/* The calls and jumps to outside symbols are PLT32 relocations at the byte after the opcode, with addend -4 (the field is the last four bytes of the instruction). */
	global_row = 0;
	for (function_index = 0; function_index < file->function_count; function_index++) {
		function = &file->functions[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->reloc_symbol != NULL) {
				sprintf(expected, "reloc .rela.text offset=0x%lx type=R_X86_64_PLT32(4) symbol=\"%s\" addend=-4",
					(unsigned long)(starts[global_row] + 1), row->reloc_symbol);
				CHECK(dump_has(&dump, expected));
			}
			global_row++;
		}
	}

	/* Those are the only relocations: the labels 1b and 1f were resolved inside the object. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), reloc_count);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Checks the relocations of GOT references to symbols defined in the same object.
 *
 * A reference that goes through the GOT is made for the symbol itself, so the linker gives that symbol its
 * slot; every other reference to a local symbol is rewritten against the section the symbol is in.  The offsets
 * are those of the instructions in [SDM2] encodings: nop is 1 byte (at 0), movq r64,m64 is REX.W 8B /r with a
 * RIP-relative disp32 (7 bytes, the disp32 from its fourth byte), movl is 8B /r (6 bytes, disp32 from the third),
 * addq is REX.W 03 /r (7 bytes).
 */
static void
test_got_local_symbol(void)
{
	static const char source[] =
		"\t.text\n"
		"loc:\n"
		"\tnop\n"
		"\tmovq loc@GOTPCREL(%rip), %rax\n"
		"\tmovl loc@GOTPCREL(%rip), %eax\n"
		"\taddq loc@GOTPCREL(%rip), %rax\n"
		"\tmovq .Lt@GOTPCREL(%rip), %rax\n"
		".Lt:\n"
		"\tleaq dat+8(%rip), %rax\n"
		"\t.data\n"
		"\t.long 0\n"
		"dat:\n"
		"\t.long 1\n";
	struct zc_obj obj;
	struct zc_buf dump;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("got.s", source, strlen(source), "got.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("got.o", &dump);
	CHECK_I64(dump_status, 0);

	/* The load of a local symbol through the GOT names the symbol, with the relocation the linker may relax. */
	CHECK(dump_has(&dump, "reloc .rela.text offset=0x4 type=R_X86_64_REX_GOTPCRELX(42) symbol=\"loc\" addend=-4"));

	/* The other forms name the symbol too, with the plain GOT relocation. */
	CHECK(dump_has(&dump, "reloc .rela.text offset=0xa type=R_X86_64_GOTPCREL(9) symbol=\"loc\" addend=-4"));
	CHECK(dump_has(&dump, "reloc .rela.text offset=0x11 type=R_X86_64_GOTPCREL(9) symbol=\"loc\" addend=-4"));

	/* A label that is not a symbol of the table otherwise is kept in it, as a local symbol at its place, for the GOT reference. */
	CHECK(dump_has(&dump, "reloc .rela.text offset=0x18 type=R_X86_64_REX_GOTPCRELX(42) symbol=\".Lt\" addend=-4"));
	CHECK(dump_has(&dump, "\".Lt\" value=0x1c size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=1"));
	CHECK(dump_has(&dump, "\"loc\" value=0x0 size=0 bind=LOCAL type=NOTYPE vis=DEFAULT shndx=1"));

	/* A reference that does not use the GOT is still made against the section: dat is 4 bytes into .data, and the field is 4 bytes before the end of the instruction. */
	CHECK(dump_has(&dump, "reloc .rela.text offset=0x1f type=R_X86_64_PC32(2) symbol=\".data\" addend=8"));

	/* Those five are all the relocations. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 5);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/* Checks crt0 x86 64. */
static void
test_crt0_x86_64(void)
{
	check_file(&file_crt0, "crt0.o");
}

/* Checks crt1 x86 64. */
static void
test_crt1_x86_64(void)
{
	check_file(&file_crt1, "crt1.o");
}

/* Checks syscall amd64. */
static void
test_syscall_amd64(void)
{
	check_file(&file_syscall, "syscall.o");
}

/* Checks entry amd64. */
static void
test_entry_amd64(void)
{
	check_file(&file_entry, "entry.o");
}

/* Checks tlsdesc amd64. */
static void
test_tlsdesc_amd64(void)
{
	check_file(&file_tlsdesc, "tlsdesc.o");
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_crt0_x86_64();
	test_crt1_x86_64();
	test_syscall_amd64();
	test_entry_amd64();
	test_tlsdesc_amd64();
	test_got_local_symbol();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_crt");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
