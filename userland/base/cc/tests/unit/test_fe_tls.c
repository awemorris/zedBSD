/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of _Thread_local (C17 6.7.1, 6.2.4): the storage-class
 * rules, the thread_local mark of the module symbol, the access model the
 * driver's options choose, and the object file the tools make for it.
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "lib/zc_elf.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "cg/cg.h"
#include "fe/fe.h"
#include "driver/ccd.h"
#include "tests/unit/fe_testlib.h"

/* The longest path or command line the tests build. */
#define PATH_MAX_TEST 1024

static int open_standard(struct fe_test_unit *unit, const char *source, unsigned flags, enum fe_standard standard);
static unsigned long count_errors(const char *source, enum fe_standard standard);
static int compile_to_text(const char *source, int may_be_shared, struct zc_buf *text);
static int parse_shared_code(const char *line, int *shared_code, int *pic_option);
static int run_command(const char *command, char *output, size_t size);
static int symbol_thread_local(const struct fe_test_unit *unit, const char *name);

/*
 * Opens source for a translation under standard: 0, or -1.
 *
 * The test library opens every unit as C90, so the preprocessor and the
 * keyword table follow the standard after the options are set.
 */
static int
open_standard(
	struct fe_test_unit *unit,
	const char *source,
	unsigned flags,
	enum fe_standard standard)
{
	int status;

	/* Opens the unit with the flags. */
	status = fe_test_open(unit, "x86_64", source, flags);
	CHECK_I64(status, 0);
	if (status != 0)
		return -1;

	/* The preprocessor and the lexer follow the standard. */
	unit->options.standard = standard;
	if (standard == FE_STD_C99)
		unit->pp_options.standard = PP_STD_C99;
	else if (standard == FE_STD_C17)
		unit->pp_options.standard = PP_STD_C17;
	else
		unit->pp_options.standard = PP_STD_C89;

	fe_lexer_init(&unit->ctx.lexer, unit->pp, &unit->ctx.arena, unit->target, &unit->options, &unit->diag);

	/* Succeeded: the unit is ready. */
	return 0;
}

/* Reads source under standard with the checks on and no code generation, and counts the errors. */
static unsigned long
count_errors(
	const char *source,
	enum fe_standard standard)
{
	struct fe_test_unit unit;
	unsigned long errors;
	int status;

	/* Reads the whole unit. */
	status = open_standard(&unit, source, FE_TEST_NO_CODEGEN, standard);
	if (status != 0)
		return 0;

	fe_test_parse(&unit);
	errors = fe_test_error_count(&unit);
	fe_test_close(&unit);

	/* Succeeded: the number of errors. */
	return errors;
}

/*
 * Translates source as C17 for x86_64 and writes the assembly text the code generator makes of it: 0, or -1.
 *
 * may_be_shared is what the driver would give the module for code that may
 * go into a shared object.
 */
static int
compile_to_text(
	const char *source,
	int may_be_shared,
	struct zc_buf *text)
{
	struct fe_test_unit unit;
	int status;

	/* Translates the source into the unit's module. */
	zc_buf_init(text);
	status = open_standard(&unit, source, 0, FE_STD_C17);
	if (status != 0)
		return -1;

	status = fe_test_compile(&unit);
	CHECK_I64(status, 0);
	CHECK_U64(fe_test_error_count(&unit), 0);
	if (status != 0) {
		fe_test_close(&unit);
		return -1;
	}

	/* Chooses the model of thread-local access and writes the assembly. */
	unit.module.may_be_shared = may_be_shared;
	status = cg_compile(&unit.module, 0, text, &unit.diag);
	CHECK_I64(status, 0);
	zc_buf_putc(text, 0);
	fe_test_close(&unit);

	/* Succeeded: the text is NUL terminated. */
	return status;
}

/* Parses a command line of words separated by single spaces (the program name is added) and gives the shared_code and pic_option the options hold: 0, or -1 when a usage error was reported. */
static int
parse_shared_code(
	const char *line,
	int *shared_code,
	int *pic_option)
{
	struct ccd_options options;
	struct zc_diag diag;
	char copy[256];
	char *words[16];
	char *cursor;
	FILE *log;
	size_t length;
	int count;
	int status;

	/* Cuts the line into words at the spaces. */
	length = strlen(line);
	CHECK(length < sizeof(copy));
	strcpy(copy, line);
	words[0] = (char *)"cc";
	count = 1;
	cursor = copy;
	while (*cursor != '\0') {
		if (*cursor == ' ') {
			cursor++;
			continue;
		}

		CHECK(count < 16);
		words[count] = cursor;
		count++;
		while (*cursor != '\0' && *cursor != ' ')
			cursor++;

		if (*cursor == ' ') {
			*cursor = '\0';
			cursor++;
		}
	}

	/* Parses the words; the diagnostics go to a file nobody reads. */
	log = tmpfile();
	CHECK(log != NULL);
	zc_diag_init(&diag, "cc", log);
	ccd_options_init(&options, CCD_UTILITY_CC, "cc");
	status = ccd_parse_options(&options, count, words, &diag);
	*shared_code = options.shared_code;
	*pic_option = options.pic_option;
	ccd_options_free(&options);
	fclose(log);

	/* Succeeded or not as the parser said. */
	return status;
}

/* Returns the thread_local mark of the module symbol called name, or -1 when the module has none of that name. */
static int
symbol_thread_local(
	const struct fe_test_unit *unit,
	const char *name)
{
	const struct ir_symbol *symbol;
	uint32_t index;

	/* Finds the symbol by its name. */
	index = ir_symbol_find(&unit->module, name);
	CHECK(index != IR_NONE);
	if (index == IR_NONE)
		return -1;

	/* Succeeded: the mark of the symbol. */
	symbol = ir_symbol_at(&unit->module, index);
	return symbol->thread_local;
}

/* Runs a shell command and reads what it printed into output; returns its exit status or -1. */
static int
run_command(
	const char *command,
	char *output,
	size_t size)
{
	FILE *pipe_file;
	size_t length;
	int status;

	/* Reads the standard output and the standard error together. */
	output[0] = '\0';
	pipe_file = popen(command, "r");
	CHECK(pipe_file != NULL);
	if (pipe_file == NULL)
		return -1;

	length = fread(output, 1, size - 1U, pipe_file);
	output[length] = '\0';
	status = pclose(pipe_file);
	if (status == -1)
		return -1;

	/* Succeeded: the exit status. */
	return (status >> 8) & 0xff;
}

/*
 * Checks the storage rules of _Thread_local.
 *
 * Values referenced: [C17] 6.7.1p2 (at most one storage class, except that
 * _Thread_local may appear with static or extern, so not twice, and not with
 * typedef, auto or register), p3 (in the declaration of an object with block
 * scope it shall include static or extern too; if it appears in any
 * declaration of an object it shall be in every declaration of it), p4 (not
 * in a function declaration), 6.7.9p4 (a static or thread storage duration
 * object is initialized with a constant expression), 6.6p9 (the address of a
 * thread storage object is not an address constant) and 6.4.1 (_Thread_local
 * is a keyword of C11 and later only).
 */
static void
test_thread_local_storage_rules(void)
{
	static const struct {
		const char *source;
		unsigned long errors;
	} cases[] = {
		/* File scope: alone, with static, with extern, in either order. */
		{"_Thread_local int a;\nstatic _Thread_local int b;\nextern _Thread_local int c;\n", 0},
		{"_Thread_local static int a;\n_Thread_local extern int c;\nint static _Thread_local d;\n", 0},
		/* Block scope: static or extern are needed (p3). */
		{"int f(void) { _Thread_local int d; return 0; }\n", 1},
		{"int f(void) { static _Thread_local int e; return e; }\n", 0},
		{"int f(void) { extern _Thread_local int e; return e; }\n", 0},
		{"int f(void) { _Thread_local static int e; return e; }\n", 0},
		/* A function, a typedef, auto and register refuse it (p2, p4), one error each. */
		{"_Thread_local void f(void);\n", 1},
		{"typedef _Thread_local int T;\n", 1},
		{"register _Thread_local int g;\n", 1},
		{"int f(void) { register _Thread_local int g; return 0; }\n", 1},
		{"int f(void) { auto _Thread_local int g; return 0; }\n", 1},
		/* It is not written twice (p2). */
		{"_Thread_local _Thread_local int h;\n", 1},
		/* A parameter and a member have no storage class. */
		{"void f(_Thread_local int p);\n", 1},
		{"struct S { _Thread_local int m; };\n", 1},
		/* All the declarations of one object agree (p3). */
		{"extern int x;\n_Thread_local int x;\n", 1},
		{"_Thread_local int y;\nextern int y;\n", 1},
		{"extern _Thread_local int z;\n_Thread_local int z;\n", 0},
		{"static int s;\nstatic _Thread_local int s;\n", 1},
		{"_Thread_local int w;\n_Thread_local int w;\n", 0},
		/* The initializer is a constant expression (6.7.9p4). */
		{"_Thread_local int i = 3;\n", 0},
		{"int k;\n_Thread_local int j = k;\n", 1},
		/* The address of a thread-local object is no address constant (6.6p9). */
		{"_Thread_local int a;\nstatic int *p = &a;\n", 1},
		{"int a;\nstatic int *p = &a;\n", 0}
	};
	struct fe_test_unit unit;
	struct fe_symbol *symbol;
	unsigned index;
	unsigned long errors;
	int status;

	/* Each source is counted under C17. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		errors = count_errors(cases[index].source, FE_STD_C17);
		if (errors != cases[index].errors)
			printf("  case %u: %s", index, cases[index].source);

		CHECK_U64(errors, cases[index].errors);
	}

	/* A function declared with _Thread_local is an ordinary function afterwards. */
	status = open_standard(&unit, "_Thread_local void f(void);\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		symbol = fe_scope_lookup(&unit.ctx, "f");
		CHECK(symbol != NULL);
		if (symbol != NULL)
			CHECK_I64(symbol->is_thread_local, 0);

		fe_test_close(&unit);
	}

	/* A disagreement between declarations names the earlier one. */
	status = open_standard(&unit, "extern int x;\n_Thread_local int x;\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK(fe_test_diag_contains(&unit, "previous declaration of 'x' was here") != 0);
		fe_test_close(&unit);
	}

	/* The refusals say which rule they are about. */
	status = open_standard(&unit, "int f(void) { auto _Thread_local int g; return 0; }\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK(fe_test_diag_contains(&unit, "auto or register") != 0);
		fe_test_close(&unit);
	}

	status = open_standard(&unit, "int f(void) { _Thread_local int g; return 0; }\n", FE_TEST_NO_CODEGEN, FE_STD_C17);
	if (status == 0) {
		fe_test_parse(&unit);
		CHECK(fe_test_diag_contains(&unit, "needs static or extern") != 0);
		fe_test_close(&unit);
	}

	/* A type name does not start with a storage class, so the parentheses do not read as one (the same for static). */
	errors = count_errors("unsigned long n = sizeof(_Thread_local int);\n", FE_STD_C17);
	CHECK(errors > 0);

	/* In C99 the word is no keyword, so the declaration does not read. */
	errors = count_errors("_Thread_local int a;\n", FE_STD_C99);
	CHECK(errors > 0);
}

/*
 * Checks the thread_local mark of the module symbols and the sections they go to.
 *
 * Values referenced: [TLS] 2 (initialized thread-local data is in .tdata, a
 * PROGBITS section, and zero-initialized in .tbss, a NOBITS one, both with
 * the TLS flag), [GABI] 4 (STT_TLS symbols).  The assembler spelling of the
 * type of a thread-local object is "@tls_object".
 */
static void
test_thread_local_ir_symbol(void)
{
	struct fe_test_unit unit;
	struct zc_buf text;
	const char *source;
	int status;

	/* A thread-local object with an initializer, one without, and an ordinary one. */
	source = "_Thread_local int a = 3;\n_Thread_local int b;\nint plain = 1;\nint f(void) { return a + b + plain; }\n";
	status = open_standard(&unit, source, 0, FE_STD_C17);
	if (status == 0) {
		status = fe_test_compile(&unit);
		CHECK_I64(status, 0);
		CHECK_U64(fe_test_error_count(&unit), 0);

		/* The symbol of each object says whether it has thread storage. */
		CHECK_U64(symbol_thread_local(&unit, "a"), 1);
		CHECK_U64(symbol_thread_local(&unit, "b"), 1);
		CHECK_U64(symbol_thread_local(&unit, "plain"), 0);
		fe_test_close(&unit);
	}

	/* The assembly puts a in .tdata, b in .tbss and the ordinary one in .data. */
	status = compile_to_text(source, 0, &text);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, ".section .tdata") != NULL);
		CHECK(strstr((const char *)text.data, ".type a, @tls_object") != NULL);
		CHECK(strstr((const char *)text.data, ".section .tbss") != NULL);
		CHECK(strstr((const char *)text.data, ".type b, @tls_object") != NULL);
		CHECK(strstr((const char *)text.data, ".type plain, @object") != NULL);
	}

	zc_buf_free(&text);

	/* A static thread-local object of a block is thread local too, under a name of its own. */
	status = compile_to_text("int f(void) { static _Thread_local int e; return e; }\n", 0, &text);
	if (status == 0) {
		CHECK(strstr((const char *)text.data, ".section .tbss") != NULL);
		CHECK(strstr((const char *)text.data, ", @tls_object") != NULL);
	}

	zc_buf_free(&text);
}

/*
 * Checks the shared_code the options give.
 *
 * Values referenced: -fPIC and -fpic make code that may go into a shared
 * object, until a later -fno-pic or -fno-PIC; -G and -shared make a shared
 * object whatever else is given; -fPIE and -fpie make code for an executable
 * only.
 */
static void
test_tls_driver_shared_code(void)
{
	static const struct {
		const char *line;
		int shared_code;
		int pic_option;
	} cases[] = {
		{"a.c", 0, 0},
		{"-c a.c", 0, 0},
		{"-fPIC a.c", 1, 1},
		{"-fpic a.c", 1, 1},
		{"-fPIC -fno-pic a.c", 0, -1},
		{"-fpic -fno-PIC a.c", 0, -1},
		{"-fno-pic -fpic a.c", 1, 1},
		{"-fno-PIC -fPIC a.c", 1, 1},
		{"-fPIC -fno-pic -fPIC a.c", 1, 1},
		{"-fno-pic a.c", 0, -1},
		{"-G a.c", 1, 0},
		{"-shared a.c", 1, 0},
		{"-shared -fno-pic a.c", 1, -1},
		{"-fno-pic -G a.c", 1, -1},
		{"-fPIE a.c", 0, 1},
		{"-fpie a.c", 0, 1},
		{"-fno-pie a.c", 0, -1}
	};
	unsigned index;
	int shared_code;
	int pic_option;
	int status;

	/* Each command line is read and the fields are compared. */
	for (index = 0; index < ZC_COUNTOF(cases); index++) {
		status = parse_shared_code(cases[index].line, &shared_code, &pic_option);
		CHECK_I64(status, 0);
		if (shared_code != cases[index].shared_code)
			printf("  case %u: %s\n", index, cases[index].line);

		CHECK_I64(shared_code, cases[index].shared_code);
		CHECK_I64(pic_option, cases[index].pic_option);
	}
}

/*
 * Checks the access model chosen for a thread-local object.
 *
 * Values referenced: [TLS] 4.4.6 (x86-64 local exec: movq %fs:0, %rax;
 * leaq x@tpoff(%rax), %rax), 4.3.6 (initial exec: x@gottpoff(%rip), added to
 * the thread pointer), 4.1.6 (general dynamic: leaq x@tlsgd(%rip), %rdi and
 * a call of __tls_get_addr@PLT).  Local exec and initial exec are only for
 * an executable, so a module that may be in a shared object uses general
 * dynamic.
 */
static void
test_tls_model_selection(void)
{
	static const char source[] = "_Thread_local int a;\nextern _Thread_local int e;\nint get(void) { return a; }\nint gete(void) { return e; }\n";
	struct zc_buf text;
	const char *assembly;
	int status;

	/* An executable: a is local exec, the external e is initial exec. */
	status = compile_to_text(source, 0, &text);
	if (status == 0) {
		assembly = (const char *)text.data;
		CHECK(strstr(assembly, "%fs:0") != NULL);
		CHECK(strstr(assembly, "a@tpoff(%rax)") != NULL);
		CHECK(strstr(assembly, "e@gottpoff(%rip)") != NULL);
		CHECK(strstr(assembly, "@tlsgd") == NULL);
		CHECK(strstr(assembly, "__tls_get_addr") == NULL);
	}

	zc_buf_free(&text);

	/* Code for a shared object: both are general dynamic. */
	status = compile_to_text(source, 1, &text);
	if (status == 0) {
		assembly = (const char *)text.data;
		CHECK(strstr(assembly, "a@tlsgd(%rip)") != NULL);
		CHECK(strstr(assembly, "e@tlsgd(%rip)") != NULL);
		CHECK(strstr(assembly, "call\t__tls_get_addr@PLT") != NULL);
		CHECK(strstr(assembly, "@tpoff") == NULL);
		CHECK(strstr(assembly, "@gottpoff") == NULL);
	}

	zc_buf_free(&text);
}

/*
 * Checks the object file the tools make: symbol type, sections and relocations.
 *
 * Values referenced: [X64] 4.4 Table 4.10 (R_X86_64_PLT32 4, TLSGD 19,
 * GOTTPOFF 22, TPOFF32 23), [GABI] 4 (STT_TLS symbols, SHF_TLS sections),
 * [TLS] 2 (.tdata and .tbss).  The cc program makes the object and elfdump,
 * which shares no code with it, reads it.
 */
static void
test_tls_object_file(void)
{
	static const char source[] = "_Thread_local int a = 3;\n_Thread_local int b;\nextern _Thread_local int e;\nint get(void) { return a; }\nint gete(void) { return e; }\n";
	char directory[PATH_MAX_TEST];
	char path[PATH_MAX_TEST];
	char command[PATH_MAX_TEST * 3];
	char output[16384];
	const char *host_bin;
	const char *temporary;
	FILE *file;
	size_t length;
	size_t written;
	int status;

	/* Without the tools there is nothing to run. */
	host_bin = getenv("ZCC_HOST_BIN");
	if (host_bin == NULL || host_bin[0] == '\0') {
		printf("SKIP test_tls_object_file: ZCC_HOST_BIN is not set\n");
		return;
	}

	snprintf(path, sizeof(path), "%s/elfdump", host_bin);
	status = access(path, X_OK);
	if (status != 0) {
		printf("  test_tls_object_file: elfdump is not built (run-host.sh builds it)\n");
		CHECK(status == 0);
		return;
	}

	/* The directory of the files, a private one, made afresh. */
	temporary = getenv("TMPDIR");
	if (temporary == NULL || temporary[0] == '\0')
		temporary = "/tmp";

	length = strlen(temporary);
	CHECK(length + 32U < sizeof(directory));
	snprintf(directory, sizeof(directory), "%s/zcc-test-fe-tls-XXXXXX", temporary);
	CHECK(mkdtemp(directory) != NULL);

	/* The source of the object. */
	snprintf(path, sizeof(path), "%s/t.c", directory);
	file = fopen(path, "w");
	CHECK(file != NULL);
	if (file == NULL)
		return;

	length = strlen(source);
	written = fwrite(source, 1, length, file);
	CHECK_U64(written, length);
	fclose(file);

	/* An object for an executable. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c t.c -o t.o 2>&1 && '%s/elfdump' -S -s -r t.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, "\"a\" value=0x0 size=4 bind=GLOBAL type=TLS") != NULL);
	CHECK(strstr(output, "\"b\" value=0x0 size=4 bind=GLOBAL type=TLS") != NULL);
	CHECK(strstr(output, ".tdata type=PROGBITS flags=WAT") != NULL);
	CHECK(strstr(output, ".tbss type=NOBITS flags=WAT") != NULL);
	CHECK(strstr(output, "type=R_X86_64_TPOFF32(23) symbol=\"a\"") != NULL);
	CHECK(strstr(output, "type=R_X86_64_GOTTPOFF(22) symbol=\"e\"") != NULL);
	CHECK(strstr(output, "R_X86_64_TLSGD") == NULL);

	/* An object for a shared object. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c -fPIC t.c -o p.o 2>&1 && '%s/elfdump' -s -r p.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, "\"a\" value=0x0 size=4 bind=GLOBAL type=TLS") != NULL);
	CHECK(strstr(output, "type=R_X86_64_TLSGD(19) symbol=\"a\"") != NULL);
	CHECK(strstr(output, "type=R_X86_64_TLSGD(19) symbol=\"e\"") != NULL);
	CHECK(strstr(output, "type=R_X86_64_PLT32(4) symbol=\"__tls_get_addr\"") != NULL);
	CHECK(strstr(output, "R_X86_64_TPOFF32") == NULL);
	CHECK(strstr(output, "R_X86_64_GOTTPOFF") == NULL);

	/* The same for -fpic, and for the object of a shared object (-shared names the kind of link, and the code is made for it). */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c -fpic t.c -o q.o 2>&1 && '%s/elfdump' -r q.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, "type=R_X86_64_TLSGD(19) symbol=\"a\"") != NULL);
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c -shared t.c -o s.o 2>&1 && '%s/elfdump' -r s.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, "type=R_X86_64_TLSGD(19) symbol=\"a\"") != NULL);

	/* -fno-pic after -fPIC takes the executable's models again. */
	snprintf(command, sizeof(command), "cd '%s' && '%s/cc' --target x86_64 --sysroot '%s' -std=c17 -c -fPIC -fno-pic t.c -o n.o 2>&1 && '%s/elfdump' -r n.o 2>&1", directory, host_bin, directory, host_bin);
	status = run_command(command, output, sizeof(output));
	CHECK_I64(status, 0);
	CHECK(strstr(output, "type=R_X86_64_TPOFF32(23) symbol=\"a\"") != NULL);
	CHECK(strstr(output, "R_X86_64_TLSGD") == NULL);
}

/*
 * Runs every test of this program and reports the counts.
 */
int
main(void)
{
	int status;

	/* Runs the tests in the order they are written. */
	test_thread_local_storage_rules();
	test_thread_local_ir_symbol();
	test_tls_driver_shared_code();
	test_tls_model_selection();
	test_tls_object_file();

	/* Prints the summary line the test runner reads. */
	status = check_report("test_fe_tls");

	/* Reports PASS, FAIL or TODO as the exit status. */
	return status;
}
