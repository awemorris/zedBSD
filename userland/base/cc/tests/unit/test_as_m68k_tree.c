/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * The tree's m68k .S file through the preprocessor and the assembler, checked with the independent decoder.
 *
 * src/libc/crt/crt0-m68k.S is preprocessed as the tree's build does it (-I include -DHAL_ARCH_M68K, in the
 * assembler mode), assembled, written as an ELF object and read back.  Its code section is then decoded one
 * instruction at a time by the decoder written from the programmer's reference manual (tests/m68kdec.c) and
 * compared with the instruction list copied by hand from the source; the branch target is checked against the
 * offset the decoder found, not against the assembler's own label.  The symbol table and the relocations are
 * read by the independent ELF dump (tests/elfdump.c).  The encodings are not known to the test: only the
 * decoder's reading of the bytes and the lengths it found.
 *
 * The relocations of an m68k object are RELA: the field of a call to a symbol stays zero and the addend is in
 * the relocation entry (here 0, the 32-bit absolute address of the symbol).  The decoder reads such a field
 * as the absolute address 0.  The file's only branch, "bra.s 1b", goes to its own row: the decoder's
 * displacement is the one that reaches the start of the instruction itself (.+0).
 *
 * The rest of the tests exercise the assembler's m68k parts directly: the .even directive, a '#' that begins a
 * line, the relocations of data directives, and the padding of a code section.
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
#include "tests/m68kdec.h"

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

/*
 * One instruction of a listed function, as the source says it.
 *
 * A branch row names only the mnemonic, and says which row the branch goes to: its displacement is checked
 * against the offsets the decoder found.  A row with a relocation symbol is an instruction whose 32-bit field
 * is left for the linker; the relocation sits reloc_field bytes after the start of the instruction.
 */
struct tree_row {
	const char *text;		/* the decoder's text of the instruction, or the mnemonic of a branch */
	int branch_row;			/* row the branch goes to (of the same function), or -1 */
	const char *reloc_symbol;	/* the symbol the relocation on this instruction names, or NULL */
	unsigned reloc_field;		/* bytes from the start of the instruction to the relocated field */
};

/* One function of the section: its name, its expected size in bytes (worked out by hand), and its instructions. */
struct tree_function {
	const char *name;
	unsigned size;
	const struct tree_row *rows;
	size_t row_count;
};

/*
 * The start of the program of the C runtime start file crt0: argc, argv and envp are read off the stack into
 * the callee-saved registers d2, a3 and a4 (a2 holds the stack pointer), the library is initialized and main
 * is called over the same arguments (each call pushes the three words and takes them back with a lea), then
 * exit is called with the result.  The label 1 is the row of the branch, and "bra.s 1b" goes back to it.
 *
 * The sizes follow from the instruction set: a register or (An) move is 2 bytes, a lea with a displacement or
 * an index is 4, jsr to an absolute long address is 6, bra.s is 2.  The first jsr is at 18, the second at 34
 * and the third at 46; the field of each is two bytes in.
 */
static const struct tree_row rows_start[] = {
	{ "movea.l\t%sp, %a2", -1, NULL, 0 },
	{ "move.l\t(%a2), %d2", -1, NULL, 0 },
	{ "lea\t4(%a2), %a3", -1, NULL, 0 },
	{ "lea\t(4,%a3,%d2.l*4), %a4", -1, NULL, 0 },
	{ "move.l\t%a4, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%a3, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%d2, -(%sp)", -1, NULL, 0 },
	{ "jsr\t0", -1, "__libc_init", 2 },
	{ "lea\t12(%sp), %sp", -1, NULL, 0 },
	{ "move.l\t%a4, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%a3, -(%sp)", -1, NULL, 0 },
	{ "move.l\t%d2, -(%sp)", -1, NULL, 0 },
	{ "jsr\t0", -1, "main", 2 },
	{ "lea\t12(%sp), %sp", -1, NULL, 0 },
	{ "move.l\t%d0, -(%sp)", -1, NULL, 0 },
	{ "jsr\t0", -1, "exit", 2 },
	{ "bra.s", 16, NULL, 0 }
};

/*
 * The system call with seven stack arguments: d2 to d5 are saved (the kernel's convention keeps them), the
 * system call number and arguments are loaded from the stack (the return address and the four saved registers
 * come first, 20 bytes) into d0 to d5 and a0, the trap is made and the registers are restored.  Each move with
 * a displacement is 4 bytes, movem with a mask is 4, trap is 2, rts is 2.
 */
static const struct tree_row rows_syscall6[] = {
	{ "movem.l\t%d2-%d5, -(%sp)", -1, NULL, 0 },
	{ "move.l\t20(%sp), %d0", -1, NULL, 0 },
	{ "move.l\t24(%sp), %d1", -1, NULL, 0 },
	{ "move.l\t28(%sp), %d2", -1, NULL, 0 },
	{ "move.l\t32(%sp), %d3", -1, NULL, 0 },
	{ "move.l\t36(%sp), %d4", -1, NULL, 0 },
	{ "move.l\t40(%sp), %d5", -1, NULL, 0 },
	{ "movea.l\t44(%sp), %a0", -1, NULL, 0 },
	{ "trap\t#0", -1, NULL, 0 },
	{ "movem.l\t(%sp)+, %d2-%d5", -1, NULL, 0 },
	{ "rts", -1, NULL, 0 }
};

/*
 * The signal return stub: the two words the kernel left on the stack (offsets 12 and 8 from the stack
 * pointer, from the HAL's header) go into d1 and d2, and system call 80 is made.  illegal stops a return.
 */
static const struct tree_row rows_restorer[] = {
	{ "move.l\t12(%sp), %d1", -1, NULL, 0 },
	{ "move.l\t8(%sp), %d2", -1, NULL, 0 },
	{ "moveq\t#80, %d0", -1, NULL, 0 },
	{ "trap\t#0", -1, NULL, 0 },
	{ "illegal", -1, NULL, 0 }
};

/* The functions of crt0, in the order the source defines them; none is padded: each starts at an even offset. */
static const struct tree_function functions_crt0[] = {
	{ "_start", 54, rows_start, ZC_COUNTOF(rows_start) },
	{ "__syscall6", 40, rows_syscall6, ZC_COUNTOF(rows_syscall6) },
	{ "__signal_restorer", 14, rows_restorer, ZC_COUNTOF(rows_restorer) }
};

/* The symbols the file uses and does not define. */
static const char *const undefined_crt0[] = { "__libc_init", "main", "exit" };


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
	strcpy(work_directory + length, "/zcc-test-as-m68k-tree");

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
 * Assembles source text for m68k, writes the object under the working directory as name, and reads it back into obj.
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

	/* Assembles the text for m68k. */
	zc_diag_init(&diag, "test_as_m68k_tree", stderr);
	zc_obj_init(&built, &zc_target_m68k);
	status = as_assemble(source_name, text, length, &zc_target_m68k, &built, &diag);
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
	status = zc_elf_read(image.data, image.length, name, &zc_target_m68k, obj, &diag);
	CHECK_I64(status, 0);
	zc_buf_free(&image);
	if (status != 0)
		return -1;

	/* Succeeded: the object is in the file and in obj. */
	return 0;
}

/*
 * Assembles source text for m68k that must be refused, and returns how many errors the assembler reported.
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
	zc_diag_init(&diag, "test_as_m68k_tree", quiet);
	zc_obj_init(&built, &zc_target_m68k);
	status = as_assemble("refused.s", text, strlen(text), &zc_target_m68k, &built, &diag);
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
	struct pp_define define;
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

	/* The preprocessor is set up as the build's flags say: the tree's include directory, the one macro, no host headers. */
	zc_diag_init(&diag, "test_as_m68k_tree", stderr);
	pp_options_init(&options, &zc_target_m68k);
	options.assembler = 1;
	options.no_standard_includes = 1;
	entry = zc_vec_push(&options.include_dirs);
	*entry = include_directory;
	define.undefine = 0;
	define.text = "HAL_ARCH_M68K";
	*(struct pp_define *)zc_vec_push(&options.defines) = define;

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

	/* Assembles the text for m68k, writes the object and reads it back. */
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
 * Checks crt0-m68k.S: the rows against the decoder, the branch, the section and symbol lines of the dump, and
 * the relocations of the rows.
 *
 * The code is decoded instruction by instruction and compared with the listed rows; each function's size is
 * the one worked out by hand, and a relocation sits where the row says, in the field after the opcode word.
 */
static void
check_crt0(void)
{
	const struct tree_function *function;
	const struct tree_row *row;
	const struct zc_obj_section *code;
	struct zc_obj obj;
	struct zc_buf dump;
	uint32_t code_index;
	unsigned section_number;
	size_t starts[ROW_MAX];
	size_t function_start[ROW_MAX];
	size_t row_total;
	size_t offset;
	size_t function_index;
	size_t row_index;
	size_t global_row;
	size_t reloc_count;
	size_t function_count;
	size_t target_row;
	unsigned inst_length;
	char actual[TEXT_MAX];
	char mnemonic[TEXT_MAX];
	char expected[512];
	long displacement;
	int status;
	int count;
	int dump_status;

	/* Preprocesses, assembles and reads the object back, then reads it with the independent dump. */
	work_setup();
	status = assemble_tree_file("src/libc/crt/crt0-m68k.S", "crt0.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("crt0.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The object is an ELF 32-bit big-endian relocatable file for the Motorola 68000 family (machine number 4). */
	CHECK(dump_has(&dump, "header class=32 data=msb version=1 type=REL machine=4 "));

	/* The code is in a section that is allocated and executable. */
	code_index = zc_obj_find_section(&obj, ".text");
	CHECK(code_index != ZC_OBJ_NONE);
	if (code_index == ZC_OBJ_NONE)
		return;
	code = zc_obj_section_at(&obj, code_index);
	CHECK_U64(code->flags, ZC_SHF_ALLOC | ZC_SHF_EXECINSTR);
	section_number = dump_section_index(&dump, ".text");
	CHECK(section_number != 0);

	/* Decodes the listed rows one after another, function by function, and compares each with its source text. */
	offset = 0;
	global_row = 0;
	reloc_count = 0;
	function_count = ZC_COUNTOF(functions_crt0);
	for (function_index = 0; function_index < function_count; function_index++) {
		function = &functions_crt0[function_index];
		function_start[function_index] = offset;
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			CHECK(global_row < ROW_MAX);
			if (global_row >= ROW_MAX)
				return;
			starts[global_row] = offset;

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
				CHECK_STR(actual, row->text);
			}
			if (row->reloc_symbol != NULL)
				reloc_count++;

			offset += inst_length;
			global_row++;
		}

		/* The function is as long as worked out from the instruction set. */
		CHECK_U64(offset - function_start[function_index], function->size);
	}
	row_total = global_row;

	/* The rows cover the whole section, nothing is left over. */
	CHECK_U64(offset, code->data.length);
	CHECK_U64(code->size, offset);

	/* A branch goes to the start of its target row: the decoder's target is counted from the start of the branch. */
	global_row = 0;
	for (function_index = 0; function_index < function_count; function_index++) {
		function = &functions_crt0[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->branch_row >= 0 && global_row < row_total) {
				target_row = (global_row - row_index) + (size_t)row->branch_row;
				status = m68kdec_decode(code->data.data + starts[global_row], code->data.length - starts[global_row], actual, sizeof(actual), &inst_length);
				CHECK_I64(status, 0);
				count = sscanf(actual, "%127[^\t]\t.%ld", mnemonic, &displacement);
				CHECK_I64(count, 2);
				CHECK_I64((long)starts[global_row] + displacement, (long)starts[target_row]);
			}
			global_row++;
		}
	}

	/* The dump's line of the code section: its size is as long as the rows say, and .even made it 2-aligned. */
	sprintf(expected, ".text type=PROGBITS flags=AX addr=0x0 size=0x%lx align=2 ", (unsigned long)offset);
	CHECK_U64(count_lines(&dump, "section ", expected, NULL), 1);

	/* Each function is a global function symbol from its first row, with the size the .size directive worked out. */
	for (function_index = 0; function_index < function_count; function_index++) {
		function = &functions_crt0[function_index];
		sprintf(expected, "\"%s\" value=0x%lx size=%u bind=GLOBAL type=FUNC vis=DEFAULT shndx=%u",
			function->name, (unsigned long)function_start[function_index], function->size, section_number);
		CHECK_U64(count_lines(&dump, "symbol ", expected, NULL), 1);
	}

	/* The relocations: a RELA entry whose addend is 0, R_68K_32 (1), at the field two bytes into each jsr. */
	global_row = 0;
	for (function_index = 0; function_index < function_count; function_index++) {
		function = &functions_crt0[function_index];
		for (row_index = 0; row_index < function->row_count; row_index++) {
			row = &function->rows[row_index];
			if (row->reloc_symbol != NULL) {
				sprintf(expected, "reloc .rela.text offset=0x%lx type=R_68K_32(1) symbol=\"%s\" addend=0",
					(unsigned long)(starts[global_row] + row->reloc_field), row->reloc_symbol);
				CHECK(dump_has(&dump, expected));
			}
			global_row++;
		}
	}

	/* The object has the one empty stack-note section. */
	CHECK_U64(count_lines(&dump, "section ", ".note.GNU-stack type=PROGBITS flags=0 ", "size=0x0 "), 1);

	/* Each symbol the code uses and does not define is a global undefined symbol. */
	for (row_index = 0; row_index < ZC_COUNTOF(undefined_crt0); row_index++) {
		sprintf(expected, "\"%s\" value=0x0 size=0 bind=GLOBAL type=NOTYPE vis=DEFAULT shndx=UNDEF", undefined_crt0[row_index]);
		CHECK_U64(count_lines(&dump, "symbol ", expected, NULL), 1);
	}

	/* Nothing else is in the symbol table but the null symbol and the section symbols: no label 1, no stray name. */
	CHECK_U64(count_lines(&dump, "symbol ", "type=FUNC", NULL), function_count);
	CHECK_U64(count_lines(&dump, "symbol ", NULL, NULL),
		1 + count_lines(&dump, "symbol ", "type=SECTION", NULL) + function_count + ZC_COUNTOF(undefined_crt0));

	/* Those are the only relocations: the label 1b was resolved inside the object. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), reloc_count);
	CHECK_U64(reloc_count, 3);

	/* There is no group section. */
	CHECK_U64(count_lines(&dump, "section ", "type=GROUP", NULL), 0);

	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/*
 * Compares the contents of the section called name in obj with the expected bytes, and its line in the dump.
 */
static void
check_section_bytes(
	const struct zc_obj *obj,
	const char *name,
	const unsigned char *expected,
	size_t expected_length)
{
	const struct zc_obj_section *section;
	uint32_t index;

	/* The section exists and holds exactly the expected bytes. */
	index = zc_obj_find_section(obj, name);
	CHECK(index != ZC_OBJ_NONE);
	if (index == ZC_OBJ_NONE)
		return;
	section = zc_obj_section_at(obj, index);
	CHECK_U64(section->data.length, expected_length);
	if (section->data.length == expected_length)
		CHECK_MEM(section->data.data, expected, expected_length);
}

/*
 * Checks the .even directive: it pads the current section with one zero byte when the offset is odd, in code
 * too (a no-operation word of two bytes would not fit), does nothing at an even offset, and makes the section
 * two-aligned; it takes no operand.
 *
 * The text is .byte 1 at 0, a zero at 1, the word 0x1234 at 2 (big endian), .byte 2 at 4, a zero at 5, and rts
 * (4E75, from the programmer's reference manual) at 6.  The data is 9 at 0, a zero at 1 and 8 at 2.  The second
 * .even of the text is at an even offset and changes nothing.
 */
static void
test_even_directive(void)
{
	static const char source[] =
		"\t.text\n"
		"\t.byte 1\n"
		"\t.even\n"
		"\t.even\n"
		"\t.short 0x1234\n"
		"\t.byte 2\n"
		"\t.even\n"
		"\trts\n"
		"\t.data\n"
		"\t.byte 9\n"
		"\t.even\n"
		"\t.byte 8\n";
	static const unsigned char expected_text[] = {
		0x01, 0x00,
		0x12, 0x34,
		0x02, 0x00,
		0x4e, 0x75
	};
	static const unsigned char expected_data[] = {
		0x09, 0x00, 0x08
	};
	struct zc_obj obj;
	struct zc_buf dump;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("even.s", source, strlen(source), "even.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("even.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The bytes are the ones worked out above. */
	check_section_bytes(&obj, ".text", expected_text, sizeof(expected_text));
	check_section_bytes(&obj, ".data", expected_data, sizeof(expected_data));

	/* Both sections are two-aligned by .even. */
	CHECK_U64(count_lines(&dump, "section ", ".text type=PROGBITS flags=AX addr=0x0 size=0x8 align=2 ", NULL), 1);
	CHECK_U64(count_lines(&dump, "section ", ".data type=PROGBITS flags=WA addr=0x0 size=0x3 align=2 ", NULL), 1);
	zc_buf_free(&dump);
	zc_obj_free(&obj);

	/* An operand is a mistake. */
	CHECK(assemble_refused("\t.text\n\t.even 2\n") >= 1);
	CHECK(assemble_refused("\t.text\n\t.even\n\t.evenx\n") >= 1);
}

/*
 * Checks the '#' that begins a line: a comment (the immediate marker does not begin a statement), while the
 * '#' of an immediate inside a statement is still one.  A '|' ends a line's statement as a comment, and a
 * line marker moves the location without being one.
 *
 * moveq #1,%d0 is 7001 and moveq #2,%d1 is 7202 (0111 rrr 0 and the data byte).
 */
static void
test_hash_comment(void)
{
	static const char source[] =
		"# a comment at the start of a line\n"
		"\t# an indented one\n"
		"\tmoveq #1,%d0 | a trailing comment\n"
		"# 7 \"other.S\"\n"
		"\tmoveq #2,%d1\n"
		"#line 9 \"third.S\"\n"
		"# 7001 is the first word\n";
	static const unsigned char expected_text[] = {
		0x70, 0x01,
		0x72, 0x02
	};
	struct zc_obj obj;
	int status;

	/* Assembles the source: nothing but the two instructions is left. */
	work_setup();
	status = assemble_text("hash.s", source, strlen(source), "hash.o", &obj);
	if (status != 0)
		return;
	check_section_bytes(&obj, ".text", expected_text, sizeof(expected_text));
	zc_obj_free(&obj);

	/* A '#' after a statement is not a comment: it is the junk of an operand. */
	CHECK(assemble_refused("\t.text\n\tmoveq #1,%d0 # no\n") >= 1);
}

/*
 * Checks the relocations of the data directives, whose type depends on the directive's size and on whether the
 * value is relative to the place.
 *
 * The offsets follow from the sizes: .long 4 bytes at 0 and 4, .short 2 at 8, .byte 1 at 10, the symbol's
 * distance from the place as a .long at 11, a .short at 15 and a .byte at 17.  The relocations are RELA: the
 * fields stay zero and the addend is in the entry, 8 for the +8 and 0 for the others (the place of a
 * difference is the field itself).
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
		"\t.byte ext-.\n";
	static const unsigned char expected_bytes[18] = { 0 };
	struct zc_obj obj;
	struct zc_buf dump;
	int status;
	int dump_status;

	/* Assembles the source and dumps the object with the independent reader. */
	work_setup();
	status = assemble_text("data.s", source, strlen(source), "data.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("data.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	/* The fields are zero: the addends are in the relocation entries. */
	check_section_bytes(&obj, ".data", expected_bytes, sizeof(expected_bytes));

	/* Each directive has the relocation of its size: 32, 32, 16, 8, PC32, PC16, PC8. */
	CHECK(dump_has(&dump, "reloc .rela.data offset=0x0 type=R_68K_32(1) symbol=\"ext\" addend=0"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0x4 type=R_68K_32(1) symbol=\"ext\" addend=8"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0x8 type=R_68K_16(2) symbol=\"ext\" addend=0"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0xa type=R_68K_8(3) symbol=\"ext\" addend=0"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0xb type=R_68K_PC32(4) symbol=\"ext\" addend=0"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0xf type=R_68K_PC16(5) symbol=\"ext\" addend=0"));
	CHECK(dump_has(&dump, "reloc .rela.data offset=0x11 type=R_68K_PC8(6) symbol=\"ext\" addend=0"));

	/* Those seven are all the relocations. */
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 7);
	zc_buf_free(&dump);
	zc_obj_free(&obj);

	/* An 8-byte value has no relocation on this target, and no modifier is known. */
	CHECK(assemble_refused("\t.data\n\t.quad ext\n") >= 1);
	CHECK(assemble_refused("\t.data\n\t.long ext@bogus\n") >= 1);
}

/*
 * Checks the padding of sections: a code section is padded with the no-operation word 4E71 (from the
 * programmer's reference manual), a data section with zero bytes, and the alignment of the section is the
 * largest asked.
 *
 * rts (4E75) is at 0, then .balign 4 pads to 4 with one no-operation; the 4-byte word follows, then rts, and
 * .p2align 3 pads from 10 to 16 with three more.  The data is 1 at 0, then three zero bytes to 4, then 2.
 */
static void
test_padding(void)
{
	static const char source[] =
		"\t.text\n"
		"\trts\n"
		"\t.balign 4\n"
		"\t.long 0x11223344\n"
		"\trts\n"
		"\t.p2align 3\n"
		"\t.data\n"
		"\t.byte 1\n"
		"\t.balign 4\n"
		"\t.byte 2\n";
	static const unsigned char expected_text[] = {
		0x4e, 0x75, 0x4e, 0x71,
		0x11, 0x22, 0x33, 0x44,
		0x4e, 0x75, 0x4e, 0x71, 0x4e, 0x71, 0x4e, 0x71
	};
	static const unsigned char expected_data[] = {
		0x01, 0x00, 0x00, 0x00,
		0x02
	};
	struct zc_obj obj;
	struct zc_buf dump;
	int status;
	int dump_status;

	/* Assembles the source; the object needs no relocation. */
	work_setup();
	status = assemble_text("padding.s", source, strlen(source), "padding.o", &obj);
	if (status != 0)
		return;
	dump_status = run_dump("padding.o", NULL, &dump);
	CHECK_I64(dump_status, 0);

	check_section_bytes(&obj, ".text", expected_text, sizeof(expected_text));
	check_section_bytes(&obj, ".data", expected_data, sizeof(expected_data));

	/* The sections are as aligned as the directives asked: 8 for the code, 4 for the data. */
	CHECK_U64(count_lines(&dump, "section ", ".text type=PROGBITS flags=AX addr=0x0 size=0x10 align=8 ", NULL), 1);
	CHECK_U64(count_lines(&dump, "section ", ".data type=PROGBITS flags=WA addr=0x0 size=0x5 align=4 ", NULL), 1);
	CHECK_U64(count_lines(&dump, "reloc ", NULL, NULL), 0);
	zc_buf_free(&dump);
	zc_obj_free(&obj);
}

/* Checks crt0 m68k. */
static void
test_crt0_m68k(void)
{
	check_crt0();
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_crt0_m68k();
	test_even_directive();
	test_hash_comment();
	test_data_relocations();
	test_padding();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_as_m68k_tree");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
