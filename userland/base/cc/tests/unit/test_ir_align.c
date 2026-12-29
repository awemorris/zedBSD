/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of over-aligned frame slot lowering (ir_align_slots).
 *
 * Checks the rewritten IR text across targets, exclusion of zero-sized and
 * aggregate-parameter slots, handling of multiple slots and repeated address
 * computations, error diagnostics on overflow, and end-to-end execution of C
 * programs with alignments up to 4096.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "cpp/pp.h"
#include "ir/ir.h"
#include "fe/fe.h"

/* One parsed IR module and its diagnostic stream. */
struct ir_program {
	struct zc_diag diag;
	FILE *log;
	struct ir_module module;
};

static int open_ir(struct ir_program *program, const char *target_name, const char *text);
static void close_ir(struct ir_program *program);
static int print_ir(const struct ir_module *module, char **text_out);
static int run_ir_main(const struct ir_module *module, int64_t *exit_code);
static int compile_and_run_c(const char *target_name, const char *const *parts, size_t part_count, int optimize, int64_t *exit_code);
static void test_text_transforms(void);
static void test_exclusions(void);
static void test_multiple_and_repeated(void);
static void test_diagnostics(void);
static void test_c_end_to_end(void);

/*
 * Runs all ir_align_slots unit tests and reports the summary.
 */
int
main(void)
{
	/* Runs IR transformation checks and C end-to-end interpreter checks. */
	test_text_transforms();
	test_exclusions();
	test_multiple_and_repeated();
	test_diagnostics();
	test_c_end_to_end();

	/* Reports the overall test result. */
	return check_report("test_ir_align");
}

/* Parses IR text for target_name and verifies it before transformation. */
static int
open_ir(
	struct ir_program *program,
	const char *target_name,
	const char *text)
{
	const struct zc_target *target;
	int status;

	memset(program, 0, sizeof(*program));
	target = zc_target_find(target_name);
	if (target == NULL)
		return -1;

	program->log = tmpfile();
	if (program->log == NULL)
		return -1;

	zc_diag_init(&program->diag, "test_ir_align", program->log);
	ir_module_init(&program->module, target, &program->diag);
	status = ir_parse(text, strlen(text), "test.ir", &program->module);
	if (status != 0)
		return -1;

	status = ir_verify(&program->module, &program->diag);
	return status;
}

/* Releases an ir_program and its diagnostic stream. */
static void
close_ir(
	struct ir_program *program)
{
	ir_module_free(&program->module);
	if (program->log != NULL)
		fclose(program->log);
}

/* Formats module into a newly allocated NUL-terminated string. */
static int
print_ir(
	const struct ir_module *module,
	char **text_out)
{
	struct zc_buf buf;
	char *copy;

	zc_buf_init(&buf);
	ir_print(module, &buf);
	zc_buf_putc(&buf, 0);

	copy = malloc(buf.length);
	if (copy == NULL) {
		zc_buf_free(&buf);
		return -1;
	}

	memcpy(copy, buf.data, buf.length);
	zc_buf_free(&buf);
	*text_out = copy;
	return 0;
}

/* Executes $main in module using the IR interpreter. */
static int
run_ir_main(
	const struct ir_module *module,
	int64_t *exit_code)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	int ran;

	ir_interp_options_init(&options);
	ran = ir_interp_run(module, &options, &result);
	if (ran != 0) {
		ir_interp_result_free(&result);
		return -1;
	}

	if (result.status != IR_INTERP_EXIT) {
		ir_interp_result_free(&result);
		return -1;
	}

	*exit_code = result.exit_code;
	ir_interp_result_free(&result);
	return 0;
}

/* Compiles C source parts for target_name, runs ir_align_slots, verifies IR, and executes main. */
static int
compile_and_run_c(
	const char *target_name,
	const char *const *parts,
	size_t part_count,
	int optimize,
	int64_t *exit_code)
{
	const struct zc_target *target;
	struct zc_diag diag;
	struct pp_options pp_opts;
	struct pp_state *pp;
	struct fe_options fe_opts;
	struct ir_module module;
	struct zc_buf source;
	FILE *log;
	size_t index;
	int status;

	target = zc_target_find(target_name);
	if (target == NULL)
		return -1;

	log = tmpfile();
	if (log == NULL)
		return -1;

	zc_buf_init(&source);
	for (index = 0; index < part_count; index++)
		zc_buf_puts(&source, parts[index]);
	zc_buf_putc(&source, 0);

	zc_diag_init(&diag, "test_ir_align.c", log);
	pp_options_init(&pp_opts, target);
	pp_opts.no_standard_includes = 1;
	pp_opts.standard = PP_STD_C17;
	pp = pp_open_memory(&pp_opts, "test.c", (const char *)source.data, source.length - 1, &diag);
	zc_buf_free(&source);
	if (pp == NULL) {
		pp_options_free(&pp_opts);
		fclose(log);
		return -1;
	}

	fe_options_init(&fe_opts);
	fe_opts.standard = FE_STD_C17;
	ir_module_init(&module, target, &diag);
	module.passes = ir_passes_for(target->arch, optimize);
	status = fe_translate(&fe_opts, pp, &module, &diag);
	pp_close(pp);
	pp_options_free(&pp_opts);
	if (status != 0 || diag.error_count != 0) {
		ir_module_free(&module);
		fclose(log);
		return -1;
	}

	ir_opt_run(&module, optimize);
	status = ir_lower_run(&module);
	if (status != 0) {
		ir_module_free(&module);
		fclose(log);
		return -1;
	}

	ir_align_slots(&module);
	if (diag.error_count != 0) {
		ir_module_free(&module);
		fclose(log);
		return -1;
	}

	status = ir_verify(&module, &diag);
	if (status != 0) {
		ir_module_free(&module);
		fclose(log);
		return -1;
	}

	status = run_ir_main(&module, exit_code);
	ir_module_free(&module);
	fclose(log);
	return status;
}

/* Checks before/after IR text across arm64, i386, m68k, and x86_64. */
static void
test_text_transforms(void)
{
	static const char ir_64[] =
		"func $f global () -> i64 {\n"
		"  slot s0 size 128 align 64 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = and.i64 v1, 63\n"
		"  ret v2\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i64 $f()\n"
		"  v2 = trunc.i32.i64 v1\n"
		"  ret v2\n"
		"}\n";
	static const char ir_32[] =
		"func $f global () -> i32 {\n"
		"  slot s0 size 128 align 64 taken\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = and.i32 v1, 63\n"
		"  ret v2\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i32 $f()\n"
		"  ret v1\n"
		"}\n";
	struct ir_program program;
	char *before;
	char *after;
	int64_t code;

	/* arm64 pads size 128 by 64 - 16 = 48 -> 176, lowers align to 16, and inserts add 63 + and -64. */
	CHECK_I64(open_ir(&program, "arm64", ir_64), 0);
	CHECK_I64(print_ir(&program.module, &before), 0);
	CHECK(strstr(before, "slot s0 size 128 align 64") != NULL);
	ir_align_slots(&program.module);
	CHECK_I64(ir_verify(&program.module, &program.diag), 0);
	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK(strstr(after, "slot s0 size 176 align 16 taken") != NULL);
	CHECK(strstr(after, "add.i64 v3, 63") != NULL);
	CHECK(strstr(after, "and.i64 v4, -64") != NULL);
	CHECK_I64(run_ir_main(&program.module, &code), 0);
	CHECK_I64(code, 0);
	free(before);
	free(after);
	close_ir(&program);

	/* i386 pads size 128 by 64 - 4 = 60 -> 188 and lowers align to 4. */
	CHECK_I64(open_ir(&program, "i386", ir_32), 0);
	ir_align_slots(&program.module);
	CHECK_I64(ir_verify(&program.module, &program.diag), 0);
	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK(strstr(after, "slot s0 size 188 align 4 taken") != NULL);
	CHECK(strstr(after, "add.i32 v3, 63") != NULL);
	CHECK(strstr(after, "and.i32 v4, -64") != NULL);
	CHECK_I64(run_ir_main(&program.module, &code), 0);
	CHECK_I64(code, 0);
	free(after);
	close_ir(&program);

	/* m68k pads size 128 by 64 - 2 = 62 -> 190 and lowers align to 4. */
	CHECK_I64(open_ir(&program, "m68k", ir_32), 0);
	ir_align_slots(&program.module);
	CHECK_I64(ir_verify(&program.module, &program.diag), 0);
	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK(strstr(after, "slot s0 size 190 align 4 taken") != NULL);
	CHECK_I64(run_ir_main(&program.module, &code), 0);
	CHECK_I64(code, 0);
	free(after);
	close_ir(&program);

	/* x86_64 leaves over-aligned slots untouched because its selector rounds them. */
	CHECK_I64(open_ir(&program, "x86_64", ir_64), 0);
	CHECK_I64(print_ir(&program.module, &before), 0);
	ir_align_slots(&program.module);
	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK_I64(strcmp(before, after), 0);
	free(before);
	free(after);
	close_ir(&program);
}

/* Checks that zero-sized slots and aggregate parameter slots are not transformed. */
static void
test_exclusions(void)
{
	static const char ir_excluded[] =
		"agg A0 size 64 align 64 leaves 0:i64\n"
		"func $f global (blk A0 s0) -> i64 {\n"
		"  slot s0 size 64 align 64 taken\n"
		"  slot s1 size 0 align 64 taken\n"
		"  slot s2 size 4 align 4 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  v2 = slotaddr s1\n"
		"  v3 = slotaddr s2\n"
		"  store.i32 [v3+0], 1 align 4\n"
		"  v4 = load.i64 [v1+0] align 64\n"
		"  ret v4\n"
		"}\n";
	struct ir_program program;
	char *before;
	char *after;

	if (open_ir(&program, "riscv64", ir_excluded) != 0) {
		CHECK(0);
		close_ir(&program);
		return;
	}
	CHECK_I64(print_ir(&program.module, &before), 0);
	ir_align_slots(&program.module);
	CHECK_I64(ir_verify(&program.module, &program.diag), 0);
	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK_I64(strcmp(before, after), 0);
	free(before);
	free(after);
	close_ir(&program);
}

/* Checks multiple over-aligned slots and repeated IR_SLOTADDR on the same slot. */
static void
test_multiple_and_repeated(void)
{
	static const char *const ir_multi_parts[] = {
		"func $f global () -> i64 {\n"
		"  slot s0 size 16 align 64 taken\n"
		"  slot s1 size 32 align 4096 taken\n"
		"  slot s2 size 8 align 32 local\n"
		"b0:\n"
		"  v1 = slotaddr s0\n"
		"  store.i64 [v1+0], 77 align 8\n"
		"  v2 = slotaddr s0\n"
		"  v3 = slotaddr s1\n"
		"  v13 = slotaddr s2\n"
		"  store.i64 [v13+0], 0 align 8\n",
		"  v4 = icmp.eq.i64 v1, v2\n"
		"  v5 = and.i64 v1, 63\n"
		"  v6 = and.i64 v3, 4095\n"
		"  v7 = or.i64 v5, v6\n"
		"  v8 = icmp.eq.i64 v7, 0\n"
		"  v9 = load.i64 [v2+0] align 8\n"
		"  v10 = and.i32 v4, v8\n"
		"  v11 = zext.i64.i32 v10\n"
		"  v12 = mul.i64 v11, v9\n"
		"  ret v12\n"
		"}\n"
		"func $main global () -> i32 {\n"
		"b0:\n"
		"  v1 = call.i64 $f()\n"
		"  v2 = trunc.i32.i64 v1\n"
		"  ret v2\n"
		"}\n"
	};
	struct ir_program program;
	struct ir_func *func;
	struct zc_buf text;
	char *after;
	int64_t code;

	zc_buf_init(&text);
	zc_buf_puts(&text, ir_multi_parts[0]);
	zc_buf_puts(&text, ir_multi_parts[1]);
	zc_buf_putc(&text, 0);
	if (open_ir(&program, "arm64", (const char *)text.data) != 0) {
		zc_buf_free(&text);
		CHECK(0);
		close_ir(&program);
		return;
	}
	zc_buf_free(&text);
	ir_align_slots(&program.module);
	CHECK_I64(ir_verify(&program.module, &program.diag), 0);

	func = ir_symbol_at(&program.module, ir_symbol_find(&program.module, "f"))->func;
	CHECK_U64(ir_slot_at(func, 0)->size, 16 + 64 - 16);
	CHECK_U64(ir_slot_at(func, 0)->align, 16);
	CHECK_I64(ir_slot_at(func, 0)->address_taken, 1);
	CHECK_U64(ir_slot_at(func, 1)->size, 32 + 4096 - 16);
	CHECK_U64(ir_slot_at(func, 1)->align, 16);
	CHECK_U64(ir_slot_at(func, 2)->size, 8 + 32 - 16);
	CHECK_U64(ir_slot_at(func, 2)->align, 16);
	CHECK_I64(ir_slot_at(func, 2)->address_taken, 1);

	CHECK_I64(print_ir(&program.module, &after), 0);
	CHECK(strstr(after, "add.i64 v14, 63") != NULL);
	CHECK(strstr(after, "add.i64 v16, 63") != NULL);
	CHECK(strstr(after, "add.i64 v18, 4095") != NULL);
	CHECK(strstr(after, "add.i64 v20, 31") != NULL);
	CHECK_I64(run_ir_main(&program.module, &code), 0);
	CHECK_I64(code, 77);
	free(after);
	close_ir(&program);
}

/* Checks that size overflow reports a diagnostic instead of an internal error. */
static void
test_diagnostics(void)
{
	struct ir_program program;
	struct ir_func *func;
	uint32_t sym;

	CHECK_I64(open_ir(&program, "arm64", "func $f global () -> i32 {\nb0:\n  ret 0\n}\n"), 0);
	sym = ir_symbol_find(&program.module, "f");
	func = ir_symbol_at(&program.module, sym)->func;
	ir_slot_new(func, ~(uint64_t)0 - 10, 64, "huge");
	ir_align_slots(&program.module);
	CHECK(program.diag.error_count > 0);
	close_ir(&program);
}

/* Compiles and executes C programs covering alignments, types, recursion, inline, VLA, and loops. */
static void
test_c_end_to_end(void)
{
	static const char *const c_parts[] = {
		"typedef __SIZE_TYPE__ size_t;\n"
		"struct __attribute__((aligned(256))) S256 { long a; char b[17]; };\n"
		"static inline __attribute__((always_inline)) int check_inline(int k) {\n"
		"  __attribute__((aligned(64))) int v = k + 5;\n"
		"  if (((size_t)&v & 63) != 0) return -1;\n"
		"  return v;\n"
		"}\n",
		"static int recurse(int depth) {\n"
		"  int before = 0x12345678;\n"
		"  __attribute__((aligned(256))) char buf[32];\n"
		"  int after = 0x13572468;\n"
		"  buf[0] = (char)depth;\n"
		"  buf[31] = (char)(depth + 1);\n"
		"  if (((size_t)buf & 255) != 0) return 1;\n"
		"  if (depth > 0 && recurse(depth - 1) != 0) return 2;\n"
		"  if (before != 0x12345678 || after != 0x13572468) return 3;\n"
		"  if (buf[0] != (char)depth || buf[31] != (char)(depth + 1)) return 4;\n"
		"  return 0;\n"
		"}\n",
		"int main(void) {\n"
		"  int g0 = 11;\n"
		"  __attribute__((aligned(32))) char a32[128];\n"
		"  __attribute__((aligned(64))) double d64 = 3.5;\n"
		"  __attribute__((aligned(4096))) int p4096 = 42;\n"
		"  __attribute__((aligned(64))) _Atomic int at64 = 7;\n"
		"  struct S256 s256 = { 99, { 1, 2 } };\n"
		"  int g1 = 22;\n"
		"  int n = 4;\n"
		"  int vla[n];\n"
		"  int i;\n",
		"  if (((size_t)a32 & 31) != 0) return 10;\n"
		"  if (((size_t)&d64 & 63) != 0) return 11;\n"
		"  if (((size_t)&p4096 & 4095) != 0) return 12;\n"
		"  if (((size_t)&at64 & 63) != 0) return 13;\n"
		"  if (((size_t)&s256 & 255) != 0) return 14;\n"
		"  if (((size_t)&(struct S256){ 5, { 0 } } & 255) != 0) return 15;\n",
		"  a32[0] = 3; a32[127] = 4;\n"
		"  vla[0] = 8; vla[3] = 9;\n"
		"  if (g0 != 11 || g1 != 22 || p4096 != 42 || at64 != 7 || s256.a != 99) return 16;\n"
		"  if (a32[0] != 3 || a32[127] != 4 || vla[0] != 8 || vla[3] != 9) return 17;\n",
		"  for (i = 0; i < 4; i++) {\n"
		"    __attribute__((aligned(128))) int loop_v = i;\n"
		"    if (((size_t)&loop_v & 127) != 0 || loop_v != i) return 18;\n"
		"  }\n"
		"  if (check_inline(3) != 8) return 19;\n"
		"  if (recurse(20) != 0) return 20;\n"
		"  return 0;\n"
		"}\n"
	};
	static const char *const targets[] = { "arm64", "riscv64", "x86_64", "i386", "ppc64", "m68k" };
	size_t index;
	int64_t code;

	for (index = 0; index < sizeof(targets) / sizeof(targets[0]); index++) {
		CHECK_I64(compile_and_run_c(targets[index], c_parts, sizeof(c_parts) / sizeof(c_parts[0]), 0, &code), 0);
		CHECK_I64(code, 0);
		CHECK_I64(compile_and_run_c(targets[index], c_parts, sizeof(c_parts) / sizeof(c_parts[0]), 2, &code), 0);
		CHECK_I64(code, 0);
	}
}
