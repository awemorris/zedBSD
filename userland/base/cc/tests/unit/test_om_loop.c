/*
 * zedBSD
 * Copyright (C) 2026 Awe Morris
 *
 * SPDX-License-Identifier: Zlib
 */

/*
 * Unit tests of the worksharing loop builder, also used for sections, and
 * the last iteration mark ([OMP52] 11.5, 5.4.5).
 *
 * Loops are built in a parallel region, outlined, and run with the
 * interpreter as a team of 1 and as a sequential team of 4.
 *
 * Cases to write, each with its expected values derived from the
 * specification or by hand (never from the compiler's output):
 * 1. The IR shape of begin, body, latch and end, checked by ir_verify.
 * 2. Each logical iteration from 0 to count - 1 runs once, in order, with
 *    the schedules static, dynamic, guided, auto and runtime.
 * 3. last is 1 only in the thread that ran iteration count - 1.
 * 4. count 0: no iteration, and last is 1 in thread 0.
 * 5. continue in the body goes to the latch.
 * 6. A sections shape: count the number of sections, a switch on the index.
 */

#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>

#define CHECK_IMPLEMENTATION
#include "tests/check.h"
#include "lib/zc.h"
#include "lib/zc_target.h"
#include "ir/ir.h"
#include "omp/om.h"

/* The room for the text of one program or one function. */
#define TEXT_SIZE 16384

/*
 * The declarations every program starts with: the functions it may call,
 * the global array the threads record in (log, 32 numbers) with the count of
 * the numbers recorded so far (k), and a counter the continue case adds to.
 */
#define DECLS \
	"declare func $__zomp_thread_num\n" \
	"declare func $__zomp_team_size\n" \
	"declare func $putchar\n" \
	"object $log size 128 align 4 local zero\n" \
	"object $k size 4 align 4 local zero\n" \
	"object $latches size 4 align 4 local zero\n"

/* $rec(v) appends v to the log. */
#define REC \
	"func $rec local (i32 v1) -> void {\n" \
	"b0:\n" \
	"  v2 = load.i32 [$k+0] align 4\n" \
	"  v3 = zext.i64.i32 v2\n" \
	"  v4 = shl.i64 v3, 2\n" \
	"  v5 = globaladdr $log\n" \
	"  v6 = add.i64 v5, v4\n" \
	"  store.i32 [v6+0], v1 align 4\n" \
	"  v7 = add.i32 v2, 1\n" \
	"  store.i32 [$k+0], v7 align 4\n" \
	"  ret\n" \
	"}\n"

/* $dump() prints the log with putchar, one byte per number, and returns the count. */
#define DUMP \
	"func $dump local () -> i32 {\n" \
	"b0:\n" \
	"  v1 = load.i32 [$k+0] align 4\n" \
	"  v2 = const.i32 0\n" \
	"  br b1\n" \
	"b1:\n" \
	"  v3 = icmp.slt.i32 v2, v1\n" \
	"  cbr v3, b2, b3\n" \
	"b2:\n" \
	"  v4 = zext.i64.i32 v2\n" \
	"  v5 = shl.i64 v4, 2\n" \
	"  v6 = globaladdr $log\n" \
	"  v7 = add.i64 v6, v5\n" \
	"  v8 = load.i32 [v7+0] align 4\n" \
	"  v9 = call.i32 $putchar(i32 v8)\n" \
	"  v2 = add.i32 v2, 1\n" \
	"  br b1\n" \
	"b3:\n" \
	"  ret v1\n" \
	"}\n"

/*
 * A runtime that gives each thread of a team of n one block of the
 * iterations, as the static schedule does.  With count c, q = ceil(c / n)
 * = (c + n - 1) / n and thread t gets [t q, min((t + 1) q, c)); a thread
 * whose block is empty (b >= e) gets nothing.  For c = 10 and n = 4, q is
 * 3 and the blocks are [0,3) [3,6) [6,9) [9,10); for c = 9, [0,3) [3,6)
 * [6,9) and an empty block for thread 3; for c = 3, q is 1 and the blocks
 * are [0,1) [1,2) [2,3) and an empty one; for c = 0, q is 0 and every
 * block is empty.  $fc holds the count and $fg is 1 once the thread has
 * been given its block (it is reset by each call of the loop entry).
 */
#define FAKE_STATIC \
	"object $fc size 8 align 8 local zero\n", \
	"object $fg size 4 align 4 local zero\n", \
	"func $__zomp_ws_loop global (i64 v1, i32 v2, i64 v3) -> void {\n", \
	"b0:\n", \
	"  store.i64 [$fc+0], v1 align 8\n", \
	"  store.i32 [$fg+0], 0 align 4\n", \
	"  ret\n", \
	"}\n", \
	"func $__zomp_ws_next global (i64 v1, i64 v2) -> i32 {\n", \
	"b0:\n", \
	"  v3 = load.i32 [$fg+0] align 4\n", \
	"  cbr v3, b5, b1\n", \
	"b1:\n", \
	"  store.i32 [$fg+0], 1 align 4\n", \
	"  v4 = call.i32 $__zomp_team_size()\n", \
	"  v5 = call.i32 $__zomp_thread_num()\n", \
	"  v6 = load.i64 [$fc+0] align 8\n", \
	"  v7 = zext.i64.i32 v4\n", \
	"  v8 = add.i64 v6, v7\n", \
	"  v9 = sub.i64 v8, 1\n", \
	"  v10 = udiv.i64 v9, v7\n", \
	"  v11 = zext.i64.i32 v5\n", \
	"  v12 = mul.i64 v11, v10\n", \
	"  v13 = add.i64 v12, v10\n", \
	"  v14 = icmp.ult.i64 v13, v6\n", \
	"  v15 = copy.i64 v6\n", \
	"  cbr v14, b2, b3\n", \
	"b2:\n", \
	"  v15 = copy.i64 v13\n", \
	"  br b3\n", \
	"b3:\n", \
	"  v16 = icmp.uge.i64 v12, v15\n", \
	"  cbr v16, b5, b4\n", \
	"b4:\n", \
	"  store.i64 [v1+0], v12 align 8\n", \
	"  store.i64 [v2+0], v15 align 8\n", \
	"  ret 1\n", \
	"b5:\n", \
	"  ret 0\n", \
	"}\n"

/*
 * A runtime that gives thread 0 the iterations in chunks of 3, one chunk
 * for each call, and gives the other threads nothing.  $fc holds the count
 * and $fp the start of the next chunk.  For c = 7 the chunks are [0,3)
 * [3,6) [6,7); for c = 6 they are [0,3) [3,6), the second ending exactly
 * at the count.
 */
#define FAKE_CHUNKS \
	"object $fc size 8 align 8 local zero\n", \
	"object $fp size 8 align 8 local zero\n", \
	"func $__zomp_ws_loop global (i64 v1, i32 v2, i64 v3) -> void {\n", \
	"b0:\n", \
	"  store.i64 [$fc+0], v1 align 8\n", \
	"  store.i64 [$fp+0], 0 align 8\n", \
	"  ret\n", \
	"}\n", \
	"func $__zomp_ws_next global (i64 v1, i64 v2) -> i32 {\n", \
	"b0:\n", \
	"  v3 = call.i32 $__zomp_thread_num()\n", \
	"  cbr v3, b5, b1\n", \
	"b1:\n", \
	"  v4 = load.i64 [$fp+0] align 8\n", \
	"  v5 = load.i64 [$fc+0] align 8\n", \
	"  v6 = icmp.uge.i64 v4, v5\n", \
	"  cbr v6, b5, b2\n", \
	"b2:\n", \
	"  v7 = add.i64 v4, 3\n", \
	"  v8 = icmp.ult.i64 v7, v5\n", \
	"  v9 = copy.i64 v5\n", \
	"  cbr v8, b3, b4\n", \
	"b3:\n", \
	"  v9 = copy.i64 v7\n", \
	"  br b4\n", \
	"b4:\n", \
	"  store.i64 [$fp+0], v9 align 8\n", \
	"  store.i64 [v1+0], v4 align 8\n", \
	"  store.i64 [v2+0], v9 align 8\n", \
	"  ret 1\n", \
	"b5:\n", \
	"  ret 0\n", \
	"}\n"

/* The lines of the two fake runtimes. */
static const char *const fake_static_lines[] = { FAKE_STATIC, NULL };
static const char *const fake_chunks_lines[] = { FAKE_CHUNKS, NULL };

/* Which runtime a program is run against. */
enum runtime_kind {
	RUNTIME_BUILTIN,		/* the interpreter's own */
	RUNTIME_STATIC,			/* FAKE_STATIC */
	RUNTIME_CHUNKS			/* FAKE_CHUNKS */
};

/* Where the count of a run's loop comes from. */
enum count_mode {
	COUNT_IMM,			/* an immediate */
	COUNT_BEFORE,			/* a register made before the region (a field of the context) */
	COUNT_INSIDE			/* a register made inside the region (the thread's own) */
};

/* What the loop's body does. */
enum body_kind {
	BODY_INDEX,			/* records the index */
	BODY_CHUNKS,			/* records 50 + begin in the chunk block, 10 + 3 * index in the body */
	BODY_CONTINUE,			/* an odd index goes to the latch; the latch counts */
	BODY_SECTIONS			/* a switch on the index, one block for each value */
};

/* The kinds of internal error a child process is made to reach. */
enum abort_case {
	ABORT_NO_OPTIONS,
	ABORT_SCHEDULE_ZERO,
	ABORT_SCHEDULE_SIX,
	ABORT_SCHEDULE_HIGH_BIT,
	ABORT_SCHEDULE_BOTH_MODIFIERS,
	ABORT_SCHEDULE_ORDERED_BIT,
	ABORT_COUNT_I32,
	ABORT_COUNT_NONE,
	ABORT_CHUNK_NONE,
	ABORT_CHUNK_I32,
	ABORT_BODY_FIRST,
	ABORT_BODY_TWICE,
	ABORT_LATCH_FIRST,
	ABORT_END_FIRST
};

/*
 * A module made from text or from nothing, and the memory stream its
 * diagnostics go to.
 */
struct fixture {
	struct zc_diag diag;
	FILE *log;
	char *log_text;
	size_t log_size;
	struct ir_module module;
};

/*
 * The log one run is expected to print (each number one byte) when run as a
 * team of the given size.
 */
struct run_expect {
	unsigned team;
	const unsigned char *log;
	size_t count;
};

/*
 * One program of the run cases: the loop (count, schedule, body), the
 * runtime it runs against and what the teams print.
 */
struct run_spec {
	const char *label;
	enum runtime_kind runtime;
	enum count_mode count_mode;
	uint64_t count;
	uint32_t schedule;
	enum body_kind body;
	int check_report;		/* 1: the count is a field of the context (the report says so) */
	struct run_expect expect[2];
	unsigned expect_count;
};

/*
 * The shape of one loop built on its own, for the text cases.
 */
struct text_spec {
	int count_vreg;			/* 1: the count is a register made first (v1 = const.i64 9) */
	uint64_t count;			/* the count when it is an immediate */
	uint32_t schedule;
	int chunk_vreg;			/* 1: the chunk size is a register made first (const.i64 2) */
	uint64_t chunk;			/* the chunk size when it is an immediate */
	int ordered;
	int with_continue;		/* 1: the body ends with a branch to the latch before om_loop_latch */
};

/* Static functions. */
static void join_lines(char *out, size_t size, const char *const *lines);
static void fixture_open_empty(struct fixture *f);
static int fixture_open(struct fixture *f, const char *text);
static void fixture_close(struct fixture *f);
static void expect_verified(struct fixture *f);
static void build_text(const struct text_spec *s, char *out, size_t size);
static void expect_text(const char *label, const struct text_spec *s, const char *const *lines);
static void expect_call_line(const char *label, const struct text_spec *s, const char *line);
static void emit_rec(struct ir_builder *b, struct ir_operand value);
static ir_vreg emit_trunc32(struct ir_builder *b, struct ir_operand value);
static void build_main(struct fixture *f, const struct run_spec *s);
static void run_module(struct fixture *f, const struct run_spec *s, const struct run_expect *expect);
static void run_case(const struct run_spec *s);
static int child_aborts(enum abort_case which, const char *message);

/*
 * Joins the lines (ending with NULL) into out, which holds size bytes.
 */
static void
join_lines(
	char *out,
	size_t size,
	const char *const *lines)
{
	size_t used;
	size_t length;
	size_t i;

	/* Appends each line in turn. */
	used = 0;
	out[0] = '\0';
	for (i = 0;
	     lines[i] != NULL;
	     i++) {
		length = strlen(lines[i]);
		CHECK(used + length + 1 <= size);
		if (used + length + 1 > size)
			break;

		memcpy(out + used, lines[i], length + 1);
		used += length;
	}
}

/*
 * Opens an empty x86_64 module and the memory stream the diagnostics go to.
 */
static void
fixture_open_empty(
	struct fixture *f)
{
	/* The diagnostics go to memory. */
	f->log_text = NULL;
	f->log_size = 0;
	f->log = open_memstream(&f->log_text, &f->log_size);
	CHECK(f->log != NULL);
	zc_diag_init(&f->diag, "test_om_loop", f->log);
	ir_module_init(&f->module, &zc_target_x86_64, &f->diag);
}

/*
 * Opens a module from text and checks that it reads and verifies; returns 1
 * when it did.  The module is open (and to be closed) either way.
 */
static int
fixture_open(
	struct fixture *f,
	const char *text)
{
	int parsed;
	int verified;

	fixture_open_empty(f);

	/* Reads the text and checks it against the IR rules. */
	parsed = ir_parse(text, strlen(text), "test.ir", &f->module);
	CHECK_I64(parsed, 0);
	verified = -1;
	if (parsed == 0) {
		verified = ir_verify(&f->module, &f->diag);
		CHECK_I64(verified, 0);
	}

	if (parsed != 0 || verified != 0) {
		fflush(f->log);
		printf("  diagnostics: %s\n  program:\n%s\n", f->log_text, text);
		return 0;
	}

	return 1;
}

/*
 * Frees what fixture_open made.
 */
static void
fixture_close(
	struct fixture *f)
{
	ir_module_free(&f->module);
	fclose(f->log);
	free(f->log_text);
}

/*
 * Checks that the module passes ir_verify; a failure is shown with the
 * diagnostics.
 */
static void
expect_verified(
	struct fixture *f)
{
	int status;

	status = ir_verify(&f->module, &f->diag);
	CHECK_I64(status, 0);
	if (status != 0) {
		fflush(f->log);
		printf("  diagnostics: %s\n", f->log_text);
	}
}

/*
 * Builds one loop on its own in a function "f" that returns nothing,
 * checks that it verifies and writes the printed text of the function to
 * out (size bytes).
 */
static void
build_text(
	const struct text_spec *s,
	char *out,
	size_t size)
{
	struct fixture f;
	struct ir_func *func;
	struct ir_builder b;
	struct om_loop l;
	struct om_loop_options o;
	struct zc_buf text;

	fixture_open_empty(&f);
	func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_VOID, NULL, 0);
	ir_builder_init(&b, &f.module, func);
	ir_builder_set_block(&b, ir_block_new(func));

	/* The count and the chunk size, in a register when asked for. */
	memset(&o, 0, sizeof(o));
	if (s->count_vreg)
		o.count = ir_opd_vreg(ir_emit_const(&b, IR_I64, 9, 0));
	else
		o.count = ir_opd_imm(s->count);

	if (s->chunk_vreg)
		o.chunk = ir_opd_vreg(ir_emit_const(&b, IR_I64, 2, 0));
	else
		o.chunk = ir_opd_imm(s->chunk);

	o.schedule = s->schedule;
	o.ordered = s->ordered;

	/* An empty body, with a continue when asked for. */
	om_loop_begin(&b, &l, &o);
	om_loop_body(&b, &l);
	if (s->with_continue)
		ir_emit_br(&b, l.latch_block);

	om_loop_latch(&b, &l);
	om_loop_end(&b, &l);
	ir_emit_ret(&b, ir_opd_none());
	expect_verified(&f);

	/* The text. */
	zc_buf_init(&text);
	ir_print_func(&f.module, func, &text);
	zc_buf_putc(&text, '\0');
	CHECK(text.length <= size);
	if (text.length <= size)
		memcpy(out, text.data, text.length);
	else
		out[0] = '\0';

	zc_buf_free(&text);
	fixture_close(&f);
}

/*
 * Builds the loop of s and checks the printed function against the lines.
 */
static void
expect_text(
	const char *label,
	const struct text_spec *s,
	const char *const *lines)
{
	char actual[TEXT_SIZE];
	char expected[TEXT_SIZE];
	unsigned long before;

	before = check_failures;
	build_text(s, actual, sizeof(actual));
	join_lines(expected, sizeof(expected), lines);
	CHECK_STR(actual, expected);
	if (check_failures != before)
		printf("  case: %s, actual text:\n%s\n", label, actual);
}

/*
 * Builds the loop of s and checks that the printed function holds the line.
 */
static void
expect_call_line(
	const char *label,
	const struct text_spec *s,
	const char *line)
{
	char actual[TEXT_SIZE];
	unsigned long before;

	before = check_failures;
	build_text(s, actual, sizeof(actual));
	CHECK(strstr(actual, line) != NULL);
	if (check_failures != before)
		printf("  case: %s, expected the line %s, actual text:\n%s\n", label, line, actual);
}

/*
 * Emits a call of the program's $rec with value (an I32).
 */
static void
emit_rec(
	struct ir_builder *b,
	struct ir_operand value)
{
	struct ir_call *call;

	call = ir_call_new(b->module, 1);
	call->callee = ir_opd_global(ir_symbol_get(b->module, "rec", IR_SYM_FUNCTION), 0);
	call->args[0].value = value;
	call->args[0].type = IR_I32;
	call->args[0].ext = IR_EXT_NONE;
	call->fixed_count = 1;
	call->variadic = 0;
	call->unprototyped = 0;
	call->ret_type = IR_VOID;
	call->ret_ext = IR_EXT_NONE;
	ir_emit_call(b, call);
}

/*
 * Emits the truncation of an I64 to I32 and returns the register.
 */
static ir_vreg
emit_trunc32(
	struct ir_builder *b,
	struct ir_operand value)
{
	return ir_emit_convert(b, IR_TRUNC, IR_I32, IR_I64, value);
}

/*
 * Adds the function main to the module (made from the text of the run's
 * program): a parallel region with one worksharing loop, the record of the
 * last mark, the end of the construct, and the dump of the log.
 *
 * The body records the logical iterations by hand: index, or 50 + begin
 * and 10 + 3 * index, or the odd-index continue, or a switch on the index.
 * The done block records 200 + 10 * thread + last (thread number and mark),
 * except in the continue case, which records 100 + the number of latches.
 */
static void
build_main(
	struct fixture *f,
	const struct run_spec *s)
{
	struct ir_func *func;
	struct ir_builder b;
	struct om_region_options region_options;
	struct om_loop_options o;
	struct om_loop l;
	struct ir_block *section[3];
	struct ir_block *even;
	struct ir_switch *table;
	struct ir_call *call;
	uint32_t region;
	uint32_t latches;
	ir_vreg last_address;
	ir_vreg thread;
	ir_vreg mark;
	ir_vreg value;
	ir_vreg other;
	ir_vreg count;
	unsigned i;

	func = ir_func_new(&f->module, ir_symbol_get(&f->module, "main", IR_SYM_FUNCTION), IR_I32, NULL, 0);
	ir_builder_init(&b, &f->module, func);
	ir_builder_set_block(&b, ir_block_new(func));

	/* The count made before the region becomes a field of the context. */
	memset(&o, 0, sizeof(o));
	count = 0;
	if (s->count_mode == COUNT_BEFORE)
		count = ir_emit_const(&b, IR_I64, s->count, 0);

	memset(&region_options, 0, sizeof(region_options));
	region = om_region_begin(&b, IR_OMP_PARALLEL, &region_options);

	/* The count made inside the region is the thread's own. */
	if (s->count_mode == COUNT_INSIDE)
		count = ir_emit_const(&b, IR_I64, s->count, 0);

	if (s->count_mode == COUNT_IMM)
		o.count = ir_opd_imm(s->count);
	else
		o.count = ir_opd_vreg(count);

	o.schedule = s->schedule;
	o.chunk = ir_opd_imm(0);
	om_loop_begin(&b, &l, &o);

	/* The chunk block records where the chunk begins. */
	if (s->body == BODY_CHUNKS) {
		value = ir_emit_binary(&b, IR_ADD, IR_I64, ir_opd_vreg(l.begin), ir_opd_imm(50));
		emit_rec(&b, ir_opd_vreg(emit_trunc32(&b, ir_opd_vreg(value))));
	}

	om_loop_body(&b, &l);
	latches = ir_symbol_get(&f->module, "latches", IR_SYM_OBJECT);
	switch (s->body) {
	case BODY_INDEX:
		emit_rec(&b, ir_opd_vreg(emit_trunc32(&b, ir_opd_vreg(l.index))));
		om_loop_latch(&b, &l);
		break;
	case BODY_CHUNKS:
		value = ir_emit_binary(&b, IR_MUL, IR_I64, ir_opd_vreg(l.index), ir_opd_imm(3));
		other = ir_emit_binary(&b, IR_ADD, IR_I64, ir_opd_vreg(value), ir_opd_imm(10));
		emit_rec(&b, ir_opd_vreg(emit_trunc32(&b, ir_opd_vreg(other))));
		om_loop_latch(&b, &l);
		break;
	case BODY_CONTINUE:
		/* An odd index is a continue (a branch to the latch); an even one is recorded. */
		value = ir_emit_binary(&b, IR_AND, IR_I64, ir_opd_vreg(l.index), ir_opd_imm(1));
		other = ir_emit_compare(&b, IR_ICMP, IR_NE, IR_I64, ir_opd_vreg(value), ir_opd_imm(0));
		even = ir_block_new(func);
		ir_emit_cbr(&b, ir_opd_vreg(other), l.latch_block, even);
		ir_builder_set_block(&b, even);
		emit_rec(&b, ir_opd_vreg(emit_trunc32(&b, ir_opd_vreg(l.index))));
		om_loop_latch(&b, &l);

		/* The latch counts itself. */
		value = ir_emit_load(&b, IR_I32, ir_opd_global(latches, 0), 0, 4, 0);
		other = ir_emit_binary(&b, IR_ADD, IR_I32, ir_opd_vreg(value), ir_opd_imm(1));
		ir_emit_store(&b, IR_I32, ir_opd_global(latches, 0), 0, ir_opd_vreg(other), 4, 0);
		break;
	case BODY_SECTIONS:
		/* A switch on the index to one block for each section. */
		for (i = 0; i < 3; i++)
			section[i] = ir_block_new(func);

		table = ir_switch_new(&f->module, 3);
		for (i = 0; i < 3; i++) {
			table->cases[i].value = i;
			table->cases[i].block = section[i]->index;
		}

		table->default_block = l.latch_block->index;
		ir_emit_switch(&b, IR_I64, ir_opd_vreg(l.index), table);
		for (i = 0; i < 3; i++) {
			ir_builder_set_block(&b, section[i]);
			emit_rec(&b, ir_opd_imm(100 + i));
			ir_emit_br(&b, l.latch_block);
		}

		/* The builder has no block here, so the latch is reached from a new one. */
		om_loop_latch(&b, &l);
		break;
	}

	om_loop_end(&b, &l);

	/* The done block records the thread and the mark, or the latch count. */
	if (s->body == BODY_CONTINUE) {
		value = ir_emit_load(&b, IR_I32, ir_opd_global(latches, 0), 0, 4, 0);
		other = ir_emit_binary(&b, IR_ADD, IR_I32, ir_opd_vreg(value), ir_opd_imm(100));
		emit_rec(&b, ir_opd_vreg(other));
	} else {
		thread = om_thread_num(&b);
		last_address = ir_emit_slotaddr(&b, l.last);
		mark = ir_emit_load(&b, IR_I32, ir_opd_vreg(last_address), 0, 4, 0);
		value = ir_emit_binary(&b, IR_MUL, IR_I32, ir_opd_vreg(thread), ir_opd_imm(10));
		other = ir_emit_binary(&b, IR_ADD, IR_I32, ir_opd_vreg(value), ir_opd_vreg(mark));
		value = ir_emit_binary(&b, IR_ADD, IR_I32, ir_opd_vreg(other), ir_opd_imm(200));
		emit_rec(&b, ir_opd_vreg(value));
	}

	om_ws_end(&b, 0);
	om_region_end(&b, region);

	/* After the region, the log is printed and its count is the exit code. */
	call = ir_call_new(&f->module, 0);
	call->callee = ir_opd_global(ir_symbol_get(&f->module, "dump", IR_SYM_FUNCTION), 0);
	call->fixed_count = 0;
	call->ret_type = IR_I32;
	call->ret_ext = IR_EXT_NONE;
	value = ir_emit_call(&b, call);
	ir_emit_ret(&b, ir_opd_vreg(value));
}

/*
 * Runs the module as a team and checks the exit code (the count of the log)
 * and the printed bytes.
 */
static void
run_module(
	struct fixture *f,
	const struct run_spec *s,
	const struct run_expect *expect)
{
	struct ir_interp_options options;
	struct ir_interp_result result;
	unsigned long before;
	int ran;

	before = check_failures;
	ir_interp_options_init(&options);
	options.omp_team = expect->team;
	options.step_limit = 200000;
	memset(&result, 0, sizeof(result));
	zc_buf_init(&result.output);
	ran = ir_interp_run(&f->module, &options, &result);
	CHECK_I64(ran, 0);
	if (ran == 0) {
		CHECK_I64(result.status, IR_INTERP_EXIT);
		CHECK_I64(result.exit_code, (int)expect->count);
		CHECK_U64(result.output.length, expect->count);
		if (result.output.length == expect->count && expect->count > 0)
			CHECK_MEM(result.output.data, expect->log, expect->count);

		if (check_failures != before)
			printf("  case: %s team %u, status: %d message: %s\n", s->label, expect->team, (int)result.status, result.message);
	}

	ir_interp_result_free(&result);
}

/*
 * Builds the program of s, outlines it and runs it for each expected team.
 */
static void
run_case(
	const struct run_spec *s)
{
	struct fixture f;
	struct om_outline_report report;
	const struct om_outline_region *entry;
	const struct om_outline_field *field;
	const char *const *runtime;
	char text[TEXT_SIZE];
	char fake[TEXT_SIZE];
	unsigned i;
	int status;

	/* The program's functions, with the runtime it runs against when it is not the interpreter's. */
	runtime = NULL;
	if (s->runtime == RUNTIME_STATIC)
		runtime = fake_static_lines;
	else if (s->runtime == RUNTIME_CHUNKS)
		runtime = fake_chunks_lines;

	fake[0] = '\0';
	if (runtime != NULL)
		join_lines(fake, sizeof(fake), runtime);

	strcpy(text, DECLS);
	strcat(text, fake);
	strcat(text, REC);
	strcat(text, DUMP);
	if (!fixture_open(&f, text)) {
		printf("  case: %s\n", s->label);
		fixture_close(&f);
		return;
	}

	/* The loop, checked before and after outlining. */
	build_main(&f, s);
	expect_verified(&f);
	om_outline_report_init(&report);
	status = om_outline_run(&f.module, &report);
	CHECK_I64(status, 0);
	expect_verified(&f);

	/* The count made before the region is the one field of the context, a value. */
	if (s->check_report) {
		CHECK_U64(report.regions.count, 1);
		if (report.regions.count == 1) {
			entry = zc_vec_at(&report.regions, 0);
			CHECK_U64(entry->fields.count, 1);
			if (entry->fields.count == 1) {
				field = zc_vec_at(&entry->fields, 0);
				CHECK_U64(field->vreg, 1);
				CHECK_I64(field->by_address, 0);
				CHECK_U64(field->slot, IR_NONE);
			}
		}
	}

	om_outline_report_free(&report);
	for (i = 0; i < s->expect_count; i++)
		run_module(&f, s, &s->expect[i]);

	fixture_close(&f);
}

/*
 * Runs an internal error in a child process; returns 1 when the child ended
 * by SIGABRT and its message holds the part.
 */
static int
child_aborts(
	enum abort_case which,
	const char *message)
{
	struct fixture f;
	struct ir_func *func;
	struct ir_builder b;
	struct om_loop l;
	struct om_loop_options o;
	char buffer[512];
	pid_t child;
	pid_t waited;
	ssize_t count;
	size_t used;
	int status;
	int pipe_fds[2];

	/* The child's message is read through a pipe; its core dump is not wanted. */
	fflush(NULL);
	if (pipe(pipe_fds) != 0)
		return 0;

	child = fork();
	if (child < 0)
		return 0;

	if (child == 0) {
		check_child_no_core();
		close(pipe_fds[0]);
		dup2(pipe_fds[1], 2);

		/* A function with a block, and a description that is right until the case changes it. */
		fixture_open_empty(&f);
		func = ir_func_new(&f.module, ir_symbol_get(&f.module, "f", IR_SYM_FUNCTION), IR_VOID, NULL, 0);
		ir_builder_init(&b, &f.module, func);
		ir_builder_set_block(&b, ir_block_new(func));
		memset(&o, 0, sizeof(o));
		o.count = ir_opd_imm(5);
		o.schedule = OM_SCHED_STATIC;
		o.chunk = ir_opd_imm(0);
		memset(&l, 0, sizeof(l));
		switch (which) {
		case ABORT_NO_OPTIONS:
			om_loop_begin(&b, &l, NULL);
			break;
		case ABORT_SCHEDULE_ZERO:
			o.schedule = 0;
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_SCHEDULE_SIX:
			o.schedule = 6;
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_SCHEDULE_HIGH_BIT:
			o.schedule = OM_SCHED_STATIC | 0x800;
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_SCHEDULE_BOTH_MODIFIERS:
			o.schedule = OM_SCHED_STATIC | OM_SCHED_MONOTONIC | OM_SCHED_NONMONOTONIC;
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_SCHEDULE_ORDERED_BIT:
			o.schedule = OM_SCHED_STATIC | OM_SCHED_ORDERED;
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_COUNT_I32:
			o.count = ir_opd_vreg(ir_vreg_new(func, IR_I32));
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_COUNT_NONE:
			o.count = ir_opd_none();
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_CHUNK_NONE:
			o.chunk = ir_opd_none();
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_CHUNK_I32:
			o.chunk = ir_opd_vreg(ir_vreg_new(func, IR_I32));
			om_loop_begin(&b, &l, &o);
			break;
		case ABORT_BODY_FIRST:
			om_loop_body(&b, &l);
			break;
		case ABORT_BODY_TWICE:
			om_loop_begin(&b, &l, &o);
			om_loop_body(&b, &l);
			om_loop_body(&b, &l);
			break;
		case ABORT_LATCH_FIRST:
			om_loop_latch(&b, &l);
			break;
		case ABORT_END_FIRST:
			om_loop_end(&b, &l);
			break;
		}

		/* Reaching here means no internal error was raised. */
		_exit(0);
	}

	/* Reads what the child said, then waits for it. */
	close(pipe_fds[1]);
	used = 0;
	while (used + 1 < sizeof(buffer)) {
		count = read(pipe_fds[0], buffer + used, sizeof(buffer) - 1 - used);
		if (count <= 0)
			break;

		used += (size_t)count;
	}

	buffer[used] = '\0';
	close(pipe_fds[0]);
	waited = waitpid(child, &status, 0);
	if (waited != child)
		return 0;

	/* Only an abort with that message counts. */
	return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT && strstr(buffer, message) != NULL;
}

/*
 * Runs the cases and reports the result.
 */
int
main(void)
{
	/* The logs the cases expect, each number the byte the program prints. */
	static const unsigned char r1_team1[] = { 0, 1, 2, 3, 4, 201 };
	static const unsigned char r1_team4[] = { 0, 1, 2, 3, 4, 201, 210, 220, 230 };
	static const unsigned char r6_team1[] = { 201 };
	static const unsigned char r6_team4[] = { 201, 210, 220, 230 };
	static const unsigned char r8_team1[] = { 0, 1, 2, 201 };
	static const unsigned char r8_team4[] = { 0, 1, 2, 201, 210, 220, 230 };
	static const unsigned char c1_team1[] = { 0, 2, 4, 106 };
	static const unsigned char s1_team1[] = { 100, 101, 102, 201 };
	static const unsigned char s1_team4[] = { 100, 101, 102, 201, 210, 220, 230 };
	static const unsigned char f1_team4[] = { 0, 1, 2, 200, 3, 4, 5, 210, 6, 7, 8, 220, 9, 231 };
	static const unsigned char f2_team4[] = { 0, 1, 2, 200, 3, 4, 5, 210, 6, 7, 8, 221, 230 };
	static const unsigned char f3_team4[] = { 0, 200, 1, 210, 2, 221, 230 };
	static const unsigned char f4_team4[] = { 201, 210, 220, 230 };
	static const unsigned char f5_team1[] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 201 };
	static const unsigned char h1_team1[] = { 50, 10, 13, 16, 53, 19, 22, 25, 56, 28, 201 };
	static const unsigned char h2_team4[] = { 50, 10, 13, 16, 53, 19, 22, 25, 56, 28, 201, 210, 220, 230 };
	static const unsigned char h3_team1[] = { 50, 10, 13, 16, 53, 19, 22, 25, 201 };

	/* The expected text of the first text case: count 5, static, no chunk, an empty body. */
	static const char *const t1_lines[] = {
		"func $f global () -> void {\n",
		"  slot s0 size 8 align 8 taken\n",
		"  slot s1 size 8 align 8 taken\n",
		"  slot s2 size 4 align 4 local\n",
		"b0:\n",
		"  v1 = slotaddr s2\n",
		"  store.i32 [v1+0], 0 align 4\n",
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  br b1\n",
		"b1:\n",
		"  v2 = slotaddr s0\n",
		"  v3 = slotaddr s1\n",
		"  v4 = call.i32 $__zomp_ws_next(i64 v2, i64 v3)\n",
		"  cbr v4, b2, b3\n",
		"b2:\n",
		"  v5 = slotaddr s0\n",
		"  v6 = load.i64 [v5+0] align 8\n",
		"  v7 = slotaddr s1\n",
		"  v8 = load.i64 [v7+0] align 8\n",
		"  v9 = copy.i64 v6\n",
		"  br b4\n",
		"b3:\n",
		"  ret\n",
		"b4:\n",
		"  v10 = icmp.ult.i64 v9, v8\n",
		"  cbr v10, b5, b7\n",
		"b5:\n",
		"  br b6\n",
		"b6:\n",
		"  v9 = add.i64 v9, 1\n",
		"  br b4\n",
		"b7:\n",
		"  v11 = slotaddr s1\n",
		"  v12 = load.i64 [v11+0] align 8\n",
		"  v13 = icmp.eq.i64 v12, 5\n",
		"  v14 = slotaddr s2\n",
		"  v15 = load.i32 [v14+0] align 4\n",
		"  v16 = or.i32 v15, v13\n",
		"  store.i32 [v14+0], v16 align 4\n",
		"  br b1\n",
		"}\n",
		NULL
	};

	/* Count 0: the chunk end compares with 0, and the done block sets the mark in thread 0. */
	static const char *const t2_lines[] = {
		"func $f global () -> void {\n",
		"  slot s0 size 8 align 8 taken\n",
		"  slot s1 size 8 align 8 taken\n",
		"  slot s2 size 4 align 4 local\n",
		"b0:\n",
		"  v1 = slotaddr s2\n",
		"  store.i32 [v1+0], 0 align 4\n",
		"  call.void $__zomp_ws_loop(i64 0, i32 1, i64 0)\n",
		"  br b1\n",
		"b1:\n",
		"  v2 = slotaddr s0\n",
		"  v3 = slotaddr s1\n",
		"  v4 = call.i32 $__zomp_ws_next(i64 v2, i64 v3)\n",
		"  cbr v4, b2, b3\n",
		"b2:\n",
		"  v5 = slotaddr s0\n",
		"  v6 = load.i64 [v5+0] align 8\n",
		"  v7 = slotaddr s1\n",
		"  v8 = load.i64 [v7+0] align 8\n",
		"  v9 = copy.i64 v6\n",
		"  br b4\n",
		"b3:\n",
		"  v17 = call.i32 $__zomp_thread_num()\n",
		"  v18 = icmp.eq.i32 v17, 0\n",
		"  v19 = slotaddr s2\n",
		"  v20 = load.i32 [v19+0] align 4\n",
		"  v21 = or.i32 v20, v18\n",
		"  store.i32 [v19+0], v21 align 4\n",
		"  ret\n",
		"b4:\n",
		"  v10 = icmp.ult.i64 v9, v8\n",
		"  cbr v10, b5, b7\n",
		"b5:\n",
		"  br b6\n",
		"b6:\n",
		"  v9 = add.i64 v9, 1\n",
		"  br b4\n",
		"b7:\n",
		"  v11 = slotaddr s1\n",
		"  v12 = load.i64 [v11+0] align 8\n",
		"  v13 = icmp.eq.i64 v12, 0\n",
		"  v14 = slotaddr s2\n",
		"  v15 = load.i32 [v14+0] align 4\n",
		"  v16 = or.i32 v15, v13\n",
		"  store.i32 [v14+0], v16 align 4\n",
		"  br b1\n",
		"}\n",
		NULL
	};

	/*
	 * A count in a register (v1 = const.i64 9 first, so every later
	 * register is one higher than in the first case): the count is passed
	 * and compared as v1, and the done block tests count == 0 and thread
	 * == 0 and joins them with and.
	 */
	static const char *const t3_lines[] = {
		"func $f global () -> void {\n",
		"  slot s0 size 8 align 8 taken\n",
		"  slot s1 size 8 align 8 taken\n",
		"  slot s2 size 4 align 4 local\n",
		"b0:\n",
		"  v1 = const.i64 9\n",
		"  v2 = slotaddr s2\n",
		"  store.i32 [v2+0], 0 align 4\n",
		"  call.void $__zomp_ws_loop(i64 v1, i32 1, i64 0)\n",
		"  br b1\n",
		"b1:\n",
		"  v3 = slotaddr s0\n",
		"  v4 = slotaddr s1\n",
		"  v5 = call.i32 $__zomp_ws_next(i64 v3, i64 v4)\n",
		"  cbr v5, b2, b3\n",
		"b2:\n",
		"  v6 = slotaddr s0\n",
		"  v7 = load.i64 [v6+0] align 8\n",
		"  v8 = slotaddr s1\n",
		"  v9 = load.i64 [v8+0] align 8\n",
		"  v10 = copy.i64 v7\n",
		"  br b4\n",
		"b3:\n",
		"  v18 = icmp.eq.i64 v1, 0\n",
		"  v19 = call.i32 $__zomp_thread_num()\n",
		"  v20 = icmp.eq.i32 v19, 0\n",
		"  v21 = and.i32 v20, v18\n",
		"  v22 = slotaddr s2\n",
		"  v23 = load.i32 [v22+0] align 4\n",
		"  v24 = or.i32 v23, v21\n",
		"  store.i32 [v22+0], v24 align 4\n",
		"  ret\n",
		"b4:\n",
		"  v11 = icmp.ult.i64 v10, v9\n",
		"  cbr v11, b5, b7\n",
		"b5:\n",
		"  br b6\n",
		"b6:\n",
		"  v10 = add.i64 v10, 1\n",
		"  br b4\n",
		"b7:\n",
		"  v12 = slotaddr s1\n",
		"  v13 = load.i64 [v12+0] align 8\n",
		"  v14 = icmp.eq.i64 v13, v1\n",
		"  v15 = slotaddr s2\n",
		"  v16 = load.i32 [v15+0] align 4\n",
		"  v17 = or.i32 v16, v14\n",
		"  store.i32 [v15+0], v17 align 4\n",
		"  br b1\n",
		"}\n",
		NULL
	};

	/* A continue in the body: the body ends with a branch to the latch, and the builder makes a block that nothing reaches (b8) for the branch of om_loop_latch. */
	static const char *const t5_lines[] = {
		"func $f global () -> void {\n",
		"  slot s0 size 8 align 8 taken\n",
		"  slot s1 size 8 align 8 taken\n",
		"  slot s2 size 4 align 4 local\n",
		"b0:\n",
		"  v1 = slotaddr s2\n",
		"  store.i32 [v1+0], 0 align 4\n",
		"  call.void $__zomp_ws_loop(i64 5, i32 1, i64 0)\n",
		"  br b1\n",
		"b1:\n",
		"  v2 = slotaddr s0\n",
		"  v3 = slotaddr s1\n",
		"  v4 = call.i32 $__zomp_ws_next(i64 v2, i64 v3)\n",
		"  cbr v4, b2, b3\n",
		"b2:\n",
		"  v5 = slotaddr s0\n",
		"  v6 = load.i64 [v5+0] align 8\n",
		"  v7 = slotaddr s1\n",
		"  v8 = load.i64 [v7+0] align 8\n",
		"  v9 = copy.i64 v6\n",
		"  br b4\n",
		"b3:\n",
		"  ret\n",
		"b4:\n",
		"  v10 = icmp.ult.i64 v9, v8\n",
		"  cbr v10, b5, b7\n",
		"b5:\n",
		"  br b6\n",
		"b6:\n",
		"  v9 = add.i64 v9, 1\n",
		"  br b4\n",
		"b7:\n",
		"  v11 = slotaddr s1\n",
		"  v12 = load.i64 [v11+0] align 8\n",
		"  v13 = icmp.eq.i64 v12, 5\n",
		"  v14 = slotaddr s2\n",
		"  v15 = load.i32 [v14+0] align 4\n",
		"  v16 = or.i32 v15, v13\n",
		"  store.i32 [v14+0], v16 align 4\n",
		"  br b1\n",
		"b8:\n",
		"  br b6\n",
		"}\n",
		NULL
	};

	/*
	 * The run cases.  The built-in runtime gives thread 0 all of [0, count)
	 * at its first call and nothing else, so a team of 4 prints the
	 * iterations once, then each thread's 200 + 10 t + last.
	 */
	static const struct run_spec run_specs[] = {
		{ "R1 static", RUNTIME_BUILTIN, COUNT_IMM, 5, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 1, r1_team1, sizeof(r1_team1) }, { 4, r1_team4, sizeof(r1_team4) } }, 2 },
		{ "R2 dynamic", RUNTIME_BUILTIN, COUNT_IMM, 5, OM_SCHED_DYNAMIC, BODY_INDEX, 0,
		  { { 1, r1_team1, sizeof(r1_team1) }, { 4, r1_team4, sizeof(r1_team4) } }, 2 },
		{ "R3 guided", RUNTIME_BUILTIN, COUNT_IMM, 5, OM_SCHED_GUIDED, BODY_INDEX, 0,
		  { { 1, r1_team1, sizeof(r1_team1) }, { 4, r1_team4, sizeof(r1_team4) } }, 2 },
		{ "R4 auto", RUNTIME_BUILTIN, COUNT_IMM, 5, OM_SCHED_AUTO, BODY_INDEX, 0,
		  { { 1, r1_team1, sizeof(r1_team1) }, { 4, r1_team4, sizeof(r1_team4) } }, 2 },
		{ "R5 runtime", RUNTIME_BUILTIN, COUNT_IMM, 5, OM_SCHED_RUNTIME, BODY_INDEX, 0,
		  { { 1, r1_team1, sizeof(r1_team1) }, { 4, r1_team4, sizeof(r1_team4) } }, 2 },
		{ "R6 count 0", RUNTIME_BUILTIN, COUNT_IMM, 0, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 1, r6_team1, sizeof(r6_team1) }, { 4, r6_team4, sizeof(r6_team4) } }, 2 },
		{ "R7 count 0 in a register of the context", RUNTIME_BUILTIN, COUNT_BEFORE, 0, OM_SCHED_STATIC, BODY_INDEX, 1,
		  { { 1, r6_team1, sizeof(r6_team1) }, { 4, r6_team4, sizeof(r6_team4) } }, 2 },
		{ "R8 count 3 in a register of the region", RUNTIME_BUILTIN, COUNT_INSIDE, 3, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 1, r8_team1, sizeof(r8_team1) }, { 4, r8_team4, sizeof(r8_team4) } }, 2 },
		{ "C1 continue", RUNTIME_BUILTIN, COUNT_IMM, 6, OM_SCHED_STATIC, BODY_CONTINUE, 0,
		  { { 1, c1_team1, sizeof(c1_team1) }, { 0, NULL, 0 } }, 1 },
		{ "S1 sections", RUNTIME_BUILTIN, COUNT_IMM, 3, OM_SCHED_STATIC, BODY_SECTIONS, 0,
		  { { 1, s1_team1, sizeof(s1_team1) }, { 4, s1_team4, sizeof(s1_team4) } }, 2 },
		{ "F1 count 10", RUNTIME_STATIC, COUNT_IMM, 10, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 4, f1_team4, sizeof(f1_team4) }, { 0, NULL, 0 } }, 1 },
		{ "F2 count 9", RUNTIME_STATIC, COUNT_IMM, 9, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 4, f2_team4, sizeof(f2_team4) }, { 0, NULL, 0 } }, 1 },
		{ "F3 count 3", RUNTIME_STATIC, COUNT_IMM, 3, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 4, f3_team4, sizeof(f3_team4) }, { 0, NULL, 0 } }, 1 },
		{ "F4 count 0 in a register", RUNTIME_STATIC, COUNT_BEFORE, 0, OM_SCHED_STATIC, BODY_INDEX, 1,
		  { { 4, f4_team4, sizeof(f4_team4) }, { 0, NULL, 0 } }, 1 },
		{ "F5 count 10, one thread", RUNTIME_STATIC, COUNT_IMM, 10, OM_SCHED_STATIC, BODY_INDEX, 0,
		  { { 1, f5_team1, sizeof(f5_team1) }, { 0, NULL, 0 } }, 1 },
		{ "H1 chunks, one thread and four", RUNTIME_CHUNKS, COUNT_IMM, 7, OM_SCHED_DYNAMIC, BODY_CHUNKS, 0,
		  { { 1, h1_team1, sizeof(h1_team1) }, { 4, h2_team4, sizeof(h2_team4) } }, 2 },
		{ "H3 the last chunk ends at the count", RUNTIME_CHUNKS, COUNT_IMM, 6, OM_SCHED_DYNAMIC, BODY_CHUNKS, 0,
		  { { 1, h3_team1, sizeof(h3_team1) }, { 0, NULL, 0 } }, 1 }
	};

	struct text_spec spec;
	unsigned i;

	/*
	 * Case T1.  Expected from the shape in om.h: a loop of count 5 with
	 * the static schedule (kind 1) and no chunk size, in a function that
	 * only has the loop, has the mark slot (4 bytes, not address taken)
	 * after the two 8-byte slots of the runtime's out parameters, the mark
	 * stored 0, the entry call, and the blocks dispatch (b1), chunk (b2),
	 * done (b3), header (b4), body (b5), latch (b6) and chunk end (b7).
	 * The chunk end ORs (end == 5) into the mark.
	 */
	memset(&spec, 0, sizeof(spec));
	spec.count = 5;
	spec.schedule = OM_SCHED_STATIC;
	expect_text("T1", &spec, t1_lines);

	/*
	 * Case T2.  Expected: with count 0 nothing runs, so the done block
	 * ORs (thread number == 0) into the mark, and the chunk end compares
	 * with 0.
	 */
	spec.count = 0;
	expect_text("T2", &spec, t2_lines);

	/*
	 * Case T3.  Expected: a count in a register is passed and compared as
	 * it is; the done block ANDs the two tests (count == 0, thread == 0).
	 */
	memset(&spec, 0, sizeof(spec));
	spec.count_vreg = 1;
	spec.schedule = OM_SCHED_STATIC;
	expect_text("T3", &spec, t3_lines);

	/*
	 * Case T4.  Expected from the runtime's values: the schedule argument
	 * is the kind plus the modifier bits (dynamic 2 + nonmonotonic 0x200 =
	 * 514, guided 3 + monotonic 0x100 = 259, runtime 5 + the ordered bit
	 * 0x400 = 1029, auto 4); the chunk size is passed as it is.
	 */
	memset(&spec, 0, sizeof(spec));
	spec.count = 5;
	spec.schedule = OM_SCHED_DYNAMIC | OM_SCHED_NONMONOTONIC;
	spec.chunk = 4;
	expect_call_line("T4 dynamic", &spec, "call.void $__zomp_ws_loop(i64 5, i32 514, i64 4)");
	spec.schedule = OM_SCHED_GUIDED | OM_SCHED_MONOTONIC;
	spec.chunk = 0;
	expect_call_line("T4 guided", &spec, "call.void $__zomp_ws_loop(i64 5, i32 259, i64 0)");
	spec.schedule = OM_SCHED_RUNTIME;
	spec.ordered = 1;
	expect_call_line("T4 runtime ordered", &spec, "call.void $__zomp_ws_loop(i64 5, i32 1029, i64 0)");
	spec.schedule = OM_SCHED_AUTO;
	spec.ordered = 0;
	spec.chunk_vreg = 1;
	expect_call_line("T4 auto", &spec, "call.void $__zomp_ws_loop(i64 5, i32 4, i64 v1)");

	/*
	 * Case T5.  Expected: a continue in the body is a branch to the latch
	 * (b5 is only "br b6"), and the builder, which has no block after the
	 * branch, makes the block b8 for the latch branch of om_loop_latch;
	 * the function still verifies.
	 */
	memset(&spec, 0, sizeof(spec));
	spec.count = 5;
	spec.schedule = OM_SCHED_STATIC;
	spec.with_continue = 1;
	expect_text("T5", &spec, t5_lines);

	/*
	 * Cases R, C, S, F and H.  Expected by hand from [OMP52] 11.5 (every
	 * logical iteration runs once, in order) and 5.4.5 (the mark is 1 in
	 * the thread that ran iteration count - 1, and in thread 0 when count
	 * is 0); each log is written next to its array above.
	 */
	for (i = 0; i < sizeof(run_specs) / sizeof(run_specs[0]); i++)
		run_case(&run_specs[i]);

	/*
	 * Cases E.  Expected: a description that breaks the rules (a schedule
	 * kind outside 1 to 5, a bit outside the kind and the two modifiers,
	 * both modifiers, the ordered bit in the schedule, a count or a chunk
	 * size that is not an I64 register or an immediate) is an internal
	 * error, and so are the builders called out of order.
	 */
	CHECK(child_aborts(ABORT_NO_OPTIONS, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_SCHEDULE_ZERO, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_SCHEDULE_SIX, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_SCHEDULE_HIGH_BIT, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_SCHEDULE_BOTH_MODIFIERS, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_SCHEDULE_ORDERED_BIT, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_COUNT_I32, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_COUNT_NONE, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_CHUNK_NONE, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_CHUNK_I32, "OpenMP loop description is malformed"));
	CHECK(child_aborts(ABORT_BODY_FIRST, "OpenMP loop builders called out of order"));
	CHECK(child_aborts(ABORT_BODY_TWICE, "OpenMP loop builders called out of order"));
	CHECK(child_aborts(ABORT_LATCH_FIRST, "OpenMP loop builders called out of order"));
	CHECK(child_aborts(ABORT_END_FIRST, "OpenMP loop builders called out of order"));

	/* Prints the summary line the test runner reads. */
	return check_report("test_om_loop");
}
